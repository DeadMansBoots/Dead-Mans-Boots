/*
 * legacypictures.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "legacypictures.h"

#include <QCryptographicHash>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEventLoop>
#include <QFileDialog>
#include <QMimeData>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include "../httpsaccess.h"
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QProcess>

#include "../../lib/VCMIDirs.h"
#include "../../lib/filesystem/MenuBackgrounds.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace
{
const char * WIKI_API = "https://heroes.thelazy.net/api.php";
const char * AGENT = "DeadMansBoots-Launcher/1.0 (legacy menu pictures and loading screens, one request at a time; Dead Man's Boots project)";
// the portable Windows package of Real-ESRGAN's own release (the program MIT, the models BSD 3-clause), 45,474,481 bytes
[[maybe_unused]] const char * SHARPENER_URL = "https://github.com/xinntao/Real-ESRGAN/releases/download/v0.2.5.0/realesrgan-ncnn-vulkan-20220424-windows.zip";
[[maybe_unused]] const char * SHARPENER_SHA256 = "abc02804e17982a3be33675e4d471e91ea374e65b70167abc09e31acb412802d";
[[maybe_unused]] const char * SHARPENER_MODEL = "realesrgan-x4plus";
// the backdrop the sharpener sees: as dark as the buttons' own outline, so what it blurs into the edge is outline and not a pale haze
const QColor FLAT_GREY(22, 18, 20);
const int MARGIN = 8; // pixels round a button for the sharpener
// every original of the wiki is 800x600 (checked on all thirteen); an own copy of another size is refused
const int OWN_WIDTH = 800;
const int OWN_HEIGHT = 600;

const QStringList BUTTONS = {"MMENUNG", "MMENULG", "MMENUHS", "MMENUCR", "MMENUQT", "GTSINGL", "GTMULTI", "GTCAMPN", "GTTUTOR", "GTBACK"};
const char * BUTTON_RELEASE = "h3bitmap";

QString userFolder(const QString & name)
{
	return pathToQString(VCMIDirs::get().userDataPath() / name.toStdString());
}

void hideWindow(QProcess & process)
{
#ifdef Q_OS_WIN
	process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments * args) { args->flags |= CREATE_NO_WINDOW; });
#else
	Q_UNUSED(process);
#endif
}

QString sha(const QByteArray & data, QCryptographicHash::Algorithm algorithm)
{
	return QString::fromLatin1(QCryptographicHash::hash(data, algorithm).toHex());
}

QString fileSha(const QString & path, QCryptographicHash::Algorithm algorithm)
{
	QFile file(path);
	if(!file.open(QIODevice::ReadOnly))
		return {};
	return sha(file.readAll(), algorithm);
}

/// a picture as 8 bit RGB, the way the sharpener reads it
QImage rgbPicture(const QString & path)
{
	QImage image(path);
	return image.isNull() ? image : image.convertToFormat(QImage::Format_RGB888);
}

// The progress bar of a loading picture (October 8th: "legacy image pipeline needs to put progress bar imprints on art that doesn't have them").
// Horn of the Abyss's picture, the Armageddon's Blade, Shadow of Death and Complete ones carry a frame painted into them, at x 390 to 757 and
// y 543 to 567 of the 800x600 picture, and the game's progress blocks (x 395 y 548) fill it; the other pictures have none, so the blocks and the text
// float on the art. Such a picture gets the same frame, cut from the player's own Horn of the Abyss picture when there is one, else drawn.
const QRect BAR_FRAME(390, 543, 368, 25); // 800x600 pixels
/// Horn of the Abyss's whole bar: the frame and its gold cartouches at the ends, the top and the bottom (October 14th: "upgrade all of the load screens to the HOTA compiled look so they all match")
const QRect ORNATE_RECT(368, 528, 412, 54);
/// recorded in the pictures' index.json: a set made before the frames were stamped is made again by the pictures button (the client keeps using it meanwhile)
const int LOAD_BARS_VERSION = 5; // 3 (October 14th): the Restoration of Erathia picture's own dark bar is taken out and it gets the common frame too; 4: the common frame is Horn of the Abyss's whole ornate bar; 5 (S172, November 13th): that picture's frame stands where its own bar was

/// Whether the picture (800x600) already has a bar of its own near the bottom: a straight horizontal edge, strong over a stretch of the width,
/// which two pictures have (the Horn of the Abyss one 203 and the Restoration of Erathia one 97 as the mean change of grey between two rows) and the six without do not (under 4);
/// the Armageddon's Blade, Shadow of Death and Complete pictures carry only a faint, see-through ghost of a frame there (52 to 55: October 12th, Armageddon's Blade
/// "still needs a load bar imprint"), which is no bar, so they get the frame like the others
bool hasOwnBar(const QImage & picture)
{
	const QImage grey = picture.scaled(800, 600, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_Grayscale8);
	for(int y = 480; y < 595; ++y)
	{
		int sum = 0;
		for(int x = 450; x < 650; ++x)
			sum += std::abs(qGray(grey.pixel(x, y)) - qGray(grey.pixel(x, y - 1)));
		if(sum / 200.0 > 80.0)
			return true;
	}
	return false;
}

/// The frame drawn in the Horn of the Abyss look (a thin outline, gold, black, a dark teal fill), `scale` times the 800x600 size
QImage drawnBarFrame(int scale)
{
	QImage frame(BAR_FRAME.width() * scale, BAR_FRAME.height() * scale, QImage::Format_RGB32);
	QPainter painter(&frame);
	const auto fill = [&](int inset, const QColor & color)
	{
		painter.fillRect(QRect(inset * scale, inset * scale, frame.width() - 2 * inset * scale, frame.height() - 2 * inset * scale), color);
	};
	fill(0, QColor(16, 4, 16));
	fill(1, QColor(240, 220, 120));
	fill(2, QColor(136, 124, 96));
	fill(3, QColor(0, 0, 0));
	const QRect inside(5 * scale, 5 * scale, frame.width() - 10 * scale, frame.height() - 10 * scale);
	QLinearGradient teal(0, inside.top(), 0, inside.bottom());
	teal.setColorAt(0, QColor(20, 76, 74));
	teal.setColorAt(1, QColor(12, 52, 59));
	painter.fillRect(inside, teal);
	return frame;
}

/// A copy of the picture with the frame stamped at its place; `scale` is the picture's size over 800x600
QImage stampBarFrame(const QImage & picture, const QImage & frame, const QPoint & origin, int scale, const QImage & fill = QImage())
{
	QImage stamped = picture.convertToFormat(QImage::Format_RGB32);
	{
		QPainter painter(&stamped);
		if(!fill.isNull())
			painter.drawImage(origin * scale, fill);
		painter.drawImage(origin * scale, frame);
	}
	return stamped.convertToFormat(QImage::Format_RGB888);
}

/// The bar every loading picture gets, in two layers so that either can be changed on its own (October 14th: the fill may become another material, "onyx black marble", and later
/// a setting, the frame following the gold trim of the interface): the frame (the gold and black lines and the cartouches, transparent where the fill shows and around them) and the fill
/// (the material inside the frame, opaque a little under the frame's lines). Both are `scale` times 800x600 and drawn at `origin`, the fill first
struct BarArt
{
	QImage frame, fill;
	QPoint origin;
	bool valid() const { return !frame.isNull(); }
	BarArt scaledTo(int scale) const // from the 4x originals
	{
		const auto fit = [&](const QImage & image) { return image.scaled(QSize(image.width() * scale / 4, image.height() * scale / 4), Qt::IgnoreAspectRatio, Qt::SmoothTransformation); };
		return BarArt{fit(frame), fit(fill), origin};
	}
};

/// Horn of the Abyss's bar with its ornaments, cut out of that picture's sharpened 4x copy `big`: the frame opaque except where the leather is, with the gold ornaments around it
/// found by their colour (grown a little to take their dark outline, softened at the edge), and the leather as the default fill
BarArt ornateBar(const QImage & big)
{
	QImage crop = big.copy(ORNATE_RECT.x() * 4, ORNATE_RECT.y() * 4, ORNATE_RECT.width() * 4, ORNATE_RECT.height() * 4).convertToFormat(QImage::Format_ARGB32);
	const int w = crop.width(), h = crop.height();
	const auto at = [w](int x, int y) { return static_cast<size_t>(y) * w + x; };
	std::vector<unsigned char> gold(static_cast<size_t>(w) * h, 0), alpha(gold.size(), 0), leather(gold.size(), 0), tmp(gold.size(), 0);
	const QRect bar((BAR_FRAME.x() - ORNATE_RECT.x()) * 4, (BAR_FRAME.y() - ORNATE_RECT.y()) * 4, BAR_FRAME.width() * 4, BAR_FRAME.height() * 4);
	for(int y = 0; y < h; ++y)
		for(int x = 0; x < w; ++x)
		{
			const QRgb c = crop.pixel(x, y);
			if(qRed(c) > 120 && qGreen(c) > 85 && qRed(c) - qBlue(c) > 55 && qRed(c) >= qGreen(c) * 0.95)
				gold[at(x, y)] = 255;
			if(bar.contains(x, y) && qGreen(c) - qRed(c) > 14 && qBlue(c) - qRed(c) > 8)
				leather[at(x, y)] = 255; // the teal leather inside the frame's black line
		}
	for(int y = 0; y < h; ++y) // the ornaments' neighbourhood: grown by two pixels each way
		for(int x = 0; x < w; ++x)
		{
			bool any = false;
			for(int dy = -2; dy <= 2 && !any; ++dy)
				for(int dx = -2; dx <= 2 && !any; ++dx)
				{
					const int yy = y + dy, xx = x + dx;
					any = yy >= 0 && yy < h && xx >= 0 && xx < w && gold[at(xx, yy)];
				}
			alpha[at(x, y)] = any ? 255 : 0;
		}
	for(int y = bar.top(); y <= bar.bottom(); ++y)
		for(int x = bar.left(); x <= bar.right(); ++x)
			alpha[at(x, y)] = 255;
	const auto soften = [&](std::vector<unsigned char> & plane)
	{
		for(int pass = 0; pass < 2; ++pass) // a [1 2 1] blur along both axes, twice
		{
			for(int y = 0; y < h; ++y)
				for(int x = 0; x < w; ++x)
					tmp[at(x, y)] = static_cast<unsigned char>((plane[at(std::max(0, x - 1), y)] + 2 * plane[at(x, y)] + plane[at(std::min(w - 1, x + 1), y)]) / 4);
			for(int y = 0; y < h; ++y)
				for(int x = 0; x < w; ++x)
					plane[at(x, y)] = static_cast<unsigned char>((tmp[at(x, std::max(0, y - 1))] + 2 * tmp[at(x, y)] + tmp[at(x, std::min(h - 1, y + 1))]) / 4);
		}
	};
	soften(alpha);
	std::vector<unsigned char> hole = leather; // where the leather was: the frame is cut away there, with a soft edge, and the fill is opaque a little wider
	soften(hole);
	std::vector<unsigned char> fillAlpha(gold.size(), 0);
	for(int y = 0; y < h; ++y)
		for(int x = 0; x < w; ++x)
		{
			bool closeToLeather = false;
			for(int dy = -3; dy <= 3 && !closeToLeather; ++dy)
				for(int dx = -3; dx <= 3 && !closeToLeather; ++dx)
				{
					const int yy = y + dy, xx = x + dx;
					closeToLeather = yy >= 0 && yy < h && xx >= 0 && xx < w && leather[at(xx, yy)];
				}
			fillAlpha[at(x, y)] = closeToLeather ? 255 : 0;
		}
	QImage frame(w, h, QImage::Format_ARGB32), fill(w, h, QImage::Format_ARGB32);
	for(int y = 0; y < h; ++y)
		for(int x = 0; x < w; ++x)
		{
			const QRgb c = crop.pixel(x, y);
			frame.setPixel(x, y, qRgba(qRed(c), qGreen(c), qBlue(c), alpha[at(x, y)] * (255 - hole[at(x, y)]) / 255));
			fill.setPixel(x, y, qRgba(qRed(c), qGreen(c), qBlue(c), fillAlpha[at(x, y)]));
		}
	return BarArt{frame.convertToFormat(QImage::Format_ARGB32_Premultiplied), fill.convertToFormat(QImage::Format_ARGB32_Premultiplied), ORNATE_RECT.topLeft()};
}

/// The bar a picture carries of its own that is not the one every screen gets: where it is (800x600 pixels, the frame's outer edge, inclusive) and what it does to the art behind it.
/// October 14th: "we should definitely make all the originals and SOD+ROE load screen bars look the same": the Restoration of Erathia picture has a dark see-through bar of its own
/// (x 330 to 694, y 524 to 546), away from the place the game draws its progress blocks, so it is taken out before the common frame is stamped
struct OwnBar
{
	bool valid = false;
	int left = 0, top = 0, right = 0, bottom = 0;
	double gain[3] = {1, 1, 1}, offset[3] = {0, 0, 0}; // what the bar makes of a colour: seen = gain * art + offset, per channel
};

/// Finds the bar by its edges: the strongest straight horizontal edge in the lower part is its bottom, the first strong one above it its top, and the strong vertical edges
/// between them are its ends; then fits its effect on the colours from the pixels just inside its ends against the ones just outside them on the same rows
OwnBar findOwnBar(const QImage & picture)
{
	OwnBar bar;
	const QImage grey = picture.scaled(800, 600, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_Grayscale8);
	const auto g = [&](int x, int y) { return qGray(grey.pixel(x, y)); };
	std::vector<double> rows(600, 0.0);
	for(int y = 1; y < 600; ++y)
	{
		int sum = 0;
		for(int x = 450; x < 650; ++x)
			sum += std::abs(g(x, y) - g(x, y - 1));
		rows[y] = sum / 200.0;
	}
	int bottom = 480;
	for(int y = 480; y < 595; ++y)
		if(rows[y] > rows[bottom])
			bottom = y;
	const double peak = rows[bottom];
	int top = -1;
	for(int y = bottom - 40; y < bottom - 8 && top < 0; ++y)
		if(rows[y] >= 0.25 * peak)
			top = y;
	if(top < 0 || peak < 40.0)
		return bar;
	std::vector<double> cols(800, 0.0);
	double cpeak = 0;
	for(int x = 251; x < 790; ++x)
	{
		int sum = 0;
		for(int y = top + 4; y < bottom - 3; ++y)
			sum += std::abs(g(x, y) - g(x - 1, y));
		cols[x] = sum / static_cast<double>(bottom - 3 - top - 4);
		cpeak = std::max(cpeak, cols[x]);
	}
	int left = -1, right = -1;
	for(int x = 251; x < 790; ++x)
		if(cols[x] >= 0.25 * cpeak)
		{
			if(left < 0)
				left = x;
			right = x;
		}
	if(left < 0 || right - left < 250 || right - left > 450 || bottom - top < 14 || bottom - top > 40)
		return bar;
	bar.left = left;
	bar.top = top;
	bar.right = right;
	bar.bottom = bottom;
	const QImage rgb = picture.scaled(800, 600, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
	for(int channel = 0; channel < 3; ++channel)
	{
		const auto value = [&](int x, int y)
		{
			const QRgb c = rgb.pixel(x, y);
			return channel == 0 ? qRed(c) : channel == 1 ? qGreen(c) : qBlue(c);
		};
		double sumOut = 0, sumIn = 0, sumOutOut = 0, sumOutIn = 0;
		int n = 0;
		for(int y = top + 4; y <= bottom - 4; ++y)
			for(int dx = 3; dx <= 5; ++dx)
				for(int side = 0; side < 2; ++side)
				{
					const double in = value(side == 0 ? left + dx : right - dx, y);
					const double out = value(side == 0 ? left - dx : right + dx, y);
					sumOut += out;
					sumIn += in;
					sumOutOut += out * out;
					sumOutIn += out * in;
					++n;
				}
		const double variance = sumOutOut / n - (sumOut / n) * (sumOut / n);
		const double gain = variance > 1.0 ? (sumOutIn / n - (sumOut / n) * (sumIn / n)) / variance : 1.0;
		bar.gain[channel] = std::clamp(gain, 0.1, 1.0);
		bar.offset[channel] = sumIn / n - bar.gain[channel] * sumOut / n;
	}
	bar.valid = true;
	return bar;
}

/// The picture without that bar (`scale` times 800x600): inside the bar the colours are put back as they were before the dark layer, and the thin border lines and shadow
/// are replaced by a straight blend between the rows (or columns) just outside them and just inside; the art behind the bar shows through, as it did before the bar
QImage removeOwnBar(const QImage & picture, const OwnBar & bar, int scale)
{
	QImage image = picture.convertToFormat(QImage::Format_RGB32);
	const auto clampByte = [](double v) { return static_cast<int>(std::clamp(v, 0.0, 255.0) + 0.5); };
	const int x0 = (bar.left + 1) * scale, x1 = bar.right * scale, y0 = (bar.top + 1) * scale, y1 = bar.bottom * scale;
	for(int y = y0; y < y1; ++y)
	{
		QRgb * line = reinterpret_cast<QRgb *>(image.scanLine(y));
		for(int x = x0; x < x1; ++x)
			line[x] = qRgb(clampByte((qRed(line[x]) - bar.offset[0]) / bar.gain[0]), clampByte((qGreen(line[x]) - bar.offset[1]) / bar.gain[1]), clampByte((qBlue(line[x]) - bar.offset[2]) / bar.gain[2]));
	}
	const auto blendRows = [&](int r0, int r1, int xa, int xb) // rows r0 to r1 inclusive, columns xa to xb exclusive, in 800x600 pixels
	{
		const int ya = (r0 - 1) * scale, yb = (r1 + 1) * scale;
		std::vector<QRgb> up, down;
		for(int x = xa * scale; x < xb * scale; ++x)
		{
			up.push_back(image.pixel(x, ya));
			down.push_back(image.pixel(x, yb));
		}
		for(int y = r0 * scale; y < (r1 + 1) * scale; ++y)
		{
			const double t = (y - r0 * scale) / static_cast<double>((r1 + 1 - r0) * scale);
			for(size_t i = 0; i < up.size(); ++i)
				image.setPixel(xa * scale + static_cast<int>(i), y, qRgb(clampByte((1 - t) * qRed(up[i]) + t * qRed(down[i])), clampByte((1 - t) * qGreen(up[i]) + t * qGreen(down[i])),
					clampByte((1 - t) * qBlue(up[i]) + t * qBlue(down[i]))));
		}
	};
	const auto blendColumns = [&](int c0, int c1, int ya, int yb)
	{
		const int xa = (c0 - 1) * scale, xb = (c1 + 1) * scale;
		std::vector<QRgb> left, right;
		for(int y = ya * scale; y < yb * scale; ++y)
		{
			left.push_back(image.pixel(xa, y));
			right.push_back(image.pixel(xb, y));
		}
		for(int x = c0 * scale; x < (c1 + 1) * scale; ++x)
		{
			const double t = (x - c0 * scale) / static_cast<double>((c1 + 1 - c0) * scale);
			for(size_t i = 0; i < left.size(); ++i)
				image.setPixel(x, ya * scale + static_cast<int>(i), qRgb(clampByte((1 - t) * qRed(left[i]) + t * qRed(right[i])), clampByte((1 - t) * qGreen(left[i]) + t * qGreen(right[i])),
					clampByte((1 - t) * qBlue(left[i]) + t * qBlue(right[i]))));
		}
	};
	blendRows(bar.top - 2, bar.top + 3, bar.left - 3, bar.right + 4);
	blendRows(bar.bottom - 2, bar.bottom + 3, bar.left - 3, bar.right + 4);
	blendColumns(bar.left - 3, bar.left + 2, bar.top - 2, bar.bottom + 4);
	blendColumns(bar.right - 2, bar.right + 3, bar.top - 2, bar.bottom + 4);
	return image.convertToFormat(QImage::Format_RGB888);
}
}

LegacyPicturesWorker::LegacyPicturesWorker(QObject * parent)
	: QThread(parent)
{
}

QString LegacyPicturesWorker::baseFolder()
{
	return userFolder("LegacyPictures");
}

QString LegacyPicturesWorker::slugOf(const QString & name)
{
	QString slug = name.toLower();
	for(QChar & c : slug)
		if(!c.isLetterOrNumber() || c.unicode() > 127)
			c = '-';
	return slug;
}

QVector<LegacyPicturesWorker::Picture> LegacyPicturesWorker::selection()
{
	// the releases the game holds a menu or loading screen of (always), and the mods whose own pictures these are (only where installed):
	// the lists show what the player has (October 4th: "why do we have wake of gods? that's not in my mods list")
	QVector<Picture> all;
	const auto add = [&all](const char * wiki, const char * title, bool loading, const char * mod = "")
	{
		Picture p;
		p.wikiName = wiki;
		p.title = title;
		p.loading = loading;
		p.needsMod = mod;
		all.push_back(p);
	};
	add("Restoration of erathia loading screen.png", "Restoration of Erathia loading screen", true);
	add("AB Loading Screen.png", "Armageddon's Blade loading screen", true);
	add("AB Mutare.png", "Armageddon's Blade Mutare", true);
	add("AB Phoenix.png", "Armageddon's Blade Phoenix", true);
	add("Shadow of death loading.png", "Shadow of Death loading screen", true);
	add("SoD Crag Hack Yog.png", "Shadow of Death Crag Hack and Yog", true);
	add("SoD Gelu Gem.png", "Shadow of Death Gelu and Gem", true);
	add("Complete Loading Screen.png", "Heroes III Complete loading screen", true);
	add("Complete Crag Hack Yog.png", "Heroes III Complete Crag Hack and Yog", true);
	add("Complete Mutare.png", "Heroes III Complete Mutare", true);
	add("HotA Loading Screen.png", "Horn of the Abyss loading screen", true, "hota");
	add("Restoration of erathia menu no buttons.png", "Restoration of Erathia", false);
	add("SoD Lich.png", "Shadow of Death", false);

	QVector<Picture> chosen;
	for(auto p : all)
		if(p.needsMod.isEmpty() || !MenuBackgrounds::modFolder(p.needsMod.toStdString()).empty())
		{
			// the player's own copy, where one is kept and still reads as a picture of the right size
			const QString own = ownFolder() + "/" + p.wikiName;
			if(QFile::exists(own))
			{
				const QImage image(own);
				if(!image.isNull() && image.size() == QSize(OWN_WIDTH, OWN_HEIGHT))
					p.ownPath = own;
			}
			chosen.push_back(p);
		}
	return chosen;
}

QString LegacyPicturesWorker::ownFolder()
{
	return baseFolder() + "/Own";
}

/// "Shadow of Death.png" and "shadow_of_death" are the same name
static QString nameKey(QString name)
{
	name = QFileInfo(name).completeBaseName().toLower();
	QString key;
	for(const QChar ch : name)
		if(ch.isLetterOrNumber())
			key += ch;
	return key;
}

QStringList LegacyPicturesWorker::importOwnCopies(const QStringList & files)
{
	QStringList lines;
	QDir().mkpath(ownFolder());
	const auto known = selection();
	for(const QString & file : files)
	{
		const QString shown = QFileInfo(file).fileName();
		const QString key = nameKey(file);
		const Picture * match = nullptr;
		for(const auto & p : known)
			if(key == nameKey(p.title) || key == nameKey(p.wikiName))
				match = &p;
		if(match == nullptr)
		{
			lines << tr("%1: not used, no picture is named like it (for example Shadow of Death.png).").arg(shown);
			continue;
		}
		const QImage image(file);
		if(image.isNull())
		{
			lines << tr("%1: not used, it is not a picture the launcher can read.").arg(shown);
			continue;
		}
		if(image.size() != QSize(OWN_WIDTH, OWN_HEIGHT))
		{
			lines << tr("%1: not used, it is %2x%3 and the originals are %4x%5.").arg(shown).arg(image.width()).arg(image.height()).arg(OWN_WIDTH).arg(OWN_HEIGHT);
			continue;
		}
		const QString target = ownFolder() + "/" + match->wikiName;
		QFile::remove(target);
		if(!image.save(target, "PNG"))
		{
			lines << tr("%1: could not be kept in %2.").arg(shown, ownFolder());
			continue;
		}
		lines << tr("%1: kept as your own copy of %2.").arg(shown, match->title);
	}
	return lines;
}

QPair<int, int> LegacyPicturesWorker::plannedCounts()
{
	int loading = 0, menus = 0;
	for(const auto & p : selection())
		(p.loading ? loading : menus) += 1;
	return {loading, menus};
}

bool LegacyPicturesWorker::cancelled() const
{
	return isInterruptionRequested();
}

namespace
{
// the steps of a run, with what share of the whole bar each one has (the sharpener fetch only where it is needed)
struct Stage
{
	const char * title;
	int weight;
};
const Stage STAGES[] = {{"Asking the wiki", 3}, {"Downloading the pictures", 17}, {"Fetching the sharpener (once)", 20}, {"Sharpening the pictures 4x", 25}, {"Sharpening the menu buttons 4x", 30}, {"Finishing", 5}};
const int STAGE_COUNT = 6;
}

/// "33.0 of 43.4 MB at 2.4 MB/s": what has come down of how much, and how fast (the wording of every download step); a size the server
/// did not give is said so
static QString transferText(qint64 got, qint64 all, double bytesPerSecond)
{
	const bool inMegabytes = std::max<qint64>(got, all) >= 1048576;
	const auto number = [inMegabytes](qint64 bytes)
	{
		return inMegabytes ? QString::number(bytes / 1048576.0, 'f', 1) : QString::number(bytes / 1024.0, 'f', 0);
	};
	const QString unit = inMegabytes ? "MB" : "KB";
	QString text = all > 0 ? QString("%1 of %2 %3").arg(number(got), number(all), unit) : QString("%1 %2 received (total size unknown)").arg(number(got), unit);
	if(bytesPerSecond > 0)
		text += bytesPerSecond >= 1048576.0 ? QString(" at %1 MB/s").arg(bytesPerSecond / 1048576.0, 0, 'f', 1) : QString(" at %1 KB/s").arg(bytesPerSecond / 1024.0, 0, 'f', 0);
	return text;
}

void LegacyPicturesWorker::report(int stage, double fraction, const QString & detail)
{
	int before = 0, total = 0;
	for(int i = 0; i < STAGE_COUNT; ++i)
	{
		total += STAGES[i].weight;
		if(i < stage)
			before += STAGES[i].weight;
	}
	fraction = std::clamp(fraction, 0.0, 1.0);
	const int permille = static_cast<int>(1000.0 * (before + STAGES[stage].weight * fraction) / total);
	emit overall(permille, stage + 1, STAGE_COUNT, tr(STAGES[stage].title), detail);
}

QByteArray LegacyPicturesWorker::fetch(const QUrl & url, bool wiki, int timeoutMs, std::function<void(qint64, qint64, double)> bytes)
{
	if(wiki)
		msleep(700); // one request at a time with a pause: polite to the wiki
	QNetworkRequest request(url);
	request.setHeader(QNetworkRequest::UserAgentHeader, QString::fromLatin1(AGENT));
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
	QNetworkReply * reply = network->get(request);
	if(bytes)
	{
		// the rate is the last second or so of the transfer (a sample every 400 ms or more, blended with the one before), not the
		// average since the start, so a stall shows
		struct Rate
		{
			QElapsedTimer clock;
			qint64 lastMs = 0;
			qint64 lastGot = 0;
			double perSecond = 0;
		};
		auto rate = std::make_shared<Rate>();
		rate->clock.start();
		QObject::connect(reply, &QNetworkReply::downloadProgress, reply, [bytes, rate](qint64 got, qint64 all)
		{
			const qint64 now = rate->clock.elapsed();
			if(now - rate->lastMs >= 400)
			{
				const double sample = (got - rate->lastGot) * 1000.0 / std::max<qint64>(1, now - rate->lastMs);
				rate->perSecond = rate->perSecond > 0 ? (rate->perSecond + sample) / 2.0 : sample;
				rate->lastMs = now;
				rate->lastGot = got;
			}
			bytes(got, all, rate->perSecond);
		});
	}
	QEventLoop loop;
	QTimer timer;
	timer.setSingleShot(true);
	QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
	QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
	QTimer stopCheck;
	QObject::connect(&stopCheck, &QTimer::timeout, &loop, [&]() { if(cancelled()) loop.quit(); });
	timer.start(timeoutMs);
	stopCheck.start(300);
	loop.exec();
	QByteArray data;
	if(reply->isFinished() && reply->error() == QNetworkReply::NoError)
		data = reply->readAll();
	else if(reply->isFinished())
		failure = QString("%1: %2").arg(url.host(), reply->errorString());
	else
	{
		failure = cancelled() ? QString("stopped") : QString("%1 did not answer in time").arg(url.host());
		reply->abort();
	}
	reply->deleteLater();
	return data;
}

bool LegacyPicturesWorker::queryWiki(QVector<Picture> & pictures)
{
	// the address and the hash of each picture, from the wiki's own API, fifty to a request
	for(int from = 0; from < pictures.size(); from += 40)
	{
		QStringList titles;
		const int to = std::min<int>(pictures.size(), from + 40);
		for(int i = from; i < to; ++i)
			titles << ("File:" + pictures[i].wikiName);
		QUrl url(qEnvironmentVariable("DMB_LEGACY_WIKI", WIKI_API)); // the variable is a test hook: where the wiki cannot be reached
		QUrlQuery query;
		query.addQueryItem("action", "query");
		query.addQueryItem("format", "json");
		query.addQueryItem("prop", "imageinfo");
		query.addQueryItem("iiprop", "url|size|sha1");
		query.addQueryItem("titles", titles.join('|'));
		url.setQuery(query);
		const QByteArray data = fetch(url, true);
		if(data.isEmpty())
			return false;
		const QJsonObject pagesObject = QJsonDocument::fromJson(data).object()["query"].toObject()["pages"].toObject();
		for(auto it = pagesObject.begin(); it != pagesObject.end(); ++it)
		{
			const QJsonObject page = it.value().toObject();
			const QString title = page["title"].toString().mid(5); // without "File:"
			const QJsonArray info = page["imageinfo"].toArray();
			if(info.isEmpty())
				continue;
			const QString wanted = QString(title).replace(' ', '_');
			for(int i = from; i < to; ++i)
				if(QString(pictures[i].wikiName).replace(' ', '_').compare(wanted, Qt::CaseInsensitive) == 0)
				{
					pictures[i].url = info[0].toObject()["url"].toString();
					pictures[i].sha1 = info[0].toObject()["sha1"].toString();
					pictures[i].bytes = static_cast<qint64>(info[0].toObject()["size"].toDouble());
				}
		}
	}
	for(const auto & p : pictures)
		if(p.url.isEmpty() && p.ownPath.isEmpty())
		{
			failure = QString("the wiki has no picture named %1 any more").arg(p.wikiName);
			return false;
		}
	return true;
}

bool LegacyPicturesWorker::downloadOriginals(QVector<Picture> & pictures)
{
	const QString folder = baseFolder() + "/Original";
	QDir().mkpath(folder);
	int done = 0;
	qint64 allBytes = 0, doneBytes = 0;
	for(const auto & p : pictures)
		allBytes += p.bytes;
	for(auto & p : pictures)
	{
		if(cancelled())
		{
			failure = "stopped";
			return false;
		}
		if(!p.ownPath.isEmpty())
		{
			// the player's own copy stands in for the wiki's file: checked when it was taken and again when it was read for this run
			report(1, static_cast<double>(done) / pictures.size(), tr("Picture %1 of %2: %3, from your own copy").arg(done + 1).arg(pictures.size()).arg(p.title));
			p.originalPath = folder + "/" + p.wikiName;
			const QString ownSha = fileSha(p.ownPath, QCryptographicHash::Sha1);
			if(!(QFile::exists(p.originalPath) && fileSha(p.originalPath, QCryptographicHash::Sha1) == ownSha))
			{
				QFile::remove(p.originalPath);
				if(!QFile::copy(p.ownPath, p.originalPath))
				{
					failure = QString("your own copy of %1 could not be copied").arg(p.title);
					return false;
				}
			}
			p.sha1 = ownSha;
			p.bytes = QFileInfo(p.ownPath).size();
			++done;
			doneBytes += p.bytes;
			continue;
		}
		// the line of this picture: its own bytes and rate, and the pictures so far of all of them
		const auto line = [&](qint64 got, qint64 all, double rate)
		{
			QString text = tr("Picture %1 of %2: %3, %4").arg(done + 1).arg(pictures.size()).arg(p.title, transferText(got, all, rate));
			if(allBytes > 0)
				text += tr(".\nAll pictures: %1.").arg(transferText(doneBytes + got, allBytes, 0));
			const double fraction = allBytes > 0 ? static_cast<double>(doneBytes + got) / allBytes : (done + (all > 0 ? static_cast<double>(got) / all : 0.0)) / pictures.size();
			report(1, fraction, text);
		};
		if(allBytes > 0)
			report(1, static_cast<double>(doneBytes) / allBytes, tr("Picture %1 of %2: %3.\nAll pictures: %4.").arg(done + 1).arg(pictures.size()).arg(p.title, transferText(doneBytes, allBytes, 0)));
		else
			report(1, static_cast<double>(done) / pictures.size(), tr("Picture %1 of %2: %3").arg(done + 1).arg(pictures.size()).arg(p.title));
		p.originalPath = folder + "/" + p.wikiName;
		if(!(QFile::exists(p.originalPath) && fileSha(p.originalPath, QCryptographicHash::Sha1) == p.sha1))
		{
			bool good = false;
			for(int attempt = 0; attempt < 3 && !good && !cancelled(); ++attempt)
			{
				const QByteArray data = fetch(QUrl(p.url), true, 120000, line);
				if(!data.isEmpty() && sha(data, QCryptographicHash::Sha1) == p.sha1)
				{
					QFile file(p.originalPath + ".part");
					if(file.open(QIODevice::WriteOnly) && file.write(data) == data.size())
					{
						file.close();
						QFile::remove(p.originalPath);
						good = QFile::rename(p.originalPath + ".part", p.originalPath);
					}
				}
				else if(!data.isEmpty())
					failure = QString("%1 came down damaged (its hash is not the wiki's)").arg(p.wikiName);
			}
			if(!good)
			{
				if(failure.isEmpty())
					failure = QString("%1 could not be downloaded").arg(p.wikiName);
				return false;
			}
		}
		++done;
		doneBytes += p.bytes;
	}
	report(1, 1.0, tr("%1 pictures downloaded and checked").arg(pictures.size()));
	return true;
}

bool LegacyPicturesWorker::ensureSharpener(QString & exe)
{
#ifdef Q_OS_WIN
	const QString tools = baseFolder() + "/Tools/realesrgan";
	exe = tools + "/realesrgan-ncnn-vulkan.exe";
	if(QFile::exists(exe) && QFile::exists(tools + "/models/" + SHARPENER_MODEL + ".bin"))
		return true;
	report(2, 0.0, tr("Starting the download (about 45 MB)"));
	QDir().mkpath(tools);
	const QByteArray zip = fetch(QUrl(QString::fromLatin1(SHARPENER_URL)), false, 20 * 60 * 1000, [this](qint64 got, qint64 all, double rate)
	{
		// a pinned file of a known size: where the server gives none, that size stands
		const qint64 total = all > 0 ? all : 45474481;
		report(2, static_cast<double>(got) / total * 0.9, tr("Downloading the sharpener: %1").arg(transferText(got, total, rate)));
	});
	if(zip.isEmpty() || sha(zip, QCryptographicHash::Sha256) != QString::fromLatin1(SHARPENER_SHA256))
	{
		failure = zip.isEmpty() ? failure : QString("the sharpener download is not the file expected (its hash differs)");
		return false;
	}
	const QString zipPath = tools + "/package.zip";
	QFile file(zipPath);
	if(!file.open(QIODevice::WriteOnly) || file.write(zip) != zip.size())
		return false;
	file.close();
	report(2, 0.92, tr("Unpacking the sharpener"));
	QProcess tar;
	hideWindow(tar);
	tar.start("tar", {"-xf", QDir::toNativeSeparators(zipPath), "-C", QDir::toNativeSeparators(tools)});
	if(!tar.waitForFinished(300000) || tar.exitCode() != 0)
	{
		failure = "the sharpener package could not be unpacked";
		return false;
	}
	QFile::remove(zipPath);
	report(2, 1.0, tr("The sharpener is ready"));
	return QFile::exists(exe);
#else
	Q_UNUSED(exe);
	return false;
#endif
}

bool LegacyPicturesWorker::sharpen(const QString & exe, const QString & inFolder, const QString & outFolder, int expected, int stage, const QString & what, bool & usedProgram)
{
	QDir().mkpath(outFolder);
	// the program on a whole folder, which loads its model once; where it cannot run (no Vulkan card), the pictures are enlarged smoothly
	bool ranProgram = false;
	if(!exe.isEmpty() && QFile::exists(exe))
	{
		QProcess process;
		hideWindow(process);
		process.setWorkingDirectory(QFileInfo(exe).absolutePath());
		process.start(exe, {"-i", QDir::toNativeSeparators(inFolder), "-o", QDir::toNativeSeparators(outFolder), "-n", SHARPENER_MODEL, "-s", "4", "-f", "png"});
		QElapsedTimer clock;
		clock.start();
		while(process.state() != QProcess::NotRunning)
		{
			process.waitForFinished(700);
			{
				const int made = QDir(outFolder).entryList({"*.png"}).size();
				report(stage, static_cast<double>(made) / std::max(1, expected), tr("%1: %2 of %3 done").arg(what).arg(made).arg(expected));
			}
			if(cancelled() || clock.elapsed() > 45 * 60 * 1000)
			{
				process.kill();
				process.waitForFinished(3000);
				failure = cancelled() ? "stopped" : "the sharpener took too long";
				return false;
			}
		}
		ranProgram = process.exitCode() == 0 && QDir(outFolder).entryList({"*.png"}).size() >= expected;
	}
	usedProgram = usedProgram || ranProgram;
	if(!ranProgram)
	{
		int done = 0;
		for(const QString & name : QDir(inFolder).entryList({"*.png"}))
		{
			if(cancelled())
			{
				failure = "stopped";
				return false;
			}
			if(!QFile::exists(outFolder + "/" + name))
			{
				const QImage small(inFolder + "/" + name);
				small.scaled(small.size() * 4, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).save(outFolder + "/" + name);
			}
			++done;
			report(stage, static_cast<double>(done) / std::max(1, expected), tr("%1 (smooth enlarging): %2 of %3 done").arg(what).arg(done).arg(expected));
		}
	}
	return true;
}

bool LegacyPicturesWorker::sharpenPictures(const QVector<Picture> & pictures, const QString & exe, bool & usedProgram)
{
	const QString work = baseFolder() + "/Work/pictures";
	QDir(work).removeRecursively();
	QDir().mkpath(work + "/in");
	for(const auto & p : pictures)
	{
		const QImage image = rgbPicture(p.originalPath);
		if(image.isNull() || !image.save(work + "/in/" + slugOf(p.wikiName) + ".png"))
		{
			failure = QString("%1 could not be read").arg(p.wikiName);
			return false;
		}
	}
	if(!sharpen(exe, work + "/in", work + "/out", pictures.size(), 3, tr("Pictures"), usedProgram))
		return false;
	const auto fourTimes = [](const QImage & big)
	{
		return big.size() == QSize(3200, 2400) ? big : big.scaled(3200, 2400, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
	};
	// the progress bar frame for the loading pictures that have none: cut from the player's own Horn of the Abyss picture when it is among these,
	// else drawn in its look
	BarArt art4;
	for(const auto & p : pictures)
		if(p.loading && p.title == "Horn of the Abyss loading screen")
		{
			const QImage big(work + "/out/" + slugOf(p.wikiName) + ".png");
			if(!big.isNull())
				art4 = ornateBar(fourTimes(big));
		}
	if(!art4.valid())
		art4 = BarArt{drawnBarFrame(4), QImage(), BAR_FRAME.topLeft()};
	const BarArt art1 = art4.scaledTo(1);
	for(const auto & p : pictures)
	{
		const QImage original = rgbPicture(p.originalPath);
		// every loading picture except Horn of the Abyss's carries the same frame (October 14th): the ones with none get it, and a bar of another kind (the Restoration of Erathia
		// picture's dark one) is taken out first, so that the frame sits where the game's progress blocks are drawn; Horn of the Abyss's own ornate bar stays as it is
		const bool plain = p.loading && original.size() == QSize(OWN_WIDTH, OWN_HEIGHT);
		const bool hota = p.title == "Horn of the Abyss loading screen";
		const bool ownBar = plain && hasOwnBar(original);
		const OwnBar foreign = plain && ownBar && !hota ? findOwnBar(original) : OwnBar();
		const bool stamp = plain && !hota && (!ownBar || foreign.valid);
		// DMB (S172, November 13th: "the load bar trim on the restoration of erathia load screen is still kind of crowding the "Restoration of Erathia" text on the load
		// screen"): the common bar's lower cartouche reaches 15 pixels below its frame, and at the usual place it stood on the lettering that picture has under its own bar.
		// A picture whose own bar is taken out gets the common bar where its own bar was (the Restoration of Erathia one: 60 pixels left and 19 up), clear of the art
		// laid out round it; the client finds the bar in the picture's file (findBarSlot), so the progress blocks follow it
		const QPoint barOrigin = foreign.valid ? art1.origin + QPoint(foreign.left - BAR_FRAME.x(), foreign.top - BAR_FRAME.y()) : art1.origin;
		const QString slug = slugOf(p.title);
		const QString place = userFolder(p.loading ? "LoadingScreens" : "MenuBackgrounds");
		const QString prefix = p.loading ? "DMBLoad-" : "DMBMenuFile-";
		QDir().mkpath(place + "/Upscaled/DATA4X");
		QDir().mkpath(place + "/Upscaled/DATA3X");
		QDir().mkpath(place + "/Upscaled/DATA2X");
		const QString finalName = p.title + ".png";
		QFile::remove(place + "/" + finalName);
		if(stamp ? !stampBarFrame(foreign.valid ? removeOwnBar(original, foreign, 1) : original, art1.frame, barOrigin, 1, art1.fill).save(place + "/" + finalName) : !QFile::copy(p.originalPath, place + "/" + finalName))
		{
			failure = QString("%1 could not be put in the %2 folder").arg(finalName, p.loading ? "LoadingScreens" : "MenuBackgrounds");
			return false;
		}
		const QImage big(work + "/out/" + slugOf(p.wikiName) + ".png");
		if(big.isNull())
		{
			failure = QString("the sharpened %1 is missing").arg(p.wikiName);
			return false;
		}
		const QImage four = stamp ? stampBarFrame(foreign.valid ? removeOwnBar(fourTimes(big), foreign, 4) : fourTimes(big), art4.frame, barOrigin, 4, art4.fill) : fourTimes(big);
		const QString file = prefix + slugOf(finalName.left(finalName.size() - 4)) + ".png";
		four.save(place + "/Upscaled/DATA4X/" + file);
		four.scaled(2400, 1800, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).save(place + "/Upscaled/DATA3X/" + file);
		four.scaled(1600, 1200, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).save(place + "/Upscaled/DATA2X/" + file);
	}
	QDir(work).removeRecursively();
	return true;
}

/// October 5th: "these cutouts still have some really nasty jagged edges". The cut-out's alpha comes from the 1x sprite's hard mask, so each
/// 1x pixel of its outline shows as a 4 px stair. The alpha is blurred (a gaussian of `sigma` pixels) and made sharp again with a smooth step:
/// the contour is a smooth line with a feather of about 2 px; the colours, the artist's dark outline among them, are left as they are
static void smoothContour(QImage & image, double sigma)
{
	const int w = image.width(), h = image.height();
	const int radius = static_cast<int>(std::ceil(sigma * 3));
	std::vector<float> kernel(2 * radius + 1);
	float sum = 0;
	for(int i = -radius; i <= radius; ++i)
		sum += kernel[i + radius] = std::exp(-(i * i) / (2.0f * static_cast<float>(sigma * sigma)));
	for(auto & k : kernel)
		k /= sum;
	std::vector<float> a(static_cast<size_t>(w) * h), t(a.size());
	for(int y = 0; y < h; ++y)
	{
		const QRgb * line = reinterpret_cast<const QRgb *>(image.constScanLine(y));
		for(int x = 0; x < w; ++x)
			a[static_cast<size_t>(y) * w + x] = qAlpha(line[x]) / 255.0f;
	}
	for(int y = 0; y < h; ++y) // across (nothing outside the picture)
		for(int x = 0; x < w; ++x)
		{
			float v = 0;
			for(int i = std::max(-radius, -x); i <= std::min(radius, w - 1 - x); ++i)
				v += a[static_cast<size_t>(y) * w + x + i] * kernel[i + radius];
			t[static_cast<size_t>(y) * w + x] = v;
		}
	const auto step = [](float low, float high, float v)
	{
		const float k = std::clamp((v - low) / (high - low), 0.0f, 1.0f);
		return k * k * (3 - 2 * k);
	};
	for(int y = 0; y < h; ++y) // down, and back into the picture
	{
		QRgb * line = reinterpret_cast<QRgb *>(image.scanLine(y));
		for(int x = 0; x < w; ++x)
		{
			float v = 0;
			for(int i = std::max(-radius, -y); i <= std::min(radius, h - 1 - y); ++i)
				v += t[static_cast<size_t>(y + i) * w + x] * kernel[i + radius];
			line[x] = qRgba(qRed(line[x]), qGreen(line[x]), qBlue(line[x]), static_cast<int>(std::lround(step(0.28f, 0.62f, v) * 255.0f)));
		}
	}
}

/// For every pixel the distance to the nearest `feature` pixel (Felzenszwalb and Huttenlocher's exact transform) and that pixel's index
static void distanceFrom(const std::vector<unsigned char> & feature, int w, int h, std::vector<float> & dist, std::vector<int> & nearest)
{
	const double inf = 1e18;
	std::vector<double> d1(static_cast<size_t>(w) * h, inf);
	std::vector<int> row(d1.size(), -1);
	for(int x = 0; x < w; ++x)
	{
		int last = -1;
		for(int y = 0; y < h; ++y) // nearest feature above (or on) each pixel
		{
			if(feature[static_cast<size_t>(y) * w + x])
				last = y;
			if(last >= 0)
			{
				d1[static_cast<size_t>(y) * w + x] = static_cast<double>(y - last) * (y - last);
				row[static_cast<size_t>(y) * w + x] = last;
			}
		}
		last = -1;
		for(int y = h - 1; y >= 0; --y) // and below
		{
			if(feature[static_cast<size_t>(y) * w + x])
				last = y;
			if(last >= 0 && static_cast<double>(last - y) * (last - y) < d1[static_cast<size_t>(y) * w + x])
			{
				d1[static_cast<size_t>(y) * w + x] = static_cast<double>(last - y) * (last - y);
				row[static_cast<size_t>(y) * w + x] = last;
			}
		}
	}
	dist.assign(d1.size(), 1e9f);
	nearest.assign(d1.size(), -1);
	std::vector<int> v(w);
	std::vector<double> z(w + 1);
	for(int y = 0; y < h; ++y)
	{
		const double * f = &d1[static_cast<size_t>(y) * w];
		int k = -1;
		for(int q = 0; q < w; ++q)
		{
			if(f[q] >= inf)
				continue;
			double s = -inf;
			while(k >= 0)
			{
				s = ((f[q] + static_cast<double>(q) * q) - (f[v[k]] + static_cast<double>(v[k]) * v[k])) / (2.0 * q - 2.0 * v[k]);
				if(s <= z[k])
					--k;
				else
					break;
			}
			if(k < 0)
				s = -inf;
			++k;
			v[k] = q;
			z[k] = s;
			z[k + 1] = inf;
		}
		if(k < 0)
			continue; // no feature in this picture at all
		int j = 0;
		for(int x = 0; x < w; ++x)
		{
			while(z[j + 1] < x)
				++j;
			const size_t at = static_cast<size_t>(y) * w + x;
			const double dx = x - v[j];
			dist[at] = static_cast<float>(std::sqrt(dx * dx + f[v[j]]));
			nearest[at] = row[static_cast<size_t>(y) * w + v[j]] * w + v[j];
		}
	}
}

static void blurPlane(std::vector<float> & plane, int w, int h, double sigma)
{
	const int radius = static_cast<int>(std::ceil(sigma * 3));
	std::vector<float> kernel(2 * radius + 1);
	float sum = 0;
	for(int i = -radius; i <= radius; ++i)
		sum += kernel[i + radius] = std::exp(-(i * i) / (2.0f * static_cast<float>(sigma * sigma)));
	for(auto & k : kernel)
		k /= sum;
	std::vector<float> t(plane.size());
	for(int y = 0; y < h; ++y)
		for(int x = 0; x < w; ++x)
		{
			float v = 0, weight = 0;
			for(int i = std::max(-radius, -x); i <= std::min(radius, w - 1 - x); ++i)
			{
				v += plane[static_cast<size_t>(y) * w + x + i] * kernel[i + radius];
				weight += kernel[i + radius];
			}
			t[static_cast<size_t>(y) * w + x] = v / weight;
		}
	for(int y = 0; y < h; ++y)
		for(int x = 0; x < w; ++x)
		{
			float v = 0, weight = 0;
			for(int i = std::max(-radius, -y); i <= std::min(radius, h - 1 - y); ++i)
			{
				v += t[static_cast<size_t>(y + i) * w + x] * kernel[i + radius];
				weight += kernel[i + radius];
			}
			plane[static_cast<size_t>(y) * w + x] = v / weight;
		}
}

static float smoothStep01(float v)
{
	const float k = std::clamp(v, 0.0f, 1.0f);
	return k * k * (3 - 2 * k);
}

/// the size of each button: 85% of the original art, then fitted so its solid body is as wide as the same button's in HotA (the widths were measured
/// on HotA's frames at 1x: NEW 149, LOAD 167, HIGH SCORE 170, CREDITS 117, QUIT 77, SINGLE 140, MULTI 107, CAMPAIGN 147, TUTORIAL 141, BACK 78 px)
static double hotaScale(const QString & name)
{
	static const QMap<QString, double> scales{{"MMENUNG", 0.801}, {"MMENULG", 0.820}, {"MMENUHS", 0.790}, {"MMENUCR", 0.773}, {"MMENUQT", 0.831},
		{"GTSINGL", 0.788}, {"GTMULTI", 0.784}, {"GTCAMPN", 0.805}, {"GTTUTOR", 0.794}, {"GTBACK", 0.762}};
	return scales.value(name, 0.85);
}

/// October 5th and 6th: "we want to iterate until we get icons that look as good as HOTA's". The method of HotA's own button art
/// (Research/2026-10-05-HotA-Main-Menu-Buttons.md), applied to a button cut out at 4x: the floating bits are dropped, the button is
/// drawn smaller (its centre kept) so its edge is a soft ramp of alpha, the baked reddish ring inside the outline is painted over with the
/// colours next to it, a soft near-black shadow sits in the alpha channel under it, and the hover frame adds a soft white glow.
/// `cut` is the 4x frame with the colour defined everywhere and the alpha of the cut; `scale` is the button's size against the original art; holes of
/// a few pixels are closed, the art's own tears stay open
static void hotaButton(const QImage & cut, double scale, QImage & normal, QImage & hover)
{
	const float ramp = 10.0f, shadowWidth = 22.0f, shadowAlpha = 0.7f, glowRadius = 14.0f;
	const int shadowDx = 4, shadowDy = 6;
	const float ringOuter = 22.0f, outline = 4.5f;
	const int w = cut.width(), h = cut.height();
	const size_t count = static_cast<size_t>(w) * h;
	// the cut's mask without floating bits and holes
	std::vector<unsigned char> mask(count, 0);
	for(int y = 0; y < h; ++y)
		for(int x = 0; x < w; ++x)
			mask[static_cast<size_t>(y) * w + x] = qAlpha(cut.pixel(x, y)) > 127;
	{
		std::vector<int> label(count, 0), stack;
		std::vector<size_t> sizes{0};
		for(size_t start = 0; start < count; ++start)
		{
			if(!mask[start] || label[start])
				continue;
			const int id = static_cast<int>(sizes.size());
			sizes.push_back(0);
			stack.assign(1, static_cast<int>(start));
			label[start] = id;
			while(!stack.empty())
			{
				const int at = stack.back();
				stack.pop_back();
				++sizes[id];
				const int x = at % w, y = at / w;
				const int next[4] = {x > 0 ? at - 1 : -1, x < w - 1 ? at + 1 : -1, y > 0 ? at - w : -1, y < h - 1 ? at + w : -1};
				for(const int n : next)
					if(n >= 0 && mask[n] && !label[n])
					{
						label[n] = id;
						stack.push_back(n);
					}
			}
		}
		const size_t biggest = *std::max_element(sizes.begin(), sizes.end());
		for(size_t i = 0; i < count; ++i)
			if(mask[i] && sizes[label[i]] < biggest * 0.02)
				mask[i] = 0;
		// holes: outside pixels the border cannot reach
		std::vector<unsigned char> reached(count, 0);
		stack.clear();
		for(int x = 0; x < w; ++x)
			for(const int y : {0, h - 1})
				if(!mask[static_cast<size_t>(y) * w + x] && !reached[static_cast<size_t>(y) * w + x])
				{
					reached[static_cast<size_t>(y) * w + x] = 1;
					stack.push_back(y * w + x);
				}
		for(int y = 0; y < h; ++y)
			for(const int x : {0, w - 1})
				if(!mask[static_cast<size_t>(y) * w + x] && !reached[static_cast<size_t>(y) * w + x])
				{
					reached[static_cast<size_t>(y) * w + x] = 1;
					stack.push_back(y * w + x);
				}
		while(!stack.empty())
		{
			const int at = stack.back();
			stack.pop_back();
			const int x = at % w, y = at / w;
			const int next[4] = {x > 0 ? at - 1 : -1, x < w - 1 ? at + 1 : -1, y > 0 ? at - w : -1, y < h - 1 ? at + w : -1};
			for(const int n : next)
				if(n >= 0 && !mask[n] && !reached[n])
				{
					reached[n] = 1;
					stack.push_back(n);
				}
		}
		// only pinholes are closed: the art's own tears and gaps (the sail of CAMPAIGN) stay open
		const size_t pinhole = 40;
		std::vector<unsigned char> seen(count, 0);
		for(size_t start = 0; start < count; ++start)
		{
			if(mask[start] || reached[start] || seen[start])
				continue;
			std::vector<int> region{static_cast<int>(start)};
			seen[start] = 1;
			for(size_t at = 0; at < region.size(); ++at)
			{
				const int x = region[at] % w, y = region[at] / w;
				const int next[4] = {x > 0 ? region[at] - 1 : -1, x < w - 1 ? region[at] + 1 : -1, y > 0 ? region[at] - w : -1, y < h - 1 ? region[at] + w : -1};
				for(const int n : next)
					if(n >= 0 && !mask[n] && !reached[n] && !seen[n])
					{
						seen[n] = 1;
						region.push_back(n);
					}
			}
			if(region.size() <= pinhole)
				for(const int i : region)
					mask[i] = 1;
		}
	}
	int minX = w, maxX = -1, minY = h, maxY = -1;
	for(int y = 0; y < h; ++y)
		for(int x = 0; x < w; ++x)
			if(mask[static_cast<size_t>(y) * w + x])
			{
				minX = std::min(minX, x);
				maxX = std::max(maxX, x);
				minY = std::min(minY, y);
				maxY = std::max(maxY, y);
			}
	normal = QImage(w, h, QImage::Format_ARGB32);
	normal.fill(Qt::transparent);
	hover = normal;
	if(maxX < 0)
		return;
	// the colour and the mask at 85%, the centre of the shape where it was
	const double cx = (minX + maxX) / 2.0, cy = (minY + maxY) / 2.0;
	QImage colour(w, h, QImage::Format_RGB32);
	QImage solid(w, h, QImage::Format_Grayscale8);
	for(int y = 0; y < h; ++y)
		for(int x = 0; x < w; ++x)
		{
			colour.setPixel(x, y, qRgb(qRed(cut.pixel(x, y)), qGreen(cut.pixel(x, y)), qBlue(cut.pixel(x, y))));
			solid.setPixel(x, y, mask[static_cast<size_t>(y) * w + x] ? qRgb(255, 255, 255) : qRgb(0, 0, 0));
		}
	const int sw = static_cast<int>(std::lround(w * scale)), sh = static_cast<int>(std::lround(h * scale));
	const QImage smallColour = colour.scaled(sw, sh, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
	const QImage smallSolid = solid.scaled(sw, sh, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
	const int ox = static_cast<int>(std::lround(cx * (1 - scale))), oy = static_cast<int>(std::lround(cy * (1 - scale)));
	std::vector<float> rgb(count * 3, 0.0f);
	std::fill(mask.begin(), mask.end(), 0);
	for(int y = 0; y < sh; ++y)
		for(int x = 0; x < sw; ++x)
		{
			const int px = x + ox, py = y + oy;
			if(px < 0 || py < 0 || px >= w || py >= h)
				continue;
			const QRgb c = smallColour.pixel(x, y);
			const size_t at = static_cast<size_t>(py) * w + px;
			rgb[at * 3] = static_cast<float>(qRed(c));
			rgb[at * 3 + 1] = static_cast<float>(qGreen(c));
			rgb[at * 3 + 2] = static_cast<float>(qBlue(c));
			mask[at] = qGray(smallSolid.pixel(x, y)) > 127;
		}
	// distances: inside the shape to its edge, outside to the shape
	std::vector<unsigned char> inverse(count), shape(mask);
	for(size_t i = 0; i < count; ++i)
		inverse[i] = !mask[i];
	std::vector<float> din, dout, edgeSigned(count);
	std::vector<int> unused;
	distanceFrom(inverse, w, h, din, unused);
	distanceFrom(shape, w, h, dout, unused);
	for(size_t i = 0; i < count; ++i)
		edgeSigned[i] = mask[i] ? din[i] - 0.5f : -(dout[i] - 0.5f);
	// the baked reddish-brown ring inside the near-black outline: replaced by the nearest colour that is not part of it, eased by a blur
	std::vector<unsigned char> ring(count, 0), good(count, 0);
	for(size_t i = 0; i < count; ++i)
	{
		const float r = rgb[i * 3], g = rgb[i * 3 + 1], b = rgb[i * 3 + 2];
		const bool reddish = r > 1.5f * g + 6 && r > 1.2f * b + 6 && r < 175 && g < 75;
		ring[i] = mask[i] && din[i] > outline && din[i] <= ringOuter && reddish;
		good[i] = mask[i] && din[i] > outline && !ring[i];
	}
	std::vector<float> nearestDist;
	std::vector<int> nearest;
	distanceFrom(good, w, h, nearestDist, nearest);
	std::vector<float> bled(count * 3), soft(count);
	for(size_t i = 0; i < count; ++i)
	{
		const int from = nearest[i] >= 0 ? nearest[i] : static_cast<int>(i);
		for(int k = 0; k < 3; ++k)
			bled[i * 3 + k] = rgb[static_cast<size_t>(from) * 3 + k];
		soft[i] = ring[i] ? 1.0f : 0.0f;
	}
	std::vector<float> plane(count);
	for(int k = 0; k < 3; ++k)
	{
		for(size_t i = 0; i < count; ++i)
			plane[i] = bled[i * 3 + k];
		blurPlane(plane, w, h, 2.0);
		for(size_t i = 0; i < count; ++i)
			bled[i * 3 + k] = plane[i];
	}
	blurPlane(soft, w, h, 1.5);
	// the shadow: the shape moved down and right, near-black, a soft alpha ramp
	std::vector<unsigned char> moved(count, 0);
	for(int y = 0; y < h; ++y)
		for(int x = 0; x < w; ++x)
		{
			const int sx = x - shadowDx, sy = y - shadowDy;
			if(sx >= 0 && sy >= 0 && sx < w && sy < h && mask[static_cast<size_t>(sy) * w + sx])
				moved[static_cast<size_t>(y) * w + x] = 1;
		}
	std::vector<float> shadowDist;
	distanceFrom(moved, w, h, shadowDist, unused);
	// the glow: the shape grown by the radius and blurred
	std::vector<float> glow(count);
	for(size_t i = 0; i < count; ++i)
		glow[i] = dout[i] <= glowRadius || mask[i] ? 1.0f : 0.0f;
	blurPlane(glow, w, h, glowRadius * 0.7);
	for(size_t i = 0; i < count; ++i)
	{
		const int x = static_cast<int>(i % w), y = static_cast<int>(i / w);
		float r = rgb[i * 3], g = rgb[i * 3 + 1], b = rgb[i * 3 + 2];
		if(mask[i])
		{
			const float s = soft[i];
			r = r * (1 - s) + bled[i * 3] * s;
			g = g * (1 - s) + bled[i * 3 + 1] * s;
			b = b * (1 - s) + bled[i * 3 + 2] * s;
		}
		const float edge = smoothStep01((edgeSigned[i] + ramp / 2) / ramp);
		const float under = moved[i] ? shadowAlpha : shadowAlpha * std::pow(1 - smoothStep01(shadowDist[i] / shadowWidth), 1.5f);
		const float total = edge + under * (1 - edge);
		const float cr = r * edge + 8 * (1 - edge), cg = g * edge + 6 * (1 - edge), cb = b * edge + 6 * (1 - edge);
		normal.setPixel(x, y, qRgba(std::clamp(static_cast<int>(cr + 0.5f), 0, 255), std::clamp(static_cast<int>(cg + 0.5f), 0, 255),
			std::clamp(static_cast<int>(cb + 0.5f), 0, 255), std::clamp(static_cast<int>(total * 255 + 0.5f), 0, 255)));
		const float lit = std::clamp(glow[i] * 1.8f, 0.0f, 1.0f) * (1 - edge);
		const float both = std::max(lit * 0.95f, total);
		const float keep = both > 0.001f ? total / both : 1.0f;
		hover.setPixel(x, y, qRgba(std::clamp(static_cast<int>(cr * keep + 255 * (1 - keep) + 0.5f), 0, 255),
			std::clamp(static_cast<int>(cg * keep + 255 * (1 - keep) + 0.5f), 0, 255), std::clamp(static_cast<int>(cb * keep + 255 * (1 - keep) + 0.5f), 0, 255),
			std::clamp(static_cast<int>(both * 255 + 0.5f), 0, 255)));
	}
}

bool LegacyPicturesWorker::sharpenButtons(const QString & exe, bool & usedProgram)
{
	// the buttons of the Complete release, cut out of the player's own sprite archive with the glow taken away (MenuBackgrounds), each
	// frame on a neutral grey with a margin for the sharpener, then back to a transparent frame with a sharp edge
	const MenuEra * era = nullptr;
	for(const auto & candidate : MenuBackgrounds::eras())
		if(candidate.id == BUTTON_RELEASE && !candidate.sprites.empty())
			era = &candidate;
	if(era == nullptr)
		return true; // no such archive: the buttons stay as the game draws them
	const QString work = baseFolder() + "/Work/buttons";
	QDir(work).removeRecursively();
	QDir().mkpath(work + "/in");
	QMap<QString, QImage> bases;
	for(const QString & name : BUTTONS)
	{
		const auto frames = MenuBackgrounds::neutralFrames(*era, name.toStdString());
		for(size_t n = 0; n < frames.size(); ++n)
		{
			const auto & frame = frames[n];
			QImage base(frame.fullWidth, frame.fullHeight, QImage::Format_ARGB32);
			base.fill(Qt::transparent);
			for(int y = 0; y < frame.fullHeight; ++y)
				for(int x = 0; x < frame.fullWidth; ++x)
				{
					const ui8 index = frame.pixels[static_cast<size_t>(y) * frame.fullWidth + x];
					if(index > 7)
						base.setPixel(x, y, qRgba(frame.palette[index * 3], frame.palette[index * 3 + 1], frame.palette[index * 3 + 2], 255));
				}
			const QString key = QString("%1_%2").arg(name).arg(n);
			bases[key] = base;
			QImage flat(base.width() + 2 * MARGIN, base.height() + 2 * MARGIN, QImage::Format_RGB888);
			flat.fill(FLAT_GREY);
			QPainter painter(&flat);
			painter.drawImage(MARGIN, MARGIN, base);
			painter.end();
			flat.save(work + "/in/" + key + ".png");
		}
	}
	if(bases.isEmpty())
		return true;
	if(!sharpen(exe, work + "/in", work + "/out", bases.size(), 4, tr("Button frames"), usedProgram))
		return false;
	const QString root = userFolder("MenuBackgrounds") + "/Upscaled";
	for(auto it = bases.begin(); it != bases.end(); ++it)
	{
		const QImage up(work + "/out/" + it.key() + ".png");
		if(up.isNull())
		{
			failure = QString("the sharpened button %1 is missing").arg(it.key());
			return false;
		}
		const QImage base = it.value();
		const int scale = up.width() / (base.width() + 2 * MARGIN);
		QImage cut = up.copy(MARGIN * scale, MARGIN * scale, base.width() * scale, base.height() * scale).convertToFormat(QImage::Format_ARGB32);
		// the edge from the original's own outline: its alpha enlarged smoothly and made sharp again
		const QImage alpha = base.scaled(cut.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
		for(int y = 0; y < cut.height(); ++y)
			for(int x = 0; x < cut.width(); ++x)
			{
				const int a = qAlpha(alpha.pixel(x, y));
				const int sharp = a > 170 ? 255 : (a < 70 ? 0 : (a - 70) * 255 / 100);
				cut.setPixel(x, y, qRgba(qRed(cut.pixel(x, y)), qGreen(cut.pixel(x, y)), qBlue(cut.pixel(x, y)), sharp));
			}
		smoothContour(cut, 5.0);
		const QString name = it.key().section('_', 0, 0);
		if(it.key().section('_', 1, 1).toInt() != 0)
			continue; // one button, drawn from its first frame: normal and down alike, the glowing frame for the highlight
		QImage normal, hover;
		hotaButton(cut, hotaScale(name), normal, hover);
		for(int frameNumber = 0; bases.contains(QString("%1_%2").arg(name).arg(frameNumber)); ++frameNumber)
			for(int factor = 2; factor <= 4; ++factor)
			{
				const QImage & frame = frameNumber < 2 ? normal : hover;
				const QString sub = QString("DMBN-%1-%2").arg(BUTTON_RELEASE, name);
				const QString folder = QString("%1/SPRITES%2X").arg(root).arg(factor);
				QDir().mkpath(folder + "/" + sub);
				const QImage out = factor == 4 ? frame : frame.scaled(frame.width() * factor / 4, frame.height() * factor / 4, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
				out.save(QString("%1/%2/%3.png").arg(folder, sub).arg(frameNumber));
			}
	}
	for(const QString & name : BUTTONS)
	{
		int count = 0;
		while(bases.contains(QString("%1_%2").arg(name).arg(count)))
			++count;
		if(count == 0)
			continue;
		QJsonArray frames;
		for(int n = 0; n < count; ++n)
			frames.append(QString("%1.png").arg(n));
		const QString sub = QString("DMBN-%1-%2").arg(BUTTON_RELEASE, name);
		QJsonObject layout{{"basepath", sub + "/"}, {"sequences", QJsonArray{QJsonObject{{"group", 0}, {"frames", frames}}}}};
		for(int factor = 2; factor <= 4; ++factor)
		{
			QFile file(QString("%1/SPRITES%2X/%3.json").arg(root).arg(factor).arg(sub));
			if(file.open(QIODevice::WriteOnly))
				file.write(QJsonDocument(layout).toJson());
		}
	}
	QDir(work).removeRecursively();
	return true;
}

void LegacyPicturesWorker::writeIndex(const QVector<Picture> & pictures, bool usedProgram)
{
	QJsonArray files;
	for(const auto & p : pictures)
		files.append(QJsonObject{{"file", p.wikiName}, {"title", p.title}, {"kind", p.loading ? "loading screen" : "menu picture"},
			{"bytes", QFileInfo(p.originalPath).size()}, {"sha1", p.sha1}, {"source", p.ownPath.isEmpty() ? "wiki" : "own copy"}, {"wiki", "https://heroes.thelazy.net/index.php/File:" + QString(p.wikiName).replace(' ', '_')}});
	QJsonObject index{{"pipeline", PIPELINE_VERSION}, {"loadBars", LOAD_BARS_VERSION}, {"finished", QDateTime::currentDateTime().toString(Qt::ISODate)},
		{"sharpened", usedProgram ? "realesrgan-x4plus" : "smooth resize (the sharpener could not run)"}, {"files", files}};
	QFile file(baseFolder() + "/index.json");
	if(file.open(QIODevice::WriteOnly))
		file.write(QJsonDocument(index).toJson());
}

void LegacyPicturesWorker::run()
{
	HttpsAccess manager; // the prebuilt Qt has no SSL (httpsaccess.h)
	network = &manager;
	failure.clear();
	QDir().mkpath(baseFolder());
	QVector<Picture> pictures = selection();
	report(0, 0.0, tr("Asking the Heroes III wiki which pictures there are"));
	int leftOut = 0;
	if(!queryWiki(pictures) && !cancelled())
	{
		// the wiki did not answer (or lacks a picture): the pictures with an own copy, or already answered, go on; the rest are left out
		QVector<Picture> usable;
		for(const auto & p : pictures)
			if(!p.ownPath.isEmpty() || !p.url.isEmpty())
				usable.push_back(p);
		if(usable.isEmpty() || std::none_of(usable.begin(), usable.end(), [](const Picture & p) { return !p.ownPath.isEmpty(); }))
		{
			emit finishedWith(false, failure.isEmpty() ? QString("the wiki could not be asked") : failure);
			return;
		}
		leftOut = pictures.size() - usable.size();
		pictures = usable;
		failure.clear();
	}
	if(cancelled() || !downloadOriginals(pictures))
	{
		emit finishedWith(false, failure.isEmpty() ? QString("the download did not finish") : failure);
		return;
	}
	// a second press with nothing new: the same pipeline made all of it, with the sharpener, and every file is in place
	{
		bool complete = false;
		QFile indexFile(baseFolder() + "/index.json");
		if(indexFile.open(QIODevice::ReadOnly))
		{
			const QJsonObject index = QJsonDocument::fromJson(indexFile.readAll()).object();
			complete = index["pipeline"].toInt() == PIPELINE_VERSION && index["loadBars"].toInt() == LOAD_BARS_VERSION && index["sharpened"].toString() == "realesrgan-x4plus"
				&& index["files"].toArray().size() == pictures.size();
		}
		for(const auto & p : pictures)
		{
			const QString place = userFolder(p.loading ? "LoadingScreens" : "MenuBackgrounds");
			const QString prefix = p.loading ? "DMBLoad-" : "DMBMenuFile-";
			if(!QFile::exists(place + "/" + p.title + ".png") || !QFile::exists(place + "/Upscaled/DATA4X/" + prefix + slugOf(p.title) + ".png"))
				complete = false;
		}
		for(const QString & name : BUTTONS)
			if(!QFile::exists(QString("%1/Upscaled/SPRITES4X/DMBN-%2-%3.json").arg(userFolder("MenuBackgrounds"), BUTTON_RELEASE, name)))
				complete = false;
		if(complete)
		{
			MenuBackgrounds::rescan();
			report(5, 1.0, tr("Everything is already in place"));
			emit finishedWith(true, QString("Nothing new: the %1 loading screens and menu pictures and the sharpened menu buttons are already in place.").arg(pictures.size()));
			return;
		}
	}
	QString exe;
	const bool haveProgram = ensureSharpener(exe);
	if(!haveProgram)
		exe.clear();
	bool usedProgram = false;
	if(!sharpenPictures(pictures, exe, usedProgram) || !sharpenButtons(exe, usedProgram))
	{
		emit finishedWith(false, failure.isEmpty() ? QString("the sharpening did not finish") : failure);
		return;
	}
	report(5, 0.2, tr("Writing the list of files"));
	writeIndex(pictures, usedProgram);
	report(5, 0.7, tr("Adding the pictures to the lists"));
	MenuBackgrounds::rescan();
	report(5, 1.0, tr("Done"));
	int loading = 0, menus = 0, own = 0;
	for(const auto & p : pictures)
	{
		(p.loading ? loading : menus) += 1;
		own += p.ownPath.isEmpty() ? 0 : 1;
	}
	QString message = QString("%1 loading screens and %2 menu pictures added, with the menu buttons, %3. Pick them in the Main menu background and Loading screen lists.")
		.arg(loading).arg(menus).arg(usedProgram ? "all sharpened 4x" : "enlarged smoothly (the sharpener could not run on this computer)");
	if(own > 0)
		message += QString(" %1 of the pictures are your own copies.").arg(own);
	if(leftOut > 0)
		message += QString(" The wiki could not be reached, so %1 pictures that you have no own copy of were left out; press the \"Start\" button again when it can be.").arg(leftOut);
	emit finishedWith(true, message);
}

LegacyPicturesDialog::LegacyPicturesDialog(QWidget * parent)
	: QDialog(parent)
{
	setWindowTitle(tr("Get legacy menu themes and load screens"));
	setMinimumWidth(520);
	auto * layout = new QVBoxLayout(this);
	const auto counts = LegacyPicturesWorker::plannedCounts();
	plan = new QLabel(tr("This fetches %1 loading screens and %2 menu pictures of the Heroes III releases you have from the Heroes III wiki "
		"(about 10 MB, one picture at a time), cuts the menu buttons out of your own game files, and sharpens everything 4 times larger with "
		"Real-ESRGAN (a small program of about 45 MB, fetched once, which needs a graphics card; without one the pictures are only "
		"enlarged smoothly). Everything goes in your own Dead Man's Boots folder (%3). Nothing is installed apart from that, and it runs "
		"only while this window is open. Your own copies of the pictures (800x600, named like the originals, for example Shadow of Death.png) "
		"are used in place of the wiki's: press the \"My Own Copies\" button, or drop the files on this window.").arg(counts.first).arg(counts.second).arg(LegacyPicturesWorker::baseFolder()), this);
	plan->setWordWrap(true);
	layout->addWidget(plan);
	bar = new QProgressBar(this);
	bar->setRange(0, 1000);
	bar->setValue(0);
	bar->setTextVisible(true);
	bar->setFormat("%p%");
	bar->setMinimumHeight(26);
	layout->addWidget(bar);
	step = new QLabel(tr("Ready. Press the \"Start\" button."), this);
	step->setWordWrap(true);
	QFont stepFont = step->font();
	stepFont.setBold(true);
	step->setFont(stepFont);
	layout->addWidget(step);
	status = new QLabel(QString(), this);
	status->setWordWrap(true);
	status->setMinimumHeight(100); // room for the line of each own copy that was taken or refused
	layout->addWidget(status);
	auto * row = new QHBoxLayout();
	row->addStretch(1);
	own = new QPushButton(tr("My own copies..."), this);
	start = new QPushButton(tr("Start"), this);
	cancel = new QPushButton(tr("Cancel"), this);
	row->addWidget(own);
	row->addWidget(start);
	row->addWidget(cancel);
	layout->addLayout(row);
	setObjectName("legacyPicturesDialog");
	bar->setObjectName("legacyPicturesBar");
	status->setObjectName("legacyPicturesStatus");
	step->setObjectName("legacyPicturesStep");
	plan->setMinimumHeight(235);
	start->setObjectName("legacyPicturesStart");
	own->setObjectName("legacyPicturesOwn");
	own->setAutoDefault(false);
	start->setDefault(true); // Return starts the run, as before the own copies button was there
	setAcceptDrops(true);
	cancel->setObjectName("legacyPicturesCancel");

	connect(start, &QPushButton::clicked, this, &LegacyPicturesDialog::begin);
	connect(own, &QPushButton::clicked, this, [this]()
	{
		takeFiles(QFileDialog::getOpenFileNames(this, tr("Your own copies of the pictures"), QString(), tr("Pictures (*.png *.jpg *.jpeg *.bmp *.gif);;All files (*)")));
	});
	// a test hook: DMB_LEGACY_IMPORT is a list of picture files (separated by semicolons) taken as if chosen in the file dialog
	const QString hook = qEnvironmentVariable("DMB_LEGACY_IMPORT");
	if(!hook.isEmpty())
		QTimer::singleShot(0, this, [this, hook]() { takeFiles(hook.split(';', Qt::SkipEmptyParts)); });
	connect(cancel, &QPushButton::clicked, this, [this]()
	{
		if(worker && worker->isRunning())
		{
			worker->requestInterruption();
			status->setText(tr("Stopping..."));
		}
		else
			reject();
	});
}

LegacyPicturesDialog::~LegacyPicturesDialog()
{
	if(worker && worker->isRunning())
	{
		worker->requestInterruption();
		worker->wait(15000);
	}
}

void LegacyPicturesDialog::takeFiles(const QStringList & files)
{
	if(files.isEmpty() || (worker && worker->isRunning()))
		return;
	step->setText(tr("Your own copies"));
	QStringList lines = LegacyPicturesWorker::importOwnCopies(files);
	const int shown = 5;
	if(lines.size() > shown)
		lines = lines.mid(0, shown) << tr("... and %1 more.").arg(lines.size() - shown);
	status->setText(lines.join("\n"));
	snapshot("own-copies");
}

void LegacyPicturesDialog::dragEnterEvent(QDragEnterEvent * event)
{
	if(event->mimeData()->hasUrls())
		event->acceptProposedAction();
}

void LegacyPicturesDialog::dropEvent(QDropEvent * event)
{
	QStringList files;
	for(const QUrl & url : event->mimeData()->urls())
		if(url.isLocalFile())
			files << url.toLocalFile();
	takeFiles(files);
}

void LegacyPicturesDialog::snapshot(const QString & name)
{
	// a test hook: with DMB_LEGACY_SNAP set to a folder, the window is saved there when a stage begins and at the end (the test harness
	// cannot capture a dialog, so this is how its stages are looked at)
	const QString folder = qEnvironmentVariable("DMB_LEGACY_SNAP");
	if(folder.isEmpty())
		return;
	static QString last;
	if(name == last)
		return;
	last = name;
	QDir().mkpath(folder);
	grab().save(QString("%1/%2-%3.png").arg(folder).arg(QDateTime::currentDateTime().toString("hhmmss"), QString(name).replace(' ', '-')));
}

void LegacyPicturesDialog::begin()
{
	snapshot("plan");
	start->setEnabled(false);
	cancel->setText(tr("Stop"));
	worker = new LegacyPicturesWorker(this);
	connect(worker, &LegacyPicturesWorker::overall, this, [this](int permille, int stepNo, int steps, const QString & title, const QString & detail)
	{
		bar->setRange(0, 1000);
		bar->setValue(permille);
		step->setText(tr("Step %1 of %2: %3").arg(stepNo).arg(steps).arg(title));
		status->setText(detail);
		snapshot(QString("%1-%2").arg(title).arg(permille / 100));
	});
	connect(worker, &LegacyPicturesWorker::finishedWith, this, [this](bool ok, const QString & message)
	{
		cancel->setText(tr("Close"));
		start->setEnabled(!ok);
		if(ok)
		{
			bar->setRange(0, 1000);
			bar->setValue(1000);
			step->setText(tr("DONE. You can close this window."));
			status->setText(message);
		}
		else
		{
			step->setText(tr("STOPPED. Nothing is broken; what is done is kept."));
			status->setText(tr("%1\nPress Start to try again; it continues where it ended.").arg(message));
		}
		snapshot(ok ? "finished" : "stopped");
		emit picturesReady(ok);
	});
	worker->start();
}
