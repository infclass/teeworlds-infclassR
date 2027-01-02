// What the human bots decide together: where to hold out and when to run.
#include "bot_manager.h"

#include <base/math.h>
#include <engine/server.h>
#include <engine/shared/config.h>
#include <game/collision.h>
#include <game/server/gamecontext.h>
#include <game/server/infclass/entities/ic_character.h>
#include <game/server/infclass/ic_gamecontroller.h>

#include <algorithm>
#include <iterator>

static const char *const s_apRetreat[] = {"fall back!", "RUN", "this place is lost, move", "new spot, follow me", "nope nope nope"};

// steps of a way that go up where there is nothing to jump from
int CBotManager::Climbs(const std::vector<int> &Path) const
{
	const int Width = GameServer()->Collision()->GetWidth();
	int Result = 0;
	for(int i = 1; i < (int)Path.size(); i++)
	{
		const int x = Path[i] % Width;
		const int y = Path[i] / Width;
		if(y < Path[i - 1] / Width && IsFree(x, y + 1) && IsFree(x, y + 2) && IsFree(x, y + 3) && IsFree(x, y + 4))
			Result++;
	}
	return Result;
}

// one of the hand-drawn places for this map: the good ones mostly, not always the same
bool CBotManager::PickPlanned(vec2 TeamCenter, const std::vector<vec2> &vZombies, vec2 *pCamp) const
{
	CCollision *pCollision = GameServer()->Collision();
	bool Found = false;
	float BestScore = 0;
	std::vector<int> Path;
	for(const SPlanCamp &Plan : m_vPlan)
	{
		const float Experience = CampExperience(Plan.m_Pos);
		if(Experience <= -5000.0f) // a player said no
			continue;
		FindPath(TeamCenter, Plan.m_Pos, Path);
		if(Path.empty())
			continue;
		float Score = (Plan.m_Good ? 1200.0f : 0.0f) + random_float() * 1100.0f + Experience - Path.size() * 3.0f - Climbs(Path) * 20.0f;
		for(const vec2 &Zombie : vZombies)
		{
			for(int Node : Path)
			{
				const vec2 Point((Node % pCollision->GetWidth()) * 32.0f + 16, (Node / pCollision->GetWidth()) * 32.0f + 16);
				if(distance(Point, Zombie) < 200)
				{
					Score -= 900;
					break;
				}
			}
		}
		if(!Found || Score > BestScore)
		{
			Found = true;
			BestScore = Score;
			*pCamp = Plan.m_Pos;
		}
	}
	return Found;
}

// far from where zombies come from and where they are now, not too far to get to
bool CBotManager::PickCamp(vec2 TeamCenter, vec2 *pCamp) const
{
	CCollision *pCollision = GameServer()->Collision();
	std::vector<vec2> vZombies;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CIcCharacter *pCharacter = m_pController->GetCharacter(i);
		if(pCharacter && pCharacter->IsAlive() && pCharacter->IsInfected())
			vZombies.push_back(pCharacter->GetPos());
	}

	// a player's own marks come before the drawn plan
	const bool Marked = std::any_of(m_vCampSpots.begin(), m_vCampSpots.end(), [](const SCampSpot &Spot) { return Spot.m_Mark > 0; });
	if(!Marked && PickPlanned(TeamCenter, vZombies, pCamp))
		return true;

	std::vector<std::pair<float, vec2>> vSpots;
	// while training, now and then try somewhere new whatever memory says
	const bool Explore = g_Config.m_InfBotTrain && random_float() < 0.35f;
	for(int Try = 0; Try < 3000 && vSpots.size() < 250; Try++)
	{
		const int x = random_int(1, pCollision->GetWidth() - 2);
		const int y = random_int(1, pCollision->GetHeight() - 2);
		const vec2 Spot(x * 32.0f + 16, y * 32.0f + 14);
		// a tee has to stand there
		if(!IsFree(x, y) || !IsFree(x, y - 1) || !pCollision->CheckPoint(Spot + vec2(0, 32)))
			continue;

		float FromSpawn = 1400;
		for(const vec2 &Spawn : m_pController->InfectedSpawns())
			FromSpawn = minimum(FromSpawn, distance(Spot, Spawn));
		if(FromSpawn < 500 || NearInfection(Spot, 12)) // never camp at the zombie spawn
			continue;
		const float Experience = Explore ? 0.0f : CampExperience(Spot);
		float FromZombie = 900;
		for(const vec2 &Zombie : vZombies)
			FromZombie = minimum(FromZombie, distance(Spot, Zombie));

		float Score = FromSpawn + FromZombie - distance(Spot, TeamCenter) * 0.4f;
		// floor to back off along: a hole with one way in is a trap
		int Room = 0;
		for(int Side = -1; Side <= 1; Side += 2)
		{
			for(int Step = 1; Step <= 8 && IsFree(x + Side * Step, y) && pCollision->CheckPoint(Spot + vec2(Side * Step * 32.0f, 32)); Step++)
				Room++;
		}
		Score += minimum(Room, 10) * 30.0f;
		vSpots.emplace_back(Score + Experience, Spot);
	}
	for(const SCampSpot &Known : m_vCampSpots)
	{
		if(Explore || Known.m_Mark < 0)
			continue;
		float FromZombie = 900;
		for(const vec2 &Zombie : vZombies)
			FromZombie = minimum(FromZombie, distance(Known.m_Pos, Zombie));
		// judged like a spot found just now, well away from the spawn
		vSpots.emplace_back(900.0f + FromZombie - distance(Known.m_Pos, TeamCenter) * 0.4f + CampExperience(Known.m_Pos), Known.m_Pos);
	}
	// the player's marks, when a map has any, are the only places to camp
	if(Marked)
	{
		vSpots.clear();
		for(const SCampSpot &Known : m_vCampSpots)
		{
			if(Known.m_Mark <= 0)
				continue;
			float FromZombie = 900;
			for(const vec2 &Zombie : vZombies)
				FromZombie = minimum(FromZombie, distance(Known.m_Pos, Zombie));
			vSpots.emplace_back(900.0f + FromZombie - distance(Known.m_Pos, TeamCenter) * 0.4f + CampExperience(Known.m_Pos), Known.m_Pos);
		}
	}
	std::sort(vSpots.begin(), vSpots.end(), [](const auto &a, const auto &b) { return a.first > b.first; });

	// the best one we can walk to without going through the zombies
	bool Found = false;
	float BestScore = 0;
	std::vector<int> Path;
	for(int i = 0; i < minimum((int)vSpots.size(), 12); i++)
	{
		FindPath(TeamCenter, vSpots[i].second, Path);
		if(Path.empty())
			continue;
		float Score = vSpots[i].first - Path.size() * 8.0f - Climbs(Path) * 40.0f - (Climbs(Path) > 3 ? 1500.0f : 0.0f);

		// a camp zombies can't get to is no game: the way from their spawn has to be a walk, not alpinism
		if(!m_pController->InfectedSpawns().empty())
		{
			std::vector<int> FromSpawnPath;
			FindPath(m_pController->InfectedSpawns()[0], vSpots[i].second, FromSpawnPath);
			if(FromSpawnPath.empty())
				continue;
			Score -= Climbs(FromSpawnPath) * 60.0f;
		}
		for(const vec2 &Zombie : vZombies)
		{
			for(int Node : Path)
			{
				const vec2 Point((Node % pCollision->GetWidth()) * 32.0f + 16, (Node / pCollision->GetWidth()) * 32.0f + 16);
				if(distance(Point, Zombie) < 200)
				{
					Score -= 400;
					break;
				}
			}
		}
		if(!Found || Score > BestScore)
		{
			Found = true;
			BestScore = Score;
			*pCamp = vSpots[i].second;
		}
	}
	return Found;
}

void CBotManager::UpdateTeam()
{
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();

	std::vector<CIcCharacter *> vHumans;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		CIcCharacter *pCharacter = m_pController->GetCharacter(i);
		if(!pCharacter || !pCharacter->IsAlive() || pCharacter->IsInfected())
			continue;
		vHumans.push_back(pCharacter);
	}
	const int NumLost = maximum(0, m_NumHumans - (int)vHumans.size());
	const bool Lost = NumLost > 0;
	m_NumHumans = vHumans.size();
	if(vHumans.empty())
		return;

	bool Infection = false;
	for(int i = 0; i < MAX_CLIENTS && !Infection; i++)
	{
		const CIcCharacter *pCharacter = m_pController->GetCharacter(i);
		Infection = pCharacter && pCharacter->IsAlive() && pCharacter->IsInfected();
	}
	// the round is over: next time think again where to go
	if(m_WasInfection && !Infection)
		m_HasCamp = false;
	m_WasInfection = Infection;

	int Zombies = 0;
	int Defenders = 0;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CIcCharacter *pCharacter = m_pController->GetCharacter(i);
		if(!pCharacter || !pCharacter->IsAlive() || !m_HasCamp || distance(pCharacter->GetPos(), m_Camp) > 380)
			continue;
		if(pCharacter->IsInfected())
			Zombies += !pCharacter->IsInvisible();
		else
			Defenders++;
	}
	if(Infection)
		LearnCamp(Defenders, NumLost, Zombies);
	const bool Overrun = Zombies >= 2 && (Zombies * 3 >= Defenders * 2 || (Lost && Zombies >= Defenders / 2));

	// a player has called them over with !here, and the place is not falling
	const bool Retreating = m_RetreatTick && Now < m_RetreatTick + TickSpeed * 12;
	if(Now < m_CallUntil && !Overrun && !Retreating)
	{
		m_Camp = m_CallPos;
		m_HasCamp = true;
		return;
	}
	if(m_HasCamp && !(Overrun && Now > m_CampTick + TickSpeed * 3))
		return;

	// the middle of the team: whoever has the most friends around
	const CIcCharacter *pCenter = vHumans[0];
	int Most = -1;
	for(const CIcCharacter *pHuman : vHumans)
	{
		const int Friends = std::count_if(vHumans.begin(), vHumans.end(), [&](const CIcCharacter *pOther) { return distance(pOther->GetPos(), pHuman->GetPos()) < 400; });
		if(Friends > Most)
		{
			Most = Friends;
			pCenter = pHuman;
		}
	}

	vec2 Camp;
	if(!PickCamp(pCenter->GetPos(), &Camp))
		return;
	if(m_HasCamp)
	{
		m_RetreatTick = Now;
		for(const CIcCharacter *pHuman : vHumans)
		{
			if(Server()->ClientIsBot(pHuman->GetCid()))
			{
				SAY(pHuman->GetCid(), s_apRetreat, 1.0f);
				break;
			}
		}
	}
	m_Camp = Camp;
	m_HasCamp = true;
	m_CampTick = Now;
}
