#include "bot_manager.h"
#include "bot_util.h"

#include <engine/server.h>
#include <game/collision.h>
#include <game/server/gamecontext.h>
#include <game/server/infclass/entities/scientist-mine.h>
#include <game/server/infclass/entities/biologist-mine.h>
#include <engine/shared/config.h>
#include <game/server/infclass/entities/engineer-wall.h>
#include <game/server/infclass/entities/hero-flag.h>
#include <game/server/infclass/classes/humans/human.h>
#include <game/server/infclass/entities/turret.h>
#include <game/server/infclass/entities/looper-wall.h>
#include <game/server/infclass/entities/merc-bomb.h>
#include <game/server/infclass/entities/soldier-bomb.h>
#include <game/server/infclass/ic_gamecontroller.h>
#include <game/server/infclass/ic_player.h>

#include <algorithm>
#include <iterator>

static const char *const s_apWall[] = {"wall up!", "u shall not pass", "dont touch my wall. or do"};
static const char *const s_apBomb[] = {"bomb here, careful", "boom time", "stand back!"};
static const char *const s_apHeal[] = {"here, take armor", "doc is here", "stop dying pls"};
static const char *const s_apMine[] = {"mine placed", "watch ur step zombies"};
static const char *const s_apSnipe[] = {"sniper mode", "dont move... jk, i wont", "got a nice view here"};
static const char *const s_apNinja[] = {"*ninja noises*", "u didnt see me", "slice!"};
static const char *const s_apFlag[] = {"going for my flag", "gifts incoming"};

// how far a mercenary bomb with this many upgrades reaches
static float MercBlastRadius(float Load)
{
	return 16.0f * Load / g_Config.m_InfMercBombs * 32.0f * 0.8f;
}

template<class T>
static T *FindOwn(CGameWorld *pWorld, int Owner)
{
	for(TEntityPtr<T> p = pWorld->FindFirst<T>(); p; ++p)
	{
		if(p->GetOwner() == Owner)
			return p;
	}
	return nullptr;
}

// the teammate who needs armor, the closest one
CIcCharacter *CBotManager::FindPatient(int ClientId, vec2 From) const
{
	CIcCharacter *pBest = nullptr;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		CIcCharacter *pCharacter = m_pController->GetCharacter(i);
		if(i == ClientId || !pCharacter || !pCharacter->IsAlive() || pCharacter->IsInfected())
			continue;
		if(pCharacter->GetPlayerClass() == EPlayerClass::Hero || pCharacter->GetArmor() >= pCharacter->GetMaxArmor())
			continue;
		const float Distance = distance(From, pCharacter->GetPos());
		if(Distance < 500 && (!pBest || Distance < distance(From, pBest->GetPos())))
			pBest = pCharacter;
	}
	return pBest;
}

// a good place for a turret: near the team, behind its mines, with a view of where zombies come from
bool CBotManager::FindTurretSpot(int ClientId, vec2 From, vec2 *pSpot) const
{
	CCollision *pCollision = GameServer()->Collision();
	CGameWorld *pWorld = m_pController->GameWorld();
	const vec2 Center = m_HasCamp ? m_Camp : From;
	const CIcCharacter *pZombie = FindClosest(ClientId, Center, true, false);
	if(!pZombie)
		return false;
	// the last stretch of the way they have to take
	vec2 Approach = pZombie->GetPos();
	std::vector<int> Path;
	FindPath(Approach, Center, Path);
	const int Width = pCollision->GetWidth();
	if(Path.size() > 10)
		Approach = vec2((Path[Path.size() - 10] % Width) * 32.0f + 16, (Path[Path.size() - 10] / Width) * 32.0f + 16);

	// whatever the team has put in the way
	std::vector<vec2> vDefences;
	for(TEntityPtr<CSoldierBomb> p = pWorld->FindFirst<CSoldierBomb>(); p; ++p)
		vDefences.push_back(p->GetPos());
	for(TEntityPtr<CMercenaryBomb> p = pWorld->FindFirst<CMercenaryBomb>(); p; ++p)
		vDefences.push_back(p->GetPos());
	for(TEntityPtr<CScientistMine> p = pWorld->FindFirst<CScientistMine>(); p; ++p)
		vDefences.push_back(p->GetPos());
	for(TEntityPtr<CEngineerWall> p = pWorld->FindFirst<CEngineerWall>(); p; ++p)
		vDefences.push_back(p->GetPos());

	std::vector<std::pair<float, vec2>> vSpots;
	for(int Try = 0; Try < 100; Try++)
	{
		const int x = (int)(Center.x / 32) + random_int(-10, 10);
		const int y = (int)(Center.y / 32) + random_int(-6, 6);
		if(!IsFree(x, y) || !IsFree(x, y - 1) || !pCollision->CheckPoint(vec2(x * 32.0f + 16, y * 32.0f + 48)))
			continue;
		const vec2 Spot(x * 32.0f + 16, y * 32.0f + 14);
		const float Range = distance(Spot, Approach);
		if(distance(Spot, pZombie->GetPos()) < 300)
			continue;
		float Score = minimum(Range, 500.0f) * 0.3f;
		if(!pCollision->IntersectLine(Spot, Approach))
			Score += 400;
		int Behind = 0;
		for(const vec2 &Defence : vDefences)
			Behind += distance(Defence, Center) < 500 && distance(Defence, Approach) + 40 < Range;
		Score += minimum(Behind, 3) * 80.0f;
		// two turrets on one spot die together
		for(TEntityPtr<CTurret> p = pWorld->FindFirst<CTurret>(); p; ++p)
		{
			if(distance(p->GetPos(), Spot) < 90)
				Score -= 300;
		}
		vSpots.emplace_back(Score, Spot);
	}
	std::sort(vSpots.begin(), vSpots.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
	for(int i = 0; i < minimum((int)vSpots.size(), 5); i++)
	{
		FindPath(From, vSpots[i].second, Path);
		if(!Path.empty())
		{
			*pSpot = vSpots[i].second;
			return true;
		}
	}
	return false;
}

// the hero's round: put down the turret, then off alone for the next flag
bool CBotManager::HeroErrand(int ClientId, CIcCharacter *pCharacter, vec2 *pGoal, bool *pPlacing)
{
	SBot &Bot = m_aBots[ClientId];
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	const vec2 Pos = pCharacter->GetPos();
	const CInfClassHuman *pHero = CInfClassHuman::GetInstance(pCharacter);
	*pPlacing = false;

	if(pHero && pHero->TurretCount() > 0 && m_pController->AreTurretsEnabled())
	{
		if(!Bot.m_TurretSpotTick || Now > Bot.m_TurretSpotTick + TickSpeed * 15)
		{
			if(!FindTurretSpot(ClientId, Pos, &Bot.m_TurretSpot))
				Bot.m_TurretSpot = Pos;
			Bot.m_TurretSpotTick = Now;
		}
		// there, or it is taking too long to get there
		const bool There = distance(Pos, Bot.m_TurretSpot) < 48 || Now > Bot.m_TurretSpotTick + TickSpeed * 10;
		const CIcCharacter *pZombie = FindClosest(ClientId, Pos, true, false);
		if(There && pCharacter->IsGrounded() && (!pZombie || distance(Pos, pZombie->GetPos()) > 200))
		{
			*pPlacing = true;
			if(Use(Bot.m_Input, pCharacter, WEAPON_HAMMER, vec2(100, 0)))
				Bot.m_TurretSpotTick = 0;
		}
		*pGoal = Bot.m_TurretSpot;
		return true;
	}

	Bot.m_TurretSpotTick = 0;
	CHeroFlag *pFlag = FindOwn<CHeroFlag>(pCharacter->GameWorld(), ClientId);
	if(pFlag && pFlag->IsAvailable() && Now >= pFlag->GetSpawnTick())
	{
		*pGoal = pFlag->GetPos();
		SAY(ClientId, s_apFlag, 0.002f);
		return true;
	}
	return false;
}

// something solid on the far side from whoever is pulling
bool CBotManager::FindHoldPoint(vec2 Pos, vec2 Puller, vec2 *pAnchor) const
{
	CCollision *pCollision = GameServer()->Collision();
	const vec2 Away = normalize(Pos - Puller);
	const float Base = std::atan2(Away.y, Away.x);
	for(float Turn : {0.0f, -0.35f, 0.35f, -0.7f, 0.7f, -1.1f, 1.1f})
	{
		vec2 Hit;
		if(pCollision->IntersectLine(Pos, Pos + direction(Base + Turn) * 370.0f, &Hit) && distance(Pos, Hit) > 50 &&
			pCollision->GetPhysicsTile(round_to_int(Hit.x), round_to_int(Hit.y)) != EZonePhysics::NoHook)
		{
			*pAnchor = Hit;
			return true;
		}
	}
	return false;
}

// whom to shoot: somebody in sight, the most dangerous first
CIcCharacter *CBotManager::PickTarget(int ClientId, vec2 From) const
{
	CIcCharacter *pBest = nullptr;
	float BestScore = 0;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		CIcCharacter *pZombie = m_pController->GetCharacter(i);
		if(!pZombie || !pZombie->IsAlive() || !pZombie->IsInfected() || pZombie->IsInvisible())
			continue;
		float Score = distance(From, pZombie->GetPos());
		if(Score > 700 || GameServer()->Collision()->IntersectLine(From, pZombie->GetPos()))
			continue;
		// a boomer takes the whole crowd with it, a frozen one can wait
		if(pZombie->GetPlayerClass() == EPlayerClass::Boomer)
			Score *= 0.6f;
		if(pZombie->IsFrozen())
			Score += 300;
		// a sniper takes the witch, the boomer and whatever flies first
		const CIcCharacter *pSelf = m_pController->GetCharacter(ClientId);
		if(pSelf && pSelf->GetPlayerClass() == EPlayerClass::Sniper)
		{
			const EPlayerClass Class = pZombie->GetPlayerClass();
			Score *= Class == EPlayerClass::Witch ? 0.4f : Class == EPlayerClass::Boomer ? 0.7f : Class == EPlayerClass::Bat ? 0.6f : !pZombie->IsGrounded() ? 0.8f : 1.0f;
		}
		// the one dragging us to him
		if(pZombie->GetHookedPlayer() == ClientId)
			Score *= 0.2f;
		else if(pZombie->GetHookedPlayer() >= 0)
			Score *= 0.5f; // or a teammate
		if(!pBest || Score < BestScore)
		{
			pBest = pZombie;
			BestScore = Score;
		}
	}
	return pBest;
}

// a place nearby that is far from every zombie, so that running doesn't end in a corner
bool CBotManager::EscapeSpot(vec2 From, vec2 *pSpot) const
{
	CCollision *pCollision = GameServer()->Collision();
	const int Width = pCollision->GetWidth();
	std::vector<vec2> vZombies;
	std::vector<vec2> vFriends;
	bool Boomer = false;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CIcCharacter *pOther = m_pController->GetCharacter(i);
		if(!pOther || !pOther->IsAlive() || pOther->IsInvisible())
			continue;
		const float Away = distance(From, pOther->GetPos());
		if(!pOther->IsInfected())
		{
			if(Away > 40) // not ourselves
				vFriends.push_back(pOther->GetPos());
		}
		else if(Away < 900)
		{
			vZombies.push_back(pOther->GetPos());
			Boomer = Boomer || (pOther->GetPlayerClass() == EPlayerClass::Boomer && Away < 600);
		}
	}

	// guess by the distances first, the way there is only checked for the best few
	const int Steps = 12;
	std::vector<std::pair<float, vec2>> vSpots;
	for(int Try = 0; Try < 120; Try++)
	{
		const int x = (int)(From.x / 32) + random_int(-Steps, Steps);
		const int y = (int)(From.y / 32) + random_int(-Steps / 2, Steps / 2);
		// somewhere to stand
		if(!IsFree(x, y) || !IsFree(x, y - 1) || !pCollision->CheckPoint(vec2(x * 32.0f + 16, y * 32.0f + 48)))
			continue;
		const vec2 Spot(x * 32.0f + 16, y * 32.0f + 14);
		float Score = 900;
		for(const vec2 &Zombie : vZombies)
			Score = minimum(Score, distance(Spot, Zombie));
		if(m_HasCamp)
			Score -= distance(Spot, m_Camp) * 0.3f;
		// safety in numbers, but a boomer takes everybody who stands in a heap
		int Friends = 0;
		bool Heap = false;
		for(const vec2 &Friend : vFriends)
		{
			Friends += distance(Spot, Friend) < 300;
			Heap = Heap || distance(Spot, Friend) < 100;
		}
		Score += minimum(Friends, 3) * 120.0f - (Friends ? 0.0f : 150.0f) - (Boomer && Heap ? 200.0f : 0.0f);
		vSpots.emplace_back(Score, Spot);
	}
	std::sort(vSpots.begin(), vSpots.end(), [](const auto &a, const auto &b) { return a.first > b.first; });

	bool Found = false;
	float BestScore = 0;
	std::vector<int> Path;
	for(int i = 0; i < minimum((int)vSpots.size(), 6); i++)
	{
		FindPath(From, vSpots[i].second, Path);
		if(Path.empty() || (int)Path.size() > Steps * 2)
			continue;
		float Score = vSpots[i].first - Path.size() * 6.0f - Climbs(Path) * 40.0f;
		// every step upwards is a chance to fumble the jump with them behind
		for(size_t Node = 1; Node < Path.size(); Node++)
			Score -= Path[Node] / Width < Path[Node - 1] / Width ? 25.0f : 0.0f;
		// the way there must not lead past a zombie
		for(const vec2 &Zombie : vZombies)
		{
			for(size_t Node = 2; Node < Path.size(); Node += 2)
			{
				const vec2 Point((Path[Node] % Width) * 32.0f + 16, (Path[Node] / Width) * 32.0f + 16);
				if(distance(Point, Zombie) < 90)
				{
					Score -= 250;
					break;
				}
			}
		}
		if(!Found || Score > BestScore)
		{
			Found = true;
			BestScore = Score;
			*pSpot = vSpots[i].second;
		}
	}
	return Found;
}

// more zombies coming than hands to stop them: time to go, not to wait till one bites
bool CBotManager::Swarmed(int ClientId, vec2 Pos) const
{
	int Zombies = 0;
	int Friends = 1;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CIcCharacter *pOther = i != ClientId ? m_pController->GetCharacter(i) : nullptr;
		if(!pOther || !pOther->IsAlive() || pOther->IsInvisible())
			continue;
		const float Away = distance(Pos, pOther->GetPos());
		if(!pOther->IsInfected())
			Friends += Away < 250;
		else if(!pOther->IsFrozen() && (Away < 200 || (Away < 500 && !GameServer()->Collision()->IntersectLine(Pos, pOther->GetPos()))))
			Zombies++;
	}
	return Zombies >= 2 && Zombies >= Friends;
}

// the zombies' own ground, where their tiles infect by touch
bool CBotManager::NearInfection(vec2 Pos, int Tiles) const
{
	for(int y = -Tiles; y <= Tiles; y += 2)
	{
		for(int x = -Tiles; x <= Tiles; x += 2)
		{
			if(m_pController->GetDamageZoneValueAt(Pos + vec2(x, y) * 32.0f) == ZONE_DAMAGE_INFECTION)
				return true;
		}
	}
	return false;
}

// false while the camp is being given up on: trying and trying and not getting there
bool CBotManager::CampReachable(SBot &Bot, vec2 Pos)
{
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	const float Away = distance(Pos, m_Camp);
	if(distance(Bot.m_CampTried, m_Camp) > 200)
	{
		Bot.m_CampGiveUp = 0;
		Bot.m_CampBestTick = 0;
	}
	if(Now < Bot.m_CampGiveUp)
		return false;
	const bool Fresh = Now > Bot.m_CampLast + TickSpeed; // was busy with something else
	Bot.m_CampLast = Now;
	// a fresh try, or getting closer
	if(!Bot.m_CampBestTick || Fresh || Away < Bot.m_CampBest - 64)
	{
		Bot.m_CampTried = m_Camp;
		Bot.m_CampBest = Away;
		Bot.m_CampBestTick = Now;
	}
	else if(Now > Bot.m_CampBestTick + TickSpeed * 6)
	{
		MarkStuck(Pos, Bot.m_Path);
		Bot.m_CampGiveUp = Now + TickSpeed * 12;
		Bot.m_CampBestTick = 0;
		return false;
	}
	return true;
}

// walking there means walking at the zombies, or out in front of our own mines
bool CBotManager::Risky(int ClientId, CIcCharacter *pCharacter, vec2 Goal) const
{
	const vec2 Pos = pCharacter->GetPos();
	bool Known = false;
	vec2 Side(0, 0); // where the trouble comes from
	float Nearest = 900;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CIcCharacter *pZombie = i != ClientId ? m_pController->GetCharacter(i) : nullptr;
		if(!pZombie || !pZombie->IsAlive() || !pZombie->IsInfected() || pZombie->IsInvisible() || pZombie->IsFrozen())
			continue;
		const vec2 At = pZombie->GetPos();
		const float Away = distance(Pos, At);
		if(Away < Nearest)
		{
			Nearest = Away;
			Side = At;
			Known = true;
		}
		if(Away > 600)
			continue;
		// ends up much closer to him, or the way leads right past him
		vec2 Passing;
		if(distance(Goal, At) < 300 && distance(Goal, At) < Away - 60)
			return true;
		if(closest_point_on_line(Pos, Goal, At, Passing) && distance(Passing, At) < 120 && distance(Passing, Pos) > 40)
			return true;
	}
	if(!Known)
	{
		for(const vec2 &Spawn : m_pController->InfectedSpawns())
		{
			if(distance(Pos, Spawn) < Nearest)
			{
				Nearest = distance(Pos, Spawn);
				Side = Spawn;
				Known = true;
			}
		}
	}
	if(!Known)
		return false;

	const auto InFront = [&](const CPlacedObject &Trap) {
		for(int i = 0; i <= 4; i++)
		{
			const vec2 Point = mix(Trap.GetPos(), Trap.SecondPosition(), i / 4.0f);
			vec2 OnWay;
			// the way crosses it and leaves us on the zombies' side of it
			if(closest_point_on_line(Pos, Goal, Point, OnWay) && distance(OnWay, Point) < 70 &&
				distance(Goal, Side) < distance(Point, Side) - 40)
				return true;
		}
		return false;
	};
	CGameWorld *pWorld = pCharacter->GameWorld();
	for(TEntityPtr<CScientistMine> p = pWorld->FindFirst<CScientistMine>(); p; ++p)
		if(InFront(*p))
			return true;
	for(TEntityPtr<CBiologistMine> p = pWorld->FindFirst<CBiologistMine>(); p; ++p)
		if(InFront(*p))
			return true;
	for(TEntityPtr<CMercenaryBomb> p = pWorld->FindFirst<CMercenaryBomb>(); p; ++p)
		if(InFront(*p))
			return true;
	for(TEntityPtr<CSoldierBomb> p = pWorld->FindFirst<CSoldierBomb>(); p; ++p)
		if(InFront(*p))
			return true;
	for(TEntityPtr<CEngineerWall> p = pWorld->FindFirst<CEngineerWall>(); p; ++p)
		if(InFront(*p))
			return true;
	for(TEntityPtr<CLooperWall> p = pWorld->FindFirst<CLooperWall>(); p; ++p)
		if(InFront(*p))
			return true;
	return false;
}

// where this class wants to be when no zombie is breathing down its neck
bool CBotManager::HumanGoal(int ClientId, CIcCharacter *pCharacter, CIcCharacter *pZombie, vec2 *pGoal)
{
	const vec2 Pos = pCharacter->GetPos();
	switch(pCharacter->GetPlayerClass())
	{
	case EPlayerClass::Medic:
		if(CIcCharacter *pPatient = FindPatient(ClientId, Pos))
		{
			*pGoal = pPatient->GetPos();
			return true;
		}
		return false;
	case EPlayerClass::Hero:
		if(CHeroFlag *pFlag = FindOwn<CHeroFlag>(pCharacter->GameWorld(), ClientId))
		{
			if(pFlag->IsAvailable())
			{
				*pGoal = pFlag->GetPos();
				SAY(ClientId, s_apFlag, 0.002f);
				return true;
			}
		}
		return false;
	default:
		return false;
	}
}

// a corridor or a shaft: a trap or a wall there is hard to walk around
bool CBotManager::IsNarrow(vec2 Pos) const
{
	CCollision *pCollision = GameServer()->Collision();
	const auto Room = [&](vec2 Dir) {
		vec2 Hit;
		const vec2 End = Pos + Dir * 320.0f;
		return pCollision->IntersectLine(Pos, End, &Hit) ? distance(Pos, Hit) : 320.0f;
	};
	return Room(vec2(0, -1)) + Room(vec2(0, 1)) < 260 || Room(vec2(-1, 0)) + Room(vec2(1, 0)) < 260;
}

// mines and traps: put them across the way the zombie has to take to get here
bool CBotManager::PlaceTrap(int ClientId, CIcCharacter *pCharacter, vec2 From, bool Early)
{
	SBot &Bot = m_aBots[ClientId];
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	const EPlayerClass Class = pCharacter->GetPlayerClass();
	const vec2 Pos = pCharacter->GetPos();
	if(Now < Bot.m_NextAbility || (!Early && distance(Pos, From) > 900))
		return false;

	std::vector<int> Route;
	FindPath(From, Pos, Route);
	const int Width = GameServer()->Collision()->GetWidth();
	const auto Point = [&](int i) { return vec2((Route[i] % Width) * 32.0f + 16, (Route[i] / Width) * 32.0f + 16); };
	const int Num = Route.size();
	if(Num < 3 || (!Early && Num > 45)) // no way here, or a very long one: don't waste the trap
	{
		Bot.m_NextAbility = Now + TickSpeed;
		return false;
	}

	if(Class == EPlayerClass::Biologist)
	{
		// the trap is a beam from the bot to a wall, choose one that crosses the route
		vec2 BestAim(0, 0);
		float BestLength = 0;
		for(int Degrees = 0; Degrees < 360; Degrees += 15)
		{
			const vec2 Dir = direction(Degrees * pi / 180.0f);
			vec2 End = Pos + Dir * 400.0f;
			if(!GameServer()->Collision()->IntersectLine(Pos, End, nullptr, &End) || distance(Pos, End) <= BestLength)
				continue;
			for(int i = 0; i < Num; i++)
			{
				vec2 OnBeam;
				if(distance(Point(i), Pos) < 70 || !closest_point_on_line(Pos, End, Point(i), OnBeam) || distance(Point(i), OnBeam) > 28)
					continue;
				BestLength = distance(Pos, End);
				BestAim = Dir * 100.0f;
				break;
			}
		}
		if(BestLength == 0 || !Use(Bot.m_Input, pCharacter, WEAPON_LASER, BestAim))
			return BestLength != 0; // still switching the weapon
		Bot.m_NextAbility = Now + TickSpeed * 8;
		SAY(ClientId, s_apMine, 0.3f);
		return true;
	}

	// mines and bombs appear at the bot: wait for a narrow spot unless the zombie is close
	if(!Early && !IsNarrow(Pos) && distance(Pos, From) > 380)
		return false;
	const vec2 Toward = Point(maximum(Num - 4, 0)) - Pos;
	if(!Use(Bot.m_Input, pCharacter, WEAPON_HAMMER, length(Toward) > 1 ? Toward : vec2(0, -100)))
		return true;
	Bot.m_NextAbility = Now + TickSpeed * 3;
	SAY(ClientId, s_apMine, 0.25f);
	return true;
}

// holding the place: a few steps along the floor now and then, eyes on where
// trouble comes from; jumps and hooks only to get back to the team
void CBotManager::Roam(int ClientId, CIcCharacter *pCharacter, CIcCharacter *pFriend)
{
	SBot &Bot = m_aBots[ClientId];
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	const vec2 Pos = pCharacter->GetPos();
	CCollision *pCollision = GameServer()->Collision();

	// whoever has built a wall stays behind it
	vec2 Center = m_HasCamp ? m_Camp : pFriend ? pFriend->GetPos() : Pos;
	float Range = 300;
	CGameWorld *pWorld = pCharacter->GameWorld();
	if(CEngineerWall *pWall = FindOwn<CEngineerWall>(pWorld, ClientId))
	{
		if(distance(pWall->GetPos(), Center) < 450)
			Center = pWall->GetPos(), Range = 130;
	}
	else if(CLooperWall *pLooperWall = FindOwn<CLooperWall>(pWorld, ClientId))
	{
		if(distance(pLooperWall->GetPos(), Center) < 450)
			Center = pLooperWall->GetPos(), Range = 130;
	}

	if(Now >= Bot.m_NextRoam)
	{
		Bot.m_Roam = Pos;
		const int x = (int)(Pos.x / 32);
		const int y = (int)(Pos.y / 32);
		for(int Try = 0; Try < 8 && pCharacter->IsGrounded(); Try++)
		{
			const int Side = random_float() < 0.5f ? -1 : 1;
			const int Steps = 1 + (int)(random_float() * 4);
			// only as far as the floor goes on
			int Step = 0;
			while(Step < Steps && IsFree(x + Side * (Step + 1), y) && pCollision->CheckPoint(vec2((x + Side * (Step + 1)) * 32.0f + 16, y * 32.0f + 48)))
				Step++;
			if(!Step)
				continue;
			const vec2 Spot((x + Side * Step) * 32.0f + 16, Pos.y);
			if(distance(Spot, Center) > maximum(Range, distance(Pos, Center)) || NearInfection(Spot, 4) || Risky(ClientId, pCharacter, Spot))
				continue;
			// not on top of each other: one boomer would take the whole team
			bool Crowded = false;
			for(int i = 0; i < MAX_CLIENTS && !Crowded; i++)
			{
				const CIcCharacter *pOther = i != ClientId ? m_pController->GetCharacter(i) : nullptr;
				Crowded = pOther && pOther->IsAlive() && !pOther->IsInfected() && distance(pOther->GetPos(), Spot) < 70;
			}
			if(Crowded && Try < 6)
				continue;
			Bot.m_Roam = Spot;
			break;
		}
		Bot.m_NextRoam = Now + TickSpeed * 2 + (int)(random_float() * TickSpeed * 4);

		// watch the nearest zombie, through walls if need be, else the way they come
		vec2 Watch = direction(random_float() * 2 * pi) * 100.0f;
		if(const CIcCharacter *pZombie = FindClosest(ClientId, Pos, true, false))
			Watch = normalize(pZombie->GetPos() - Pos) * 100.0f + vec2(random_float() - 0.5f, random_float() - 0.5f) * 60.0f;
		Bot.m_AimError = Watch;
	}

	if(absolute(Bot.m_Roam.x - Pos.x) > 12 && absolute(Bot.m_Roam.y - Pos.y) < 40)
	{
		Idle(Bot);
		Bot.m_Input.m_Direction = Bot.m_Roam.x > Pos.x ? 1 : -1;
	}
	else
	{
		Idle(Bot);
		for(int i = 0; i < ClientId && pCharacter->IsGrounded(); i++)
		{
			const CIcCharacter *pOther = m_pController->GetCharacter(i);
			if(!pOther || !pOther->IsAlive() || pOther->IsInfected() || distance(pOther->GetPos(), Pos) > 50)
				continue;
			int Side = pOther->GetPos().x > Pos.x ? -1 : 1;
			if(!pCollision->CheckPoint(Pos + vec2(Side * 40.0f, 32)) || pCollision->CheckPoint(Pos + vec2(Side * 30.0f, 0)))
				Side = -Side;
			if(pCollision->CheckPoint(Pos + vec2(Side * 40.0f, 32)))
				Bot.m_Input.m_Direction = Side;
			Bot.m_NextRoam = Now; // and stay where that leads
			break;
		}
	}
	Bot.m_Input.m_TargetX = round_to_int(Bot.m_AimError.x);
	Bot.m_Input.m_TargetY = round_to_int(Bot.m_AimError.y * 0.5f);
}

// Mercenary: the gun pushes backwards, so shooting down flies up
bool CBotManager::Fly(SBot &Bot, CIcCharacter *pCharacter, vec2 Waypoint)
{
	if(RocketJump(Bot, pCharacter, Waypoint))
		return true;
	if(pCharacter->GetPlayerClass() != EPlayerClass::Mercenary || pCharacter->GetAmmo(static_cast<EWeapon>(WEAPON_GUN)) == 0)
		return false;
	const vec2 ToWaypoint = Waypoint - pCharacter->GetPos();
	if(ToWaypoint.y > -90 && (pCharacter->IsGrounded() || ToWaypoint.y > -20))
		return false;

	CNetObj_PlayerInput &Input = Bot.m_Input;
	Input.m_Hook = 0;
	Input.m_Direction = ToWaypoint.x > 16 ? 1 : ToWaypoint.x < -16 ? -1 : 0;
	Input.m_Jump = pCharacter->IsGrounded() && !Input.m_Jump;
	// down, and a bit away from where we go
	Use(Input, pCharacter, WEAPON_GUN, vec2(-Input.m_Direction * 30.0f, 100));
	return true;
}

// the hero shoots a grenade at his feet to get up
bool CBotManager::RocketJump(SBot &Bot, CIcCharacter *pCharacter, vec2 Waypoint)
{
	const int Now = Server()->Tick();
	const vec2 Pos = pCharacter->GetPos();
	const vec2 ToWaypoint = Waypoint - Pos;
	if(pCharacter->GetPlayerClass() != EPlayerClass::Hero || Now < Bot.m_NextRocket || !pCharacter->IsGrounded() || ToWaypoint.y > -110 ||
		pCharacter->GetAmmo(static_cast<EWeapon>(WEAPON_GRENADE)) == 0 || GameServer()->Collision()->IntersectLine(Pos, Pos - vec2(0, 170)))
		return false;

	CNetObj_PlayerInput &Input = Bot.m_Input;
	const int Direction = ToWaypoint.x > 16 ? 1 : ToWaypoint.x < -16 ? -1 : 0;
	const vec2 Down(-Direction * 30.0f, 100);
	Input.m_Hook = 0;
	Input.m_Jump = 0;
	Input.m_Direction = Direction;
	// jump and shot go together, once the hand has swung down
	const bool Aimed = pCharacter->GetActiveWeapon() == WEAPON_GRENADE && absolute(std::remainder(std::atan2(Down.y, Down.x) - Bot.m_AimAngle, 2 * pi)) < 0.25f;
	Input.m_WantedWeapon = WEAPON_GRENADE + 1;
	Input.m_TargetX = round_to_int(Down.x);
	Input.m_TargetY = round_to_int(Down.y);
	if(Aimed)
	{
		Input.m_Jump = 1;
		Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
		Bot.m_NextRocket = Now + Server()->TickSpeed() * 3;
	}
	return true;
}

// own bombs and mines hurt: get away from one a zombie is walking into
bool CBotManager::AvoidOwnBombs(int ClientId, CIcCharacter *pCharacter, vec2 *pAway)
{
	const vec2 Pos = pCharacter->GetPos();
	CGameWorld *pWorld = pCharacter->GameWorld();
	const auto Danger = [&](vec2 Bomb, float Radius) {
		const CIcCharacter *pZombie = FindClosest(ClientId, Bomb, true, false);
		if(distance(Pos, Bomb) > Radius || !pZombie || distance(pZombie->GetPos(), Bomb) > 350)
			return false;
		*pAway = Pos + vec2(Pos.x >= Bomb.x ? Radius : -Radius, -80);
		return true;
	};
	for(TEntityPtr<CMercenaryBomb> p = pWorld->FindFirst<CMercenaryBomb>(); p; ++p)
	{
		if(p->GetOwner() == ClientId && p->GetLoad() > 1 && Danger(p->GetPos(), MercBlastRadius(p->GetLoad())))
			return true;
	}
	for(TEntityPtr<CScientistMine> p = pWorld->FindFirst<CScientistMine>(); p; ++p)
	{
		if(p->GetOwner() == ClientId && Danger(p->GetPos(), 130))
			return true;
	}
	for(TEntityPtr<CSoldierBomb> p = pWorld->FindFirst<CSoldierBomb>(); p; ++p)
	{
		if(p->GetOwner() == ClientId && Danger(p->GetPos(), 160))
			return true;
	}
	return false;
}

// Engineer and Looper: first end of the wall on the ground, second one at the top of a jump
bool CBotManager::BuildWall(int ClientId, CIcCharacter *pCharacter, float Distance)
{
	SBot &Bot = m_aBots[ClientId];
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	CNetObj_PlayerInput &Input = Bot.m_Input;

	if(Bot.m_ComboTick)
	{
		const int Elapsed = Now - Bot.m_ComboTick;
		Input.m_Direction = 0;
		Input.m_Hook = 0;
		Input.m_Jump = Elapsed > 2 && Elapsed < TickSpeed / 5;
		Input.m_WantedWeapon = WEAPON_HAMMER + 1;
		if(Elapsed >= TickSpeed * 2 / 5 && (Use(Input, pCharacter, WEAPON_HAMMER, vec2(0, -100)) || Elapsed > TickSpeed))
		{
			Bot.m_ComboTick = 0;
			Bot.m_NextAbility = Now + TickSpeed * 4;
			SAY(ClientId, s_apWall, 0.4f);
		}
		return true;
	}

	if(Now < Bot.m_NextAbility || !pCharacter->IsGrounded() || Distance < 150 || Distance > 700)
		return false;
	const vec2 Pos = pCharacter->GetPos();
	const CIcCharacter *pFriend = FindClosest(ClientId, Pos, false, false);
	// on his own and chased: a wall right behind, wherever that is
	const bool Chased = Distance < 350 && (!pFriend || distance(Pos, pFriend->GetPos()) > 400);
	// a new wall takes the old one down, so a wall that still guards something stays
	vec2 Standing;
	if(FindWall(ClientId, pCharacter, &Standing) && distance(Pos, Standing) < (Chased ? 350 : 800))
		return false;
	if(Chased && Use(Input, pCharacter, WEAPON_HAMMER, vec2(0, -100)))
	{
		Bot.m_ComboTick = Now;
		Bot.m_WallSpot = Pos;
		Bot.m_WallTick = Now;
		return true;
	}
	// in the open a wall is easy to walk around, look for a corridor first
	if(!IsNarrow(pCharacter->GetPos()) && Distance > 350 && Now < Bot.m_NextAbility + TickSpeed * 8)
		return false;
	if(Use(Input, pCharacter, WEAPON_HAMMER, vec2(0, -100)))
	{
		Bot.m_ComboTick = Now;
		Bot.m_WallSpot = Pos;
		Bot.m_WallTick = Now;
	}
	return true;
}

// the bot's finished wall, if it has one
bool CBotManager::FindWall(int ClientId, CIcCharacter *pCharacter, vec2 *pPos) const
{
	CGameWorld *pWorld = pCharacter->GameWorld();
	if(pCharacter->GetPlayerClass() == EPlayerClass::Looper)
	{
		CLooperWall *pWall = FindOwn<CLooperWall>(pWorld, ClientId);
		if(!pWall || !pWall->HasSecondPosition())
			return false;
		*pPos = pWall->GetPos();
		return true;
	}
	CEngineerWall *pWall = FindOwn<CEngineerWall>(pWorld, ClientId);
	if(!pWall || !pWall->HasSecondPosition())
		return false;
	*pPos = pWall->GetPos();
	return true;
}

// the wall has run out: put it up again in the same place, if that is safe
bool CBotManager::WallErrand(int ClientId, CIcCharacter *pCharacter, vec2 *pGoal, bool *pPlacing)
{
	SBot &Bot = m_aBots[ClientId];
	const int Now = Server()->Tick();
	const vec2 Pos = pCharacter->GetPos();
	*pPlacing = false;
	vec2 Standing;
	if(!Bot.m_WallTick || Now > Bot.m_WallTick + Server()->TickSpeed() * 150 || Now < Bot.m_NextAbility || Bot.m_ComboTick ||
		distance(Pos, Bot.m_WallSpot) > 800 || FindWall(ClientId, pCharacter, &Standing))
		return false;
	const CIcCharacter *pZombie = FindClosest(ClientId, Bot.m_WallSpot, true, false);
	if(pZombie && distance(pZombie->GetPos(), Bot.m_WallSpot) < 450)
		return false;
	*pGoal = Bot.m_WallSpot;
	if(distance(Pos, Bot.m_WallSpot) < 40 && pCharacter->IsGrounded())
	{
		*pPlacing = true;
		if(Use(Bot.m_Input, pCharacter, WEAPON_HAMMER, vec2(0, -100)))
		{
			Bot.m_ComboTick = Now;
			Bot.m_WallTick = Now;
		}
	}
	return true;
}

// the place across the zombies' way where this bot's defence belongs
bool CBotManager::FindGuardSpot(int ClientId, vec2 *pSpot, vec2 *pFrom, int Layer) const
{
	const std::vector<vec2> &vSpawns = m_pController->InfectedSpawns();
	if(!m_HasCamp || vSpawns.empty())
		return false;
	vec2 From = vSpawns[0];
	for(const vec2 &Spawn : vSpawns)
	{
		if(distance(Spawn, m_Camp) < distance(From, m_Camp))
			From = Spawn;
	}
	// drawn by hand for this base
	for(const SPlanCamp &Plan : m_vPlan)
	{
		if(distance(Plan.m_Pos, m_Camp) < 100 && !Plan.m_vTraps.empty())
		{
			if(Layer > 0 && Plan.m_vTraps.size() < 2)
				return false;
			*pSpot = Plan.m_vTraps[(ClientId + Layer) % Plan.m_vTraps.size()];
			const CIcCharacter *pSelf = m_pController->GetCharacter(ClientId);
			if(pSelf && pSelf->GetPlayerClass() == EPlayerClass::Looper)
			{
				for(const vec2 &Trap : Plan.m_vTraps)
				{
					if(distance(Trap, m_Camp) > distance(*pSpot, m_Camp))
						*pSpot = Trap;
				}
			}
			*pFrom = From;
			return true;
		}
	}
	std::vector<int> Route;
	FindPath(From, m_Camp, Route);
	if((int)Route.size() < 6)
		return false;

	const int Width = GameServer()->Collision()->GetWidth();
	const auto Point = [&](int i) { return vec2((Route[i] % Width) * 32.0f + 16, (Route[i] / Width) * 32.0f + 16); };
	// not everyone on one spot: several lines of defence
	const float Wanted = 220.0f + (ClientId % 4) * 70.0f + Layer * 100.0f;
	float Walked = 0;
	int Chosen = -1;
	for(int i = (int)Route.size() - 2; i >= 0; i--)
	{
		Walked += distance(Point(i), Point(i + 1));
		if(Walked < Wanted)
			continue;
		const vec2 Spot = Point(i);
		vec2 Floor;
		if(!GameServer()->Collision()->IntersectLine(Spot, Spot + vec2(0, 96), nullptr, &Floor) || NearInfection(Spot, 4))
			continue;
		if(Chosen < 0 || IsNarrow(Floor - vec2(0, 18)))
		{
			Chosen = i;
			*pSpot = Floor - vec2(0, 18);
		}
		if(IsNarrow(*pSpot) || Walked > Wanted + 250)
			break;
	}
	*pFrom = From;
	return Chosen >= 0;
}

int CBotManager::ZombiesAround(vec2 Pos, float Radius) const
{
	int Num = 0;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CIcCharacter *pOther = m_pController->GetCharacter(i);
		Num += pOther && pOther->IsAlive() && pOther->IsInfected() && distance(Pos, pOther->GetPos()) < Radius;
	}
	return Num;
}

// an angle at which a bouncing bullet reaches the target off a wall
bool CBotManager::Ricochet(vec2 From, vec2 Target, vec2 *pAim) const
{
	for(int Degrees = 0; Degrees < 360; Degrees += 5)
	{
		const vec2 Dir = direction(Degrees * pi / 180.0f);
		vec2 Pos = From;
		vec2 Vel = Dir * 12.0f;
		int Bounces = 0;
		for(int Step = 0; Step < 55 && Bounces <= 1; Step++)
		{
			GameServer()->Collision()->MovePoint(&Pos, &Vel, 1.0f, &Bounces);
			if(Bounces && distance(Pos, Target) < 24)
			{
				*pAim = Dir * 100.0f;
				return true;
			}
		}
	}
	return false;
}

// what a real player does first: set up while there is still time
bool CBotManager::Prepare(int ClientId, CIcCharacter *pCharacter, vec2 *pGoal, bool *pPlacing)
{
	SBot &Bot = m_aBots[ClientId];
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	const vec2 Pos = pCharacter->GetPos();
	const EPlayerClass Class = pCharacter->GetPlayerClass();
	CGameWorld *pWorld = pCharacter->GameWorld();
	*pPlacing = false;

	const bool Wall = Class == EPlayerClass::Engineer || Class == EPlayerClass::Looper;
	bool Missing = false;
	int Layer = 0; // how many mines are out already
	vec2 Standing;
	if(Wall)
		Missing = !FindWall(ClientId, pCharacter, &Standing);
	else if(Class == EPlayerClass::Scientist)
	{
		for(TEntityPtr<CScientistMine> p = pWorld->FindFirst<CScientistMine>(); p; ++p)
			Layer += p->GetOwner() == ClientId;
		Missing = Layer < g_Config.m_InfMineLimit && Layer < 2;
	}
	else if(Class == EPlayerClass::Biologist)
		Missing = !FindOwn<CBiologistMine>(pWorld, ClientId) && pCharacter->GetAmmo(static_cast<EWeapon>(WEAPON_LASER)) != 0;
	else if(Class == EPlayerClass::Soldier)
		Missing = !FindOwn<CSoldierBomb>(pWorld, ClientId);
	else if(Class == EPlayerClass::Mercenary)
		Missing = !FindOwn<CMercenaryBomb>(pWorld, ClientId);

	// a wall already being built is finished whatever happens
	if(Wall && Bot.m_ComboTick)
		return false;
	vec2 Spot, From;
	if(!Missing || Now < Bot.m_PrepareAfter || Now < Bot.m_NextAbility || !m_HasCamp || distance(Pos, m_Camp) > 1300 ||
		!FindGuardSpot(ClientId, &Spot, &From, Layer))
	{
		Bot.m_PrepareSince = 0;
		return false;
	}
	const CIcCharacter *pZombie = FindClosest(ClientId, Spot, true, false);
	if(pZombie && distance(pZombie->GetPos(), Spot) < 450)
	{
		Bot.m_PrepareSince = 0;
		return false;
	}
	// can't get there: forget it for now
	if(!Bot.m_PrepareSince)
		Bot.m_PrepareSince = Now;
	if(Now > Bot.m_PrepareSince + TickSpeed * 15)
	{
		Bot.m_PrepareSince = 0;
		Bot.m_PrepareAfter = Now + TickSpeed * 20;
		return false;
	}

	*pGoal = Spot;
	if(distance(Pos, Spot) > 56 || !pCharacter->IsGrounded())
		return true;
	*pPlacing = true;
	if(Wall)
	{
		if(Use(Bot.m_Input, pCharacter, WEAPON_HAMMER, vec2(0, -100)))
		{
			Bot.m_ComboTick = Now;
			Bot.m_WallSpot = Pos;
			Bot.m_WallTick = Now;
		}
	}
	else if(!PlaceTrap(ClientId, pCharacter, From, true))
		Bot.m_PrepareAfter = Now + TickSpeed * 20; // no use here
	return true;
}

// class ability of a human bot; true if it used the controls this tick
// pZombie is the closest zombie, only if it can be seen; pIncoming is the closest one even behind a wall
bool CBotManager::UseAbility(int ClientId, CIcCharacter *pCharacter, CIcCharacter *pZombie, CIcCharacter *pIncoming)
{
	SBot &Bot = m_aBots[ClientId];
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	const vec2 Pos = pCharacter->GetPos();
	CNetObj_PlayerInput &Input = Bot.m_Input;
	const float Distance = pZombie ? distance(Pos, pZombie->GetPos()) : 10000.0f;
	const vec2 ToZombie = pZombie ? pZombie->GetPos() - Pos : vec2(0, -100);
	CGameWorld *pWorld = pCharacter->GameWorld();
	const bool Ready = Now >= Bot.m_NextAbility;
	const auto HasAmmo = [&](int Weapon) { return pCharacter->GetAmmo(static_cast<EWeapon>(Weapon)) != 0; };
	const auto Do = [&](int Weapon, vec2 Aim, float Cooldown) {
		if(!Use(Input, pCharacter, Weapon, Aim))
			return false;
		Bot.m_NextAbility = Now + (int)(TickSpeed * Cooldown);
		return true;
	};

	switch(pCharacter->GetPlayerClass())
	{
	case EPlayerClass::Engineer:
		return BuildWall(ClientId, pCharacter, Distance);
	case EPlayerClass::Looper:
		return BuildWall(ClientId, pCharacter, Distance);
	case EPlayerClass::Soldier:
	{
		CSoldierBomb *pBomb = FindOwn<CSoldierBomb>(pWorld, ClientId);
		if(!Ready)
			return false;
		if(!pBomb)
		{
			if(Distance > 400)
				return false;
			if(Do(WEAPON_HAMMER, ToZombie, 0.5f))
				SAY(ClientId, s_apBomb, 0.3f);
			return true;
		}
		// blow it up for two or three at once; a single one only if it is breaking through
		// or nobody else is coming. The last charge is saved for the breakthrough.
		int Inside = 0;
		int Coming = 0;
		bool Breaking = false;
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			const CIcCharacter *pOther = m_pController->GetCharacter(i);
			if(!pOther || !pOther->IsAlive() || !pOther->IsInfected())
				continue;
			const float ToBomb = distance(pOther->GetPos(), pBomb->GetPos());
			Coming += ToBomb < 260;
			if(ToBomb > 140)
				continue;
			Inside++;
			const CIcCharacter *pVictim = FindClosest(ClientId, pOther->GetPos(), false, false);
			Breaking |= pVictim && distance(pVictim->GetPos(), pOther->GetPos()) < 150;
		}
		const bool Last = pBomb->GetNbBombs() <= 1;
		const bool Worth = Breaking || Inside >= (Last ? 3 : 2) || (!Last && Inside == 1 && Coming == 1);
		if(!Inside || !Worth || distance(Pos, pBomb->GetPos()) < 150)
			return false;
		Do(WEAPON_HAMMER, ToZombie, 0.5f);
		return true;
	}
	case EPlayerClass::Medic:
	{
		CIcCharacter *pPatient = FindPatient(ClientId, Pos);
		if(!pPatient || Distance < 150 || !Ready)
			return false;
		const vec2 ToPatient = pPatient->GetPos() - Pos;
		const float Range = length(ToPatient);
		// the grenade heals everyone around the medic, worth it for a crowd
		int Wounded = 0;
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			const CIcCharacter *pOther = m_pController->GetCharacter(i);
			Wounded += i != ClientId && pOther && pOther->IsAlive() && !pOther->IsInfected() && pOther->GetPlayerClass() != EPlayerClass::Hero &&
				   pOther->GetArmor() < pOther->GetMaxArmor() && distance(Pos, pOther->GetPos()) < 110;
		}
		const bool Grenade = Wounded >= 2 && HasAmmo(WEAPON_GRENADE);
		if(!Grenade && Range > 70)
			return false; // still walking there
		if(Do(Grenade ? WEAPON_GRENADE : WEAPON_HAMMER, ToPatient, Grenade ? 1.5f : 0.4f))
			SAY(ClientId, s_apHeal, 0.25f);
		return true;
	}
	case EPlayerClass::Scientist:
		// teleport out of trouble
		if(Distance < 90 && HasAmmo(WEAPON_GRENADE))
		{
			Do(WEAPON_GRENADE, vec2(ToZombie.x > 0 ? -300.0f : 300.0f, -150), 1.0f);
			return true;
		}
		if(Ready && pZombie && Distance > 250 && pCharacter->HasSuperWeaponIndicator() && HasAmmo(WEAPON_LASER) && ZombiesAround(pZombie->GetPos(), 200) >= 3)
		{
			Do(WEAPON_LASER, ToZombie, 1.5f);
			return true;
		}
		return pIncoming && PlaceTrap(ClientId, pCharacter, pIncoming->GetPos(), false);
	case EPlayerClass::Biologist:
		// the trap eats the whole laser ammo
		if(Distance > 150 && HasAmmo(WEAPON_LASER))
			return pIncoming && PlaceTrap(ClientId, pCharacter, pIncoming->GetPos(), false);
		// nobody in sight, but one is coming round the corner
		if(Ready && !pZombie && pIncoming && HasAmmo(WEAPON_SHOTGUN) && distance(Pos, pIncoming->GetPos()) < 450 &&
			GameServer()->Collision()->IntersectLine(Pos, pIncoming->GetPos()))
		{
			vec2 Aim;
			if(Ricochet(Pos, pIncoming->GetPos(), &Aim))
			{
				Do(WEAPON_SHOTGUN, Aim, 1.0f);
				return true;
			}
		}
		return false;
	case EPlayerClass::Sniper:
	{
		if(pCharacter->PositionIsLocked())
		{
			Input.m_Direction = 0;
			Input.m_Jump = 0;
			Input.m_Hook = 0;
			Bot.m_ComboTick = 0;
			// somebody is too close, maybe from behind: get down
			if(Distance < 200 || (pIncoming && distance(Pos, pIncoming->GetPos()) < 180))
				Do(WEAPON_HAMMER, ToZombie, 6.0f);
			else if(pZombie && Ready && HasAmmo(WEAPON_LASER))
				Do(WEAPON_LASER, direction(std::atan2(ToZombie.y, ToZombie.x) + Bot.m_AimError.x) * Distance, 1.0f + (1.0f - Bot.m_Skill));
			return true;
		}
		if(Bot.m_ComboTick)
		{
			const int Elapsed = Now - Bot.m_ComboTick;
			Input.m_Jump = Elapsed < TickSpeed / 5;
			Input.m_Hook = 0;
			Input.m_WantedWeapon = WEAPON_HAMMER + 1;
			if(Elapsed >= TickSpeed * 2 / 5 && (Use(Input, pCharacter, WEAPON_HAMMER, vec2(0, -100)) || Elapsed > TickSpeed))
			{
				Bot.m_ComboTick = 0;
				Bot.m_NextAbility = Now + TickSpeed / 2;
				SAY(ClientId, s_apSnipe, 0.3f);
			}
			return true;
		}
		// only with a teammate between the sniper and them, and nobody sneaking up
		const CIcCharacter *pFront = pZombie ? FindClosest(ClientId, pZombie->GetPos(), false, false) : nullptr;
		const bool Covered = pFront && distance(Pos, pFront->GetPos()) < 450 && distance(pFront->GetPos(), pZombie->GetPos()) < Distance;
		if(Ready && Covered && pCharacter->IsGrounded() && Distance > 300 && Distance < 700 && distance(Pos, pIncoming->GetPos()) > 300)
		{
			Bot.m_ComboTick = Now;
			return true;
		}
		return false;
	}
	case EPlayerClass::Mercenary:
	{
		// the machine gun pushes backwards: shooting at a close zombie lifts the merc away from it
		if(Distance < 250 && HasAmmo(WEAPON_GUN))
		{
			Input.m_Jump = !Input.m_Jump;
			Use(Input, pCharacter, WEAPON_GUN, ToZombie);
			return true;
		}
		if(!Ready)
			return false;
		CMercenaryBomb *pBomb = FindOwn<CMercenaryBomb>(pWorld, ClientId);
		if(!pBomb)
		{
			if(Distance > 500)
				return false;
			if(Do(WEAPON_HAMMER, ToZombie, 0.5f))
				SAY(ClientId, s_apBomb, 0.3f);
			return true;
		}
		const float ToBomb = distance(Pos, pBomb->GetPos());
		const CIcCharacter *pNearBomb = FindClosest(ClientId, pBomb->GetPos(), true, false);
		if(pNearBomb && distance(pNearBomb->GetPos(), pBomb->GetPos()) < 130 && ToBomb > maximum(pBomb->GetProximityRadius() + 20, MercBlastRadius(pBomb->GetLoad())))
		{
			Do(WEAPON_HAMMER, ToZombie, 1.0f); // boom
			return true;
		}
		if(ToBomb <= pBomb->GetProximityRadius() && !pBomb->IsReadyToExplode() && Distance > 500)
		{
			Do(WEAPON_HAMMER, ToZombie, 0.4f); // charge it
			return true;
		}
		if(Distance > 150 && Distance < 450 && HasAmmo(WEAPON_GRENADE))
		{
			// a bunch gets the next one sooner
			Do(WEAPON_GRENADE, ToZombie - vec2(0, Distance / 8), ZombiesAround(pZombie->GetPos(), 130) >= 2 ? 2.0f : 4.0f);
			return true;
		}
		return false;
	}
	case EPlayerClass::Ninja:
	{
		if(!Ready || Distance > 450)
			return false;
		const CIcCharacter *pFriend = FindClosest(ClientId, Pos, false, false);
		const bool Team = pFriend && distance(Pos, pFriend->GetPos()) < 400;
		// about to get somebody: freeze it
		const CIcCharacter *pVictim = FindClosest(ClientId, pZombie->GetPos(), false, false);
		const bool Critical = Distance < 200 || (pVictim && distance(pVictim->GetPos(), pZombie->GetPos()) < 130);
		if(Critical && !pZombie->IsFrozen() && HasAmmo(WEAPON_GRENADE))
		{
			Do(WEAPON_GRENADE, ToZombie - vec2(0, Distance / 8), 2.0f);
			return true;
		}
		// a cut at one that is close, but one dash is always left to get away
		if(Team && Distance < 200 && pCharacter->m_DartLeft > 1)
		{
			if(Do(WEAPON_HAMMER, ToZombie + pZombie->Velocity() * 4.0f, 1.0f))
				SAY(ClientId, s_apNinja, 0.15f);
			return true;
		}
		return false;
	}
	case EPlayerClass::Hero:
		// with several in the pocket one can go down right where the fight is
		if(Ready && Distance < 300 && CInfClassHuman::GetInstance(pCharacter)->TurretCount() > 1)
		{
			Do(WEAPON_HAMMER, ToZombie, 5.0f);
			return true;
		}
		return false;
	default:
		return false;
	}
}

// only weapons that hurt zombies: for some classes the laser or grenade builds things instead
int CBotManager::ChooseWeapon(CIcCharacter *pCharacter, float Distance) const
{
	const auto Ready = [&](int Weapon) { return pCharacter->HasWeapon(Weapon) && pCharacter->GetAmmo(static_cast<EWeapon>(Weapon)) != 0; };
	const EPlayerClass Class = pCharacter->GetPlayerClass();

	// for the other classes the hammer is an ability (see UseAbility), not a melee attack
	if(Distance < 60 && (Class == EPlayerClass::Medic || Class == EPlayerClass::Biologist))
		return WEAPON_HAMMER;
	if((Class == EPlayerClass::Sniper || Class == EPlayerClass::Looper || Class == EPlayerClass::Ninja) && Ready(WEAPON_LASER))
		return WEAPON_LASER;
	if(Class == EPlayerClass::Scientist && Distance > 200 && !pCharacter->HasSuperWeaponIndicator() && Ready(WEAPON_LASER))
		return WEAPON_LASER;
	if(Class == EPlayerClass::Hero)
	{
		if(Distance > 450 && Ready(WEAPON_LASER))
			return WEAPON_LASER;
		// a few grenades are kept for rocket jumps
		if(Distance > 180 && pCharacter->GetAmmo(static_cast<EWeapon>(WEAPON_GRENADE)) > 3)
			return WEAPON_GRENADE;
	}
	if(Distance < 300 && Ready(WEAPON_SHOTGUN))
		return WEAPON_SHOTGUN;
	if(Ready(WEAPON_GUN))
		return WEAPON_GUN;
	if(Class == EPlayerClass::Looper && Ready(WEAPON_GRENADE))
		return WEAPON_GRENADE;
	return -1; // out of ammo
}

void CBotManager::PlayHuman(int ClientId, CIcCharacter *pCharacter)
{
	SBot &Bot = m_aBots[ClientId];
	const int Now = Server()->Tick();
	const vec2 Pos = pCharacter->GetPos();
	CNetObj_PlayerInput &Input = Bot.m_Input;
	CIcCharacter *pZombie = FindClosest(ClientId, Pos, true, false);
	const float Distance = pZombie ? distance(Pos, pZombie->GetPos()) : 0;
	bool Visible = pZombie && !GameServer()->Collision()->IntersectLine(Pos, pZombie->GetPos());
	const bool Ninja = pCharacter->GetPlayerClass() == EPlayerClass::Ninja;

	// where to go: away from a close zombie, to the class goal, or to the real players
	Bot.m_NoClimb = Bot.m_ComboTick || pCharacter->PositionIsLocked() || (Visible && Distance < 500);
	// the closest one may be behind a wall while another one is in plain sight
	CIcCharacter *pTarget = PickTarget(ClientId, Pos);
	// a zombie has hooked us: that is felt, not seen
	CIcCharacter *pHooker = nullptr;
	for(int i = 0; i < MAX_CLIENTS && !pHooker; i++)
	{
		CIcCharacter *pOther = m_pController->GetCharacter(i);
		if(pOther && pOther->IsAlive() && pOther->IsInfected() && pOther->GetHookedPlayer() == ClientId)
			pHooker = pOther;
	}
	CIcCharacter *pAim = pHooker ? pHooker : pTarget ? pTarget : pZombie;
	const bool InSight = pHooker || pTarget;
	const float AimDistance = pAim ? distance(Pos, pAim->GetPos()) : 0;
	// a boomer has to be left behind long before he is in reach
	const bool Boomer = InSight && pAim->GetPlayerClass() == EPlayerClass::Boomer && !pAim->IsFrozen();
	// a ninja left on his own doesn't fight, he has the legs to get away
	const CIcCharacter *pNear = FindClosest(ClientId, Pos, false, false);
	const bool LoneNinja = Ninja && (!pNear || distance(Pos, pNear->GetPos()) > 400);
	const bool Crowd = Swarmed(ClientId, Pos);
	const bool Rushing = Visible && Distance < 460 && !pZombie->IsFrozen() && dot(pZombie->Velocity(), (Pos - pZombie->GetPos()) / maximum(Distance, 1.0f)) > 6;
	const bool Close = Crowd || Rushing || (Visible && Distance < 330) || (Boomer && AimDistance < 420) || (LoneNinja && Visible && Distance < 500);
	// it takes a moment to notice an enemy
	const bool Sight = InSight && AimDistance < 700;
	// somebody who ducked behind a corner for a second is not a surprise again
	if(Sight)
	{
		if(!Bot.m_SeenTick || Now > Bot.m_LostTick + Server()->TickSpeed() * 2)
			Bot.m_SeenTick = Now;
		Bot.m_LostTick = Now;
	}
	// no eyes in the back of the head: what comes from the other side takes longer
	float Reaction = ReactionTime(Bot);
	if(Sight && std::cos(std::atan2(pAim->GetPos().y - Pos.y, pAim->GetPos().x - Pos.x) - Bot.m_AimAngle) < -0.3f && AimDistance > 120)
		Reaction *= 1.8f;
	if(pHooker)
		Reaction = minimum(Reaction, 0.3f);
	const bool Noticed = Sight && Now - Bot.m_SeenTick >= (int)(Reaction * Server()->TickSpeed());

	bool Hooking = false;
	bool Placing = false; // the hero is putting down a turret
	bool HoldKatana = false; // a fleeing ninja keeps the sword out, ready to dash
	vec2 Goal;
	// nobody alone: the closest teammate is nearer than the camp
	CIcCharacter *pBuddy = FindClosest(ClientId, Pos, false, false);
	const float BuddyDistance = pBuddy ? distance(Pos, pBuddy->GetPos()) : 0;
	// the medic is of no use away from people
	const float Leash = pCharacter->GetPlayerClass() == EPlayerClass::Medic ? 180 : 300;
	const bool Alone = BuddyDistance > Leash && (!m_HasCamp || pCharacter->GetPlayerClass() == EPlayerClass::Medic || BuddyDistance < distance(Pos, m_Camp));
	CIcCharacter *pPatient = pCharacter->GetPlayerClass() == EPlayerClass::Medic ? FindPatient(ClientId, Pos) : nullptr;

	if(pHooker && distance(Pos, pHooker->GetPos()) > 90 && FindHoldPoint(Pos, pHooker->GetPos(), &Bot.m_Anchor))
	{
		// dragged away: grab the wall behind and pull the other way
		Input.m_Hook = 1;
		Input.m_Direction = pHooker->GetPos().x > Pos.x ? -1 : 1;
		Input.m_Jump = !Input.m_Jump;
		Bot.m_Route = 0;
		Bot.m_MoveStart = 0;
		Hooking = true;
	}
	else if(AvoidOwnBombs(ClientId, pCharacter, &Goal))
	{
		Hooking = Navigate(Bot, pCharacter, Goal, true);
	}
	else if(!pCharacter->PositionIsLocked() && (!Ninja || LoneNinja) && ((Noticed && Close) || Crowd || Now < Bot.m_EscapeUntil))
	{
		// pick the way out once and stick to it for a moment, no dithering
		if(Now >= Bot.m_EscapeUntil)
		{
			if(!EscapeSpot(Pos, &Bot.m_Escape))
				Bot.m_Escape = Pos + vec2(pZombie->GetPos().x > Pos.x ? -250.0f : 250.0f, -100);
			Bot.m_EscapeUntil = Now + Server()->TickSpeed() * (Crowd ? 3 : 3 / 2.0f);
		}
		// planning a climb takes the hands off the gun, only do it with some room
		Bot.m_NoClimb = Bot.m_NoClimb && Distance < 350;
		// the ninja dashes out of there, a fall gives the dash its speed
		const vec2 Out = normalize(Bot.m_Escape - Pos - vec2(0, 120));
		HoldKatana = Ninja && Noticed && Distance < 500 && pCharacter->m_DartLeft > 0;
		if(Ninja && Noticed && Distance < 320 && pCharacter->m_DartLeft > 0 && pCharacter->m_DartLifeSpan <= 0 && Now >= Bot.m_NextAbility &&
			!GameServer()->Collision()->IntersectLine(Pos, Pos + Out * 150.0f))
		{
			Placing = true;
			if(Use(Input, pCharacter, WEAPON_HAMMER, Out * 200.0f))
				Bot.m_NextAbility = Now + Server()->TickSpeed() / 2;
		}
		else
			Hooking = Navigate(Bot, pCharacter, Bot.m_Escape, false);
		if(distance(Pos, Bot.m_Escape) < 50)
			Bot.m_EscapeUntil = 0;
	}
	else if(pCharacter->GetPlayerClass() == EPlayerClass::Hero && !pCharacter->PositionIsLocked() && HeroErrand(ClientId, pCharacter, &Goal, &Placing))
	{
		if(!Placing)
			Hooking = Navigate(Bot, pCharacter, Goal, false);
	}
	else if(pPatient && !(Noticed && Distance < 200) && !Risky(ClientId, pCharacter, pPatient->GetPos()))
	{
		Hooking = Navigate(Bot, pCharacter, pPatient->GetPos(), false);
	}
	else if(Prepare(ClientId, pCharacter, &Goal, &Placing))
	{
		if(!Placing)
			Hooking = Navigate(Bot, pCharacter, Goal, false);
		else
			Idle(Bot);
	}
	else if((pCharacter->GetPlayerClass() == EPlayerClass::Engineer || pCharacter->GetPlayerClass() == EPlayerClass::Looper) && WallErrand(ClientId, pCharacter, &Goal, &Placing))
	{
		if(!Placing)
			Hooking = Navigate(Bot, pCharacter, Goal, false);
	}
	else if(Alone && !pCharacter->PositionIsLocked() && !Bot.m_ComboTick && !Risky(ClientId, pCharacter, pBuddy->GetPos()))
	{
		Bot.m_NoClimb = Bot.m_NoClimb && Distance < 250;
		Hooking = Navigate(Bot, pCharacter, pBuddy->GetPos(), false);
	}
	else if(m_HasCamp && distance(Pos, m_Camp) > 280 && !Risky(ClientId, pCharacter, m_Camp) && CampReachable(Bot, Pos))
	{
		// to the team; no time to plan jumps with a zombie on the heels
		Bot.m_NoClimb = Bot.m_NoClimb && Distance < 250;
		Hooking = Navigate(Bot, pCharacter, m_Camp, false);
	}
	else if(HumanGoal(ClientId, pCharacter, pZombie, &Goal) && !Risky(ClientId, pCharacter, Goal))
	{
		Hooking = Navigate(Bot, pCharacter, Goal, false);
	}
	else
	{
		CIcCharacter *pFriend = FindClosest(ClientId, Pos, false, true);
		Roam(ClientId, pCharacter, pFriend);
		Hooking = Bot.m_Input.m_Hook;
	}

	Dodge(Bot, pCharacter);

	// a boomer around: don't stand in one heap with a friend
	if(Boomer && AimDistance < 600 && pBuddy && BuddyDistance < 90 && !pHooker && !Bot.m_Climbing && !Bot.m_Input.m_Hook && pCharacter->IsGrounded())
		Input.m_Direction = pBuddy->GetPos().x > Pos.x ? -1 : 1;

	// a katana dash only goes on while the katana stays in hand
	if(Ninja && pCharacter->m_DartLifeSpan > 0)
	{
		Input.m_WantedWeapon = WEAPON_HAMMER + 1;
		return;
	}

	if(Bot.m_Climbing)
		return;

	// the hook needs the aim only to be thrown; once it is out, the hands are free to shoot
	if(Hooking && !Bot.m_ComboTick && !pCharacter->PositionIsLocked() && (!Noticed || !Bot.m_Sent.m_Hook || pCharacter->GetHookedPlayer() >= 0))
	{
		Input.m_TargetX = round_to_int(Bot.m_Anchor.x - Pos.x);
		Input.m_TargetY = round_to_int(Bot.m_Anchor.y - Pos.y);
		return;
	}

	// how far off the aim is, as an angle: a miss grows with the distance
	if(Now >= Bot.m_NextThink)
	{
		const float Error = (0.02f + (1.0f - Bot.m_Skill) * 0.11f) * (Bot.m_Mood == EMood::Focused ? 0.4f : Bot.m_Mood == EMood::Rage ? 2.0f : 1.0f);
		Bot.m_AimError = vec2((random_float() - 0.5f) * 2 * Error, 0);
		Bot.m_NextThink = Now + Server()->TickSpeed() * 2 / 5;
	}

	if(Placing)
		return;
	if(HoldKatana)
	{
		Input.m_WantedWeapon = WEAPON_HAMMER + 1;
		return;
	}

	// abilities are about who is coming, the gun is about who can be hit
	if(UseAbility(ClientId, pCharacter, Noticed ? pAim : nullptr, pZombie))
		return;

	if(!Noticed)
		return;

	vec2 ToZombie = pAim->GetPos() - Pos;
	const int Weapon = ChooseWeapon(pCharacter, AimDistance);
	if(Weapon == WEAPON_GRENADE)
		ToZombie.y -= AimDistance / 8; // it falls on the way
	// a fast target is harder to hit, nobody is a machine
	const float Angle = std::atan2(ToZombie.y, ToZombie.x) + Bot.m_AimError.x * (0.6f + minimum(length(pAim->Velocity()) / 12.0f, 1.2f));
	const vec2 Aim = direction(Angle) * AimDistance;
	Input.m_TargetX = round_to_int(Aim.x);
	Input.m_TargetY = round_to_int(Aim.y);
	Bot.m_Tracking = true;
	if(Weapon < 0)
		return;
	Input.m_WantedWeapon = Weapon + 1;
	// shoot only once the hand got there; a sniper takes a bit longer
	const int Pause = pCharacter->GetPlayerClass() == EPlayerClass::Sniper && Weapon == WEAPON_LASER ? 30 + (int)((1.0f - Bot.m_Skill) * 30) : 5 + (int)((1.0f - Bot.m_Skill) * 5);
	if(pCharacter->GetActiveWeapon() == Weapon && Now >= Bot.m_NextShot && absolute(std::remainder(Angle - Bot.m_AimAngle, 2 * pi)) < 0.07f + std::atan(28.0f / maximum(AimDistance, 1.0f)))
	{
		Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
		Bot.m_NextShot = Now + Pause;
	}
}
