/* Copyright (c) 2013-2015 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "main.h"

#ifdef ENABLE_RBGBA_UI
#include "rbgba-ui.h"
#endif

#include <mgba/internal/debugger/cli-debugger.h>

#ifdef ENABLE_SCRIPTING
#include <mgba/core/scripting.h>

#ifdef ENABLE_PYTHON
#include "platform/python/engine.h"
#endif
#endif

#include <mgba/core/cheats.h>
#include <mgba/core/core.h>
#include <mgba/core/config.h>
#include <mgba/core/input.h>
#include <mgba/core/netplay.h>
#include <mgba/core/serialize.h>
#include <mgba/core/thread.h>
#include <mgba/internal/gba/input.h>

#include <mgba/feature/commandline.h>
#include <mgba-util/vfs.h>

#include <SDL.h>

#include <errno.h>
#include <signal.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif

#define PORT "sdl"

static void mSDLDeinit(struct mSDLRenderer* renderer);

static int mSDLRun(struct mSDLRenderer* renderer, struct mArguments* args);

static struct mStandardLogger _logger;

static struct VFile* _state = NULL;

static void _loadState(struct mCoreThread* thread) {
	mCoreLoadStateNamed(thread->core, _state, SAVESTATE_RTC);
}

int main(int argc, char** argv) {
	// Support --data-dir <path> (or RBGBA_DATA_DIR) so handhelds/portable installs
	// keep config and saves in a chosen directory instead of $HOME.
	const char* dataDir = getenv("RBGBA_DATA_DIR");
	int filteredArgc = 0;
	for (int i = 0; i < argc; ++i) {
		if (strcmp(argv[i], "--data-dir") == 0 && i + 1 < argc) {
			dataDir = argv[++i];
		} else if (strncmp(argv[i], "--data-dir=", 11) == 0) {
			dataDir = argv[i] + 11;
		} else {
			argv[filteredArgc++] = argv[i];
		}
	}
	argc = filteredArgc;
	if (dataDir && dataDir[0]) {
#ifdef _WIN32
		_putenv_s("RBGBA_DATA_DIR", dataDir);
#else
		mkdir(dataDir, 0755);
		setenv("RBGBA_DATA_DIR", dataDir, 1);
		setenv("XDG_CONFIG_HOME", dataDir, 1);
#endif
	}
#ifdef __ANDROID__
	const char* internalPath = SDL_AndroidGetInternalStoragePath();
	if (internalPath && internalPath[0]) {
		setenv("XDG_CONFIG_HOME", internalPath, 1);
		if (!getenv("HOME")) {
			setenv("HOME", internalPath, 1);
		}
	}
#endif
#ifdef _WIN32
	if (AttachConsole(ATTACH_PARENT_PROCESS)) {
		freopen("CONOUT$", "w", stdout);
		freopen("CONOUT$", "w", stderr);
	} else {
		freopen("NUL", "w", stdout);
		freopen("NUL", "w", stderr);
	}
#endif
	struct mSDLRenderer renderer = {0};

	struct mCoreOptions opts = {
		.useBios = true,
		.rewindEnable = true,
		.rewindBufferCapacity = 600,
		.rewindBufferInterval = 1,
		.audioBuffers = 1024,
		.videoSync = false,
		.audioSync = true,
		.volume = 0x100,
		.logLevel = mLOG_WARN | mLOG_ERROR | mLOG_FATAL,
	};

	struct mArguments args;
	struct mGraphicsOpts graphicsOpts;

	struct mSubParser subparser;

	mSubParserGraphicsInit(&subparser, &graphicsOpts);
	bool parsed = mArgumentsParse(&args, argc, argv, &subparser, 1);
#ifdef ENABLE_RBGBA_UI
	if (!parsed || args.showHelp) {
		usage(argv[0], NULL, NULL, &subparser, 1);
		mArgumentsDeinit(&args);
		return !parsed;
	}
	if (args.showVersion) {
		version(argv[0]);
		mArgumentsDeinit(&args);
		return 0;
	}
	bool useClassicFallback = args.debugCli || args.debugGdb;
	if (!useClassicFallback) {
		const char* swVal = HashTableLookup(&args.configOverrides, "softwareRenderer");
		if (swVal && atoi(swVal) != 0) {
			useClassicFallback = true;
		}
	}
	if (!useClassicFallback) {
		int ret = rbgbaRunUI(&args, &graphicsOpts);
		mArgumentsDeinit(&args);
		return ret;
	}
	if (!args.fname) {
		usage(argv[0], NULL, NULL, &subparser, 1);
		mArgumentsDeinit(&args);
		return 1;
	}
#else
	if (!args.fname && !args.showVersion) {
		parsed = false;
	}
	if (!parsed || args.showHelp) {
		usage(argv[0], NULL, NULL, &subparser, 1);
		mArgumentsDeinit(&args);
		return !parsed;
	}
	if (args.showVersion) {
		version(argv[0]);
		mArgumentsDeinit(&args);
		return 0;
	}
#endif

	if (!SDL_OK(SDL_Init(SDL_INIT_VIDEO))) {
		printf("Could not initialize video: %s\n", SDL_GetError());
		mArgumentsDeinit(&args);
		return 1;
	}

	renderer.core = mCoreFind(args.fname);
	if (!renderer.core) {
		printf("Could not run game. Are you sure the file exists and is a compatible game?\n");
		mArgumentsDeinit(&args);
		return 1;
	}

	if (!renderer.core->init(renderer.core)) {
		mArgumentsDeinit(&args);
		return 1;
	}

	renderer.core->baseVideoSize(renderer.core, &renderer.width, &renderer.height);
	renderer.ratio = graphicsOpts.multiplier;
	if (renderer.ratio == 0) {
		renderer.ratio = 1;
	}
	opts.width = renderer.width * renderer.ratio;
	opts.height = renderer.height * renderer.ratio;

	mInputMapInit(&renderer.core->inputMap, &GBAInputInfo);
	mCoreInitConfig(renderer.core, PORT);
	mArgumentsApply(&args, &subparser, 1, &renderer.core->config);

	mCoreConfigSetDefaultIntValue(&renderer.core->config, "logToStdout", true);
	mCoreConfigLoadDefaults(&renderer.core->config, &opts);
	mCoreLoadConfig(renderer.core);
	mStandardLoggerInit(&_logger);
	mStandardLoggerConfig(&_logger, &renderer.core->config);
	mLogSetDefaultLogger(&_logger.d);

	bool useNetplay = args.netplayHostPort > 0 || args.netplayJoin != NULL;
	if (useNetplay) {
		if (renderer.core->platform(renderer.core) != mPLATFORM_GBA) {
			printf("Netplay currently supports GBA ROMs only.\n");
			mStandardLoggerDeinit(&_logger);
			mArgumentsDeinit(&args);
			mCoreConfigFreeOpts(&opts);
			mCoreConfigDeinit(&renderer.core->config);
			renderer.core->deinit(renderer.core);
			SDL_Quit();
			return 1;
		}
		renderer.netplayRunAheadFrames = renderer.core->opts.runAheadFrames;
		renderer.core->opts.rewindEnable = false;
		renderer.core->opts.runAheadFrames = 0;
		renderer.core->opts.frameskip = 0;
		mCoreConfigSetOverrideIntValue(&renderer.core->config, "rewindEnable", 0);
		mCoreConfigSetOverrideIntValue(&renderer.core->config, "runAheadFrames", 0);
		mCoreConfigSetOverrideIntValue(&renderer.core->config, "threadedVideo", 0);
		mCoreConfigSetOverrideIntValue(&renderer.core->config, "cheatAutosave", 0);
		mCoreConfigSetOverrideIntValue(&renderer.core->config, "gba.forceGbp", 0);
		mCoreConfigSetOverrideIntValue(&renderer.core->config, "allowOpposingDirections", 0);
		mCoreConfigSetOverrideIntValue(&renderer.core->config, "vbaBugCompat", 1);
		mCoreConfigSetOverrideIntValue(&renderer.core->config, "frameskip", 0);
		mCoreConfigSetOverrideValue(&renderer.core->config, "idleOptimization", "ignore");
		renderer.useNetplay = true;
	}

	renderer.viewportWidth = renderer.core->opts.width;
	renderer.viewportHeight = renderer.core->opts.height;
	renderer.player.fullscreen = renderer.core->opts.fullscreen;
	renderer.player.windowUpdated = 0;

	renderer.lockAspectRatio = renderer.core->opts.lockAspectRatio;
	renderer.lockIntegerScaling = renderer.core->opts.lockIntegerScaling;
	renderer.interframeBlending = renderer.core->opts.interframeBlending;
	renderer.filter = renderer.core->opts.resampleVideo;

	bool forceSw = false;
	mCoreConfigGetBoolValue(&renderer.core->config, "softwareRenderer", &forceSw);

#ifdef BUILD_GL
	if (!forceSw && mSDLGLCommonInit(&renderer)) {
		mSDLGLCreate(&renderer);
	} else
#elif defined(BUILD_GLES2) || defined(USE_EPOXY)
	if (!forceSw && mSDLGLCommonInit(&renderer))
	{
		mSDLGLES2Create(&renderer);
	} else
#endif
	{
		mSDLSWCreate(&renderer);
	}

	if (!renderer.init(&renderer)) {
		mArgumentsDeinit(&args);
		mCoreConfigDeinit(&renderer.core->config);
		renderer.core->deinit(renderer.core);
		return 1;
	}

	renderer.player.bindings = &renderer.core->inputMap;
	mSDLInitBindingsGBA(&renderer.core->inputMap);
	mSDLInitEvents(&renderer.events);
	mSDLEventsLoadConfig(&renderer.events, mCoreConfigGetInput(&renderer.core->config));
	mSDLAttachPlayer(&renderer.events, &renderer.player, -1);
	mSDLPlayerLoadConfig(&renderer.player, mCoreConfigGetInput(&renderer.core->config));

#if SDL_VERSION_ATLEAST(2, 0, 0)
	renderer.core->setPeripheral(renderer.core, mPERIPH_RUMBLE, &renderer.player.rumble.d.d);
#endif

	int ret;

	// TODO: Use opts and config
	ret = mSDLRun(&renderer, &args);
	mSDLDetachPlayer(&renderer.events, &renderer.player);
	mInputMapDeinit(&renderer.core->inputMap);

	mSDLDeinit(&renderer);
	mStandardLoggerDeinit(&_logger);

	mArgumentsDeinit(&args);
	mCoreConfigFreeOpts(&opts);
	mCoreConfigDeinit(&renderer.core->config);
	renderer.core->deinit(renderer.core);

	return ret;
}

#if defined(_WIN32) && !defined(_UNICODE)
#include <mgba-util/string.h>

int wmain(int argc, wchar_t** argv) {
	char** argv8 = malloc(sizeof(char*) * argc);
	int i;
	for (i = 0; i < argc; ++i) {
		argv8[i] = utf16to8((uint16_t*) argv[i], wcslen(argv[i]) * 2);
	}
	__argv = argv8;
	int ret = main(argc, argv8);
	for (i = 0; i < argc; ++i) {
		free(argv8[i]);
	}
	free(argv8);
	return ret;
}
#endif

static struct mCore* _createNetplayAuxCore(struct mSDLRenderer* renderer, const char* romPath) {
	struct mCore* core = mCoreFind(romPath);
	if (!core) {
		return NULL;
	}
	if (core->platform(core) != mPLATFORM_GBA || !core->init(core)) {
		free(core);
		return NULL;
	}
	mCoreInitConfig(core, PORT);
	mCoreLoadForeignConfig(core, &renderer->core->config);
	mCoreConfigSetOverrideIntValue(&core->config, "threadedVideo", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "cheatAutosave", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "gba.forceGbp", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "allowOpposingDirections", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "vbaBugCompat", 1);
	mCoreConfigSetOverrideIntValue(&core->config, "frameskip", 0);
	mCoreConfigSetOverrideValue(&core->config, "idleOptimization", "ignore");
	mCoreLoadConfig(core);
	if (!mCoreLoadFile(core, romPath)) {
		mCoreConfigDeinit(&core->config);
		core->deinit(core);
		return NULL;
	}
	core->setVideoBuffer(core, renderer->outputBuffer, renderer->outputBufferStride);
	core->reset(core);
	return core;
}

static void _destroyNetplayAuxCore(struct mCore** corePtr) {
	if (corePtr && *corePtr) {
		struct mCore* core = *corePtr;
		core->unloadROM(core);
		mCoreConfigDeinit(&core->config);
		core->deinit(core);
		*corePtr = NULL;
	}
}

int mSDLRun(struct mSDLRenderer* renderer, struct mArguments* args) {
	struct mCoreThread thread = {
		.core = renderer->core
	};
	if (!mCoreLoadFile(renderer->core, args->fname)) {
		return 1;
	}
	mCoreAutoloadSave(renderer->core);
	if (!renderer->useNetplay) {
		mArgumentsApplyFileLoads(args, renderer->core);
	} else {
		renderer->core->reset(renderer->core);
	}
#ifdef ENABLE_SCRIPTING
	struct mScriptBridge* bridge = mScriptBridgeCreate();
#ifdef ENABLE_PYTHON
	mPythonSetup(bridge);
#endif
#ifdef ENABLE_DEBUGGERS
	CLIDebuggerScriptEngineInstall(bridge);
#endif
#endif

#ifdef ENABLE_DEBUGGERS
	struct mDebugger debugger;
	mDebuggerInit(&debugger);
	bool hasDebugger = mArgumentsApplyDebugger(args, renderer->core, &debugger);

	if (hasDebugger) {
		mDebuggerAttach(&debugger, renderer->core);
		mDebuggerEnter(&debugger, DEBUGGER_ENTER_MANUAL, NULL);
#ifdef ENABLE_SCRIPTING
		mScriptBridgeSetDebugger(bridge, &debugger);
#endif
	} else {
		mDebuggerDeinit(&debugger);
	}
#endif

	renderer->audio.samples = renderer->core->opts.audioBuffers;
	renderer->audio.sampleRate = 44100;
	if (renderer->useNetplay) {
		// ~80 ms jitter buffer so rollbacks / peer waits do not starve the device
		renderer->audio.jitterSamples = renderer->audio.sampleRate * 80 / 1000;
	}
	thread.logger.logger = &_logger.d;

	struct mCore* secondary = NULL;
	struct mCore* auxCores[mCORE_NETPLAY_MAX_PLAYERS] = {0};
	struct mCore* raCores[mCORE_NETPLAY_MAX_PLAYERS] = {0};
	char* slotRomBuf = NULL;
	const char* slotRomPaths[mCORE_NETPLAY_MAX_PLAYERS] = {0};
	struct mCoreNetplayContext netplayCtx;
	bool netplayInitialized = false;
	bool netplayConnected = false;

	bool allowRunAhead = !renderer->useNetplay && renderer->core->opts.runAheadFrames > 0;
#ifdef ENABLE_DEBUGGERS
	if (hasDebugger) {
		allowRunAhead = false;
	}
#endif
	if (renderer->useNetplay) {
		struct mCoreNetplayConfig npCfg;
		mCoreNetplayConfigInit(&npCfg);
		if (args->netplayHostPort > 0) {
			npCfg.role = mNETPLAY_ROLE_HOST;
			npCfg.hostPort = args->netplayHostPort;
		} else {
			npCfg.role = mNETPLAY_ROLE_CLIENT;
			const char* colon = strrchr(args->netplayJoin, ':');
			if (colon && colon > args->netplayJoin) {
				size_t hostLen = (size_t) (colon - args->netplayJoin);
				if (hostLen >= sizeof(npCfg.joinHost)) {
					hostLen = sizeof(npCfg.joinHost) - 1;
				}
				memcpy(npCfg.joinHost, args->netplayJoin, hostLen);
				npCfg.joinHost[hostLen] = '\0';
				npCfg.joinPort = atoi(colon + 1);
			} else {
				snprintf(npCfg.joinHost, sizeof(npCfg.joinHost), "%s", args->netplayJoin);
			}
		}
		if (args->netplayDelay >= 0) {
			npCfg.inputDelay = args->netplayDelay;
		}
		if (args->netplayMaxRollback >= 1) {
			npCfg.maxRollback = args->netplayMaxRollback;
		}
		if (args->netplayPlayers > 0) {
			npCfg.numPlayers = args->netplayPlayers;
		}
		if (args->netplaySlot >= 1) {
			npCfg.requestedSlot = args->netplaySlot;
		}
		if (npCfg.role == mNETPLAY_ROLE_HOST && npCfg.numPlayers > 2) {
			npCfg.timeoutMs = 60000;
		}
		npCfg.runAheadFrames = renderer->netplayRunAheadFrames;

		if (args->slotRoms) {
			slotRomBuf = strdup(args->slotRoms);
			if (slotRomBuf) {
				char* tok = slotRomBuf;
				for (int s = 0; s < mCORE_NETPLAY_MAX_PLAYERS && tok && *tok; ++s) {
					char* comma = strchr(tok, ',');
					if (comma) {
						*comma = '\0';
						slotRomPaths[s] = tok;
						tok = comma + 1;
					} else {
						slotRomPaths[s] = tok;
						tok = NULL;
					}
				}
			}
		}
		for (int s = 0; s < mCORE_NETPLAY_MAX_PLAYERS; ++s) {
			if (!slotRomPaths[s]) {
				if (s == 1 && args->remoteRom) {
					slotRomPaths[s] = args->remoteRom;
				} else {
					slotRomPaths[s] = args->fname;
				}
			}
		}

		if (!mCoreNetplayInit(&netplayCtx, &npCfg)) {
			printf("Netplay init failed: %s\n", netplayCtx.errorMessage);
			free(slotRomBuf);
			renderer->core->unloadROM(renderer->core);
			return 1;
		}
		netplayInitialized = true;

		volatile bool abortHandshake = false;
		if (npCfg.role == mNETPLAY_ROLE_HOST) {
			auxCores[0] = renderer->core;
			for (int s = 1; s < netplayCtx.config.numPlayers; ++s) {
				auxCores[s] = _createNetplayAuxCore(renderer, slotRomPaths[s]);
				if (!auxCores[s]) {
					printf("Could not load slot %d ROM '%s' for netplay.\n", s, slotRomPaths[s]);
					for (int k = 1; k < s; ++k) {
						_destroyNetplayAuxCore(&auxCores[k]);
					}
					mCoreNetplayDeinit(&netplayCtx);
					free(slotRomBuf);
					renderer->core->unloadROM(renderer->core);
					return 1;
				}
			}
			printf("Hosting %dP netplay on UDP port %d (delay=%d, maxRollback=%d, runAhead=%d)...\n",
			       netplayCtx.config.numPlayers, npCfg.hostPort, npCfg.inputDelay, npCfg.maxRollback, npCfg.runAheadFrames);
			if (!mCoreNetplayHandshakeLobby(&netplayCtx, renderer->core, auxCores, NULL, &abortHandshake) ||
			    !mCoreNetplayHandshakeSync(&netplayCtx, auxCores, &abortHandshake)) {
				printf("Netplay handshake failed: %s\n", netplayCtx.errorMessage);
				mCoreNetplayDeinit(&netplayCtx);
				for (int s = 1; s < mCORE_NETPLAY_MAX_PLAYERS; ++s) {
					_destroyNetplayAuxCore(&auxCores[s]);
				}
				free(slotRomBuf);
				renderer->core->unloadROM(renderer->core);
				return 1;
			}
		} else {
			printf("Joining netplay at %s:%d (runAhead=%d)...\n",
			       npCfg.joinHost, npCfg.joinPort, npCfg.runAheadFrames);
			if (!mCoreNetplayHandshakeLobby(&netplayCtx, renderer->core, NULL, NULL, &abortHandshake)) {
				printf("Netplay handshake failed: %s\n", netplayCtx.errorMessage);
				mCoreNetplayDeinit(&netplayCtx);
				free(slotRomBuf);
				renderer->core->unloadROM(renderer->core);
				return 1;
			}
			for (int s = 0; s < netplayCtx.numPlayers; ++s) {
				if (s == netplayCtx.localPlayer) {
					auxCores[s] = renderer->core;
				} else {
					const char* path = (s == 0 && !args->slotRoms && args->remoteRom) ? args->remoteRom : slotRomPaths[s];
					auxCores[s] = _createNetplayAuxCore(renderer, path);
					if (!auxCores[s]) {
						printf("Could not load slot %d ROM '%s' for netplay.\n", s, path);
						for (int k = 0; k < netplayCtx.numPlayers; ++k) {
							if (k != netplayCtx.localPlayer) {
								_destroyNetplayAuxCore(&auxCores[k]);
							}
						}
						mCoreNetplayDeinit(&netplayCtx);
						free(slotRomBuf);
						renderer->core->unloadROM(renderer->core);
						return 1;
					}
				}
			}
			printf("Joined %dP netplay as Player %d (slot %d), syncing...\n",
			       netplayCtx.numPlayers, netplayCtx.localPlayer + 1, netplayCtx.localPlayer);
			if (!mCoreNetplayHandshakeSync(&netplayCtx, auxCores, &abortHandshake)) {
				printf("Netplay handshake failed: %s\n", netplayCtx.errorMessage);
				mCoreNetplayDeinit(&netplayCtx);
				for (int s = 0; s < netplayCtx.numPlayers; ++s) {
					if (s != netplayCtx.localPlayer) {
						_destroyNetplayAuxCore(&auxCores[s]);
					}
				}
				free(slotRomBuf);
				renderer->core->unloadROM(renderer->core);
				return 1;
			}
		}

		if (npCfg.runAheadFrames > 0) {
			bool raOk = true;
			for (int s = 0; s < netplayCtx.numPlayers; ++s) {
				const char* path = (s == netplayCtx.localPlayer) ? args->fname
				    : ((npCfg.role == mNETPLAY_ROLE_CLIENT && s == 0 && !args->slotRoms && args->remoteRom) ? args->remoteRom : slotRomPaths[s]);
				raCores[s] = _createNetplayAuxCore(renderer, path);
				if (!raCores[s]) {
					raOk = false;
					break;
				}
			}
			if (!raOk || !mCoreNetplayAttachRunAheadMulti(&netplayCtx, raCores, true)) {
				printf("Warning: Shadow %d-core netplay run-ahead setup failed; falling back to single-group run-ahead.\n",
				       netplayCtx.numPlayers * 2);
				for (int s = 0; s < mCORE_NETPLAY_MAX_PLAYERS; ++s) {
					_destroyNetplayAuxCore(&raCores[s]);
				}
			}
		}
		netplayConnected = true;
		thread.netplay = &netplayCtx;
	} else if (allowRunAhead) {
		const char* threadedVideoVal = mCoreConfigGetValue(&renderer->core->config, "threadedVideo");
		const char* flushScanlineVal = mCoreConfigGetValue(&renderer->core->config, "threadedVideo.flushScanline");
		char* savedThreadedVideo = threadedVideoVal ? strdup(threadedVideoVal) : NULL;
		char* savedFlushScanline = flushScanlineVal ? strdup(flushScanlineVal) : NULL;

		mCoreConfigSetOverrideIntValue(&renderer->core->config, "threadedVideo", 0);

		secondary = mCoreCreate(renderer->core->platform(renderer->core));
		if (secondary && secondary->init(secondary)) {
			mCoreInitConfig(secondary, PORT);
			mCoreLoadForeignConfig(secondary, &renderer->core->config);
			if (savedThreadedVideo) {
				mCoreConfigSetOverrideValue(&secondary->config, "threadedVideo", savedThreadedVideo);
			}
			if (savedFlushScanline) {
				mCoreConfigSetOverrideValue(&secondary->config, "threadedVideo.flushScanline", savedFlushScanline);
			}
			mCoreConfigSetOverrideIntValue(&secondary->config, "cheatAutosave", 0);

			if (mCoreLoadFile(secondary, args->fname)) {
				mArgumentsApplyFileLoads(args, secondary);
				struct mCheatDevice* secCheats = secondary->cheatDevice(secondary);
				if (secCheats) {
					secCheats->autosave = false;
				}
				secondary->setVideoBuffer(secondary, renderer->outputBuffer, renderer->outputBufferStride);
				secondary->reset(secondary);
				thread.runAheadSecondary = secondary;
			} else {
				mCoreConfigDeinit(&secondary->config);
				secondary->deinit(secondary);
				secondary = NULL;
			}
		} else if (secondary) {
			free(secondary);
			secondary = NULL;
		}
		free(savedThreadedVideo);
		free(savedFlushScanline);
	}

	bool didFail = !mCoreThreadStart(&thread);

	if (!didFail) {
#if SDL_VERSION_ATLEAST(2, 0, 0)
		renderer->core->currentVideoSize(renderer->core, &renderer->width, &renderer->height);
		unsigned width = renderer->width * renderer->ratio;
		unsigned height = renderer->height * renderer->ratio;
		if (width != (unsigned) renderer->viewportWidth && height != (unsigned) renderer->viewportHeight) {
			SDL_SetWindowSize(renderer->window, width, height);
			renderer->player.windowUpdated = 1;
		}
		mSDLSetScreensaverSuspendable(&renderer->events, renderer->core->opts.suspendScreensaver);
		mSDLSuspendScreensaver(&renderer->events);
#endif
		if (mSDLInitAudio(&renderer->audio, &thread)) {
			if (args->savestate && !renderer->useNetplay) {
				struct VFile* state = VFileOpen(args->savestate, O_RDONLY);
				if (state) {
					_state = state;
					mCoreThreadRunFunction(&thread, _loadState);
					mCoreThreadRunAheadMarkDirty(&thread);
					_state = NULL;
					state->close(state);
				}
			}
			renderer->runloop(renderer, &thread);
			mSDLPauseAudio(&renderer->audio);
			if (mCoreThreadHasCrashed(&thread)) {
				didFail = true;
				printf("The game crashed!\n");
				mCoreThreadEnd(&thread);
			}
		} else {
			didFail = true;
			printf("Could not initialize audio.\n");
		}
#if SDL_VERSION_ATLEAST(2, 0, 0)
		mSDLResumeScreensaver(&renderer->events);
		mSDLSetScreensaverSuspendable(&renderer->events, false);
#endif

		mCoreThreadJoin(&thread);
		thread.runAheadSecondary = NULL;
		thread.netplay = NULL;
	} else {
		printf("Could not run game. Are you sure the file exists and is a compatible game?\n");
	}
	if (netplayInitialized) {
		if (netplayConnected) {
			if (netplayCtx.disconnected && netplayCtx.errorMessage[0]) {
				printf("Netplay disconnected: %s\n", netplayCtx.errorMessage);
			}
			if (netplayCtx.raInitialized) {
				printf("Netplay stats: players=%d slot=%d frames=%u rollbacks=%llu (%llu frames) desyncs=%llu stalls=%llu raFast=%llu raResync=%llu\n",
				       netplayCtx.numPlayers,
				       netplayCtx.localPlayer,
				       netplayCtx.multi.frame,
				       (unsigned long long) netplayCtx.rollbackCount,
				       (unsigned long long) netplayCtx.rollbackFramesTotal,
				       (unsigned long long) netplayCtx.desyncCount,
				       (unsigned long long) netplayCtx.stallsCount,
				       (unsigned long long) netplayCtx.raFastPathCount,
				       (unsigned long long) netplayCtx.raResyncCount);
			} else {
				printf("Netplay stats: players=%d slot=%d frames=%u rollbacks=%llu (%llu frames) desyncs=%llu stalls=%llu\n",
				       netplayCtx.numPlayers,
				       netplayCtx.localPlayer,
				       netplayCtx.multi.frame,
				       (unsigned long long) netplayCtx.rollbackCount,
				       (unsigned long long) netplayCtx.rollbackFramesTotal,
				       (unsigned long long) netplayCtx.desyncCount,
				       (unsigned long long) netplayCtx.stallsCount);
			}
		}
		mCoreNetplayDeinit(&netplayCtx);
	}
	for (int s = 0; s < mCORE_NETPLAY_MAX_PLAYERS; ++s) {
		_destroyNetplayAuxCore(&raCores[s]);
		if (auxCores[s] && auxCores[s] != renderer->core) {
			_destroyNetplayAuxCore(&auxCores[s]);
		}
		auxCores[s] = NULL;
	}
	free(slotRomBuf);
	if (secondary) {
		secondary->unloadROM(secondary);
		mCoreConfigDeinit(&secondary->config);
		secondary->deinit(secondary);
		secondary = NULL;
	}
	renderer->core->unloadROM(renderer->core);

#ifdef ENABLE_SCRIPTING
	mScriptBridgeDestroy(bridge);
#endif

#ifdef ENABLE_DEBUGGERS
	if (hasDebugger) {
		renderer->core->detachDebugger(renderer->core);
		mDebuggerDeinit(&debugger);
	}
#endif

	return didFail;
}

static void mSDLDeinit(struct mSDLRenderer* renderer) {
	mSDLDeinitEvents(&renderer->events);
	mSDLDeinitAudio(&renderer->audio);
#if SDL_VERSION_ATLEAST(2, 0, 0)
	SDL_DestroyWindow(renderer->window);
#endif

	renderer->deinit(renderer);

	SDL_Quit();
}
