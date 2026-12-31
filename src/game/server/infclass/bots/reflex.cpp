// Hook reflexes: what a practised player does without thinking. Every few ticks
// the bot plays dozens of "what if I do this now" moves on a copy of the real
// physics, in the air as well as on the ground, and takes the one that gets it
// furthest along its way. So hooks get chained on walls and used to pick up speed.
#include "bot_manager.h"

#include <base/math.h>
#include <engine/shared/config.h>
#include <game/collision.h>
#include <game/gamecore.h>
#include <game/server/gamecontext.h>
#include <game/server/infclass/entities/ic_character.h>
#include <game/server/infclass/ic_player.h>

static constexpr float TILE = 32.0f;
static constexpr int HORIZON = 36; // how far ahead it looks

float CBotManager::TryAct(const SBot &Bot, CIcCharacter *pCharacter, const SAct &Act) const
{
	CCollision *pCollision = GameServer()->Collision();
	const CCharacterCore *pReal = pCharacter->Core();

	// a private copy of the tee, hook and all, that doesn't see other players
	CCharacterCore Core;
	Core.Init(nullptr, pCollision);
	Core.m_Pos = pReal->m_Pos;
	Core.m_Vel = pReal->m_Vel;
	Core.m_HookPos = pReal->m_HookPos;
	Core.m_HookDir = pReal->m_HookDir;
	Core.m_HookTick = pReal->m_HookTick;
	Core.m_HookState = pReal->m_HookState;
	Core.m_Jumped = pReal->m_Jumped;
	Core.m_JumpedTotal = pReal->m_JumpedTotal;
	Core.m_Jumps = pReal->m_Jumps;
	Core.m_EndlessJump = pReal->m_EndlessJump;
	Core.m_Infected = pReal->m_Infected;
	Core.m_HookProtected = pReal->m_HookProtected;
	Core.m_InLove = pReal->m_InLove;
	Core.m_Solo = pReal->m_Solo;

	CCharacterCore::CParams Params(&pCharacter->GetPlayer()->m_NextTuningParams);
	if(pCharacter->GetPlayerClass() == EPlayerClass::Bat)
		Params.m_HookGrabTime = g_Config.m_InfBatHookTime * SERVER_TICK_SPEED;

	const int Width = pCollision->GetWidth();
	const int Ahead = Bot.m_Path[minimum(Bot.m_PathFrom + 3, (int)Bot.m_Path.size() - 1)];
	const vec2 Next((Ahead % Width) * TILE + TILE / 2, (Ahead / Width) * TILE + TILE / 2);

	CNetObj_PlayerInput Input = Bot.m_Input;
	float Best = -1000.0f;
	for(int Step = 0; Step < HORIZON; Step++)
	{
		ApplyAct(Act, Step, Input);
		// afterwards: just steer the way we want to go
		if(Step >= Act.m_HookEnd && Step > 8)
			Input.m_Direction = Next.x > Core.m_Pos.x + 8 ? 1 : Next.x < Core.m_Pos.x - 8 ? -1 : 0;
		Core.m_Input = Input;
		Core.Tick(true, &Params);
		Core.Move(&Params);
		Core.Quantize();

		if(!IsFree((int)(Core.m_Pos.x / TILE), (int)(Core.m_Pos.y / TILE)))
			return -1000.0f; // it kills
		if(Step % 4 == 3)
			Best = maximum(Best, PathScore(Bot.m_Path, Bot.m_PathFrom, Core.m_Pos) - Step * 0.02f);
	}
	// where it ends matters too, and how fast it is going there
	const float End = PathScore(Bot.m_Path, Bot.m_PathFrom, Core.m_Pos);
	const float Speed = length(Next - Core.m_Pos) > 1 ? dot(Core.m_Vel, normalize(Next - Core.m_Pos)) : 0.0f;
	return Best * 0.5f + End * 0.5f + std::clamp(Speed, -15.0f, 25.0f) * 0.04f;
}

void CBotManager::ApplyAct(const SAct &Act, int Step, CNetObj_PlayerInput &Input)
{
	Input.m_Direction = Act.m_Direction;
	Input.m_Jump = Act.m_Jump && Step >= 1 && Step < 4;
	Input.m_Hook = Step >= Act.m_HookStart && Step < Act.m_HookEnd;
	Input.m_TargetX = round_to_int(std::cos(Act.m_Angle) * 200);
	Input.m_TargetY = round_to_int(std::sin(Act.m_Angle) * 200);
}

// true: the reflexes have the controls this tick
bool CBotManager::Reflex(SBot &Bot, CIcCharacter *pCharacter)
{
	const int Now = Server()->Tick();
	const CCharacterCore *pCore = pCharacter->Core();
	if(!g_Config.m_InfBotReflex || Bot.m_NoClimb || Bot.m_Skill < 0.2f || pCharacter->IsFrozen() || pCharacter->PositionIsLocked() || (int)Bot.m_Path.size() < 4)
	{
		Bot.m_ActUntil = 0;
		return false;
	}

	if(Now >= Bot.m_ActUntil || Now < Bot.m_ActStart)
	{
		const vec2 Pos = pCharacter->GetPos();
		const int Width = GameServer()->Collision()->GetWidth();
		const auto Node = [&](int i) { return vec2((Bot.m_Path[i] % Width) * TILE + TILE / 2, (Bot.m_Path[i] / Width) * TILE + TILE / 2); };
		int From = 0;
		for(int i = 1; i < (int)Bot.m_Path.size(); i++)
		{
			if(distance(Node(i), Pos) < distance(Node(From), Pos))
				From = i;
		}
		if(From >= (int)Bot.m_Path.size() - 2)
			return false;
		Bot.m_PathFrom = From;

		const bool Held = Bot.m_Input.m_Hook || pCore->m_HookState == HOOK_GRABBED;
		const float Aim = std::atan2((float)Bot.m_Sent.m_TargetY, (float)Bot.m_Sent.m_TargetX);
		const float Limit = pCharacter->GetPlayer()->m_NextTuningParams.m_HookLength;
		const int Toward = Node(minimum(From + 3, (int)Bot.m_Path.size() - 1)).x > Pos.x ? 1 : -1;

		float Best = -1000.0f;
		SAct Found{};
		const auto Test = [&](SAct Act, float Cost) {
			const float Score = TryAct(Bot, pCharacter, Act) - Cost;
			if(Score > Best)
			{
				Best = Score;
				Found = Act;
			}
		};
		// just walk and jump
		for(int Direction = -1; Direction <= 1; Direction++)
		{
			for(int Jump = 0; Jump <= 1; Jump++)
				Test(SAct{Direction, Jump != 0, 0, 0, Aim}, 0.0f);
		}
		// hang on to the hook that is out
		if(Held && pCore->m_HookState != HOOK_IDLE)
		{
			for(int Direction = -1; Direction <= 1; Direction++)
			{
				for(int Hold : {8, 22})
					Test(SAct{Direction, false, 0, Hold, Aim}, 0.0f);
			}
		}
		// throw it somewhere else; the worse the bot, the fewer places it thinks of
		const float Spacing = Bot.m_Skill > 0.7f ? 15.0f : Bot.m_Skill > 0.45f ? 25.0f : 40.0f;
		for(float Degrees = -175.0f; Degrees <= 5.0f; Degrees += Spacing)
		{
			const float Angle = Degrees * pi / 180.0f;
			if(!GameServer()->Collision()->IntersectLine(Pos, Pos + direction(Angle) * (Limit + 30.0f)))
				continue; // nothing to grab there
			// the mouse has to get there first, and an old hook has to be let go
			const int Start = (Held ? 2 : 1) + (int)(absolute(std::remainder(Angle - Aim, 2 * pi)) * 4.0f);
			for(int Hold : {12, 30})
			{
				Test(SAct{Toward, false, Start, Start + Hold, Angle}, 0.1f);
				Test(SAct{Toward, true, Start, Start + Hold, Angle}, 0.15f);
			}
			Test(SAct{0, false, Start, Start + 22, Angle}, 0.1f);
		}

		// not getting anywhere like this: leave it to the other tricks
		if(Best < PathScore(Bot.m_Path, From, Pos) + 0.8f)
		{
			Bot.m_ActUntil = 0;
			return false;
		}
		Bot.m_Act = Found;
		Bot.m_ActStart = Now;
		Bot.m_ActUntil = Now + 5 + (int)((1.0f - Bot.m_Skill) * 8);
		// an action is not cut off before the hook is even thrown
		if(Found.m_HookStart > 0)
			Bot.m_ActUntil = maximum(Bot.m_ActUntil, Now + Found.m_HookStart + 4);
	}

	ApplyAct(Bot.m_Act, Now - Bot.m_ActStart, Bot.m_Input);
	Bot.m_HookUntil = 0;
	Bot.m_MoveStart = 0;
	Bot.m_Candidate = -1;
	return true;
}
