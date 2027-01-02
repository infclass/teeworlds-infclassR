#ifndef GAME_SERVER_INFCLASS_BOTS_BOT_MANAGER_H
#define GAME_SERVER_INFCLASS_BOTS_BOT_MANAGER_H

#include <base/vmath.h>
#include <engine/shared/protocol.h>
#include <game/infclass/damage_type.h>
#include <game/generated/protocol.h>

#include <unordered_map>
#include <vector>

#define SAY(Cid, Lines, Chance) Say(Cid, Lines, (int)std::size(Lines), Chance)
// for messages a player has to read to play along
#define TELL(Cid, Lines) Say(Cid, Lines, (int)std::size(Lines), 1.0f, true)

enum class EPlayerClass;

class CIcGameController;
class CIcPlayer;
class CIcCharacter;
class CGameContext;
class IServer;

// Server-side bots: they join as normal players, but their input is generated here.
class CBotManager
{
public:
	explicit CBotManager(CIcGameController *pController);

	void Tick();
	void OnRoundStart();
	void OnRoundEnd();
	void OnDeath(int Victim, EDamageType DamageType, int Killer);

private:
	enum class EMood
	{
		Calm,
		Cheerful,
		Rage, // clumsy
		Focused, // rare and dangerous
	};

	// a jump and hook combination for the climbing planner (planner.cpp)
	struct SMove
	{
		int m_Direction;
		int m_Jump1;
		int m_Jump2;
		int m_HookStart;
		int m_HookEnd;
		int m_Repeat; // the hook is thrown again this many times, to climb walls
		float m_Angle;
	};

	// one tick of a recorded run
	struct SFrame
	{
		int m_Direction;
		int m_Jump;
		int m_Hook;
		int m_TargetX;
		int m_TargetY;
	};

	// a way a real player got from one place to another (teach.cpp)
	struct SRoute
	{
		vec2 m_Pos;
		vec2 m_Vel;
		int m_From; // tiles
		int m_To;
		int m_BadUntil; // bots failed it lately
		std::vector<SFrame> m_vFrames;
		bool m_Base = false; // came with the game, not to be saved again
	};

	// what a real player is doing right now, while recording
	struct SRecorder
	{
		struct SMoment
		{
			SFrame m_Frame;
			vec2 m_Pos;
			vec2 m_Vel;
			bool m_Grounded;
		};
		bool m_Active = false;
		std::vector<SMoment> m_vMoments;
		int m_Takeoff = -1; // index of the first moment in the air
		int m_NumSaved = 0;
	};

	// one short action of the hook reflexes
	struct SAct
	{
		int m_Direction;
		bool m_Jump;
		int m_HookStart; // ticks after the start
		int m_HookEnd;
		float m_Angle;
	};

	// what is known about one place to hold out in (camps.cpp)
	struct SCampSpot
	{
		vec2 m_Pos;
		float m_Held; // defender-seconds
		float m_Fallen;
		int m_Mark; // a player's word: 1 good, -1 never
	};

	struct SBot
	{
		bool m_Active;
		// character traits, 0..1, rerolled every round
		float m_Temper;
		float m_Playful;
		float m_Cocky;
		float m_Skill; // reaction, aim and movement

		EMood m_Mood;
		int m_MoodUntil;
		int m_NextChat;
		int m_NextThink;
		int m_HookUntil;
		int m_NextJump;
		int m_DeathStreak;
		int m_LastKills;
		bool m_WasAlive;
		bool m_WasHuman;
		float m_BestDistance;
		int m_ProgressTick;
		int m_NextAbility;
		int m_ComboTick; // start of a two-step ability
		vec2 m_LastPos;
		int m_StuckTicks;
		vec2 m_ProgressPos; // to notice running into the same place for seconds
		int m_ProgressPosTick;
		int m_LastNavigate;
		int m_NextSwing;

		bool m_Flank; // likes to come from the other side
		int m_DodgeUntil;
		int m_DodgeDirection;
		int m_NextDodge;
		vec2 m_AimError;
		CNetObj_PlayerInput m_Input;

		// human-like hands
		CNetObj_PlayerInput m_Sent; // what the game gets
		float m_AimAngle;
		int m_PendingPress; // a shot waiting for the hand to arrive
		float m_PendingAngle;
		int m_PendingWeapon;
		bool m_Tracking; // keeping the sights on an enemy this tick
		int m_NextShot;
		vec2 m_TurretSpot; // where the hero wants the next turret
		int m_TurretSpotTick; // 0: none chosen
		int m_NextRocket;
		vec2 m_WallSpot; // where the engineer's last wall stood
		int m_WallTick; // 0: none
		vec2 m_Escape; // where it is running to
		int m_EscapeUntil;
		int m_BigTurnTick;
		int m_LostTick; // when the last enemy got out of sight
		int m_SeenTick; // since when an enemy is in sight
		int m_ReachTick; // since when a victim is in hammer reach
		int m_TurnTick;

		// climbing planner
		int m_Tried;
		bool m_Climbing; // it has the controls this tick
		bool m_NoClimb; // no time to think: enemy in sight or busy with an ability
		SMove m_Move;
		int m_MoveStart; // 0: not doing a move
		int m_Candidate; // next move to try, -1: not thinking
		float m_BestScore;
		bool m_Found;
		int m_PathFrom;
		int m_NextClimb;

		// hook reflexes
		SAct m_Act;
		int m_ActStart;
		int m_ActUntil;

		// repeating a recorded run
		int m_Route; // index + 1, 0: none
		int m_RouteStep;
		bool m_Replay; // the aim comes from a human, don't smooth it again
		int m_NextRoute;

		// wandering while nothing happens
		vec2 m_Roam;
		int m_NextRoam;
		// a camp that can't be reached is given up on for a while
		vec2 m_CampTried;
		float m_CampBest;
		int m_CampBestTick;
		int m_CampGiveUp;
		int m_CampLast; // when it was last on the way there
		int m_PrepareSince; // on the way to set up a defence since
		int m_PrepareAfter;

		// navigation
		std::vector<int> m_Path; // tile indices from the bot to its target
		int m_NextPlan;
		vec2 m_Anchor; // where the hook is aimed
		int m_SideStep; // -1 or 1 while walking out from under a ledge
		int m_SideStepUntil;
	};

	CGameContext *GameServer() const;
	IServer *Server() const;

	void UpdateBotCount();
	bool AddBot();
	void RemoveBot(int ClientId);
	void NewIdentity(int ClientId);

	void Think(int ClientId, CIcPlayer *pPlayer);
	void PlayZombie(int ClientId, CIcCharacter *pCharacter);
	void PlayHuman(int ClientId, CIcCharacter *pCharacter);
	int ChooseWeapon(CIcCharacter *pCharacter, float Distance) const;
	static void Idle(SBot &Bot);
	bool Navigate(SBot &Bot, CIcCharacter *pCharacter, vec2 Goal, bool Direct);
	void SetMood(int ClientId, EMood Mood, float Seconds);
	void Say(int ClientId, const char *const *ppLines, int NumLines, float Chance, bool Important = false);
	void QueueChat(int ClientId, const char *pText, int Delay);
	void SendQueuedChat();
	CIcCharacter *FindClosest(int ClientId, vec2 From, bool Infected, bool RealOnly) const;

	// learning from the players (teach.cpp)
	void UpdateTeaching();
	void Command(int ClientId, const char *pCommand);
	void Record(int ClientId);
	void SaveRoute(int ClientId, int Start, int End);
	void LoadMapData();
	void SaveMapData() const;
	int TileOf(vec2 Pos) const;
	void AddRouteIndex(int Route);
	bool Replay(SBot &Bot, CIcCharacter *pCharacter);
	bool SimulateRoute(CIcCharacter *pCharacter, const SRoute &Route, float Twist, vec2 *pEnd, bool FromRouteStart = false) const;
	void LoadRoutes(const char *pFolder, bool Base);
	bool FollowRoute(SBot &Bot, CIcCharacter *pCharacter, vec2 *pWaypoint);

	std::vector<SRoute> m_vRoutes;
	std::unordered_multimap<int, int> m_RoutesFrom; // start tile -> route
	std::vector<vec2> m_vMarks; // places a player called good for a boom flight
	std::vector<bool> m_vTrail; // tiles players went through
	SRecorder m_aRecorders[MAX_CLIENTS];
	char m_aLoadedMap[128] = "";
	bool m_Unsaved = false;
	int m_aCommandTick[MAX_CLIENTS] = {};

	// chat about what happens around (reactions.cpp)
	void UpdateReactions();
	void React(int ClientId, const char *const *ppLines, int NumLines, const char *pName, int Emoticon);

	// zombies working in pairs (combo.cpp)
	void UpdateCombo();
	bool PlayCombo(int ClientId, CIcCharacter *pCharacter);
	void EndCombo(float Pause);
	bool FindLaunchSpot(vec2 From, vec2 *pSpot, vec2 *pTarget, vec2 *pVel) const;
	bool IsExtraRider(int ClientId) const;
	bool HumanAbove(vec2 From) const;
	void AskPlayerForRide(int Boomer);
	void AnswerLaunchRequests();

	// human classes (humans.cpp)
	void ChooseClass(CIcPlayer *pPlayer);
	CIcCharacter *PickTarget(int ClientId, vec2 From) const;
	bool EscapeSpot(vec2 From, vec2 *pSpot) const;
	bool Swarmed(int ClientId, vec2 Pos) const;
	bool NearInfection(vec2 Pos, int Tiles) const;
	bool CampReachable(SBot &Bot, vec2 Pos);
	bool Risky(int ClientId, CIcCharacter *pCharacter, vec2 Goal) const;
	bool FindHoldPoint(vec2 Pos, vec2 Puller, vec2 *pAnchor) const;
	bool HeroErrand(int ClientId, CIcCharacter *pCharacter, vec2 *pGoal, bool *pPlacing);
	bool FindTurretSpot(int ClientId, vec2 From, vec2 *pSpot) const;
	bool RocketJump(SBot &Bot, CIcCharacter *pCharacter, vec2 Waypoint);
	bool HumanGoal(int ClientId, CIcCharacter *pCharacter, CIcCharacter *pZombie, vec2 *pGoal);
	bool UseAbility(int ClientId, CIcCharacter *pCharacter, CIcCharacter *pZombie, CIcCharacter *pIncoming);
	bool PlaceTrap(int ClientId, CIcCharacter *pCharacter, vec2 From, bool Early);
	bool IsNarrow(vec2 Pos) const;
	bool BuildWall(int ClientId, CIcCharacter *pCharacter, float Distance);
	bool FindWall(int ClientId, CIcCharacter *pCharacter, vec2 *pPos) const;
	bool WallErrand(int ClientId, CIcCharacter *pCharacter, vec2 *pGoal, bool *pPlacing);
	CIcCharacter *FindPatient(int ClientId, vec2 From) const;
	int ZombiesAround(vec2 Pos, float Radius) const;
	bool Ricochet(vec2 From, vec2 Target, vec2 *pAim) const;

	// zombie classes (zombies.cpp)
	CIcCharacter *FindFight(vec2 From) const;
	CIcCharacter *FindPrey(vec2 From, EPlayerClass Hunter) const;
	CIcCharacter *FindCrowd(vec2 From) const;
	bool HideSpot(vec2 From, vec2 Victim, vec2 *pSpot) const;
	CIcCharacter *FindFrozenFriend(int ClientId, vec2 From) const;
	bool ShouldExplode(int ClientId, vec2 Pos) const;
	bool BlastSpot(vec2 From, vec2 Victim, vec2 *pSpot) const;

	// climbing planner (planner.cpp)
	static SMove MoveByIndex(int Index);
	int AimTicks(const SBot &Bot, const SMove &Move) const;
	static void ApplyMove(const SMove &Move, int Step, CNetObj_PlayerInput &Input);
	static int BusyTicks(const SMove &Move);
	float PathScore(const std::vector<int> &Path, int From, vec2 Pos) const;
	float TryMove(const SBot &Bot, CIcCharacter *pCharacter, const SMove &Move) const;
	bool Climb(SBot &Bot, CIcCharacter *pCharacter);

	// hook reflexes (reflex.cpp)
	float TryAct(const SBot &Bot, CIcCharacter *pCharacter, const SAct &Act) const;
	static void ApplyAct(const SAct &Act, int Step, CNetObj_PlayerInput &Input);
	bool Reflex(SBot &Bot, CIcCharacter *pCharacter);
	float TestMove(SBot &Bot, CIcCharacter *pCharacter, const SMove &Move);

	// hands (bot_manager.cpp)
	float ReactionTime(const SBot &Bot) const;
	void Humanize(SBot &Bot);
	bool AvoidOwnBombs(int ClientId, CIcCharacter *pCharacter, vec2 *pAway);
	bool Fly(SBot &Bot, CIcCharacter *pCharacter, vec2 Waypoint);

	// places remembered (camps.cpp)
	SCampSpot *FindCampSpot(vec2 Pos, bool Create);
	float CampExperience(vec2 Pos) const;
	void LoadCamps();
	void SaveCamps() const;
	void CampCommand(int ClientId, const char *pCommand);
	void LearnCamp(int Defenders, int Lost, int Zombies);
	std::vector<SCampSpot> m_vCampSpots;
	// bases and trap places drawn by hand for each map (botbase/<map>.plan.txt)
	struct SPlanCamp
	{
		vec2 m_Pos;
		bool m_Good;
		std::vector<vec2> m_vTraps;
	};
	std::vector<SPlanCamp> m_vPlan;
	// boom launches worked out for each map: where to stand, where it gets, how fast
	struct SPlanBoom
	{
		vec2 m_Spot;
		vec2 m_Target;
		vec2 m_Vel;
	};
	std::vector<SPlanBoom> m_vBooms;
	void LoadPlan();
	bool PickPlanned(vec2 TeamCenter, const std::vector<vec2> &vZombies, vec2 *pCamp) const;
	bool m_WasInfection = false;
	vec2 m_CallPos; // where a player wants the team, for a while
	// defences put up before anybody comes (humans.cpp)
	bool Prepare(int ClientId, CIcCharacter *pCharacter, vec2 *pGoal, bool *pPlacing);
	bool FindGuardSpot(int ClientId, vec2 *pSpot, vec2 *pFrom, int Layer = 0) const;
	int m_CallUntil = 0;

	// the human team as a whole (team.cpp)
	void UpdateTeam();
	int Climbs(const std::vector<int> &Path) const;
	bool PickCamp(vec2 TeamCenter, vec2 *pCamp) const;

	// wandering (humans.cpp)
	void Roam(int ClientId, CIcCharacter *pCharacter, CIcCharacter *pFriend);

	// navigation (navigation.cpp)
	bool IsFree(int x, int y) const;
	bool CanClimbTo(int x, int y) const;
	bool HasSupport(int x, int y) const;
	void FindPath(vec2 From, vec2 To, std::vector<int> &Path) const;
	vec2 NextWaypoint(const std::vector<int> &Path, vec2 Pos, vec2 Target) const;
	int LedgeSide(vec2 Pos, vec2 Waypoint) const;
	void Flank(vec2 Pos, vec2 Goal, std::vector<int> &Path);
	void Dodge(SBot &Bot, CIcCharacter *pCharacter);
	bool AskForPull(int ClientId, float Range);
	void UpdatePull();
	void PlayPull(int ClientId, CIcCharacter *pCharacter);
	void AnswerPullRequests();
	void MarkStuck(vec2 Pos, const std::vector<int> &Path);
	bool FindSwingPoint(vec2 Pos, int Direction, vec2 *pAnchor) const;
	bool FindHookPoint(vec2 Pos, vec2 Waypoint, vec2 *pAnchor) const;

	CIcGameController *m_pController;
	std::vector<std::pair<int, SMove>> m_vGoodMoves; // start tile and a move that worked from there
	vec2 m_Camp = vec2(0, 0); // where the human bots gather
	bool m_HasCamp = false;
	int m_CampTick = 0; // when it was chosen
	int m_RetreatTick = 0;
	int m_NumHumans = 0;
	// a boomer launching another zombie up to the humans
	int m_Boomer = -1;
	int m_Jumper = -1;
	int m_ComboStart = 0;
	int m_LaunchTick = 0; // 0: not exploded yet
	int m_NextCombo = 0;
	vec2 m_LaunchSpot = vec2(0, 0);
	vec2 m_LaunchTarget = vec2(0, 0);
	vec2 m_LaunchVel = vec2(0, 0); // zero: not a planned flight
	int m_aExtra[2] = {-1, -1}; // more riders on the same boom
	int m_ReadyTick = 0; // since the first rider has been on
	int m_AskTick = 0; // a real boomer was asked, waiting for a heart
	bool m_Agreed = false;
	bool m_Requested = false; // a real zombie called the boomer
	int m_aAnswered[MAX_CLIENTS] = {}; // tick of the last request dealt with
	bool m_OnHeadInside = false;
	int m_OnHeadTick = 0; // the last time the jumper was in place
	int m_NextLaugh = 0;
	int m_NextThanks = 0; // one "thx" now and then is enough
	int m_aLastArmor[MAX_CLIENTS] = {}; // to notice being healed
	bool m_aPanicked[MAX_CLIENTS] = {};
	// chat goes out one message at a time, like people typing
	struct SChatLine
	{
		int m_ClientId;
		int m_Tick;
		char m_aText[128];
	};
	std::vector<SChatLine> m_vChat;
	int m_NextChatSlot = 0;

	// one bot pulling another one (or a player) up with the hook
	int m_Puller = -1;
	int m_Pulled = -1;
	int m_PullStart = 0;
	int m_NextPull = 0;
	int m_aPullAnswered[MAX_CLIENTS] = {};

	std::vector<int> m_vAvoid; // tiles the straight way takes, for flankers
	int m_AvoidStamp = 0;
	int m_ActiveAvoid = 0; // the stamp FindPath has to steer clear of

	std::vector<int> m_vStuckUntil; // tiles where bots got stuck lately
	int m_ThinkBudget = 0; // moves the planner may still try in this tick
	mutable std::vector<signed char> m_vClimb; // per tile cache of CanClimbTo, -1 is unknown
	mutable std::vector<signed char> m_vFree; // the same for IsFree
	SBot m_aBots[MAX_CLIENTS] = {};
};

#endif
