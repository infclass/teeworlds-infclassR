#include "bot_manager.h"

#include <base/math.h>
#include <game/collision.h>
#include <game/mapitems.h>
#include <game/server/gamecontext.h>
#include <game/server/infclass/ic_gamecontroller.h>

#include <algorithm>
#include <functional>
#include <queue>

static constexpr float TILE = 32.0f;

static vec2 TileCenter(int Index, int Width)
{
	return vec2((Index % Width) * TILE + TILE / 2, (Index / Width) * TILE + TILE / 2);
}

// not a wall and not a kill zone
bool CBotManager::IsFree(int x, int y) const
{
	CCollision *pCollision = GameServer()->Collision();
	if(x < 0 || y < 0 || x >= pCollision->GetWidth() || y >= pCollision->GetHeight())
		return false;

	// asked thousands of times for one path, and the map does not change
	if((int)m_vFree.size() != pCollision->GetWidth() * pCollision->GetHeight())
		m_vFree.assign(pCollision->GetWidth() * pCollision->GetHeight(), -1);
	signed char &Known = m_vFree[y * pCollision->GetWidth() + x];
	if(Known >= 0)
		return Known;
	const vec2 Center(x * TILE + TILE / 2, y * TILE + TILE / 2);
	const int Zone = m_pController->GetDamageZoneValueAt(Center);
	Known = !pCollision->CheckPoint(Center) && Zone != ZONE_DAMAGE_DEATH && Zone != ZONE_DAMAGE_DEATH_INFECTED;
	return Known;
}

// can a tee get up to this tile: by jumping from ground below, or by hooking something above
bool CBotManager::CanClimbTo(int x, int y) const
{
	CCollision *pMap = GameServer()->Collision();
	if((int)m_vClimb.size() != pMap->GetWidth() * pMap->GetHeight())
		m_vClimb.assign(pMap->GetWidth() * pMap->GetHeight(), -1);
	signed char &Known = m_vClimb[y * pMap->GetWidth() + x];
	if(Known < 0)
		Known = HasSupport(x, y);
	return Known;
}

bool CBotManager::HasSupport(int x, int y) const
{
	CCollision *pCollision = GameServer()->Collision();
	const vec2 Center(x * TILE + TILE / 2, y * TILE + TILE / 2);

	// two jumps reach about eight tiles above a floor (the side of a wall is not a floor)
	for(int Side = -1; Side <= 1; Side++)
	{
		for(int i = 1; i <= 8; i++)
		{
			const vec2 Below = Center + vec2(Side * TILE, i * TILE);
			if(pCollision->CheckPoint(Below) && !pCollision->CheckPoint(Below - vec2(0, TILE)))
				return true;
		}
	}

	// the hook: straight up and to the sides
	for(const vec2 &Dir : {vec2(0, -1), vec2(-0.5f, -0.87f), vec2(0.5f, -0.87f), vec2(-0.87f, -0.5f), vec2(0.87f, -0.5f)})
	{
		vec2 Hit;
		if(pCollision->IntersectLine(Center, Center + Dir * 340.0f, &Hit) &&
			pCollision->GetPhysicsTile(round_to_int(Hit.x), round_to_int(Hit.y)) != EZonePhysics::NoHook)
			return true;
	}
	return false;
}

// A* over map tiles; climbing and flying cost more than walking and falling
void CBotManager::FindPath(vec2 From, vec2 To, std::vector<int> &Path) const
{
	Path.clear();
	CCollision *pCollision = GameServer()->Collision();
	const int Width = pCollision->GetWidth();
	const int Height = pCollision->GetHeight();
	const int StartX = std::clamp((int)(From.x / TILE), 0, Width - 1);
	const int StartY = std::clamp((int)(From.y / TILE), 0, Height - 1);
	const int GoalX = std::clamp((int)(To.x / TILE), 0, Width - 1);
	const int GoalY = std::clamp((int)(To.y / TILE), 0, Height - 1);
	const int Start = StartY * Width + StartX;
	const int Goal = GoalY * Width + GoalX;

	std::vector<float> vCost(Width * Height, -1.0f);
	std::vector<int> vParent(Width * Height, -1);
	using SNode = std::pair<float, int>;
	std::priority_queue<SNode, std::vector<SNode>, std::greater<SNode>> Open;
	vCost[Start] = 0;
	Open.push({0.0f, Start});
	std::vector<bool> vDone(Width * Height, false);

	const auto Solid = [&](int x, int y) { return pCollision->CheckPoint(vec2(x * TILE + TILE / 2, y * TILE + TILE / 2)); };

	while(!Open.empty())
	{
		const int Index = Open.top().second;
		Open.pop();
		if(Index == Goal)
			break;
		if(vDone[Index])
			continue;
		vDone[Index] = true;

		const int x = Index % Width;
		const int y = Index / Width;
		const auto Relax = [&](int Next, float Cost) {
			if(vCost[Next] >= 0 && vCost[Next] <= Cost)
				return;
			vCost[Next] = Cost;
			vParent[Next] = Index;
			vDone[Next] = false;
			Open.push({Cost + absolute(Next % Width - GoalX) + absolute(Next / Width - GoalY), Next});
		};
		const auto [First, Last] = m_RoutesFrom.equal_range(Index);
		for(auto It = First; It != Last; ++It)
		{
			const SRoute &Route = m_vRoutes[It->second];
			if(Server()->Tick() >= Route.m_BadUntil)
				Relax(Route.m_To, vCost[Index] + Route.m_vFrames.size() / 6.0f);
		}
		const int aaStep[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
		for(const auto &aStep : aaStep)
		{
			const int nx = x + aStep[0];
			const int ny = y + aStep[1];
			if(!IsFree(nx, ny))
				continue;

			float Price = 1.0f;
			if(aStep[1] < 0)
			{
				// an easy jump from the floor, or a climb that needs the hook
				const bool Low = Solid(nx, ny + 1) || Solid(nx, ny + 2) || Solid(nx, ny + 3) || Solid(nx, ny + 4);
				Price = Low ? 2.0f : CanClimbTo(nx, ny) ? 5.0f : 30.0f; // flying through empty air is a last resort
			}
			else if(aStep[1] == 0 && !Solid(nx, ny + 1) && !Solid(nx, ny + 2))
				Price = CanClimbTo(nx, ny) ? 2.0f : 6.0f;

			const int Next = ny * Width + nx;
			if(!m_vTrail.empty() && m_vTrail[Next])
				Price *= 0.6f; // players go this way
			if(m_ActiveAvoid && m_vAvoid[Next] == m_ActiveAvoid)
				Price += 7.0f;
			if(!m_vStuckUntil.empty() && Server()->Tick() < m_vStuckUntil[Next])
				Price += 12.0f;
			Relax(Next, vCost[Index] + Price);
		}
	}

	if(vParent[Goal] < 0)
		return;
	for(int i = Goal; i >= 0; i = vParent[i])
		Path.push_back(i);
	std::reverse(Path.begin(), Path.end());
}

// the farthest point of the path ahead that can be reached in a straight line
vec2 CBotManager::NextWaypoint(const std::vector<int> &Path, vec2 Pos, vec2 Target) const
{
	if(Path.empty())
		return Target;

	CCollision *pCollision = GameServer()->Collision();
	const int Width = pCollision->GetWidth();

	// where on the path are we now
	int Closest = 0;
	for(int i = 1; i < (int)Path.size(); i++)
	{
		if(distance(TileCenter(Path[i], Width), Pos) < distance(TileCenter(Path[Closest], Width), Pos))
			Closest = i;
	}

	int Last = minimum(Closest + 10, (int)Path.size() - 1);
	// don't look past the start of a recorded jump
	for(int i = Closest; i < Last; i++)
	{
		if(absolute(Path[i + 1] % Width - Path[i] % Width) + absolute(Path[i + 1] / Width - Path[i] / Width) > 1)
			Last = i;
	}
	for(int i = Last; i > Closest + 1; i--)
	{
		const vec2 Point = TileCenter(Path[i], Width);
		const vec2 Left(-13, 0);
		const vec2 Right(13, 0);
		if(!pCollision->IntersectLine(Pos + Left, Point + Left) && !pCollision->IntersectLine(Pos + Right, Point + Right))
			return Point;
	}
	return TileCenter(Path[minimum(Closest + 1, (int)Path.size() - 1)], Width);
}

// -1 or 1 if the bot is under a ledge and has to step aside before it can go up, 0 otherwise
int CBotManager::LedgeSide(vec2 Pos, vec2 Waypoint) const
{
	CCollision *pCollision = GameServer()->Collision();
	if(Waypoint.y > Pos.y - 48)
		return 0;

	// how high is the ceiling right above the tee (both of its edges)
	const auto Blocked = [&](float x, float Height) {
		return pCollision->CheckPoint(vec2(x - 13, Pos.y - Height)) || pCollision->CheckPoint(vec2(x + 13, Pos.y - Height));
	};
	float Ledge = 0;
	for(float Height = 32; Height <= 192 && !Ledge; Height += 16)
	{
		if(Blocked(Pos.x, Height))
			Ledge = Height;
	}
	if(!Ledge || Waypoint.y > Pos.y - Ledge)
		return 0;

	// the closest place to the side from which the way up is open, towards the waypoint first
	const int First = Waypoint.x < Pos.x ? -1 : 1;
	bool aWall[2] = {false, false};
	for(int Step = 1; Step <= 8; Step++)
	{
		for(int i = 0; i < 2; i++)
		{
			const int Side = i == 0 ? First : -First;
			const float x = Pos.x + Side * Step * 24.0f;
			aWall[i] = aWall[i] || pCollision->CheckPoint(vec2(x + Side * 13, Pos.y));
			if(aWall[i])
				continue;
			bool Open = true;
			for(float Height = 32; Height <= Ledge + 64 && Open; Height += 16)
				Open = !Blocked(x, Height);
			if(Open)
				return Side;
		}
	}
	return 0;
}

// a hookable spot above that brings the bot closer to the waypoint
// look for another way in than the one everybody takes
void CBotManager::Flank(vec2 Pos, vec2 Goal, std::vector<int> &Path)
{
	CCollision *pCollision = GameServer()->Collision();
	const int Width = pCollision->GetWidth();
	if((int)m_vAvoid.size() != Width * pCollision->GetHeight())
		m_vAvoid.assign(Width * pCollision->GetHeight(), 0);

	m_AvoidStamp++;
	for(int Node : Path)
	{
		const float Distance = distance(vec2(Node % Width, Node / Width) * 32.0f, Goal);
		if(Distance > 150 && Distance < 650)
		{
			for(int Offset : {0, -1, 1, -Width, Width})
			{
				if(Node + Offset >= 0 && Node + Offset < (int)m_vAvoid.size())
					m_vAvoid[Node + Offset] = m_AvoidStamp;
			}
		}
	}

	std::vector<int> Other;
	m_ActiveAvoid = m_AvoidStamp;
	FindPath(Pos, Goal, Other);
	m_ActiveAvoid = 0;
	// not worth it if it is a journey of its own
	if(!Other.empty() && Other.size() < Path.size() * 8 / 5 + 8)
		Path = Other;
}

// the next steps of this path get expensive for a while
void CBotManager::MarkStuck(vec2 Pos, const std::vector<int> &Path)
{
	CCollision *pCollision = GameServer()->Collision();
	const int Width = pCollision->GetWidth();
	const int Size = Width * pCollision->GetHeight();
	if((int)m_vStuckUntil.size() != Size)
		m_vStuckUntil.assign(Size, 0);

	int Closest = 0;
	for(int i = 1; i < (int)Path.size(); i++)
	{
		if(distance(Pos, vec2(Path[i] % Width, Path[i] / Width) * 32.0f) < distance(Pos, vec2(Path[Closest] % Width, Path[Closest] / Width) * 32.0f))
			Closest = i;
	}
	for(int i = Closest + 1; i < minimum(Closest + 6, (int)Path.size()); i++)
		m_vStuckUntil[Path[i]] = Server()->Tick() + Server()->TickSpeed() * 25;
}

// something to grab up ahead, to pull along the way
bool CBotManager::FindSwingPoint(vec2 Pos, int Direction, vec2 *pAnchor) const
{
	CCollision *pCollision = GameServer()->Collision();
	for(int Degrees = 25; Degrees <= 55; Degrees += 10)
	{
		const float Angle = Degrees * pi / 180.0f;
		const vec2 End = Pos + vec2(Direction * std::cos(Angle), -std::sin(Angle)) * 370.0f;
		vec2 Hit;
		if(pCollision->IntersectLine(Pos, End, &Hit) && distance(Pos, Hit) > 140 &&
			pCollision->GetPhysicsTile(round_to_int(Hit.x), round_to_int(Hit.y)) != EZonePhysics::NoHook)
		{
			*pAnchor = Hit;
			return true;
		}
	}
	return false;
}

bool CBotManager::FindHookPoint(vec2 Pos, vec2 Waypoint, vec2 *pAnchor) const
{
	CCollision *pCollision = GameServer()->Collision();
	bool Found = false;
	float BestDistance = 0;
	for(int Degrees = -170; Degrees <= -10; Degrees += 10)
	{
		const float Angle = Degrees * pi / 180.0f;
		const vec2 End = Pos + vec2(std::cos(Angle), std::sin(Angle)) * 370.0f;
		vec2 Hit;
		if(!pCollision->IntersectLine(Pos, End, &Hit) || Hit.y > Pos.y - 40)
			continue;
		if(pCollision->GetPhysicsTile(round_to_int(Hit.x), round_to_int(Hit.y)) == EZonePhysics::NoHook)
			continue;

		// hanging under a ledge gets nowhere: from the anchor the way must be open
		const vec2 Hang = Hit + normalize(Pos - Hit) * 24.0f;
		if(pCollision->IntersectLine(Hang, Waypoint))
			continue;

		const float Distance = distance(Hit, Waypoint);
		if(!Found || Distance < BestDistance)
		{
			Found = true;
			BestDistance = Distance;
			*pAnchor = Hit;
		}
	}
	return Found;
}
