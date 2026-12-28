// A boomer lets another zombie climb on its head and blows up: the friend flies
// up to humans who sit where nobody can walk to.
#include "bot_manager.h"

#include <base/math.h>
#include <engine/server.h>
#include <game/collision.h>
#include <game/server/gamecontext.h>
#include <game/server/infclass/entities/ic_character.h>
#include <game/server/infclass/ic_gamecontroller.h>

#include <iterator>

static const char *const s_apCall[] = {"jump on me!", "hop on, i launch you", "get on my head", "rocket service, hop in"};
static const char *const s_apAgree[] = {"ok!", "lets fly", "coming", "do it"};
static const char *const s_apRefuse[] = {"nah", "do it yourself", "not today", "i walk alone", "im not your rocket"};
static const char *const s_apFly[] = {"WEEEE", "im flyin", "incoming!!", "special delivery"};

void CBotManager::EndCombo(float Pause)
{
	m_Boomer = m_Jumper = -1;
	m_NextCombo = Server()->Tick() + (int)(Server()->TickSpeed() * Pause);
}

void CBotManager::UpdateCombo()
{
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	// real players too: they may ride a bot boomer
	auto AnyZombie = [&](int i) -> CIcCharacter * {
		CIcCharacter *pCharacter = m_pController->GetCharacter(i);
		return pCharacter && pCharacter->IsAlive() && pCharacter->IsInfected() && !pCharacter->IsFrozen() ? pCharacter : nullptr;
	};
	auto Zombie = [&](int i) { return m_aBots[i].m_Active ? AnyZombie(i) : nullptr; };

	if(m_Jumper >= 0)
	{
		if(m_LaunchTick)
		{
			if(!AnyZombie(m_Jumper) || Now > m_LaunchTick + TickSpeed * 3 / 2)
				EndCombo(8);
		}
		else if(AnyZombie(m_Jumper) && !Zombie(m_Boomer) && Now <= m_OnHeadTick + 2)
		{
			// the boomer went off under the jumper
			m_LaunchTick = Now;
			SAY(m_Jumper, s_apFly, 0.7f);
		}
		else if(!AnyZombie(m_Jumper) || !Zombie(m_Boomer) || Now > m_ComboStart + TickSpeed * 6)
			EndCombo(5);
		return;
	}
	if(Now < m_NextCombo || Now % (TickSpeed / 2) != 0)
		return;

	CCollision *pCollision = GameServer()->Collision();
	for(int b = 0; b < MAX_CLIENTS; b++)
	{
		CIcCharacter *pBoomer = Zombie(b);
		if(!pBoomer || pBoomer->GetPlayerClass() != EPlayerClass::Boomer || !pBoomer->IsGrounded())
			continue;
		const vec2 Pos = pBoomer->GetPos();

		// a player standing on the boomer's head is asking for a ride
		for(int j = 0; j < MAX_CLIENTS; j++)
		{
			CIcCharacter *pRider = Server()->ClientIsBot(j) ? nullptr : AnyZombie(j);
			if(pRider && absolute(pRider->GetPos().x - Pos.x) < 30 && pRider->GetPos().y < Pos.y - 20 && pRider->GetPos().y > Pos.y - 45)
			{
				m_Boomer = b;
				m_Jumper = j;
				m_ComboStart = Now;
				m_LaunchTick = 0;
				m_OnHeadTick = 0;
				return;
			}
		}

		// room to fly
		if(pCollision->IntersectLine(Pos, Pos + vec2(0, -160)))
			continue;

		// somebody is high above
		bool Above = false;
		for(int h = 0; h < MAX_CLIENTS && !Above; h++)
		{
			CIcCharacter *pHuman = m_pController->GetCharacter(h);
			if(!pHuman || !pHuman->IsAlive() || pHuman->IsInfected())
				continue;
			const vec2 Delta = pHuman->GetPos() - Pos;
			Above = Delta.y < -130 && Delta.y > -900 && absolute(Delta.x) < 450;
		}
		if(!Above)
			continue;

		for(int j = 0; j < MAX_CLIENTS; j++)
		{
			CIcCharacter *pJumper = Zombie(j);
			if(!pJumper || j == b || pJumper->GetPlayerClass() == EPlayerClass::Boomer ||
				distance(pJumper->GetPos(), Pos) > 400 || pCollision->IntersectLine(pJumper->GetPos(), Pos))
				continue;

			SAY(b, s_apCall, 0.8f);
			// bots in a bad temper don't want to play together
			const SBot &Jumper = m_aBots[j];
			const float Refuse = Jumper.m_Mood == EMood::Rage ? 0.7f : 0.05f + (1.0f - Jumper.m_Playful) * 0.25f;
			if(random_float() < Refuse)
			{
				SAY(j, s_apRefuse, 0.8f);
				m_NextCombo = Now + TickSpeed * 8;
				return;
			}
			SAY(j, s_apAgree, 0.4f);
			m_Boomer = b;
			m_Jumper = j;
			m_ComboStart = Now;
			m_LaunchTick = 0;
			m_OnHeadTick = 0;
			return;
		}
	}
}

// true if the bot is busy with the trick this tick
bool CBotManager::PlayCombo(int ClientId, CIcCharacter *pCharacter)
{
	if(m_Jumper < 0 || (ClientId != m_Jumper && ClientId != m_Boomer))
		return false;

	SBot &Bot = m_aBots[ClientId];
	CNetObj_PlayerInput &Input = Bot.m_Input;
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	const vec2 Pos = pCharacter->GetPos();
	Bot.m_MoveStart = 0;
	Bot.m_Candidate = -1;
	Input.m_Hook = 0;
	Input.m_Jump = 0;
	Input.m_Direction = 0;

	if(ClientId == m_Jumper && m_LaunchTick)
	{
		// in the air: steer to the victim, jump again at the top, grab on
		CIcCharacter *pHuman = FindClosest(ClientId, Pos, false, false);
		if(!pHuman)
			return false;
		const vec2 Delta = pHuman->GetPos() - Pos;
		Input.m_Direction = Delta.x > 0 ? 1 : -1;
		Input.m_Jump = Now > m_LaunchTick + TickSpeed / 3 && Delta.y < 0 && Now % 10 < 5;
		Input.m_Hook = length(Delta) < 370 && !GameServer()->Collision()->IntersectLine(Pos, pHuman->GetPos());
		Input.m_TargetX = round_to_int(Delta.x);
		Input.m_TargetY = round_to_int(Delta.y);
		if(length(Delta) < 70 && Now % 10 == 0)
			Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
		return true;
	}

	CIcCharacter *pOther = m_pController->GetCharacter(ClientId == m_Jumper ? m_Boomer : m_Jumper);
	if(!pOther)
		return false;
	const vec2 Delta = pOther->GetPos() - Pos;

	// the buttons here don't depend on the aim, so leave the mouse where it is
	Input.m_TargetX = round_to_int(std::cos(Bot.m_AimAngle) * 100);
	Input.m_TargetY = round_to_int(std::sin(Bot.m_AimAngle) * 100);

	if(ClientId == m_Jumper)
	{
		if(absolute(Delta.x) > 8)
			Input.m_Direction = Delta.x > 0 ? 1 : -1;
		// hop onto the head
		if(absolute(Delta.x) < 90 && Delta.y < 20 && pCharacter->IsGrounded())
			Input.m_Jump = Now % 10 < 5;
		return true;
	}

	// the boomer waits and goes off when the friend is right on top
	if(absolute(Delta.x) < 30 && Delta.y < -20 && Delta.y > -75)
	{
		Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
		Bot.m_WasAlive = false;
		m_OnHeadTick = Now;
	}
	return true;
}
