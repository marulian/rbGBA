/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "netplay-internal.h"

#include <mgba/core/core.h>
#include <mgba/core/log.h>
#include <mgba/core/sync.h>
#include <mgba/feature/video-logger.h>
#include <mgba/internal/arm/arm.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/io.h>
#include <mgba/internal/gba/memory.h>
#include <mgba/internal/gba/savedata.h>
#include <mgba/internal/gba/serialize.h>
#include <mgba-util/crc32.h>
#include <mgba-util/memory.h>
#include <mgba-util/vfs.h>

#include <limits.h>
#include <stdlib.h>
#include <string.h>

static_assert(sizeof(struct GBASerializedState) == mCORE_NETPLAY_GBA_STATE_SIZE, "Unexpected GBASerializedState size");

static void _netplaySleep(struct mLockstepUser* user) {
	struct mNetplayLockstepUser* nu = (struct mNetplayLockstepUser*) user;
	nu->sleeping = true;
}

static void _netplayWake(struct mLockstepUser* user) {
	struct mNetplayLockstepUser* nu = (struct mNetplayLockstepUser*) user;
	nu->sleeping = false;
}

static int _netplayRequestedId(struct mLockstepUser* user) {
	struct mNetplayLockstepUser* nu = (struct mNetplayLockstepUser*) user;
	return nu->slot;
}

static void _netplayYield(struct mLockstepUser* user) {
	UNUSED(user);
}

static time_t _netplayRtcUnixTime(struct mRTCSource* source) {
	struct mNetplayRTCSource* rtc = (struct mNetplayRTCSource*) source;
	const struct mCoreMultiGBA* multi = rtc->owner;
	int64_t elapsedSec = ((int64_t) multi->frame * (int64_t) VIDEO_TOTAL_LENGTH) / (int64_t) GBA_ARM7TDMI_FREQUENCY;
	return (time_t) (multi->sessionRtcEpoch + elapsedSec);
}

static size_t _copySavedataOut(const struct GBASavedata* sd, void* dst, size_t maxBytes) {
	if (!sd || sd->type == GBA_SAVEDATA_FORCE_NONE) {
		return 0;
	}
	if (sd->type == GBA_SAVEDATA_AUTODETECT) {
		if (!sd->vf) {
			return 0;
		}
		ssize_t fsize = sd->vf->size(sd->vf);
		if (fsize <= 0) {
			return 0;
		}
		size_t toRead = (size_t) fsize;
		if (toRead > maxBytes) {
			toRead = maxBytes;
		}
		sd->vf->seek(sd->vf, 0, SEEK_SET);
		ssize_t read = sd->vf->read(sd->vf, dst, toRead);
		return read > 0 ? (size_t) read : 0;
	}
	if (!sd->data) {
		return 0;
	}
	size_t size = GBASavedataSize(sd);
	if (!size || size > maxBytes) {
		return 0;
	}
	memcpy(dst, sd->data, size);
	return size;
}

static void _restoreSavedataIn(struct GBASavedata* sd, int savedType, const void* src, uint32_t size) {
	if (!sd) {
		return;
	}
	if (sd->type != savedType) {
		GBASavedataForceType(sd, (enum GBASavedataType) savedType);
	}
	if (savedType == GBA_SAVEDATA_AUTODETECT) {
		if (sd->vf) {
			sd->vf->truncate(sd->vf, size);
			if (size > 0 && src) {
				sd->vf->seek(sd->vf, 0, SEEK_SET);
				sd->vf->write(sd->vf, src, size);
			}
		}
		return;
	}
	if (size > 0 && sd->data && savedType != GBA_SAVEDATA_FORCE_NONE) {
		size_t curSize = GBASavedataSize(sd);
		size_t copySize = size < curSize ? size : curSize;
		memcpy(sd->data, src, copySize);
	}
}

void mNetplayForceDeterministicCoreConfig(struct mCore* core, struct mNetplayRTCSource* rtcSource) {
	struct GBA* gba = core->board;
	gba->idleOptimization = IDLE_LOOP_IGNORE;
	gba->idleLoop = GBA_IDLE_LOOP_NONE;
	gba->allowOpposingDirections = false;
	gba->vbaBugCompat = true;
	gba->audio.masterVolume = GBA_AUDIO_VOLUME_MAX;
	gba->audio.forceDisableChA = false;
	gba->audio.forceDisableChB = false;
	for (int c = 0; c < 4; ++c) {
		gba->audio.psg.forceDisableCh[c] = false;
	}
	gba->audio.suppressInterrupt = true;
	gba->video.frameskip = 0;
	gba->video.frameskipCounter = 0;
	gba->memory.hw.devices &= ~(HW_GB_PLAYER | HW_GB_PLAYER_DETECTION);
	gba->rtcSource = &rtcSource->d;
	gba->memory.hw.rtc.useUtc = true;
}

void mNetplayCaptureSavePayload(struct mCore* core, struct mNetplaySavePayload* out) {
	memset(out, 0, sizeof(*out));
	struct GBA* gba = core->board;
	out->saveType = (int32_t) gba->memory.savedata.type;
	out->hasRtc = (gba->memory.hw.devices & HW_RTC) ? 1 : 0;
	out->rtcControl = gba->memory.hw.rtc.control;
	memcpy(out->rtcTime, gba->memory.hw.rtc.time, sizeof(out->rtcTime));
	out->rtcLastLatch = (int64_t) gba->memory.hw.rtc.lastLatch;
	out->rtcOffset = (int64_t) gba->memory.hw.rtc.offset;

	void* cloned = NULL;
	size_t size = core->savedataClone(core, &cloned);
	if (cloned && size > 0) {
		if (size > mCORE_NETPLAY_MAX_SAVE_SIZE) {
			size = mCORE_NETPLAY_MAX_SAVE_SIZE;
		}
		memcpy(out->data, cloned, size);
		out->totalSize = (uint32_t) size;
	}
	free(cloned);
}

void mNetplayApplySavePayload(struct mCore* core, const struct mNetplaySavePayload* in) {
	struct GBA* gba = core->board;
	struct VFile* memVf = VFileMemChunk(in->totalSize > 0 ? in->data : NULL, in->totalSize);
	if (memVf) {
		GBASavedataMask(&gba->memory.savedata, memVf, false);
	}
	enum GBASavedataType targetType = (enum GBASavedataType) in->saveType;
	if (targetType != GBA_SAVEDATA_AUTODETECT && targetType != GBA_SAVEDATA_FORCE_NONE) {
		GBASavedataForceType(&gba->memory.savedata, targetType);
		if (in->totalSize > 0 && gba->memory.savedata.data) {
			size_t curSize = GBASavedataSize(&gba->memory.savedata);
			size_t copySize = in->totalSize < curSize ? in->totalSize : curSize;
			memcpy(gba->memory.savedata.data, in->data, copySize);
		}
	}
	gba->memory.savedata.dirty = 0;
	gba->memory.savedata.dirtAge = 0;

	if (in->hasRtc) {
		if (!(gba->memory.hw.devices & HW_RTC)) {
			GBAHardwareInitRTC(&gba->memory.hw);
		}
		GBAPristineCow(gba);
		gba->memory.hw.rtc.control = in->rtcControl;
		memcpy(gba->memory.hw.rtc.time, in->rtcTime, sizeof(gba->memory.hw.rtc.time));
		gba->memory.hw.rtc.lastLatch = (time_t) in->rtcLastLatch;
		gba->memory.hw.rtc.offset = (time_t) in->rtcOffset;
		gba->memory.hw.rtc.useUtc = true;
	}
}

bool mCoreMultiGBAInitEx(struct mCoreMultiGBA* multi, struct mCore* const* cores, int numPlayers, int localPlayer, int64_t rtcEpoch, bool allocSnapshotRing) {
	memset(multi, 0, sizeof(*multi));
	if (!cores || numPlayers < 2 || numPlayers > mCORE_NETPLAY_MAX_PLAYERS) {
		return false;
	}
	if (localPlayer < 0 || localPlayer >= numPlayers) {
		return false;
	}
	for (int i = 0; i < numPlayers; ++i) {
		if (!cores[i] || cores[i]->platform(cores[i]) != mPLATFORM_GBA) {
			return false;
		}
	}

	size_t slabSize = 0;
	struct mCoreMultiGBASnapshot* snapshots = NULL;
	if (allocSnapshotRing) {
		slabSize = sizeof(struct mCoreMultiGBASnapshot) * mCORE_NETPLAY_RING_SIZE;
		snapshots = anonymousMemoryMap(slabSize);
		if (!snapshots) {
			return false;
		}
		memset(snapshots, 0, slabSize);
	}

	for (int i = 0; i < numPlayers; ++i) {
		multi->cores[i] = cores[i];
	}
	multi->numPlayers = numPlayers;
	multi->localPlayer = localPlayer;
	multi->sessionRtcEpoch = rtcEpoch;
	multi->frame = 0;
	multi->snapshots = snapshots;
	multi->snapshotSlabSize = slabSize;

	for (int i = 0; i < numPlayers; ++i) {
		multi->rtcSources[i].owner = multi;
		multi->rtcSources[i].d.sample = NULL;
		multi->rtcSources[i].d.unixTime = _netplayRtcUnixTime;
		multi->rtcSources[i].d.serialize = NULL;
		multi->rtcSources[i].d.deserialize = NULL;

		mNetplayForceDeterministicCoreConfig(multi->cores[i], &multi->rtcSources[i]);
		multi->cores[i]->reset(multi->cores[i]);
		mNetplayForceDeterministicCoreConfig(multi->cores[i], &multi->rtcSources[i]);
	}

	GBASIOLockstepCoordinatorInit(&multi->coordinator);
	for (int i = 0; i < numPlayers; ++i) {
		multi->users[i].owner = multi;
		multi->users[i].slot = i;
		multi->users[i].sleeping = false;
		memset(&multi->users[i].d, 0, sizeof(multi->users[i].d));
		multi->users[i].d.sleep = _netplaySleep;
		multi->users[i].d.wake = _netplayWake;
		multi->users[i].d.requestedId = _netplayRequestedId;
		multi->users[i].d.yield = _netplayYield;

		GBASIOLockstepDriverCreate(&multi->drivers[i], &multi->users[i].d);
		GBASIOLockstepCoordinatorAttach(&multi->coordinator, &multi->drivers[i]);
		multi->cores[i]->setPeripheral(multi->cores[i], mPERIPH_GBA_LINK_PORT, &multi->drivers[i].d);
	}

	for (int i = 0; i < numPlayers; ++i) {
		if (i == localPlayer) {
			mCoreSetSuppression(multi->cores[i], false, true, false);
		} else {
			multi->cores[i]->setSync(multi->cores[i], NULL);
			mCoreSetSuppression(multi->cores[i], true, true, true);
		}
	}

	multi->initialized = true;
	return true;
}

bool mCoreMultiGBAInit(struct mCoreMultiGBA* multi, struct mCore* const* cores, int numPlayers, int localPlayer, int64_t rtcEpoch) {
	return mCoreMultiGBAInitEx(multi, cores, numPlayers, localPlayer, rtcEpoch, true);
}

void mCoreMultiGBADeinit(struct mCoreMultiGBA* multi) {
	if (!multi || !multi->initialized) {
		return;
	}
	for (int i = 0; i < multi->numPlayers; ++i) {
		if (multi->cores[i]) {
			struct GBA* gba = multi->cores[i]->board;
			if (gba) {
				if (gba->sio.driver == &multi->drivers[i].d) {
					multi->cores[i]->setPeripheral(multi->cores[i], mPERIPH_GBA_LINK_PORT, NULL);
				}
				gba->audio.suppressInterrupt = false;
			}
			mCoreSetSuppression(multi->cores[i], false, false, false);
		}
		if (multi->drivers[i].coordinator == &multi->coordinator) {
			GBASIOLockstepCoordinatorDetach(&multi->coordinator, &multi->drivers[i]);
		}
	}
	GBASIOLockstepCoordinatorDeinit(&multi->coordinator);

	if (multi->snapshots) {
		mappedMemoryFree(multi->snapshots, multi->snapshotSlabSize);
		multi->snapshots = NULL;
		multi->snapshotSlabSize = 0;
	}
	multi->initialized = false;
}

static bool _eventPrecedes(const struct mTiming* timing, const struct mTimingEvent* a, const struct mTimingEvent* b) {
	const struct mTimingEvent* cur = timing->root ? timing->root : timing->reroot;
	while (cur) {
		if (cur == a) {
			return true;
		}
		if (cur == b) {
			return false;
		}
		cur = cur->next;
	}
	return false;
}

static void _saveSlotSnapshot(struct mCoreMultiGBA* multi, int i, struct mCoreGBASlotSnapshot* slot) {
	memset(slot->coreState, 0, mCORE_NETPLAY_GBA_STATE_SIZE);
	memset(slot->lockstepState, 0, GBA_SIO_LOCKSTEP_STATE_SIZE);

	struct GBA* gba = multi->cores[i]->board;
	multi->cores[i]->saveState(multi->cores[i], slot->coreState);
	GBASIOLockstepDriverSaveStateInPlace(&multi->drivers[i].d, slot->lockstepState, GBA_SIO_LOCKSTEP_STATE_SIZE);
	slot->sleeping = multi->users[i].sleeping;
	slot->psgCh1 = gba->audio.psg.ch1;
	slot->psgCh2 = gba->audio.psg.ch2;
	slot->psgCh3 = gba->audio.psg.ch3;
	slot->psgCh4 = gba->audio.psg.ch4;
	slot->soundcntX = gba->memory.io[GBA_REG(SOUNDCNT_X)];
	slot->psgPlaying[0] = gba->audio.psg.playingCh1;
	slot->psgPlaying[1] = gba->audio.psg.playingCh2;
	slot->psgPlaying[2] = gba->audio.psg.playingCh3;
	slot->psgPlaying[3] = gba->audio.psg.playingCh4;
	slot->psgEnable = gba->audio.psg.enable;
	slot->psgFrame = gba->audio.psg.frame;
	slot->psgSkipFrame = gba->audio.psg.skipFrame;
	slot->audioLastSample = gba->audio.lastSample;
	slot->audioSampleIndex = gba->audio.sampleIndex;
	slot->videoStallMask = gba->video.stallMask;
	memcpy(slot->dma, gba->memory.dma, sizeof(slot->dma));
	slot->activeDMA = gba->memory.activeDMA;
	slot->performingDMA = gba->performingDMA;
	slot->cpuBlocked = gba->cpuBlocked;
	slot->dmaEventScheduled = mTimingIsScheduled(&gba->timing, &gba->memory.dmaEvent);
	slot->dmaEventWhen = (int32_t) (gba->memory.dmaEvent.when - mTimingCurrentTime(&gba->timing));
	slot->sioMode = gba->sio.mode;
	slot->sioSiocnt = gba->sio.siocnt;
	slot->sioRcnt = gba->sio.rcnt;
	slot->sioCompleteScheduled = mTimingIsScheduled(&gba->timing, &gba->sio.completeEvent);
	slot->sioCompleteBeforeLockstep = slot->sioCompleteScheduled &&
	    _eventPrecedes(&gba->timing, &gba->sio.completeEvent, &multi->drivers[i].event);
	slot->sioCompleteWhen = (int32_t) (gba->sio.completeEvent.when - mTimingCurrentTime(&gba->timing));
	slot->cpuPrefetch[0] = gba->cpu->prefetch[0];
	slot->cpuPrefetch[1] = gba->cpu->prefetch[1];
	slot->biosPrefetch = gba->memory.biosPrefetch;
	slot->rtcLastLatch = (int64_t) gba->memory.hw.rtc.lastLatch;
	slot->rtcOffset = (int64_t) gba->memory.hw.rtc.offset;
	slot->savedataType = (int) gba->memory.savedata.type;
	slot->savedataSize = (uint32_t) _copySavedataOut(&gba->memory.savedata, slot->savedata, mCORE_NETPLAY_MAX_SAVE_SIZE);
}

static bool _restoreSlotSnapshot(struct mCoreMultiGBA* multi, int i, const struct mCoreGBASlotSnapshot* slot) {
	struct GBA* gba = multi->cores[i]->board;
	mTimingDeschedule(&gba->timing, &gba->sio.completeEvent);
	if (slot->sioCompleteScheduled && slot->sioCompleteBeforeLockstep) {
		mTimingSchedule(&gba->timing, &gba->sio.completeEvent, slot->sioCompleteWhen);
	}
	if (!GBASIOLockstepDriverLoadStateInPlace(&multi->drivers[i].d, slot->lockstepState, GBA_SIO_LOCKSTEP_STATE_SIZE)) {
		return false;
	}
	multi->users[i].sleeping = slot->sleeping;
	gba->cpu->prefetch[0] = slot->cpuPrefetch[0];
	gba->cpu->prefetch[1] = slot->cpuPrefetch[1];
	gba->memory.biosPrefetch = slot->biosPrefetch;
	gba->audio.psg.ch1 = slot->psgCh1;
	gba->audio.psg.ch2 = slot->psgCh2;
	gba->audio.psg.ch3 = slot->psgCh3;
	gba->audio.psg.ch4 = slot->psgCh4;
	gba->memory.io[GBA_REG(SOUNDCNT_X)] = slot->soundcntX;
	gba->audio.psg.playingCh1 = slot->psgPlaying[0];
	gba->audio.psg.playingCh2 = slot->psgPlaying[1];
	gba->audio.psg.playingCh3 = slot->psgPlaying[2];
	gba->audio.psg.playingCh4 = slot->psgPlaying[3];
	gba->audio.psg.enable = slot->psgEnable;
	gba->audio.psg.frame = slot->psgFrame;
	gba->audio.psg.skipFrame = slot->psgSkipFrame;
	gba->audio.lastSample = slot->audioLastSample;
	gba->audio.sampleIndex = slot->audioSampleIndex;
	gba->video.stallMask = slot->videoStallMask;
	memcpy(gba->memory.dma, slot->dma, sizeof(gba->memory.dma));
	gba->memory.activeDMA = slot->activeDMA;
	gba->performingDMA = slot->performingDMA;
	gba->cpuBlocked = slot->cpuBlocked;
	mTimingDeschedule(&gba->timing, &gba->memory.dmaEvent);
	if (slot->dmaEventScheduled) {
		mTimingSchedule(&gba->timing, &gba->memory.dmaEvent, slot->dmaEventWhen);
	} else {
		gba->memory.dmaEvent.when = mTimingCurrentTime(&gba->timing) + slot->dmaEventWhen;
	}
	gba->sio.mode = slot->sioMode;
	gba->sio.siocnt = slot->sioSiocnt;
	gba->sio.rcnt = slot->sioRcnt;
	if (slot->sioCompleteScheduled && !slot->sioCompleteBeforeLockstep) {
		mTimingSchedule(&gba->timing, &gba->sio.completeEvent, slot->sioCompleteWhen);
	} else if (!slot->sioCompleteScheduled) {
		gba->sio.completeEvent.when = mTimingCurrentTime(&gba->timing) + slot->sioCompleteWhen;
	}
	gba->memory.hw.rtc.lastLatch = (time_t) slot->rtcLastLatch;
	gba->memory.hw.rtc.offset = (time_t) slot->rtcOffset;
	_restoreSavedataIn(&gba->memory.savedata, slot->savedataType, slot->savedata, slot->savedataSize);
	if (gba->timing.reroot) {
		gba->timing.root = gba->timing.reroot;
		gba->timing.reroot = NULL;
	}
	gba->cpu->nextEvent = gba->timing.root ? (gba->timing.root->when - gba->timing.masterCycles) : INT_MAX;
	gba->earlyExit = false;
	return true;
}

void mCoreMultiGBASaveSnapshotTo(struct mCoreMultiGBA* multi, uint32_t frame, struct mCoreMultiGBASnapshot* snap) {
	if (!multi || !multi->initialized || !snap) {
		return;
	}
	int n = multi->numPlayers;
	snap->frame = frame;
	snap->numPlayers = n;
	snap->valid = true;

	for (int i = 0; i < n; ++i) {
		_saveSlotSnapshot(multi, i, &snap->slots[i]);
	}
}

void mCoreMultiGBASaveSnapshot(struct mCoreMultiGBA* multi, uint32_t frame) {
	if (!multi || !multi->initialized || !multi->snapshots) {
		return;
	}
	mCoreMultiGBASaveSnapshotTo(multi, frame, &multi->snapshots[frame % mCORE_NETPLAY_RING_SIZE]);
}

bool mCoreMultiGBARestoreSnapshotFrom(struct mCoreMultiGBA* multi, const struct mCoreMultiGBASnapshot* snap) {
	if (!multi || !multi->initialized || !snap || !snap->valid || snap->numPlayers != multi->numPlayers) {
		return false;
	}
	int n = multi->numPlayers;

	struct GBASIODriver* savedDrivers[mCORE_NETPLAY_MAX_PLAYERS] = {0};
	for (int i = 0; i < n; ++i) {
		savedDrivers[i] = ((struct GBA*) multi->cores[i]->board)->sio.driver;
		((struct GBA*) multi->cores[i]->board)->sio.driver = NULL;
	}

	bool loadOk = true;
	for (int i = 0; i < n; ++i) {
		if (!multi->cores[i]->loadState(multi->cores[i], snap->slots[i].coreState)) {
			loadOk = false;
			break;
		}
	}
	for (int i = 0; i < n; ++i) {
		((struct GBA*) multi->cores[i]->board)->sio.driver = savedDrivers[i];
	}
	if (!loadOk) {
		return false;
	}

	// Restore player 0 first so GBASIOLockstepCoordinator shared state is restored before secondary players
	for (int i = 0; i < n; ++i) {
		if (!_restoreSlotSnapshot(multi, i, &snap->slots[i])) {
			return false;
		}
	}

	multi->frame = snap->frame;
	return true;
}

bool mCoreMultiGBARestoreSnapshot(struct mCoreMultiGBA* multi, uint32_t frame) {
	if (!multi || !multi->initialized || !multi->snapshots) {
		return false;
	}
	const struct mCoreMultiGBASnapshot* snap = &multi->snapshots[frame % mCORE_NETPLAY_RING_SIZE];
	if (!snap->valid || snap->frame != frame) {
		return false;
	}
	return mCoreMultiGBARestoreSnapshotFrom(multi, snap);
}

void mCoreMultiGBAStepFrame(struct mCoreMultiGBA* multi, const uint16_t keys[mCORE_NETPLAY_MAX_PLAYERS], bool suppressVisibleVideo, bool suppressVisibleAudio, struct mCoreSync* sync) {
	if (!multi || !multi->initialized) {
		return;
	}
	int n = multi->numPlayers;
	struct GBA* gbas[mCORE_NETPLAY_MAX_PLAYERS] = {0};
	uint32_t targets[mCORE_NETPLAY_MAX_PLAYERS] = {0};

	for (int i = 0; i < n; ++i) {
		multi->cores[i]->setKeys(multi->cores[i], keys[i]);
		if (i == multi->localPlayer) {
			mCoreSetSuppression(multi->cores[i], suppressVisibleVideo, true, suppressVisibleAudio);
		} else {
			mCoreSetSuppression(multi->cores[i], true, true, true);
		}
		gbas[i] = multi->cores[i]->board;
		targets[i] = gbas[i]->video.frameCounter + 1;
	}

	int maxIter = 4096 * n;
	for (int iter = 0; iter < maxIter; ++iter) {
		bool anyNeed = false;
		bool need[mCORE_NETPLAY_MAX_PLAYERS] = {false};
		for (int i = 0; i < n; ++i) {
			need[i] = ((int32_t) (targets[i] - gbas[i]->video.frameCounter) > 0);
			if (need[i]) {
				anyNeed = true;
			}
		}
		if (!anyNeed) {
			break;
		}

		int chosen = -1;
		int32_t bestT = 0;
		for (int i = 0; i < n; ++i) {
			if (need[i] && !multi->users[i].sleeping) {
				int32_t t = GBASIOLockstepDriverCurrentTime(&multi->drivers[i]);
				if (chosen < 0 || (int32_t) ((uint32_t) t - (uint32_t) bestT) < 0) {
					chosen = i;
					bestT = t;
				}
			}
		}
		if (chosen < 0) {
			for (int i = 0; i < n; ++i) {
				if (!multi->users[i].sleeping) {
					int32_t t = GBASIOLockstepDriverCurrentTime(&multi->drivers[i]);
					if (chosen < 0 || (int32_t) ((uint32_t) t - (uint32_t) bestT) < 0) {
						chosen = i;
						bestT = t;
					}
				}
			}
		}
		if (chosen < 0) {
			mLOG(STATUS, WARN, "MultiGBA lockstep deadlock detected (all cores sleeping)");
			break;
		}

		ARMRunLoop(multi->cores[chosen]->cpu);
	}

	if (!suppressVisibleVideo) {
		mCoreFlushVideoLogger(multi->cores[multi->localPlayer]);
		if (sync) {
			mCoreSyncPostFrame(sync);
		}
	}

	++multi->frame;
}

uint32_t mCoreMultiGBASnapshotChecksum(const struct mCoreMultiGBASnapshot* snap) {
	if (!snap || !snap->valid || snap->numPlayers < 2 || snap->numPlayers > mCORE_NETPLAY_MAX_PLAYERS) {
		return 0;
	}
	uint32_t crc = 0;
	for (int i = 0; i < snap->numPlayers; ++i) {
		const struct mCoreGBASlotSnapshot* slot = &snap->slots[i];
		crc = crc32(crc, slot->coreState, mCORE_NETPLAY_GBA_STATE_SIZE);
		crc = crc32(crc, slot->lockstepState, GBA_SIO_LOCKSTEP_STATE_SIZE);
		if (slot->savedataSize > 0) {
			crc = crc32(crc, slot->savedata, slot->savedataSize);
		}
		int64_t rtcData[2] = { slot->rtcLastLatch, slot->rtcOffset };
		crc = crc32(crc, (const uint8_t*) rtcData, sizeof(rtcData));
	}
	return crc;
}
