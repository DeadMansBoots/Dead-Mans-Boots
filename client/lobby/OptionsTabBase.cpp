/*
 * OptionsTabBase.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "OptionsTabBase.h"
#include "CSelectionBase.h"
#include "TurnOptionsTab.h"
#include "TimerString.h"
#include "CLobbyScreen.h"

#include "../widgets/ComboBox.h"
#include "../widgets/CTextInput.h"
#include "../widgets/Images.h"
#include "../widgets/Slider.h"
#include "../widgets/TextControls.h"
#include "../CServerHandler.h"
#include "../GameEngine.h"
#include "../GameInstance.h"

#include "../../lib/StartInfo.h"
#include "../../lib/texts/CGeneralTextHandler.h"
#include "../../lib/texts/Languages.h"
#include "../../lib/texts/MetaString.h"
#include "../../lib/CConfigHandler.h"
#include "../../lib/networkPacks/DmbRejoin.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/IGameSettings.h"

static std::string timeToString(int time)
{
	std::stringstream ss;
	ss << time / 1000 / 60 << ":" << std::setw(2) << std::setfill('0') << time / 1000 % 60;
	return ss.str();
};


std::vector<TurnTimerInfo> OptionsTabBase::getTimerPresets() const
{
	std::vector<TurnTimerInfo> result;

	for (auto const & tpreset : variables["timerPresets"].Vector())
	{
		TurnTimerInfo tinfo;
		tinfo.baseTimer = tpreset[0].Integer() * 1000;
		tinfo.turnTimer = tpreset[1].Integer() * 1000;
		tinfo.battleTimer = tpreset[2].Integer() * 1000;
		tinfo.unitTimer = tpreset[3].Integer() * 1000;
		tinfo.accumulatingTurnTimer = tpreset[4].Bool();
		tinfo.accumulatingUnitTimer = tpreset[5].Bool();
		result.push_back(tinfo);
	}
	return result;
}

std::vector<SimturnsInfo> OptionsTabBase::getSimturnsPresets() const
{
	std::vector<SimturnsInfo> result;

	for (auto const & tpreset : variables["simturnsPresets"].Vector())
	{
		SimturnsInfo tinfo;
		tinfo.optionalTurns = tpreset[0].Integer();
		tinfo.requiredTurns = tpreset[1].Integer();
		tinfo.allowHumanWithAI = tpreset[2].Bool();
		result.push_back(tinfo);
	}
	return result;
}

OptionsTabBase::OptionsTabBase(const JsonPath & configPath)
{
	recActions = 0;

	auto setTimerPresetCallback = [this](int index){
		GAME->server().setTurnTimerInfo(getTimerPresets().at(index));
	};

	auto setSimturnsPresetCallback = [this](int index){
		GAME->server().setSimturnsInfo(getSimturnsPresets().at(index));
	};

	addCallback("tabTurnOptions", [&](int)
	{
		auto lobby = (static_cast<CLobbyScreen *>(parent));
		lobby->toggleTab(lobby->tabTurnOptions);
	});

	addCallback("setTimerPreset", setTimerPresetCallback);
	addCallback("setSimturnPreset", setSimturnsPresetCallback);

	addCallback("setSimturnDurationMin", [&](int index){
		SimturnsInfo info = SEL->getStartInfo()->simturnsInfo;
		info.requiredTurns = index;
		info.optionalTurns = std::max(info.optionalTurns, index);
		GAME->server().setSimturnsInfo(info);
	});

	addCallback("setSimturnDurationMax", [&](int index){
		SimturnsInfo info = SEL->getStartInfo()->simturnsInfo;
		info.optionalTurns = index;
		info.requiredTurns = std::min(info.requiredTurns, index);
		GAME->server().setSimturnsInfo(info);
	});

	addCallback("setSimturnAI", [&](int index){
		SimturnsInfo info = SEL->getStartInfo()->simturnsInfo;
		info.allowHumanWithAI = index;
		GAME->server().setSimturnsInfo(info);
	});

	addCallback("setCheatAllowed", [&](int index){
		bool isMultiplayer = GAME->server().loadMode == ELoadMode::MULTI;
		Settings entry = persistentStorage.write["startExtraOptions"][isMultiplayer ? "multiPlayer" : "singlePlayer"][isMultiplayer ? "cheatsAllowed" : "cheatsNotAllowed"];
		entry->Bool() = isMultiplayer ? index : !index;
		ExtraOptionsInfo info = SEL->getStartInfo()->extraOptionsInfo;
		info.cheatsAllowed = index;
		GAME->server().setExtraOptionsInfo(info);
	});

	addCallback("setAllowJoin", [&](int index){
		Settings entry = settings.write["server"]["allowJoin"];
		entry->Bool() = index != 0;
		// DMB hot join control (K, November 2nd): the host lets players join and come back, kept as the settings server.allowJoin and server.allowRejoin and told to the server
		JoinPolicy policy;
		policy.allowJoin = index != 0;
		policy.allowRejoin = true; // DMB (K, November 4th, "Resync never fired"): the checkbox is for new players; a dropped player can always come back to their seat
		GAME->server().sendLobbyPack(policy);
	});

	// DMB (S632): "Dwellings Offer Upgrades", on by default; remembered as "dwellingsVanilla" (true when the host turned it off)
	addCallback("setDwellingsOfferUpgrades", [&](int index){
		bool isMultiplayer = GAME->server().loadMode == ELoadMode::MULTI;
		Settings entry = persistentStorage.write["startExtraOptions"][isMultiplayer ? "multiPlayer" : "singlePlayer"]["dwellingsVanilla"];
		entry->Bool() = !index;
		ExtraOptionsInfo info = SEL->getStartInfo()->extraOptionsInfo;
		info.dwellingsOfferUpgrades = index;
		GAME->server().setExtraOptionsInfo(info);
	});

	addCallback("setUnlimitedReplay", [&](int index){
		bool isMultiplayer = GAME->server().loadMode == ELoadMode::MULTI;
		Settings entry = persistentStorage.write["startExtraOptions"][isMultiplayer ? "multiPlayer" : "singlePlayer"]["unlimitedReplay"];
		entry->Bool() = index;
		ExtraOptionsInfo info = SEL->getStartInfo()->extraOptionsInfo;
		info.unlimitedReplay = index;
		GAME->server().setExtraOptionsInfo(info);
	});

	addCallback("setRecordGame", [&](int index){
		bool isMultiplayer = GAME->server().loadMode == ELoadMode::MULTI;
		Settings entry = persistentStorage.write["startExtraOptions"][isMultiplayer ? "multiPlayer" : "singlePlayer"]["recordGame"];
		entry->Bool() = index;
		ExtraOptionsInfo info = SEL->getStartInfo()->extraOptionsInfo;
		info.recordGame = index;
		GAME->server().setExtraOptionsInfo(info);
	});

	addCallback("setTurnTimerAccumulate", [&](int index){
		TurnTimerInfo info = SEL->getStartInfo()->turnTimerInfo;
		info.accumulatingTurnTimer = index;
		GAME->server().setTurnTimerInfo(info);
	});

	addCallback("setUnitTimerAccumulate", [&](int index){
		TurnTimerInfo info = SEL->getStartInfo()->turnTimerInfo;
		info.accumulatingUnitTimer = index;
		GAME->server().setTurnTimerInfo(info);
	});

	addCallback("parseAndSetTimer_base", [this](const std::string & str){
		TurnTimerInfo tinfo = SEL->getStartInfo()->turnTimerInfo;
		const auto seconds = TimerString::parse(str);
		if(seconds)
		{
			tinfo.baseTimer = *seconds * 1000;
			GAME->server().setTurnTimerInfo(tinfo);
		}
		if(auto ww = widget<CTextInput>("chessFieldBase"))
			ww->setText(timeToString(tinfo.baseTimer));
	});
	addCallback("parseAndSetTimer_turn", [this](const std::string & str){
		TurnTimerInfo tinfo = SEL->getStartInfo()->turnTimerInfo;
		const auto seconds = TimerString::parse(str);
		if(seconds)
		{
			tinfo.turnTimer = *seconds * 1000;
			GAME->server().setTurnTimerInfo(tinfo);
		}
		if(auto ww = widget<CTextInput>("chessFieldTurn"))
			ww->setText(timeToString(tinfo.turnTimer));
	});
	addCallback("parseAndSetTimer_battle", [this](const std::string & str){
		TurnTimerInfo tinfo = SEL->getStartInfo()->turnTimerInfo;
		const auto seconds = TimerString::parse(str);
		if(seconds)
		{
			tinfo.battleTimer = *seconds * 1000;
			GAME->server().setTurnTimerInfo(tinfo);
		}
		if(auto ww = widget<CTextInput>("chessFieldBattle"))
			ww->setText(timeToString(tinfo.battleTimer));
	});
	addCallback("parseAndSetTimer_unit", [this](const std::string & str){
		TurnTimerInfo tinfo = SEL->getStartInfo()->turnTimerInfo;
		const auto seconds = TimerString::parse(str);
		if(seconds)
		{
			tinfo.unitTimer = *seconds * 1000;
			GAME->server().setTurnTimerInfo(tinfo);
		}
		if(auto ww = widget<CTextInput>("chessFieldUnit"))
			ww->setText(timeToString(tinfo.unitTimer));
	});

	const JsonNode config(configPath);
	build(config);

	//set timers combo box callbacks
	if(auto w = widget<ComboBox>("timerModeSwitch"))
	{
		w->onConstructItems = [&](std::vector<const void *> & curItems){
			if(variables["timers"].isNull())
				return;

			for(auto & p : variables["timers"].Vector())
			{
				curItems.push_back(&p);
			}
		};

		w->onSetItem = [&](const void * item){
			if(item)
			{
				if(auto * tObj = reinterpret_cast<const JsonNode *>(item))
				{
					shownTimerMode = tObj;
					for(auto wname : (*tObj)["hideWidgets"].Vector())
					{
						if(auto w = widget<CIntObject>(wname.String()))
							w->setEnabled(false);
					}
					for(auto wname : (*tObj)["showWidgets"].Vector())
					{
						if(auto w = widget<CIntObject>(wname.String()))
							w->setEnabled(true);
					}
					if(timerModeSendsDefaults && (*tObj)["default"].isVector())
					{
						TurnTimerInfo tinfo;
						tinfo.baseTimer = (*tObj)["default"].Vector().at(0).Integer() * 1000;
						tinfo.turnTimer = (*tObj)["default"].Vector().at(1).Integer() * 1000;
						tinfo.battleTimer = (*tObj)["default"].Vector().at(2).Integer() * 1000;
						tinfo.unitTimer = (*tObj)["default"].Vector().at(3).Integer() * 1000;
						GAME->server().setTurnTimerInfo(tinfo);
					}
				}
				redraw();
			}
		};

		w->getItemText = [this](int idx, const void * item){
			if(item)
			{
				if(auto * tObj = reinterpret_cast<const JsonNode *>(item))
					return readText((*tObj)["text"]);
			}
			return std::string("");
		};

		timerModeSendsDefaults = false;
		w->setItem(0);
		timerModeSendsDefaults = true;
	}

	if(auto w = widget<ComboBox>("simturnsPresetSelector"))
	{
		w->onConstructItems = [this](std::vector<const void *> & curItems)
		{
			for (size_t i = 0; i < variables["simturnsPresets"].Vector().size(); ++i)
				curItems.push_back((void*)i);
		};

		w->onSetItem = [setSimturnsPresetCallback](const void * item){
			size_t itemIndex = (size_t)item;
			setSimturnsPresetCallback(itemIndex);
		};

		w->setEnabled(!ENGINE->isDemoData());
	}

	if(auto w = widget<ComboBox>("timerPresetSelector"))
	{
		w->onConstructItems = [this](std::vector<const void *> & curItems)
		{
			for (size_t i = 0; i < variables["timerPresets"].Vector().size(); ++i)
				curItems.push_back((void*)i);
		};

		w->onSetItem = [setTimerPresetCallback](const void * item){
			size_t itemIndex = (size_t)item;
			setTimerPresetCallback(itemIndex);
		};

		w->setEnabled(!ENGINE->isDemoData());
	}
}

void OptionsTabBase::acceptOptionPages(const std::string & id, const std::string & stockTitle)
{
	JsonNode pagesConfig;
	pagesConfig["title"].String() = "labelTitle";
	pagesConfig["stockTitle"].String() = stockTitle;
	pagesConfig["previous"]["image"].String() = "SCNRBLF";
	pagesConfig["previous"]["position"]["x"].Integer() = 66;
	pagesConfig["previous"]["position"]["y"].Integer() = 28;
	pagesConfig["next"]["image"].String() = "SCNRBRT";
	pagesConfig["next"]["position"]["x"].Integer() = 362;
	pagesConfig["next"]["position"]["y"].Integer() = 28;
	acceptTabPages(id, {"background", "labelTitle"}, pagesConfig);
}

void OptionsTabBase::recreate(bool campaign)
{
	auto const & generateSimturnsDurationText = [](int days) -> std::string
	{
		int daysPerWeek = LIBRARY->engineSettings()->getInteger(EGameSettings::GENERAL_DAYS_PER_WEEK);
		int daysPerMonth = LIBRARY->engineSettings()->getInteger(EGameSettings::GENERAL_WEEKS_PER_MONTH) * daysPerWeek;

		if (days == 0)
			return LIBRARY->generaltexth->translate("core.genrltxt.523");

		if (days >= 1000000) // Not "unlimited" but close enough
			return LIBRARY->generaltexth->translate("core.turndur.10");

		bool canUseMonth = days % daysPerMonth == 0 && days >= daysPerMonth*2;
		bool canUseWeek = days % daysPerWeek == 0 && days >= daysPerWeek*2;

		int value = days;
		std::string text = "vcmi.optionsTab.simturns.days";

		if (canUseWeek && !canUseMonth)
		{
			value = days / daysPerWeek;
			text = "vcmi.optionsTab.simturns.weeks";
		}

		if (canUseMonth)
		{
			value = days / daysPerMonth;
			text = "vcmi.optionsTab.simturns.months";
		}

		MetaString message;
		message.appendTextID(Languages::getPluralFormTextID( Languages::getPreferredLanguage(), value, text));
		message.replaceNumber(value);
		return message.toString(&GAME->translator());
	};

	//Simultaneous turns
	if(auto turnSlider = widget<CSlider>("simturnsDurationMin"))
		turnSlider->setValue(SEL->getStartInfo()->simturnsInfo.requiredTurns, false);

	if(auto turnSlider = widget<CSlider>("simturnsDurationMax"))
		turnSlider->setValue(SEL->getStartInfo()->simturnsInfo.optionalTurns, false);

	if(auto w = widget<CLabel>("labelSimturnsDurationValueMin"))
		w->setText(generateSimturnsDurationText(SEL->getStartInfo()->simturnsInfo.requiredTurns));

	if(auto w = widget<CLabel>("labelSimturnsDurationValueMax"))
		w->setText(generateSimturnsDurationText(SEL->getStartInfo()->simturnsInfo.optionalTurns));

	if(auto buttonSimturnsAI = widget<CToggleButton>("buttonSimturnsAI"))
		buttonSimturnsAI->setSelectedSilent(SEL->getStartInfo()->simturnsInfo.allowHumanWithAI);

	if(auto buttonTurnTimerAccumulate = widget<CToggleButton>("buttonTurnTimerAccumulate"))
		buttonTurnTimerAccumulate->setSelectedSilent(SEL->getStartInfo()->turnTimerInfo.accumulatingTurnTimer);

	if(auto chessFieldTurnLabel = widget<CLabel>("chessFieldTurnLabel"))
	{
		if (SEL->getStartInfo()->turnTimerInfo.accumulatingTurnTimer)
			chessFieldTurnLabel->setText(LIBRARY->generaltexth->translate("vcmi.optionsTab.chessFieldTurnAccumulate.help"));
		else
			chessFieldTurnLabel->setText(LIBRARY->generaltexth->translate("vcmi.optionsTab.chessFieldTurnDiscard.help"));
	}

	if(auto chessFieldUnitLabel = widget<CLabel>("chessFieldUnitLabel"))
	{
		if (SEL->getStartInfo()->turnTimerInfo.accumulatingUnitTimer)
			chessFieldUnitLabel->setText(LIBRARY->generaltexth->translate("vcmi.optionsTab.chessFieldUnitAccumulate.help"));
		else
			chessFieldUnitLabel->setText(LIBRARY->generaltexth->translate("vcmi.optionsTab.chessFieldUnitDiscard.help"));
	}

	if(auto buttonUnitTimerAccumulate = widget<CToggleButton>("buttonUnitTimerAccumulate"))
		buttonUnitTimerAccumulate->setSelectedSilent(SEL->getStartInfo()->turnTimerInfo.accumulatingUnitTimer);

	const auto & turnTimerRemote = SEL->getStartInfo()->turnTimerInfo;

	//classic timer
	if(auto turnSlider = widget<CSlider>("sliderTurnDuration"))
	{
		if(!variables["timerPresets"].isNull() && !turnTimerRemote.battleTimer && !turnTimerRemote.unitTimer && !turnTimerRemote.baseTimer)
		{
			for(int idx = 0; idx < variables["timerPresets"].Vector().size(); ++idx)
			{
				auto & tpreset = variables["timerPresets"].Vector()[idx];
				if(tpreset.Vector().at(1).Integer() == turnTimerRemote.turnTimer / 1000)
				{
					turnSlider->scrollTo(idx, false);
					if(auto w = widget<CLabel>("labelTurnDurationValue"))
						w->setText(GAME->translator().translate("core.turndur", idx));
				}
			}
		}
	}

	if(auto ww = widget<CTextInput>("chessFieldBase"))
		ww->setText(timeToString(turnTimerRemote.baseTimer));
	if(auto ww = widget<CTextInput>("chessFieldTurn"))
		ww->setText(timeToString(turnTimerRemote.turnTimer));
	if(auto ww = widget<CTextInput>("chessFieldBattle"))
		ww->setText(timeToString(turnTimerRemote.battleTimer));
	if(auto ww = widget<CTextInput>("chessFieldUnit"))
		ww->setText(timeToString(turnTimerRemote.unitTimer));

	if(auto w = widget<ComboBox>("timerModeSwitch"))
	{
		// DMB: the combo follows the server's timers, sending nothing. Chess values the classic mode cannot show switch it to the chess mode
		// (a mode of a mod's own, past the second, can show them and is kept). A guest whose combo shows a chess mode while the server's
		// timers have no chess values, after the host picked the classic mode, goes back to the classic one; the host is left alone there,
		// as its own fields read 0:00 while it types
		const auto & timerModes = std::as_const(variables)["timers"].Vector();
		const bool chessValues = turnTimerRemote.battleTimer || turnTimerRemote.unitTimer || turnTimerRemote.baseTimer;
		const JsonNode * classic = timerModes.empty() ? nullptr : &timerModes[0];
		int target = -1;
		if(chessValues && timerModes.size() > 1 && (shownTimerMode == nullptr || shownTimerMode == classic))
			target = 1;
		else if(!chessValues && classic && GAME->server().isGuest() && shownTimerMode != nullptr && shownTimerMode != classic)
			target = 0;
		if(target >= 0)
		{
			timerModeSendsDefaults = false;
			w->setItem(target);
			timerModeSendsDefaults = true;
		}
	}

	if(auto buttonCheatAllowed = widget<CToggleButton>("buttonCheatAllowed"))
	{
		buttonCheatAllowed->setSelectedSilent(SEL->getStartInfo()->extraOptionsInfo.cheatsAllowed);
		buttonCheatAllowed->block(GAME->server().isGuest());
	}

	if(auto buttonAllowJoin = widget<CToggleButton>("buttonAllowJoin"))
	{
		buttonAllowJoin->setSelectedSilent(settings["server"]["allowJoin"].Bool());
		buttonAllowJoin->block(GAME->server().isGuest());
	}

	if(auto buttonDwellings = widget<CToggleButton>("buttonDwellingsOfferUpgrades"))
	{
		buttonDwellings->setSelectedSilent(SEL->getStartInfo()->extraOptionsInfo.dwellingsOfferUpgrades);
		buttonDwellings->block(GAME->server().isGuest());
	}

	if(auto buttonUnlimitedReplay = widget<CToggleButton>("buttonUnlimitedReplay"))
	{
		buttonUnlimitedReplay->setSelectedSilent(SEL->getStartInfo()->extraOptionsInfo.unlimitedReplay);
		buttonUnlimitedReplay->block(GAME->server().isGuest());
	}

	if(auto buttonRecordGame = widget<CToggleButton>("buttonRecordGame"))
	{
		// flipping this for a savegame would discard or falsely extend its existing recording
		const bool gameAlreadyStarted = SEL->getStartInfo()->mode == EStartMode::LOAD_GAME;

		buttonRecordGame->setSelectedSilent(SEL->getStartInfo()->extraOptionsInfo.recordGame);
		buttonRecordGame->block(GAME->server().isGuest() || gameAlreadyStarted);
	}

	if(auto buttonTurnOptions = widget<CButton>("buttonTurnOptions"))
	{
		buttonTurnOptions->block(GAME->server().isGuest() || campaign);
		buttonTurnOptions->setEnabled(!ENGINE->isDemoData());
	}

	if(SEL->screenType == ESelectionScreen::scenarioInfo)
	{
		if(auto timerPresetSelector = widget<CIntObject>("timerPresetSelector"))
			timerPresetSelector->setEnabled(false);

		if(auto simturnsPresetSelector = widget<CIntObject>("simturnsPresetSelector"))
			simturnsPresetSelector->setEnabled(false);

		if(auto buttonTurnOptions = widget<CIntObject>("buttonTurnOptions"))
			buttonTurnOptions->setEnabled(false);
	}

	if(auto textureCampaignOverdraw = widget<CFilledTexture>("textureCampaignOverdraw"))
		textureCampaignOverdraw->setEnabled(campaign);
}
