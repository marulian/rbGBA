/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include <mgba/core/run-ahead.h>

#include <mgba/core/core.h>
#include <mgba/core/log.h>
#include <mgba/core/sync.h>
#include <mgba/feature/video-logger.h>
#include <mgba/internal/defines.h>
#include <mgba-util/memory.h>

#ifdef M_CORE_GBA
#include <mgba/internal/gba/gba.h>
#endif
#ifdef M_CORE_GB
#include <mgba/internal/gb/gb.h>
#endif

static void _setCoreSuppression(struct mCore* core, bool suppressVideo, bool suppressFramePost, bool suppressAudio) {
	if (!core) {
		return;
	}
	switch (core->platform(core)) {
#ifdef M_CORE_GBA
	case mPLATFORM_GBA: {
		struct GBA* gba = core->board;
		gba->video.suppressVideo = suppressVideo;
		gba->video.suppressFramePost = suppressFramePost;
		gba->audio.suppressOutput = suppressAudio;
		break;
	}
#endif
#ifdef M_CORE_GB
	case mPLATFORM_GB: {
		struct GB* gb = core->board;
		gb->video.suppressVideo = suppressVideo;
		gb->video.suppressFramePost = suppressFramePost;
		gb->audio.suppressOutput = suppressAudio;
		break;
	}
#endif
	default:
		break;
	}
}

static void _flushVideoLogger(struct mCore* core) {
	if (core && core->videoLogger && core->videoLogger->wait) {
		core->videoLogger->wait(core->videoLogger);
	}
}

static bool _hasDynamicSensors(struct mCore* core) {
	if (!core) {
		return false;
	}
	switch (core->platform(core)) {
#ifdef M_CORE_GBA
	case mPLATFORM_GBA: {
		struct GBA* gba = core->board;
		if (gba->rotationSource || gba->luminanceSource) {
			return true;
		}
		if (gba->memory.hw.devices & (HW_RTC | HW_GYRO | HW_TILT | HW_LIGHT_SENSOR)) {
			return true;
		}
		if (gba->sio.driver) {
			return true;
		}
		return false;
	}
#endif
#ifdef M_CORE_GB
	case mPLATFORM_GB: {
		struct GB* gb = core->board;
		if (gb->memory.rotation || gb->memory.cam) {
			return true;
		}
		if (gb->memory.mbcType == GB_MBC3_RTC || gb->memory.mbcType == GB_HuC3 || gb->memory.mbcType == GB_TAMA5) {
			return true;
		}
		if (gb->sio.driver) {
			return true;
		}
		return false;
	}
#endif
	default:
		return false;
	}
}

static void _checkPrimarySramDirty(struct mCoreRunAheadContext* ctx) {
	switch (ctx->primary->platform(ctx->primary)) {
#ifdef M_CORE_GBA
	case mPLATFORM_GBA: {
		struct GBA* gba = ctx->primary->board;
		if ((int) gba->memory.savedata.type != ctx->lastSavedataType) {
			ctx->sramDirty = true;
			ctx->lastSavedataType = (int) gba->memory.savedata.type;
		}
		if (gba->memory.savedata.dirty && gba->memory.savedata.dirtAge != ctx->lastSramDirtAge) {
			ctx->sramDirty = true;
			ctx->lastSramDirtAge = gba->memory.savedata.dirtAge;
		} else if ((gba->memory.savedata.dirty & mSAVEDATA_DIRT_NEW) != 0) {
			ctx->sramDirty = true;
		}
		break;
	}
#endif
#ifdef M_CORE_GB
	case mPLATFORM_GB: {
		struct GB* gb = ctx->primary->board;
		if (gb->sramDirty && gb->sramDirtAge != ctx->lastSramDirtAge) {
			ctx->sramDirty = true;
			ctx->lastSramDirtAge = gb->sramDirtAge;
		} else if ((gb->sramDirty & mSAVEDATA_DIRT_NEW) != 0) {
			ctx->sramDirty = true;
		}
		break;
	}
#endif
	default:
		break;
	}
}

static void _syncSavedata(struct mCoreRunAheadContext* ctx) {
	void* sram = NULL;
	size_t size = ctx->primary->savedataClone(ctx->primary, &sram);
	if (!size || !sram) {
		free(sram);
		return;
	}
#ifdef M_CORE_GB
	if (ctx->primary->platform(ctx->primary) == mPLATFORM_GB) {
		struct GB* gb = ctx->primary->board;
		if (size > gb->sramSize) {
			size = gb->sramSize;
		}
	}
#endif
	if (size > 0) {
		ctx->secondary->savedataRestore(ctx->secondary, sram, size, true);
	}
	free(sram);
}

static void _runSecondaryStep(struct mCoreRunAheadContext* ctx, uint32_t keys, bool skipVideo) {
	ctx->secondary->setKeys(ctx->secondary, keys);
	_setCoreSuppression(ctx->secondary, skipVideo, true, true);
	ctx->secondary->runFrame(ctx->secondary);
	if (!skipVideo) {
		_flushVideoLogger(ctx->secondary);
	}
}

#ifndef DISABLE_THREADING
static THREAD_ENTRY _runAheadThread(void* context) {
	struct mCoreRunAheadContext* ctx = context;
	ThreadSetName("Run-Ahead");
	if (ctx->threadLogger) {
		mLogSetThreadLogger(ctx->threadLogger);
	}

	MutexLock(&ctx->mutex);
	while (ctx->running) {
		while (!ctx->hasWork && ctx->running) {
			ConditionWait(&ctx->workCond, &ctx->mutex);
		}
		if (!ctx->running) {
			break;
		}
		uint32_t keys = ctx->pendingKeys;
		bool skipVideo = ctx->pendingSkipVideo;
		ctx->hasWork = false;
		MutexUnlock(&ctx->mutex);

		_runSecondaryStep(ctx, keys, skipVideo);

		MutexLock(&ctx->mutex);
		ctx->workDone = true;
		ConditionWake(&ctx->doneCond);
	}
	MutexUnlock(&ctx->mutex);
	THREAD_EXIT(0);
}
#endif

bool mCoreRunAheadContextInit(struct mCoreRunAheadContext* ctx, struct mCore* primary, struct mCore* secondary, int frames, bool onThread) {
	memset(ctx, 0, sizeof(*ctx));
	if (!primary || !secondary || frames <= 0) {
		return false;
	}
	if (frames > mCORE_RUNAHEAD_MAX_FRAMES) {
		frames = mCORE_RUNAHEAD_MAX_FRAMES;
	}

	size_t stateSize = primary->stateSize(primary);
	if (!stateSize || secondary->stateSize(secondary) != stateSize) {
		return false;
	}
	void* stateBuffer = anonymousMemoryMap(stateSize);
	if (!stateBuffer) {
		return false;
	}

	ctx->primary = primary;
	ctx->secondary = secondary;
	ctx->frames = frames;
	ctx->stateBuffer = stateBuffer;
	ctx->stateSize = stateSize;
	ctx->lastPrimaryFrame = UINT32_MAX;
	ctx->lastSramDirtAge = UINT32_MAX;
	ctx->lastSavedataType = -2;
	ctx->synced = false;
	ctx->dirty = true;
	ctx->sramDirty = true;

	secondary->setSync(secondary, NULL);
	_setCoreSuppression(secondary, false, true, true);

#ifndef DISABLE_THREADING
	ctx->onThread = onThread;
	if (onThread) {
		ctx->running = true;
		ctx->hasWork = false;
		ctx->workDone = false;
		ctx->threadLogger = mLogGetThreadLogger();
		MutexInit(&ctx->mutex);
		ConditionInit(&ctx->workCond);
		ConditionInit(&ctx->doneCond);
		if (ThreadCreate(&ctx->thread, _runAheadThread, ctx) != 0) {
			ctx->running = false;
			ctx->onThread = false;
			ConditionDeinit(&ctx->doneCond);
			ConditionDeinit(&ctx->workCond);
			MutexDeinit(&ctx->mutex);
		}
	}
#else
	UNUSED(onThread);
#endif

	ctx->active = true;
	return true;
}

void mCoreRunAheadContextDeinit(struct mCoreRunAheadContext* ctx) {
	if (!ctx || !ctx->active) {
		return;
	}
#ifndef DISABLE_THREADING
	if (ctx->onThread) {
		MutexLock(&ctx->mutex);
		ctx->running = false;
		ctx->hasWork = false;
		ConditionWake(&ctx->workCond);
		MutexUnlock(&ctx->mutex);
		ThreadJoin(&ctx->thread);
		ConditionDeinit(&ctx->doneCond);
		ConditionDeinit(&ctx->workCond);
		MutexDeinit(&ctx->mutex);
		ctx->onThread = false;
	}
#endif
	_setCoreSuppression(ctx->primary, false, false, false);
	if (ctx->secondary) {
		_setCoreSuppression(ctx->secondary, false, false, false);
	}
	if (ctx->stateBuffer) {
		mappedMemoryFree(ctx->stateBuffer, ctx->stateSize);
		ctx->stateBuffer = NULL;
		ctx->stateSize = 0;
	}
	ctx->active = false;
}

bool mCoreRunAheadIsActive(const struct mCoreRunAheadContext* ctx) {
	return ctx && ctx->active && ctx->frames > 0 && ctx->primary && ctx->secondary;
}

void mCoreRunAheadMarkDirty(struct mCoreRunAheadContext* ctx, bool sramDirty) {
	if (!ctx || !ctx->active) {
		return;
	}
	_setCoreSuppression(ctx->primary, false, false, false);
	ctx->dirty = true;
	if (sramDirty) {
		ctx->sramDirty = true;
	}
}

void mCoreRunAheadReset(struct mCoreRunAheadContext* ctx) {
	if (!ctx || !ctx->active) {
		return;
	}
	ctx->secondary->reset(ctx->secondary);
	ctx->secondary->setSync(ctx->secondary, NULL);
	_setCoreSuppression(ctx->secondary, false, true, true);
	ctx->synced = false;
	ctx->dirty = true;
	ctx->sramDirty = true;
	ctx->lastPrimaryFrame = UINT32_MAX;
	ctx->lastSramDirtAge = UINT32_MAX;
	ctx->lastSavedataType = -2;
}

void mCoreRunAheadStep(struct mCoreRunAheadContext* ctx, struct mCoreSync* sync) {
	if (!mCoreRunAheadIsActive(ctx)) {
		return;
	}

	uint32_t keys = ctx->primary->getKeys(ctx->primary);
	uint32_t primaryFrame = ctx->primary->frameCounter(ctx->primary);
	bool forceResync = _hasDynamicSensors(ctx->primary);

	bool canFastPath = ctx->synced && !ctx->dirty && !ctx->sramDirty && !forceResync &&
		keys == ctx->lastInput && primaryFrame == ctx->lastPrimaryFrame;

	if (canFastPath) {
#ifndef DISABLE_THREADING
		if (ctx->onThread) {
			MutexLock(&ctx->mutex);
			ctx->pendingKeys = keys;
			ctx->pendingSkipVideo = false;
			ctx->workDone = false;
			ctx->hasWork = true;
			ConditionWake(&ctx->workCond);
			MutexUnlock(&ctx->mutex);

			_setCoreSuppression(ctx->primary, true, true, false);
			ctx->primary->runFrame(ctx->primary);

			MutexLock(&ctx->mutex);
			while (!ctx->workDone) {
				ConditionWait(&ctx->doneCond, &ctx->mutex);
			}
			MutexUnlock(&ctx->mutex);
		} else
#endif
		{
			_setCoreSuppression(ctx->primary, true, true, false);
			ctx->primary->runFrame(ctx->primary);
			_runSecondaryStep(ctx, keys, false);
		}

		_checkPrimarySramDirty(ctx);
		ctx->lastPrimaryFrame = ctx->primary->frameCounter(ctx->primary);
		++ctx->fastPathCount;
		mCoreSyncPostFrame(sync);
		return;
	}

	// Resync path: advance primary by 1 canonical frame (audio enabled, video skipped),
	// snapshot primary state + savedata into secondary, and step secondary K frames ahead.
	_setCoreSuppression(ctx->primary, true, true, false);
	ctx->primary->runFrame(ctx->primary);
	_checkPrimarySramDirty(ctx);

	if (ctx->primary->saveState(ctx->primary, ctx->stateBuffer)) {
		if (ctx->secondary->loadState(ctx->secondary, ctx->stateBuffer)) {
			if (!ctx->synced || ctx->sramDirty) {
				_syncSavedata(ctx);
			}
			ctx->secondary->setKeys(ctx->secondary, keys);
			int i;
			for (i = 0; i < ctx->frames; ++i) {
				bool skipVideo = (i + 1 < ctx->frames);
				_setCoreSuppression(ctx->secondary, skipVideo, true, true);
				ctx->secondary->runFrame(ctx->secondary);
				if (!skipVideo) {
					_flushVideoLogger(ctx->secondary);
				}
			}
			ctx->synced = true;
			ctx->dirty = false;
			ctx->sramDirty = false;
		} else {
			ctx->synced = false;
		}
	} else {
		ctx->synced = false;
	}

	ctx->lastInput = keys;
	ctx->lastPrimaryFrame = ctx->primary->frameCounter(ctx->primary);
	++ctx->resyncCount;
	mCoreSyncPostFrame(sync);
}

void mCoreRunAheadSetVideoBuffer(struct mCoreRunAheadContext* ctx, mColor* buffer, size_t stride) {
	if (!ctx) {
		return;
	}
	if (ctx->primary) {
		ctx->primary->setVideoBuffer(ctx->primary, buffer, stride);
	}
	if (ctx->secondary) {
		ctx->secondary->setVideoBuffer(ctx->secondary, buffer, stride);
	}
}

void mCoreRunAheadSetVideoGLTex(struct mCoreRunAheadContext* ctx, unsigned texid) {
	if (!ctx) {
		return;
	}
	if (ctx->primary) {
		ctx->primary->setVideoGLTex(ctx->primary, texid);
	}
	if (ctx->secondary) {
		ctx->secondary->setVideoGLTex(ctx->secondary, texid);
	}
}
