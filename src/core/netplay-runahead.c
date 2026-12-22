/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "netplay-internal.h"

#include <mgba/core/core.h>
#include <mgba/core/log.h>
#include <mgba/core/sync.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool _executeShadowJob(struct mCoreNetplayContext* ctx) {
	if (ctx->raJobType == mNETPLAY_RA_JOB_STEP_ONE) {
		mCoreMultiGBAStepFrame(&ctx->raMulti, ctx->raJobKeys[0], false, true, NULL);
		return true;
	}
	if (ctx->raJobType == mNETPLAY_RA_JOB_RESYNC) {
		if (!mCoreMultiGBARestoreSnapshotFrom(&ctx->raMulti, ctx->runAheadBaseSnap)) {
			return false;
		}
		for (int j = 0; j < ctx->raJobFrames; ++j) {
			bool isFinal = (j == ctx->raJobFrames - 1);
			mCoreMultiGBAStepFrame(&ctx->raMulti, ctx->raJobKeys[j], !isFinal, true, NULL);
		}
		return true;
	}
	return false;
}

#ifndef DISABLE_THREADING
static THREAD_ENTRY _netplayRunAheadThread(void* context) {
	struct mCoreNetplayContext* ctx = context;
	ThreadSetName("Netplay-RunAhead");
	if (ctx->raThreadLogger) {
		mLogSetThreadLogger(ctx->raThreadLogger);
	}

	MutexLock(&ctx->raMutex);
	while (ctx->raRunning) {
		while (!ctx->raHasWork && ctx->raRunning) {
			ConditionWait(&ctx->raWorkCond, &ctx->raMutex);
		}
		if (!ctx->raRunning) {
			break;
		}
		ctx->raHasWork = false;
		MutexUnlock(&ctx->raMutex);

		bool ok = _executeShadowJob(ctx);

		MutexLock(&ctx->raMutex);
		ctx->raJobOk = ok;
		ctx->raWorkDone = true;
		ConditionWake(&ctx->raDoneCond);
	}
	MutexUnlock(&ctx->raMutex);
	THREAD_EXIT(0);
}
#endif

static void _startShadowJob(struct mCoreNetplayContext* ctx, int jobType, int frames, const uint16_t keys[][mCORE_NETPLAY_MAX_PLAYERS]) {
	ctx->raJobType = jobType;
	ctx->raJobFrames = frames;
	for (int i = 0; i < frames; ++i) {
		memcpy(ctx->raJobKeys[i], keys[i], sizeof(ctx->raJobKeys[i]));
	}
#ifndef DISABLE_THREADING
	if (ctx->raOnThread) {
		MutexLock(&ctx->raMutex);
		ctx->raWorkDone = false;
		ctx->raHasWork = true;
		ConditionWake(&ctx->raWorkCond);
		MutexUnlock(&ctx->raMutex);
		return;
	}
#endif
	ctx->raJobOk = _executeShadowJob(ctx);
}

static bool _finishShadowJob(struct mCoreNetplayContext* ctx) {
#ifndef DISABLE_THREADING
	if (ctx->raOnThread) {
		MutexLock(&ctx->raMutex);
		while (!ctx->raWorkDone) {
			ConditionWait(&ctx->raDoneCond, &ctx->raMutex);
		}
		bool ok = ctx->raJobOk;
		MutexUnlock(&ctx->raMutex);
		return ok;
	}
#endif
	return ctx->raJobOk;
}

bool mCoreNetplayAttachRunAheadMulti(struct mCoreNetplayContext* ctx, struct mCore* const* raCores, bool onThread) {
	if (!ctx || !ctx->connected || !ctx->multi.initialized || ctx->config.runAheadFrames <= 0 ||
	    !ctx->runAheadBaseSnap || !raCores || ctx->raInitialized) {
		return false;
	}
	int n = ctx->multi.numPlayers;
	for (int i = 0; i < n; ++i) {
		if (!raCores[i]) {
			return false;
		}
	}

	if (!mCoreMultiGBAInitEx(&ctx->raMulti, raCores, n, ctx->multi.localPlayer, ctx->multi.sessionRtcEpoch, false)) {
		return false;
	}

	struct mNetplaySavePayload* tmpPayload = malloc(sizeof(*tmpPayload));
	if (!tmpPayload) {
		mCoreMultiGBADeinit(&ctx->raMulti);
		return false;
	}
	for (int i = 0; i < n; ++i) {
		mNetplayCaptureSavePayload(ctx->multi.cores[i], tmpPayload);
		mNetplayApplySavePayload(ctx->raMulti.cores[i], tmpPayload);
		mNetplayForceDeterministicCoreConfig(ctx->raMulti.cores[i], &ctx->raMulti.rtcSources[i]);
		ctx->raMulti.cores[i]->setSync(ctx->raMulti.cores[i], NULL);
		mCoreSetSuppression(ctx->raMulti.cores[i], true, true, true);
	}
	free(tmpPayload);

	ctx->raOnThread = false;
#ifndef DISABLE_THREADING
	if (onThread) {
		ctx->raRunning = true;
		ctx->raHasWork = false;
		ctx->raWorkDone = false;
		ctx->raThreadLogger = mLogGetThreadLogger();
		MutexInit(&ctx->raMutex);
		ConditionInit(&ctx->raWorkCond);
		ConditionInit(&ctx->raDoneCond);
		if (ThreadCreate(&ctx->raThread, _netplayRunAheadThread, ctx) == 0) {
			ctx->raOnThread = true;
		} else {
			ctx->raRunning = false;
			ConditionDeinit(&ctx->raDoneCond);
			ConditionDeinit(&ctx->raWorkCond);
			MutexDeinit(&ctx->raMutex);
		}
	}
#else
	UNUSED(onThread);
#endif

	ctx->raInitialized = true;
	ctx->raSynced = false;
	return true;
}

void mNetplayRunAheadDeinit(struct mCoreNetplayContext* ctx) {
	if (!ctx || !ctx->raInitialized) {
		return;
	}
#ifndef DISABLE_THREADING
	if (ctx->raOnThread) {
		MutexLock(&ctx->raMutex);
		ctx->raRunning = false;
		ctx->raHasWork = false;
		ConditionWake(&ctx->raWorkCond);
		MutexUnlock(&ctx->raMutex);
		ThreadJoin(&ctx->raThread);
		ConditionDeinit(&ctx->raDoneCond);
		ConditionDeinit(&ctx->raWorkCond);
		MutexDeinit(&ctx->raMutex);
		ctx->raOnThread = false;
	}
#endif
	mCoreMultiGBADeinit(&ctx->raMulti);
	ctx->raInitialized = false;
	ctx->raSynced = false;
}

static void _buildFutureKeys(
	const struct mCoreNetplayContext* ctx,
	uint32_t curFrame,
	uint16_t liveKeys,
	int raFrames,
	uint16_t outFutureKeys[][mCORE_NETPLAY_MAX_PLAYERS]) {
	int n = ctx->numPlayers;
	for (int r = 1; r <= raFrames; ++r) {
		uint32_t rf = curFrame + (uint32_t) r;
		const struct mCoreNetplayInputSlot* rls = &ctx->localInputs[rf % mCORE_NETPLAY_INPUT_RING];
		uint16_t rlk = (rls->valid && rls->frameTag == rf) ? rls->keys : liveKeys;
		for (int s = 0; s < n; ++s) {
			if (s == ctx->localPlayer) {
				outFutureKeys[r - 1][s] = rlk;
			} else {
				const struct mCoreNetplayRemoteSlot* rrs = &ctx->remoteInputs[s][rf % mCORE_NETPLAY_INPUT_RING];
				outFutureKeys[r - 1][s] = (rrs->confirmed && rrs->frameTag == rf) ? rrs->actualKeys : ctx->lastConfirmedRemoteKeys[s];
			}
		}
	}
}

bool mNetplayStepWithRunAhead(
	struct mCoreNetplayContext* ctx,
	uint32_t curFrame,
	uint16_t liveKeys,
	const uint16_t curKeys[mCORE_NETPLAY_MAX_PLAYERS],
	bool didRollback,
	struct mCoreSync* sync) {
	int n = ctx->numPlayers;
	int raFrames = ctx->config.runAheadFrames;
	uint16_t futureKeys[mCORE_NETPLAY_MAX_RUN_AHEAD][mCORE_NETPLAY_MAX_PLAYERS] = {{0}};
	_buildFutureKeys(ctx, curFrame, liveKeys, raFrames, futureKeys);

	if (ctx->raInitialized) {
		bool canFastPath = ctx->raSynced && !didRollback &&
		    ctx->raMulti.frame == curFrame + (uint32_t) raFrames;
		for (int s = 0; canFastPath && s < n; ++s) {
			if (curKeys[s] != ctx->raPredKeys[0][s]) {
				canFastPath = false;
			}
		}
		for (int j = 0; canFastPath && j < raFrames - 1; ++j) {
			for (int s = 0; s < n; ++s) {
				if (futureKeys[j][s] != ctx->raPredKeys[j + 1][s]) {
					canFastPath = false;
					break;
				}
			}
		}

		if (canFastPath) {
			_startShadowJob(ctx, mNETPLAY_RA_JOB_STEP_ONE, 1, &futureKeys[raFrames - 1]);
			mCoreMultiGBAStepFrame(&ctx->multi, curKeys, true, false, NULL);
			bool shadowOk = _finishShadowJob(ctx);
			mNetplayDrainPackets(ctx);
			if (shadowOk) {
				for (int j = 0; j < raFrames - 1; ++j) {
					memcpy(ctx->raPredKeys[j], ctx->raPredKeys[j + 1], sizeof(ctx->raPredKeys[j]));
				}
				memcpy(ctx->raPredKeys[raFrames - 1], futureKeys[raFrames - 1], sizeof(ctx->raPredKeys[raFrames - 1]));
				++ctx->raFastPathCount;
				if (sync) {
					mCoreSyncPostFrame(sync);
				}
			} else {
				ctx->raSynced = false;
			}
		} else {
			mCoreMultiGBAStepFrame(&ctx->multi, curKeys, true, false, NULL);
			mNetplayDrainPackets(ctx);
			uint32_t authFrame = ctx->multi.frame;
			mCoreMultiGBASaveSnapshotTo(&ctx->multi, authFrame, ctx->runAheadBaseSnap);
			_startShadowJob(ctx, mNETPLAY_RA_JOB_RESYNC, raFrames, futureKeys);
			bool shadowOk = _finishShadowJob(ctx);
			mNetplayDrainPackets(ctx);
			if (shadowOk) {
				for (int j = 0; j < raFrames; ++j) {
					memcpy(ctx->raPredKeys[j], futureKeys[j], sizeof(ctx->raPredKeys[j]));
				}
				ctx->raSynced = true;
				++ctx->raResyncCount;
				if (sync) {
					mCoreSyncPostFrame(sync);
				}
			} else {
				ctx->raSynced = false;
			}
		}
		return true;
	}

	// Single-group rollback run-ahead fallback
	mCoreMultiGBAStepFrame(&ctx->multi, curKeys, true, false, NULL);
	mNetplayDrainPackets(ctx);
	uint32_t authFrame = ctx->multi.frame;
	mCoreMultiGBASaveSnapshotTo(&ctx->multi, authFrame, ctx->runAheadBaseSnap);
	for (int j = 0; j < raFrames; ++j) {
		bool isFinal = (j == raFrames - 1);
		mCoreMultiGBAStepFrame(&ctx->multi, futureKeys[j], !isFinal, true, NULL);
	}
	if (!mCoreMultiGBARestoreSnapshotFrom(&ctx->multi, ctx->runAheadBaseSnap)) {
		snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Run-ahead failed to restore snapshot at frame %u", authFrame);
		mLOG(STATUS, ERROR, "Netplay disconnected: %s", ctx->errorMessage);
		ctx->disconnected = true;
		return false;
	}
	mNetplayDrainPackets(ctx);
	if (sync) {
		mCoreSyncPostFrame(sync);
	}
	return true;
}
