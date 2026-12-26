/*
 * DmbRejoin.cpp, part of VCMI client (Dead Man's Boots)
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "DmbRejoin.h"

#include "../lib/CConfigHandler.h"
#include "../lib/VCMIDirs.h"
#include "../lib/json/JsonNode.h"

#include <boost/filesystem/fstream.hpp>

namespace DmbRejoin
{

static boost::filesystem::path seatFile()
{
	return VCMIDirs::get().userConfigPath() / "dmbSeat.json";
}

static void write(const KeptSeat & seat)
{
	JsonNode node;
	node["secret"].String() = seat.secret;
	node["address"].String() = seat.address;
	node["port"].Integer() = seat.port;
	node["ask"].Bool() = seat.ask;
	if(!writeWholeFile(seatFile(), node.toString()))
		logNetwork->warn("Reconnect: the proof of the seat could not be written to %s", seatFile().string());
}

KeptSeat keptSeat()
{
	KeptSeat seat;
	try
	{
		boost::filesystem::ifstream in(seatFile(), std::ios::in | std::ios::binary);
		const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		if(text.empty())
			return seat;
		const JsonNode node(reinterpret_cast<const std::byte *>(text.data()), text.size(), "dmbSeat.json");
		const auto port = node["port"].Integer();
		if(node["secret"].String().empty() || node["address"].String().empty() || port <= 0 || port > 65535)
			return seat;
		seat.secret = node["secret"].String();
		seat.address = node["address"].String();
		seat.port = static_cast<uint16_t>(port);
		seat.ask = node["ask"].Bool();
	}
	catch(const std::exception & e)
	{
		logNetwork->warn("Reconnect: the proof of the seat could not be read: %s", e.what());
	}
	return seat;
}

void keepSeat(const std::string & address, uint16_t port)
{
	write({secret(), address, port, true});
}

void askNoMore()
{
	KeptSeat seat = keptSeat();
	if(seat.secret.empty() || !seat.ask)
		return;
	seat.ask = false;
	write(seat);
}

void gameOver()
{
	secret().clear();
	boost::system::error_code ignored;
	boost::filesystem::remove(seatFile(), ignored);
}

}
