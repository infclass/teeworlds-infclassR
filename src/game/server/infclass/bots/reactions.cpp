// Bots notice what happens: they laugh at silly deaths, panic when they are the
// last ones and thank whoever patches them up.
#include "bot_manager.h"

#include <base/math.h>
#include <base/system.h>
#include <engine/server.h>
#include <game/server/gamecontext.h>
#include <game/server/infclass/entities/ic_character.h>
#include <game/server/infclass/ic_gamecontroller.h>

#include <iterator>

// %s is the name of the one it is about
static const char *const s_apLaughFall[] = {"LMAO %s", "%s can't fly, confirmed", "nice dive %s", "gravity 1 - %s 0"};
static const char *const s_apLaughOwnBomb[] = {"%s blew himself up xD", "friendly fire? no, self fire. gj %s", "%s pls read the manual"};
static const char *const s_apLaughQuit[] = {"%s rage quit?", "rip %s, by %s"};
static const char *const s_apLastOne[] = {"im the last one... oh no", "guys?? GUYS??", "pls pls pls not me", "mommy"};
static const char *const s_apLastTwo[] = {"just us two?? stay close", "dont you dare leave me", "we can still win. maybe"};
static const char *const s_apThanks[] = {"thx %s", "ty doc %s", "%s ur the best", "<3 %s"};

#define REACT(Cid, Lines, Name, Emoticon) React(Cid, Lines, (int)std::size(Lines), Name, Emoticon)

void CBotManager::React(int ClientId, const char *const *ppLines, int NumLines, const char *pName, int Emoticon)
{
	SBot &Bot = m_aBots[ClientId];
	GameServer()->SendEmoticon(ClientId, Emoticon);
	const int Now = Server()->Tick();
	if(Now < Bot.m_NextChat || m_NextChatSlot > Now + Server()->TickSpeed() * 3)
		return;
	Bot.m_NextChat = Now + Server()->TickSpeed() * 30;

	// put the name wherever the line has a %s
	char aBuf[128] = "";
	for(const char *p = ppLines[random_int(0, NumLines - 1)]; *p; p++)
	{
		if(p[0] == '%' && p[1] == 's')
		{
			str_append(aBuf, pName, sizeof(aBuf));
			p++;
		}
		else
		{
			const char aChar[2] = {*p, 0};
			str_append(aBuf, aChar, sizeof(aBuf));
		}
	}
	QueueChat(ClientId, aBuf, maximum(random_int(Server()->TickSpeed(), Server()->TickSpeed() * 2), m_NextChatSlot - Now));
}

void CBotManager::OnDeath(int Victim, EDamageType DamageType, int Killer)
{
	if(Server()->Tick() < m_NextLaugh)
		return;

	const bool Fall = DamageType == EDamageType::DEATH_TILE;
	const bool OwnBomb = Killer == Victim && (DamageType == EDamageType::SOLDIER_BOMB || DamageType == EDamageType::MERCENARY_BOMB || DamageType == EDamageType::SCIENTIST_MINE);
	// bots kill themselves when they are lost, only a player doing it is funny
	const bool Quit = DamageType == EDamageType::KILL_COMMAND && !Server()->ClientIsBot(Victim);
	if(!Fall && !OwnBomb && !Quit)
		return;

	// somebody else who was close enough to see it
	const CIcCharacter *pVictim = m_pController->GetCharacter(Victim);
	if(!pVictim)
		return;
	int Witness = -1;
	float BestDistance = 900;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CIcCharacter *pCharacter = i != Victim && m_aBots[i].m_Active ? m_pController->GetCharacter(i) : nullptr;
		if(!pCharacter || !pCharacter->IsAlive() || m_aBots[i].m_Mood == EMood::Focused)
			continue;
		const float Distance = distance(pCharacter->GetPos(), pVictim->GetPos());
		if(Distance < BestDistance)
		{
			Witness = i;
			BestDistance = Distance;
		}
	}
	if(Witness < 0 || random_float() > 0.8f)
		return;

	m_NextLaugh = Server()->Tick() + Server()->TickSpeed() * 8;
	m_aBots[Witness].m_NextChat = 0;
	const char *pName = Server()->ClientName(Victim);
	if(Fall)
		REACT(Witness, s_apLaughFall, pName, EMOTICON_WTF);
	else if(OwnBomb)
		REACT(Witness, s_apLaughOwnBomb, pName, EMOTICON_WTF);
	else
		REACT(Witness, s_apLaughQuit, pName, EMOTICON_WTF);
}

void CBotManager::UpdateReactions()
{
	const int Now = Server()->Tick();
	int Humans = 0;
	int Zombies = 0;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CIcCharacter *pCharacter = m_pController->GetCharacter(i);
		if(pCharacter && pCharacter->IsAlive())
			(pCharacter->IsInfected() ? Zombies : Humans)++;
	}

	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CIcCharacter *pCharacter = m_aBots[i].m_Active ? m_pController->GetCharacter(i) : nullptr;
		if(!pCharacter || !pCharacter->IsAlive() || pCharacter->IsInfected())
		{
			m_aLastArmor[i] = 1000; // a fresh character is not a healed one
			continue;
		}

		if(Humans <= 2 && Zombies >= 4 && !m_aPanicked[i])
		{
			m_aPanicked[i] = true;
			m_aBots[i].m_NextChat = 0;
			if(Humans == 1)
				REACT(i, s_apLastOne, "", EMOTICON_OOP);
			else
				REACT(i, s_apLastTwo, "", EMOTICON_OOP);
		}

		// new armor with a medic next to us: that was him
		const int Armor = pCharacter->GetArmor();
		if(Armor > m_aLastArmor[i])
		{
			for(int m = 0; m < MAX_CLIENTS; m++)
			{
				const CIcCharacter *pMedic = m != i ? m_pController->GetCharacter(m) : nullptr;
				if(pMedic && pMedic->IsAlive() && !pMedic->IsInfected() && pMedic->GetPlayerClass() == EPlayerClass::Medic &&
					distance(pMedic->GetPos(), pCharacter->GetPos()) < 90 && Now >= m_NextThanks && random_float() < 0.3f)
				{
					m_NextThanks = Now + Server()->TickSpeed() * 45;
					REACT(i, s_apThanks, Server()->ClientName(m), EMOTICON_HEARTS);
					break;
				}
			}
		}
		m_aLastArmor[i] = Armor;
	}
}
