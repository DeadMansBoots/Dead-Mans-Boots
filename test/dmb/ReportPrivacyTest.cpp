/*
 * ReportPrivacyTest.cpp, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#include "StdInc.h"

#include "../../launcher/reportprivacy.h"
#include "../../lib/DmbPrivacyMarks.h"
#include "../../lib/texts/MetaString.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QRegularExpression>
#include <QTemporaryDir>

namespace
{
// a host and two guests; names with spaces, quotes and letters outside ASCII
const std::string host = "Alder of the Vale";
const std::string guest = "Moss \"Quick\" O'Tern";
const std::string third = "Старый Филин";
const std::string joinedHost = "north-tower.example.net";
const std::string save = "Friday night with Grünwald";
const std::string town = "Burg Sonnenschein";
const std::string chat1 = "meet me at the \"old mill\" on Friday, Grünwald";
const std::string chat2 = "Привет всем, это моя крепость";
const std::string chat3 = "gg wp";

QString q(const std::string & text)
{
	return QString::fromStdString(text);
}

std::string inJson(const std::string & text)
{
	std::string out;
	for(const char c : text)
	{
		if(c == '"' || c == '\\')
			out += '\\';
		out += c;
	}
	return out;
}

void write(const QString & path, const std::string & text)
{
	QDir().mkpath(QFileInfo(path).absolutePath());
	QFile file(path);
	ASSERT_TRUE(file.open(QIODevice::WriteOnly));
	file.write(text.data(), text.size());
}

/// a user folder as a game leaves it, its log lines marked by the helpers the game logs with
class ReportPrivacyTest : public ::testing::Test
{
protected:
	QTemporaryDir folder;
	ReportTexts::Sources sources;

	void SetUp() override
	{
		using namespace DmbPrivacy;
		sources.logs = folder.path() + "/logs";
		sources.config = folder.path() + "/config";
		sources.data = folder.path();
		sources.userName = "tester01";
		sources.homeName = "tester01";
		sources.computerName = "TEST-BENCH";

		const std::string header = std::string("INFO global - ") + LOG_HEADER + "\n";
		write(sources.logs + "/VCMI_Client_log.txt", header
			+ "DEBUG global - settings = {\n\t\"general\" : {\n\t\t\"playerName\" : \"" + inJson(host) + "\",\n\t\t\"multiPlayerNames\" : [ \"" + inJson(third) + "\" ]\n\t}\n}\n"
			+ "INFO network - Establishing connection to " + DmbPrivacy::host(joinedHost) + ":3030...\n"
			+ "INFO global - Names here: " + name(host) + " " + name(guest) + " " + name(third) + "\n"
			+ "DEBUG network - pack.player red sends a message: " + chat(chat1) + "\n"
			+ "DEBUG network - another wording entirely " + chat(chat2) + "\n"
			+ "INFO global - Chat saved with the game: 3 line(s), the last one \"" + chat(chat3) + "\"\n"
			+ "INFO global - Chat file written: " + DmbPrivacy::save("D:\\userdata\\tester01\\Saves\\" + save + ".chat") + " (10 byte(s))\n"
			+ "TRACE global - keyboard: key '" + key("G") + "' pressed\n"
			+ "DEBUG global - A town is renamed: " + typed(town) + "\n"
			// lines nothing marked
			+ "INFO global - BARPERCENT seat=red name=" + guest + " day=3\n"
			+ "ERROR global - Failed to open D:\\userdata\\tester01\\Saves\\" + save + ".vsgm1\n"
			+ "ERROR network - " + third + " was not answered by " + joinedHost + " on TEST-BENCH\n"
			+ "ERROR global - Disaster happened.\nERROR global - Exception while " + guest + " visited " + town + "\n");
		write(sources.logs + "/VCMI_Server_log.txt", header
			+ "INFO network - System says: " + name(guest) + " joined\n"
			+ "INFO network - Show message: Game saved as " + param(save) + " for " + param(third) + " with " + param("an unknown word") + "\n"
			+ "INFO global - Saving to " + DmbPrivacy::save("Saves/" + save) + "\n");
		// written by a version that marked nothing
		write(sources.logs + "/VCMI_Client_log.1.txt", "DEBUG network - pack.player red sends a message: an old secret line\n");
		write(sources.logs + "/server_log.txt", "Zed says: another old secret line\n");
		write(sources.logs + "/extmapgen_log.txt", "stage 3 of 5: placing mines\n");
		write(sources.config + "/settings.json", "{ \"general\" : { \"playerName\" : \"" + inJson(host) + "\", \"lastSave\" : \"Saves/" + save + "\" },\n"
			"\"server\" : { \"remoteHostname\" : \"" + joinedHost + "\" } }\n");
		write(sources.data + "/PlayLogs/20260101-120000_map.jsonl",
			"{\"ev\":\"settings_at_start\",\"settings\":{\"general.playerName\":\"\\\"" + inJson(inJson(host)) + "\\\"\",\"general.savePrefix\":\"\\\"sunday\\\"\"}}\n"
			"{\"ev\":\"setting\",\"file\":\"settings\",\"name\":\"server.remoteHostname\",\"old\":\"\\\"\\\"\",\"new\":\"\\\"" + joinedHost + "\\\"\"}\n"
			"{\"ev\":\"request\",\"type\":\"PlayerMessage\",\"text\":\"a line only the play log has\",\"player\":\"red\"}\n"
			"{\"ev\":\"request\",\"type\":\"SaveGame\",\"file\":\"Saves/" + save + "\"}\n"
			"{\"ev\":\"request\",\"type\":\"SetTownName\",\"name\":\"" + town + "\"}\n"
			"{\"ev\":\"game\",\"type\":\"InfoWindow\",\"text\":\"" + inJson(guest) + " takes " + town + "\"}\n"
			"a line cut in two " + chat1 + "\n");
		write(sources.data + "/Saves/" + q(save) + ".vsgm1", "x");
		write(sources.data + "/Mods/some-mod/mod.json", "{}");
		sources.description = "This client lost its connection (it is a guest): " + q(third) + " at " + q(joinedHost) + " as " + q(guest).replace('"', '\'');
	}

	static QString everything(const ReportTexts::Result & report)
	{
		QString all = report.description + "\n" + report.crash + "\n";
		for(const auto & part : report.parts)
			all += part.first + "\n" + QString::fromUtf8(part.second) + "\n";
		return all;
	}

	static QString part(const ReportTexts::Result & report, const QString & name)
	{
		for(const auto & entry : report.parts)
			if(entry.first == name)
				return QString::fromUtf8(entry.second);
		return {};
	}
};
}

TEST_F(ReportPrivacyTest, noChatNamesHostsOrSaveNamesLeave)
{
	const QString all = everything(ReportTexts::collect(sources));

	for(const std::string & secret : {host, guest, third, joinedHost, save, town, chat1, chat2, chat3,
		inJson(guest), inJson(chat1), std::string("Moss 'Quick' O'Tern"), std::string("Grünwald"), std::string("Филин"), std::string("sunday"),
		std::string("an old secret line"), std::string("another old secret line"), std::string("a line only the play log has"), std::string("an unknown word"),
		std::string("tester01"), std::string("TEST-BENCH")})
		EXPECT_FALSE(all.contains(q(secret), Qt::CaseInsensitive)) << secret;
	EXPECT_FALSE(all.contains(QChar(0x2045)));
	EXPECT_FALSE(all.contains("key 'G'"));
}

TEST_F(ReportPrivacyTest, oneLabelForOnePersonAllThroughTheReport)
{
	const auto report = ReportTexts::collect(sources);
	const QString client = part(report, "logs/VCMI_Client_log.txt");
	const QString server = part(report, "logs/VCMI_Server_log.txt");

	const auto label = [](const QString & text, const QString & before)
	{
		const auto match = QRegularExpression(QRegularExpression::escape(before) + "((?:player|host|save|typed name) \\d+)").match(text);
		return match.hasMatch() ? match.captured(1) : QString("(none after " + before + ")");
	};
	const QString guestLabel = label(client, "BARPERCENT seat=red name=");
	EXPECT_TRUE(guestLabel.startsWith("player ")) << guestLabel.toStdString();
	EXPECT_EQ(guestLabel, label(server, "System says: "));
	EXPECT_EQ(guestLabel, label(report.crash, "Exception while "));
	const QString hostLabel = label(client, "Establishing connection to ");
	EXPECT_TRUE(hostLabel.startsWith("host ")) << hostLabel.toStdString();
	EXPECT_TRUE(report.description.contains(hostLabel));
	const QString saveLabel = label(server, "Saving to ");
	EXPECT_TRUE(saveLabel.startsWith("save ")) << saveLabel.toStdString();
	EXPECT_EQ(saveLabel, label(server, "Game saved as "));
	EXPECT_TRUE(part(report, "playlog/20260101-120000_map.jsonl").contains("\"file\":\"" + saveLabel + "\""));
}

TEST_F(ReportPrivacyTest, whatAFaultNeedsStays)
{
	const auto report = ReportTexts::collect(sources);
	const QString client = part(report, "logs/VCMI_Client_log.txt");

	EXPECT_TRUE(client.contains("pack.player red sends a message: <chat>"));
	EXPECT_TRUE(client.contains("keyboard: key '<key>' pressed"));
	EXPECT_TRUE(client.contains(":3030..."));
	EXPECT_TRUE(part(report, "logs/extmapgen_log.txt").contains("placing mines"));
	EXPECT_TRUE(part(report, "mods-listing.txt").contains("Mods/some-mod/mod.json"));
	EXPECT_TRUE(part(report, "config/settings.json").contains("\"playerName\" : \"<removed>\""));
	EXPECT_TRUE(part(report, "playlog/20260101-120000_map.jsonl").contains("InfoWindow"));
	EXPECT_TRUE(report.crash.startsWith("ERROR global - Disaster happened."));
	// the files on the player's PC are as they were
	QFile own(sources.logs + "/VCMI_Client_log.txt");
	ASSERT_TRUE(own.open(QIODevice::ReadOnly));
	EXPECT_TRUE(QString::fromUtf8(own.readAll()).contains(q(chat2)));
}

TEST_F(ReportPrivacyTest, namesAreOverwrittenInACrashFileWhereFound)
{
	const auto report = ReportTexts::collect(sources);
	const QString wideName = q(third);
	QByteArray dump = QByteArray("MDMP ") + q(guest).toUtf8() + " | " + q(chat2).toUtf8() + " | "
		+ QByteArray(reinterpret_cast<const char *>(wideName.utf16()), wideName.size() * 2) + " end";
	const int size = dump.size();

	ReportTexts::overwriteInDump(dump, report.secrets);

	EXPECT_EQ(dump.size(), size);
	EXPECT_FALSE(dump.contains(q(guest).toUtf8()));
	EXPECT_FALSE(dump.contains(q(chat2).toUtf8()));
	EXPECT_FALSE(dump.contains(QByteArray(reinterpret_cast<const char *>(wideName.utf16()), wideName.size() * 2)));
	EXPECT_TRUE(dump.startsWith("MDMP "));
}

TEST(ReportPrivacyMarks, typedTextCannotEndItsOwnMark)
{
	ReportPrivacy privacy;
	const std::string tricky = std::string("secret ") + DmbPrivacy::CLOSE + " still secret " + DmbPrivacy::OPEN;
	const QString cleaned = privacy.clean(q("before " + DmbPrivacy::chat(tricky) + " after"));
	EXPECT_EQ(cleaned, "before <chat> after");
}

TEST(ReportPrivacyMarks, aMarkCutInTwoTakesItsLine)
{
	ReportPrivacy privacy;
	const std::string whole = DmbPrivacy::chat("half a secret");
	EXPECT_FALSE(privacy.clean(q("kept\n" + whole.substr(0, whole.size() - 4) + "\nkept too")).contains("secret"));
	EXPECT_FALSE(privacy.clean(q("kept\n" + whole.substr(5) + "\nkept too")).contains("secret"));
}

TEST_F(ReportPrivacyTest, namesInPathsWrittenInTheCodePageAreFound)
{
	// the game writes file paths in the Windows code page and the rest as UTF-8, in one line too
	const QString user = QString::fromUtf8("J\xC3\xBCrgen");
	const QByteArray local = user.toLocal8Bit();
	if(local == user.toUtf8() || local.contains('?'))
		GTEST_SKIP() << "this code page does not write the name in bytes of its own";
	sources.userName = user;
	sources.homeName = user;
	sources.computerName = user + "-PC";
	const std::string header = std::string("INFO global - ") + DmbPrivacy::LOG_HEADER + "\n";
	write(sources.logs + "/VCMI_Client_log.txt", header
		+ "INFO global - The log file will be saved to C:\\Users\\" + local.toStdString() + "\\logs\n"
		+ "INFO global - both \xD0\x9F " + local.toLower().toStdString() + " on " + local.toStdString() + "-PC\n");

	const QString client = part(ReportTexts::collect(sources), "logs/VCMI_Client_log.txt");

	EXPECT_TRUE(client.contains("Users\\<user>\\logs")) << client.toStdString();
	EXPECT_FALSE(client.contains("rgen", Qt::CaseInsensitive)) << client.toStdString();
	EXPECT_TRUE(client.contains(QString::fromUtf8("both \xD0\x9F <user>")));
}

TEST_F(ReportPrivacyTest, aShortNameInAGameSentenceIsTakenOut)
{
	// the host's "... left the game." messages: no template of the game's texts, the name filled into "%s"
	MetaString left = MetaString::createFromRawString("%s left the game.");
	left.replaceRawString("Al");
	const std::string header = std::string("INFO global - ") + DmbPrivacy::LOG_HEADER + "\n";
	write(sources.logs + "/VCMI_Client_log.txt", header + "INFO global - Names here: " + DmbPrivacy::name("Al") + "\n"
		+ "ERROR network - System message: " + left.toLogString() + "\n");

	const QString client = part(ReportTexts::collect(sources), "logs/VCMI_Client_log.txt");

	EXPECT_TRUE(QRegularExpression("System message: player \\d+ left the game\\.").match(client).hasMatch()) << client.toStdString();
	// a sentence the game wrote whole stays as it is
	EXPECT_EQ(MetaString::createFromRawString("No seat is waiting.").toLogString(), "No seat is waiting.");
}

TEST_F(ReportPrivacyTest, aTypedLobbyServerIsTakenOutOfTheSettings)
{
	write(sources.config + "/settings.json", "{ \"lobby\" : { \"hostname\" : \"my-own-lobby.example.org\", \"port\" : 3031 } }\n");
	write(sources.logs + "/extmapgen_log.txt", "connecting to my-own-lobby.example.org\n");

	const QString all = everything(ReportTexts::collect(sources));

	EXPECT_FALSE(all.contains("my-own-lobby"));
	EXPECT_TRUE(all.contains("\"port\" : 3031"));
}

TEST(ReportPrivacyDump, fortyMegabytesAndTwoHundredChatLinesAreCleanedQuickly)
{
	QStringList secrets = {"tester01", "TEST-BENCH", "Al"};
	for(int i = 0; i < 200; ++i)
		secrets.append(QString("chat line number %1 about the old mill").arg(i));
	// text and wide text as memory holds them, so that many places begin like a needle
	const QString words = "the chat line about a tile and a number; ";
	QByteArray block = words.toUtf8() + QByteArray(reinterpret_cast<const char *>(words.utf16()), words.size() * 2) + QByteArray(64, '\0');
	QByteArray dump;
	while(dump.size() < 40 * 1024 * 1024)
		dump += block;
	const QString last = secrets.last();
	dump += last.toUtf8() + " | " + QByteArray(reinterpret_cast<const char *>(last.utf16()), last.size() * 2);
	const int size = dump.size();

	QElapsedTimer timer;
	timer.start();
	ReportTexts::overwriteInDump(dump, secrets);
	const qint64 took = timer.elapsed();

	std::cout << "crash file of " << size << " bytes, " << secrets.size() << " secrets: " << took << " ms\n";
	EXPECT_EQ(dump.size(), size);
	EXPECT_FALSE(dump.contains(last.toUtf8()));
	EXPECT_FALSE(dump.contains(QByteArray(reinterpret_cast<const char *>(last.utf16()), last.size() * 2)));
	EXPECT_LT(took, 20000);
}
