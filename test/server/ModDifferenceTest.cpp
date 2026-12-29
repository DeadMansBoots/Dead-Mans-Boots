/*
 * ModDifferenceTest.cpp, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#include "StdInc.h"

#include "ServerFixture.h"

#include "../../lib/modding/ModFiles.h"

namespace
{
using namespace ServerTest;

/// what a guest with the host's own mods sends
ModFilesOfPlayer sameAsTheHost()
{
	ModFilesOfPlayer pack;
	pack.mods = ModFiles::activeMods();
	return pack;
}

/// the mod of the test data that changes the game
const std::string MOD = "vcmi";
/// ModFiles::PARTS_LISTED, written out so that these tests also run without it
const std::string PARTS = ".";

class ModDifference : public TwoPlayers
{
protected:
	void SetUp() override
	{
		TwoPlayers::SetUp();
		ASSERT_TRUE(ModFiles::activeMods().count(MOD));
	}

	/// what the guest is shown after sending its mods; the host has to hear of the same in the lobby's chat
	std::string toldAbout(const ModFilesOfPlayer & mods, const std::string & expected)
	{
		guest->send(*server, mods);
		const std::string shown = guest->shown();
		std::string chat;
		for(const auto & line : host->packs<LobbyChatMessage>())
			chat += line->message.toString() + "\n";
		EXPECT_NE(chat.find(expected), std::string::npos) << chat;
		// nobody is turned away
		EXPECT_FALSE(guest->closed);
		EXPECT_EQ(server->activeConnections.size(), 2u);
		return shown;
	}
};

class ModDifferenceInAGame : public RunningGame
{
};
}

TEST_F(ModDifference, theSameModsSayNothing)
{
	guest->send(*server, sameAsTheHost());
	EXPECT_EQ(guest->count<LobbyShowMessage>(), 0);
	EXPECT_EQ(host->count<LobbyChatMessage>(), 0);
}

TEST_F(ModDifference, anotherVersionIsNamedWithBothNumbers)
{
	auto mods = sameAsTheHost();
	mods.mods[MOD].version = CModVersion::fromString("99.98");
	const std::string shown = toldAbout(mods, "99.98");
	EXPECT_NE(shown.find("Other version: "), std::string::npos) << shown;
	EXPECT_NE(shown.find("host " + ModFiles::activeMods().at(MOD).version.toString() + ", guest 99.98"), std::string::npos) << shown;
}

TEST_F(ModDifference, aModThatOnlyTheHostHasOnIsNamed)
{
	auto mods = sameAsTheHost();
	mods.mods.erase(MOD);
	const std::string shown = toldAbout(mods, "On at the host only: ");
	EXPECT_NE(shown.find("On at the host only: "), std::string::npos) << shown;
}

TEST_F(ModDifference, aModThatOnlyTheGuestHasOnIsNamed)
{
	auto mods = sameAsTheHost();
	mods.mods["extra-balance"] = ModFiles::InstalledMod();
	const std::string shown = toldAbout(mods, "extra-balance");
	EXPECT_NE(shown.find("On at the guest only: extra-balance"), std::string::npos) << shown;
}

TEST_F(ModDifference, anotherPartSwitchedOnIsNamed)
{
	auto mods = sameAsTheHost();
	mods.mods[MOD + ".extra-terrain"] = ModFiles::InstalledMod();
	const std::string shown = toldAbout(mods, "extra-terrain");
	EXPECT_NE(shown.find("guest only: " + MOD + ".extra-terrain"), std::string::npos) << shown;
}

// a guest of an earlier version lists no parts: that says nothing about which it has on
TEST_F(ModDifference, anEarlierVersionIsNotSaidToHaveOtherParts)
{
	auto mods = sameAsTheHost();
	mods.mods.erase(PARTS);
	mods.mods[MOD + ".extra-terrain"] = ModFiles::InstalledMod();
	guest->send(*server, mods);
	EXPECT_EQ(guest->count<LobbyShowMessage>(), 0);
}

// on at the guest with every part that changes the game switched off: not the same as switched off
TEST_F(ModDifference, aModWithItsPartsOffIsNotSaidToBeOff)
{
	auto mods = sameAsTheHost();
	mods.mods[MOD + "."] = mods.mods.at(MOD);
	mods.mods.erase(MOD);
	guest->send(*server, mods);
	EXPECT_EQ(guest->count<LobbyShowMessage>(), 0) << guest->shown();
}

TEST_F(ModDifferenceInAGame, aProgramStartedAgainIsComparedAgain)
{
	auto mods = sameAsTheHost();
	mods.mods["extra-balance"] = ModFiles::InstalledMod();
	const std::string secret = secretOfTheGuest();
	server->onDisconnected(guest, "");

	// closed, mods changed, started again: a new program has a new uuid
	const auto back = comeBack(secret, "guest, started again");
	ASSERT_EQ(back->count<LobbyStartGame>(), 1);
	back->send(*server, mods);
	EXPECT_NE(back->shown().find("extra-balance"), std::string::npos) << back->shown();
	EXPECT_FALSE(back->closed);
}

TEST_F(ModDifferenceInAGame, aBrokenConnectionOfTheSameProgramHearsItOnce)
{
	auto mods = sameAsTheHost();
	mods.mods["extra-balance"] = ModFiles::InstalledMod();
	guest->send(*server, mods);
	const std::string secret = secretOfTheGuest();
	server->onDisconnected(guest, "");

	const auto back = comeBack(secret, "program 1");
	ASSERT_EQ(back->count<LobbyStartGame>(), 1);
	back->send(*server, mods);
	EXPECT_EQ(back->count<LobbyShowMessage>(), 0);
}

// an earlier version lists no mod whose parts are all off, so its silence about one means nothing
TEST_F(ModDifference, anEarlierVersionWithTheSamePartsOffIsNotSaidToLackTheMod)
{
	auto & ours = const_cast<std::map<std::string, ModFiles::InstalledMod> &>(ModFiles::activeMods());
	const auto before = ours;
	ours["quiet."] = ModFiles::InstalledMod();
	auto mods = sameAsTheHost();
	mods.mods.erase("quiet.");
	mods.mods.erase(PARTS);
	guest->send(*server, mods);
	ours = before;
	EXPECT_EQ(guest->count<LobbyShowMessage>(), 0) << guest->shown();
}

TEST(ModList, namesThePartsThatAreOnAndAModWhosePartsAreOff)
{
	const auto changesGame = [](const std::string & id) { return id == "big.terrain" || id == "quiet.towns" || id == "off.towns"; };
	const auto describe = [](const std::string &) { return ModFiles::InstalledMod(); };
	const auto list = ModFiles::listed({"big", "big.terrain", "quiet"}, {"big", "big.terrain", "quiet", "quiet.towns", "off", "off.towns"}, changesGame, describe);
	std::vector<std::string> ids;
	for(const auto & [id, unused] : list)
		ids.push_back(id);
	EXPECT_EQ(ids, (std::vector<std::string>{".", "big", "big.terrain", "quiet."}));
}
