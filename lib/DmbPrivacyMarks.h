/*
 * DmbPrivacyMarks.h, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#pragma once

#include <string>

/// Marks around what a player typed or is called, written into the log where the line is made. The player's own log stays readable; a report
/// takes the marked text out (launcher/reportprivacy.h). A mark is an opening bracket, one letter for the kind, a colon, the text and a closing bracket.
/// Every place that logs chat, a player's name, a joined host, a save name or other typed text wraps it with one of these.
///
/// A log without LOG_HEADER at its top was written before the marks existed, and no report takes it.
namespace DmbPrivacy
{
	inline constexpr const char * OPEN = "\xE2\x81\x85"; // U+2045
	inline constexpr const char * CLOSE = "\xE2\x81\x86"; // U+2046
	inline constexpr const char * LOG_HEADER = "DMB private text is marked in this log (version 1)";

	inline std::string mark(char kind, std::string text)
	{
		if(text.empty())
			return text;
		// the brackets themselves cannot be part of the text, or typed text could end its own mark
		for(const std::string bracket : {std::string(OPEN), std::string(CLOSE)})
			for(size_t at = text.find(bracket); at != std::string::npos; at = text.find(bracket, at))
				text.replace(at, bracket.size(), "?");
		return std::string(OPEN) + kind + ":" + text + CLOSE;
	}

	/// a chat line
	inline std::string chat(const std::string & text) { return mark('c', text); }
	/// the name of a player or a watcher
	inline std::string name(const std::string & text) { return mark('n', text); }
	/// the address or name of another computer
	inline std::string host(const std::string & text) { return mark('h', text); }
	/// the name or path of a saved game
	inline std::string save(const std::string & text) { return mark('s', text); }
	/// other text a player typed that the game shows again (a town's new name, a map's new name)
	inline std::string typed(const std::string & text) { return mark('y', text); }
	/// a value filled into a game message: it can be a name, a save or a typed word
	inline std::string param(const std::string & text) { return mark('t', text); }
	/// a key pressed while the player was typing
	inline std::string key(const std::string & text) { return mark('k', text); }
}
