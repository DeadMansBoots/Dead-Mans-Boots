/*
 * DmbChatHistory.h, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#pragma once

#include "json/JsonNode.h"

/// DMB (S014, K, November 1st: "it would be cool if chat was saved with saves"): the saved chat of one player put together from the pieces a loaded game has. A piece is a list of
/// lines as GameChatHandler::toJson writes them: "s" the sender's name, "t" the text, "d" the time on that PC, "c" the channel (0 is Everyone), "p" the sender's player.
/// The file beside the save (on the host's PC) has every channel, up to the last save the host made. A player's part of the save has the Everyone lines up to the last thing that player did
namespace DmbChatHistory
{
	/// the lines every player has, in the same order: a player's, to Everyone. A lobby's and the System's lines are each PC's own
	inline std::vector<const JsonNode *> sharedLines(const JsonNode & piece)
	{
		std::vector<const JsonNode *> lines;
		for(const auto & line : piece.Vector())
			if(line["p"].isNumber() && line["c"].Integer() == 0)
				lines.push_back(&line);
		return lines;
	}

	/// the time is left out: two PCs have two clocks
	inline bool sameLine(const JsonNode & a, const JsonNode & b)
	{
		return a["p"].Integer() == b["p"].Integer() && a["t"].String() == b["t"].String();
	}

	/// `own` with the lines of `parts` that were written after it, from the part that has the most of them. Where a part goes on from `own` is the end of the longest row of lines both have
	/// in the same order: the same words written twice, or lines a player missed while away, do not mislead it
	inline JsonNode withNewerLines(const JsonNode & own, const std::vector<const JsonNode *> & parts)
	{
		const auto mine = sharedLines(own);
		std::vector<const JsonNode *> newer;
		for(const auto * part : parts)
		{
			const auto theirs = sharedLines(*part);
			std::vector<int> common(theirs.size() + 1, 0); // common[n]: the length of that row in the first n lines of the part
			for(const auto * line : mine)
			{
				int before = 0;
				for(size_t n = 1; n <= theirs.size(); ++n)
				{
					const int above = common[n];
					common[n] = sameLine(*line, *theirs[n - 1]) ? before + 1 : std::max(above, common[n - 1]);
					before = above;
				}
			}
			if(!mine.empty() && common.back() == 0)
				continue; // nothing says where it would go on
			const size_t from = std::find(common.begin(), common.end(), common.back()) - common.begin();
			if(theirs.size() - from > newer.size())
				newer.assign(theirs.begin() + from, theirs.end());
		}

		JsonNode result = own;
		for(const auto * line : newer)
			result.Vector().push_back(*line);
		return result;
	}

	/// whether the file beside a save is of another game: a save that a guest makes leaves the host's file of that name as it was. This PC wrote the file and one of the parts, so a line
	/// both have has the same time in both
	inline bool isOfAnotherGame(const JsonNode & file, const std::vector<const JsonNode *> & parts)
	{
		const auto written = sharedLines(file);
		bool anyLine = false;
		for(const auto * part : parts)
			for(const auto * line : sharedLines(*part))
			{
				anyLine = true;
				if(vstd::contains_if(written, [line](const JsonNode * other) { return sameLine(*line, *other) && (*line)["d"].String() == (*other)["d"].String(); }))
					return false;
			}
		return anyLine && !written.empty();
	}
}
