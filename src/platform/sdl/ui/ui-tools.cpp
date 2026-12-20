/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "ui-state.h"

#include <mgba/core/cheats.h>
#include <mgba/core/core.h>
#include <mgba/core/log.h>
#include <mgba/core/version.h>
#include <mgba-util/configuration.h>
#include <mgba-util/crc32.h>
#include <mgba-util/string.h>
#include <mgba-util/vfs.h>

#ifdef M_CORE_GBA
#include <mgba/internal/gba/cheats.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/overrides.h>
#endif
#ifdef M_CORE_GB
#include <mgba/internal/gb/cheats.h>
#include <mgba/internal/gb/gb.h>
#include <mgba/internal/gb/overrides.h>
#endif

#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <vector>

namespace rbgba {
namespace ui {

static const char* logLevelName(enum mLogLevel level) {
	switch (level) {
	case mLOG_FATAL: return "FATAL";
	case mLOG_ERROR: return "ERROR";
	case mLOG_WARN: return "WARN";
	case mLOG_INFO: return "INFO";
	case mLOG_DEBUG: return "DEBUG";
	case mLOG_STUB: return "STUB";
	case mLOG_GAME_ERROR: return "GAME";
	default: return "LOG";
	}
}

static bool containsCaseInsensitive(const std::string& haystack, const char* needle) {
	if (!needle || !needle[0]) {
		return true;
	}
	size_t needleLen = strlen(needle);
	if (haystack.size() < needleLen) {
		return false;
	}
	for (size_t i = 0; i <= haystack.size() - needleLen; ++i) {
		bool match = true;
		for (size_t j = 0; j < needleLen; ++j) {
			if (tolower((unsigned char) haystack[i + j]) != tolower((unsigned char) needle[j])) {
				match = false;
				break;
			}
		}
		if (match) {
			return true;
		}
	}
	return false;
}

static void uiLogCallback(struct mLogger* logger, int category, enum mLogLevel level, const char* format, va_list args) {
	if (!logger) {
		return;
	}
	UiLogger* ui = (UiLogger*) logger;

	if (ui->lockInit) {
		MutexLock(&ui->lock);
	}
	if (ui->filterInit && !mLogFilterTest(&ui->filter, category, level)) {
		if (ui->lockInit) {
			MutexUnlock(&ui->lock);
		}
		return;
	}

	char msgBuf[1024];
	vsnprintf(msgBuf, sizeof(msgBuf), format, args);
	msgBuf[sizeof(msgBuf) - 1] = '\0';

	const char* catName = mLogCategoryName(category);
	if (!catName) {
		catName = "Core";
	}

	if (ui->entries.size() >= ui->maxEntries) {
		ui->entries.pop_front();
	}
	LogEntry entry;
	entry.category = category;
	entry.level = level;
	entry.categoryName = catName;
	entry.message = msgBuf;
	ui->entries.push_back(entry);

	if (ui->logToStdout) {
		printf("[%s] %s: %s\n", logLevelName(level), catName, msgBuf);
	}
	if (ui->logFile) {
		char line[1152];
		int n = snprintf(line, sizeof(line), "[%s] %s: %s\n", logLevelName(level), catName, msgBuf);
		if (n > 0) {
			ui->logFile->write(ui->logFile, line, (size_t) std::min(n, (int) sizeof(line) - 1));
		}
	}
	if (ui->lockInit) {
		MutexUnlock(&ui->lock);
	}
}

void initUiLogger(AppRuntime& app) {
	UiLogger& l = app.uiLogger;
	if (!l.lockInit) {
		MutexInit(&l.lock);
		l.lockInit = true;
	}
	MutexLock(&l.lock);
	mLogFilterInit(&l.filter);
	l.filterInit = true;
	bool hasSavedLogLevel = app.coreConfigInit &&
	    (ConfigurationGetValue(&app.coreConfig.configTable, app.coreConfig.port, "logLevel") != nullptr ||
	     ConfigurationGetValue(&app.coreConfig.configTable, nullptr, "logLevel") != nullptr);
	if (app.coreConfigInit) {
		mLogFilterLoad(&l.filter, &app.coreConfig);
	}
	if (!hasSavedLogLevel) {
		l.filter.defaultLevels = mLOG_WARN | mLOG_ERROR | mLOG_FATAL;
		mLogFilterSet(&l.filter, "gba.bios", mLOG_STUB | mLOG_FATAL);
		mLogFilterSet(&l.filter, "core.status", mLOG_ALL & ~mLOG_DEBUG);
	}
	l.d.log = uiLogCallback;
	// Leave d.filter null so mLog() always routes into uiLogCallback where filter is checked under ui->lock.
	l.d.filter = nullptr;
	MutexUnlock(&l.lock);
	applyLoggerConfig(app);
	mLogSetDefaultLogger(&l.d);
}

void deinitUiLogger(AppRuntime& app) {
	UiLogger& l = app.uiLogger;
	if (mLogGetContext() == &l.d) {
		mLogSetDefaultLogger(nullptr);
	}
	if (l.lockInit) {
		MutexLock(&l.lock);
	}
	if (l.logFile) {
		l.logFile->close(l.logFile);
		l.logFile = nullptr;
	}
	if (l.filterInit) {
		mLogFilterDeinit(&l.filter);
		l.filterInit = false;
	}
	l.d.filter = nullptr;
	if (l.lockInit) {
		MutexUnlock(&l.lock);
		MutexDeinit(&l.lock);
		l.lockInit = false;
	}
}

void applyLoggerConfig(AppRuntime& app) {
	UiLogger& l = app.uiLogger;
	if (l.lockInit) {
		MutexLock(&l.lock);
	}
	if (app.coreConfigInit && l.filterInit &&
	    (ConfigurationGetValue(&app.coreConfig.configTable, app.coreConfig.port, "logLevel") != nullptr ||
	     ConfigurationGetValue(&app.coreConfig.configTable, nullptr, "logLevel") != nullptr)) {
		mLogFilterLoad(&l.filter, &app.coreConfig);
	}
	l.logToStdout = app.settings.logToStdout;
	if (l.logFile) {
		l.logFile->close(l.logFile);
		l.logFile = nullptr;
	}
	if (app.settings.logToFile && !app.settings.logFile.empty()) {
		l.logFile = VFileOpen(app.settings.logFile.c_str(), O_WRONLY | O_CREAT | O_APPEND);
	}
	if (l.lockInit) {
		MutexUnlock(&l.lock);
	}
}

void clearUiLogEntries(AppRuntime& app) {
	UiLogger& l = app.uiLogger;
	if (l.lockInit) {
		MutexLock(&l.lock);
	}
	l.entries.clear();
	if (l.lockInit) {
		MutexUnlock(&l.lock);
	}
}

bool saveUiLogToFile(AppRuntime& app, const std::string& path) {
	if (path.empty()) {
		return false;
	}
	std::vector<LogEntry> copy;
	if (app.uiLogger.lockInit) {
		MutexLock(&app.uiLogger.lock);
	}
	copy.assign(app.uiLogger.entries.begin(), app.uiLogger.entries.end());
	if (app.uiLogger.lockInit) {
		MutexUnlock(&app.uiLogger.lock);
	}

	struct VFile* vf = VFileOpen(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
	if (!vf) {
		if (app.state == SESSION_RUNNING) {
			showOsdToast(app, "Failed to save log: " + basenameOf(path), true);
		} else {
			setErrorBanner(app, "Failed to save log: " + path);
		}
		return false;
	}
	for (size_t i = 0; i < copy.size(); ++i) {
		std::string line = std::string("[") + logLevelName(copy[i].level) + "] " + copy[i].categoryName + ": " + copy[i].message + "\n";
		vf->write(vf, line.data(), line.size());
	}
	vf->close(vf);

	if (app.state == SESSION_RUNNING) {
		showOsdToast(app, "Saved log: " + basenameOf(path));
	} else {
		setInfoBanner(app, "Saved log: " + basenameOf(path));
	}
	return true;
}

int addCheatLinesToSet(struct mCheatDevice* device, struct mCheatSet* set, const std::string& text, int codeType, int* outFailed) {
	if (!device || !set) {
		if (outFailed) {
			*outFailed = 0;
		}
		return 0;
	}
	std::vector<std::string> tokens;
	size_t i = 0;
	while (i < text.size()) {
		while (i < text.size() && isspace((unsigned char) text[i])) {
			++i;
		}
		size_t start = i;
		while (i < text.size() && !isspace((unsigned char) text[i])) {
			++i;
		}
		if (i > start) {
			tokens.push_back(text.substr(start, i - start));
		}
	}

	int added = 0;
	int failed = 0;
	std::string buffer;
	for (size_t t = 0; t < tokens.size(); ++t) {
		const std::string& tok = tokens[t];
		if (!buffer.empty()) {
			std::string pair = buffer + " " + tok;
			if (mCheatAddLine(set, pair.c_str(), codeType)) {
				++added;
				buffer.clear();
			} else if (mCheatAddLine(set, tok.c_str(), codeType)) {
				++added;
				++failed;
				buffer.clear();
			} else {
				buffer = tok;
				++failed;
			}
		} else if (mCheatAddLine(set, tok.c_str(), codeType)) {
			++added;
		} else {
			buffer = tok;
		}
	}
	if (!buffer.empty()) {
		++failed;
	}
	if (set->refresh) {
		set->refresh(set, device);
	}
	if (outFailed) {
		*outFailed = failed;
	}
	return added;
}

bool loadCheatsFromFile(AppRuntime& app, const std::string& path) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl || path.empty()) {
		return false;
	}
	struct mCheatDevice* dev = app.core->cheatDevice(app.core);
	if (!dev) {
		return false;
	}
	struct VFile* vf = VFileOpen(path.c_str(), O_RDONLY);
	if (!vf) {
		showOsdToast(app, "Failed to open cheats file: " + basenameOf(path), true);
		return false;
	}
	mCoreThreadInterrupt(&app.thread);
	bool ok = mCheatParseFile(dev, vf);
	if (!ok) {
		vf->seek(vf, 0, SEEK_SET);
		ok = mCheatParseLibretroFile(dev, vf);
	}
	if (!ok) {
		vf->seek(vf, 0, SEEK_SET);
		ok = mCheatParseEZFChtFile(dev, vf);
	}
	vf->close(vf);
	if (ok) {
		mCoreThreadRunAheadMarkDirty(&app.thread);
		mCheatAutosave(dev);
		app.selectedCheatSet = -1;
		app.cheatRenameBuf[0] = '\0';
	}
	mCoreThreadContinue(&app.thread);

	showOsdToast(app, ok ? ("Loaded cheats: " + basenameOf(path)) : ("Failed to parse cheats: " + basenameOf(path)), !ok);
	return ok;
}

bool saveCheatsToFile(AppRuntime& app, const std::string& path) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl || path.empty()) {
		return false;
	}
	struct mCheatDevice* dev = app.core->cheatDevice(app.core);
	if (!dev) {
		return false;
	}
	struct VFile* vf = VFileOpen(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
	if (!vf) {
		showOsdToast(app, "Failed to create cheats file: " + basenameOf(path), true);
		return false;
	}
	mCoreThreadInterrupt(&app.thread);
	bool ok = mCheatSaveFile(dev, vf);
	vf->close(vf);
	mCoreThreadContinue(&app.thread);

	showOsdToast(app, ok ? ("Saved cheats: " + basenameOf(path)) : ("Failed to save cheats: " + basenameOf(path)), !ok);
	return ok;
}

void setGamesharkButton(AppRuntime& app, bool down) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl) {
		app.gamesharkButtonHeld = false;
		return;
	}
	if (app.gamesharkButtonHeld == down) {
		return;
	}
	struct mCheatDevice* dev = app.core->cheatDevice(app.core);
	if (!dev) {
		app.gamesharkButtonHeld = false;
		return;
	}
	app.gamesharkButtonHeld = down;
	mCoreThreadInterrupt(&app.thread);
	mCheatPressButton(dev, down);
	mCoreThreadRunAheadMarkDirty(&app.thread);
	mCoreThreadContinue(&app.thread);
}

void renderCheatsWindow(AppRuntime& app) {
	if (!app.showCheatsWindow) {
		return;
	}
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl) {
		app.showCheatsWindow = false;
		if (app.gamesharkWidgetHeld) {
			app.gamesharkWidgetHeld = false;
			setGamesharkButton(app, false);
		}
		return;
	}
	struct mCheatDevice* dev = app.core->cheatDevice(app.core);
	if (!dev) {
		app.showCheatsWindow = false;
		return;
	}

	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowSize(ImVec2(std::min(700.0f, vp->WorkSize.x * 0.92f), std::min(520.0f, vp->WorkSize.y * 0.88f)), ImGuiCond_Appearing);
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	if (ImGui::Begin("Cheats Manager", &app.showCheatsWindow, ImGuiWindowFlags_NoCollapse)) {
		if (ImGui::Button("Load File...")) {
			std::string dir = app.settings.cheatsPath.empty() ? app.settings.lastRomDir : app.settings.cheatsPath;
			requestOpenFile(app, DIALOG_CHEATS, dir, "Load Cheats File",
			                [](AppRuntime& a, const std::string& picked) {
				                loadCheatsFromFile(a, picked);
			                });
		}
		ImGui::SameLine();
		if (ImGui::Button("Save File...")) {
			std::string dir = app.settings.cheatsPath.empty() ? app.settings.lastRomDir : app.settings.cheatsPath;
			std::string defName = app.activeRomName.empty() ? "cheats.cheats" : (app.activeRomName + ".cheats");
			requestSaveFile(app, DIALOG_CHEATS, dir, defName, "Save Cheats File",
			                [](AppRuntime& a, const std::string& picked) {
				                saveCheatsToFile(a, picked);
			                });
		}
		ImGui::SameLine();
		ImGui::Button("Hold GameShark Button");
		bool btnActive = ImGui::IsItemActive();
		if (btnActive != app.gamesharkWidgetHeld) {
			app.gamesharkWidgetHeld = btnActive;
			setGamesharkButton(app, btnActive);
		}

		ImGui::Separator();

		size_t numSets = mCheatSetsSize(&dev->cheats);
		if (app.selectedCheatSet >= (int) numSets) {
			app.selectedCheatSet = (int) numSets - 1;
		}
		if (app.selectedCheatSet < 0 && numSets > 0) {
			app.selectedCheatSet = 0;
			struct mCheatSet* firstSet = *mCheatSetsGetPointer(&dev->cheats, 0);
			snprintf(app.cheatRenameBuf, sizeof(app.cheatRenameBuf), "%s", (firstSet && firstSet->name) ? firstSet->name : "");
		}

		float leftW = std::max(220.0f, ImGui::GetContentRegionAvail().x * 0.44f);
		ImGui::BeginChild("CheatSetsPane", ImVec2(leftW, -1.0f), ImGuiChildFlags_Border);
		ImGui::TextUnformatted("Cheat Sets");
		ImGui::SameLine();
		if (ImGui::SmallButton("+ Add Set")) {
			mCoreThreadInterrupt(&app.thread);
			struct mCheatSet* newSet = dev->createSet(dev, app.cheatSetNameBuf[0] ? app.cheatSetNameBuf : nullptr);
			if (newSet) {
				if (numSets > 0 && newSet->copyProperties) {
					newSet->copyProperties(newSet, *mCheatSetsGetPointer(&dev->cheats, numSets - 1));
				}
				mCheatAddSet(dev, newSet);
				mCoreThreadRunAheadMarkDirty(&app.thread);
				mCheatAutosave(dev);
				app.selectedCheatSet = (int) mCheatSetsSize(&dev->cheats) - 1;
				snprintf(app.cheatRenameBuf, sizeof(app.cheatRenameBuf), "%s", newSet->name ? newSet->name : "");
			}
			mCoreThreadContinue(&app.thread);
			app.cheatSetNameBuf[0] = '\0';
			numSets = mCheatSetsSize(&dev->cheats);
		}
		ImGui::SameLine();
		if (ImGui::SmallButton("Remove") && app.selectedCheatSet >= 0 && (size_t) app.selectedCheatSet < numSets) {
			mCoreThreadInterrupt(&app.thread);
			struct mCheatSet* rm = *mCheatSetsGetPointer(&dev->cheats, (size_t) app.selectedCheatSet);
			rm->enabled = false;
			mCheatRefresh(dev, rm);
			mCheatRemoveSet(dev, rm);
			mCheatSetDeinit(rm);
			mCoreThreadRunAheadMarkDirty(&app.thread);
			mCheatAutosave(dev);
			mCoreThreadContinue(&app.thread);
			numSets = mCheatSetsSize(&dev->cheats);
			if (app.selectedCheatSet >= (int) numSets) {
				app.selectedCheatSet = (int) numSets - 1;
			}
			if (app.selectedCheatSet >= 0) {
				struct mCheatSet* cur = *mCheatSetsGetPointer(&dev->cheats, (size_t) app.selectedCheatSet);
				snprintf(app.cheatRenameBuf, sizeof(app.cheatRenameBuf), "%s", (cur && cur->name) ? cur->name : "");
			} else {
				app.cheatRenameBuf[0] = '\0';
			}
		}

		ImGui::SetNextItemWidth(-1.0f);
		ImGui::InputTextWithHint("##newSetName", "New set name (optional)...", app.cheatSetNameBuf, sizeof(app.cheatSetNameBuf));
		ImGui::Separator();

		for (size_t s = 0; s < numSets; ++s) {
			struct mCheatSet* set = *mCheatSetsGetPointer(&dev->cheats, s);
			if (!set) {
				continue;
			}
			ImGui::PushID((int) s);
			bool enabled = set->enabled;
			if (ImGui::Checkbox("##en", &enabled)) {
				mCoreThreadInterrupt(&app.thread);
				set->enabled = enabled;
				mCoreThreadRunAheadMarkDirty(&app.thread);
				mCheatAutosave(dev);
				mCoreThreadContinue(&app.thread);
			}
			ImGui::SameLine();
			const char* nm = (set->name && set->name[0]) ? set->name : "(untitled)";
			if (ImGui::Selectable(nm, app.selectedCheatSet == (int) s)) {
				app.selectedCheatSet = (int) s;
				snprintf(app.cheatRenameBuf, sizeof(app.cheatRenameBuf), "%s", set->name ? set->name : "");
			}
			if (ImGui::IsItemHovered()) {
				ImGui::SetTooltip("%zu code lines", StringListSize(&set->lines));
			}
			ImGui::PopID();
		}
		ImGui::EndChild();

		ImGui::SameLine();
		ImGui::BeginChild("CheatDetailsPane", ImVec2(0.0f, -1.0f), ImGuiChildFlags_Border);
		struct mCheatSet* sel = (app.selectedCheatSet >= 0 && (size_t) app.selectedCheatSet < numSets)
		    ? *mCheatSetsGetPointer(&dev->cheats, (size_t) app.selectedCheatSet)
		    : nullptr;

		if (sel) {
			ImGui::SetNextItemWidth(-75.0f);
			ImGui::InputText("##renameSet", app.cheatRenameBuf, sizeof(app.cheatRenameBuf));
			ImGui::SameLine();
			if (ImGui::Button("Rename", ImVec2(65.0f, 0.0f))) {
				mCoreThreadInterrupt(&app.thread);
				mCheatSetRename(sel, app.cheatRenameBuf);
				mCheatAutosave(dev);
				mCoreThreadContinue(&app.thread);
			}

			ImGui::BeginChild("CheatLinesList", ImVec2(-1.0f, 120.0f), ImGuiChildFlags_Border);
			size_t lineCount = StringListSize(&sel->lines);
			for (size_t l = 0; l < lineCount; ++l) {
				const char* ln = *StringListGetPointer(&sel->lines, l);
				ImGui::TextUnformatted(ln ? ln : "");
			}
			ImGui::EndChild();
		} else {
			ImGui::TextDisabled("No cheat set selected. Adding codes below creates a new set.");
		}

		ImGui::Spacing();
		ImGui::TextUnformatted("Code Format");
		enum mPlatform plat = app.core->platform(app.core);
		if (plat == mPLATFORM_GBA) {
#ifdef M_CORE_GBA
			ImGui::RadioButton("Autodetect", &app.cheatCodeType, GBA_CHEAT_AUTODETECT);
			ImGui::SameLine();
			ImGui::RadioButton("GameShark", &app.cheatCodeType, GBA_CHEAT_GAMESHARK);
			ImGui::RadioButton("Action Replay MAX", &app.cheatCodeType, GBA_CHEAT_PRO_ACTION_REPLAY);
			ImGui::SameLine();
			ImGui::RadioButton("CodeBreaker", &app.cheatCodeType, GBA_CHEAT_CODEBREAKER);
#endif
		} else if (plat == mPLATFORM_GB) {
#ifdef M_CORE_GB
			ImGui::RadioButton("Autodetect", &app.cheatCodeType, GB_CHEAT_AUTODETECT);
			ImGui::SameLine();
			ImGui::RadioButton("GameShark", &app.cheatCodeType, GB_CHEAT_GAMESHARK);
			ImGui::SameLine();
			ImGui::RadioButton("Game Genie", &app.cheatCodeType, GB_CHEAT_GAME_GENIE);
#endif
		}

		ImGui::TextUnformatted("Cheat Codes (one or more lines)");
		ImGui::InputTextMultiline("##cheatCodes", app.cheatCodeBuf, sizeof(app.cheatCodeBuf), ImVec2(-1.0f, 100.0f));
		if (ImGui::Button("Add Codes", ImVec2(120.0f, 0.0f))) {
			mCoreThreadInterrupt(&app.thread);
			if (!sel) {
				sel = dev->createSet(dev, app.cheatSetNameBuf[0] ? app.cheatSetNameBuf : nullptr);
				if (sel) {
					if (numSets > 0 && sel->copyProperties) {
						sel->copyProperties(sel, *mCheatSetsGetPointer(&dev->cheats, numSets - 1));
					}
					mCheatAddSet(dev, sel);
					app.selectedCheatSet = (int) mCheatSetsSize(&dev->cheats) - 1;
					snprintf(app.cheatRenameBuf, sizeof(app.cheatRenameBuf), "%s", sel->name ? sel->name : "");
				}
			}
			int failed = 0;
			int added = sel ? addCheatLinesToSet(dev, sel, app.cheatCodeBuf, app.cheatCodeType, &failed) : 0;
			if (added > 0) {
				mCoreThreadRunAheadMarkDirty(&app.thread);
				mCheatAutosave(dev);
			}
			mCoreThreadContinue(&app.thread);

			if (failed > 0) {
				showOsdToast(app, "Some cheat codes failed to parse", true);
			} else if (added > 0) {
				app.cheatCodeBuf[0] = '\0';
				showOsdToast(app, "Cheat codes added");
			}
		}
		if (sel && StringListSize(&sel->lines) > 0) {
			ImGui::SameLine();
			if (ImGui::Button("Copy Codes", ImVec2(110.0f, 0.0f))) {
				std::string joined;
				size_t lineCount = StringListSize(&sel->lines);
				for (size_t l = 0; l < lineCount; ++l) {
					const char* ln = *StringListGetPointer(&sel->lines, l);
					if (ln) {
						if (!joined.empty()) {
							joined += "\n";
						}
						joined += ln;
					}
				}
				ImGui::SetClipboardText(joined.c_str());
				showOsdToast(app, "Copied cheat codes to clipboard");
			}
		}
		ImGui::EndChild();
	}
	ImGui::End();
	if (!app.showCheatsWindow && app.gamesharkWidgetHeld) {
		app.gamesharkWidgetHeld = false;
		setGamesharkButton(app, false);
	}
}

void openGameOverridesWindow(AppRuntime& app) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl) {
		return;
	}
	GameOverrideEditorState& ed = app.overrideEditor;
	ed = GameOverrideEditorState();

	mCoreThreadInterrupt(&app.thread);
	enum mPlatform plat = app.core->platform(app.core);
	ed.platform = (int) plat;
	const struct Configuration* overridesCfg = app.coreConfigInit ? mCoreConfigGetOverridesConst(&app.coreConfig) : nullptr;

	if (plat == mPLATFORM_GBA) {
#ifdef M_CORE_GBA
		struct GBA* gba = (struct GBA*) app.core->board;
		const struct GBACartridge* cart = gba ? (const struct GBACartridge*) gba->memory.rom : nullptr;
		struct GBACartridgeOverride ov;
		memset(&ov, 0, sizeof(ov));
		ov.savetype = GBA_SAVEDATA_AUTODETECT;
		ov.hardware = HW_NO_OVERRIDE;
		ov.idleLoop = GBA_IDLE_LOOP_NONE;
		if (cart) {
			memcpy(ov.id, &cart->id, sizeof(ov.id));
			memcpy(ed.gbaId, &cart->id, 4);
			ed.gbaId[4] = '\0';
		}
		bool hasSaved = overridesCfg && GBAOverrideFindConfig(overridesCfg, &ov);
		if (hasSaved) {
			ed.gbaSaveType = (int) ov.savetype;
			ed.hwAutodetect = (ov.hardware == HW_NO_OVERRIDE);
			int hw = ed.hwAutodetect ? 0 : ov.hardware;
			ed.hwRtc = (hw & HW_RTC) != 0;
			ed.hwGyro = (hw & HW_GYRO) != 0;
			ed.hwLight = (hw & HW_LIGHT_SENSOR) != 0;
			ed.hwTilt = (hw & HW_TILT) != 0;
			ed.hwRumble = (hw & HW_RUMBLE) != 0;
			ed.hwGbPlayer = (hw & HW_GB_PLAYER_DETECTION) != 0;
			ed.vbaBugCompatMode = ov.vbaBugCompat ? 1 : 0;
			if (ov.idleLoop != GBA_IDLE_LOOP_NONE) {
				snprintf(ed.idleLoopBuf, sizeof(ed.idleLoopBuf), "%08x", (unsigned) ov.idleLoop);
			}
		} else if (gba) {
			ed.gbaSaveType = (int) gba->memory.savedata.type;
			ed.hwAutodetect = (gba->memory.hw.devices & HW_NO_OVERRIDE) != 0;
			ed.hwRtc = (gba->memory.hw.devices & HW_RTC) != 0;
			ed.hwGyro = (gba->memory.hw.devices & HW_GYRO) != 0;
			ed.hwLight = (gba->memory.hw.devices & HW_LIGHT_SENSOR) != 0;
			ed.hwTilt = (gba->memory.hw.devices & HW_TILT) != 0;
			ed.hwRumble = (gba->memory.hw.devices & HW_RUMBLE) != 0;
			ed.hwGbPlayer = (gba->memory.hw.devices & HW_GB_PLAYER_DETECTION) != 0;
			ed.vbaBugCompatMode = gba->vbaBugCompat ? 1 : 2;
			if (gba->idleLoop != GBA_IDLE_LOOP_NONE) {
				snprintf(ed.idleLoopBuf, sizeof(ed.idleLoopBuf), "%08x", (unsigned) gba->idleLoop);
			}
		}
#endif
	} else if (plat == mPLATFORM_GB) {
#ifdef M_CORE_GB
		struct GB* gb = (struct GB*) app.core->board;
		struct GBCartridgeOverride ov;
		memset(&ov, 0, sizeof(ov));
		ov.model = GB_MODEL_AUTODETECT;
		ov.mbc = GB_MBC_AUTODETECT;
		if (gb && gb->memory.rom) {
			ov.headerCrc32 = doCrc32(&gb->memory.rom[0x100], sizeof(struct GBCartridge));
		}
		ed.gbHeaderCrc32 = ov.headerCrc32;
		bool hasSaved = overridesCfg && GBOverrideFind(overridesCfg, &ov);
		bool hasSavedPal = false;
		for (int i = 0; i < 12; ++i) {
			if (ov.gbColors[i] & 0xFF000000u) {
				hasSavedPal = true;
				break;
			}
		}
		if (hasSaved || hasSavedPal) {
			ed.gbModel = (int) ov.model;
			ed.gbMbc = (int) ov.mbc;
			if (hasSavedPal) {
				ed.gbColorsCustom = true;
				for (int i = 0; i < 12; ++i) {
					ed.gbColors[i] = ov.gbColors[i];
				}
			}
		} else if (gb) {
			ed.gbModel = (int) gb->model;
			ed.gbMbc = (int) gb->memory.mbcType;
		}
		if (!ed.gbColorsCustom) {
			for (int i = 0; i < 12; ++i) {
				ed.gbColors[i] = app.settings.gbPal[i];
			}
		}
#endif
	}
	mCoreThreadContinue(&app.thread);
	app.showOverridesWindow = true;
}

static void applyAndSaveOverride(AppRuntime& app, bool resetCore) {
	if (!app.core || !app.coreConfigInit || !app.thread.impl) {
		return;
	}
	const GameOverrideEditorState& ed = app.overrideEditor;
	struct Configuration* cfg = mCoreConfigGetOverrides(&app.coreConfig);

	if (ed.platform == (int) mPLATFORM_GBA) {
#ifdef M_CORE_GBA
		if (!ed.gbaId[0]) {
			showOsdToast(app, "No cartridge loaded for override", true);
			return;
		}
		struct GBACartridgeOverride ov;
		memset(&ov, 0, sizeof(ov));
		memcpy(ov.id, ed.gbaId, 4);
		ov.savetype = (enum GBASavedataType) ed.gbaSaveType;
		if (ed.hwAutodetect) {
			ov.hardware = HW_NO_OVERRIDE;
		} else {
			ov.hardware = HW_NONE;
			if (ed.hwRtc) ov.hardware |= HW_RTC;
			if (ed.hwGyro) ov.hardware |= HW_GYRO;
			if (ed.hwLight) ov.hardware |= HW_LIGHT_SENSOR;
			if (ed.hwTilt) ov.hardware |= HW_TILT;
			if (ed.hwRumble) ov.hardware |= HW_RUMBLE;
			if (ed.hwGbPlayer) ov.hardware |= HW_GB_PLAYER_DETECTION;
		}
		if (ed.vbaBugCompatMode == 0) {
			struct GBACartridgeOverride builtIn;
			memset(&builtIn, 0, sizeof(builtIn));
			memcpy(builtIn.id, ed.gbaId, 4);
			GBAOverrideFind(nullptr, &builtIn);
			ov.vbaBugCompat = builtIn.vbaBugCompat;
		} else {
			ov.vbaBugCompat = (ed.vbaBugCompatMode == 1);
		}
		ov.idleLoop = GBA_IDLE_LOOP_NONE;
		if (ed.idleLoopBuf[0]) {
			char* end = nullptr;
			uint32_t parsed = (uint32_t) strtoul(ed.idleLoopBuf, &end, 16);
			if (end && !*end) {
				ov.idleLoop = parsed;
			}
		}
		GBAOverrideSave(cfg, &ov);
		// GBAOverrideSave writes idleLoop in decimal while GBAOverrideFindConfig parses hex.
		if (ov.idleLoop != GBA_IDLE_LOOP_NONE) {
			char section[16];
			char hexBuf[16];
			snprintf(section, sizeof(section), "override.%c%c%c%c", ov.id[0], ov.id[1], ov.id[2], ov.id[3]);
			snprintf(hexBuf, sizeof(hexBuf), "%X", (unsigned) ov.idleLoop);
			ConfigurationSetValue(cfg, section, "idleLoop", hexBuf);
		}
		saveAppConfig(app);
		mCoreThreadInterrupt(&app.thread);
		GBAOverrideSave(mCoreConfigGetOverrides(&app.core->config), &ov);
		if (ov.idleLoop != GBA_IDLE_LOOP_NONE) {
			char section[16];
			char hexBuf[16];
			snprintf(section, sizeof(section), "override.%c%c%c%c", ov.id[0], ov.id[1], ov.id[2], ov.id[3]);
			snprintf(hexBuf, sizeof(hexBuf), "%X", (unsigned) ov.idleLoop);
			ConfigurationSetValue(mCoreConfigGetOverrides(&app.core->config), section, "idleLoop", hexBuf);
		}
		if (app.secondary) {
			GBAOverrideSave(mCoreConfigGetOverrides(&app.secondary->config), &ov);
			if (ov.idleLoop != GBA_IDLE_LOOP_NONE) {
				char section[16];
				char hexBuf[16];
				snprintf(section, sizeof(section), "override.%c%c%c%c", ov.id[0], ov.id[1], ov.id[2], ov.id[3]);
				snprintf(hexBuf, sizeof(hexBuf), "%X", (unsigned) ov.idleLoop);
				ConfigurationSetValue(mCoreConfigGetOverrides(&app.secondary->config), section, "idleLoop", hexBuf);
			}
		}
		if (resetCore) {
			app.core->setOverride(app.core, &ov);
			if (app.secondary) {
				app.secondary->setOverride(app.secondary, &ov);
			}
			app.hasPrevUploadFrame = false;
			clearVideoLayerPlacementOffsets(app);
			mCoreThreadContinue(&app.thread);
			mCoreThreadReset(&app.thread);
		} else {
			mCoreThreadContinue(&app.thread);
		}
#endif
	} else if (ed.platform == (int) mPLATFORM_GB) {
#ifdef M_CORE_GB
		struct GBCartridgeOverride ov;
		memset(&ov, 0, sizeof(ov));
		ov.headerCrc32 = ed.gbHeaderCrc32;
		ov.model = (enum GBModel) ed.gbModel;
		ov.mbc = (enum GBMemoryBankControllerType) ed.gbMbc;
		for (int i = 0; i < 12; ++i) {
			ov.gbColors[i] = ed.gbColorsCustom ? (ed.gbColors[i] | 0xFF000000u) : 0;
		}
		GBOverrideSave(cfg, &ov);
		if (!ed.gbColorsCustom) {
			char section[24];
			snprintf(section, sizeof(section), "gb.override.%08X", (unsigned) ov.headerCrc32);
			for (int i = 0; i < 12; ++i) {
				char key[16];
				snprintf(key, sizeof(key), "pal[%d]", i);
				ConfigurationClearValue(cfg, section, key);
			}
		}
		saveAppConfig(app);
		mCoreThreadInterrupt(&app.thread);
		struct Configuration* liveCfg = mCoreConfigGetOverrides(&app.core->config);
		GBOverrideSave(liveCfg, &ov);
		if (!ed.gbColorsCustom) {
			char section[24];
			snprintf(section, sizeof(section), "gb.override.%08X", (unsigned) ov.headerCrc32);
			for (int i = 0; i < 12; ++i) {
				char key[16];
				snprintf(key, sizeof(key), "pal[%d]", i);
				ConfigurationClearValue(liveCfg, section, key);
			}
		}
		if (app.secondary) {
			struct Configuration* secCfg = mCoreConfigGetOverrides(&app.secondary->config);
			GBOverrideSave(secCfg, &ov);
			if (!ed.gbColorsCustom) {
				char section[24];
				snprintf(section, sizeof(section), "gb.override.%08X", (unsigned) ov.headerCrc32);
				for (int i = 0; i < 12; ++i) {
					char key[16];
					snprintf(key, sizeof(key), "pal[%d]", i);
					ConfigurationClearValue(secCfg, section, key);
				}
			}
		}
		if (resetCore) {
			app.core->setOverride(app.core, &ov);
			if (app.secondary) {
				app.secondary->setOverride(app.secondary, &ov);
			}
			app.hasPrevUploadFrame = false;
			clearVideoLayerPlacementOffsets(app);
			mCoreThreadContinue(&app.thread);
			mCoreThreadReset(&app.thread);
		} else {
			mCoreThreadContinue(&app.thread);
		}
#endif
	}
	showOsdToast(app, resetCore ? "Override saved & game reset" : "Override saved");
}

void renderGameOverridesWindow(AppRuntime& app) {
	if (!app.showOverridesWindow) {
		return;
	}
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay) {
		app.showOverridesWindow = false;
		return;
	}
	GameOverrideEditorState& ed = app.overrideEditor;
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowSize(ImVec2(std::min(480.0f, vp->WorkSize.x * 0.92f), 0.0f), ImGuiCond_Appearing);
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	if (ImGui::Begin("Game Overrides", &app.showOverridesWindow, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
		if (ed.platform == (int) mPLATFORM_GBA) {
#ifdef M_CORE_GBA
			ImGui::Text("Game ID: %s", ed.gbaId[0] ? ed.gbaId : "(none)");
			ImGui::Separator();
			static const char* kSaveNames[] = {"Autodetect", "None", "SRAM", "Flash 512Kb", "Flash 1Mb", "EEPROM", "EEPROM 512b", "SRAM 512b"};
			int saveIdx = ed.gbaSaveType + 1;
			if (saveIdx < 0 || saveIdx >= 8) {
				saveIdx = 0;
			}
			if (ImGui::Combo("Save Type", &saveIdx, kSaveNames, 8)) {
				ed.gbaSaveType = saveIdx - 1;
			}

			ImGui::Spacing();
			ImGui::Checkbox("Autodetect Hardware", &ed.hwAutodetect);
			ImGui::BeginDisabled(ed.hwAutodetect);
			if (ImGui::Checkbox("RTC (Clock)", &ed.hwRtc) && ed.hwRtc) {
				ed.hwGyro = false;
			}
			ImGui::SameLine();
			if (ImGui::Checkbox("Gyroscope", &ed.hwGyro) && ed.hwGyro) {
				ed.hwRtc = false;
			}
			ImGui::Checkbox("Solar Sensor", &ed.hwLight);
			ImGui::SameLine();
			ImGui::Checkbox("Tilt Sensor", &ed.hwTilt);
			ImGui::SameLine();
			ImGui::Checkbox("Rumble", &ed.hwRumble);
			ImGui::Checkbox("Game Boy Player Detection", &ed.hwGbPlayer);
			ImGui::EndDisabled();

			static const char* kVbaModes[] = {"Default", "Force Enabled", "Force Disabled"};
			ImGui::Combo("VBA Bug Compatibility", &ed.vbaBugCompatMode, kVbaModes, 3);
			if (ImGui::IsItemHovered()) {
				ImGui::SetTooltip("Applied on Save & Apply (Reset); not persisted by mGBA override files.");
			}
			ImGui::InputTextWithHint("Idle Loop Address (hex)", "e.g. 800052e", ed.idleLoopBuf, sizeof(ed.idleLoopBuf), ImGuiInputTextFlags_CharsHexadecimal);
#endif
		} else if (ed.platform == (int) mPLATFORM_GB) {
#ifdef M_CORE_GB
			ImGui::Text("Header CRC32: %08X", (unsigned) ed.gbHeaderCrc32);
			ImGui::Separator();

			static const int kGbModels[] = {GB_MODEL_AUTODETECT, GB_MODEL_DMG, GB_MODEL_SGB, GB_MODEL_MGB, GB_MODEL_SGB2, GB_MODEL_CGB, GB_MODEL_AGB};
			static const char* kGbModelNames[] = {"Autodetect", "Game Boy (DMG)", "Super Game Boy (SGB)", "Game Boy Pocket (MGB)", "Super Game Boy 2 (SGB2)", "Game Boy Color (CGB)", "Game Boy Advance (AGB)"};
			int modelIdx = 0;
			for (int i = 0; i < 7; ++i) {
				if (ed.gbModel == kGbModels[i]) {
					modelIdx = i;
					break;
				}
			}
			if (ImGui::Combo("Model", &modelIdx, kGbModelNames, 7)) {
				ed.gbModel = kGbModels[modelIdx];
			}

			static const int kGbMbcs[] = {GB_MBC_AUTODETECT, GB_MBC_NONE, GB_MBC1, GB_MBC2, GB_MBC3, GB_MBC3_RTC, GB_MBC5, GB_MBC5_RUMBLE, GB_MBC6, GB_MBC7, GB_MMM01, GB_HuC1, GB_HuC3, GB_POCKETCAM, GB_TAMA5};
			static const char* kGbMbcNames[] = {"Autodetect", "None (ROM Only)", "MBC1", "MBC2", "MBC3", "MBC3 + RTC", "MBC5", "MBC5 + Rumble", "MBC6", "MBC7", "MMM01", "HuC-1", "HuC-3", "Pocket Camera", "TAMA5"};
			int mbcIdx = 0;
			for (int i = 0; i < 15; ++i) {
				if (ed.gbMbc == kGbMbcs[i]) {
					mbcIdx = i;
					break;
				}
			}
			if (ImGui::Combo("MBC Type", &mbcIdx, kGbMbcNames, 15)) {
				ed.gbMbc = kGbMbcs[mbcIdx];
			}

			ImGui::Checkbox("Custom DMG Palette Override", &ed.gbColorsCustom);
			if (ed.gbColorsCustom) {
				const struct GBColorPreset* presets = nullptr;
				size_t nPresets = GBColorPresetList(&presets);
				if (presets && nPresets > 0) {
					if (ImGui::BeginCombo("Palette Preset", presets[ed.gbPresetIdx].name)) {
						for (size_t i = 0; i < nPresets; ++i) {
							if (ImGui::Selectable(presets[i].name, ed.gbPresetIdx == (int) i)) {
								ed.gbPresetIdx = (int) i;
								for (int c = 0; c < 12; ++c) {
									ed.gbColors[c] = presets[i].colors[c] | 0xFF000000u;
								}
							}
						}
						ImGui::EndCombo();
					}
				}
				static const char* kLayers[] = {"BG", "OBJ0", "OBJ1"};
				for (int row = 0; row < 3; ++row) {
					ImGui::Text("%s:", kLayers[row]);
					for (int col = 0; col < 4; ++col) {
						ImGui::SameLine();
						int idx = row * 4 + col;
						uint32_t c = ed.gbColors[idx];
						float rgb[3] = {((c >> 16) & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f, (c & 0xFF) / 255.0f};
						ImGui::PushID(idx);
						if (ImGui::ColorEdit3("##pal", rgb, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel)) {
							uint32_t r = (uint32_t) (rgb[0] * 255.0f + 0.5f) & 0xFFu;
							uint32_t g = (uint32_t) (rgb[1] * 255.0f + 0.5f) & 0xFFu;
							uint32_t b = (uint32_t) (rgb[2] * 255.0f + 0.5f) & 0xFFu;
							ed.gbColors[idx] = 0xFF000000u | (r << 16) | (g << 8) | b;
						}
						ImGui::PopID();
					}
				}
			}
#endif
		}

		ImGui::Spacing();
		ImGui::Separator();
		if (ImGui::Button("Save & Apply (Reset)", ImVec2(170.0f, 0.0f))) {
			applyAndSaveOverride(app, true);
		}
		ImGui::SameLine();
		if (ImGui::Button("Save Only", ImVec2(100.0f, 0.0f))) {
			applyAndSaveOverride(app, false);
		}
		ImGui::SameLine();
		if (ImGui::Button("Clear Saved", ImVec2(100.0f, 0.0f))) {
			struct Configuration* cfg = mCoreConfigGetOverrides(&app.coreConfig);
			if (ed.platform == (int) mPLATFORM_GBA) {
#ifdef M_CORE_GBA
				if (ed.gbaId[0]) {
					char section[16];
					snprintf(section, sizeof(section), "override.%c%c%c%c", ed.gbaId[0], ed.gbaId[1], ed.gbaId[2], ed.gbaId[3]);
					ConfigurationDeleteSection(cfg, section);
					if (app.core && app.thread.impl) {
						struct GBACartridgeOverride defOv;
						memset(&defOv, 0, sizeof(defOv));
						memcpy(defOv.id, ed.gbaId, 4);
						defOv.savetype = GBA_SAVEDATA_AUTODETECT;
						defOv.hardware = HW_NO_OVERRIDE;
						defOv.idleLoop = GBA_IDLE_LOOP_NONE;
						GBAOverrideFind(nullptr, &defOv);
						mCoreThreadInterrupt(&app.thread);
						ConfigurationDeleteSection(mCoreConfigGetOverrides(&app.core->config), section);
						app.core->setOverride(app.core, &defOv);
						if (app.secondary) {
							ConfigurationDeleteSection(mCoreConfigGetOverrides(&app.secondary->config), section);
							app.secondary->setOverride(app.secondary, &defOv);
						}
						mCoreThreadContinue(&app.thread);
					}
				}
#endif
			} else if (ed.platform == (int) mPLATFORM_GB) {
#ifdef M_CORE_GB
				char section[24];
				snprintf(section, sizeof(section), "gb.override.%08X", (unsigned) ed.gbHeaderCrc32);
				ConfigurationDeleteSection(cfg, section);
				if (app.core && app.thread.impl) {
					struct GBCartridgeOverride defOv;
					memset(&defOv, 0, sizeof(defOv));
					defOv.headerCrc32 = ed.gbHeaderCrc32;
					defOv.model = GB_MODEL_AUTODETECT;
					defOv.mbc = GB_MBC_AUTODETECT;
					if (!GBOverrideFind(nullptr, &defOv) && app.settings.gbColors != GB_COLORS_NONE) {
						GBOverrideColorFind(&defOv, (enum GBColorLookup) app.settings.gbColors);
					}
					mCoreThreadInterrupt(&app.thread);
					ConfigurationDeleteSection(mCoreConfigGetOverrides(&app.core->config), section);
					app.core->setOverride(app.core, &defOv);
					if (app.secondary) {
						ConfigurationDeleteSection(mCoreConfigGetOverrides(&app.secondary->config), section);
						app.secondary->setOverride(app.secondary, &defOv);
					}
					mCoreThreadContinue(&app.thread);
				}
#endif
			}
			saveAppConfig(app);
			openGameOverridesWindow(app);
			showOsdToast(app, "Cleared saved override");
		}
	}
	ImGui::End();
}

void openSensorsWindow(AppRuntime& app) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay) {
		return;
	}
	SensorRtcEditorState& s = app.sensorEditor;
	enum mRTCGenericType ovMode = RTC_NO_OVERRIDE;
	int64_t ovVal = 0;
	if (app.thread.impl) {
		mCoreThreadInterrupt(&app.thread);
		ovMode = app.core->rtc.override;
		ovVal = app.core->rtc.value;
		mCoreThreadContinue(&app.thread);
	} else {
		ovMode = app.core->rtc.override;
		ovVal = app.core->rtc.value;
	}
	s.rtcMode = (int) ovMode;
	if (s.rtcMode < 0 || s.rtcMode > 3) {
		s.rtcMode = 0;
	}
	if (ovMode == RTC_WALLCLOCK_OFFSET) {
		s.offsetSeconds = (int) (ovVal / 1000LL);
	}
	time_t t = (ovMode == RTC_FIXED || ovMode == RTC_FAKE_EPOCH)
	    ? (time_t) (ovVal / 1000LL)
	    : time(nullptr);
	struct tm* tmVal = localtime(&t);
	if (tmVal) {
		s.year = tmVal->tm_year + 1900;
		s.month = tmVal->tm_mon + 1;
		s.day = tmVal->tm_mday;
		s.hour = tmVal->tm_hour;
		s.minute = tmVal->tm_min;
		s.second = tmVal->tm_sec;
	}
	app.showSensorsWindow = true;
}

void applyRtcOverride(AppRuntime& app) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl) {
		return;
	}
	const SensorRtcEditorState& s = app.sensorEditor;
	enum mRTCGenericType mode = (enum mRTCGenericType) s.rtcMode;
	int64_t valMs = 0;
	if (mode == RTC_FIXED || mode == RTC_FAKE_EPOCH) {
		struct tm tmVal;
		memset(&tmVal, 0, sizeof(tmVal));
		tmVal.tm_year = s.year - 1900;
		tmVal.tm_mon = s.month - 1;
		tmVal.tm_mday = s.day;
		tmVal.tm_hour = s.hour;
		tmVal.tm_min = s.minute;
		tmVal.tm_sec = s.second;
		tmVal.tm_isdst = -1;
		time_t t = mktime(&tmVal);
		if (t < 0) {
			t = 0;
		}
		valMs = (int64_t) t * 1000LL;
	} else if (mode == RTC_WALLCLOCK_OFFSET) {
		valMs = (int64_t) s.offsetSeconds * 1000LL;
	}

	mCoreThreadInterrupt(&app.thread);
	app.core->rtc.override = mode;
	app.core->rtc.value = valMs;
	if (app.secondary) {
		app.secondary->rtc.override = mode;
		app.secondary->rtc.value = valMs;
	}
	mCoreThreadRunAheadMarkDirty(&app.thread);
	mCoreThreadContinue(&app.thread);
}

void renderSensorsWindow(AppRuntime& app) {
	if (!app.showSensorsWindow) {
		return;
	}
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay) {
		app.showSensorsWindow = false;
		return;
	}
	SensorRtcEditorState& s = app.sensorEditor;
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowSize(ImVec2(std::min(440.0f, vp->WorkSize.x * 0.92f), 0.0f), ImGuiCond_Appearing);
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	if (ImGui::Begin("Game Pak Sensors & RTC", &app.showSensorsWindow, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
#ifdef M_CORE_GBA
		if (app.core->platform(app.core) == mPLATFORM_GBA) {
			ImGui::TextUnformatted("Solar Sensor (Boktai)");
			int lvl = app.settings.solarLevel;
			if (ImGui::SliderInt("Brightness Level", &lvl, 0, 10)) {
				setSolarLevel(app, lvl, false);
			}
			ImGui::Separator();
		}
#endif
		ImGui::TextUnformatted("Real-Time Clock (RTC) Override");
		bool rtcChanged = false;
		rtcChanged |= ImGui::RadioButton("Real Time (System)", &s.rtcMode, RTC_NO_OVERRIDE);
		rtcChanged |= ImGui::RadioButton("Fixed Time", &s.rtcMode, RTC_FIXED);
		ImGui::SameLine();
		rtcChanged |= ImGui::RadioButton("Fake Epoch", &s.rtcMode, RTC_FAKE_EPOCH);
		rtcChanged |= ImGui::RadioButton("Time Offset (Seconds)", &s.rtcMode, RTC_WALLCLOCK_OFFSET);

		if (s.rtcMode == RTC_FIXED || s.rtcMode == RTC_FAKE_EPOCH) {
			ImGui::SetNextItemWidth(70.0f); rtcChanged |= ImGui::InputInt("Year", &s.year, 0, 0);
			ImGui::SameLine();
			ImGui::SetNextItemWidth(50.0f); rtcChanged |= ImGui::InputInt("Mon", &s.month, 0, 0);
			ImGui::SameLine();
			ImGui::SetNextItemWidth(50.0f); rtcChanged |= ImGui::InputInt("Day", &s.day, 0, 0);
			ImGui::SetNextItemWidth(50.0f); rtcChanged |= ImGui::InputInt("Hour", &s.hour, 0, 0);
			ImGui::SameLine();
			ImGui::SetNextItemWidth(50.0f); rtcChanged |= ImGui::InputInt("Min", &s.minute, 0, 0);
			ImGui::SameLine();
			ImGui::SetNextItemWidth(50.0f); rtcChanged |= ImGui::InputInt("Sec", &s.second, 0, 0);
			s.year = std::max(1970, std::min(2099, s.year));
			s.month = std::max(1, std::min(12, s.month));
			s.day = std::max(1, std::min(31, s.day));
			s.hour = std::max(0, std::min(23, s.hour));
			s.minute = std::max(0, std::min(59, s.minute));
			s.second = std::max(0, std::min(59, s.second));
			if (ImGui::SmallButton("Set to Now")) {
				time_t now = time(nullptr);
				struct tm* tmVal = localtime(&now);
				if (tmVal) {
					s.year = tmVal->tm_year + 1900;
					s.month = tmVal->tm_mon + 1;
					s.day = tmVal->tm_mday;
					s.hour = tmVal->tm_hour;
					s.minute = tmVal->tm_min;
					s.second = tmVal->tm_sec;
					rtcChanged = true;
				}
			}
		} else if (s.rtcMode == RTC_WALLCLOCK_OFFSET) {
			ImGui::SetNextItemWidth(160.0f);
			rtcChanged |= ImGui::InputInt("Offset (s)", &s.offsetSeconds, 60, 3600);
		}
		if (rtcChanged) {
			applyRtcOverride(app);
		}

		ImGui::Separator();
		if (ImGui::Checkbox("Enable Controller Rumble", &app.settings.enableRumble)) {
			saveAppConfig(app);
			if (app.core && app.thread.impl) {
				mCoreThreadInterrupt(&app.thread);
				app.core->setPeripheral(app.core, mPERIPH_RUMBLE, app.settings.enableRumble ? &app.player.rumble.d.d : nullptr);
				mCoreThreadContinue(&app.thread);
			}
		}
	}
	ImGui::End();
}

void renderLogViewerWindow(AppRuntime& app) {
	if (!app.showLogWindow) {
		return;
	}
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowSize(ImVec2(std::min(760.0f, vp->WorkSize.x * 0.92f), std::min(480.0f, vp->WorkSize.y * 0.85f)), ImGuiCond_Appearing);
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	if (ImGui::Begin("Log Viewer", &app.showLogWindow, ImGuiWindowFlags_NoCollapse)) {
		struct LevelFlag {
			const char* name;
			enum mLogLevel bit;
		};
		static const LevelFlag kLevels[] = {
			{"Fatal", mLOG_FATAL},
			{"Error", mLOG_ERROR},
			{"Warn", mLOG_WARN},
			{"Info", mLOG_INFO},
			{"Debug", mLOG_DEBUG},
			{"Stub", mLOG_STUB},
			{"Game Error", mLOG_GAME_ERROR}
		};
		if (app.uiLogger.lockInit) {
			MutexLock(&app.uiLogger.lock);
		}
		int defLevels = app.uiLogger.filter.defaultLevels;
		if (app.uiLogger.lockInit) {
			MutexUnlock(&app.uiLogger.lock);
		}
		bool levelsChanged = false;
		for (int i = 0; i < 7; ++i) {
			if (i > 0) {
				ImGui::SameLine();
			}
			bool on = (defLevels & kLevels[i].bit) != 0;
			if (ImGui::Checkbox(kLevels[i].name, &on)) {
				if (on) {
					defLevels |= kLevels[i].bit;
				} else {
					defLevels &= ~kLevels[i].bit;
				}
				levelsChanged = true;
			}
		}
		if (levelsChanged) {
			if (app.uiLogger.lockInit) {
				MutexLock(&app.uiLogger.lock);
			}
			app.uiLogger.filter.defaultLevels = defLevels;
			if (app.uiLogger.lockInit) {
				MutexUnlock(&app.uiLogger.lock);
			}
			saveAppConfig(app);
		}

		ImGui::SetNextItemWidth(170.0f);
		const char* curCatName = (app.logCategoryFilter < 0) ? "All Categories" : (mLogCategoryName(app.logCategoryFilter) ? mLogCategoryName(app.logCategoryFilter) : "Category");
		if (ImGui::BeginCombo("##logCat", curCatName)) {
			if (ImGui::Selectable("All Categories", app.logCategoryFilter < 0)) {
				app.logCategoryFilter = -1;
			}
			for (int c = 0; c < 64; ++c) {
				const char* nm = mLogCategoryName(c);
				if (!nm) {
					break;
				}
				if (ImGui::Selectable(nm, app.logCategoryFilter == c)) {
					app.logCategoryFilter = c;
				}
			}
			ImGui::EndCombo();
		}
		ImGui::SameLine();
		ImGui::SetNextItemWidth(180.0f);
		ImGui::InputTextWithHint("##logSearch", "Filter text...", app.logSearchBuf, sizeof(app.logSearchBuf));
		ImGui::SameLine();
		ImGui::Checkbox("Auto-scroll", &app.logAutoScroll);
		ImGui::SameLine();
		if (ImGui::Button("Clear")) {
			clearUiLogEntries(app);
		}
		ImGui::SameLine();
		if (ImGui::Button("Save...")) {
			requestSaveFile(app, DIALOG_ANY_FILE, app.settings.lastRomDir, "rbgba.log", "Save Log File",
			                [](AppRuntime& a, const std::string& picked) {
				                saveUiLogToFile(a, picked);
			                });
		}

		std::vector<LogEntry> filtered;
		if (app.uiLogger.lockInit) {
			MutexLock(&app.uiLogger.lock);
		}
		for (size_t i = 0; i < app.uiLogger.entries.size(); ++i) {
			const LogEntry& e = app.uiLogger.entries[i];
			if (app.logCategoryFilter >= 0 && e.category != app.logCategoryFilter) {
				continue;
			}
			if (app.logSearchBuf[0] &&
			    !containsCaseInsensitive(e.message, app.logSearchBuf) &&
			    !containsCaseInsensitive(e.categoryName, app.logSearchBuf)) {
				continue;
			}
			filtered.push_back(e);
		}
		if (app.uiLogger.lockInit) {
			MutexUnlock(&app.uiLogger.lock);
		}

		ImGui::SameLine();
		if (ImGui::Button("Copy All")) {
			std::string all;
			for (size_t i = 0; i < filtered.size(); ++i) {
				all += std::string("[") + logLevelName(filtered[i].level) + "] " + filtered[i].categoryName + ": " + filtered[i].message + "\n";
			}
			ImGui::SetClipboardText(all.c_str());
			if (app.state == SESSION_RUNNING) {
				showOsdToast(app, "Copied logs to clipboard");
			}
		}

		ImGui::Separator();

		ImGui::BeginChild("LogScrollArea", ImVec2(-1.0f, -1.0f), ImGuiChildFlags_Border, ImGuiWindowFlags_HorizontalScrollbar);
		ImGuiListClipper clipper;
		clipper.Begin((int) filtered.size());
		while (clipper.Step()) {
			for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
				const LogEntry& e = filtered[(size_t) row];
				ImVec4 col(0.86f, 0.88f, 0.92f, 1.0f);
				if (e.level == mLOG_FATAL || e.level == mLOG_ERROR) {
					col = ImVec4(1.0f, 0.45f, 0.45f, 1.0f);
				} else if (e.level == mLOG_WARN) {
					col = ImVec4(1.0f, 0.82f, 0.35f, 1.0f);
				} else if (e.level == mLOG_DEBUG || e.level == mLOG_STUB) {
					col = ImVec4(0.62f, 0.66f, 0.74f, 1.0f);
				}
				ImGui::TextColored(col, "[%s] %s: %s", logLevelName(e.level), e.categoryName.c_str(), e.message.c_str());
			}
		}
		if (app.logAutoScroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 8.0f) {
			ImGui::SetScrollHereY(1.0f);
		}
		ImGui::EndChild();
	}
	ImGui::End();
}

void renderAboutWindow(AppRuntime& app) {
	if (!app.showAboutWindow) {
		return;
	}
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowSize(ImVec2(std::min(460.0f, vp->WorkSize.x * 0.92f), 0.0f), ImGuiCond_Appearing);
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	if (ImGui::Begin("About rbGBA", &app.showAboutWindow, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
		ImGui::TextColored(ImVec4(0.45f, 0.72f, 1.0f, 1.0f), "rbGBA");
		ImGui::SameLine();
		ImGui::Text("(based on %s %s)", projectName, projectVersion);
		ImGui::TextDisabled("Branch: %s | Commit: %s", gitBranch, gitCommitShort);
		ImGui::Separator();
		ImGui::TextWrapped("GBA / GB / GBC emulator with Rollback Netplay and Run-Ahead support.");
		ImGui::Spacing();

		std::string feats = "SDL2 + Dear ImGui";
#ifdef RBGBA_UI_USE_GLES
		feats += " (OpenGL ES)";
#else
		feats += " (OpenGL)";
#endif
#if defined(BUILD_GLES2) || defined(BUILD_GLES3) || defined(USE_EPOXY)
		if (isShaderPipelineActive(app)) {
			feats += " | GLSL Shaders";
		}
#endif
#ifdef USE_PNG
		feats += " | PNG";
#endif
#ifdef USE_ZLIB
		feats += " | ZIP";
#endif
#ifdef USE_LZMA
		feats += " | 7z";
#endif
		ImGui::TextDisabled("Features: %s", feats.c_str());
		ImGui::Separator();
		ImGui::TextUnformatted("Attribution & Licenses:");
		ImGui::BulletText("mGBA Core (c) Jeffrey Pfau (MPL-2.0)");
		ImGui::BulletText("Dear ImGui (c) Omar Cornut (MIT)");
		ImGui::Spacing();
		if (ImGui::Button("Close", ImVec2(110.0f, 0.0f))) {
			app.showAboutWindow = false;
		}
	}
	ImGui::End();
}

} // namespace ui
} // namespace rbgba
