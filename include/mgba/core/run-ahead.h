/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#ifndef M_CORE_RUN_AHEAD_H
#define M_CORE_RUN_AHEAD_H

#include <mgba-util/common.h>

CXX_GUARD_START

#include <mgba/core/interface.h>
#ifndef DISABLE_THREADING
#include <mgba-util/threading.h>
#endif

#define mCORE_RUNAHEAD_MAX_FRAMES 6

struct mCore;
struct mCoreSync;

struct mCoreRunAheadContext {
	struct mCore* primary;
	struct mCore* secondary;
	int frames;

	void* stateBuffer;
	size_t stateSize;

	uint32_t lastInput;
	uint32_t lastPrimaryFrame;
	uint32_t lastSramDirtAge;
	int lastSavedataType;

	bool active;
	bool synced;
	bool dirty;
	bool sramDirty;

	uint64_t fastPathCount;
	uint64_t resyncCount;

#ifndef DISABLE_THREADING
	bool onThread;
	Thread thread;
	Mutex mutex;
	Condition workCond;
	Condition doneCond;
	bool running;
	bool hasWork;
	bool workDone;
	uint32_t pendingKeys;
	bool pendingSkipVideo;
	struct mLogger* threadLogger;
#endif
};

void mCoreSetSuppression(struct mCore* core, bool suppressVideo, bool suppressFramePost, bool suppressAudio);
void mCoreFlushVideoLogger(struct mCore* core);

bool mCoreRunAheadContextInit(struct mCoreRunAheadContext* ctx, struct mCore* primary, struct mCore* secondary, int frames, bool onThread);
void mCoreRunAheadContextDeinit(struct mCoreRunAheadContext* ctx);

bool mCoreRunAheadIsActive(const struct mCoreRunAheadContext* ctx);
void mCoreRunAheadMarkDirty(struct mCoreRunAheadContext* ctx, bool sramDirty);
void mCoreRunAheadReset(struct mCoreRunAheadContext* ctx);
void mCoreRunAheadStep(struct mCoreRunAheadContext* ctx, struct mCoreSync* sync);

void mCoreRunAheadSetVideoBuffer(struct mCoreRunAheadContext* ctx, mColor* buffer, size_t stride);
void mCoreRunAheadSetVideoGLTex(struct mCoreRunAheadContext* ctx, unsigned texid);

CXX_GUARD_END

#endif
