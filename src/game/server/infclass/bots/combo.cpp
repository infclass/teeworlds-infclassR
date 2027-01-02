// A boomer lets another zombie climb on its head and blows up: the friend flies
// up to humans who sit where nobody can walk to. Bots agree on it among
// themselves; a real boomer is asked and answers with a heart.
#include "bot_manager.h"

#include <base/math.h>
#include <engine/server.h>
#include <game/collision.h>
#include <game/server/gamecontext.h>
#include <game/server/infclass/entities/ic_character.h>
#include <game/server/infclass/ic_gamecontroller.h>
#include <game/server/player.h>

#include <algorithm>
#include <iterator>

static const char *const s_apCall[] = {"jump on me!", "hop on, i launch you", "get on my head", "rocket service, hop in"};
static const char *const s_apAgree[] = {"ok!", "lets fly", "coming", "do it"};
static const char *const s_apRefuse[] = {"nah", "do it yourself", "not today", "i walk alone", "im not your rocket"};
static const char *const s_apAsk[] = {"launch me? send a <3", "boom me up there? <3 if yes", "can i ride you? send a heart"};
static const char *const s_apReady[] = {"thx! boom when ready", "im on, do it", "3.. 2.. 1.. you press"};
static const char *const s_apComing[] = {"omw! jump on my head", "coming, get on me", "ok ok, hop on"};
static const char *const s_apNoRide[] = {"nah, not now", "busy being angry"};
static const char *const s_apFly[] = {"WEEEE", "im flyin", "incoming!!", "special delivery"};

void CBotManager::EndCombo(float Pause)
{
	m_Boomer = m_Jumper = -1;
	m_AskTick = 0;
	m_Agreed = false;
	m_Requested = false;
	m_LaunchVel = vec2(0, 0);
	m_aExtra[0] = m_aExtra[1] = -1;
	m_ReadyTick = 0;
	m_NextCombo = Server()->Tick() + (int)(Server()->TickSpeed() * Pause);
}

bool CBotManager::HumanAbove(vec2 From) const
{
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CIcCharacter *pHuman = m_pController->GetCharacter(i);
		if(!pHuman || !pHuman->IsAlive() || pHuman->IsInfected())
			continue;
		const vec2 Delta = pHuman->GetPos() - From;
		if(Delta.y < -100 && Delta.y > -1000 && absolute(Delta.x) < 600)
			return true;
	}
	return false;
}

bool CBotManager::IsExtraRider(int ClientId) const
{
	return ClientId == m_aExtra[0] || ClientId == m_aExtra[1];
}

// the nearest place to stand from which a boom flight ends at some human up there
bool CBotManager::FindLaunchSpot(vec2 From, vec2 *pSpot, vec2 *pTarget, vec2 *pVel) const
{
	CCollision *pCollision = GameServer()->Collision();
	*pVel = vec2(0, 0);
	*pTarget = vec2(0, 0);

	// places the players marked come first, their word is enough
	float BestMark = 1000;
	for(const vec2 &Mark : m_vMarks)
	{
		if(distance(From, Mark) >= BestMark)
			continue;
		if(HumanAbove(Mark))
		{
			BestMark = distance(From, Mark);
			*pSpot = Mark;
		}
	}
	if(BestMark < 1000)
		return true;

	// then the worked out ones, if somebody is where that flight ends
	float BestPlan = 1600;
	for(const SPlanBoom &Boom : m_vBooms)
	{
		if(distance(From, Boom.m_Spot) >= BestPlan)
			continue;
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			const CIcCharacter *pHuman = m_pController->GetCharacter(i);
			if(!pHuman || !pHuman->IsAlive() || pHuman->IsInfected() || distance(pHuman->GetPos(), Boom.m_Target) > 400)
				continue;
			BestPlan = distance(From, Boom.m_Spot);
			*pSpot = Boom.m_Spot;
			*pTarget = Boom.m_Target;
			*pVel = Boom.m_Vel;
			break;
		}
	}
	if(BestPlan < 1600)
		return true;

	const int FromX = (int)(From.x / 32);
	const int FromY = (int)(From.y / 32);
	for(int Step = 0; Step <= 24; Step++)
	{
		const int x = FromX + (Step % 2 ? -1 : 1) * ((Step + 1) / 2);
		for(int y = FromY - 3; y <= FromY + 3; y++)
		{
			const vec2 Spot(x * 32.0f + 16, y * 32.0f + 14);
			if(!IsFree(x, y) || !pCollision->CheckPoint(Spot + vec2(0, 32)) || pCollision->IntersectLine(Spot, Spot + vec2(0, -160)))
				continue;
			for(int i = 0; i < MAX_CLIENTS; i++)
			{
				const CIcCharacter *pHuman = m_pController->GetCharacter(i);
				if(!pHuman || !pHuman->IsAlive() || pHuman->IsInfected())
					continue;
				const vec2 Delta = pHuman->GetPos() - Spot;
				if(Delta.y > -130 || Delta.y < -900 || absolute(Delta.x) > 450)
					continue;
				// straight up, then over to the victim
				const vec2 Top(Spot.x, pHuman->GetPos().y - 48);
				if(!pCollision->IntersectLine(Spot, Top) && !pCollision->IntersectLine(Top, pHuman->GetPos()))
				{
					*pSpot = Spot;
					return true;
				}
			}
		}
	}
	return false;
}

// a bot comes to a real boomer and asks for a ride
void CBotManager::AskPlayerForRide(int Boomer)
{
	const vec2 Pos = m_pController->GetCharacter(Boomer)->GetPos();
	const bool Marked = std::any_of(m_vMarks.begin(), m_vMarks.end(), [&](const vec2 &Mark) { return distance(Mark, Pos) < 100; });
	const SPlanBoom *pPlanned = nullptr;
	for(const SPlanBoom &Boom : m_vBooms)
	{
		if(distance(Pos, Boom.m_Spot) < 80)
			pPlanned = &Boom;
	}
	if(!pPlanned && (!HumanAbove(Pos) || (!Marked && GameServer()->Collision()->IntersectLine(Pos, Pos + vec2(0, -96)))))
		return;

	int Best = -1;
	float BestDistance = 700;
	for(int j = 0; j < MAX_CLIENTS; j++)
	{
		const CIcCharacter *pJumper = m_aBots[j].m_Active ? m_pController->GetCharacter(j) : nullptr;
		if(!pJumper || !pJumper->IsAlive() || !pJumper->IsInfected() || pJumper->IsFrozen() ||
			pJumper->GetPlayerClass() == EPlayerClass::Boomer || m_aBots[j].m_Mood == EMood::Rage)
			continue;
		const float Distance = distance(Pos, pJumper->GetPos());
		if(Distance < BestDistance)
		{
			Best = j;
			BestDistance = Distance;
		}
	}
	if(Best < 0)
		return;

	m_Boomer = Boomer;
	m_Jumper = Best;
	if(pPlanned)
	{
		m_LaunchTarget = pPlanned->m_Target;
		m_LaunchVel = pPlanned->m_Vel;
	}
	m_ComboStart = m_AskTick = Server()->Tick();
	m_Agreed = false;
	m_LaunchTick = 0;
	m_OnHeadTick = 0;
	m_aBots[Best].m_NextChat = 0; // the question has to be heard
	TELL(Best, s_apAsk);
	GameServer()->SendEmoticon(Best, EMOTICON_QUESTION);
}

// "pls launch" in chat: the nearest bot boomer drops what it does and comes
void CBotManager::AnswerLaunchRequests()
{
	const int Now = Server()->Tick();
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CPlayer *pPlayer = GameServer()->m_apPlayers[i];
		if(!pPlayer || Server()->ClientIsBot(i) || pPlayer->m_LaunchRequestTick <= m_aAnswered[i])
			continue;
		m_aAnswered[i] = pPlayer->m_LaunchRequestTick;

		const CIcCharacter *pRider = m_pController->GetCharacter(i);
		if(!pRider || !pRider->IsAlive() || !pRider->IsInfected())
			continue;

		int Best = -1;
		float BestDistance = 0;
		for(int b = 0; b < MAX_CLIENTS; b++)
		{
			const CIcCharacter *pBoomer = m_aBots[b].m_Active ? m_pController->GetCharacter(b) : nullptr;
			if(!pBoomer || !pBoomer->IsAlive() || !pBoomer->IsInfected() || pBoomer->IsFrozen() || pBoomer->GetPlayerClass() != EPlayerClass::Boomer)
				continue;
			const float Distance = distance(pRider->GetPos(), pBoomer->GetPos());
			if(Best < 0 || Distance < BestDistance)
			{
				Best = b;
				BestDistance = Distance;
			}
		}
		if(Best < 0)
		{
			GameServer()->SendChatTarget(i, "No boomer bot is alive right now");
			continue;
		}

		m_aBots[Best].m_NextChat = 0; // the player is waiting for an answer
		if(m_aBots[Best].m_Mood == EMood::Rage && random_float() < 0.5f)
		{
			TELL(Best, s_apNoRide);
			continue;
		}
		TELL(Best, s_apComing);
		GameServer()->SendEmoticon(Best, EMOTICON_HEARTS);
		m_Boomer = Best;
		m_Jumper = i;
		m_Requested = true;
		m_AskTick = 0;
		m_LaunchSpot = pRider->GetPos();
		m_ComboStart = Now;
		m_LaunchTick = 0;
		m_OnHeadTick = 0;
	}
}

void CBotManager::UpdateCombo()
{
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	// real players too: they may ride a bot boomer or be one
	auto AnyZombie = [&](int i) -> CIcCharacter * {
		CIcCharacter *pCharacter = m_pController->GetCharacter(i);
		return pCharacter && pCharacter->IsAlive() && pCharacter->IsInfected() && !pCharacter->IsFrozen() ? pCharacter : nullptr;
	};
	auto Zombie = [&](int i) { return m_aBots[i].m_Active ? AnyZombie(i) : nullptr; };

	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		CPlayer *pPlayer = GameServer()->m_apPlayers[i];
		const CIcCharacter *pCharacter = m_pController->GetCharacter(i);
		if(m_Jumper < 0 && pPlayer && !Server()->ClientIsBot(i) && pCharacter && pCharacter->IsAlive() && pCharacter->GetPlayerClass() == EPlayerClass::Boomer &&
			pPlayer->m_LastEmoticon == EMOTICON_HEARTS && pPlayer->m_LastEmote == Now - 1)
		{
			AskPlayerForRide(i);
			if(m_Jumper >= 0)
			{
				m_Agreed = true;
				GameServer()->SendEmoticon(m_Jumper, EMOTICON_HEARTS);
			}
		}
	}

	AnswerLaunchRequests();

	if(m_Jumper >= 0)
	{
		const CPlayer *pBoomerPlayer = GameServer()->m_apPlayers[m_Boomer];
		if(m_LaunchTick)
		{
			if(!AnyZombie(m_Jumper) || Now > m_LaunchTick + TickSpeed * 3 / 2)
				EndCombo(8);
		}
		else if(AnyZombie(m_Jumper) && !AnyZombie(m_Boomer) && Now <= m_OnHeadTick + 5)
		{
			// the boomer went off under the jumper
			m_LaunchTick = Now;
			SAY(m_Jumper, s_apFly, 0.7f);
			// standing inside each other the blast would throw sideways: send the rider up
			CIcCharacter *pRider = m_pController->GetCharacter(m_Jumper);
			if(length(m_LaunchVel) > 0)
			{
				// everybody who made it onto the boomer flies
				for(int Id : {m_Jumper, m_aExtra[0], m_aExtra[1]})
				{
					CIcCharacter *pFlyer = Id >= 0 ? AnyZombie(Id) : nullptr;
					if(pFlyer && distance(pFlyer->GetPos(), m_LaunchSpot) < 80)
						pFlyer->SetVelocity(m_LaunchVel);
				}
			}
			else if(pRider && m_OnHeadInside)
				pRider->SetVelocity(vec2(pRider->Velocity().x * 0.15f, -maximum(length(pRider->Velocity()), 30.0f)));
		}
		else if(!(m_Requested ? AnyZombie(m_Jumper) : Zombie(m_Jumper)) || !AnyZombie(m_Boomer) || Now > m_ComboStart + TickSpeed * (m_Requested ? 25 : length(m_LaunchVel) > 0 ? 22 : 12))
			EndCombo(m_AskTick ? 20 : 5);
		else if(m_AskTick && !m_Agreed && pBoomerPlayer && pBoomerPlayer->m_LastEmoticon == EMOTICON_HEARTS && pBoomerPlayer->m_LastEmote >= m_AskTick)
		{
			m_Agreed = true;
			m_ComboStart = Now;
			m_aBots[m_Jumper].m_NextChat = 0;
			TELL(m_Jumper, s_apReady);
			GameServer()->SendEmoticon(m_Jumper, EMOTICON_HEARTS);
		}
		return;
	}
	if(Now < m_NextCombo || Now % (TickSpeed / 2) != 0)
		return;

	CCollision *pCollision = GameServer()->Collision();
	for(int b = 0; b < MAX_CLIENTS; b++)
	{
		CIcCharacter *pBoomer = AnyZombie(b);
		if(!pBoomer || pBoomer->GetPlayerClass() != EPlayerClass::Boomer || !pBoomer->IsGrounded())
			continue;
		const vec2 Pos = pBoomer->GetPos();

		if(!Server()->ClientIsBot(b))
		{
			AskPlayerForRide(b);
			if(m_Jumper >= 0)
				return;
			continue;
		}

		// a player standing on the boomer's head is asking for a ride
		for(int j = 0; j < MAX_CLIENTS; j++)
		{
			CIcCharacter *pRider = Server()->ClientIsBot(j) ? nullptr : AnyZombie(j);
			if(pRider && distance(pRider->GetPos(), Pos) < 24 && length(pRider->Velocity()) < 1)
			{
				m_Boomer = b;
				m_Jumper = j;
				m_LaunchSpot = Pos;
				m_ComboStart = Now;
				m_LaunchTick = 0;
				m_OnHeadTick = 0;
				return;
			}
		}

		vec2 Spot, Target, Vel;
		if(!FindLaunchSpot(Pos, &Spot, &Target, &Vel))
			continue;
		std::vector<int> Path;
		FindPath(Pos, Spot, Path);
		if(distance(Pos, Spot) > 48 && (Path.empty() || Path.size() > (length(Vel) > 0 ? 150u : 80u)))
			continue;

		for(int j = 0; j < MAX_CLIENTS; j++)
		{
			CIcCharacter *pJumper = Zombie(j);
			if(!pJumper || j == b || pJumper->GetPlayerClass() == EPlayerClass::Boomer ||
				distance(pJumper->GetPos(), Spot) > 500 || pCollision->IntersectLine(pJumper->GetPos(), Pos))
				continue;

			SAY(b, s_apCall, 0.8f);
			GameServer()->SendEmoticon(b, EMOTICON_EXCLAMATION);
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
			m_LaunchSpot = Spot;
			m_LaunchTarget = Target;
			m_LaunchVel = Vel;
			m_ComboStart = Now;
			m_LaunchTick = 0;
			m_OnHeadTick = 0;
			m_ReadyTick = 0;
			m_aExtra[0] = m_aExtra[1] = -1;
			// one boom can send a whole bunch: call more who are near
			if(length(Vel) > 0)
			{
				int Num = 0;
				for(int e = 0; e < MAX_CLIENTS && Num < 2; e++)
				{
					CIcCharacter *pMore = Zombie(e);
					if(!pMore || e == b || e == j || pMore->GetPlayerClass() == EPlayerClass::Boomer || m_aBots[e].m_Mood == EMood::Rage ||
						distance(pMore->GetPos(), Spot) > 450 || random_float() < 0.3f)
						continue;
					m_aExtra[Num++] = e;
					SAY(e, s_apAgree, 0.2f);
				}
			}
			return;
		}
	}
}

// true if the bot is busy with the trick this tick
bool CBotManager::PlayCombo(int ClientId, CIcCharacter *pCharacter)
{
	if(m_Jumper < 0 || (ClientId != m_Jumper && ClientId != m_Boomer && !IsExtraRider(ClientId)))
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

	const bool Rider = ClientId != m_Boomer;
	if(Rider && m_LaunchTick)
	{
		// in the air: steer to the victim, jump again at the top, grab on
		CIcCharacter *pHuman = FindClosest(ClientId, Pos, false, false);
		if(!pHuman)
			return false;
		const vec2 Delta = pHuman->GetPos() - Pos;
		const bool Planned = length(m_LaunchVel) > 0;
		// a worked out flight is flown as worked out: towards its end, second jump at the top
		const vec2 Toward = Planned && distance(Pos, m_LaunchTarget) > 250 ? m_LaunchTarget - Pos : Delta;
		Input.m_Direction = Toward.x > 0 ? 1 : -1;
		Input.m_Jump = Now > m_LaunchTick + TickSpeed / 3 && Toward.y < 0 && (!Planned || pCharacter->Velocity().y >= 0) && Now % 10 < 5;
		Input.m_Hook = length(Delta) < 370 && !GameServer()->Collision()->IntersectLine(Pos, pHuman->GetPos());
		Input.m_TargetX = round_to_int(Delta.x);
		Input.m_TargetY = round_to_int(Delta.y);
		if(length(Delta) < 70 && Now % 10 == 0)
			Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
		return true;
	}

	CIcCharacter *pOther = m_pController->GetCharacter(Rider ? m_Boomer : m_Jumper);
	if(!pOther)
		return false;
	const vec2 Delta = pOther->GetPos() - Pos;

	if(ClientId == m_Boomer)
	{
		// whoever called is followed around until he is on top
		const bool OnTop = absolute(Delta.x) < 30 && Delta.y < -12 && Delta.y > -75;
		if(m_Requested)
			m_LaunchSpot = OnTop ? Pos : pOther->GetPos();

		// walk to the launch spot and wait there
		if(distance(Pos, m_LaunchSpot) > (m_Requested ? 48 : 40))
		{
			Navigate(Bot, pCharacter, m_LaunchSpot, false);
			return true;
		}
	}
	else if(length(Delta) > 110)
	{
		Navigate(Bot, pCharacter, pOther->GetPos(), false);
		return true;
	}

	// the buttons here don't depend on the aim, so leave the mouse where it is
	Input.m_TargetX = round_to_int(std::cos(Bot.m_AimAngle) * 100);
	Input.m_TargetY = round_to_int(std::sin(Bot.m_AimAngle) * 100);

	if(Rider)
	{
		// a real boomer has not said yes yet: stand next to him and wait
		if(m_AskTick && !m_Agreed)
		{
			if(absolute(Delta.x) > 48)
				Input.m_Direction = Delta.x > 0 ? 1 : -1;
			if(Now % (TickSpeed * 3) == 0)
				GameServer()->SendEmoticon(ClientId, EMOTICON_QUESTION);
			return true;
		}
		const float Want = Delta.x - pCharacter->Velocity().x * 4;
		if(absolute(Want) > 4)
			Input.m_Direction = Want > 0 ? 1 : -1;
		// hop onto the head
		if(absolute(Delta.x) < 90 && Delta.y < -40 && pCharacter->IsGrounded())
			Input.m_Jump = Now % 10 < 5;
		if(ClientId == m_Jumper && absolute(Delta.x) < 24 && absolute(Delta.y) < 75)
		{
			m_OnHeadTick = Now;
			m_OnHeadInside = length(Delta) < 45;
		}
		return true;
	}

	// right under the friend (or the caller), braking in time
	const float Off = (m_Requested ? Delta.x : m_LaunchSpot.x - Pos.x) - pCharacter->Velocity().x * 4;
	if(absolute(Off) > 4)
		Input.m_Direction = Off > 0 ? 1 : -1;

	// the boomer goes off when the friend is right on top
	const bool OnBoard = absolute(Delta.x) < 12 && Delta.y <= 8 && Delta.y > -75;
	if(OnBoard && !m_ReadyTick)
		m_ReadyTick = Now;
	// wait a moment for the others who are coming
	bool Waiting = false;
	for(int Id : m_aExtra)
	{
		const CIcCharacter *pMore = Id >= 0 ? m_pController->GetCharacter(Id) : nullptr;
		if(pMore && pMore->IsAlive() && distance(pMore->GetPos(), Pos) > 60)
			Waiting = Now < m_ReadyTick + TickSpeed * 3 / 2;
	}
	if(OnBoard && !Waiting)
	{
		m_OnHeadInside = length(Delta) < 45;
		Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
		Bot.m_WasAlive = false;
		m_OnHeadTick = Now;
	}
	return true;
}
