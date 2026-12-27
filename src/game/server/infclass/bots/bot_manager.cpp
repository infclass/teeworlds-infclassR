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

static const char *const s_apNickStart[] = {"xX", "pro", "mr", "n0", "i", "ez", "sad", "mega", "tiny", ""};
static const char *const s_apNickCore[] = {"pelmen", "kotik", "scope", "tee", "zombi", "borsh", "lag", "toxic", "banan", "kirpich", "snusmum", "gg"};
static const char *const s_apNickEnd[] = {"Xx", "228", "_1337", "YT", "uwu", "ik", "2008", "_", "xd", ""};

static const char *const s_apHello[] = {"hi all", "sup", "who's the boss here? me", "hello, dont shoot pls"};
static const char *const s_apBoom[] = {"group hug!", "surprise!", "boom lol"};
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

void CBotManager::OnRoundEnd()
{
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(!m_aBots[i].m_Active)
			continue;

		m_aBots[i].m_NextChat = 0;
		if(m_aBots[i].m_Mood == EMood::Rage)
			SAY(i, s_apNotGg, 0.5f);
		else
			SAY(i, s_apGg, 0.5f);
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

	Bot.m_NextChat = Server()->Tick() + Server()->TickSpeed() * 15;
	GameServer()->SendChat(ClientId, CGameContext::CHAT_ALL, ppLines[random_int(0, NumLines - 1)]);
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
	bool Alive = pCharacter && pCharacter->IsAlive();
	const bool Infected = pPlayer->IsInfected();

	if(Alive && !Infected && pPlayer->GetClass() == EPlayerClass::None)
		ChooseClass(ClientId, pPlayer);

	// events
	if(Bot.m_WasHuman && Infected)
	{
		ChooseClass(ClientId, pPlayer);
		pCharacter = pPlayer->GetCharacter();
		Bot.m_WallTick = 0;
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
}

void CBotManager::PlayZombie(int ClientId, CIcCharacter *pCharacter)
{
	SBot &Bot = m_aBots[ClientId];
	const int Now = Server()->Tick();
	const vec2 Pos = pCharacter->GetPos();
	CNetObj_PlayerInput &Input = Bot.m_Input;
	CIcCharacter *pTarget = FindClosest(ClientId, Pos, false, false);
	if(!pTarget)
	{
		Idle(Bot);
		return;
	}

	const bool Rage = Bot.m_Mood == EMood::Rage;
	const vec2 Delta = pTarget->GetPos() - Pos;
	const float Distance = length(Delta);
	const bool Visible = !GameServer()->Collision()->IntersectLine(Pos, pTarget->GetPos());

	// no progress for a long time: give up on this route and respawn
	if(Visible || Bot.m_BestDistance < 0 || Distance < Bot.m_BestDistance - 64)
	{
		Bot.m_BestDistance = Distance;
		Bot.m_ProgressTick = Now;
	}
	else if(Now > Bot.m_ProgressTick + Server()->TickSpeed() * 15)
	{
		Bot.m_BestDistance = -1;
		Bot.m_WasAlive = false; // not a death to get upset about
		pCharacter->GetPlayer()->KillCharacter(WEAPON_SELF);
		return;
	}

	const bool Hooking = Navigate(Bot, pCharacter, pTarget->GetPos(), Visible && Distance < 250);

	// grab the human with the hook
	const float GrabChance = Bot.m_Mood == EMood::Focused ? 0.1f : Rage ? 0.05f : 0.02f;
	if(!Hooking && Visible && Distance > 90 && Distance < 370 && Now > Bot.m_HookUntil + Server()->TickSpeed() / 5 && Rand() < GrabChance)
	{
		Bot.m_Anchor = pTarget->GetPos();
		Bot.m_HookUntil = Now + (int)(Server()->TickSpeed() * 0.7f);
		Input.m_Hook = 1;
	}

	const vec2 Aim = Input.m_Hook ? Bot.m_Anchor - Pos : Delta + Bot.m_AimError;
	Input.m_TargetX = round_to_int(Aim.x);
	Input.m_TargetY = round_to_int(Aim.y);

	// hammer
	const float Reach = Rage ? 110.0f : 70.0f; // in rage they swing too early
	const bool Boomer = pCharacter->GetPlayerClass() == EPlayerClass::Boomer;
	if(Boomer ? ShouldExplode(ClientId, Pos) : Distance < Reach)
	{
		if(Boomer)
		{
			SAY(ClientId, s_apBoom, 0.3f);
			Bot.m_WasAlive = false; // exploding is not a death to get upset about
		}
		Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
	}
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

	// where to go: away from a close zombie, otherwise stick to the real players
	bool Hooking = false;
	if(Visible && Distance < 220)
	{
		const float Side = pZombie->GetPos().x > Pos.x ? -1.0f : 1.0f;
		Hooking = Navigate(Bot, pCharacter, Pos + vec2(Side * 250, -100), true);
	}
	else if(pCharacter->GetPlayerClass() == EPlayerClass::Medic && FindPatient(ClientId, Pos))
	{
		Hooking = Navigate(Bot, pCharacter, FindPatient(ClientId, Pos)->GetPos(), false);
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

	if(!Bot.m_WallTick && Hooking)
	{
		Input.m_TargetX = round_to_int(Bot.m_Anchor.x - Pos.x);
		Input.m_TargetY = round_to_int(Bot.m_Anchor.y - Pos.y);
		return;
	}

	if(UseAbility(ClientId, pCharacter, Visible ? pZombie : nullptr))
		return;

	if(!Visible || Distance > 500)
		return;

	if(Now >= Bot.m_NextThink)
	{
		const float Error = Bot.m_Mood == EMood::Focused ? 10.0f : Bot.m_Mood == EMood::Rage ? 160.0f : 60.0f;
		Bot.m_AimError = vec2(Rand() - 0.5f, Rand() - 0.5f) * Error;
		Bot.m_NextThink = Now + Server()->TickSpeed() / 3;
	}

	const vec2 Aim = pZombie->GetPos() - Pos + Bot.m_AimError;
	Input.m_TargetX = round_to_int(Aim.x);
	Input.m_TargetY = round_to_int(Aim.y);
	const int Weapon = ChooseWeapon(pCharacter, Distance);
	Input.m_WantedWeapon = Weapon + 1;
	if(pCharacter->GetActiveWeapon() == Weapon && Now % 5 == 0)
		Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
}

// only weapons that hurt zombies: for some classes the laser or grenade builds things instead
int CBotManager::ChooseWeapon(CIcCharacter *pCharacter, float Distance) const
{
	const auto Ready = [&](int Weapon) { return pCharacter->HasWeapon(Weapon) && pCharacter->GetAmmo(static_cast<EWeapon>(Weapon)) != 0; };
	const EPlayerClass Class = pCharacter->GetPlayerClass();

	if(Distance < 60)
		return WEAPON_HAMMER;
	if((Class == EPlayerClass::Sniper || Class == EPlayerClass::Looper) && Ready(WEAPON_LASER))
		return WEAPON_LASER;
	if(Distance < 300 && Ready(WEAPON_SHOTGUN))
		return WEAPON_SHOTGUN;
	if(Ready(WEAPON_GUN))
		return WEAPON_GUN;
	return WEAPON_HAMMER;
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

	if(Now >= Bot.m_NextPlan)
	{
		FindPath(Pos, Goal, Bot.m_Path);
		Bot.m_NextPlan = Now + (Focused ? TickSpeed / 5 : TickSpeed / 2);
		Bot.m_AimError = vec2(Rand() - 0.5f, Rand() - 0.5f) * (Focused ? 0.0f : Rage ? 120.0f : 40.0f);
	}

	const vec2 Waypoint = Direct ? Goal : NextWaypoint(Bot.m_Path, Pos, Goal);
	const vec2 ToWaypoint = Waypoint - Pos;

	Bot.m_StuckTicks = distance(Pos, Bot.m_LastPos) < 2 ? Bot.m_StuckTicks + 1 : 0;
	Bot.m_LastPos = Pos;

	// pull ourselves towards the next point of the path
	if(!Input.m_Hook && Now > Bot.m_HookUntil + TickSpeed / 5)
	{
		if((ToWaypoint.y < -70 || Bot.m_StuckTicks > TickSpeed / 2) && FindHookPoint(Pos, Waypoint, &Bot.m_Anchor))
			Bot.m_HookUntil = Now + (int)(TickSpeed * 0.8f);
	}
	else if(distance(Pos, Bot.m_Anchor) < 50)
		Bot.m_HookUntil = minimum(Bot.m_HookUntil, Now);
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
	else if(Now >= Bot.m_NextJump && (Wall || Gap || Above || Clumsy || Bot.m_StuckTicks > TickSpeed))
	{
		Input.m_Jump = 1;
		Bot.m_NextJump = Now + TickSpeed / 3;
	}

	return Input.m_Hook;
}
