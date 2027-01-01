#include <base/log.h>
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

#include <algorithm>
#include <iterator>

#include <chrono>

static const char *const s_apNickStart[] = {"xX", "pro", "mr", "n0", "i", "ez", "sad", "mega", "tiny", ""};
static const char *const s_apNickCore[] = {"pelmen", "kotik", "scope", "tee", "zombi", "borsh", "lag", "toxic", "banan", "kirpich", "snusmum", "gg"};
static const char *const s_apNickEnd[] = {"Xx", "228", "_1337", "YT", "uwu", "ik", "2008", "_", "xd", ""};

static const char *const s_apHello[] = {"hi all", "sup", "who's the boss here? me", "hello, dont shoot pls"};
static const char *const s_apKill[] = {"ez", "got u", "welcome to the team", "yummy brains", "u cant run lol"};
static const char *const s_apPlayfulKill[] = {"hugs!", "dont cry, we have cookies", "tag, ur it"};
static const char *const s_apHumanKill[] = {"ez", "boom", "go back to ur grave", "nice try zombie"};
static const char *const s_apInfected[] = {"nooo", "bruh", "ok i'm a zombie now", "who was supposed to cover me??"};
static const char *const s_apRage[] = {"ARE U KIDDING ME", "THATS IT. IM MAD", "AAAAAA", "LAG!!!", "im gonna eat u all"};
static const char *const s_apFocus[] = {"...", "ok. enough.", "now im serious", "i see u"};
static const char *const s_apCalmDown[] = {"phew", "ok whatever", "im calm. almost"};
static const char *const s_apGg[] = {"gg", "gg", "gg wp", "GG"};
static const char *const s_apNotGg[] = {"NOT gg", "not gg at all", "bg. very bg", "no gg for u"};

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

// writes down when the server fell behind, to tell a slow computer from a bad network
struct SLagWatch
{
	using Clock = std::chrono::steady_clock;
	Clock::time_point m_Start = Clock::now();
	bool m_Report;
	explicit SLagWatch(bool Report) :
		m_Report(Report)
	{
		static Clock::time_point s_Last;
		static Clock::time_point s_Quiet;
		const int Gap = std::chrono::duration_cast<std::chrono::milliseconds>(m_Start - s_Last).count();
		// a long pause means a new map or an empty server, not lag
		if(m_Report && Gap > 100 && Gap < 5000 && m_Start > s_Quiet)
		{
			log_warn("lag", "the server froze for %d ms", Gap);
			s_Quiet = m_Start + std::chrono::seconds(2);
		}
		s_Last = m_Start;
	}
	~SLagWatch()
	{
		const int Spent = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - m_Start).count();
		if(m_Report && Spent > 40)
			log_warn("lag", "the bots took %d ms to think", Spent);
	}
};

void CBotManager::Tick()
{
	bool RealPlayer = false;
	for(int i = 0; i < MAX_CLIENTS; i++)
		RealPlayer = RealPlayer || (GameServer()->m_apPlayers[i] && !Server()->ClientIsBot(i));
	SLagWatch LagWatch(RealPlayer && Server()->Tick() % (Server()->TickSpeed() * 60 * 60) > 0);
	m_ThinkBudget = 60;
	UpdateBotCount();
	if(Server()->Tick() % Server()->TickSpeed() == 0)
		UpdateTeam();
	UpdateCombo();
	UpdateReactions();
	UpdateTeaching();
	UpdatePull();
	SendQueuedChat();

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
		Humanize(m_aBots[i]);

		CNetObj_PlayerInput Input = m_aBots[i].m_Sent;
		GameServer()->OnClientDirectInput(i, &Input);
		GameServer()->OnClientPredictedEarlyInput(i, &Input);
		GameServer()->OnClientPredictedInput(i, &Input);
	}
}

void CBotManager::OnRoundStart()
{
	m_vClimb.clear(); // the map may have changed
	m_vGoodMoves.clear();
	m_HasCamp = false;
	m_NumHumans = 0;
	m_CallUntil = 0;
	m_Boomer = m_Jumper = -1;
	m_NextCombo = 0;
	m_NextLaugh = 0;
	m_NextThanks = 0;
	m_NextChatSlot = 0;
	m_vStuckUntil.clear();
	m_Puller = m_Pulled = -1;
	m_NextPull = 0;
	std::fill_n(m_aPanicked, MAX_CLIENTS, false);
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(m_aBots[i].m_Active)
			NewIdentity(i);
	}
}

void CBotManager::OnRoundEnd()
{
	SaveCamps();
	std::vector<int> vBots;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(m_aBots[i].m_Active)
			vBots.push_back(i);
	}

	// only a few say anything, one after another
	m_vChat.clear();
	int Delay = Server()->TickSpeed() / 2;
	for(int Left = random_int(1, 3); Left > 0 && !vBots.empty(); Left--)
	{
		const int Pick = random_int(0, (int)vBots.size() - 1);
		const int ClientId = vBots[Pick];
		vBots.erase(vBots.begin() + Pick);
		Delay += random_int(Server()->TickSpeed() / 2, Server()->TickSpeed() * 3 / 2);
		if(m_aBots[ClientId].m_Mood == EMood::Rage)
			QueueChat(ClientId, s_apNotGg[random_int(0, (int)std::size(s_apNotGg) - 1)], Delay);
		else
			QueueChat(ClientId, s_apGg[random_int(0, (int)std::size(s_apGg) - 1)], Delay);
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
		else if(Server()->ClientIngame(i) && !Server()->ClientIsBot(i))
			NumReal++;
	}

	// bots don't play alone on an empty server, but a spectator may watch them
	const int Wanted = NumReal > 0 || g_Config.m_InfBotTrain ? g_Config.m_InfBots : 0;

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
		m_aBots[i].m_Candidate = -1;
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
	m_aBots[ClientId].m_Flank = Rand() < 0.5f;
	char aName[64];
	str_format(aName, sizeof(aName), "%s%s%s", Pick(s_apNickStart), Pick(s_apNickCore), Pick(s_apNickEnd));
	aName[MAX_NAME_LENGTH - 1] = 0;
	Server()->SetClientName(ClientId, aName);
	Server()->SetClientClan(ClientId, "BOT"); // honest mark for real players

	SBot &Bot = m_aBots[ClientId];
	Bot.m_Temper = Rand();
	Bot.m_Playful = Rand();
	Bot.m_Cocky = Rand();
	Bot.m_Skill = Rand();
	Bot.m_Mood = EMood::Calm;
	Bot.m_DeathStreak = 0;
	Bot.m_LastKills = 0;
	Server()->ExpireServerInfo();
}

void CBotManager::Say(int ClientId, const char *const *ppLines, int NumLines, float Chance, bool Important)
{
	SBot &Bot = m_aBots[ClientId];
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	if(!Important)
	{
		// nobody comments on everything, and not while others are talking
		if(Now < Bot.m_NextChat || m_NextChatSlot > Now + TickSpeed * 3 || Rand() > Chance * 0.5f)
			return;
	}

	Bot.m_NextChat = Now + TickSpeed * 45;
	const char *pText = ppLines[random_int(0, NumLines - 1)];
	// time to type it
	const int Typing = Important ? TickSpeed / 2 : TickSpeed + str_length(pText) * TickSpeed / 12 + random_int(0, TickSpeed);
	const int Send = Important ? Now + Typing : maximum(Now + Typing, m_NextChatSlot);
	QueueChat(ClientId, pText, Send - Now);
}

void CBotManager::QueueChat(int ClientId, const char *pText, int Delay)
{
	SChatLine Line;
	Line.m_ClientId = ClientId;
	Line.m_Tick = Server()->Tick() + Delay;
	str_copy(Line.m_aText, pText);
	m_vChat.push_back(Line);
	m_NextChatSlot = maximum(m_NextChatSlot, Line.m_Tick + Server()->TickSpeed() * random_int(5, 10));
}

void CBotManager::SendQueuedChat()
{
	for(size_t i = 0; i < m_vChat.size();)
	{
		if(Server()->Tick() < m_vChat[i].m_Tick)
		{
			i++;
			continue;
		}
		if(m_aBots[m_vChat[i].m_ClientId].m_Active)
			GameServer()->SendChat(m_vChat[i].m_ClientId, CGameContext::CHAT_ALL, m_vChat[i].m_aText);
		m_vChat.erase(m_vChat.begin() + i);
	}
}

void CBotManager::SetMood(int ClientId, EMood Mood, float Seconds)
{
	SBot &Bot = m_aBots[ClientId];
	Bot.m_Mood = Mood;
	Bot.m_MoodUntil = Server()->Tick() + (int)(Server()->TickSpeed() * Seconds);
	if(Mood != EMood::Calm)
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
		SAY(ClientId, s_apCalmDown, 0.15f);
		break;
	}
}

// closest living character of one team
CIcCharacter *CBotManager::FindClosest(int ClientId, vec2 From, bool Infected, bool RealOnly) const
{
	CIcCharacter *pBest = nullptr;
	float BestDistance = 0;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == ClientId || (RealOnly && Server()->ClientIsBot(i)))
			continue;
		CIcCharacter *pCharacter = m_pController->GetCharacter(i);
		if(!pCharacter || !pCharacter->IsAlive() || pCharacter->IsInfected() != Infected)
			continue;
		if(pCharacter->IsInvisible()) // nobody can see a hidden ghost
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

// humans pick a class through a menu, bots just take one
void CBotManager::ChooseClass(CIcPlayer *pPlayer)
{
	const EPlayerClass Class = m_pController->ChooseHumanClass(pPlayer);
	pPlayer->CloseMapMenu();
	pPlayer->SetClass(Class);
}

void CBotManager::Think(int ClientId, CIcPlayer *pPlayer)
{
	m_aBots[ClientId].m_Climbing = false;
	m_aBots[ClientId].m_Tracking = false;
	m_aBots[ClientId].m_Replay = false;
	SBot &Bot = m_aBots[ClientId];
	const int Now = Server()->Tick();
	CIcCharacter *pCharacter = pPlayer->GetCharacter();
	bool Alive = pCharacter && pCharacter->IsAlive();
	const bool Infected = pPlayer->IsInfected();

	if(Alive && !Infected && pPlayer->GetClass() == EPlayerClass::None)
		ChooseClass(pPlayer);

	// events
	if(Bot.m_WasHuman && Infected)
	{
		Bot.m_ComboTick = 0;
		Bot.m_MoveStart = 0;
		Bot.m_Candidate = -1;
		SAY(ClientId, s_apInfected, 0.6f);
		Bot.m_WasAlive = false;
		Bot.m_Path.clear();
	}
	else if(Bot.m_WasAlive && !Alive && Infected)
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
	Bot.m_WasHuman = Alive && !Infected;
	Bot.m_WasAlive = Alive;

	if(pPlayer->GetKills() > Bot.m_LastKills)
	{
		Bot.m_DeathStreak = 0;
		if(Bot.m_Mood == EMood::Calm && Rand() < Bot.m_Playful)
			SetMood(ClientId, EMood::Cheerful, 8);

		if(!Infected)
			SAY(ClientId, s_apHumanKill, 0.1f + Bot.m_Cocky * 0.2f);
		else if(Bot.m_Playful > 0.6f)
			SAY(ClientId, s_apPlayfulKill, 0.7f);
		else
			SAY(ClientId, s_apKill, 0.3f + Bot.m_Cocky * 0.6f);
	}
	Bot.m_LastKills = pPlayer->GetKills();

	if(Bot.m_Mood != EMood::Calm && Now > Bot.m_MoodUntil)
		SetMood(ClientId, EMood::Calm, 0);

	CNetObj_PlayerInput &Input = Bot.m_Input;
	if(!Alive)
	{
		// press fire to respawn
		Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
		Bot.m_Path.clear();
		Bot.m_BestDistance = -1;
		return;
	}

	if(Bot.m_Mood == EMood::Cheerful)
		pCharacter->SetEmote(EMOTE_HAPPY, Now + Server()->TickSpeed());
	else if(Bot.m_Mood == EMood::Rage || Bot.m_Mood == EMood::Focused)
		pCharacter->SetEmote(EMOTE_ANGRY, Now + Server()->TickSpeed());

	// release the buttons, a new action needs a new press
	if(Input.m_Fire & 1)
		Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;

	if(pCharacter->IsInfected())
		PlayZombie(ClientId, pCharacter);
	else
		PlayHuman(ClientId, pCharacter);

	PlayPull(ClientId, pCharacter);
}

// seconds between seeing something and doing something about it
float CBotManager::ReactionTime(const SBot &Bot) const
{
	const float Time = 0.2f + (1.0f - Bot.m_Skill) * 0.45f;
	return Bot.m_Mood == EMood::Focused ? Time * 0.6f : Bot.m_Mood == EMood::Rage ? Time * 0.8f : Time;
}

// a hand on a mouse: the aim glides to the target and buttons that need
// the aim are pressed only when it got there; feet don't twitch either
void CBotManager::Humanize(SBot &Bot)
{
	const int Now = Server()->Tick();
	CNetObj_PlayerInput Output = Bot.m_Input;
	if(Bot.m_Replay)
	{
		Bot.m_AimAngle = std::atan2((float)Output.m_TargetY, (float)Output.m_TargetX);
		Output.m_Fire = Bot.m_Sent.m_Fire;
		Bot.m_PendingPress = 0;
		Bot.m_Sent = Output;
		return;
	}
	float MaxStep = 0.09f + 0.09f * Bot.m_Skill; // radians per tick

	const vec2 Wanted(Bot.m_Input.m_TargetX, Bot.m_Input.m_TargetY);
	const float Length = maximum(length(Wanted), 60.0f);
	float Target = length(Wanted) > 1 ? std::atan2(Wanted.y, Wanted.x) : Bot.m_AimAngle;
	bool Fire = Bot.m_Input.m_Fire & 1; // Think releases it every tick, so this is a new press

	// hooks of a tried move are aimed in advance, the rest has to wait for the hand
	if(!Bot.m_Climbing)
	{
		if(Fire && !Bot.m_PendingPress && absolute(std::remainder(Target - Bot.m_AimAngle, 2 * pi)) > 0.15f)
		{
			Bot.m_PendingPress = Now;
			Bot.m_PendingAngle = Target;
			Bot.m_PendingWeapon = Bot.m_Input.m_WantedWeapon;
		}
		if(Output.m_Hook && !Bot.m_Sent.m_Hook && absolute(std::remainder(Target - Bot.m_AimAngle, 2 * pi)) > 0.3f)
			Output.m_Hook = 0;
	}

	bool Important = Fire || Bot.m_Input.m_Hook || Bot.m_Climbing || Bot.m_Tracking;
	if(Bot.m_PendingPress)
	{
		if(Fire) // still wanted: follow the target
			Bot.m_PendingAngle = Target;
		Target = Bot.m_PendingAngle;
		Output.m_WantedWeapon = Bot.m_PendingWeapon;
		Important = true;
		Fire = absolute(std::remainder(Target - Bot.m_AimAngle, 2 * pi)) < 0.15f || Now > Bot.m_PendingPress + Server()->TickSpeed() / 2;
		if(Fire)
			Bot.m_PendingPress = 0;
	}

	float Diff = std::remainder(Target - Bot.m_AimAngle, 2 * pi);
	// a far look to the other side has to be wanted for a moment, no flailing around
	if(Important || absolute(Diff) < 1.2f)
		Bot.m_BigTurnTick = 0;
	else if(!Bot.m_BigTurnTick)
		Bot.m_BigTurnTick = Now;
	if(Bot.m_BigTurnTick && Now < Bot.m_BigTurnTick + Server()->TickSpeed() / 5)
		Diff = 0;

	// fast in the middle of the turn, slow at its end
	float Ease = 0.22f;
	if(Important) // a quick, but still continuous, flick
		MaxStep *= 1.5f, Ease = 0.35f;
	if(Bot.m_Tracking) // eyes on a moving enemy: the hand keeps up with it
		Ease = 0.35f + 0.15f * Bot.m_Skill;
	const bool Press = Fire || (Output.m_Hook && !Bot.m_Sent.m_Hook);
	if(Press && absolute(Diff) <= (Bot.m_Climbing ? 0.35f : 0.15f)) // the last bit, so the shot goes where it was meant to
		Bot.m_AimAngle = Target;
	else if(absolute(Diff) > 0.04f)
		Bot.m_AimAngle = std::remainder(Bot.m_AimAngle + std::clamp(Diff * Ease, -MaxStep, MaxStep), 2 * pi);
	Output.m_TargetX = round_to_int(std::cos(Bot.m_AimAngle) * Length);
	Output.m_TargetY = round_to_int(std::sin(Bot.m_AimAngle) * Length);

	// the bot keeps its own count of presses and releases
	Output.m_Fire = Bot.m_Sent.m_Fire;
	if(Output.m_Fire & 1)
		Output.m_Fire = (Output.m_Fire + 1) & INPUT_STATE_MASK;
	if(Fire)
		Output.m_Fire = (Output.m_Fire + 1) & INPUT_STATE_MASK;

	if(!Bot.m_Climbing && Output.m_Direction && Bot.m_Sent.m_Direction && Output.m_Direction != Bot.m_Sent.m_Direction)
	{
		if(Now < Bot.m_TurnTick + Server()->TickSpeed() / 4)
			Output.m_Direction = Bot.m_Sent.m_Direction;
		else
			Bot.m_TurnTick = Now;
	}
	Bot.m_Sent = Output;
}

void CBotManager::Idle(SBot &Bot)
{
	Bot.m_Input.m_Direction = 0;
	Bot.m_Input.m_Jump = 0;
	Bot.m_Input.m_Hook = 0;
}

// walk, jump and hook towards the goal; returns true while the hook needs the aim
bool CBotManager::Navigate(SBot &Bot, CIcCharacter *pCharacter, vec2 Goal, bool Direct)
{
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	const vec2 Pos = pCharacter->GetPos();
	CNetObj_PlayerInput &Input = Bot.m_Input;
	const bool Rage = Bot.m_Mood == EMood::Rage;
	const bool Focused = Bot.m_Mood == EMood::Focused;

	// seconds of trying and still in the same spot: that way doesn't work, take another
	if(Direct || Now > Bot.m_LastNavigate + TickSpeed / 2 || distance(Pos, Bot.m_ProgressPos) > 72 || Bot.m_Route)
	{
		Bot.m_ProgressPos = Pos;
		Bot.m_ProgressPosTick = Now;
	}
	else if(Now > Bot.m_ProgressPosTick + TickSpeed * 3 && distance(Pos, Goal) > 150 && !pCharacter->IsFrozen() && !pCharacter->PositionIsLocked())
	{
		MarkStuck(Pos, Bot.m_Path);
		AskForPull(pCharacter->GetPlayer()->GetCid(), 370);
		Bot.m_ProgressPosTick = Now;
		Bot.m_NextPlan = 0;
		Bot.m_HookUntil = Now;
		Bot.m_SideStep = Rand() < 0.5f ? -1 : 1;
		Bot.m_SideStepUntil = Now + TickSpeed / 2; // step back and look again
	}
	Bot.m_LastNavigate = Now;

	if(Now >= Bot.m_NextPlan)
	{
		FindPath(Pos, Goal, Bot.m_Path);
		if(Bot.m_Flank && pCharacter->IsInfected() && !Direct && distance(Pos, Goal) > 450)
			Flank(Pos, Goal, Bot.m_Path);
		Bot.m_NextPlan = Now + (Focused ? TickSpeed / 5 : TickSpeed / 2);
		Bot.m_AimError = vec2(Rand() - 0.5f, Rand() - 0.5f) * (Focused ? 0.0f : Rage ? 120.0f : 40.0f);
	}

	vec2 Waypoint = Direct ? Goal : NextWaypoint(Bot.m_Path, Pos, Goal);
	// a recorded run takes the hands off the gun, not the time for it with a zombie close
	if(Bot.m_NoClimb && !pCharacter->IsInfected())
		Bot.m_Route = 0;
	else if(!Direct && FollowRoute(Bot, pCharacter, &Waypoint))
		return Input.m_Hook;
	const vec2 ToWaypoint = Waypoint - Pos;

	Bot.m_StuckTicks = distance(Pos, Bot.m_LastPos) < 2 ? Bot.m_StuckTicks + 1 : 0;
	Bot.m_LastPos = Pos;

	if(Fly(Bot, pCharacter, Waypoint))
	{
		Bot.m_Climbing = true;
		return Input.m_Hook;
	}

	// the planner is busy with a move it has thought out: let it finish
	if(!Direct && !Bot.m_MoveStart && Reflex(Bot, pCharacter))
	{
		Bot.m_Climbing = true;
		return Input.m_Hook;
	}

	Bot.m_Climbing = !Direct && Climb(Bot, pCharacter);
	if(Bot.m_Climbing)
	{
		Bot.m_HookUntil = 0;
		return Input.m_Hook;
	}

	// under a ledge: walk out first, neither hook nor jump help here
	if(!Direct)
	{
		if(const int Side = LedgeSide(Pos, Waypoint))
		{
			Bot.m_SideStep = Side;
			Bot.m_SideStepUntil = Now + TickSpeed / 4; // a bit further than the very edge
		}
		if(Now < Bot.m_SideStepUntil)
		{
			Bot.m_HookUntil = 0;
			Input.m_Hook = 0;
			Input.m_Jump = 0;
			Input.m_Direction = Bot.m_SideStep;
			return false;
		}
	}

	// pull ourselves towards the next point of the path
	if(!Input.m_Hook && Now > Bot.m_HookUntil + TickSpeed / 5)
	{
		if((ToWaypoint.y < -70 || Bot.m_StuckTicks > TickSpeed / 2) && FindHookPoint(Pos, Waypoint, &Bot.m_Anchor))
			Bot.m_HookUntil = Now + (int)(TickSpeed * 0.8f);
	}
	else if(distance(Pos, Bot.m_Anchor) < 50)
		Bot.m_HookUntil = minimum(Bot.m_HookUntil, Now);
	else if(Input.m_Hook && ToWaypoint.y < -40 && pCharacter->Velocity().y < -2 && Now == Bot.m_HookUntil - 1)
		Bot.m_HookUntil += TickSpeed / 5; // still being pulled up, keep holding
	// long flat run: hook ahead to fly along, the way players do
	if(!Direct && Bot.m_Skill > 0.45f && Now >= Bot.m_NextSwing && Now > Bot.m_HookUntil && !Input.m_Hook &&
		absolute(ToWaypoint.x) > 200 && absolute(ToWaypoint.y) < 70 && absolute(pCharacter->Velocity().x) > 4 && ToWaypoint.x * pCharacter->Velocity().x > 0)
	{
		if(FindSwingPoint(Pos, ToWaypoint.x > 0 ? 1 : -1, &Bot.m_Anchor))
			Bot.m_HookUntil = Now + (int)(TickSpeed * 0.35f);
		Bot.m_NextSwing = Now + TickSpeed / 2 + (int)((1.0f - Bot.m_Skill) * TickSpeed * 2);
	}
	Input.m_Hook = Now < Bot.m_HookUntil;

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
	else if(Now >= Bot.m_NextJump && (Wall || Gap || Above || Clumsy || Bot.m_StuckTicks > TickSpeed) &&
		// keep the second jump for the top of the first one
		(Grounded || pCharacter->Velocity().y > -1 || Clumsy))
	{
		Input.m_Jump = 1;
		Bot.m_NextJump = Now + TickSpeed / 3;
	}

	return Input.m_Hook;
}
