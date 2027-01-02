// Players teach the bots: "!rec" records their runs, and the jumps and climbs
// in them become ways the bots can take too; "!boom" marks a place that is good
// for a boom flight. All of it is kept per map in botdata/.
#include "bot_manager.h"

#include <base/math.h>
#include <base/system.h>
#include <engine/server.h>
#include <engine/shared/config.h>
#include <engine/storage.h>
#include <game/collision.h>
#include <game/gamecore.h>
#include <game/server/gamecontext.h>
#include <game/server/infclass/entities/ic_character.h>
#include <game/server/infclass/ic_gamecontroller.h>
#include <game/server/infclass/ic_player.h>
#include <game/server/player.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>

static constexpr float TILE = 32.0f;
static constexpr int MAX_ROUTES = 1500;
static constexpr int MAX_ROUTE_TICKS = 400;

int CBotManager::TileOf(vec2 Pos) const
{
	CCollision *pCollision = GameServer()->Collision();
	const int x = std::clamp((int)(Pos.x / TILE), 0, pCollision->GetWidth() - 1);
	const int y = std::clamp((int)(Pos.y / TILE), 0, pCollision->GetHeight() - 1);
	return y * pCollision->GetWidth() + x;
}

void CBotManager::AddRouteIndex(int Route)
{
	m_RoutesFrom.emplace(m_vRoutes[Route].m_From, Route);
}

void CBotManager::LoadMapData()
{
	CCollision *pCollision = GameServer()->Collision();
	str_copy(m_aLoadedMap, g_Config.m_SvMap);
	m_vRoutes.clear();
	m_RoutesFrom.clear();
	m_vMarks.clear();
	m_vTrail.assign(pCollision->GetWidth() * pCollision->GetHeight(), false);
	for(SBot &Bot : m_aBots)
		Bot.m_Route = 0;

	// what the bots know out of the box, then what the players taught on top
	LoadRoutes("botbase", true);
	LoadRoutes("botdata", false);
	LoadCamps();

	// look at the whole map once now, not bit by bit in the middle of the game
	m_vFree.clear();
	m_vClimb.clear();
	for(int y = 0; y < pCollision->GetHeight(); y++)
	{
		for(int x = 0; x < pCollision->GetWidth(); x++)
		{
			if(IsFree(x, y))
				CanClimbTo(x, y);
		}
	}
}

void CBotManager::LoadRoutes(const char *pFolder, bool Base)
{
	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "%s/%s.txt", pFolder, m_aLoadedMap);
	char *pData = GameServer()->Storage()->ReadFileStr(aPath, IStorage::TYPE_ALL);
	if(!pData)
		return;

	SRoute Route;
	int NumFrames = 0;
	for(const char *pNext = pData; pNext && *pNext;)
	{
		// one line at a time: scanning the whole big file again for every line is slow
		char aLine[160];
		const char *pEnd = str_find(pNext, "\n");
		str_truncate(aLine, sizeof(aLine), pNext, pEnd ? (int)(pEnd - pNext) : str_length(pNext));
		pNext = pEnd ? pEnd + 1 : nullptr;
		const char *pLine = aLine;
		float x, y, VelX, VelY;
		int a, b, c, d, e;
		if(NumFrames > 0 && std::sscanf(pLine, "%d %d %d %d %d", &a, &b, &c, &d, &e) == 5)
		{
			Route.m_vFrames.push_back({a, b, c, d, e});
			if(--NumFrames == 0)
			{
				AddRouteIndex((m_vRoutes.push_back(Route), m_vRoutes.size() - 1));
			}
		}
		else if(std::sscanf(pLine, "mark %f %f", &x, &y) == 2)
			m_vMarks.emplace_back(x, y);
		else if(std::sscanf(pLine, "route %f %f %f %f %d %d %d", &x, &y, &VelX, &VelY, &a, &b, &c) == 7 &&
			a >= 0 && b >= 0 && a < (int)m_vTrail.size() && b < (int)m_vTrail.size() && c > 0 && c <= MAX_ROUTE_TICKS)
		{
			Route = SRoute{vec2(x, y), vec2(VelX, VelY), a, b, 0, {}, Base};
			NumFrames = c;
		}
		else if(std::sscanf(pLine, "trail %d", &a) == 1 && a >= 0 && a < (int)m_vTrail.size())
			m_vTrail[a] = true;
	}
	free(pData);
	dbg_msg("bots", "learned from %s: %d ways, %d boom spots", aPath, (int)m_vRoutes.size(), (int)m_vMarks.size());
}

void CBotManager::SaveMapData() const
{
	IStorage *pStorage = GameServer()->Storage();
	pStorage->CreateFolder("botdata", IStorage::TYPE_SAVE);
	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "botdata/%s.txt", m_aLoadedMap);
	IOHANDLE File = pStorage->OpenFile(aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;

	std::string Data;
	char aLine[256];
	for(const vec2 &Mark : m_vMarks)
	{
		str_format(aLine, sizeof(aLine), "mark %d %d\n", (int)Mark.x, (int)Mark.y);
		Data += aLine;
	}
	for(const SRoute &Route : m_vRoutes)
	{
		if(Route.m_Base)
			continue;
		str_format(aLine, sizeof(aLine), "route %f %f %f %f %d %d %d\n", Route.m_Pos.x, Route.m_Pos.y, Route.m_Vel.x, Route.m_Vel.y, Route.m_From, Route.m_To, (int)Route.m_vFrames.size());
		Data += aLine;
		for(const SFrame &Frame : Route.m_vFrames)
		{
			str_format(aLine, sizeof(aLine), "%d %d %d %d %d\n", Frame.m_Direction, Frame.m_Jump, Frame.m_Hook, Frame.m_TargetX, Frame.m_TargetY);
			Data += aLine;
		}
	}
	for(int i = 0; i < (int)m_vTrail.size(); i++)
	{
		if(m_vTrail[i])
		{
			str_format(aLine, sizeof(aLine), "trail %d\n", i);
			Data += aLine;
		}
	}
	io_write(File, Data.data(), Data.size());
	io_close(File);
}

void CBotManager::Command(int ClientId, const char *pCommand)
{
	CIcCharacter *pCharacter = m_pController->GetCharacter(ClientId);
	SRecorder &Recorder = m_aRecorders[ClientId];
	char aBuf[256];
	const auto Reply = [&](const char *pText) { GameServer()->SendChatTarget(ClientId, pText); };
	const bool Ours = str_comp_nocase(pCommand, "rec") == 0 || str_comp_nocase(pCommand, "boom") == 0 ||
			  str_comp_nocase(pCommand, "unboom") == 0 || str_comp_nocase(pCommand, "forget") == 0;
	const bool Camp = str_comp_nocase(pCommand, "camp") == 0 || str_comp_nocase(pCommand, "nocamp") == 0 || str_comp_nocase(pCommand, "uncamp") == 0;
	// not teaching but playing: humans only, or zombies could lure the team
	if(str_comp_nocase(pCommand, "here") == 0)
	{
		if(pCharacter && pCharacter->IsAlive() && pCharacter->IsHuman())
		{
			m_CallPos = pCharacter->GetPos();
			m_CallUntil = Server()->Tick() + Server()->TickSpeed() * 45;
			m_HasCamp = true;
			m_Camp = m_CallPos;
			Reply("Боты идут к тебе на 45 секунд");
		}
		else
			Reply("!here работает, только пока ты живой человек");
		return;
	}
	if(!Ours && !Camp)
		return;
	if(!g_Config.m_InfBotTeach)
	{
		Reply("Обучение ботов выключено (inf_bot_teach 0)");
		return;
	}

	if(Camp)
	{
		CampCommand(ClientId, pCommand);
		return;
	}

	if(str_comp_nocase(pCommand, "rec") == 0)
	{
		if(Recorder.m_Active)
		{
			str_format(aBuf, sizeof(aBuf), "Запись окончена: %d новых приёмов. Всего на карте: %d", Recorder.m_NumSaved, (int)m_vRoutes.size());
			Recorder = SRecorder();
			SaveMapData();
		}
		else
		{
			Recorder = SRecorder();
			Recorder.m_Active = true;
			str_copy(aBuf, "Запись пошла! Бегай по карте, прыгай, цепляйся. Ещё раз !rec, чтобы сохранить");
		}
		Reply(aBuf);
		return;
	}
	if(str_comp_nocase(pCommand, "forget") == 0)
	{
		m_vRoutes.clear();
		m_RoutesFrom.clear();
		std::fill(m_vTrail.begin(), m_vTrail.end(), false);
		SaveMapData();
		LoadMapData();
		Reply("Боты забыли все записанные пробежки на этой карте (метки !boom остались)");
		return;
	}

	if(!pCharacter || !pCharacter->IsAlive())
	{
		Reply("Сначала надо быть живым на том месте");
		return;
	}
	const vec2 Pos = pCharacter->GetPos();
	const auto Near = std::find_if(m_vMarks.begin(), m_vMarks.end(), [&](const vec2 &Mark) { return distance(Mark, Pos) < 96; });
	if(str_comp_nocase(pCommand, "boom") == 0)
	{
		if(Near != m_vMarks.end())
			*Near = Pos;
		else if(m_vMarks.size() < 100)
			m_vMarks.push_back(Pos);
		str_format(aBuf, sizeof(aBuf), "Место для бумфлая запомнено (всего на карте: %d). Убрать: !unboom", (int)m_vMarks.size());
	}
	else if(Near != m_vMarks.end())
	{
		m_vMarks.erase(Near);
		str_copy(aBuf, "Метка убрана");
	}
	else
		str_copy(aBuf, "Рядом нет метки");
	SaveMapData();
	Reply(aBuf);
}

// a jump or a climb from Start to End of the recorded moments
void CBotManager::SaveRoute(int ClientId, int Start, int End)
{
	SRecorder &Recorder = m_aRecorders[ClientId];
	const auto &vMoments = Recorder.m_vMoments;
	const int From = TileOf(vMoments[Start].m_Pos);
	const int To = TileOf(vMoments[End].m_Pos);
	const vec2 Way = vMoments[End].m_Pos - vMoments[Start].m_Pos;
	// only what walking can't do: up, or far across
	if(From == To || End - Start > MAX_ROUTE_TICKS || (Way.y > -80 && absolute(Way.x) < 180))
		return;

	SRoute Route{vMoments[Start].m_Pos, vMoments[Start].m_Vel, From, To, 0, {}};
	for(int i = Start + 1; i <= End; i++)
		Route.m_vFrames.push_back(vMoments[i].m_Frame);

	CIcCharacter *pCharacter = m_pController->GetCharacter(ClientId);
	vec2 Landing;
	const vec2 Target((To % GameServer()->Collision()->GetWidth()) * TILE + TILE / 2, (To / GameServer()->Collision()->GetWidth()) * TILE + TILE / 2);
	if(!pCharacter || !SimulateRoute(pCharacter, Route, 0.0f, &Landing, true) || distance(Landing, Target) > 80)
		return;

	for(SRoute &Old : m_vRoutes)
	{
		if(Old.m_From == From && Old.m_To == To)
		{
			if(Route.m_vFrames.size() < Old.m_vFrames.size())
				Old = Route;
			return;
		}
	}
	if((int)m_vRoutes.size() >= MAX_ROUTES)
		return;
	m_vRoutes.push_back(Route);
	AddRouteIndex(m_vRoutes.size() - 1);
	Recorder.m_NumSaved++;
	m_Unsaved = true;
}

void CBotManager::Record(int ClientId)
{
	SRecorder &Recorder = m_aRecorders[ClientId];
	CIcCharacter *pCharacter = m_pController->GetCharacter(ClientId);
	if(!pCharacter || !pCharacter->IsAlive())
	{
		Recorder.m_vMoments.clear();
		Recorder.m_Takeoff = -1;
		return;
	}

	const CNetObj_PlayerInput &Input = pCharacter->Core()->m_Input;
	SRecorder::SMoment Moment;
	Moment.m_Frame = {Input.m_Direction, Input.m_Jump ? 1 : 0, Input.m_Hook ? 1 : 0, Input.m_TargetX, Input.m_TargetY};
	Moment.m_Pos = pCharacter->GetPos();
	Moment.m_Vel = pCharacter->Core()->m_Vel;
	Moment.m_Grounded = pCharacter->IsGrounded();

	auto &vMoments = Recorder.m_vMoments;
	// a teleport or a death in between breaks the run
	if(!vMoments.empty() && distance(vMoments.back().m_Pos, Moment.m_Pos) > 120)
	{
		vMoments.clear();
		Recorder.m_Takeoff = -1;
	}
	vMoments.push_back(Moment);
	m_vTrail[TileOf(Moment.m_Pos)] = true;
	const int Now = vMoments.size() - 1;

	if(Recorder.m_Takeoff < 0)
	{
		if(!Moment.m_Grounded || Moment.m_Frame.m_Hook)
			Recorder.m_Takeoff = Now;
		else if(Now > 150)
			vMoments.erase(vMoments.begin(), vMoments.end() - 100);
		return;
	}
	if(!Moment.m_Grounded)
	{
		if(Now - Recorder.m_Takeoff > MAX_ROUTE_TICKS)
		{
			vMoments.clear();
			Recorder.m_Takeoff = -1;
		}
		return;
	}

	// landed: the way starts where the run-up did
	const int Takeoff = Recorder.m_Takeoff;
	int Start = maximum(0, Takeoff - 12);
	for(int i = Takeoff - 1; i >= maximum(0, Takeoff - 50); i--)
	{
		if(vMoments[i].m_Grounded && absolute(vMoments[i].m_Vel.x) < 2)
		{
			Start = i;
			break;
		}
	}
	SaveRoute(ClientId, Start, Now);
	Recorder.m_Takeoff = -1;
}

void CBotManager::UpdateTeaching()
{
	if(str_comp(m_aLoadedMap, g_Config.m_SvMap) != 0)
		LoadMapData();

	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CPlayer *pPlayer = GameServer()->m_apPlayers[i];
		if(!pPlayer || Server()->ClientIsBot(i))
		{
			m_aRecorders[i].m_Active = false;
			continue;
		}
		if(pPlayer->m_BotCommandTick > m_aCommandTick[i])
		{
			m_aCommandTick[i] = pPlayer->m_BotCommandTick;
			Command(i, pPlayer->m_aBotCommand);
		}
		if(m_aRecorders[i].m_Active)
			Record(i);
	}

	// a crash or a map change must not eat a long recording
	if(m_Unsaved && Server()->Tick() % (Server()->TickSpeed() * 10) == 0)
	{
		SaveMapData();
		m_Unsaved = false;
	}
}

// where a bot lands if it repeats the way from its own position, Twist turns the hook aim a bit
bool CBotManager::SimulateRoute(CIcCharacter *pCharacter, const SRoute &Route, float Twist, vec2 *pEnd, bool FromRouteStart) const
{
	CCollision *pCollision = GameServer()->Collision();
	const CCharacterCore *pReal = pCharacter->Core();
	CCharacterCore Core;
	Core.Init(nullptr, pCollision);
	Core.m_Pos = pReal->m_Pos;
	Core.m_Vel = pReal->m_Vel;
	Core.m_HookPos = pReal->m_Pos;
	Core.m_Jumped = pReal->m_Jumped;
	Core.m_JumpedTotal = pReal->m_JumpedTotal;
	Core.m_Jumps = pReal->m_Jumps;
	Core.m_Infected = pReal->m_Infected;
	Core.m_Solo = pReal->m_Solo;

	if(FromRouteStart)
	{
		Core.m_Pos = Core.m_HookPos = Route.m_Pos;
		Core.m_Vel = Route.m_Vel;
		Core.m_Jumped = 0;
		Core.m_JumpedTotal = 0;
	}

	CCharacterCore::CParams Params(&pCharacter->GetPlayer()->m_NextTuningParams);
	CNetObj_PlayerInput Input = {};
	for(const SFrame &Frame : Route.m_vFrames)
	{
		const vec2 Aim = vec2(Frame.m_TargetX, Frame.m_TargetY);
		const float Angle = std::atan2(Aim.y, Aim.x) + Twist;
		Input.m_Direction = Frame.m_Direction;
		Input.m_Jump = Frame.m_Jump;
		Input.m_Hook = Frame.m_Hook;
		Input.m_TargetX = round_to_int(std::cos(Angle) * maximum(length(Aim), 60.0f));
		Input.m_TargetY = round_to_int(std::sin(Angle) * maximum(length(Aim), 60.0f));
		Core.m_Input = Input;
		Core.Tick(true, &Params);
		Core.Move(&Params);
		Core.Quantize();
		if(!IsFree((int)(Core.m_Pos.x / TILE), (int)(Core.m_Pos.y / TILE)))
			return false;
	}
	*pEnd = Core.m_Pos;
	return true;
}

bool CBotManager::Replay(SBot &Bot, CIcCharacter *pCharacter)
{
	if(!Bot.m_Route || Bot.m_Route > (int)m_vRoutes.size())
		return false;
	const SRoute &Route = m_vRoutes[Bot.m_Route - 1];
	if(Bot.m_RouteStep >= (int)Route.m_vFrames.size())
	{
		Bot.m_Route = 0;
		Bot.m_NextPlan = 0;
		Bot.m_NextRoute = Server()->Tick() + Server()->TickSpeed() / 2;
		return false;
	}

	const SFrame &Frame = Route.m_vFrames[Bot.m_RouteStep++];
	const vec2 Aim = vec2(Frame.m_TargetX, Frame.m_TargetY);
	const float Angle = std::atan2(Aim.y, Aim.x) + Bot.m_AimError.x * 0.0001f;
	CNetObj_PlayerInput &Input = Bot.m_Input;
	Input.m_Direction = Frame.m_Direction;
	Input.m_Jump = Frame.m_Jump;
	Input.m_Hook = Frame.m_Hook;
	Input.m_TargetX = round_to_int(std::cos(Angle) * maximum(length(Aim), 60.0f));
	Input.m_TargetY = round_to_int(std::sin(Angle) * maximum(length(Aim), 60.0f));
	Bot.m_Climbing = true;
	Bot.m_Replay = true;
	Bot.m_HookUntil = 0;
	Bot.m_MoveStart = 0;
	Bot.m_Candidate = -1;
	return true;
}

// true: the recorded run has the controls; may also move the waypoint to where one starts
bool CBotManager::FollowRoute(SBot &Bot, CIcCharacter *pCharacter, vec2 *pWaypoint)
{
	if(Replay(Bot, pCharacter))
		return true;
	const int Now = Server()->Tick();
	if(m_vRoutes.empty() || Bot.m_Path.size() < 2 || Now < Bot.m_NextRoute)
		return false;

	// is the next part of the path one of the recorded ways?
	const vec2 Pos = pCharacter->GetPos();
	const int Width = GameServer()->Collision()->GetWidth();
	const auto Center = [&](int Tile) { return vec2((Tile % Width) * TILE + TILE / 2, (Tile / Width) * TILE + TILE / 2); };
	for(int i = 0; i + 1 < (int)Bot.m_Path.size(); i++)
	{
		const auto [First, Last] = m_RoutesFrom.equal_range(Bot.m_Path[i]);
		for(auto It = First; It != Last; ++It)
		{
			SRoute &Route = m_vRoutes[It->second];
			if(Route.m_To != Bot.m_Path[i + 1] || Now < Route.m_BadUntil || distance(Pos, Route.m_Pos) > 200)
				continue;
			if(distance(Pos, Route.m_Pos) > 40)
			{
				if(distance(Pos, Center(Route.m_From)) < 120)
					*pWaypoint = Route.m_Pos;
				return false;
			}
			if(!pCharacter->IsGrounded())
				return false;

			// run-up: stand where the player stood
			const float Off = Route.m_Pos.x - Pos.x;
			if(absolute(Route.m_Vel.x) < 2 && (absolute(Off) > 6 || absolute(pCharacter->Velocity().x) > 1.5f))
			{
				const float Want = Off - pCharacter->Velocity().x * 4;
				Bot.m_Input.m_Direction = absolute(Want) > 4 ? (Want > 0 ? 1 : -1) : 0;
				Bot.m_Input.m_Jump = 0;
				Bot.m_Input.m_Hook = 0;
				Bot.m_Climbing = true;
				return true;
			}

			// a skilled bot knows whether it will make it, a clumsy one sometimes just tries
			const bool Guess = random_float() < (1.0f - Bot.m_Skill) * 0.3f;
			vec2 End;
			bool Works = Guess;
			for(int Try = 0; Try < 5 && !Works; Try++)
			{
				const float Twist = (Try == 0 ? 0.0f : (Try % 2 ? 0.04f : -0.04f) * ((Try + 1) / 2));
				Works = SimulateRoute(pCharacter, Route, Twist, &End) && distance(End, Center(Route.m_To)) < 80;
				if(Works)
					Bot.m_AimError.x = Twist * 10000.0f;
			}
			if(!Works)
			{
				Route.m_BadUntil = Now + Server()->TickSpeed() * 20;
				Bot.m_NextPlan = 0;
				return false;
			}
			if(Guess)
				Bot.m_AimError.x = (random_float() - 0.5f) * 1500.0f;
			Bot.m_Route = It->second + 1;
			Bot.m_RouteStep = 0;
			return Replay(Bot, pCharacter);
		}
	}
	return false;
}
