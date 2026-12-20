/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "ui-state.h"

#include <mgba/core/core.h>
#include <mgba/core/rewind.h>
#include <mgba/core/sync.h>
#include <mgba-util/audio-buffer.h>
#include <mgba-util/vfs.h>

#ifdef M_CORE_GBA
#include <mgba/gba/core.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/input.h>
#include <mgba/internal/gba/sharkport.h>
#endif
#ifdef M_CORE_GB
#include <mgba/internal/gb/gb.h>
#endif

#include "imgui.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>

namespace rbgba {
namespace ui {

void showOsdToast(AppRuntime& app, const std::string& msg, bool isError, Uint32 durationMs) {
	app.osdToast = msg;
	app.osdToastIsError = isError;
	app.osdToastUntilMs = SDL_GetTicks() + durationMs;
}

bool loadAlternateSaveFile(AppRuntime& app, const std::string& path, bool temporary) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl || path.empty()) {
		return false;
	}
	struct VFile* vf = VFileOpen(path.c_str(), temporary ? O_RDONLY : O_RDWR);
	if (!vf) {
		showOsdToast(app, "Failed to open save file: " + basenameOf(path), true);
		return false;
	}

	mCoreThreadInterrupt(&app.thread);
	bool ok = temporary ? app.core->loadTemporarySave(app.core, vf) : app.core->loadSave(app.core, vf);
	if (!ok) {
		vf->close(vf);
		mCoreThreadContinue(&app.thread);
		showOsdToast(app, "Invalid save file: " + basenameOf(path), true);
		return false;
	}
	app.activeSavePath = path;
	mCoreThreadRunAheadMarkDirty(&app.thread);
	app.hasPrevUploadFrame = false;
	clearVideoLayerPlacementOffsets(app);
	mCoreThreadContinue(&app.thread);

	mCoreThreadReset(&app.thread);
	showOsdToast(app, std::string(temporary ? "Loaded temporary save: " : "Loaded alternate save: ") + basenameOf(path));
	return true;
}

bool importSharkportFile(AppRuntime& app, const std::string& path) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl || path.empty()) {
		return false;
	}
#ifdef M_CORE_GBA
	if (app.core->platform(app.core) != mPLATFORM_GBA) {
		showOsdToast(app, "GameShark saves are only supported for GBA games", true);
		return false;
	}
	struct VFile* vf = VFileOpen(path.c_str(), O_RDONLY);
	if (!vf) {
		showOsdToast(app, "Failed to open GameShark save: " + basenameOf(path), true);
		return false;
	}

	mCoreThreadInterrupt(&app.thread);
	struct GBA* gba = (struct GBA*) app.core->board;
	bool ok = GBASavedataImportSharkPort(gba, vf, false);
	if (!ok) {
		vf->seek(vf, 0, SEEK_SET);
		ok = GBASavedataImportGSV(gba, vf, false);
	}
	vf->close(vf);
	if (ok) {
		mCoreThreadRunAheadMarkDirty(&app.thread);
	}
	mCoreThreadContinue(&app.thread);

	showOsdToast(app, ok ? ("Imported GameShark save: " + basenameOf(path))
	                     : ("Invalid GameShark save: " + basenameOf(path)), !ok);
	return ok;
#else
	(void) path;
	return false;
#endif
}

bool exportSharkportFile(AppRuntime& app, const std::string& path) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl || path.empty()) {
		return false;
	}
#ifdef M_CORE_GBA
	if (app.core->platform(app.core) != mPLATFORM_GBA) {
		showOsdToast(app, "GameShark saves are only supported for GBA games", true);
		return false;
	}
	struct VFile* vf = VFileOpen(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
	if (!vf) {
		showOsdToast(app, "Failed to create GameShark save: " + basenameOf(path), true);
		return false;
	}

	mCoreThreadInterrupt(&app.thread);
	bool ok = GBASavedataExportSharkPort((const struct GBA*) app.core->board, vf);
	vf->close(vf);
	mCoreThreadContinue(&app.thread);

	showOsdToast(app, ok ? ("Exported GameShark save: " + basenameOf(path))
	                     : ("Failed to export GameShark save: " + basenameOf(path)), !ok);
	return ok;
#else
	(void) path;
	return false;
#endif
}

bool loadPatchFile(AppRuntime& app, const std::string& path) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl || path.empty()) {
		return false;
	}
	struct VFile* vf = VFileOpen(path.c_str(), O_RDONLY);
	if (!vf) {
		showOsdToast(app, "Failed to open patch: " + basenameOf(path), true);
		return false;
	}

	mCoreThreadInterrupt(&app.thread);
	bool ok = app.core->loadPatch(app.core, vf);
	vf->close(vf);
	if (ok && app.secondary) {
		struct VFile* secVf = VFileOpen(path.c_str(), O_RDONLY);
		if (secVf) {
			app.secondary->loadPatch(app.secondary, secVf);
			secVf->close(secVf);
		}
	}
	if (ok) {
		app.romPatched = true;
		mCoreThreadRunAheadMarkDirty(&app.thread);
		app.hasPrevUploadFrame = false;
		clearVideoLayerPlacementOffsets(app);
	}
	mCoreThreadContinue(&app.thread);

	if (ok) {
		mCoreThreadReset(&app.thread);
		showOsdToast(app, "Loaded patch: " + basenameOf(path));
	} else {
		showOsdToast(app, "Failed to apply patch: " + basenameOf(path), true);
	}
	return ok;
}

bool startBiosSession(AppRuntime& app, const std::string& biosPathOverride) {
#ifdef M_CORE_GBA
	if (app.state == SESSION_NETPLAY_CONNECTING) {
		return false;
	}
	std::string biosPath = trimStr(biosPathOverride.empty() ? app.settings.biosPath : biosPathOverride);
	if (biosPath.empty()) {
		setErrorBanner(app, "Select a GBA BIOS file first.");
		return false;
	}
	struct VFile* vf = VFileOpen(biosPath.c_str(), O_RDONLY);
	if (!vf) {
		if (app.state == SESSION_RUNNING) {
			showOsdToast(app, "Could not open BIOS file: " + basenameOf(biosPath), true);
		} else {
			setErrorBanner(app, "Could not open BIOS file: " + biosPath);
		}
		return false;
	}

	if (!GBAIsBIOS(vf)) {
		vf->close(vf);
		if (app.state == SESSION_RUNNING) {
			showOsdToast(app, "Invalid GBA BIOS file: " + basenameOf(biosPath), true);
		} else {
			setErrorBanner(app, "Invalid GBA BIOS file: " + biosPath);
		}
		return false;
	}
	vf->seek(vf, 0, SEEK_SET);

	if (app.state == SESSION_RUNNING) {
		stopSession(app, false);
	}

	struct mCore* core = GBACoreCreate();
	if (!core) {
		vf->close(vf);
		setErrorBanner(app, "Failed to create GBA core.");
		return false;
	}
	if (!core->init(core)) {
		vf->close(vf);
		free(core);
		setErrorBanner(app, "Failed to initialize GBA core.");
		return false;
	}

	app.core = core;
	app.isNetplay = false;
	initBaseOpts(&app.baseOpts);
	mInputMapInit(&core->inputMap, &GBAInputInfo);
	syncCoreConfigFromSettings(app);
	applyAppConfigToCore(app, core, nullptr);
	mCoreConfigSetOverrideIntValue(&core->config, "useBios", 1);
	mCoreConfigSetOverrideIntValue(&core->config, "skipBios", 0);
	if (!core->loadBIOS(core, vf, 0)) {
		vf->close(vf);
		mInputMapDeinit(&core->inputMap);
		mCoreConfigDeinit(&core->config);
		core->deinit(core);
		app.core = nullptr;
		setErrorBanner(app, "Failed to load GBA BIOS file.");
		return false;
	}

	std::string dir = dirnameOf(biosPath);
	if (!dir.empty()) {
		struct VDir* baseDir = VDirOpen(dir.c_str());
		if (baseDir) {
			mDirectorySetAttachBase(&core->dirs, baseDir);
		}
	}
	std::string base = basenameOf(biosPath);
	size_t dot = base.find_last_of('.');
	if (dot != std::string::npos) {
		base = base.substr(0, dot);
	}
	snprintf(core->dirs.baseName, sizeof(core->dirs.baseName), "%s", base.c_str());

	app.settings.biosPath = biosPath;
	snprintf(app.bufBios, sizeof(app.bufBios), "%s", biosPath.c_str());

	if (!startPreparedSinglePlayerCore(app, core, "GBA BIOS", biosPath, true, nullptr)) {
		return false;
	}
	saveAppConfig(app);
	showOsdToast(app, "Booted GBA BIOS");
	return true;
#else
	(void) app;
	(void) biosPathOverride;
	return false;
#endif
}

bool replaceRomFile(AppRuntime& app, const std::string& path) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl || path.empty()) {
		return false;
	}

	enum mPlatform curPlat = app.core->platform(app.core);
	struct mCore* probe = mCoreFind(path.c_str());
	if (!probe) {
		showOsdToast(app, "Invalid ROM file: " + basenameOf(path), true);
		return false;
	}
	enum mPlatform newPlat = probe->platform(probe);
	free(probe);
	if (newPlat != curPlat) {
		showOsdToast(app, "Replacement ROM must match current platform", true);
		return false;
	}

	mCoreThreadInterrupt(&app.thread);
	mDirectorySetDetachBase(&app.core->dirs);
	bool ok = mCoreLoadFile(app.core, path.c_str());
	if (ok) {
		if (app.secondary) {
			mDirectorySetDetachBase(&app.secondary->dirs);
			mCoreLoadFile(app.secondary, path.c_str());
		}
		mCoreThreadRunAheadMarkDirty(&app.thread);
	}
	mCoreThreadContinue(&app.thread);

	if (!ok) {
		showOsdToast(app, "Failed to replace ROM: " + basenameOf(path), true);
		return false;
	}

	app.activeRomPath = path;
	app.activeRomName = basenameOf(path);
	app.isBiosSession = false;
	app.romPatched = false;
	app.hasPrevUploadFrame = false;
	std::string title = "rbGBA - " + app.activeRomName;
	SDL_SetWindowTitle(app.window, title.c_str());
	addRecentRom(app.settings, path);
	saveAppConfig(app);
	showOsdToast(app, "Replaced ROM: " + app.activeRomName);
	return true;
}

void yankGamePak(AppRuntime& app) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl) {
		return;
	}
	mCoreThreadInterrupt(&app.thread);
	enum mPlatform plat = app.core->platform(app.core);
	switch (plat) {
#ifdef M_CORE_GBA
	case mPLATFORM_GBA:
		GBAYankROM((struct GBA*) app.core->board);
		if (app.secondary && app.secondary->platform(app.secondary) == mPLATFORM_GBA) {
			GBAYankROM((struct GBA*) app.secondary->board);
		}
		break;
#endif
#ifdef M_CORE_GB
	case mPLATFORM_GB:
		GBYankROM((struct GB*) app.core->board);
		if (app.secondary && app.secondary->platform(app.secondary) == mPLATFORM_GB) {
			GBYankROM((struct GB*) app.secondary->board);
		}
		break;
#endif
	default:
		break;
	}
	mCoreThreadRunAheadMarkDirty(&app.thread);
	app.hasPrevUploadFrame = false;
	mCoreThreadContinue(&app.thread);
	showOsdToast(app, "Game Pak yanked");
}

static void formatHexBytes(const uint8_t* bytes, size_t len, std::string& out) {
	bool any = false;
	for (size_t i = 0; i < len; ++i) {
		if (bytes[i] != 0) {
			any = true;
			break;
		}
	}
	if (!any) {
		out = "(unknown)";
		return;
	}
	char buf[128];
	size_t pos = 0;
	for (size_t i = 0; i < len && pos + 2 < sizeof(buf); ++i) {
		snprintf(buf + pos, sizeof(buf) - pos, "%02x", bytes[i]);
		pos += 2;
	}
	out.assign(buf, pos);
}

void openRomInfoWindow(AppRuntime& app) {
	if (app.state != SESSION_RUNNING || !app.core || !app.thread.impl) {
		return;
	}

	mCoreThreadInterrupt(&app.thread);
	struct mGameInfo info;
	memset(&info, 0, sizeof(info));
	app.core->getGameInfo(app.core, &info);

	uint32_t crc32 = 0;
	uint8_t md5[16] = {};
	uint8_t sha1[20] = {};
	app.core->checksum(app.core, &crc32, mCHECKSUM_CRC32);
	app.core->checksum(app.core, md5, mCHECKSUM_MD5);
	app.core->checksum(app.core, sha1, mCHECKSUM_SHA1);
	size_t romSize = app.core->romSize(app.core);
	enum mPlatform plat = app.core->platform(app.core);

	std::string defaultSave;
	if (!app.activeSavePath.empty()) {
		defaultSave = app.activeSavePath;
	} else if (app.core->dirs.baseName[0]) {
		const char* saveDir = app.core->opts.savegamePath;
		if (saveDir && saveDir[0]) {
			defaultSave = std::string(saveDir) + PATH_SEP + app.core->dirs.baseName + ".sav";
		} else if (!app.activeRomPath.empty()) {
			std::string d = dirnameOf(app.activeRomPath);
			defaultSave = (d.empty() ? std::string() : (d + PATH_SEP)) + app.core->dirs.baseName + ".sav";
		}
	}
	mCoreThreadContinue(&app.thread);

	RomInfoSnapshot& r = app.romInfo;
	r = RomInfoSnapshot();
	r.platform = (plat == mPLATFORM_GBA) ? "Game Boy Advance" : ((plat == mPLATFORM_GB) ? "Game Boy / Color" : "Unknown");
	r.title = info.title[0] ? info.title : "(none)";
	r.code = info.code[0] ? info.code : "(unknown)";
	r.maker = info.maker[0] ? info.maker : "(unknown)";
	r.version = (int) info.version;
	r.romSize = romSize;
	if (crc32) {
		char crcBuf[16];
		snprintf(crcBuf, sizeof(crcBuf), "%08x", crc32);
		r.crc32 = crcBuf;
	} else {
		r.crc32 = "(unknown)";
	}
	formatHexBytes(md5, sizeof(md5), r.md5);
	formatHexBytes(sha1, sizeof(sha1), r.sha1);
	r.romPath = app.activeRomPath.empty() ? "(unknown)" : app.activeRomPath;
	r.savePath = defaultSave.empty() ? "(unknown)" : defaultSave;
	r.patched = app.romPatched;
	app.showRomInfoWindow = true;
}

void renderRomInfoWindow(AppRuntime& app) {
	if (!app.showRomInfoWindow) {
		return;
	}
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowSize(ImVec2(std::min(560.0f, vp->WorkSize.x * 0.9f), 0.0f), ImGuiCond_Appearing);
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	if (ImGui::Begin("ROM Info", &app.showRomInfoWindow, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
		const RomInfoSnapshot& r = app.romInfo;
		if (ImGui::BeginTable("RomInfoTable", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
			ImGui::TableSetupColumn("Field", ImGuiTableColumnFlags_WidthFixed, 110.0f);
			ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

			auto row = [](const char* k, const char* v) {
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::TextDisabled("%s", k);
				ImGui::TableNextColumn();
				ImGui::TextWrapped("%s", v);
			};

			char verBuf[16];
			snprintf(verBuf, sizeof(verBuf), "%d", r.version);
			char sizeBuf[48];
			snprintf(sizeBuf, sizeof(sizeBuf), "%zu bytes", r.romSize);

			row("Platform", r.platform.c_str());
			row("Title", r.title.c_str());
			row("Game Code", r.code.c_str());
			row("Maker", r.maker.c_str());
			row("Version", verBuf);
			row("File Size", sizeBuf);
			row("CRC32", r.crc32.c_str());
			row("MD5", r.md5.c_str());
			row("SHA-1", r.sha1.c_str());
			row("Patched", r.patched ? "Yes" : "No");
			row("ROM Path", r.romPath.c_str());
			row("Save Path", r.savePath.c_str());
			ImGui::EndTable();
		}
		ImGui::Spacing();
		if (ImGui::Button("Copy All", ImVec2(110.0f, 0.0f))) {
			char verBuf[16];
			snprintf(verBuf, sizeof(verBuf), "%d", r.version);
			char sizeBuf[48];
			snprintf(sizeBuf, sizeof(sizeBuf), "%zu bytes", r.romSize);
			std::string text = std::string("Platform: ") + r.platform +
			                   "\nTitle: " + r.title +
			                   "\nGame Code: " + r.code +
			                   "\nMaker: " + r.maker +
			                   "\nVersion: " + verBuf +
			                   "\nFile Size: " + sizeBuf +
			                   "\nCRC32: " + r.crc32 +
			                   "\nMD5: " + r.md5 +
			                   "\nSHA-1: " + r.sha1 +
			                   "\nPatched: " + (r.patched ? "Yes" : "No") +
			                   "\nROM Path: " + r.romPath +
			                   "\nSave Path: " + r.savePath;
			ImGui::SetClipboardText(text.c_str());
			showOsdToast(app, "Copied ROM info to clipboard");
		}
		ImGui::SameLine();
		if (ImGui::Button("Close", ImVec2(110.0f, 0.0f))) {
			app.showRomInfoWindow = false;
		}
	}
	ImGui::End();
}

static void pauseAfterFrameCb(struct mCoreThread* ctx) {
	ctx->frameCallback = nullptr;
	mCoreThreadPauseFromThread(ctx);
}

void frameAdvanceSession(AppRuntime& app) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl) {
		return;
	}
	setFastForwardHeld(app, false);
	setRewindingHeld(app, false);
	mCoreThreadPause(&app.thread);
	app.thread.frameCallback = pauseAfterFrameCb;
	mCoreThreadUnpause(&app.thread);
}

void applyFastForwardState(AppRuntime& app, bool flushAudio) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl) {
		return;
	}
	bool active = app.fastForwardHeld || app.fastForwardToggled;
	struct mCoreSync* sync = &app.thread.impl->sync;
	float baseFps = (app.baseFpsTarget > 0.0f) ? app.baseFpsTarget : 60.0f;

	mCoreSyncLockAudio(sync);
	if (active) {
		if (app.settings.fastForwardRatio > 0.0f) {
			sync->fpsTarget = baseFps * app.settings.fastForwardRatio;
			sync->audioWait = true;
		} else {
			sync->fpsTarget = baseFps;
			sync->audioWait = false;
		}
	} else {
		sync->fpsTarget = baseFps;
		sync->audioWait = app.core->opts.audioSync;
		if (flushAudio) {
			struct mAudioBuffer* audioBuf = app.core->getAudioBuffer(app.core);
			if (audioBuf) {
				mAudioBufferClear(audioBuf);
			}
		}
	}
	mCoreSyncConsumeAudio(sync);
	mCoreSyncSetVideoSync(sync, active ? false : app.core->opts.videoSync);
	applyAudioVolume(app);
}

void setFastForwardHeld(AppRuntime& app, bool held) {
	if (app.fastForwardHeld == held) {
		return;
	}
	bool wasActive = app.fastForwardHeld || app.fastForwardToggled;
	app.fastForwardHeld = held;
	bool nowActive = app.fastForwardHeld || app.fastForwardToggled;
	applyFastForwardState(app, wasActive && !nowActive);
}

void setFastForwardToggled(AppRuntime& app, bool toggled) {
	if (app.fastForwardToggled == toggled) {
		return;
	}
	bool wasActive = app.fastForwardHeld || app.fastForwardToggled;
	app.fastForwardToggled = toggled;
	bool nowActive = app.fastForwardHeld || app.fastForwardToggled;
	applyFastForwardState(app, wasActive && !nowActive);
	if (app.state == SESSION_RUNNING && !app.isNetplay) {
		if (toggled) {
			if (app.settings.fastForwardRatio > 0.0f) {
				char msg[48];
				snprintf(msg, sizeof(msg), "Fast Forward: %.0fx", app.settings.fastForwardRatio);
				showOsdToast(app, msg);
			} else {
				showOsdToast(app, "Fast Forward: Unbounded");
			}
		} else {
			showOsdToast(app, "Fast Forward: Off");
		}
	}
}

void setFastForwardRatio(AppRuntime& app, float ratio) {
	if (ratio <= 0.0f) {
		app.settings.fastForwardRatio = -1.0f;
	} else {
		app.settings.fastForwardRatio = std::max(2.0f, std::min(10.0f, ratio));
	}
	saveAppConfig(app);
	if (app.state == SESSION_RUNNING && !app.isNetplay) {
		applyFastForwardState(app, false);
		if (app.settings.fastForwardRatio > 0.0f) {
			char msg[48];
			snprintf(msg, sizeof(msg), "Fast Forward Speed: %.0fx", app.settings.fastForwardRatio);
			showOsdToast(app, msg);
		} else {
			showOsdToast(app, "Fast Forward Speed: Unbounded");
		}
	}
}

void setRewindingHeld(AppRuntime& app, bool held) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl) {
		app.rewindingHeld = false;
		return;
	}
	if (!app.settings.rewindEnable) {
		app.rewindingHeld = false;
		if (held) {
			showOsdToast(app, "Rewind is disabled", true);
		}
		return;
	}
	if (app.rewindingHeld == held) {
		return;
	}
	if (held && mCoreThreadIsPaused(&app.thread)) {
		mCoreThreadUnpause(&app.thread);
	}
	app.rewindingHeld = held;
	mCoreThreadSetRewinding(&app.thread, held);
}

static void pauseAfterRewindStepCb(struct mCoreThread* ctx) {
	ctx->frameCallback = nullptr;
	ctx->core->opts.rewindEnable = true;
	mCoreThreadPauseFromThread(ctx);
}

bool rewindStepBack(AppRuntime& app, int states) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl) {
		return false;
	}
	if (!app.settings.rewindEnable) {
		showOsdToast(app, "Rewind is disabled", true);
		return false;
	}
	bool wasPaused = mCoreThreadIsPaused(&app.thread);
	if (wasPaused) {
		mCoreThreadPause(&app.thread);
	}
	unsigned count = (states > 0) ? (unsigned) states : (unsigned) INT_MAX;
	mCoreThreadInterrupt(&app.thread);
	bool ok = mCoreRewindRestore(&app.thread.impl->rewind, app.core, count);
	if (ok) {
		mCoreThreadRunAheadMarkDirty(&app.thread);
		app.forceFrameRefresh = true;
		app.hasPrevUploadFrame = false;
		if (wasPaused) {
			app.core->opts.rewindEnable = false;
			app.thread.frameCallback = pauseAfterRewindStepCb;
		}
	}
	mCoreThreadContinue(&app.thread);
	if (ok && wasPaused) {
		mCoreThreadUnpause(&app.thread);
	}

	if (!ok) {
		showOsdToast(app, "Rewind buffer empty", true);
	} else if (states == 0) {
		showOsdToast(app, "Rewound to start");
	} else {
		showOsdToast(app, "Stepped back");
	}
	return ok;
}

void applyRewindSettings(AppRuntime& app) {
	app.settings.rewindBufferCapacity = std::max(60, std::min(36000, app.settings.rewindBufferCapacity));
	app.settings.rewindBufferInterval = std::max(1, std::min(60, app.settings.rewindBufferInterval));
	saveAppConfig(app);
	if (app.state == SESSION_RUNNING && app.core && app.thread.impl && !app.isNetplay) {
		setRewindingHeld(app, false);
		mCoreThreadInterrupt(&app.thread);
		app.core->opts.rewindEnable = app.settings.rewindEnable;
		app.core->opts.rewindBufferCapacity = app.settings.rewindBufferCapacity;
		app.core->opts.rewindBufferInterval = app.settings.rewindBufferInterval;
		mCoreRewindContextDeinit(&app.thread.impl->rewind);
		mCoreThreadRewindParamsChanged(&app.thread);
		mCoreThreadContinue(&app.thread);
	}
}

uint8_t solarLevelToRawLuminance(int level) {
	int clamped = std::max(0, std::min(10, level));
#ifdef M_CORE_GBA
	int value = 0x16;
	if (clamped > 0) {
		value += GBA_LUX_LEVELS[clamped - 1];
	}
	return (uint8_t) value;
#else
	(void) clamped;
	return 0x16;
#endif
}

#ifdef M_CORE_GBA
static void solarSampleCb(struct GBALuminanceSource* context) {
	(void) context;
}

static uint8_t solarReadCb(struct GBALuminanceSource* context) {
	SolarSensorDriver* drv = (SolarSensorDriver*) context;
	return drv->value.load(std::memory_order_relaxed);
}
#endif

void initSolarSensor(AppRuntime& app) {
#ifdef M_CORE_GBA
	app.solarSensor.d.sample = solarSampleCb;
	app.solarSensor.d.readLuminance = solarReadCb;
	int clamped = std::max(0, std::min(10, app.settings.solarLevel));
	app.solarSensor.value.store((uint8_t) (0xFF - solarLevelToRawLuminance(clamped)), std::memory_order_relaxed);
#else
	(void) app;
#endif
}

void attachSolarSensor(AppRuntime& app, struct mCore* core) {
#ifdef M_CORE_GBA
	if (core && core->platform(core) == mPLATFORM_GBA) {
		core->setPeripheral(core, mPERIPH_GBA_LUMINANCE, &app.solarSensor.d);
	}
#else
	(void) app;
	(void) core;
#endif
}

void setSolarLevel(AppRuntime& app, int level, bool notify) {
	int clamped = std::max(0, std::min(10, level));
	app.settings.solarLevel = clamped;
#ifdef M_CORE_GBA
	app.solarSensor.value.store((uint8_t) (0xFF - solarLevelToRawLuminance(clamped)), std::memory_order_relaxed);
#endif
	if (app.state == SESSION_RUNNING && app.thread.impl && !app.isNetplay) {
		mCoreThreadRunAheadMarkDirty(&app.thread);
	}
	saveAppConfig(app);
	if (notify && app.state == SESSION_RUNNING) {
		char msg[48];
		snprintf(msg, sizeof(msg), "Solar Sensor: Level %d/10", clamped);
		showOsdToast(app, msg);
	}
}

uint16_t computeAutofireKeys(uint16_t polledKeys, const bool enabled[GBA_KEY_MAX], uint16_t pulseMask, bool onlyWhenHeld) {
	uint16_t result = 0;
	for (int k = 0; k < GBA_KEY_MAX; ++k) {
		uint16_t bit = (uint16_t) (1u << k);
		bool held = (polledKeys & bit) != 0;
		if (!enabled[k]) {
			if (held) {
				result |= bit;
			}
		} else if (onlyWhenHeld) {
			if (held && (pulseMask & bit) != 0) {
				result |= bit;
			}
		} else {
			if (held || (pulseMask & bit) != 0) {
				result |= bit;
			}
		}
	}
	return result;
}

void tickAutofireFrame(AppRuntime& app) {
	int threshold = std::max(1, std::min(10, app.settings.autofireThreshold));
	uint16_t mask = 0;
	for (int k = 0; k < GBA_KEY_MAX; ++k) {
		if (!app.autofireEnabled[k]) {
			app.autofireCounter[k] = 0;
			continue;
		}
		++app.autofireCounter[k];
		if (app.autofireCounter[k] >= 2 * threshold) {
			app.autofireCounter[k] = 0;
		} else if (app.autofireCounter[k] >= threshold) {
			mask |= (uint16_t) (1u << k);
		}
	}
	app.autofirePulseMask = mask;
}

void clearAllAutofire(AppRuntime& app) {
	for (int k = 0; k < GBA_KEY_MAX; ++k) {
		app.autofireEnabled[k] = false;
		app.autofireCounter[k] = 0;
	}
	app.autofirePulseMask = 0;
}

bool hasAnyAutofireEnabled(const AppRuntime& app) {
	for (int k = 0; k < GBA_KEY_MAX; ++k) {
		if (app.autofireEnabled[k]) {
			return true;
		}
	}
	return false;
}

void renderAutofireWindow(AppRuntime& app) {
	if (!app.showAutofireWindow) {
		return;
	}
	static const struct {
		GBAKey key;
		const char* label;
	} kButtons[] = {
		{GBA_KEY_A, "A"},
		{GBA_KEY_B, "B"},
		{GBA_KEY_L, "L"},
		{GBA_KEY_R, "R"},
		{GBA_KEY_START, "Start"},
		{GBA_KEY_SELECT, "Select"},
		{GBA_KEY_UP, "Up"},
		{GBA_KEY_DOWN, "Down"},
		{GBA_KEY_LEFT, "Left"},
		{GBA_KEY_RIGHT, "Right"}
	};

	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowSize(ImVec2(std::min(420.0f, vp->WorkSize.x * 0.9f), 0.0f), ImGuiCond_Appearing);
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	if (ImGui::Begin("Autofire", &app.showAutofireWindow, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
		ImGui::TextUnformatted("Enable rapid-fire per button:");
		if (ImGui::BeginTable("AutofireGrid", 2, ImGuiTableFlags_SizingStretchSame)) {
			for (size_t i = 0; i < sizeof(kButtons) / sizeof(kButtons[0]); ++i) {
				if ((i % 2) == 0) {
					ImGui::TableNextRow();
				}
				ImGui::TableNextColumn();
				GBAKey k = kButtons[i].key;
				if (ImGui::Checkbox(kButtons[i].label, &app.autofireEnabled[k])) {
					app.autofireCounter[k] = 0;
					app.autofirePulseMask &= (uint16_t) ~(1u << k);
				}
			}
			ImGui::EndTable();
		}

		ImGui::Separator();
		int threshold = app.settings.autofireThreshold;
		if (ImGui::SliderInt("Frames / Toggle", &threshold, 1, 10, "%d")) {
			app.settings.autofireThreshold = threshold;
		}
		if (ImGui::IsItemDeactivatedAfterEdit()) {
			saveAppConfig(app);
		}
		ImGui::TextDisabled("Approx. %.1f presses/sec at 60 FPS", 30.0 / (double) std::max(1, app.settings.autofireThreshold));

		if (ImGui::Checkbox("Only autofire while button is held", &app.settings.autofireOnlyWhenHeld)) {
			saveAppConfig(app);
		}

		ImGui::Spacing();
		if (ImGui::Button("Clear All", ImVec2(110.0f, 0.0f))) {
			clearAllAutofire(app);
		}
		ImGui::SameLine();
		if (ImGui::Button("Close", ImVec2(110.0f, 0.0f))) {
			app.showAutofireWindow = false;
		}
	}
	ImGui::End();
}

} // namespace ui
} // namespace rbgba
