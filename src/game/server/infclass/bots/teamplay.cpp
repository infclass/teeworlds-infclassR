// Little things that make bots look alive next to each other: getting out of the
// line of fire and pulling a friend up with the hook.
#include "bot_manager.h"

#include <base/math.h>
#include <base/system.h>
#include <engine/server.h>
#include <game/collision.h>
#include <game/server/gamecontext.h>
#include <game/server/infclass/entities/ic_character.h>
#include <game/server/infclass/ic_gamecontroller.h>
#include <game/server/infclass/ic_player.h>
#include <game/server/player.h>

#include <iterator>

static const char *const s_apPullMe[] = {"pull me up", "hook me pls", "little help here"};
static const char *const s_apPulling[] = {"got u", "hold on", "coming up"};

// zombies juke when somebody has them in the sights, humans jump away from a rushing zombie
void CBotManager::Dodge(SBot &Bot, CIcCharacter *pCharacter)
{
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	if(Bot.m_Climbing || pCharacter->IsFrozen() || pCharacter->PositionIsLocked())
		return;

	CNetObj_PlayerInput &Input = Bot.m_Input;
	const vec2 Pos = pCharacter->GetPos();
	const bool Infected = pCharacter->IsInfected();

	if(Now < Bot.m_DodgeUntil)
	{
		Input.m_Direction = Bot.m_DodgeDirection;
		return;
	}
	if(Now < Bot.m_NextDodge || Now % 5 != 0)
		return;

	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CIcCharacter *pEnemy = m_pController->GetCharacter(i);
		if(!pEnemy || !pEnemy->IsAlive() || pEnemy->IsInfected() == Infected)
			continue;
		const vec2 ToMe = Pos - pEnemy->GetPos();
		const float Distance = length(ToMe);
		if(Distance < 1)
			continue;

		bool Threat;
		if(Infected)
			Threat = Distance > 150 && Distance < 700 && dot(pEnemy->GetDirection(), ToMe / Distance) > 0.985f;
		else
			Threat = Distance < 220 && dot(pEnemy->Velocity(), ToMe / Distance) > 7;
		if(!Threat || GameServer()->Collision()->IntersectLine(Pos, pEnemy->GetPos()))
			continue;

		Bot.m_NextDodge = Now + TickSpeed / 2 + (int)((1.0f - Bot.m_Skill) * TickSpeed);
		if(random_float() > 0.25f + Bot.m_Skill * 0.6f)
			return;

		// a zombie steps back or hops over the line of fire, a human jumps clear
		int Direction = ToMe.x > 0 ? 1 : -1;
		if(Infected)
			Direction = random_float() < 0.6f ? -Input.m_Direction : Input.m_Direction;
		else if(GameServer()->Collision()->CheckPoint(Pos + vec2(Direction * 60.0f, 0)))
			Direction = -Direction; // wall behind: jump over the zombie
		Bot.m_DodgeDirection = Direction;
		Bot.m_DodgeUntil = Now + TickSpeed / 4;
		Input.m_Direction = Direction;
		if(!Infected || random_float() < 0.6f)
			Input.m_Jump = 1;
		return;
	}
}

// somebody of the same team higher up can haul us there
bool CBotManager::AskForPull(int ClientId, float Range)
{
	const int Now = Server()->Tick();
	const CIcCharacter *pCharacter = m_pController->GetCharacter(ClientId);
	if(m_Puller >= 0 || Now < m_NextPull || !pCharacter)
		return false;
	const vec2 Pos = pCharacter->GetPos();

	int Best = -1;
	float BestDistance = Range;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CIcCharacter *pFriend = i != ClientId && m_aBots[i].m_Active ? m_pController->GetCharacter(i) : nullptr;
		if(!pFriend || !pFriend->IsAlive() || pFriend->IsFrozen() || pFriend->IsInfected() != pCharacter->IsInfected() || !pFriend->IsGrounded())
			continue;
		const float Distance = distance(pFriend->GetPos(), Pos);
		if(pFriend->GetPos().y < Pos.y - 70 && Distance < BestDistance && !GameServer()->Collision()->IntersectLine(Pos, pFriend->GetPos()))
		{
			Best = i;
			BestDistance = Distance;
		}
	}
	if(Best < 0 || m_aBots[Best].m_Mood == EMood::Rage)
		return false;

	m_Puller = Best;
	m_Pulled = ClientId;
	m_PullStart = Now;
	// whoever wants to be pulled has to let the hook catch him
	m_pController->GetPlayer(ClientId)->SetHookProtection(false);
	return true;
}

// "pull me" in chat
void CBotManager::AnswerPullRequests()
{
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CPlayer *pPlayer = GameServer()->m_apPlayers[i];
		if(!pPlayer || Server()->ClientIsBot(i) || pPlayer->m_PullRequestTick <= m_aPullAnswered[i])
			continue;
		m_aPullAnswered[i] = pPlayer->m_PullRequestTick;
		m_NextPull = 0;
		m_Puller = m_Pulled = -1;
		if(AskForPull(i, 370))
			TELL(m_Puller, s_apPulling);
		else
			GameServer()->SendChatTarget(i, "Рядом сверху нет бота, который мог бы тебя вытянуть");
	}
}

void CBotManager::UpdatePull()
{
	AnswerPullRequests();
	const int Now = Server()->Tick();
	if(m_Pulled < 0)
	{
		// somebody who wants to go up while a friend is already there
		if(Now % Server()->TickSpeed() != 0)
			return;
		const int Width = GameServer()->Collision()->GetWidth();
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			const CIcCharacter *pCharacter = m_aBots[i].m_Active ? m_pController->GetCharacter(i) : nullptr;
			if(pCharacter && pCharacter->IsAlive() && pCharacter->IsGrounded() && !m_aBots[i].m_Path.empty() &&
				(m_aBots[i].m_Path.back() / Width) * 32.0f < pCharacter->GetPos().y - 130 && random_float() < 0.3f && AskForPull(i, 330))
				break;
		}
		return;
	}

	const CIcCharacter *pPulled = m_pController->GetCharacter(m_Pulled);
	const CIcCharacter *pPuller = m_pController->GetCharacter(m_Puller);
	const bool Done = !pPulled || !pPuller || !pPulled->IsAlive() || !pPuller->IsAlive() || pPulled->IsInfected() != pPuller->IsInfected() ||
			  Now > m_PullStart + Server()->TickSpeed() * 3 || (Now > m_PullStart + Server()->TickSpeed() / 2 && pPulled->GetPos().y < pPuller->GetPos().y + 30);
	if(!Done)
		return;
	if(CIcPlayer *pPlayer = m_pController->GetPlayer(m_Pulled))
		pPlayer->SetHookProtection(true);
	m_Puller = m_Pulled = -1;
	m_NextPull = Now + Server()->TickSpeed() * 4;
}

// the puller's turn: aim at the friend and hold the hook
void CBotManager::PlayPull(int ClientId, CIcCharacter *pCharacter)
{
	SBot &Bot = m_aBots[ClientId];
	if(m_Pulled == ClientId)
	{
		// hold still a moment so the hook finds us
		if(Server()->Tick() < m_PullStart + Server()->TickSpeed() / 2)
		{
			Bot.m_Input.m_Direction = 0;
			Bot.m_Input.m_Hook = 0;
			if(Server()->Tick() == m_PullStart + 1)
				SAY(ClientId, s_apPullMe, 1.0f);
		}
		return;
	}
	if(m_Puller != ClientId)
		return;
	const CIcCharacter *pPulled = m_pController->GetCharacter(m_Pulled);
	if(!pPulled)
		return;

	const vec2 Delta = pPulled->GetPos() - pCharacter->GetPos();
	CNetObj_PlayerInput &Input = Bot.m_Input;
	Input.m_Direction = 0;
	Input.m_Jump = 0;
	Input.m_TargetX = round_to_int(Delta.x);
	Input.m_TargetY = round_to_int(Delta.y);
	// the tee hook lets go by itself after a moment, grab again
	const int Time = (Server()->Tick() - m_PullStart) % (Server()->TickSpeed() * 3 / 2);
	Input.m_Hook = Server()->Tick() > m_PullStart + Server()->TickSpeed() / 5 && Time < Server()->TickSpeed() * 5 / 4;
	Bot.m_Climbing = false;
}
