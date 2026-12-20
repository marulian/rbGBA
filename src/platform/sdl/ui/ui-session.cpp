/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "ui-state.h"

#include <mgba/core/cheats.h>
#include <mgba/core/serialize.h>
#include <mgba/core/sync.h>
#include <mgba/internal/gba/input.h>
#include <mgba-util/vfs.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace rbgba {
namespace ui {

bool isEffectivelyMuted(const AppRuntime& app) {
	return app.settings.muted ||
	       (app.settings.fastForwardMute && !app.isNetplay && (app.fastForwardHeld || app.fastForwardToggled)) ||
	       (app.settings.muteOnFocusLost && !app.windowFocused) ||
	       (app.settings.muteOnMinimize && app.windowMinimized);
}

void applyAudioVolume(AppRuntime& app) {
	int vol = (app.settings.volume * 0x100 + 50) / 100;
	if (vol < 0) {
		vol = 0;
	} else if (vol > 0x100) {
		vol = 0x100;
	}
	mSDLSetAudioVolume(&app.audio, vol);
	mSDLSetAudioMuted(&app.audio, isEffectivelyMuted(app));
}

void ensureVideoBuffers(AppRuntime& app, unsigned w, unsigned h) {
	if (w == 0 || h == 0) {
		return;
	}
	if (app.outputBuffer && app.gameW == w && app.gameH == h) {
		return;
	}
	free(app.outputBuffer);
	free(app.uploadBuffer);
	free(app.prevUploadBuffer);
	app.gameW = w;
	app.gameH = h;
	app.outputBufferStride = w;
	app.outputBuffer = (mColor*) calloc((size_t) w * h, sizeof(mColor));
	app.uploadBuffer = (uint32_t*) calloc((size_t) w * h, sizeof(uint32_t));
	app.prevUploadBuffer = (uint32_t*) calloc((size_t) w * h, sizeof(uint32_t));
	app.hasPrevUploadFrame = false;

	if (app.core) {
		if (app.state == SESSION_RUNNING && app.thread.impl) {
			mCoreThreadSetVideoBuffer(&app.thread, app.outputBuffer, app.outputBufferStride);
		} else {
			app.core->setVideoBuffer(app.core, app.outputBuffer, app.outputBufferStride);
		}
	}
	for (int i = 0; i < mCORE_NETPLAY_MAX_PLAYERS; ++i) {
		if (app.auxCores[i] && app.auxCores[i] != app.core) {
			app.auxCores[i]->setVideoBuffer(app.auxCores[i], app.outputBuffer, app.outputBufferStride);
		}
		if (app.raCores[i]) {
			app.raCores[i]->setVideoBuffer(app.raCores[i], app.outputBuffer, app.outputBufferStride);
		}
	}
	if (app.secondary) {
		app.secondary->setVideoBuffer(app.secondary, app.outputBuffer, app.outputBufferStride);
	}

	glBindTexture(GL_TEXTURE_2D, app.gameTex);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei) w, (GLsizei) h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
	app.texW = (int) w;
	app.texH = (int) h;
	notifyShaderVideoSizeChanged(app, (int) w, (int) h);
}

void uploadGameFrame(AppRuntime& app) {
	if (!app.outputBuffer || !app.uploadBuffer || app.gameW == 0 || app.gameH == 0) {
		return;
	}
	const size_t w = app.gameW;
	const size_t h = app.gameH;
	bool blend = app.settings.interframeBlending && app.prevUploadBuffer && app.hasPrevUploadFrame;
	for (size_t y = 0; y < h; ++y) {
		const mColor* src = app.outputBuffer + y * app.outputBufferStride;
		uint32_t* dst = app.uploadBuffer + y * w;
		uint32_t* prev = app.prevUploadBuffer ? (app.prevUploadBuffer + y * w) : nullptr;
		for (size_t x = 0; x < w; ++x) {
#ifdef COLOR_16_BIT
			uint32_t c = src[x];
			uint32_t r = M_R8(c);
			uint32_t g = M_G8(c);
			uint32_t b = M_B8(c);
			uint32_t cur = 0xFF000000u | (b << 16) | (g << 8) | r;
#else
			uint32_t cur = (uint32_t) src[x] | 0xFF000000u;
#endif
			dst[x] = blend ? blendRgbaPixel(cur, prev[x]) : cur;
			if (prev) {
				prev[x] = cur;
			}
		}
	}
	app.hasPrevUploadFrame = true;
	if (isShaderPipelineActive(app)) {
		uploadShaderGameFrame(app, app.uploadBuffer, (int) w, (int) h);
	} else {
		glBindTexture(GL_TEXTURE_2D, app.gameTex);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei) w, (GLsizei) h, GL_RGBA, GL_UNSIGNED_BYTE, app.uploadBuffer);
	}
}

static struct mCore* createNetplayAuxCore(AppRuntime& app, const char* romPath) {
	struct mCore* core = mCoreFind(romPath);
	if (!core) {
		return nullptr;
	}
	if (core->platform(core) != mPLATFORM_GBA || !core->init(core)) {
		free(core);
		return nullptr;
	}
	applyNetplayConfigSnapshotToCore(app.npParams, core);
	if (!mCoreLoadFile(core, romPath)) {
		mCoreConfigDeinit(&core->config);
		core->deinit(core);
		return nullptr;
	}
	core->setVideoBuffer(core, app.outputBuffer, app.outputBufferStride);
	core->reset(core);
	return core;
}

static void destroyAuxCore(struct mCore** corePtr) {
	if (corePtr && *corePtr) {
		struct mCore* core = *corePtr;
		core->unloadROM(core);
		mCoreConfigDeinit(&core->config);
		core->deinit(core);
		*corePtr = nullptr;
	}
}

void syncPlayerJoystick(AppRuntime& app) {
	if (app.state != SESSION_RUNNING && !app.core) {
		return;
	}
	struct SDL_JoystickCombo* selected = rbgba::findSelectedJoystickCombo(app.settings.input, &app.events);
	if (selected) {
		app.player.joystick = selected;
	}
}

static void attachPlayerToCore(AppRuntime& app) {
	memset(&app.player, 0, sizeof(app.player));
	app.player.bindings = &app.core->inputMap;
	app.player.window = app.window;
	app.player.fullscreen = app.fullscreen;
	mSDLEventsLoadConfig(&app.events, mCoreConfigGetInput(&app.core->config));
	mSDLAttachPlayer(&app.events, &app.player, -1);
	syncPlayerJoystick(app);
	app.core->setPeripheral(app.core, mPERIPH_RUMBLE, app.settings.enableRumble ? &app.player.rumble.d.d : nullptr);
	app.lastAppliedKeys = 0;
	app.hasAppliedKeys = false;
}

static void cleanupSessionCores(AppRuntime& app) {
	if (app.netplayCtxInit) {
		mCoreNetplayDeinit(&app.netplayCtx);
		app.netplayCtxInit = false;
	}
	for (int i = 0; i < mCORE_NETPLAY_MAX_PLAYERS; ++i) {
		destroyAuxCore(&app.raCores[i]);
		if (app.auxCores[i] && app.auxCores[i] != app.core) {
			destroyAuxCore(&app.auxCores[i]);
		}
		app.auxCores[i] = nullptr;
	}
	if (app.secondary) {
		app.secondary->unloadROM(app.secondary);
		mCoreConfigDeinit(&app.secondary->config);
		app.secondary->deinit(app.secondary);
		app.secondary = nullptr;
	}
	if (app.core) {
		app.core->unloadROM(app.core);
		mInputMapDeinit(&app.core->inputMap);
		mCoreConfigDeinit(&app.core->config);
		app.core->deinit(app.core);
		app.core = nullptr;
	}
	free(app.outputBuffer);
	app.outputBuffer = nullptr;
	free(app.uploadBuffer);
	app.uploadBuffer = nullptr;
	free(app.prevUploadBuffer);
	app.prevUploadBuffer = nullptr;
	app.hasPrevUploadFrame = false;
	app.outputBufferStride = 0;
	app.gameW = 0;
	app.gameH = 0;
}

void stopSession(AppRuntime& app, bool fromCoreExit) {
	if (app.state == SESSION_NETPLAY_CONNECTING) {
		app.handshakeAbort = true;
		if (app.handshakeThreadActive) {
			ThreadJoin(&app.handshakeThread);
			app.handshakeThreadActive = false;
		}
		cleanupSessionCores(app);
		app.isNetplay = false;
		app.state = SESSION_IDLE;
		SDL_SetWindowTitle(app.window, "rbGBA");
		return;
	}

	if (app.state != SESSION_RUNNING) {
		return;
	}

	bool crashed = mCoreThreadHasCrashed(&app.thread);
	if (!fromCoreExit) {
		mCoreThreadEnd(&app.thread);
	}
	mSDLResumeScreensaver(&app.events);
	mSDLSetScreensaverSuspendable(&app.events, false);
	mCoreThreadJoin(&app.thread);

	mSDLPauseAudio(&app.audio);
	unsigned audioUnderruns = app.audio.underruns;
	mSDLDeinitAudio(&app.audio);
	memset(&app.audio, 0, sizeof(app.audio));
	mSDLDetachPlayer(&app.events, &app.player);

	if (app.isNetplay && app.netplayCtxInit) {
		if (app.netplayCtx.disconnected && app.netplayCtx.errorMessage[0]) {
			setErrorBanner(app, std::string("Netplay disconnected: ") + app.netplayCtx.errorMessage);
		} else if (fromCoreExit) {
			setInfoBanner(app, "Netplay session ended.");
		}
		printf("Netplay stats: players=%d slot=%d frames=%u rollbacks=%llu (%llu frames) desyncs=%llu stalls=%llu audioUnderruns=%u\n",
		       app.netplayCtx.numPlayers,
		       app.netplayCtx.localPlayer,
		       app.netplayCtx.multi.frame,
		       (unsigned long long) app.netplayCtx.rollbackCount,
		       (unsigned long long) app.netplayCtx.rollbackFramesTotal,
		       (unsigned long long) app.netplayCtx.desyncCount,
		       (unsigned long long) app.netplayCtx.stallsCount,
		       audioUnderruns);
	} else if (crashed) {
		setErrorBanner(app, "Emulation stopped because the game crashed.");
	}

	app.thread.runAheadSecondary = nullptr;
	app.thread.netplay = nullptr;
	memset(&app.thread, 0, sizeof(app.thread));

	cleanupSessionCores(app);
	clearSavestateUndoBuffers(app);
	closeSavestatePicker(app);
	destroySavestatePickerTextures(app);
	clearAllAutofire(app);
	resetAvChannelStates(app);
	app.showRomInfoWindow = false;
	app.showAutofireWindow = false;
	app.showLayerPlacementWindow = false;
	app.showCheatsWindow = false;
	app.showOverridesWindow = false;
	app.showSensorsWindow = false;
	app.hideMenuBar = false;
	app.hasPrevUploadFrame = false;
	resetShaderPipelineHistory(app);
	app.shader.frameUploaded = false;
	app.pausedByFocus = false;
	app.gamesharkButtonHeld = false;
	app.gamesharkWidgetHeld = false;
	app.selectedCheatSet = -1;
	app.cheatCodeType = 0;
	app.cheatSetNameBuf[0] = '\0';
	app.cheatRenameBuf[0] = '\0';
	app.cheatCodeBuf[0] = '\0';
	app.gbPalResetPending = false;
	app.isNetplay = false;
	app.state = SESSION_IDLE;
	app.activeRomName.clear();
	app.activeRomPath.clear();
	app.activeSavePath.clear();
	app.romPatched = false;
	app.isBiosSession = false;
	app.forceFrameRefresh = false;
	app.fastForwardHeld = false;
	app.fastForwardToggled = false;
	app.rewindingHeld = false;
	app.lastStateSlot = 1;
	app.osdToast.clear();
	app.osdToastUntilMs = 0;
	app.lastAppliedKeys = 0;
	app.hasAppliedKeys = false;
	SDL_SetWindowTitle(app.window, "rbGBA");
#ifndef __ANDROID__
	if (app.window && !app.isKmsOrHandheld) {
		SDL_SetWindowMinimumSize(app.window, 640, 440);
		if (!app.fullscreen) {
			int curW = 0, curH = 0;
			SDL_GetWindowSize(app.window, &curW, &curH);
			if (curW < 640 || curH < 440) {
				SDL_SetWindowSize(app.window, std::max(curW, 640), std::max(curH, 440));
			}
		}
	}
#endif
}

bool startPreparedSinglePlayerCore(AppRuntime& app, struct mCore* core, const std::string& displayName,
                                   const std::string& romPath, bool isBios, struct mArguments* cliArgs) {
	unsigned curW = 0, curH = 0;
	core->currentVideoSize(core, &curW, &curH);
	ensureVideoBuffers(app, curW, curH);

	if (!isBios && core->opts.runAheadFrames > 0) {
		const char* threadedVideoVal = mCoreConfigGetValue(&core->config, "threadedVideo");
		const char* flushScanlineVal = mCoreConfigGetValue(&core->config, "threadedVideo.flushScanline");
		char* savedThreadedVideo = threadedVideoVal ? strdup(threadedVideoVal) : nullptr;
		char* savedFlushScanline = flushScanlineVal ? strdup(flushScanlineVal) : nullptr;

		mCoreConfigSetOverrideIntValue(&core->config, "threadedVideo", 0);

		struct mCore* sec = mCoreCreate(core->platform(core));
		if (sec && sec->init(sec)) {
			mCoreInitConfig(sec, RBGBA_PORT);
			mCoreLoadForeignConfig(sec, &core->config);
			if (savedThreadedVideo) {
				mCoreConfigSetOverrideValue(&sec->config, "threadedVideo", savedThreadedVideo);
			}
			if (savedFlushScanline) {
				mCoreConfigSetOverrideValue(&sec->config, "threadedVideo.flushScanline", savedFlushScanline);
			}
			mCoreConfigSetOverrideIntValue(&sec->config, "cheatAutosave", 0);
			mCoreConfigSetOverrideIntValue(&sec->config, "frameskip", 0);

			if (mCoreLoadFile(sec, romPath.c_str())) {
				mCoreAutoloadPatch(sec);
				if (cliArgs) {
					mArgumentsApplyFileLoads(cliArgs, sec);
				}
				struct mCheatDevice* secCheats = sec->cheatDevice(sec);
				if (secCheats) {
					secCheats->autosave = false;
				}
				sec->setVideoBuffer(sec, app.outputBuffer, app.outputBufferStride);
				attachSolarSensor(app, sec);
				sec->reset(sec);
				app.secondary = sec;
			} else {
				mCoreConfigDeinit(&sec->config);
				sec->deinit(sec);
			}
		} else if (sec) {
			free(sec);
		}
		free(savedThreadedVideo);
		free(savedFlushScanline);
	}

	attachSolarSensor(app, core);
	attachPlayerToCore(app);

	memset(&app.thread, 0, sizeof(app.thread));
	app.thread.core = app.core;
	app.thread.logger.logger = &app.uiLogger.d;
	app.thread.runAheadSecondary = app.secondary;

	if (!mCoreThreadStart(&app.thread)) {
		mSDLDetachPlayer(&app.events, &app.player);
		cleanupSessionCores(app);
		setErrorBanner(app, "Could not start emulation thread.");
		return false;
	}

	app.baseFpsTarget = (app.thread.impl && app.thread.impl->sync.fpsTarget > 0.0f)
	    ? app.thread.impl->sync.fpsTarget
	    : 60.0f;

	memset(&app.audio, 0, sizeof(app.audio));
	app.audio.samples = app.core->opts.audioBuffers ? app.core->opts.audioBuffers : 1024;
	app.audio.sampleRate = app.core->opts.sampleRate ? app.core->opts.sampleRate : 44100;
	applyAudioVolume(app);
	if (!mSDLInitAudio(&app.audio, &app.thread)) {
		mCoreThreadEnd(&app.thread);
		mCoreThreadJoin(&app.thread);
		mSDLDetachPlayer(&app.events, &app.player);
		cleanupSessionCores(app);
		setErrorBanner(app, "Could not initialize SDL audio.");
		return false;
	}

	if (!isBios && cliArgs && cliArgs->savestate) {
		struct VFile* state = VFileOpen(cliArgs->savestate, O_RDONLY);
		if (state) {
			mCoreLoadStateNamed(app.core, state, SAVESTATE_RTC);
			mCoreThreadRunAheadMarkDirty(&app.thread);
			state->close(state);
		}
	}

	mSDLSetScreensaverSuspendable(&app.events, app.core->opts.suspendScreensaver);
	mSDLSuspendScreensaver(&app.events);

	app.activeRomName = displayName;
	app.activeRomPath = isBios ? std::string() : romPath;
	app.activeSavePath.clear();
	app.romPatched = false;
	app.isBiosSession = isBios;
	app.forceFrameRefresh = false;
	app.lastStateSlot = 1;
	app.fastForwardHeld = false;
	app.fastForwardToggled = false;
	app.rewindingHeld = false;
	app.pausedByFocus = false;
	app.gamesharkButtonHeld = false;
	app.gamesharkWidgetHeld = false;
	app.selectedCheatSet = -1;
	app.cheatCodeType = 0;
	app.cheatSetNameBuf[0] = '\0';
	app.cheatRenameBuf[0] = '\0';
	app.cheatCodeBuf[0] = '\0';
	clearSavestateUndoBuffers(app);
	clearAllAutofire(app);
	resetAvChannelStates(app);
	app.hideMenuBar = false;
	app.hasPrevUploadFrame = false;
	resetShaderPipelineHistory(app);
	app.shader.frameUploaded = false;

	std::string title = "rbGBA - " + app.activeRomName;
	SDL_SetWindowTitle(app.window, title.c_str());
#ifndef __ANDROID__
	if (app.window && !app.isKmsOrHandheld) {
		SDL_SetWindowMinimumSize(app.window, 240, 180);
	}
#endif

	app.statusBanner.clear();
	app.state = SESSION_RUNNING;
	return true;
}

bool startSinglePlayer(AppRuntime& app, const std::string& romPath, struct mArguments* cliArgs) {
	if (app.state != SESSION_IDLE) {
		return false;
	}
	if (romPath.empty()) {
		setErrorBanner(app, "Please select a ROM file first.");
		return false;
	}

	struct mCore* core = mCoreFind(romPath.c_str());
	if (!core) {
		setErrorBanner(app, "Could not open ROM. Check that the file exists and is a supported GBA/GB/GBC ROM.");
		return false;
	}
	if (!core->init(core)) {
		free(core);
		setErrorBanner(app, "Failed to initialize emulator core.");
		return false;
	}

	app.core = core;
	app.isNetplay = false;
	initBaseOpts(&app.baseOpts);

	unsigned baseW = 0, baseH = 0;
	core->baseVideoSize(core, &baseW, &baseH);
	app.baseOpts.width = (int) baseW * app.settings.windowScale;
	app.baseOpts.height = (int) baseH * app.settings.windowScale;

	if (cliArgs && cliArgs->runAheadFrames >= 0) {
		app.settings.runAheadFrames = std::max(0, std::min(mCORE_RUNAHEAD_MAX_FRAMES, cliArgs->runAheadFrames));
	}

	mInputMapInit(&core->inputMap, &GBAInputInfo);
	syncCoreConfigFromSettings(app);
	applyAppConfigToCore(app, core, cliArgs);

	if (!mCoreLoadFile(core, romPath.c_str())) {
		cleanupSessionCores(app);
		setErrorBanner(app, "Failed to load ROM file: " + romPath);
		return false;
	}
	mCoreAutoloadSave(core);
	bool autoPatched = mCoreAutoloadPatch(core);
	mCoreAutoloadCheats(core);
	if (cliArgs) {
		mArgumentsApplyFileLoads(cliArgs, core);
	}

	if (!startPreparedSinglePlayerCore(app, core, basenameOf(romPath), romPath, false, cliArgs)) {
		return false;
	}
	if (autoPatched) {
		app.romPatched = true;
	}

	app.settings.lastRom = romPath;
	addRecentRom(app.settings, romPath);
	saveAppConfig(app);
	syncBuffersFromSettings(app);
	return true;
}

static THREAD_ENTRY netplayHandshakeWorker(void* param) {
	AppRuntime* app = (AppRuntime*) param;
	const NetplayLaunchParams& p = app->npParams;

	struct mCore* core = mCoreFind(p.localRom.c_str());
	if (!core) {
		snprintf(app->netplayCtx.errorMessage, sizeof(app->netplayCtx.errorMessage),
		         "Netplay requires a valid GBA ROM file.");
		app->handshakeOk = false;
		app->handshakeDone = true;
		THREAD_EXIT(0);
	}
	if (core->platform(core) != mPLATFORM_GBA || !core->init(core)) {
		free(core);
		snprintf(app->netplayCtx.errorMessage, sizeof(app->netplayCtx.errorMessage),
		         "Netplay requires a valid GBA ROM file.");
		app->handshakeOk = false;
		app->handshakeDone = true;
		THREAD_EXIT(0);
	}

	mInputMapInit(&core->inputMap, &GBAInputInfo);
	applyNetplayConfigSnapshotToCore(p, core);
	app->core = core;

	if (!mCoreLoadFile(core, p.localRom.c_str())) {
		snprintf(app->netplayCtx.errorMessage, sizeof(app->netplayCtx.errorMessage),
		         "Failed to load GBA ROM: %s", p.localRom.c_str());
		app->handshakeOk = false;
		app->handshakeDone = true;
		THREAD_EXIT(0);
	}
	mCoreAutoloadSave(core);
	core->reset(core);

	unsigned curW = 0, curH = 0;
	core->currentVideoSize(core, &curW, &curH);
	app->gameW = curW;
	app->gameH = curH;
	app->outputBufferStride = curW;
	app->outputBuffer = (mColor*) calloc((size_t) curW * curH, sizeof(mColor));
	app->uploadBuffer = (uint32_t*) calloc((size_t) curW * curH, sizeof(uint32_t));
	app->prevUploadBuffer = (uint32_t*) calloc((size_t) curW * curH, sizeof(uint32_t));
	core->setVideoBuffer(core, app->outputBuffer, app->outputBufferStride);

	struct mCoreNetplayConfig npCfg;
	mCoreNetplayConfigInit(&npCfg);
	if (p.isHost) {
		npCfg.role = mNETPLAY_ROLE_HOST;
		npCfg.hostPort = p.hostPort;
		npCfg.numPlayers = p.numPlayers;
		npCfg.timeoutMs = 120000;
		if (p.useRendezvous) {
			snprintf(npCfg.rendezvousHost, sizeof(npCfg.rendezvousHost), "%s", p.rendezvousHost.c_str());
			npCfg.rendezvousPort = p.rendezvousPort;
		}
	} else {
		npCfg.role = mNETPLAY_ROLE_CLIENT;
		if (p.useRendezvous) {
			snprintf(npCfg.rendezvousHost, sizeof(npCfg.rendezvousHost), "%s", p.rendezvousHost.c_str());
			npCfg.rendezvousPort = p.rendezvousPort;
			snprintf(npCfg.roomCode, sizeof(npCfg.roomCode), "%s", p.roomCode.c_str());
		}
		snprintf(npCfg.joinHost, sizeof(npCfg.joinHost), "%s", p.joinHost.c_str());
		npCfg.joinPort = p.joinPort;
		if (p.requestedSlot >= 1) {
			npCfg.requestedSlot = p.requestedSlot;
		}
	}
	npCfg.inputDelay = p.inputDelay;
	npCfg.maxRollback = p.maxRollback;
	npCfg.runAheadFrames = p.runAheadFrames;

	if (!mCoreNetplayInit(&app->netplayCtx, &npCfg)) {
		app->handshakeOk = false;
		app->handshakeDone = true;
		THREAD_EXIT(0);
	}
	app->netplayCtxInit = true;

	const char* slotPaths[mCORE_NETPLAY_MAX_PLAYERS] = {};
	for (int s = 0; s < mCORE_NETPLAY_MAX_PLAYERS; ++s) {
		if (!p.slotRoms[s].empty()) {
			slotPaths[s] = p.slotRoms[s].c_str();
		} else if (s == 1 && !p.remoteRom.empty()) {
			slotPaths[s] = p.remoteRom.c_str();
		} else {
			slotPaths[s] = p.localRom.c_str();
		}
	}

	if (p.isHost) {
		app->auxCores[0] = core;
		for (int s = 1; s < app->netplayCtx.config.numPlayers; ++s) {
			app->auxCores[s] = createNetplayAuxCore(*app, slotPaths[s]);
			if (!app->auxCores[s]) {
				snprintf(app->netplayCtx.errorMessage, sizeof(app->netplayCtx.errorMessage),
				         "Could not load slot %d ROM: %s", s + 1, slotPaths[s]);
				app->handshakeOk = false;
				app->handshakeDone = true;
				THREAD_EXIT(0);
			}
		}
		if (!mCoreNetplayHandshakeLobby(&app->netplayCtx, core, app->auxCores, nullptr, &app->handshakeAbort) ||
		    !mCoreNetplayHandshakeSync(&app->netplayCtx, app->auxCores, &app->handshakeAbort)) {
			app->handshakeOk = false;
			app->handshakeDone = true;
			THREAD_EXIT(0);
		}
	} else {
		if (!mCoreNetplayHandshakeLobby(&app->netplayCtx, core, nullptr, nullptr, &app->handshakeAbort)) {
			app->handshakeOk = false;
			app->handshakeDone = true;
			THREAD_EXIT(0);
		}
		for (int s = 0; s < app->netplayCtx.numPlayers; ++s) {
			if (s == app->netplayCtx.localPlayer) {
				app->auxCores[s] = core;
			} else {
				const char* path = (s == 0 && p.slotRoms[0].empty() && !p.remoteRom.empty())
				    ? p.remoteRom.c_str()
				    : slotPaths[s];
				app->auxCores[s] = createNetplayAuxCore(*app, path);
				if (!app->auxCores[s]) {
					snprintf(app->netplayCtx.errorMessage, sizeof(app->netplayCtx.errorMessage),
					         "Could not load slot %d ROM: %s", s + 1, path);
					app->handshakeOk = false;
					app->handshakeDone = true;
					THREAD_EXIT(0);
				}
			}
		}
		if (!mCoreNetplayHandshakeSync(&app->netplayCtx, app->auxCores, &app->handshakeAbort)) {
			app->handshakeOk = false;
			app->handshakeDone = true;
			THREAD_EXIT(0);
		}
	}

	if (npCfg.runAheadFrames > 0) {
		bool raOk = true;
		for (int s = 0; s < app->netplayCtx.numPlayers; ++s) {
			const char* path = (s == app->netplayCtx.localPlayer)
			    ? p.localRom.c_str()
			    : ((!p.isHost && s == 0 && p.slotRoms[0].empty() && !p.remoteRom.empty())
			           ? p.remoteRom.c_str()
			           : slotPaths[s]);
			app->raCores[s] = createNetplayAuxCore(*app, path);
			if (!app->raCores[s]) {
				raOk = false;
				break;
			}
		}
		if (!raOk || !mCoreNetplayAttachRunAheadMulti(&app->netplayCtx, app->raCores, true)) {
			for (int s = 0; s < mCORE_NETPLAY_MAX_PLAYERS; ++s) {
				destroyAuxCore(&app->raCores[s]);
			}
		}
	}

	app->handshakeOk = true;
	app->handshakeDone = true;
	THREAD_EXIT(0);
}

bool startNetplay(AppRuntime& app, const NetplayLaunchParams& params) {
	if (app.state != SESSION_IDLE) {
		return false;
	}
	if (params.localRom.empty()) {
		setErrorBanner(app, "Please select a GBA ROM file for netplay.");
		return false;
	}
	struct mCore* probe = mCoreFind(params.localRom.c_str());
	if (!probe || probe->platform(probe) != mPLATFORM_GBA) {
		free(probe);
		setErrorBanner(app, "Netplay currently supports GBA ROMs only.");
		return false;
	}
	free(probe);

	if (params.isHost && (params.hostPort < 1 || params.hostPort > 65535)) {
		setErrorBanner(app, "Host UDP port must be between 1 and 65535.");
		return false;
	}
	if (params.useRendezvous) {
		if (params.rendezvousHost.empty() || params.rendezvousPort < 1 || params.rendezvousPort > 65535) {
			setErrorBanner(app, "Enter the rendezvous server address in the Netplay tab to use room codes.");
			return false;
		}
		if (!params.isHost) {
			char normCode[RBGBA_RV_CODE_LEN + 2];
			snprintf(normCode, sizeof(normCode), "%s", params.roomCode.c_str());
			if (!mRendezvousNormalizeCode(normCode)) {
				setErrorBanner(app, "Please enter the 6-character room code from the host.");
				return false;
			}
		}
	} else if (!params.isHost && (params.joinHost.empty() || params.joinPort < 1 || params.joinPort > 65535)) {
		setErrorBanner(app, "Please enter a valid host IP/address and UDP port.");
		return false;
	}

	app.npParams = params;
	app.isNetplay = true;
	memset(&app.netplayCtx, 0, sizeof(app.netplayCtx));
	app.netplayCtxInit = false;
	app.handshakeAbort = false;
	app.handshakeDone = false;
	app.handshakeOk = false;

	app.settings.netplayRom = params.localRom;
	addRecentRom(app.settings, params.localRom);
	saveAppConfig(app);
	syncBuffersFromSettings(app);
	app.npParams.configIniSnapshot = serializeAppConfigSnapshot(app);

	app.statusBanner.clear();
	app.state = SESSION_NETPLAY_CONNECTING;

	if (ThreadCreate(&app.handshakeThread, netplayHandshakeWorker, &app) != 0) {
		app.state = SESSION_IDLE;
		app.isNetplay = false;
		setErrorBanner(app, "Failed to start netplay connection thread.");
		return false;
	}
	app.handshakeThreadActive = true;
	return true;
}

void finishNetplayHandshake(AppRuntime& app) {
	if (!app.handshakeDone) {
		return;
	}
	if (app.handshakeThreadActive) {
		ThreadJoin(&app.handshakeThread);
		app.handshakeThreadActive = false;
	}

	if (!app.handshakeOk) {
		std::string err = app.netplayCtx.errorMessage[0]
		    ? app.netplayCtx.errorMessage
		    : "Netplay connection failed.";
		cleanupSessionCores(app);
		app.isNetplay = false;
		app.state = SESSION_IDLE;
		if (!app.handshakeAbort) {
			setErrorBanner(app, err);
		} else {
			setInfoBanner(app, "Netplay connection cancelled.");
		}
		SDL_SetWindowTitle(app.window, "rbGBA");
		return;
	}

	// Ensure GL texture matches buffer allocated on worker thread
	if (app.gameW > 0 && app.gameH > 0) {
		glBindTexture(GL_TEXTURE_2D, app.gameTex);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei) app.gameW, (GLsizei) app.gameH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
		app.texW = (int) app.gameW;
		app.texH = (int) app.gameH;
		notifyShaderVideoSizeChanged(app, (int) app.gameW, (int) app.gameH);
	}

	attachPlayerToCore(app);

	memset(&app.thread, 0, sizeof(app.thread));
	app.thread.core = app.core;
	app.thread.logger.logger = &app.uiLogger.d;
	app.thread.netplay = &app.netplayCtx;

	if (!mCoreThreadStart(&app.thread)) {
		mSDLDetachPlayer(&app.events, &app.player);
		cleanupSessionCores(app);
		app.isNetplay = false;
		app.state = SESSION_IDLE;
		setErrorBanner(app, "Could not start netplay emulation thread.");
		return;
	}

	memset(&app.audio, 0, sizeof(app.audio));
	app.audio.samples = app.core->opts.audioBuffers ? app.core->opts.audioBuffers : 1024;
	app.audio.sampleRate = app.core->opts.sampleRate ? app.core->opts.sampleRate : 44100;
	app.audio.jitterSamples = (size_t) app.settings.netplayAudioBufferMs * app.audio.sampleRate / 1000;
	applyAudioVolume(app);
	if (!mSDLInitAudio(&app.audio, &app.thread)) {
		mCoreThreadEnd(&app.thread);
		mCoreThreadJoin(&app.thread);
		mSDLDetachPlayer(&app.events, &app.player);
		cleanupSessionCores(app);
		app.isNetplay = false;
		app.state = SESSION_IDLE;
		setErrorBanner(app, "Could not initialize SDL audio.");
		return;
	}

	mSDLSetScreensaverSuspendable(&app.events, app.core->opts.suspendScreensaver);
	mSDLSuspendScreensaver(&app.events);

	app.activeRomName = basenameOf(app.npParams.localRom);
	app.activeRomPath = app.npParams.localRom;
	app.activeSavePath.clear();
	app.romPatched = false;
	app.isBiosSession = false;
	resetAvChannelStates(app);
	app.hideMenuBar = false;
	app.hasPrevUploadFrame = false;
	resetShaderPipelineHistory(app);
	app.shader.frameUploaded = false;
	char title[512];
	snprintf(title, sizeof(title), "rbGBA - Netplay P%d/%d - %s",
	         app.netplayCtx.localPlayer + 1,
	         app.netplayCtx.numPlayers,
	         app.activeRomName.c_str());
	SDL_SetWindowTitle(app.window, title);
#ifndef __ANDROID__
	if (app.window && !app.isKmsOrHandheld) {
		SDL_SetWindowMinimumSize(app.window, 240, 180);
	}
#endif

	app.state = SESSION_RUNNING;
}

void applyLiveKeysToSession(AppRuntime& app, uint16_t keys) {
	if (app.hasAppliedKeys && keys == app.lastAppliedKeys) {
		return;
	}
	if (app.isNetplay) {
		mCoreNetplaySetLocalKeys(&app.netplayCtx, keys);
	} else if (app.core) {
		mCoreThreadInterrupt(&app.thread);
		app.core->setKeys(app.core, keys);
		mCoreThreadContinue(&app.thread);
	}
	app.lastAppliedKeys = keys;
	app.hasAppliedKeys = true;
}

void handleCliAutoLaunch(AppRuntime& app, struct mArguments* args, struct mGraphicsOpts* gfx) {
	if (app.initialLaunchConsumed) {
		return;
	}
	app.initialLaunchConsumed = true;

	if (gfx) {
		if (gfx->multiplier > 0) {
			app.settings.windowScale = std::max(1, std::min(8, gfx->multiplier));
		}
		if (gfx->fullscreen) {
			setWindowFullscreen(app, true);
		}
	}
	if (!args || !args->fname) {
		return;
	}

	bool useNetplay = args->netplayHostPort > 0 || args->netplayJoin != nullptr;
	if (useNetplay) {
		NetplayLaunchParams p;
		p.isHost = (args->netplayHostPort > 0);
		p.localRom = args->fname;
		p.hostPort = args->netplayHostPort > 0 ? args->netplayHostPort : 23456;
		if (args->netplayJoin) {
			const char* colon = strrchr(args->netplayJoin, ':');
			if (colon && colon > args->netplayJoin) {
				p.joinHost.assign(args->netplayJoin, (size_t) (colon - args->netplayJoin));
				p.joinPort = atoi(colon + 1);
			} else {
				p.joinHost = args->netplayJoin;
				p.joinPort = 23456;
			}
		}
		p.numPlayers = args->netplayPlayers > 0 ? std::max(2, std::min(mCORE_NETPLAY_MAX_PLAYERS, args->netplayPlayers)) : 2;
		p.requestedSlot = args->netplaySlot >= 1 ? args->netplaySlot : 0;
		p.inputDelay = args->netplayDelay >= 0 ? args->netplayDelay : 1;
		p.maxRollback = args->netplayMaxRollback >= 1 ? args->netplayMaxRollback : 6;
		p.runAheadFrames = args->runAheadFrames >= 0 ? std::max(0, std::min(mCORE_NETPLAY_MAX_RUN_AHEAD, args->runAheadFrames)) : 0;
		if (args->bios) {
			p.biosPath = args->bios;
			p.useBios = true;
		} else {
			p.biosPath = app.settings.biosPath;
			p.useBios = app.settings.useBios;
		}
		if (args->remoteRom) {
			p.remoteRom = args->remoteRom;
		}
		if (args->slotRoms) {
			std::string s(args->slotRoms);
			size_t start = 0;
			for (int idx = 0; idx < mCORE_NETPLAY_MAX_PLAYERS && start <= s.size(); ++idx) {
				size_t comma = s.find(',', start);
				if (comma == std::string::npos) {
					p.slotRoms[idx] = s.substr(start);
					break;
				} else {
					p.slotRoms[idx] = s.substr(start, comma - start);
					start = comma + 1;
				}
			}
		}
		startNetplay(app, p);
	} else {
		if (args->bios) {
			app.settings.biosPath = args->bios;
			app.settings.useBios = true;
			snprintf(app.bufBios, sizeof(app.bufBios), "%s", args->bios);
		}
		startSinglePlayer(app, args->fname, args);
	}
}

} // namespace ui
} // namespace rbgba
