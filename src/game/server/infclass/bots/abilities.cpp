#include "bot_manager.h"

#include <base/math.h>
#include <engine/server.h>
#include <engine/shared/network.h>
#include <game/server/gamecontext.h>
#include <game/server/infclass/entities/engineer-wall.h>
#include <game/server/infclass/entities/ic_character.h>
#include <game/server/infclass/entities/soldier-bomb.h>
#include <game/server/infclass/ic_gamecontroller.h>
#include <game/server/infclass/ic_player.h>

#include <iterator>

static const char *const s_apWall[] = {"wall up!", "u shall not pass", "dont touch my wall. or do"};
static const char *const s_apBomb[] = {"bomb here, careful", "boom time", "stand back!"};
static const char *const s_apHeal[] = {"here, take armor", "doc is here", "stop dying pls"};

// press fire with the wanted weapon; false while the weapon is still being switched
static bool Use(CNetObj_PlayerInput &Input, CIcCharacter *pCharacter, int Weapon, vec2 Aim)
{
	Input.m_TargetX = round_to_int(Aim.x);
	Input.m_TargetY = round_to_int(Aim.y);
	Input.m_WantedWeapon = Weapon + 1;
	if(pCharacter->GetActiveWeapon() != Weapon || (Input.m_Fire & 1))
		return false;
	Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
	return true;
}

// bots prefer the classes they already know how to play
void CBotManager::ChooseClass(int ClientId, CIcPlayer *pPlayer)
{
	if(pPlayer->IsInfected())
	{
		if(m_pController->GetPlayerClassProbability(EPlayerClass::Boomer) > 0 && random_float() < 0.35f)
			pPlayer->SetClass(EPlayerClass::Boomer);
		return;
	}

	const EPlayerClass aKnown[] = {EPlayerClass::Engineer, EPlayerClass::Soldier, EPlayerClass::Medic};
	EPlayerClass Class = EPlayerClass::Invalid;
	const int First = random_int(0, (int)std::size(aKnown) - 1);
	for(int i = 0; i < (int)std::size(aKnown) && Class == EPlayerClass::Invalid; i++)
	{
		const EPlayerClass Candidate = aKnown[(First + i) % std::size(aKnown)];
		if(m_pController->GetPlayerClassAvailability(Candidate, pPlayer) == CLASS_AVAILABILITY::AVAILABLE)
			Class = Candidate;
	}
	if(Class == EPlayerClass::Invalid)
		Class = m_pController->ChooseHumanClass(pPlayer);

	pPlayer->CloseMapMenu();
	pPlayer->SetClass(Class);
}

// the teammate who needs armor the most urgently: the closest one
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

// class ability of a human bot; true if it used the controls this tick
bool CBotManager::UseAbility(int ClientId, CIcCharacter *pCharacter, CIcCharacter *pZombie)
{
	SBot &Bot = m_aBots[ClientId];
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	const vec2 Pos = pCharacter->GetPos();
	CNetObj_PlayerInput &Input = Bot.m_Input;
	const float Distance = pZombie ? distance(Pos, pZombie->GetPos()) : 10000.0f;
	CGameWorld *pWorld = pCharacter->GameWorld();

	switch(pCharacter->GetPlayerClass())
	{
	case EPlayerClass::Engineer:
	{
		// a vertical wall: first end on the ground, second end at the top of a jump
		if(Bot.m_WallTick)
		{
			const int Elapsed = Now - Bot.m_WallTick;
			Input.m_Direction = 0;
			Input.m_Hook = 0;
			Input.m_Jump = Elapsed > 2 && Elapsed < TickSpeed / 5;
			if(Elapsed >= TickSpeed * 2 / 5)
			{
				if(Use(Input, pCharacter, WEAPON_HAMMER, vec2(0, -100)) || Elapsed > TickSpeed)
				{
					Bot.m_WallTick = 0;
					Bot.m_NextAbility = Now + TickSpeed * 10;
					SAY(ClientId, s_apWall, 0.4f);
				}
			}
			else
				Input.m_WantedWeapon = WEAPON_HAMMER + 1;
			return true;
		}

		if(Now < Bot.m_NextAbility || !pCharacter->IsGrounded() || Distance < 150 || Distance > 700)
			return false;
		for(TEntityPtr<CEngineerWall> pWall = pWorld->FindFirst<CEngineerWall>(); pWall; ++pWall)
		{
			if(pWall->GetOwner() == ClientId && pWall->HasSecondPosition())
				return false;
		}
		if(Use(Input, pCharacter, WEAPON_HAMMER, vec2(0, -100)))
			Bot.m_WallTick = Now;
		return true;
	}
	case EPlayerClass::Soldier:
	{
		TEntityPtr<CSoldierBomb> pOwnBomb;
		for(TEntityPtr<CSoldierBomb> pBomb = pWorld->FindFirst<CSoldierBomb>(); pBomb; ++pBomb)
		{
			if(pBomb->GetOwner() == ClientId)
			{
				pOwnBomb = pBomb;
				break;
			}
		}

		if(Now < Bot.m_NextAbility)
			return false;

		if(!pOwnBomb)
		{
			if(Distance > 400)
				return false;
			if(Use(Input, pCharacter, WEAPON_HAMMER, pZombie->GetPos() - Pos))
			{
				Bot.m_NextAbility = Now + TickSpeed / 2;
				SAY(ClientId, s_apBomb, 0.3f);
			}
			return true;
		}

		// blow it up when a zombie walks into it
		const CIcCharacter *pNearBomb = FindClosest(ClientId, pOwnBomb->GetPos(), true, false);
		if(!pNearBomb || distance(pNearBomb->GetPos(), pOwnBomb->GetPos()) > 140)
			return false;
		if(Use(Input, pCharacter, WEAPON_HAMMER, pNearBomb->GetPos() - Pos))
			Bot.m_NextAbility = Now + TickSpeed / 2;
		return true;
	}
	case EPlayerClass::Medic:
	{
		CIcCharacter *pPatient = FindPatient(ClientId, Pos);
		if(!pPatient || Distance < 200 || Now < Bot.m_NextAbility)
			return false;
		const vec2 ToPatient = pPatient->GetPos() - Pos;
		const float Range = length(ToPatient);
		const bool Grenade = Range > 120 && Range < 350 && pCharacter->GetAmmo(static_cast<EWeapon>(WEAPON_GRENADE)) != 0 &&
				     !GameServer()->Collision()->IntersectLine(Pos, pPatient->GetPos());
		if(Range > 70 && !Grenade)
			return false; // still walking there
		// aim a bit higher, grenades fall
		if(Use(Input, pCharacter, Grenade ? WEAPON_GRENADE : WEAPON_HAMMER, ToPatient - vec2(0, Grenade ? Range / 8 : 0)))
		{
			Bot.m_NextAbility = Now + (Grenade ? TickSpeed * 2 : TickSpeed / 2);
			SAY(ClientId, s_apHeal, 0.25f);
		}
		return true;
	}
	default:
		return false;
	}
}

// a boomer waits for a crowd instead of exploding next to the first human
bool CBotManager::ShouldExplode(int ClientId, vec2 Pos) const
{
	int NumClose = 0;
	int NumAround = 0;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		CIcCharacter *pCharacter = m_pController->GetCharacter(i);
		if(!pCharacter || !pCharacter->IsAlive() || pCharacter->IsInfected())
			continue;
		const float Distance = distance(Pos, pCharacter->GetPos());
		NumClose += Distance < 90;
		NumAround += Distance < 250;
	}
	// two at once, or a loner; an angry boomer doesn't wait
	return NumClose >= 2 || (NumClose == 1 && (NumAround == 1 || m_aBots[ClientId].m_Mood == EMood::Rage));
}
