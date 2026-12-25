/*
 * MapGeneratorsTest.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"

#include "../../lib/json/JsonNode.h"
#include "../../lib/modding/MapGenerators.h"

// DMB: the cmd.exe line of a .cmd or .bat generator
TEST(MapGenerators, batchLineQuotesWhatCmdWouldSplitOrRead)
{
	EXPECT_EQ(MapGenerators::batchCommandLine("C:\\Mods\\gen\\run.cmd", {"--template", "x&calc", "--vcmiroot", "D:\\Games\\R&D\\vcmi", "--teams", ""}),
		"cmd /c \"\"C:\\Mods\\gen\\run.cmd\" --template \"x&calc\" --vcmiroot \"D:\\Games\\R&D\\vcmi\" --teams \"\"\"");
	// plain tokens stay bare (a script's %1 is --w, as before); a drive root's final backslash is then not in front of a quote
	EXPECT_EQ(MapGenerators::batchCommandLine("run.cmd", {"--w", "64", "--vcmiroot", "E:\\", "a,b", "k=v", "x;y"}),
		"cmd /c \"\"run.cmd\" --w 64 --vcmiroot E:\\ \"a,b\" \"k=v\" \"x;y\"\"");
	EXPECT_EQ(MapGenerators::batchCommandLine("C:\\My Mods\\run.bat", {"a b", "(x)|^<y>"}),
		"cmd /c \"\"C:\\My Mods\\run.bat\" \"a b\" \"(x)|^<y>\"\"");
}

TEST(MapGenerators, batchLineRefusesWhatCmdCannotPass)
{
	EXPECT_THROW(MapGenerators::batchCommandLine("run.cmd", {"say \"hi\""}), std::runtime_error);
	EXPECT_THROW(MapGenerators::batchCommandLine("run.cmd", {"%PATH%"}), std::runtime_error);
	EXPECT_THROW(MapGenerators::batchCommandLine("run.cmd", {"a\nb"}), std::runtime_error);
	EXPECT_THROW(MapGenerators::batchCommandLine("C:\\Tools\\Ann%1\\run.cmd", {}), std::runtime_error);
}

// DMB (S385, S358): the numbers an older lobby stored for sliders nobody touched are Template again, once
static JsonNode parsed(const std::string & text)
{
	return JsonNode(text.data(), text.size(), "test");
}

TEST(MapGenerators, oldDefaultsGoOnceAndThePlayersNumbersStay)
{
	const JsonNode list = parsed(R"({"settingsVersion": 2, "params": {"zoneCells": [400, 250], "stackScale": [1], "chests": [0.35]}})");
	JsonNode store = parsed(R"({"map": {"size": 144}, "preset": "nostalgia", "params": {"zoneCells": 250, "stackScale": 1.5, "chests": 0.35000000000000003, "rivers": 1}})");
	const JsonNode & after = store;

	ASSERT_EQ(MapGenerators::forgetOldDefaults(store, list), std::optional<int>(2));
	EXPECT_EQ(after["params"].Struct().size(), 2);
	EXPECT_DOUBLE_EQ(after["params"]["stackScale"].Float(), 1.5);
	EXPECT_TRUE(after["params"]["rivers"].isNumber());
	EXPECT_EQ(after["map"]["size"].Integer(), 144);
	EXPECT_EQ(after["settingsVersion"].Integer(), 2);

	// from here on an old default is the player's own number
	store["params"]["zoneCells"].Integer() = 400;
	EXPECT_EQ(MapGenerators::forgetOldDefaults(store, list), std::nullopt);
	EXPECT_EQ(after["params"]["zoneCells"].Integer(), 400);
}

TEST(MapGenerators, anEmptyStoreGetsTheVersionAlone)
{
	JsonNode store;
	EXPECT_EQ(MapGenerators::forgetOldDefaults(store, parsed(R"({"settingsVersion": 2, "params": {"zoneCells": [400]}})")), std::optional<int>(0));
	const JsonNode & after = store;
	EXPECT_EQ(after.Struct().size(), 1);
	EXPECT_EQ(after["settingsVersion"].Integer(), 2);
}

TEST(MapGenerators, withoutTheListNothingChanges)
{
	const std::string text = R"({"params": {"zoneCells": 400}})";
	JsonNode store = parsed(text);
	EXPECT_EQ(MapGenerators::forgetOldDefaults(store, JsonNode()), std::nullopt);
	EXPECT_EQ(store, parsed(text));
}
