/*
 * AIFactory.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

class CGlobalAI;
class CBattleGameInterface;

namespace AIFactory
{
	DLL_LINKAGE std::shared_ptr<CGlobalAI> createAdventureAI(const std::string & name);
	DLL_LINKAGE std::shared_ptr<CBattleGameInterface> createBattleAI(const std::string & name);

	/// DMB: whether this build has the AI itself (a mod may bring others: CDynLibHandler)
	DLL_LINKAGE bool isBuiltIn(const std::string & name, bool battle);

	/// Returns true if the given name maps to a known statically-linked adventure AI, or to one of an active mod that can load.
	DLL_LINKAGE bool isAvailableAdventureAI(const std::string & name);
}
