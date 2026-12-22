/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "rbgba-core-helpers.h"

#include <mgba/core/cheats.h>
#include <mgba/core/config.h>
#include <mgba/core/core.h>
#include <mgba/core/log.h>
#include <mgba/core/serialize.h>
#include <mgba/core/thread.h>
#include <mgba/feature/commandline.h>
#include <mgba-util/string.h>
#include <mgba-util/threading.h>
#include <mgba-util/vfs.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef DISABLE_THREADING
#ifdef USE_PTHREADS
static pthread_mutex_t _savestateMutex = PTHREAD_MUTEX_INITIALIZER;
static void _savestateLock(void) {
	pthread_mutex_lock(&_savestateMutex);
}
static void _savestateUnlock(void) {
	pthread_mutex_unlock(&_savestateMutex);
}
#elif defined(_WIN32)
static SRWLOCK _savestateMutex = SRWLOCK_INIT;
static void _savestateLock(void) {
	AcquireSRWLockExclusive(&_savestateMutex);
}
static void _savestateUnlock(void) {
	ReleaseSRWLockExclusive(&_savestateMutex);
}
#else
static void _savestateLock(void) {}
static void _savestateUnlock(void) {}
#endif
#else
static void _savestateLock(void) {}
static void _savestateUnlock(void) {}
#endif

static struct VFile* _pendingSavestateVf = NULL;
static bool _pendingSavestateOk = false;

static void _loadSavestateCallback(struct mCoreThread* thread) {
	_pendingSavestateOk = mCoreLoadStateNamed(thread->core, _pendingSavestateVf, SAVESTATE_RTC);
	mCoreThreadRunAheadMarkDirty(thread);
}

void rbgbaInitBaseCoreOptions(struct mCoreOptions* opts) {
	if (!opts) {
		return;
	}
	memset(opts, 0, sizeof(*opts));
	opts->useBios = true;
	opts->rewindEnable = true;
	opts->rewindBufferCapacity = 600;
	opts->rewindBufferInterval = 1;
	opts->audioBuffers = 1024;
	opts->videoSync = false;
	opts->audioSync = true;
	opts->volume = 0x100;
	opts->logLevel = mLOG_WARN | mLOG_ERROR | mLOG_FATAL;
}

void rbgbaApplyNetplayDeterministicOverrides(struct mCoreConfig* config) {
	if (!config) {
		return;
	}
	mCoreConfigSetOverrideIntValue(config, "rewindEnable", 0);
	mCoreConfigSetOverrideIntValue(config, "runAheadFrames", 0);
	mCoreConfigSetOverrideIntValue(config, "threadedVideo", 0);
	mCoreConfigSetOverrideIntValue(config, "cheatAutosave", 0);
	mCoreConfigSetOverrideIntValue(config, "gba.forceGbp", 0);
	mCoreConfigSetOverrideIntValue(config, "allowOpposingDirections", 0);
	mCoreConfigSetOverrideIntValue(config, "vbaBugCompat", 1);
	mCoreConfigSetOverrideIntValue(config, "frameskip", 0);
	mCoreConfigSetOverrideValue(config, "idleOptimization", "ignore");
}

int rbgbaNetplayHostTimeoutMs(int numPlayers) {
	UNUSED(numPlayers);
	return RBGBA_NETPLAY_HOST_TIMEOUT_MS;
}

struct mCore* rbgbaCreateNetplayAuxCore(
	const struct mCoreConfig* primaryConfig,
	const char* romPath,
	const char* port,
	mColor* outputBuffer,
	size_t outputBufferStride) {
	if (!primaryConfig || !romPath || !romPath[0]) {
		return NULL;
	}
	struct mCore* core = mCoreFind(romPath);
	if (!core) {
		return NULL;
	}
	if (core->platform(core) != mPLATFORM_GBA || !core->init(core)) {
		free(core);
		return NULL;
	}
	mCoreInitConfig(core, port ? port : RBGBA_DEFAULT_PORT);
	mCoreLoadConfig(core);
	mCoreLoadForeignConfig(core, primaryConfig);
	rbgbaApplyNetplayDeterministicOverrides(&core->config);
	core->opts.rewindEnable = false;
	core->opts.runAheadFrames = 0;
	core->opts.frameskip = 0;
	core->loadConfig(core, &core->config);
	if (!mCoreLoadFile(core, romPath)) {
		mCoreConfigDeinit(&core->config);
		core->deinit(core);
		return NULL;
	}
	core->setVideoBuffer(core, outputBuffer, outputBufferStride);
	core->reset(core);
	return core;
}

void rbgbaDestroyAuxCore(struct mCore** corePtr) {
	if (corePtr && *corePtr) {
		struct mCore* core = *corePtr;
		core->unloadROM(core);
		mCoreConfigDeinit(&core->config);
		core->deinit(core);
		*corePtr = NULL;
	}
}

struct mCore* rbgbaCreateRunAheadSecondaryCore(
	struct mCore* primaryCore,
	const char* romPath,
	const struct mArguments* cliArgs,
	const char* port,
	mColor* outputBuffer,
	size_t outputBufferStride) {
	if (!primaryCore || !romPath || !romPath[0]) {
		return NULL;
	}
	const char* threadedVideoVal = mCoreConfigGetValue(&primaryCore->config, "threadedVideo");
	const char* flushScanlineVal = mCoreConfigGetValue(&primaryCore->config, "threadedVideo.flushScanline");
	char* savedThreadedVideo = threadedVideoVal ? strdup(threadedVideoVal) : NULL;
	char* savedFlushScanline = flushScanlineVal ? strdup(flushScanlineVal) : NULL;

	struct mCore* secondary = mCoreCreate(primaryCore->platform(primaryCore));
	if (secondary && secondary->init(secondary)) {
		mCoreInitConfig(secondary, port ? port : RBGBA_DEFAULT_PORT);
		mCoreLoadForeignConfig(secondary, &primaryCore->config);
		if (savedThreadedVideo) {
			mCoreConfigSetOverrideValue(&secondary->config, "threadedVideo", savedThreadedVideo);
		}
		if (savedFlushScanline) {
			mCoreConfigSetOverrideValue(&secondary->config, "threadedVideo.flushScanline", savedFlushScanline);
		}
		mCoreConfigSetOverrideIntValue(&secondary->config, "cheatAutosave", 0);
		mCoreConfigSetOverrideIntValue(&secondary->config, "frameskip", 0);

		if (mCoreLoadFile(secondary, romPath)) {
			if (cliArgs) {
				mArgumentsApplyFileLoads(cliArgs, secondary);
			} else {
				mCoreAutoloadPatch(secondary);
			}
			struct mCheatDevice* secCheats = secondary->cheatDevice(secondary);
			if (secCheats) {
				secCheats->autosave = false;
			}
			secondary->setVideoBuffer(secondary, outputBuffer, outputBufferStride);
			secondary->reset(secondary);
			mCoreConfigSetOverrideIntValue(&primaryCore->config, "threadedVideo", 0);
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
	return secondary;
}

bool rbgbaParseHostPort(
	const char* spec,
	char* outHost,
	size_t outHostSize,
	int* outPort,
	int defaultPort) {
	if (outHost && outHostSize > 0) {
		outHost[0] = '\0';
	}
	if (outPort) {
		*outPort = 0;
	}
	if (!spec || !spec[0]) {
		return false;
	}

	const char* hostStart = spec;
	size_t hostLen = 0;
	const char* portStr = NULL;

	if (spec[0] == '[') {
		const char* closeBracket = strchr(spec + 1, ']');
		if (!closeBracket) {
			return false;
		}
		hostStart = spec + 1;
		hostLen = (size_t) (closeBracket - hostStart);
		if (closeBracket[1] == ':') {
			portStr = closeBracket + 2;
		} else if (closeBracket[1] != '\0') {
			return false;
		}
	} else {
		const char* firstColon = strchr(spec, ':');
		const char* lastColon = strrchr(spec, ':');
		if (firstColon && firstColon == lastColon) {
			hostLen = (size_t) (firstColon - spec);
			portStr = firstColon + 1;
		} else {
			hostLen = strlen(spec);
		}
	}

	if (hostLen == 0) {
		return false;
	}
	if (outHost && (outHostSize == 0 || hostLen >= outHostSize)) {
		return false;
	}

	int port = defaultPort;
	if (portStr) {
		if (portStr[0] < '0' || portStr[0] > '9') {
			return false;
		}
		char* end = NULL;
		long parsed = strtol(portStr, &end, 10);
		if (end == portStr || *end != '\0' || parsed < 1 || parsed > 65535) {
			return false;
		}
		port = (int) parsed;
	} else if (port < 1 || port > 65535) {
		return false;
	}

	if (outHost) {
		memcpy(outHost, hostStart, hostLen);
		outHost[hostLen] = '\0';
	}
	if (outPort) {
		*outPort = port;
	}
	return true;
}

void rbgbaParseSlotRoms(
	const char* csv,
	char** ownedBufOut,
	const char* outSlots[mCORE_NETPLAY_MAX_PLAYERS]) {
	if (ownedBufOut) {
		*ownedBufOut = NULL;
	}
	if (outSlots) {
		for (int s = 0; s < mCORE_NETPLAY_MAX_PLAYERS; ++s) {
			outSlots[s] = NULL;
		}
	}
	if (!csv || !csv[0] || !ownedBufOut || !outSlots) {
		return;
	}
	char* buf = strdup(csv);
	if (!buf) {
		return;
	}
	*ownedBufOut = buf;
	char* tok = buf;
	for (int s = 0; s < mCORE_NETPLAY_MAX_PLAYERS && tok; ++s) {
		char* comma = strchr(tok, ',');
		if (comma) {
			*comma = '\0';
		}
		outSlots[s] = tok[0] ? tok : NULL;
		tok = comma ? (comma + 1) : NULL;
	}
}

const char* rbgbaResolveNetplaySlotRom(
	enum mCoreNetplayRole role,
	int slot,
	int localPlayer,
	const char* localRom,
	const char* remoteRom,
	const char* const slotRoms[mCORE_NETPLAY_MAX_PLAYERS]) {
	if (slot < 0 || slot >= mCORE_NETPLAY_MAX_PLAYERS) {
		return localRom;
	}
	if (localPlayer >= 0 && slot == localPlayer) {
		return localRom;
	}
	if (slotRoms && slotRoms[slot] && slotRoms[slot][0]) {
		return slotRoms[slot];
	}
	if (remoteRom && remoteRom[0]) {
		if (slot == 1 || (role == mNETPLAY_ROLE_CLIENT && slot == 0)) {
			return remoteRom;
		}
	}
	return localRom;
}

bool rbgbaLoadSavestateFile(struct mCoreThread* thread, const char* path) {
	if (!thread || !thread->core || !thread->impl || !mCoreThreadIsActive(thread) || !path || !path[0]) {
		return false;
	}
	struct VFile* state = VFileOpen(path, O_RDONLY);
	if (!state) {
		return false;
	}
	_savestateLock();
	bool ok = false;
	if (mCoreThreadIsActive(thread)) {
		_pendingSavestateVf = state;
		_pendingSavestateOk = false;
		mCoreThreadRunFunction(thread, _loadSavestateCallback);
		ok = _pendingSavestateOk;
		_pendingSavestateVf = NULL;
	}
	_savestateUnlock();
	state->close(state);
	return ok;
}

void rbgbaLogNetplayStats(const struct mCoreNetplayContext* ctx, unsigned audioUnderruns) {
	if (!ctx) {
		return;
	}
	if (ctx->raInitialized) {
		printf("Netplay stats: players=%d slot=%d frames=%u rollbacks=%llu (%llu frames) desyncs=%llu stalls=%llu audioUnderruns=%u raFast=%llu raResync=%llu\n",
		       ctx->numPlayers,
		       ctx->localPlayer,
		       ctx->multi.frame,
		       (unsigned long long) ctx->rollbackCount,
		       (unsigned long long) ctx->rollbackFramesTotal,
		       (unsigned long long) ctx->desyncCount,
		       (unsigned long long) ctx->stallsCount,
		       audioUnderruns,
		       (unsigned long long) ctx->raFastPathCount,
		       (unsigned long long) ctx->raResyncCount);
	} else {
		printf("Netplay stats: players=%d slot=%d frames=%u rollbacks=%llu (%llu frames) desyncs=%llu stalls=%llu audioUnderruns=%u\n",
		       ctx->numPlayers,
		       ctx->localPlayer,
		       ctx->multi.frame,
		       (unsigned long long) ctx->rollbackCount,
		       (unsigned long long) ctx->rollbackFramesTotal,
		       (unsigned long long) ctx->desyncCount,
		       (unsigned long long) ctx->stallsCount,
		       audioUnderruns);
	}
}
