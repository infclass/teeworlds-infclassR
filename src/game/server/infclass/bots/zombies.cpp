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
	// two at once, or a loner; an angry boomer doesn't wait
	return Behind || NumClose >= 2 || (NumClose == 1 && (NumAround == 1 || m_aBots[ClientId].m_Mood == EMood::Rage));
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
	CIcCharacter *pTarget = Class == EPlayerClass::Ghoul ? FindFight(Pos) : FindClosest(ClientId, Pos, false, false);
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
	CIcCharacter *pFrozen = Class != EPlayerClass::Boomer && Distance > 120 ? FindFrozenFriend(ClientId, Pos) : nullptr;
	if(pFrozen)
	{
		Goal = pFrozen->GetPos();
		Direct = false;
	}
	else if(Class == EPlayerClass::Witch && Visible && Distance < 450)
	{
		// the others spawn next to the witch, it has to stay alive
		Goal = Distance < 300 ? Pos - vec2(Delta.x > 0 ? 250.0f : -250.0f, 50) : Pos;
		Direct = true;
	}
	else if(Class == EPlayerClass::Ghost && Distance > 160 && Distance < 500 && Visible)
	{
		Goal = pTarget->GetPos() + vec2(0, -96); // sneak in from above
	}
	else if(Class == EPlayerClass::Bat && Now < Bot.m_NextAbility)
	{
		Goal = pTarget->GetPos() + vec2(Delta.x > 0 ? -200.0f : 200.0f, -200); // bite and fly away
	}

	// a boomer doesn't need to get around a thin wall, standing next to it is enough
	if(Class == EPlayerClass::Boomer && !Visible && Distance < 500)
		BlastSpot(Pos, pTarget->GetPos(), &Goal);

	Bot.m_NoClimb = false;
	Navigate(Bot, pCharacter, Goal, Direct);
	if(Bot.m_Climbing && !(Class == EPlayerClass::Boomer && ShouldExplode(ClientId, Pos)))
		return;

	// a boomer running in does not care who aims at it
	if(Class != EPlayerClass::Boomer && Class != EPlayerClass::Witch)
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
	else if(Class == EPlayerClass::Spider && !Input.m_Hook && Distance < 600 && Now > Bot.m_HookUntil + TickSpeed && random_float() < 0.05f)
	{
		// spread the web: hook a wall or the ceiling and wait for someone to walk into it
		if(FindHookPoint(Pos, pTarget->GetPos(), &Bot.m_Anchor))
		{
			Bot.m_HookUntil = Now + TickSpeed * 2;
			Input.m_Hook = 1;
			SAY(ClientId, s_apSpider, 0.1f);
		}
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
		Input.m_TargetX = Input.m_Direction * 40;
		Input.m_TargetY = 100;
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
