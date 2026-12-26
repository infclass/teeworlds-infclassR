#include "bot_manager.h"

#include <base/math.h>
#include <base/system.h>
#include <engine/server.h>
#include <engine/shared/network.h>
#include <engine/shared/config.h>
#include <game/server/gamecontext.h>
#include <game/server/infclass/entities/ic_character.h>
#include <game/server/infclass/ic_gamecontroller.h>
#include <game/server/infclass/ic_player.h>

#include <iterator>

#define SAY(Cid, Lines, Chance) Say(Cid, Lines, (int)std::size(Lines), Chance)

static const char *const s_apNickStart[] = {"xX", "pro", "mr", "n0", "i", "ez", "sad", "mega", "tiny", ""};
static const char *const s_apNickCore[] = {"pelmen", "kotik", "scope", "tee", "zombi", "borsh", "lag", "toxic", "banan", "kirpich", "snusmum", "gg"};
static const char *const s_apNickEnd[] = {"Xx", "228", "_1337", "YT", "uwu", "ik", "2008", "_", "xd", ""};

static const char *const s_apHello[] = {"всем ку", "я тут ненадолго", "кто тут главный? уже я", "ку, не бейте"};
static const char *const s_apKill[] = {"ez", "попался)", "теперь ты с нами", "мозги вкусные", "не убежал хех"};
static const char *const s_apPlayfulKill[] = {"обнимашки!", "не плачь, у нас печеньки", "салочки, ты водишь"};
static const char *const s_apRage[] = {"ДА КАК ТАК", "ВСЁ. Я ЗЛОЙ.", "АААААА", "это был лаг!!!", "щас всех сожру"};
static const char *const s_apFocus[] = {"...", "так. ладно.", "сейчас серьезно.", "я тебя вижу."};
static const char *const s_apCalmDown[] = {"фух, отпустило", "ладно, проехали", "я спокоен. почти"};

static float Rand() { return random_float(); }

template<int N>
static const char *Pick(const char *const (&apList)[N])
{
	return apList[random_int(0, N - 1)];
}

CBotManager::CBotManager(CIcGameController *pController) :
	m_pController(pController)
{
}

CGameContext *CBotManager::GameServer() const { return m_pController->GameServer(); }
IServer *CBotManager::Server() const { return GameServer()->Server(); }

void CBotManager::Tick()
{
	UpdateBotCount();

	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(!m_aBots[i].m_Active)
			continue;

		CIcPlayer *pPlayer = m_pController->GetPlayer(i);
		if(!pPlayer || !Server()->ClientIsBot(i))
		{
			// a real client has taken the slot
			m_aBots[i].m_Active = false;
			continue;
		}

		Think(i, pPlayer);

		CNetObj_PlayerInput Input = m_aBots[i].m_Input;
		GameServer()->OnClientDirectInput(i, &Input);
		GameServer()->OnClientPredictedEarlyInput(i, &Input);
		GameServer()->OnClientPredictedInput(i, &Input);
	}
}

void CBotManager::OnRoundStart()
{
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(m_aBots[i].m_Active)
			NewIdentity(i);
	}
}

void CBotManager::UpdateBotCount()
{
	int NumBots = 0;
	int NumReal = 0;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(m_aBots[i].m_Active)
			NumBots++;
		else if(GameServer()->IsClientPlayer(i) && !Server()->ClientIsBot(i))
			NumReal++;
	}

	// bots don't play alone on an empty server
	const int Wanted = NumReal > 0 ? g_Config.m_InfBots : 0;

	// at most one change per tick
	if(NumBots < Wanted)
	{
		AddBot();
	}
	else if(NumBots > Wanted)
	{
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			if(m_aBots[i].m_Active)
			{
				RemoveBot(i);
				break;
			}
		}
	}
}

bool CBotManager::AddBot()
{
	// real clients fill slots from the beginning, so bots take them from the end
	for(int i = Server()->MaxClients() - 1; i >= 0; i--)
	{
		if(GameServer()->m_apPlayers[i] || Server()->NewBot(i) != 0)
			continue;

		m_aBots[i] = SBot();
		m_aBots[i].m_Active = true;
		NewIdentity(i);
		GameServer()->OnClientConnected(i, nullptr);
		GameServer()->OnClientEnter(i);
		GameServer()->m_apPlayers[i]->m_IsReady = true; // no client to report it
		SAY(i, s_apHello, 0.5f);
		return true;
	}
	return false;
}

void CBotManager::RemoveBot(int ClientId)
{
	m_aBots[ClientId].m_Active = false;
	GameServer()->OnClientDrop(ClientId, EClientDropType::Kick, "bot left");
	Server()->DelBot(ClientId);
}

void CBotManager::NewIdentity(int ClientId)
{
	char aName[64];
	str_format(aName, sizeof(aName), "%s%s%s", Pick(s_apNickStart), Pick(s_apNickCore), Pick(s_apNickEnd));
	aName[MAX_NAME_LENGTH - 1] = 0;
	Server()->SetClientName(ClientId, aName);
	Server()->SetClientClan(ClientId, "BOT"); // honest mark for real players

	SBot &Bot = m_aBots[ClientId];
	Bot.m_Temper = Rand();
	Bot.m_Playful = Rand();
	Bot.m_Cocky = Rand();
	Bot.m_Mood = EMood::Calm;
	Bot.m_DeathStreak = 0;
	Bot.m_LastKills = 0;
	Server()->ExpireServerInfo();
}

void CBotManager::Say(int ClientId, const char *const *ppLines, int NumLines, float Chance)
{
	SBot &Bot = m_aBots[ClientId];
	if(Server()->Tick() < Bot.m_NextChat || Rand() > Chance)
		return;

	Bot.m_NextChat = Server()->Tick() + Server()->TickSpeed() * 8;
	GameServer()->SendChat(ClientId, CGameContext::CHAT_ALL, ppLines[random_int(0, NumLines - 1)]);
}

void CBotManager::SetMood(int ClientId, EMood Mood, float Seconds)
{
	SBot &Bot = m_aBots[ClientId];
	Bot.m_Mood = Mood;
	Bot.m_MoodUntil = Server()->Tick() + (int)(Server()->TickSpeed() * Seconds);
	Bot.m_NextChat = 0; // a mood change is a warning, it must be heard

	switch(Mood)
	{
	case EMood::Rage:
		SAY(ClientId, s_apRage, 1.0f);
		GameServer()->SendEmoticon(ClientId, EMOTICON_SPLATTEE);
		break;
	case EMood::Focused:
		SAY(ClientId, s_apFocus, 1.0f);
		GameServer()->SendEmoticon(ClientId, EMOTICON_DOTDOT);
		break;
	case EMood::Cheerful:
		GameServer()->SendEmoticon(ClientId, EMOTICON_HEARTS);
		break;
	case EMood::Calm:
		SAY(ClientId, s_apCalmDown, 0.6f);
		break;
	}
}

CIcCharacter *CBotManager::FindTarget(vec2 From) const
{
	CIcCharacter *pBest = nullptr;
	float BestDistance = 0;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		CIcCharacter *pCharacter = m_pController->GetCharacter(i);
		if(!pCharacter || !pCharacter->IsAlive() || !pCharacter->IsHuman())
			continue;

		const float Distance = distance(From, pCharacter->GetPos());
		if(!pBest || Distance < BestDistance)
		{
			pBest = pCharacter;
			BestDistance = Distance;
		}
	}
	return pBest;
}

void CBotManager::Think(int ClientId, CIcPlayer *pPlayer)
{
	SBot &Bot = m_aBots[ClientId];
	const int Now = Server()->Tick();
	CIcCharacter *pCharacter = pPlayer->GetCharacter();
	const bool Alive = pCharacter && pCharacter->IsAlive();

	// bots are always zombies
	if(Alive && m_pController->IsInfectionStarted() && pCharacter->IsHuman())
	{
		pPlayer->KillCharacter();
		pPlayer->StartInfection();
		Bot.m_WasAlive = false;
		return;
	}

	// events
	if(Bot.m_WasAlive && !Alive && pPlayer->IsInfected())
	{
		Bot.m_DeathStreak++;
		if(Bot.m_DeathStreak >= 3 - (Bot.m_Temper > 0.6f ? 1 : 0))
		{
			// hot-headed bots explode, cold ones sometimes concentrate instead
			if(Rand() < Bot.m_Temper)
				SetMood(ClientId, EMood::Rage, 30);
			else if(Rand() < 0.4f)
				SetMood(ClientId, EMood::Focused, 20);
			Bot.m_DeathStreak = 0;
		}
	}
	Bot.m_WasAlive = Alive;

	if(pPlayer->GetKills() > Bot.m_LastKills)
	{
		Bot.m_DeathStreak = 0;
		if(Bot.m_Mood == EMood::Calm && Rand() < Bot.m_Playful)
			SetMood(ClientId, EMood::Cheerful, 8);

		if(Bot.m_Playful > 0.6f)
			SAY(ClientId, s_apPlayfulKill, 0.7f);
		else
			SAY(ClientId, s_apKill, 0.3f + Bot.m_Cocky * 0.6f);
	}
	Bot.m_LastKills = pPlayer->GetKills();

	if(Bot.m_Mood != EMood::Calm && Now > Bot.m_MoodUntil)
		SetMood(ClientId, EMood::Calm, 0);

	if(!Alive)
	{
		// press fire to respawn
		Bot.m_Input.m_Fire = (Bot.m_Input.m_Fire + 1) & INPUT_STATE_MASK;
		return;
	}

	if(Bot.m_Mood == EMood::Cheerful)
		pCharacter->SetEmote(EMOTE_HAPPY, Now + Server()->TickSpeed());
	else if(Bot.m_Mood == EMood::Rage || Bot.m_Mood == EMood::Focused)
		pCharacter->SetEmote(EMOTE_ANGRY, Now + Server()->TickSpeed());

	Move(Bot, pCharacter);
}

void CBotManager::Move(SBot &Bot, CIcCharacter *pCharacter)
{
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	const vec2 Pos = pCharacter->GetPos();
	CNetObj_PlayerInput &Input = Bot.m_Input;
	CIcCharacter *pTarget = pCharacter->IsInfected() ? FindTarget(Pos) : nullptr;

	// release fire, a hit needs a new press
	if(Input.m_Fire & 1)
		Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;

	if(!pTarget)
	{
		Input.m_Direction = 0;
		Input.m_Jump = 0;
		Input.m_Hook = 0;
		return;
	}

	const bool Rage = Bot.m_Mood == EMood::Rage;
	const bool Focused = Bot.m_Mood == EMood::Focused;
	const vec2 Delta = pTarget->GetPos() - Pos;
	const float Distance = length(Delta);

	const bool Visible = !GameServer()->Collision()->IntersectLine(Pos, pTarget->GetPos());

	if(Now >= Bot.m_NextPlan)
	{
		FindPath(Pos, pTarget->GetPos(), Bot.m_Path);
		Bot.m_NextPlan = Now + (Focused ? TickSpeed / 5 : TickSpeed / 2);
	}

	// reaction time and aim accuracy depend on the mood
	if(Now >= Bot.m_NextThink)
	{
		const float Error = Focused ? 0.0f : Rage ? 120.0f : 40.0f;
		Bot.m_AimError = vec2(Rand() - 0.5f, Rand() - 0.5f) * Error;
		Bot.m_NextThink = Now + (Focused ? TickSpeed / 10 : TickSpeed / 3);
	}

	const vec2 Waypoint = Visible && Distance < 250 ? pTarget->GetPos() : NextWaypoint(Bot.m_Path, Pos, pTarget->GetPos());
	const vec2 ToWaypoint = Waypoint - Pos;

	Bot.m_StuckTicks = distance(Pos, Bot.m_LastPos) < 2 ? Bot.m_StuckTicks + 1 : 0;
	Bot.m_LastPos = Pos;

	// hook: either grab the human or pull ourselves towards the next point of the path
	const bool CanHook = !Input.m_Hook && Now > Bot.m_HookUntil + TickSpeed / 5;
	if(CanHook)
	{
		const float GrabChance = Focused ? 0.1f : Rage ? 0.05f : 0.02f;
		if(Visible && Distance > 90 && Distance < 370 && Rand() < GrabChance)
		{
			Bot.m_Anchor = pTarget->GetPos();
			Bot.m_HookUntil = Now + (int)(TickSpeed * 0.7f);
		}
		else if((ToWaypoint.y < -70 || Bot.m_StuckTicks > TickSpeed / 2) && FindHookPoint(Pos, Waypoint, &Bot.m_Anchor))
		{
			Bot.m_HookUntil = Now + (int)(TickSpeed * 0.8f);
		}
	}
	else if(distance(Pos, Bot.m_Anchor) < 50)
		Bot.m_HookUntil = minimum(Bot.m_HookUntil, Now);
	Input.m_Hook = Now < Bot.m_HookUntil;

	const vec2 Aim = Input.m_Hook ? Bot.m_Anchor - Pos : Delta + Bot.m_AimError;
	Input.m_TargetX = round_to_int(Aim.x);
	Input.m_TargetY = round_to_int(Aim.y);
	Input.m_Direction = ToWaypoint.x > 8 ? 1 : ToWaypoint.x < -8 ? -1 : 0;

	CCollision *pCollision = GameServer()->Collision();
	const bool Grounded = pCharacter->IsGrounded();
	const bool Wall = Input.m_Direction && pCollision->CheckPoint(Pos + vec2(Input.m_Direction * 30.0f, 0));
	const bool Gap = Grounded && Input.m_Direction && ToWaypoint.y < 16 &&
			 !pCollision->CheckPoint(Pos + vec2(Input.m_Direction * 40.0f, 40.0f));
	const bool Above = ToWaypoint.y < -24;
	const bool Clumsy = Rage && Rand() < 0.03f;

	// jump is triggered by a new press, so release it between jumps
	if(Input.m_Jump)
	{
		Input.m_Jump = 0;
	}
	else if(Now >= Bot.m_NextJump && (Wall || Gap || Above || Clumsy || Bot.m_StuckTicks > TickSpeed))
	{
		Input.m_Jump = 1;
		Bot.m_NextJump = Now + TickSpeed / 3;
	}

	// hammer
	const float Reach = Rage ? 110.0f : 70.0f; // in rage they swing too early
	if(Distance < Reach && !(Input.m_Fire & 1))
		Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
}
