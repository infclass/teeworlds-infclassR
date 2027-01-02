// What the bots remember about the places they held: how long people lasted
// around each camp and how many got caught there, per map, kept between rounds
// in botdata/. Players add their own opinion with !camp and !nocamp.
#include "bot_manager.h"

#include <base/math.h>
#include <base/system.h>
#include <engine/server.h>
#include <engine/shared/config.h>
#include <engine/storage.h>
#include <game/collision.h>
#include <game/server/gamecontext.h>
#include <game/server/infclass/entities/ic_character.h>
#include <game/server/infclass/ic_gamecontroller.h>
#include <game/server/player.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>

static constexpr float SAME_SPOT = 220.0f; // closer than this is the same camp
static constexpr int MAX_SPOTS = 200;

CBotManager::SCampSpot *CBotManager::FindCampSpot(vec2 Pos, bool Create)
{
	for(SCampSpot &Spot : m_vCampSpots)
	{
		if(distance(Spot.m_Pos, Pos) < SAME_SPOT)
			return &Spot;
	}
	if(!Create || (int)m_vCampSpots.size() >= MAX_SPOTS)
		return nullptr;
	m_vCampSpots.push_back(SCampSpot{Pos, 0, 0, 0});
	return &m_vCampSpots.back();
}

// how much experience speaks for or against camping here, in PickCamp's points
float CBotManager::CampExperience(vec2 Pos) const
{
	float Result = 0;
	for(const SCampSpot &Spot : m_vCampSpots)
	{
		if(distance(Spot.m_Pos, Pos) >= SAME_SPOT)
			continue;
		if(Spot.m_Mark < 0)
			return -5000.0f;
		// seconds of a defender per one lost, a few seconds of doubt for a place hardly tried
		const float Rate = (Spot.m_Held + 60.0f) / (Spot.m_Fallen + 2.0f);
		Result = std::clamp((Rate - 30.0f) * 12.0f, -600.0f, 900.0f) + (Spot.m_Mark > 0 ? 2500.0f : 0.0f);
		break;
	}
	return Result;
}

void CBotManager::LoadCamps()
{
	m_vCampSpots.clear();
	LoadPlan();
	// what was learned on this computer, else what came with the game
	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "botdata/%s.camps.txt", m_aLoadedMap);
	char *pData = GameServer()->Storage()->ReadFileStr(aPath, IStorage::TYPE_ALL);
	if(!pData)
	{
		str_format(aPath, sizeof(aPath), "botbase/%s.camps.txt", m_aLoadedMap);
		pData = GameServer()->Storage()->ReadFileStr(aPath, IStorage::TYPE_ALL);
	}
	if(!pData)
		return;

	for(const char *pNext = pData; pNext && *pNext;)
	{
		char aLine[128];
		const char *pEnd = str_find(pNext, "\n");
		str_truncate(aLine, sizeof(aLine), pNext, pEnd ? (int)(pEnd - pNext) : str_length(pNext));
		pNext = pEnd ? pEnd + 1 : nullptr;
		float x, y, Held, Fallen;
		int Mark;
		if(std::sscanf(aLine, "camp %f %f %f %f %d", &x, &y, &Held, &Fallen, &Mark) == 5 && (int)m_vCampSpots.size() < MAX_SPOTS)
			m_vCampSpots.push_back(SCampSpot{vec2(x, y), Held, Fallen, Mark});
	}
	free(pData);
}

void CBotManager::LoadPlan()
{
	m_vPlan.clear();
	m_vBooms.clear();
	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "botbase/%s.plan.txt", m_aLoadedMap);
	char *pData = GameServer()->Storage()->ReadFileStr(aPath, IStorage::TYPE_ALL);
	if(!pData)
		return;

	for(const char *pNext = pData; pNext && *pNext;)
	{
		char aLine[128];
		const char *pEnd = str_find(pNext, "\n");
		str_truncate(aLine, sizeof(aLine), pNext, pEnd ? (int)(pEnd - pNext) : str_length(pNext));
		pNext = pEnd ? pEnd + 1 : nullptr;
		float x, y, tx, ty, vx, vy;
		int Good;
		if(std::sscanf(aLine, "boom %f %f %f %f %f %f", &x, &y, &tx, &ty, &vx, &vy) == 6)
		{
			m_vBooms.push_back(SPlanBoom{vec2(x, y), vec2(tx, ty), vec2(vx, vy)});
			continue;
		}
		if(std::sscanf(aLine, "camp %f %f %d", &x, &y, &Good) == 3)
			m_vPlan.push_back(SPlanCamp{vec2(x, y), Good != 0, {}});
		else if(std::sscanf(aLine, "trap %f %f", &x, &y) == 2 && !m_vPlan.empty())
			m_vPlan.back().m_vTraps.emplace_back(x, y);
	}
	free(pData);
}

void CBotManager::SaveCamps() const
{
	if(!m_aLoadedMap[0] || m_vCampSpots.empty())
		return;
	IStorage *pStorage = GameServer()->Storage();
	pStorage->CreateFolder("botdata", IStorage::TYPE_SAVE);
	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "botdata/%s.camps.txt", m_aLoadedMap);
	IOHANDLE File = pStorage->OpenFile(aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	std::string Data;
	for(const SCampSpot &Spot : m_vCampSpots)
	{
		char aLine[128];
		str_format(aLine, sizeof(aLine), "camp %d %d %d %d %d\n", (int)Spot.m_Pos.x, (int)Spot.m_Pos.y, (int)Spot.m_Held, (int)Spot.m_Fallen, Spot.m_Mark);
		Data += aLine;
	}
	io_write(File, Data.data(), Data.size());
	io_close(File);
}

// !camp, !nocamp, !uncamp: where the player stands, or looks at as a spectator
void CBotManager::CampCommand(int ClientId, const char *pCommand)
{
	const CPlayer *pPlayer = GameServer()->m_apPlayers[ClientId];
	const CIcCharacter *pCharacter = m_pController->GetCharacter(ClientId);
	vec2 Pos = pCharacter && pCharacter->IsAlive() ? pCharacter->GetPos() : pPlayer->m_ViewPos;
	vec2 Ground;
	if(GameServer()->Collision()->CheckPoint(Pos) || !GameServer()->Collision()->IntersectLine(Pos, Pos + vec2(0, 700), nullptr, &Ground))
	{
		GameServer()->SendChatTarget(ClientId, "Здесь нет пола под ногами, выбери другое место");
		return;
	}
	Pos = Ground - vec2(0, 18);

	const bool Remove = str_comp_nocase(pCommand, "uncamp") == 0;
	SCampSpot *pSpot = FindCampSpot(Pos, !Remove);
	if(!pSpot)
	{
		GameServer()->SendChatTarget(ClientId, "Рядом нет метки");
		return;
	}
	if(Remove)
	{
		pSpot->m_Mark = 0;
		GameServer()->SendChatTarget(ClientId, "Метка убрана");
	}
	else
	{
		pSpot->m_Pos = Pos;
		pSpot->m_Mark = str_comp_nocase(pCommand, "camp") == 0 ? 1 : -1;
		GameServer()->SendChatTarget(ClientId, pSpot->m_Mark > 0 ? "Запомнили: тут хорошая база (убрать: !uncamp)" : "Запомнили: тут базу не ставить (убрать: !uncamp)");
		m_HasCamp = false; // think again where to go
	}
	SaveCamps();
}

// once a second: how the camp is doing
void CBotManager::LearnCamp(int Defenders, int Lost, int Zombies)
{
	if(!m_HasCamp)
		return;
	const int Fallen = Zombies > 0 ? Lost : 0;
	if(!Defenders && !Fallen)
		return;
	if(SCampSpot *pSpot = FindCampSpot(m_Camp, true))
	{
		pSpot->m_Held += Defenders;
		pSpot->m_Fallen += Fallen;
		// old news fades, so a place can redeem itself
		if(pSpot->m_Held > 4000)
		{
			pSpot->m_Held *= 0.5f;
			pSpot->m_Fallen *= 0.5f;
		}
	}
	if(Server()->Tick() / Server()->TickSpeed() % 20 == 0)
		SaveCamps();
}
