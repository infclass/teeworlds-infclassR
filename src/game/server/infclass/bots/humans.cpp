#include "bot_manager.h"
#include "bot_util.h"

#include <engine/server.h>
#include <game/server/gamecontext.h>
#include <game/server/infclass/entities/engineer-wall.h>
#include <game/server/infclass/entities/hero-flag.h>
#include <game/server/infclass/entities/looper-wall.h>
#include <game/server/infclass/entities/merc-bomb.h>
#include <game/server/infclass/entities/soldier-bomb.h>
#include <game/server/infclass/ic_gamecontroller.h>
#include <game/server/infclass/ic_player.h>

#include <iterator>

static const char *const s_apWall[] = {"wall up!", "u shall not pass", "dont touch my wall. or do"};
static const char *const s_apBomb[] = {"bomb here, careful", "boom time", "stand back!"};
static const char *const s_apHeal[] = {"here, take armor", "doc is here", "stop dying pls"};
static const char *const s_apMine[] = {"mine placed", "watch ur step zombies"};
static const char *const s_apSnipe[] = {"sniper mode", "dont move... jk, i wont", "got a nice view here"};
static const char *const s_apNinja[] = {"*ninja noises*", "u didnt see me", "slice!"};
static const char *const s_apFlag[] = {"going for my flag", "gifts incoming"};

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
	case EPlayerClass::Ninja:
		// the ninja hunts
		if(pZombie && distance(Pos, pZombie->GetPos()) < 700)
		{
			*pGoal = pZombie->GetPos();
			return true;
		}
		return false;
	default:
		return false;
	}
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
			Bot.m_NextAbility = Now + TickSpeed * 10;
			SAY(ClientId, s_apWall, 0.4f);
		}
		return true;
	}

	if(Now < Bot.m_NextAbility || !pCharacter->IsGrounded() || Distance < 150 || Distance > 700)
		return false;
	if(Use(Input, pCharacter, WEAPON_HAMMER, vec2(0, -100)))
		Bot.m_ComboTick = Now;
	return true;
}

// class ability of a human bot; true if it used the controls this tick
// pZombie is the closest zombie, only if it can be seen
bool CBotManager::UseAbility(int ClientId, CIcCharacter *pCharacter, CIcCharacter *pZombie)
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
		// blow it up when a zombie walks into it
		const CIcCharacter *pNearBomb = FindClosest(ClientId, pBomb->GetPos(), true, false);
		if(!pNearBomb || distance(pNearBomb->GetPos(), pBomb->GetPos()) > 140)
			return false;
		Do(WEAPON_HAMMER, ToZombie, 0.5f);
		return true;
	}
	case EPlayerClass::Medic:
	{
		CIcCharacter *pPatient = FindPatient(ClientId, Pos);
		if(!pPatient || Distance < 200 || !Ready)
			return false;
		const vec2 ToPatient = pPatient->GetPos() - Pos;
		const float Range = length(ToPatient);
		const bool Grenade = Range > 120 && Range < 350 && HasAmmo(WEAPON_GRENADE) &&
				     !GameServer()->Collision()->IntersectLine(Pos, pPatient->GetPos());
		if(Range > 70 && !Grenade)
			return false; // still walking there
		// aim a bit higher, grenades fall
		if(Do(Grenade ? WEAPON_GRENADE : WEAPON_HAMMER, ToPatient - vec2(0, Grenade ? Range / 8 : 0), Grenade ? 2.0f : 0.5f))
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
		if(Ready && Distance < 450)
		{
			if(Do(WEAPON_HAMMER, ToZombie, 4.0f))
				SAY(ClientId, s_apMine, 0.2f);
			return true;
		}
		return false;
	case EPlayerClass::Biologist:
		// the trap goes from the bot to the ceiling and eats the whole laser ammo
		if(Ready && Distance > 150 && Distance < 450 && HasAmmo(WEAPON_LASER))
		{
			if(Do(WEAPON_LASER, vec2(0, -100), 8.0f))
				SAY(ClientId, s_apMine, 0.3f);
			return true;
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
			// somebody is too close, get down
			if(Distance < 150)
				Do(WEAPON_HAMMER, ToZombie, 6.0f);
			else if(pZombie && Ready && HasAmmo(WEAPON_LASER))
				Do(WEAPON_LASER, ToZombie, 0.8f);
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
		if(Ready && pCharacter->IsGrounded() && Distance > 300 && Distance < 700)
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
		if(pNearBomb && distance(pNearBomb->GetPos(), pBomb->GetPos()) < 130 && ToBomb > pBomb->GetProximityRadius() + 20)
		{
			Do(WEAPON_HAMMER, ToZombie, 1.0f); // boom
			return true;
		}
		if(ToBomb <= pBomb->GetProximityRadius() && !pBomb->IsReadyToExplode() && Distance > 250)
		{
			Do(WEAPON_HAMMER, ToZombie, 0.4f); // charge it
			return true;
		}
		if(Distance > 150 && Distance < 350 && HasAmmo(WEAPON_GRENADE))
		{
			Do(WEAPON_GRENADE, ToZombie - vec2(0, Distance / 8), 3.0f);
			return true;
		}
		return false;
	}
	case EPlayerClass::Ninja:
		if(!Ready || Distance > 500)
			return false;
		if(Distance < 250)
		{
			if(Do(WEAPON_HAMMER, ToZombie, 1.0f)) // katana dash
				SAY(ClientId, s_apNinja, 0.15f);
			return true;
		}
		if(HasAmmo(WEAPON_GRENADE))
		{
			Do(WEAPON_GRENADE, ToZombie - vec2(0, Distance / 8), 1.5f); // flash
			return true;
		}
		return false;
	case EPlayerClass::Hero:
		// does nothing until the flag has granted a turret
		if(Ready && Distance < 400)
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
	if(Class == EPlayerClass::Scientist && Distance > 200 && Ready(WEAPON_LASER))
		return WEAPON_LASER;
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
	const bool Visible = pZombie && !GameServer()->Collision()->IntersectLine(Pos, pZombie->GetPos());
	const bool Ninja = pCharacter->GetPlayerClass() == EPlayerClass::Ninja;

	// where to go: away from a close zombie, to the class goal, or to the real players
	bool Hooking = false;
	vec2 Goal;
	if(Visible && Distance < 220 && !Ninja)
	{
		const float Side = pZombie->GetPos().x > Pos.x ? -1.0f : 1.0f;
		Hooking = Navigate(Bot, pCharacter, Pos + vec2(Side * 250, -100), true);
	}
	else if(HumanGoal(ClientId, pCharacter, pZombie, &Goal))
	{
		Hooking = Navigate(Bot, pCharacter, Goal, false);
	}
	else
	{
		CIcCharacter *pFriend = FindClosest(ClientId, Pos, false, true);
		if(!pFriend)
			pFriend = FindClosest(ClientId, Pos, false, false);
		if(pFriend && distance(Pos, pFriend->GetPos()) > 160)
			Hooking = Navigate(Bot, pCharacter, pFriend->GetPos(), false);
		else
			Idle(Bot);
	}

	// the hook needs the aim, unless a two-step ability is in progress
	if(Hooking && !Bot.m_ComboTick && !pCharacter->PositionIsLocked())
	{
		Input.m_TargetX = round_to_int(Bot.m_Anchor.x - Pos.x);
		Input.m_TargetY = round_to_int(Bot.m_Anchor.y - Pos.y);
		return;
	}

	if(Now >= Bot.m_NextThink)
	{
		const float Error = Bot.m_Mood == EMood::Focused ? 10.0f : Bot.m_Mood == EMood::Rage ? 160.0f : 60.0f;
		Bot.m_AimError = vec2(random_float() - 0.5f, random_float() - 0.5f) * Error;
		Bot.m_NextThink = Now + Server()->TickSpeed() / 3;
	}

	if(UseAbility(ClientId, pCharacter, Visible ? pZombie : nullptr))
		return;

	if(!Visible || Distance > 500)
		return;

	const vec2 Aim = pZombie->GetPos() - Pos + Bot.m_AimError;
	Input.m_TargetX = round_to_int(Aim.x);
	Input.m_TargetY = round_to_int(Aim.y);
	const int Weapon = ChooseWeapon(pCharacter, Distance);
	if(Weapon < 0)
		return;
	Input.m_WantedWeapon = Weapon + 1;
	if(pCharacter->GetActiveWeapon() == Weapon && Now % 5 == 0)
		Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
}
