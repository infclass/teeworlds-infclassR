// Climbing planner: tries jumps and hook swings on a copy of the real physics
// before doing them, and performs the one that actually gets the bot further.
#include "bot_manager.h"

#include <base/math.h>
#include <engine/server.h>
#include <engine/shared/config.h>
#include <game/collision.h>
#include <game/gamecore.h>
#include <game/server/gamecontext.h>
#include <game/server/infclass/entities/ic_character.h>
#include <game/server/infclass/ic_gamecontroller.h>
#include <game/server/infclass/ic_player.h>

static constexpr float TILE = 32.0f;
static constexpr int NUM_WALKS = 3; // jump right away or walk a little first
static constexpr int NUM_JUMPS = 4;
static constexpr int NUM_HOOKS = 1 + 11 * 4; // short, long, and twice repeated ones
static constexpr int NUM_MOVES = 3 * NUM_WALKS * NUM_JUMPS * NUM_HOOKS;
static constexpr int MAX_STEPS = 150;
static constexpr int ORDER_STRIDE = 997; // coprime with NUM_MOVES: tries very different moves first

CBotManager::SMove CBotManager::MoveByIndex(int Index)
{
	SMove Move;
	Move.m_Direction = Index % 3 - 1;
	Index /= 3;
	const int Walk = (Index % NUM_WALKS) * 9;
	Index /= NUM_WALKS;
	const int Jumps = Index % NUM_JUMPS;
	Index /= NUM_JUMPS;
	const int Hook = Index % NUM_HOOKS;

	Move.m_Jump1 = Jumps ? Walk : -1;
	Move.m_Jump2 = Jumps >= 2 ? Walk + (Jumps == 2 ? 14 : 24) : -1;
	Move.m_HookStart = -1;
	Move.m_HookEnd = -1;
	Move.m_Repeat = 1;
	Move.m_Angle = 0;
	if(Hook)
	{
		Move.m_Angle = (-165.0f + ((Hook - 1) % 11) * 15.0f) * pi / 180.0f;
		Move.m_HookStart = Walk + (Jumps ? 6 : 0);
		const int Kind = (Hook - 1) / 11;
		Move.m_HookEnd = Move.m_HookStart + (Kind == 1 ? 38 : Kind == 3 ? 24 : 16);
		Move.m_Repeat = Kind >= 2 ? 3 : 1;
	}
	return Move;
}

// how long the mouse needs to get to the hook of a move
int CBotManager::AimTicks(const SBot &Bot, const SMove &Move) const
{
	if(Move.m_HookStart < 0)
		return 1;
	return 4 + (int)(absolute(std::remainder(Move.m_Angle - Bot.m_AimAngle, 2 * pi)) * 7);
}

// the controls of a move at its n-th tick, used both to try it and to do it
void CBotManager::ApplyMove(const SMove &Move, int Step, CNetObj_PlayerInput &Input)
{
	const auto During = [Step](int Start) { return Start >= 0 && Step >= Start && Step < Start + 3; };
	Input.m_Direction = Move.m_Direction;
	Input.m_Jump = During(Move.m_Jump1) || During(Move.m_Jump2);
	const int Hold = Move.m_HookEnd - Move.m_HookStart;
	const int Since = Step - Move.m_HookStart;
	Input.m_Hook = Move.m_HookStart >= 0 && Since >= 0 && Since / (Hold + 4) < Move.m_Repeat && Since % (Hold + 4) < Hold;
	if(Input.m_Hook)
	{
	}
	if(Move.m_HookStart >= 0)
	{
		Input.m_TargetX = round_to_int(std::cos(Move.m_Angle) * 200);
		Input.m_TargetY = round_to_int(std::sin(Move.m_Angle) * 200);
	}
}

// the moment the last button of a move is released
int CBotManager::BusyTicks(const SMove &Move)
{
	int Hooks = 0;
	if(Move.m_HookStart >= 0)
		Hooks = Move.m_HookStart + Move.m_Repeat * (Move.m_HookEnd - Move.m_HookStart + 4);
	return maximum(Hooks, maximum(Move.m_Jump1, Move.m_Jump2) + 12);
}

// how far along the path a position is; higher is better
float CBotManager::PathScore(const std::vector<int> &Path, int From, vec2 Pos) const
{
	CCollision *pCollision = GameServer()->Collision();
	const int Width = pCollision->GetWidth();
	const auto Node = [&](int i) { return vec2((Path[i] % Width) * TILE + TILE / 2, (Path[i] / Width) * TILE + TILE / 2); };
	float Best = -distance(Pos, Node(From)) / TILE;
	const int Last = minimum(From + 30, (int)Path.size() - 1);
	for(int i = From; i <= Last; i++)
	{
		const float Distance = distance(Pos, Node(i));
		if(Distance < 64 && i - From - Distance / 64 > Best && !pCollision->IntersectLine(Pos, Node(i)))
			Best = i - From - Distance / 64;
	}
	return Best;
}

float CBotManager::TryMove(const SBot &Bot, CIcCharacter *pCharacter, const SMove &Move) const
{
	CCollision *pCollision = GameServer()->Collision();
	const CCharacterCore *pReal = pCharacter->Core();

	// a private copy of the tee that doesn't see other players
	CCharacterCore Core;
	Core.Init(nullptr, pCollision);
	Core.m_Pos = pReal->m_Pos;
	Core.m_Vel = pReal->m_Vel;
	Core.m_HookPos = pReal->m_Pos;
	Core.m_Jumped = pReal->m_Jumped;
	Core.m_JumpedTotal = pReal->m_JumpedTotal;
	Core.m_Jumps = pReal->m_Jumps;
	Core.m_EndlessJump = pReal->m_EndlessJump;
	Core.m_Infected = pReal->m_Infected;
	Core.m_HookProtected = pReal->m_HookProtected;
	Core.m_InLove = pReal->m_InLove;
	Core.m_Solo = pReal->m_Solo;
	Core.m_Super = false;
	Core.m_Passenger = nullptr;
	Core.m_IsPassenger = false;

	CCharacterCore::CParams Params(&pCharacter->GetPlayer()->m_NextTuningParams);
	if(pCharacter->GetPlayerClass() == EPlayerClass::Bat)
		Params.m_HookGrabTime = g_Config.m_InfBatHookTime * SERVER_TICK_SPEED;

	CNetObj_PlayerInput Input = Bot.m_Input;
	Input.m_Jump = 0;
	Input.m_Hook = 0;
	const int Busy = BusyTicks(Move);
	for(int Step = 0; Step < MAX_STEPS; Step++)
	{
		ApplyMove(Move, Step, Input);
		Core.m_Input = Input;
		Core.Tick(true, &Params);
		Core.Move(&Params);
		Core.Quantize();

		if(!IsFree((int)(Core.m_Pos.x / TILE), (int)(Core.m_Pos.y / TILE)))
			return -1000.0f; // it kills
		if(Step > Busy && Core.m_Vel.y >= 0 && (pCollision->CheckPoint(Core.m_Pos + vec2(13, 19)) || pCollision->CheckPoint(Core.m_Pos + vec2(-13, 19))))
			break; // landed
	}
	// a short way is a little better than a long one
	return PathScore(Bot.m_Path, Bot.m_PathFrom, Core.m_Pos) - maximum(Busy, 0) * 0.005f;
}

// keeps the move if it is the best one so far
float CBotManager::TestMove(SBot &Bot, CIcCharacter *pCharacter, const SMove &Move)
{
	m_ThinkBudget--;
	const float Score = TryMove(Bot, pCharacter, Move);
	if(Score > Bot.m_BestScore)
	{
		Bot.m_BestScore = Score;
		Bot.m_Move = Move;
		Bot.m_Found = true;
	}
	return Score;
}

// true while the planner has the controls
bool CBotManager::Climb(SBot &Bot, CIcCharacter *pCharacter)
{
	const int Now = Server()->Tick();
	const int TickSpeed = Server()->TickSpeed();
	CNetObj_PlayerInput &Input = Bot.m_Input;

	if(Bot.m_NoClimb)
	{
		Bot.m_MoveStart = 0;
		Bot.m_Candidate = -1;
		return false;
	}

	// doing a move that was tried before
	if(Bot.m_MoveStart)
	{
		const int Step = Now - Bot.m_MoveStart;
		const SMove &Move = Bot.m_Move;
		const int Busy = BusyTicks(Move);
		if(Step < 0)
		{
			// turn the mouse first
			ApplyMove(Move, 0, Input);
			Input.m_Direction = 0;
			Input.m_Jump = 0;
			Input.m_Hook = 0;
			return true;
		}
		if(Step < MAX_STEPS && !(Step > Busy && pCharacter->IsGrounded()))
		{
			ApplyMove(Move, Step, Input);
			return true;
		}
		Bot.m_MoveStart = 0;
		Bot.m_NextPlan = 0;
		Input.m_Hook = 0;
		Input.m_Jump = 0;
		return false;
	}

	if(Bot.m_Candidate < 0)
	{
		if(Now < Bot.m_NextClimb || !pCharacter->IsGrounded() || Bot.m_Path.size() < 3 || length(pCharacter->Velocity()) > 6)
			return false;

		// is the way ahead going up?
		const int Width = GameServer()->Collision()->GetWidth();
		const vec2 Pos = pCharacter->GetPos();
		const auto Node = [&](int i) { return vec2((Bot.m_Path[i] % Width) * TILE + TILE / 2, (Bot.m_Path[i] / Width) * TILE + TILE / 2); };
		int From = 0;
		for(int i = 1; i < (int)Bot.m_Path.size(); i++)
		{
			if(distance(Node(i), Pos) < distance(Node(From), Pos))
				From = i;
		}
		bool Up = Bot.m_StuckTicks > TickSpeed / 2;
		for(int i = From; i < minimum(From + 8, (int)Bot.m_Path.size()) && !Up; i++)
			Up = Node(i).y < Pos.y - 80;
		if(!Up)
			return false;

		Bot.m_PathFrom = From;
		Bot.m_Candidate = random_int(0, NUM_MOVES - 1);
		Bot.m_Tried = 0;
		Bot.m_BestScore = PathScore(Bot.m_Path, From, Pos) + 2.5f; // has to be a real step forward
		Bot.m_Found = false;

		// what worked from this spot before needs no thinking; clumsy bots don't learn
		const int Tile = (int)(Pos.y / TILE) * Width + (int)(Pos.x / TILE);
		for(const auto &[Start, Move] : m_vGoodMoves)
		{
			if(Bot.m_Skill > 0.35f && Start == Tile && TestMove(Bot, pCharacter, Move) >= Bot.m_BestScore && Bot.m_Found)
			{
				Bot.m_Candidate = -1;
				Bot.m_MoveStart = Now + AimTicks(Bot, Bot.m_Move);
				return true;
			}
		}
	}

	// stand still and think; all bots share the time of a tick
	Input.m_Direction = 0;
	Input.m_Jump = 0;
	Input.m_Hook = 0;
	if(!pCharacter->IsGrounded())
	{
		Bot.m_Candidate = -1;
		return false;
	}
	// the worse the bot, the fewer moves it can think of
	const int Limit = Bot.m_Skill < 0.35f ? NUM_MOVES / 6 : Bot.m_Skill < 0.65f ? NUM_MOVES / 2 : NUM_MOVES;
	while(Bot.m_Tried < Limit && m_ThinkBudget > 0)
	{
		// good enough after a while: don't stand there forever
		if(Bot.m_Found && Bot.m_Tried >= 250)
			break;
		SMove Move = MoveByIndex((Bot.m_Candidate + Bot.m_Tried * ORDER_STRIDE) % NUM_MOVES);
		Bot.m_Tried++;
		if(Bot.m_Skill < 0.35f)
			Move.m_Repeat = 1; // wall climbing is beyond them
		TestMove(Bot, pCharacter, Move);
	}
	if(Bot.m_Tried < Limit && !(Bot.m_Found && Bot.m_Tried >= 250))
		return true;

	Bot.m_Candidate = -1;
	Bot.m_NextClimb = Now + (Bot.m_Found ? TickSpeed / 10 : TickSpeed * 2);
	if(!Bot.m_Found)
		return false;
	const vec2 Pos = pCharacter->GetPos();
	if(m_vGoodMoves.size() >= 300)
		m_vGoodMoves.erase(m_vGoodMoves.begin());
	m_vGoodMoves.emplace_back((int)(Pos.y / TILE) * GameServer()->Collision()->GetWidth() + (int)(Pos.x / TILE), Bot.m_Move);
	Bot.m_MoveStart = Now + AimTicks(Bot, Bot.m_Move);
	return true;
}
