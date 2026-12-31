#ifndef GAME_SERVER_INFCLASS_BOTS_BOT_UTIL_H
#define GAME_SERVER_INFCLASS_BOTS_BOT_UTIL_H

#include <base/math.h>
#include <engine/shared/network.h>
#include <game/server/infclass/entities/ic_character.h>

// press fire with the wanted weapon; false while the weapon is still being switched
inline bool Use(CNetObj_PlayerInput &Input, CIcCharacter *pCharacter, int Weapon, vec2 Aim)
{
	Input.m_TargetX = round_to_int(Aim.x);
	Input.m_TargetY = round_to_int(Aim.y);
	Input.m_WantedWeapon = Weapon + 1;
	if(pCharacter->GetActiveWeapon() != Weapon || (Input.m_Fire & 1))
		return false;
	Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
	return true;
}

#endif
