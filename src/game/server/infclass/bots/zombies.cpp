#include "bot_manager.h"
#include "bot_util.h"

#include <engine/server.h>
#include <game/server/gamecontext.h>
#include <game/server/infclass/ic_gamecontroller.h>
#include <game/server/infclass/ic_player.h>

#include <iterator>

static const char *const s_apBoom[] = {"group hug!", "surprise!", "boom lol", "KAMIKAZE!!"};
static const char *const s_apUnfreeze[] = {"get up buddy", "no sleeping!"};
static const char *const s_apSpider[] = {"come into my web", "sticky business"};

// the human who has the most zombies and humans around, that's where the fight is
CIcCharacter *CBotManager::FindFight(vec2 From) const
{
	CIcCharacter *pBest = nullptr;
	int BestScore = 0;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		CIcCharacter *pHuman = m_pController->GetCharacter(i);
		if(!pHuman || !pHuman->IsAlive() || pHuman->IsInfected())
			continue;
		int Score = 1;
		for(int j = 0; j < MAX_CLIENTS; j++)
		{
			CIcCharacter *pOther = m_pController->GetCharacter(j);
			if(pOther && pOther->IsAlive() && distance(pOther->GetPos(), pHuman->GetPos()) < 300)
				Score++;
		}
		if(!pBest || Score > BestScore)
		{
			pBest = pHuman;
			BestScore = Score;
		}
	}
	return pBest;
}

// the one standing apart: easy to drag away or bite
CIcCharacter *CBotManager::FindPrey(vec2 From, EPlayerClass Hunter) const
{
	CIcCharacter *pBest = nullptr;
	float BestScore = 0;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		CIcCharacter *pHuman = m_pController->GetCharacter(i);
		if(!pHuman || !pHuman->IsAlive() || pHuman->IsInfected())
			continue;
		float Score = distance(From, pHuman->GetPos());
		for(int j = 0; j < MAX_CLIENTS; j++)
		{
			const CIcCharacter *pOther = m_pController->GetCharacter(j);
			if(j != i && pOther && pOther->IsAlive() && !pOther->IsInfected() && distance(pOther->GetPos(), pHuman->GetPos()) < 250)
				Score += 200;
		}
		// bats go for the snipers
		if(Hunter == EPlayerClass::Bat && pHuman->GetPlayerClass() == EPlayerClass::Sniper)
			Score -= 300;
		if(!pBest || Score < BestScore)
		{
			pBest = pHuman;
			BestScore = Score;
		}
	}
	return pBest;
}

// the middle of the biggest bunch of humans, if there is a bunch at all
CIcCharacter *CBotManager::FindCrowd(vec2 From) const
{
	CIcCharacter *pBest = nullptr;
	float BestScore = 0;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		CIcCharacter *pHuman = m_pController->GetCharacter(i);
		if(!pHuman || !pHuman->IsAlive() || pHuman->IsInfected())
			continue;
		int Friends = 0;
		for(int j = 0; j < MAX_CLIENTS; j++)
		{
			const CIcCharacter *pOther = m_pController->GetCharacter(j);
			Friends += j != i && pOther && pOther->IsAlive() && !pOther->IsInfected() && distance(pOther->GetPos(), pHuman->GetPos()) < 150;
		}
		const float Score = Friends * 400.0f - distance(From, pHuman->GetPos());
		if(Friends && (!pBest || Score > BestScore))
		{
			pBest = pHuman;
			BestScore = Score;
		}
	}
	return pBest;
}

// somewhere close to the fight that no human can see
bool CBotManager::HideSpot(vec2 From, vec2 Victim, vec2 *pSpot) const
{
	CCollision *pCollision = GameServer()->Collision();
	bool Found = false;
	float Best = 0;
	for(int Try = 0; Try < 60; Try++)
	{
		const vec2 Random = Victim + direction(random_float() * 2 * pi) * (250.0f + random_float() * 350.0f);
		const int x = (int)(Random.x / 32);
		const int y = (int)(Random.y / 32);
		const vec2 Spot(x * 32.0f + 16, y * 32.0f + 14);
		if(!IsFree(x, y) || !pCollision->CheckPoint(Spot + vec2(0, 32)))
			continue;
		bool Seen = false;
		for(int i = 0; i < MAX_CLIENTS && !Seen; i++)
		{
			const CIcCharacter *pHuman = m_pController->GetCharacter(i);
			Seen = pHuman && pHuman->IsAlive() && !pHuman->IsInfected() && distance(Spot, pHuman->GetPos()) < 700 &&
			       (distance(Spot, pHuman->GetPos()) < 200 || !pCollision->IntersectLine(Spot, pHuman->GetPos()));
		}
		const float Score = distance(From, Spot);
		if(!Seen && (!Found || Score < Best))
		{
			Found = true;
			Best = Score;
			*pSpot = Spot;
		}
	}
	return Found;
}

// a frozen teammate (usually an undead) that can be thawed with the hammer
CIcCharacter *CBotManager::FindFrozenFriend(int ClientId, vec2 From) const
{
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		CIcCharacter *pCharacter = m_pController->GetCharacter(i);
		if(i != ClientId && pCharacter && pCharacter->IsAlive() && pCharacter->IsInfected() && pCharacter->IsFrozen() &&
			distance(From, pCharacter->GetPos()) < 300)
			return pCharacter;
	}
	return nullptr;
}

// a boomer waits for a crowd instead of exploding next to the first human
bool CBotManager::ShouldExplode(int ClientId, vec2 Pos) const
{
	int NumClose = 0;
	int NumAround = 0;
	bool Behind = false; // behind a wall: no other way to get him
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		CIcCharacter *pCharacter = m_pController->GetCharacter(i);
		if(!pCharacter || !pCharacter->IsAlive() || pCharacter->IsInfected())
			continue;
		const float Distance = distance(Pos, pCharacter->GetPos());
		// the blast goes through thin walls and infects whoever it touches
		NumClose += Distance < 100;
		NumAround += Distance < 250;
		Behind |= Distance < 100 && GameServer()->Collision()->IntersectLine(Pos, pCharacter->GetPos());
	}
	// two at once, or a loner if there is no crowd to wait for; an angry or dying boomer doesn't wait
	const CIcCharacter *pSelf = m_pController->GetCharacter(ClientId);
	const bool Hurry = m_aBots[ClientId].m_Mood == EMood::Rage || (pSelf && pSelf->GetHealth() + pSelf->GetArmor() < 6);
	return Behind || NumClose >= 2 || (NumClose == 1 && (Hurry || (NumAround == 1 && !FindCrowd(Pos))));
}

// a place on this side of a wall from which the explosion still reaches the victim
bool CBotManager::BlastSpot(vec2 From, vec2 Victim, vec2 *pSpot) const
{
	CCollision *pCollision = GameServer()->Collision();
	const int VictimX = (int)(Victim.x / 32);
	const int VictimY = (int)(Victim.y / 32);
	bool Found = false;
	float Best = 0;
	for(int y = VictimY - 3; y <= VictimY + 3; y++)
	{
		for(int x = VictimX - 3; x <= VictimX + 3; x++)
		{
			const vec2 Spot(x * 32.0f + 16, y * 32.0f + 14);
			if(!IsFree(x, y) || !pCollision->CheckPoint(Spot + vec2(0, 32)) || distance(Spot, Victim) > 96 ||
				!pCollision->IntersectLine(Spot, Victim))
				continue;
			// on our side of the wall
			const float Distance = distance(From, Spot);
			if((!Found || Distance < Best) && !pCollision->IntersectLine(From, Spot))
			{
				Found = true;
				Best = Distance;
				*pSpot = Spot;
			}
		}
	}
	return Found;
}

void CBotManager::PlayZombie(int ClientId, CIcCharacter *pCharacter)
{
	SBot &Bot = m_aBots[ClientId];
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	const vec2 Pos = pCharacter->GetPos();
	const EPlayerClass Class = pCharacter->GetPlayerClass();
	CNetObj_PlayerInput &Input = Bot.m_Input;
	CIcCharacter *pTarget = nullptr;
	if(Class == EPlayerClass::Ghoul)
		pTarget = FindFight(Pos);
	else if(Class == EPlayerClass::Boomer)
		pTarget = FindCrowd(Pos);
	else if(Class == EPlayerClass::Smoker || Class == EPlayerClass::Bat || Class == EPlayerClass::Ghost)
		pTarget = FindPrey(Pos, Class);
	if(!pTarget)
		pTarget = FindClosest(ClientId, Pos, false, false);
	if(!pTarget)
	{
		Idle(Bot);
		return;
	}

	if(PlayCombo(ClientId, pCharacter))
	{
		Bot.m_ProgressTick = Now;
		return;
	}

	const bool Rage = Bot.m_Mood == EMood::Rage;
	const vec2 Delta = pTarget->GetPos() - Pos;
	const float Distance = length(Delta);
	const bool Visible = !GameServer()->Collision()->IntersectLine(Pos, pTarget->GetPos());

	// no progress for a long time: give up on this route and respawn (the witch keeps its distance on purpose)
	if(Visible || Class == EPlayerClass::Witch || Bot.m_BestDistance < 0 || Distance < Bot.m_BestDistance - 64)
	{
		Bot.m_BestDistance = Distance;
		Bot.m_ProgressTick = Now;
	}
	else if(Now > Bot.m_ProgressTick + TickSpeed * 15)
	{
		Bot.m_BestDistance = -1;
		Bot.m_WasAlive = false; // not a death to get upset about
		pCharacter->GetPlayer()->KillCharacter(WEAPON_SELF);
		return;
	}

	// where to go
	vec2 Goal = pTarget->GetPos();
	bool Direct = Visible && Distance < 250;
	CIcCharacter *pFrozen = Class != EPlayerClass::Boomer && Class != EPlayerClass::Witch && Distance > 120 ? FindFrozenFriend(ClientId, Pos) : nullptr;
	if(pFrozen)
	{
		Goal = pFrozen->GetPos();
		Direct = false;
	}
	else if(Class == EPlayerClass::Witch && Distance < 800)
	{
		// the others spawn next to the witch: hide close by and stay alive
		if(Now >= Bot.m_NextRoam)
		{
			Bot.m_NextRoam = Now + TickSpeed * (Visible ? 2 : 5);
			if(!HideSpot(Pos, pTarget->GetPos(), &Bot.m_Roam))
				Bot.m_Roam = Distance < 300 ? Pos - vec2(Delta.x > 0 ? 250.0f : -250.0f, 50) : Pos;
		}
		Goal = Bot.m_Roam;
		Direct = !GameServer()->Collision()->IntersectLine(Pos, Goal) && distance(Pos, Goal) < 250;
	}
	else if(Class == EPlayerClass::Ghost && Distance > 120 && Distance < 500 && Visible)
	{
		// invisible, round to the back of the one who looks the other way
		Goal = pTarget->GetPos() + vec2(pTarget->GetDirection().x > 0 ? -110.0f : 110.0f, -64);
	}
	else if(Class == EPlayerClass::Hunter && Distance > 180 && Distance < 500 && Visible)
	{
		Goal = pTarget->GetPos() + vec2(pTarget->GetDirection().x > 0 ? -64.0f : 64.0f, -140); // drop on him
	}
	else if(Class == EPlayerClass::Bat && Now < Bot.m_NextAbility)
	{
		Goal = pTarget->GetPos() + vec2(Delta.x > 0 ? -200.0f : 200.0f, -200); // bite and fly away
	}

	// a boomer doesn't need to get around a thin wall, standing next to it is enough
	if(Class == EPlayerClass::Boomer && !Visible && Distance < 500)
		BlastSpot(Pos, pTarget->GetPos(), &Goal);

	if(Class == EPlayerClass::Smoker && pCharacter->GetHookedPlayer() >= 0)
	{
		const CIcCharacter *pVictim = m_pController->GetCharacter(pCharacter->GetHookedPlayer());
		if(pVictim && !pVictim->IsInfected())
		{
			const CIcCharacter *pMate = FindClosest(pCharacter->GetHookedPlayer(), pVictim->GetPos(), false, false);
			const vec2 Team = pMate ? pMate->GetPos() : pVictim->GetPos() + (pVictim->GetPos() - Pos);
			Goal = Pos + vec2(Team.x > pVictim->GetPos().x ? -300.0f : 300.0f, 0);
			Direct = true;
			Bot.m_ProgressTick = Now;
		}
	}

	Bot.m_NoClimb = false;
	Navigate(Bot, pCharacter, Goal, Direct);
	if(Bot.m_Climbing && !(Class == EPlayerClass::Boomer && ShouldExplode(ClientId, Pos)))
		return;

	// a boomer running in does not care who aims at it
	// undead and voodoo go straight in, on the mines and under the guns
	if(Class != EPlayerClass::Boomer && Class != EPlayerClass::Witch && Class != EPlayerClass::Undead && Class != EPlayerClass::Voodoo)
		Dodge(Bot, pCharacter);

	// jumping tricks
	const bool WantsUp = Goal.y < Pos.y + 32;
	if((Class == EPlayerClass::Bat && WantsUp && Distance < 500) ||
		(Class == EPlayerClass::Hunter && Visible && Distance < 300) ||
		(Class == EPlayerClass::Boomer && Visible && Distance < 200))
	{
		if(Now >= Bot.m_NextJump)
		{
			Input.m_Jump = 1;
			Bot.m_NextJump = Now + TickSpeed / 4;
		}
	}

	// grabbing humans with the hook
	float GrabChance = Bot.m_Mood == EMood::Focused ? 0.1f : Rage ? 0.05f : 0.02f;
	float HoldTime = 0.7f;
	if(Class == EPlayerClass::Smoker || Class == EPlayerClass::Spider)
	{
		GrabChance = 0.3f; // their hook is their weapon
		HoldTime = 2.5f;
	}
	else if(Class == EPlayerClass::Boomer || Class == EPlayerClass::Witch || (Class == EPlayerClass::Ghost && Distance > 100))
		GrabChance = 0.0f;

	if(!Input.m_Hook && Visible && Distance > 90 && Distance < 370 && Now > Bot.m_HookUntil + TickSpeed / 5 && random_float() < GrabChance)
	{
		Bot.m_Anchor = pTarget->GetPos();
		Bot.m_HookUntil = Now + (int)(TickSpeed * HoldTime);
		Input.m_Hook = 1;
	}
	else if(Class == EPlayerClass::Spider && !Input.m_Hook && Distance > 200 && Distance < 650 && Now > Bot.m_HookUntil + TickSpeed && random_float() < 0.05f)
	{
		// hang under the ceiling on their way, or web a wall, and wait
		vec2 Ceiling;
		const bool Above = GameServer()->Collision()->IntersectLine(Pos, Pos - vec2(0, 350), nullptr, &Ceiling) && Pos.y - Ceiling.y > 100;
		if(Above)
			Bot.m_Anchor = Ceiling - vec2(0, 10);
		if(Above || FindHookPoint(Pos, pTarget->GetPos(), &Bot.m_Anchor))
		{
			Bot.m_HookUntil = Now + TickSpeed * 3;
			Input.m_Hook = 1;
			SAY(ClientId, s_apSpider, 0.1f);
		}
	}

	if(Class == EPlayerClass::Spider && Input.m_Hook && Distance > 200 && Bot.m_Anchor.y < Pos.y - 40 && std::abs(Bot.m_Anchor.x - Pos.x) < 40)
	{
		Input.m_Direction = 0; // just hang there
		Input.m_Jump = 0;
	}

	vec2 Aim = Input.m_Hook ? Bot.m_Anchor - Pos : Delta + Bot.m_AimError;
	if(Class == EPlayerClass::Spider)
		Input.m_WantedWeapon = 2; // web hook mode

	if(pFrozen && distance(Pos, pFrozen->GetPos()) < 70)
	{
		if(Use(Input, pCharacter, WEAPON_HAMMER, pFrozen->GetPos() - Pos))
			SAY(ClientId, s_apUnfreeze, 0.3f);
		return;
	}

	Input.m_TargetX = round_to_int(Aim.x);
	Input.m_TargetY = round_to_int(Aim.y);

	if(Class == EPlayerClass::Boomer)
	{
		// a kamikaze has only one attack
		if(ShouldExplode(ClientId, Pos))
		{
			SAY(ClientId, s_apBoom, 0.4f);
			Bot.m_WasAlive = false; // exploding is not a death to get upset about
			Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
		}
		return;
	}

	// the slug covers floors and walls with slime by holding fire
	if(Class == EPlayerClass::Slug && Distance > 90 && Distance < 700 && Now % (TickSpeed * 2) < TickSpeed / 2)
	{
		const int Turn = (Now / (TickSpeed * 2)) % 3;
		const int Side = Delta.x > 0 ? 1 : -1;
		Input.m_TargetX = Turn == 0 ? Input.m_Direction * 40 : Turn == 1 ? Side * 100 : Side * 40;
		Input.m_TargetY = Turn == 0 ? 100 : Turn == 1 ? -30 : -100;
		if(!(Input.m_Fire & 1))
			Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
		return;
	}

	const float Reach = Rage ? 110.0f : 70.0f; // in rage they swing too early
	if(Distance >= Reach)
		Bot.m_ReachTick = 0;
	else if(!Bot.m_ReachTick)
		Bot.m_ReachTick = Now;
	if(Distance < Reach && Now - Bot.m_ReachTick >= (int)(ReactionTime(Bot) * TickSpeed / 2))
	{
		Bot.m_ReachTick = 0;
		Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
		if(Class == EPlayerClass::Bat)
			Bot.m_NextAbility = Now + TickSpeed;
	}
}
