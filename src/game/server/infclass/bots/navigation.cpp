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

	const vec2 Center(x * TILE + TILE / 2, y * TILE + TILE / 2);
	if(pCollision->CheckPoint(Center))
		return false;

	const int Zone = m_pController->GetDamageZoneValueAt(Center);
	return Zone != ZONE_DAMAGE_DEATH && Zone != ZONE_DAMAGE_DEATH_INFECTED;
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

	const auto Solid = [&](int x, int y) { return pCollision->CheckPoint(vec2(x * TILE + TILE / 2, y * TILE + TILE / 2)); };

	while(!Open.empty())
	{
		const int Index = Open.top().second;
		Open.pop();
		if(Index == Goal)
			break;

		const int x = Index % Width;
		const int y = Index / Width;
		const int aaStep[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
		for(const auto &aStep : aaStep)
		{
			const int nx = x + aStep[0];
			const int ny = y + aStep[1];
			if(!IsFree(nx, ny))
				continue;

			float Price = 1.0f;
			if(aStep[1] < 0)
				Price = Solid(nx - 2, ny) || Solid(nx + 2, ny) || Solid(nx - 1, ny) || Solid(nx + 1, ny) || Solid(nx, ny - 4) ? 2.0f : 5.0f;
			else if(aStep[1] == 0 && !Solid(nx, ny + 1) && !Solid(nx, ny + 2))
				Price = 2.0f;

			const int Next = ny * Width + nx;
			const float Cost = vCost[Index] + Price;
			if(vCost[Next] >= 0 && vCost[Next] <= Cost)
				continue;

			vCost[Next] = Cost;
			vParent[Next] = Index;
			Open.push({Cost + absolute(nx - GoalX) + absolute(ny - GoalY), Next});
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

	const int Last = minimum(Closest + 10, (int)Path.size() - 1);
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

// a hookable spot above that brings the bot closer to the waypoint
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
