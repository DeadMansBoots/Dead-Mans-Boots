/*
 * CreaturePurchaseCard.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "CreaturePurchaseCard.h"

#include "CHeroWindow.h"
#include "QuickRecruitmentWindow.h"
#include "CCreatureWindow.h"

#include "../GameEngine.h"
#include "../GameInstance.h"
#include "../gui/Shortcut.h"
#include "../gui/TextAlignment.h"
#include "../gui/WindowHandler.h"
#include "../widgets/Buttons.h"
#include "../widgets/Slider.h"
#include "../widgets/CAmountInput.h"
#include "InfoWindows.h"
#include "../widgets/TextControls.h"
#include "../widgets/CreatureCostBox.h"

#include "../../lib/CCreatureHandler.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/texts/CGeneralTextHandler.h"
#include "../../lib/texts/MetaString.h"

void CreaturePurchaseCard::initButtons()
{
	initMaxButton();
	initMinButton();
	initCreatureSwitcherButton();
}

void CreaturePurchaseCard::initMaxButton()
{
	maxButton = std::make_shared<CButton>(Point(pos.x + 54, pos.y + 180), AnimationPath::builtin("IVIEWCR.DEF"), LIBRARY->generaltexth->zelp[553], std::bind(&CSlider::scrollToMax,slider), EShortcut::RECRUITMENT_MAX);
	maxButton->setBorderColor(Colors::METALLIC_GOLD);
}

void CreaturePurchaseCard::initMinButton()
{
	minButton = std::make_shared<CButton>(Point(pos.x, pos.y + 180), AnimationPath::builtin("SPRITES/QuickRecruitmentMinButton"), CButton::tooltip(LIBRARY->generaltexth->translate("vcmi.quickRecruitment.minimum")), std::bind(&CSlider::scrollToMin,slider), EShortcut::RECRUITMENT_MIN);
	minButton->setBorderColor(Colors::METALLIC_GOLD);
}

void CreaturePurchaseCard::initCreatureSwitcherButton()
{
	creatureSwitcher = std::make_shared<CButton>(Point(pos.x + 18, pos.y - 37), AnimationPath::builtin("iDv6432.def"), CButton::tooltip(getCreatureSwitcherHoverText()), [this](){ switchCreatureLevel(); }, EShortcut::RECRUITMENT_SWITCH_LEVEL);
	creatureSwitcher->setBorderColor(Colors::METALLIC_GOLD);
}

std::string CreaturePurchaseCard::getCreatureSwitcherHoverText() const
{
	auto currentIndex = vstd::find_pos(upgradesID, creatureOnTheCard->getId());
	const CreatureID nextCreatureId = vstd::circularAt(upgradesID, currentIndex + 1);
	MetaString result = MetaString::createFromTextID("vcmi.quickRecruitment.switchCreature.hover");
	result.replaceNamePlural(nextCreatureId);
	return result.toString(&GAME->translator());
}

void CreaturePurchaseCard::updateCreatureSwitcherHoverText()
{
	const std::string hoverText = getCreatureSwitcherHoverText();
	creatureSwitcher->addHoverText(EButtonState::NORMAL, hoverText);
	creatureSwitcher->addHoverText(EButtonState::PRESSED, hoverText);
	creatureSwitcher->addHoverText(EButtonState::HIGHLIGHTED, hoverText);

	if(creatureSwitcher->pos.isInside(ENGINE->getCursorPosition()))
		ENGINE->statusbar()->write(hoverText);
}

void CreaturePurchaseCard::switchCreatureLevel()
{
	OBJECT_CONSTRUCTION;
	auto index = vstd::find_pos(upgradesID, creatureOnTheCard->getId());
	auto nextCreatureId = vstd::circularAt(upgradesID, ++index);
	creatureOnTheCard = nextCreatureId.toCreature();
	picture = std::make_shared<CCreaturePic>(picture->pos.x - pos.x, picture->pos.y - pos.y, creatureOnTheCard);
	creatureClickArea = std::make_shared<CCreatureClickArea>(Point(picture->pos.x - pos.x, picture->pos.y - pos.y), picture, creatureOnTheCard);
	updateCreatureSwitcherHoverText();
	owner->updateAllSliders();
	cost->set(creatureOnTheCard->getFullRecruitCost() * slider->getValue());
	ENGINE->windows().totalRedraw();
}

void CreaturePurchaseCard::initAmountInfo()
{
	availableAmount = std::make_shared<CLabel>(pos.x + 25, pos.y + 146, FONT_SMALL, ETextAlignment::CENTER, Colors::YELLOW);
	updateAmountInfo(0);
}

void CreaturePurchaseCard::updateAmountInfo(int value)
{
	availableAmount->setText(std::to_string(maxAmount-value));
	if(purchaseAmount)
		purchaseAmount->sliderMoved(value);
	if(costGold)
		costGold->sliderMoved(value);
}

void CreaturePurchaseCard::initSlider()
{
	slider = std::make_shared<CSlider>(Point(pos.x + 2, pos.y + 157), 98, std::bind(&CreaturePurchaseCard::sliderMoved, this, _1), 0, maxAmount, 0, Orientation::HORIZONTAL);
	// DMB (S016): where the bought number was shown, it is typed too: a number of creatures, or gold ending in g, rounded down to whole
	// creatures and clamped to this card's slider, whose range the window keeps at what the gold left over the other cards pays for
	purchaseAmount = std::make_shared<CAmountInput>(Rect(pos.x + 52, pos.y + 137, 48, 18), FONT_SMALL, slider,
		[this](int64_t value, bool gold) -> int
		{
			int64_t each = creatureOnTheCard->getFullRecruitCost()[EGameResID::GOLD];
			int64_t count = gold ? (each > 0 ? value / each : std::numeric_limits<int>::max()) : value;
			return static_cast<int>(std::min<int64_t>(count, std::numeric_limits<int>::max()));
		},
		[](int position) -> int64_t { return position; }, true);
	purchaseAmount->setPopupCallback([](){ CRClickPopup::createAndPush(LIBRARY->generaltexth->translate("vcmi.recruitWindow.typedAmount")); });
}

void CreaturePurchaseCard::initCostBox()
{
	cost = std::make_shared<CreatureCostBox>(Rect(pos.x + 1, pos.y + 232, 100, 55), "");
	cost->createItems(creatureOnTheCard->getFullRecruitCost());
	// DMB (S016, Reviewer 11:20): the cost's gold is typed too, gold in and whole creatures out, clamped to this card's slider
	if(const auto centre = cost->labelCentre(EGameResID::GOLD))
	{
		cost->setBlank(EGameResID::GOLD, true);
		costGold = std::make_shared<CAmountInput>(Rect(*centre - parent->pos.topLeft() - Point(22, 9), Point(44, 18)), FONT_SMALL, slider,
			[this](int64_t value, bool) -> int
			{
				const int64_t each = creatureOnTheCard->getFullRecruitCost()[EGameResID::GOLD];
				return each > 0 ? static_cast<int>(std::min<int64_t>(value / each, std::numeric_limits<int>::max())) : 0;
			},
			[this](int position) -> int64_t { return static_cast<int64_t>(position) * creatureOnTheCard->getFullRecruitCost()[EGameResID::GOLD]; }, false);
		costGold->setPopupCallback([](){ CRClickPopup::createAndPush(LIBRARY->generaltexth->translate("vcmi.recruitWindow.typedAmount")); });
	}
}

void CreaturePurchaseCard::sliderMoved(int to)
{
	updateAmountInfo(to);
	cost->set(creatureOnTheCard->getFullRecruitCost() * to);
	owner->updateAllSliders();
}

CreaturePurchaseCard::CreaturePurchaseCard(const std::vector<CreatureID> & creaturesID, Point position, int creaturesMaxAmount, QuickRecruitmentWindow * parents)
	: upgradesID(creaturesID),
	owner(parents),
	maxAmount(creaturesMaxAmount)
{
	creatureOnTheCard = upgradesID.back().toCreature();
	moveTo(Point(position.x, position.y));
	initView();
}

void CreaturePurchaseCard::initView()
{
	picture = std::make_shared<CCreaturePic>(pos.x + 1, pos.y + 1, creatureOnTheCard);
	creatureClickArea = std::make_shared<CCreatureClickArea>(Point(pos.x + 1, pos.y + 1), picture, creatureOnTheCard);

	initAmountInfo();
	initSlider();
	initButtons(); // order important! buttons need slider!
	initCostBox();
}

CreaturePurchaseCard::CCreatureClickArea::CCreatureClickArea(const Point & position, const std::shared_ptr<CCreaturePic> creaturePic, const CCreature * creatureOnTheCard)
	: CIntObject(SHOW_POPUP | HOVER),
	creatureOnTheCard(creatureOnTheCard)
{
	pos.x += position.x;
	pos.y += position.y;
	pos.w = creaturePic->pos.w;
	pos.h = creaturePic->pos.h;
}

void CreaturePurchaseCard::CCreatureClickArea::hover(bool on)
{
	const std::string creatureName = creatureOnTheCard->getNamePluralTranslated();
	if(on)
		ENGINE->statusbar()->write(creatureName);
	else
		ENGINE->statusbar()->clearIfMatching(creatureName);
}

void CreaturePurchaseCard::CCreatureClickArea::showPopupWindow(const Point & cursorPosition)
{
	ENGINE->windows().createAndPushWindow<CStackWindow>(creatureOnTheCard, true);
}
