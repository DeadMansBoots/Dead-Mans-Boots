/*
 * DmbChatHistoryTest.cpp, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#include "StdInc.h"

#include "../../lib/DmbChatHistory.h"

namespace
{
/// lines like "0:hello" (player 0 to Everyone), "1t:psst" (to the team), "-:joined" (System); the time is `clock`
JsonNode piece(const std::vector<std::string> & lines, const std::string & clock = "10:00")
{
	JsonNode result;
	result.setType(JsonNode::JsonType::DATA_VECTOR);
	for(const auto & text : lines)
	{
		const auto colon = text.find(':');
		JsonNode line;
		line["s"].String() = "somebody";
		line["t"].String() = text.substr(colon + 1);
		line["d"].String() = clock;
		line["c"].Integer() = colon > 1 ? 1 : 0;
		if(text[0] != '-')
			line["p"].Integer() = text[0] - '0';
		result.Vector().push_back(line);
	}
	return result;
}

std::string texts(const JsonNode & history)
{
	std::string result;
	for(const auto & line : history.Vector())
		result += (result.empty() ? "" : " ") + line["t"].String();
	return result;
}

std::string together(const JsonNode & own, const std::vector<JsonNode> & parts)
{
	std::vector<const JsonNode *> list;
	for(const auto & part : parts)
		list.push_back(&part);
	return texts(DmbChatHistory::withNewerLines(own, list));
}
}

TEST(DmbChatHistory, hostGetsTheLinesAfterTheFile)
{
	// the guest ended the turn last: the file is from the host's own turn end, and its last line went to the team only
	const auto file = piece({"-:start", "0:a", "1:b", "0t:secret"});
	EXPECT_EQ(together(file, {piece({"0:a", "1:b"}), piece({"0:a", "1:b", "0:c", "1:d"}, "17:31")}), "start a b secret c d");
}

TEST(DmbChatHistory, nothingNewer)
{
	EXPECT_EQ(together(piece({"0:a", "1:b", "0:c"}), {piece({"0:a", "1:b"}), piece({"0:a"})}), "a b c");
	EXPECT_EQ(together(piece({"0:a"}), {}), "a");
	EXPECT_EQ(together(JsonNode(), {piece({"0:a", "1:b"})}), "a b");
}

TEST(DmbChatHistory, theSameWordsTwice)
{
	EXPECT_EQ(together(piece({"0:ok"}), {piece({"0:ok", "1:hi", "0:ok", "1:bye"})}), "ok hi ok bye");
	EXPECT_EQ(together(piece({"0:ok", "1:hi", "1:there", "0:ok"}), {piece({"0:ok", "1:hi", "1:there"})}), "ok hi there ok");
	EXPECT_EQ(together(piece({"0:ok", "1:hi", "0:ok"}), {piece({"0:ok", "1:hi", "0:ok", "0:ok"})}), "ok hi ok ok");
}

TEST(DmbChatHistory, aPlayerWhoMissedLines)
{
	EXPECT_EQ(together(piece({"0:a", "1:b", "0:c", "0:d", "1:e"}), {piece({"0:a", "1:b", "1:e", "0:f"})}), "a b c d e f");
	EXPECT_EQ(together(piece({"0:a", "0:b"}), {piece({"1:x", "1:y"})}), "a b"); // nothing in common: nobody knows where these belong
}

TEST(DmbChatHistory, theFileOfAnotherGame)
{
	const auto file = piece({"0:ok", "1:old"}, "09:15");
	const auto host = piece({"0:ok", "1:new"}, "20:40");
	const auto guest = piece({"0:ok", "1:new"}, "21:40");
	EXPECT_TRUE(DmbChatHistory::isOfAnotherGame(file, {&host, &guest}));
	const auto same = piece({"0:ok"}, "20:40");
	EXPECT_FALSE(DmbChatHistory::isOfAnotherGame(same, {&guest, &host}));
	EXPECT_FALSE(DmbChatHistory::isOfAnotherGame(file, {})); // a save without chat
	EXPECT_FALSE(DmbChatHistory::isOfAnotherGame(piece({"0t:secret"}), {&host})); // only team lines: it cannot be told
}
