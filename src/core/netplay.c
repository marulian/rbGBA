/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include <mgba/core/netplay.h>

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

#ifndef _WIN32
#include <time.h>
#endif

static_assert(sizeof(struct GBASerializedState) == mCORE_NETPLAY_GBA_STATE_SIZE, "Unexpected GBASerializedState size");

#define NP_HEADER_SIZE 12
#define NP_HELLO_SIZE (NP_HEADER_SIZE + 28)
#define NP_REJECT_SIZE (NP_HEADER_SIZE + 4)
#define NP_SAVE_HEADER_SIZE 44
#define NP_SAVE_CHUNK_MAX_PKT (NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE + mCORE_NETPLAY_SAVE_CHUNK)
#define NP_SAVE_ACK_SIZE (NP_HEADER_SIZE + 20)
#define NP_START_SIZE (NP_HEADER_SIZE + 8)
#define NP_START_ACK_SIZE NP_HEADER_SIZE
#define NP_INPUT_BASE_SIZE (NP_HEADER_SIZE + 24)
#define NP_INPUT_MAX_PKT (NP_INPUT_BASE_SIZE + mCORE_NETPLAY_REDUNDANCY * 2)
#define NP_BYE_SIZE NP_HEADER_SIZE

enum mCoreNetplayPacketType {
	NP_PKT_HELLO = 1,
	NP_PKT_HELLO_ACK = 2,
	NP_PKT_REJECT = 3,
	NP_PKT_SAVE_CHUNK = 4,
	NP_PKT_SAVE_ACK = 5,
	NP_PKT_START = 6,
	NP_PKT_START_ACK = 7,
	NP_PKT_INPUT = 8,
	NP_PKT_BYE = 9,
};

enum mCoreNetplayRejectReason {
	NP_REJECT_VERSION = 1,
	NP_REJECT_PLATFORM = 2,
	NP_REJECT_SLOT0_ROM = 3,
	NP_REJECT_SLOT1_ROM = 4,
	NP_REJECT_BIOS = 5,
	NP_REJECT_SKIP_BIOS = 6,
};

static uint64_t _nowMs(void) {
#ifdef _WIN32
	return (uint64_t) GetTickCount64();
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t) ts.tv_sec * 1000ULL + (uint64_t) (ts.tv_nsec / 1000000ULL);
#endif
}

static void _setCoreSuppression(struct mCore* core, bool suppressVideo, bool suppressFramePost, bool suppressAudio) {
	if (!core || core->platform(core) != mPLATFORM_GBA) {
		return;
	}
	struct GBA* gba = core->board;
	gba->video.suppressVideo = suppressVideo;
	gba->video.suppressFramePost = suppressFramePost;
	gba->audio.suppressOutput = suppressAudio;
}

static void _flushVideoLogger(struct mCore* core) {
	if (core && core->videoLogger && core->videoLogger->wait) {
		core->videoLogger->wait(core->videoLogger);
	}
}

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
	const struct mCoreDualGBA* dual = rtc->owner;
	int64_t elapsedSec = ((int64_t) dual->frame * (int64_t) VIDEO_TOTAL_LENGTH) / (int64_t) GBA_ARM7TDMI_FREQUENCY;
	return (time_t) (dual->sessionRtcEpoch + elapsedSec);
}

static size_t _copySavedataOut(const struct GBASavedata* sd, void* dst, size_t maxBytes) {
	if (!sd) {
		return 0;
	}
	if (sd->type == GBA_SAVEDATA_FORCE_NONE) {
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

static void _forceDeterministicCoreConfig(struct mCore* core, struct mNetplayRTCSource* rtcSource) {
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

bool mCoreDualGBAInitEx(struct mCoreDualGBA* dual, struct mCore* core0, struct mCore* core1, int localPlayer, int64_t rtcEpoch, bool allocSnapshotRing) {
	memset(dual, 0, sizeof(*dual));
	if (!core0 || !core1) {
		return false;
	}
	if (core0->platform(core0) != mPLATFORM_GBA || core1->platform(core1) != mPLATFORM_GBA) {
		return false;
	}
	if (localPlayer < 0 || localPlayer > 1) {
		return false;
	}

	size_t slabSize = 0;
	struct mCoreDualGBASnapshot* snapshots = NULL;
	uint8_t* checksumCoreBuf = NULL;
	if (allocSnapshotRing) {
		slabSize = sizeof(struct mCoreDualGBASnapshot) * mCORE_NETPLAY_RING_SIZE;
		snapshots = anonymousMemoryMap(slabSize);
		if (!snapshots) {
			return false;
		}
		checksumCoreBuf = malloc(mCORE_NETPLAY_GBA_STATE_SIZE);
		if (!checksumCoreBuf) {
			mappedMemoryFree(snapshots, slabSize);
			return false;
		}
		memset(snapshots, 0, slabSize);
		memset(checksumCoreBuf, 0, mCORE_NETPLAY_GBA_STATE_SIZE);
	}

	dual->cores[0] = core0;
	dual->cores[1] = core1;
	dual->localPlayer = localPlayer;
	dual->sessionRtcEpoch = rtcEpoch;
	dual->frame = 0;
	dual->snapshots = snapshots;
	dual->snapshotSlabSize = slabSize;
	dual->checksumCoreBuf = checksumCoreBuf;

	for (int i = 0; i < 2; ++i) {
		dual->rtcSources[i].owner = dual;
		dual->rtcSources[i].d.sample = NULL;
		dual->rtcSources[i].d.unixTime = _netplayRtcUnixTime;
		dual->rtcSources[i].d.serialize = NULL;
		dual->rtcSources[i].d.deserialize = NULL;

		_forceDeterministicCoreConfig(dual->cores[i], &dual->rtcSources[i]);
		dual->cores[i]->reset(dual->cores[i]);
		_forceDeterministicCoreConfig(dual->cores[i], &dual->rtcSources[i]);
	}

	GBASIOLockstepCoordinatorInit(&dual->coordinator);
	for (int i = 0; i < 2; ++i) {
		dual->users[i].owner = dual;
		dual->users[i].slot = i;
		dual->users[i].sleeping = false;
		memset(&dual->users[i].d, 0, sizeof(dual->users[i].d));
		dual->users[i].d.sleep = _netplaySleep;
		dual->users[i].d.wake = _netplayWake;
		dual->users[i].d.requestedId = _netplayRequestedId;
		dual->users[i].d.yield = _netplayYield;

		GBASIOLockstepDriverCreate(&dual->drivers[i], &dual->users[i].d);
		GBASIOLockstepCoordinatorAttach(&dual->coordinator, &dual->drivers[i]);
		dual->cores[i]->setPeripheral(dual->cores[i], mPERIPH_GBA_LINK_PORT, &dual->drivers[i].d);
	}

	int remotePlayer = 1 - localPlayer;
	dual->cores[remotePlayer]->setSync(dual->cores[remotePlayer], NULL);
	_setCoreSuppression(dual->cores[remotePlayer], true, true, true);
	_setCoreSuppression(dual->cores[localPlayer], false, true, false);

	dual->initialized = true;
	return true;
}

bool mCoreDualGBAInit(struct mCoreDualGBA* dual, struct mCore* core0, struct mCore* core1, int localPlayer, int64_t rtcEpoch) {
	return mCoreDualGBAInitEx(dual, core0, core1, localPlayer, rtcEpoch, true);
}

void mCoreDualGBADeinit(struct mCoreDualGBA* dual) {
	if (!dual || !dual->initialized) {
		return;
	}
	for (int i = 0; i < 2; ++i) {
		if (dual->cores[i]) {
			struct GBA* gba = dual->cores[i]->board;
			if (gba) {
				if (gba->sio.driver == &dual->drivers[i].d) {
					dual->cores[i]->setPeripheral(dual->cores[i], mPERIPH_GBA_LINK_PORT, NULL);
				}
				gba->audio.suppressInterrupt = false;
			}
			_setCoreSuppression(dual->cores[i], false, false, false);
		}
		if (dual->drivers[i].coordinator == &dual->coordinator) {
			GBASIOLockstepCoordinatorDetach(&dual->coordinator, &dual->drivers[i]);
		}
	}
	GBASIOLockstepCoordinatorDeinit(&dual->coordinator);

	if (dual->snapshots) {
		mappedMemoryFree(dual->snapshots, dual->snapshotSlabSize);
		dual->snapshots = NULL;
		dual->snapshotSlabSize = 0;
	}
	free(dual->checksumCoreBuf);
	dual->checksumCoreBuf = NULL;
	dual->initialized = false;
}

void mCoreDualGBASaveSnapshotTo(struct mCoreDualGBA* dual, uint32_t frame, struct mCoreDualGBASnapshot* snap) {
	if (!dual || !dual->initialized || !snap) {
		return;
	}
	snap->frame = frame;
	snap->valid = true;

	memset(snap->coreState, 0, sizeof(snap->coreState));
	memset(snap->lockstepState, 0, sizeof(snap->lockstepState));

	for (int i = 0; i < 2; ++i) {
		struct GBA* gba = dual->cores[i]->board;
		dual->cores[i]->saveState(dual->cores[i], snap->coreState[i]);
		GBASIOLockstepDriverSaveStateInPlace(&dual->drivers[i].d, snap->lockstepState[i], GBA_SIO_LOCKSTEP_STATE_SIZE);
		snap->sleeping[i] = dual->users[i].sleeping;
		snap->psgCh1[i] = gba->audio.psg.ch1;
		snap->psgCh2[i] = gba->audio.psg.ch2;
		snap->psgCh3[i] = gba->audio.psg.ch3;
		snap->psgCh4[i] = gba->audio.psg.ch4;
		snap->soundcntX[i] = gba->memory.io[GBA_REG(SOUNDCNT_X)];
		snap->psgPlaying[i][0] = gba->audio.psg.playingCh1;
		snap->psgPlaying[i][1] = gba->audio.psg.playingCh2;
		snap->psgPlaying[i][2] = gba->audio.psg.playingCh3;
		snap->psgPlaying[i][3] = gba->audio.psg.playingCh4;
		snap->psgEnable[i] = gba->audio.psg.enable;
		snap->psgFrame[i] = gba->audio.psg.frame;
		snap->psgSkipFrame[i] = gba->audio.psg.skipFrame;
		snap->audioLastSample[i] = gba->audio.lastSample;
		snap->audioSampleIndex[i] = gba->audio.sampleIndex;
		snap->videoStallMask[i] = gba->video.stallMask;
		memcpy(snap->dma[i], gba->memory.dma, sizeof(snap->dma[i]));
		snap->activeDMA[i] = gba->memory.activeDMA;
		snap->performingDMA[i] = gba->performingDMA;
		snap->cpuBlocked[i] = gba->cpuBlocked;
		snap->dmaEventScheduled[i] = mTimingIsScheduled(&gba->timing, &gba->memory.dmaEvent);
		snap->dmaEventWhen[i] = (int32_t) (gba->memory.dmaEvent.when - mTimingCurrentTime(&gba->timing));
		snap->sioMode[i] = gba->sio.mode;
		snap->sioSiocnt[i] = gba->sio.siocnt;
		snap->sioRcnt[i] = gba->sio.rcnt;
		snap->sioCompleteScheduled[i] = mTimingIsScheduled(&gba->timing, &gba->sio.completeEvent);
		snap->sioCompleteWhen[i] = (int32_t) (gba->sio.completeEvent.when - mTimingCurrentTime(&gba->timing));
		snap->rtcLastLatch[i] = (int64_t) gba->memory.hw.rtc.lastLatch;
		snap->rtcOffset[i] = (int64_t) gba->memory.hw.rtc.offset;
		snap->savedataType[i] = (int) gba->memory.savedata.type;
		snap->savedataSize[i] = (uint32_t) _copySavedataOut(&gba->memory.savedata, snap->savedata[i], mCORE_NETPLAY_MAX_SAVE_SIZE);
	}
}

void mCoreDualGBASaveSnapshot(struct mCoreDualGBA* dual, uint32_t frame) {
	if (!dual || !dual->initialized || !dual->snapshots) {
		return;
	}
	mCoreDualGBASaveSnapshotTo(dual, frame, &dual->snapshots[frame % mCORE_NETPLAY_RING_SIZE]);
}

bool mCoreDualGBARestoreSnapshotFrom(struct mCoreDualGBA* dual, const struct mCoreDualGBASnapshot* snap) {
	if (!dual || !dual->initialized || !snap || !snap->valid) {
		return false;
	}

	struct GBASIODriver* savedDrivers[2] = {
		((struct GBA*) dual->cores[0]->board)->sio.driver,
		((struct GBA*) dual->cores[1]->board)->sio.driver,
	};
	for (int i = 0; i < 2; ++i) {
		((struct GBA*) dual->cores[i]->board)->sio.driver = NULL;
	}

	bool loadOk = true;
	for (int i = 0; i < 2; ++i) {
		if (!dual->cores[i]->loadState(dual->cores[i], snap->coreState[i])) {
			loadOk = false;
			break;
		}
	}
	for (int i = 0; i < 2; ++i) {
		((struct GBA*) dual->cores[i]->board)->sio.driver = savedDrivers[i];
	}
	if (!loadOk) {
		return false;
	}

	// Restore player 0 first so GBASIOLockstepCoordinator shared state is restored before player 1
	for (int i = 0; i < 2; ++i) {
		if (!GBASIOLockstepDriverLoadStateInPlace(&dual->drivers[i].d, snap->lockstepState[i], GBA_SIO_LOCKSTEP_STATE_SIZE)) {
			return false;
		}
		dual->users[i].sleeping = snap->sleeping[i];
		struct GBA* gba = dual->cores[i]->board;
		gba->audio.psg.ch1 = snap->psgCh1[i];
		gba->audio.psg.ch2 = snap->psgCh2[i];
		gba->audio.psg.ch3 = snap->psgCh3[i];
		gba->audio.psg.ch4 = snap->psgCh4[i];
		gba->memory.io[GBA_REG(SOUNDCNT_X)] = snap->soundcntX[i];
		gba->audio.psg.playingCh1 = snap->psgPlaying[i][0];
		gba->audio.psg.playingCh2 = snap->psgPlaying[i][1];
		gba->audio.psg.playingCh3 = snap->psgPlaying[i][2];
		gba->audio.psg.playingCh4 = snap->psgPlaying[i][3];
		gba->audio.psg.enable = snap->psgEnable[i];
		gba->audio.psg.frame = snap->psgFrame[i];
		gba->audio.psg.skipFrame = snap->psgSkipFrame[i];
		gba->audio.lastSample = snap->audioLastSample[i];
		gba->audio.sampleIndex = snap->audioSampleIndex[i];
		gba->video.stallMask = snap->videoStallMask[i];
		memcpy(gba->memory.dma, snap->dma[i], sizeof(gba->memory.dma));
		gba->memory.activeDMA = snap->activeDMA[i];
		gba->performingDMA = snap->performingDMA[i];
		gba->cpuBlocked = snap->cpuBlocked[i];
		mTimingDeschedule(&gba->timing, &gba->memory.dmaEvent);
		if (snap->dmaEventScheduled[i]) {
			mTimingSchedule(&gba->timing, &gba->memory.dmaEvent, snap->dmaEventWhen[i]);
		} else {
			gba->memory.dmaEvent.when = mTimingCurrentTime(&gba->timing) + snap->dmaEventWhen[i];
		}
		gba->sio.mode = snap->sioMode[i];
		gba->sio.siocnt = snap->sioSiocnt[i];
		gba->sio.rcnt = snap->sioRcnt[i];
		mTimingDeschedule(&gba->timing, &gba->sio.completeEvent);
		if (snap->sioCompleteScheduled[i]) {
			mTimingSchedule(&gba->timing, &gba->sio.completeEvent, snap->sioCompleteWhen[i]);
		} else {
			gba->sio.completeEvent.when = mTimingCurrentTime(&gba->timing) + snap->sioCompleteWhen[i];
		}
		gba->memory.hw.rtc.lastLatch = (time_t) snap->rtcLastLatch[i];
		gba->memory.hw.rtc.offset = (time_t) snap->rtcOffset[i];
		_restoreSavedataIn(&gba->memory.savedata, snap->savedataType[i], snap->savedata[i], snap->savedataSize[i]);
		if (gba->timing.reroot) {
			gba->timing.root = gba->timing.reroot;
			gba->timing.reroot = NULL;
		}
		gba->cpu->nextEvent = gba->timing.root ? (gba->timing.root->when - gba->timing.masterCycles) : INT_MAX;
		gba->earlyExit = false;
	}

	dual->frame = snap->frame;
	return true;
}

bool mCoreDualGBARestoreSnapshot(struct mCoreDualGBA* dual, uint32_t frame) {
	if (!dual || !dual->initialized || !dual->snapshots) {
		return false;
	}
	const struct mCoreDualGBASnapshot* snap = &dual->snapshots[frame % mCORE_NETPLAY_RING_SIZE];
	if (!snap->valid || snap->frame != frame) {
		return false;
	}
	return mCoreDualGBARestoreSnapshotFrom(dual, snap);
}

void mCoreDualGBAStepFrame(struct mCoreDualGBA* dual, uint16_t keys0, uint16_t keys1, bool suppressVisibleVideo, bool suppressVisibleAudio, struct mCoreSync* sync) {
	if (!dual || !dual->initialized) {
		return;
	}

	dual->cores[0]->setKeys(dual->cores[0], keys0);
	dual->cores[1]->setKeys(dual->cores[1], keys1);

	int remotePlayer = 1 - dual->localPlayer;
	_setCoreSuppression(dual->cores[remotePlayer], true, true, true);
	_setCoreSuppression(dual->cores[dual->localPlayer], suppressVisibleVideo, true, suppressVisibleAudio);

	struct GBA* gba0 = dual->cores[0]->board;
	struct GBA* gba1 = dual->cores[1]->board;
	uint32_t target0 = gba0->video.frameCounter + 1;
	uint32_t target1 = gba1->video.frameCounter + 1;

	// Hard guard: a GBA frame is 280,896 cycles; 4,096-cycle lockstep slices finish well under 512 iterations.
	for (int iter = 0; iter < 4096; ++iter) {
		bool need0 = ((int32_t) (target0 - gba0->video.frameCounter) > 0);
		bool need1 = ((int32_t) (target1 - gba1->video.frameCounter) > 0);
		if (!need0 && !need1) {
			break;
		}

		bool s0 = dual->users[0].sleeping;
		bool s1 = dual->users[1].sleeping;
		int chosen = -1;

		if (need0 && !s0 && need1 && !s1) {
			int32_t t0 = GBASIOLockstepDriverCurrentTime(&dual->drivers[0]);
			int32_t t1 = GBASIOLockstepDriverCurrentTime(&dual->drivers[1]);
			chosen = ((int32_t) ((uint32_t) t0 - (uint32_t) t1) <= 0) ? 0 : 1;
		} else if (need0 && !s0) {
			chosen = 0;
		} else if (need1 && !s1) {
			chosen = 1;
		} else if (!s0) {
			chosen = 0;
		} else if (!s1) {
			chosen = 1;
		} else {
			mLOG(STATUS, WARN, "DualGBA lockstep deadlock detected (both cores sleeping)");
			break;
		}

		ARMRunLoop(dual->cores[chosen]->cpu);
	}

	if (!suppressVisibleVideo) {
		_flushVideoLogger(dual->cores[dual->localPlayer]);
		if (sync) {
			mCoreSyncPostFrame(sync);
		}
	}

	++dual->frame;
}

uint32_t mCoreDualGBASnapshotChecksum(const struct mCoreDualGBASnapshot* snap) {
	if (!snap || !snap->valid) {
		return 0;
	}
	uint32_t crc = 0;
	for (int i = 0; i < 2; ++i) {
		crc = crc32(crc, snap->coreState[i], mCORE_NETPLAY_GBA_STATE_SIZE);
		crc = crc32(crc, snap->lockstepState[i], GBA_SIO_LOCKSTEP_STATE_SIZE);
		if (snap->savedataSize[i] > 0) {
			crc = crc32(crc, snap->savedata[i], snap->savedataSize[i]);
		}
		int64_t rtcData[2] = { snap->rtcLastLatch[i], snap->rtcOffset[i] };
		crc = crc32(crc, rtcData, sizeof(rtcData));
	}
	return crc;
}

uint32_t mCoreDualGBAChecksum(struct mCoreDualGBA* dual) {
	if (!dual || !dual->initialized || !dual->checksumCoreBuf) {
		return 0;
	}
	uint32_t crc = 0;
	for (int i = 0; i < 2; ++i) {
		struct GBA* gba = dual->cores[i]->board;
		memset(dual->checksumCoreBuf, 0, mCORE_NETPLAY_GBA_STATE_SIZE);
		memset(dual->checksumLockBuf, 0, GBA_SIO_LOCKSTEP_STATE_SIZE);
		dual->cores[i]->saveState(dual->cores[i], dual->checksumCoreBuf);
		GBASIOLockstepDriverSaveStateInPlace(&dual->drivers[i].d, dual->checksumLockBuf, GBA_SIO_LOCKSTEP_STATE_SIZE);
		crc = crc32(crc, dual->checksumCoreBuf, mCORE_NETPLAY_GBA_STATE_SIZE);
		crc = crc32(crc, dual->checksumLockBuf, GBA_SIO_LOCKSTEP_STATE_SIZE);
		if (gba->memory.savedata.data &&
		    gba->memory.savedata.type != GBA_SAVEDATA_AUTODETECT &&
		    gba->memory.savedata.type != GBA_SAVEDATA_FORCE_NONE) {
			size_t size = GBASavedataSize(&gba->memory.savedata);
			if (size > 0 && size <= mCORE_NETPLAY_MAX_SAVE_SIZE) {
				crc = crc32(crc, gba->memory.savedata.data, size);
			}
		}
		int64_t rtcData[2] = { (int64_t) gba->memory.hw.rtc.lastLatch, (int64_t) gba->memory.hw.rtc.offset };
		crc = crc32(crc, rtcData, sizeof(rtcData));
	}
	return crc;
}

// --- Direct-UDP Rollback Netplay ---

static void _writeHeader(uint8_t* buf, uint8_t type, uint16_t flags, uint32_t sessionId) {
	STORE_32LE(mCORE_NETPLAY_MAGIC, 0, buf);
	buf[4] = (uint8_t) mCORE_NETPLAY_VERSION;
	buf[5] = type;
	STORE_16LE(flags, 6, buf);
	STORE_32LE(sessionId, 8, buf);
}

static bool _readHeader(const uint8_t* buf, size_t len, uint8_t* outType, uint16_t* outFlags, uint32_t* outSessionId) {
	if (len < NP_HEADER_SIZE) {
		return false;
	}
	uint32_t magic;
	LOAD_32LE(magic, 0, buf);
	if (magic != mCORE_NETPLAY_MAGIC || buf[4] != (uint8_t) mCORE_NETPLAY_VERSION) {
		return false;
	}
	if (outType) {
		*outType = buf[5];
	}
	if (outFlags) {
		LOAD_16LE(*outFlags, 6, buf);
	}
	if (outSessionId) {
		LOAD_32LE(*outSessionId, 8, buf);
	}
	return true;
}

static const char* _rejectReasonStr(uint32_t reason) {
	switch (reason) {
	case NP_REJECT_VERSION:
		return "Netplay protocol version mismatch";
	case NP_REJECT_PLATFORM:
		return "Platform mismatch between peers";
	case NP_REJECT_SLOT0_ROM:
		return "Player 1 ROM mismatch between peers";
	case NP_REJECT_SLOT1_ROM:
		return "Player 2 ROM mismatch between peers";
	case NP_REJECT_BIOS:
		return "GBA BIOS checksum mismatch between peers";
	case NP_REJECT_SKIP_BIOS:
		return "BIOS boot setting (skipBios) mismatch between peers";
	default:
		return "Handshake rejected by remote peer";
	}
}

struct mNetplaySavePayload {
	int32_t saveType;
	uint32_t totalSize;
	uint8_t hasRtc;
	uint8_t rtcControl;
	uint8_t rtcTime[7];
	int64_t rtcLastLatch;
	int64_t rtcOffset;
	uint8_t data[mCORE_NETPLAY_MAX_SAVE_SIZE];
};

static void _captureSavePayload(struct mCore* core, struct mNetplaySavePayload* out) {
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

static void _applySavePayload(struct mCore* core, const struct mNetplaySavePayload* in) {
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

static bool _bitmapGet(const uint8_t* bmp, uint16_t idx) {
	if (idx >= 128) {
		return false;
	}
	return (bmp[idx >> 3] & (1u << (idx & 7))) != 0;
}

static void _bitmapSet(uint8_t* bmp, uint16_t idx) {
	if (idx < 128) {
		bmp[idx >> 3] |= (uint8_t) (1u << (idx & 7));
	}
}

static bool _bitmapAllSet(const uint8_t* bmp, uint16_t total) {
	for (uint16_t i = 0; i < total; ++i) {
		if (!_bitmapGet(bmp, i)) {
			return false;
		}
	}
	return true;
}

static void _sendSaveAck(struct mCoreNetplayContext* ctx, uint8_t ownerSlot, const uint8_t* recvBmp) {
	uint8_t pkt[NP_SAVE_ACK_SIZE];
	memset(pkt, 0, sizeof(pkt));
	_writeHeader(pkt, NP_PKT_SAVE_ACK, 0, ctx->sessionId);
	pkt[NP_HEADER_SIZE + 0] = ownerSlot;
	memcpy(&pkt[NP_HEADER_SIZE + 4], recvBmp, 16);
	SocketSendTo(ctx->sock, pkt, sizeof(pkt), &ctx->peerAddr, ctx->peerPort);
	++ctx->packetsSent;
}

static bool _sendSavePhase(struct mCoreNetplayContext* ctx, uint8_t ownerSlot, const struct mNetplaySavePayload* localPayload,
                           const uint8_t* earlierPeerBmp, uint8_t earlierPeerSlot, const uint8_t* helloAckPkt,
                           const volatile bool* abortFlag, uint64_t deadlineMs) {
	uint16_t totalChunks = localPayload->totalSize > 0
	    ? (uint16_t) ((localPayload->totalSize + mCORE_NETPLAY_SAVE_CHUNK - 1) / mCORE_NETPLAY_SAVE_CHUNK)
	    : 1;
	if (totalChunks > 128) {
		totalChunks = 128;
	}

	uint8_t ackBmp[16] = {0};
	uint64_t lastBurstMs = 0;

	while (true) {
		if (abortFlag && *abortFlag) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Netplay handshake aborted");
			return false;
		}
		if (_nowMs() >= deadlineMs) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out exchanging savedata");
			return false;
		}

		uint64_t now = _nowMs();
		if (now - lastBurstMs >= 20) {
			lastBurstMs = now;
			int sentThisBurst = 0;
			for (uint16_t c = 0; c < totalChunks && sentThisBurst < 8; ++c) {
				if (_bitmapGet(ackBmp, c)) {
					continue;
				}
				uint32_t offset = (uint32_t) c * mCORE_NETPLAY_SAVE_CHUNK;
				uint16_t chunkLen = 0;
				if (offset < localPayload->totalSize) {
					uint32_t rem = localPayload->totalSize - offset;
					chunkLen = rem > mCORE_NETPLAY_SAVE_CHUNK ? mCORE_NETPLAY_SAVE_CHUNK : (uint16_t) rem;
				}

				uint8_t pkt[NP_SAVE_CHUNK_MAX_PKT];
				memset(pkt, 0, NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE);
				_writeHeader(pkt, NP_PKT_SAVE_CHUNK, 0, ctx->sessionId);
				uint8_t* sh = &pkt[NP_HEADER_SIZE];
				sh[0] = ownerSlot;
				sh[1] = localPayload->hasRtc;
				sh[2] = localPayload->rtcControl;
				STORE_16LE(c, 4, sh);
				STORE_16LE(totalChunks, 6, sh);
				STORE_32LE(localPayload->totalSize, 8, sh);
				STORE_32LE((uint32_t) localPayload->saveType, 12, sh);
				STORE_16LE(chunkLen, 16, sh);
				memcpy(&sh[18], localPayload->rtcTime, 7);
				STORE_64LE((uint64_t) localPayload->rtcLastLatch, 25, sh);
				STORE_64LE((uint64_t) localPayload->rtcOffset, 33, sh);
				if (chunkLen > 0) {
					memcpy(sh + NP_SAVE_HEADER_SIZE, &localPayload->data[offset], chunkLen);
				}
				SocketSendTo(ctx->sock, pkt, NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE + chunkLen, &ctx->peerAddr, ctx->peerPort);
				++ctx->packetsSent;
				++sentThisBurst;
			}
		}

		Socket reads[2] = { ctx->sock, INVALID_SOCKET };
		SocketPoll(1, reads, NULL, NULL, 10);

		uint8_t rx[NP_SAVE_CHUNK_MAX_PKT];
		struct Address srcAddr;
		int srcPort = 0;
		ssize_t rxLen;
		while ((rxLen = SocketRecvFrom(ctx->sock, rx, sizeof(rx), &srcAddr, &srcPort)) > 0) {
			++ctx->packetsRecv;
			uint8_t type = 0;
			uint32_t sid = 0;
			if (!_readHeader(rx, (size_t) rxLen, &type, NULL, &sid) || sid != ctx->sessionId) {
				continue;
			}
			if (type == NP_PKT_SAVE_ACK && (size_t) rxLen >= NP_SAVE_ACK_SIZE && rx[NP_HEADER_SIZE] == ownerSlot) {
				for (int i = 0; i < 16; ++i) {
					ackBmp[i] |= rx[NP_HEADER_SIZE + 4 + i];
				}
				if (_bitmapAllSet(ackBmp, totalChunks)) {
					return true;
				}
			} else if (type == NP_PKT_SAVE_CHUNK && (size_t) rxLen >= NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE &&
			           earlierPeerBmp && rx[NP_HEADER_SIZE] == earlierPeerSlot) {
				_sendSaveAck(ctx, earlierPeerSlot, earlierPeerBmp);
			} else if (type == NP_PKT_HELLO && helloAckPkt) {
				SocketSendTo(ctx->sock, helloAckPkt, NP_HELLO_SIZE, &ctx->peerAddr, ctx->peerPort);
				++ctx->packetsSent;
			}
		}
	}
}

static bool _recvSavePhase(struct mCoreNetplayContext* ctx, uint8_t expectedOwnerSlot, struct mNetplaySavePayload* remotePayload,
                           uint8_t* outBmp, const volatile bool* abortFlag, uint64_t deadlineMs) {
	memset(remotePayload, 0, sizeof(*remotePayload));
	memset(outBmp, 0, 16);
	uint16_t totalChunks = 0;
	bool haveMeta = false;

	while (true) {
		if (abortFlag && *abortFlag) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Netplay handshake aborted");
			return false;
		}
		if (_nowMs() >= deadlineMs) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out receiving peer savedata");
			return false;
		}

		Socket reads[2] = { ctx->sock, INVALID_SOCKET };
		SocketPoll(1, reads, NULL, NULL, 10);

		uint8_t rx[NP_SAVE_CHUNK_MAX_PKT];
		struct Address srcAddr;
		int srcPort = 0;
		ssize_t rxLen;
		while ((rxLen = SocketRecvFrom(ctx->sock, rx, sizeof(rx), &srcAddr, &srcPort)) > 0) {
			++ctx->packetsRecv;
			uint8_t type = 0;
			uint32_t sid = 0;
			if (!_readHeader(rx, (size_t) rxLen, &type, NULL, &sid) || sid != ctx->sessionId) {
				continue;
			}
			if (type == NP_PKT_SAVE_CHUNK && (size_t) rxLen >= NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE) {
				const uint8_t* sh = &rx[NP_HEADER_SIZE];
				uint8_t owner = sh[0];
				if (owner != expectedOwnerSlot) {
					continue;
				}
				uint16_t chunkIdx, tc, chunkLen;
				uint32_t totalSize, st;
				LOAD_16LE(chunkIdx, 4, sh);
				LOAD_16LE(tc, 6, sh);
				LOAD_32LE(totalSize, 8, sh);
				LOAD_32LE(st, 12, sh);
				LOAD_16LE(chunkLen, 16, sh);

				if (tc == 0 || tc > 128 || chunkIdx >= tc || totalSize > mCORE_NETPLAY_MAX_SAVE_SIZE) {
					continue;
				}
				if ((size_t) rxLen < (size_t) (NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE + chunkLen)) {
					continue;
				}
				if (!haveMeta) {
					totalChunks = tc;
					remotePayload->totalSize = totalSize;
					remotePayload->saveType = (int32_t) st;
					remotePayload->hasRtc = sh[1];
					remotePayload->rtcControl = sh[2];
					memcpy(remotePayload->rtcTime, &sh[18], 7);
					uint64_t val64 = 0;
					LOAD_64LE(val64, 25, sh);
					remotePayload->rtcLastLatch = (int64_t) val64;
					LOAD_64LE(val64, 33, sh);
					remotePayload->rtcOffset = (int64_t) val64;
					haveMeta = true;
				}
				uint32_t offset = (uint32_t) chunkIdx * mCORE_NETPLAY_SAVE_CHUNK;
				if (chunkLen > 0 && offset + chunkLen <= mCORE_NETPLAY_MAX_SAVE_SIZE) {
					memcpy(&remotePayload->data[offset], sh + NP_SAVE_HEADER_SIZE, chunkLen);
				}
				_bitmapSet(outBmp, chunkIdx);
				_sendSaveAck(ctx, expectedOwnerSlot, outBmp);
				if (haveMeta && _bitmapAllSet(outBmp, totalChunks)) {
					return true;
				}
			}
		}
	}
}

void mCoreNetplayConfigInit(struct mCoreNetplayConfig* config) {
	memset(config, 0, sizeof(*config));
	config->role = mNETPLAY_ROLE_HOST;
	config->hostPort = 23456;
	config->joinPort = 23456;
	config->inputDelay = 1;
	config->maxRollback = 6;
	config->runAheadFrames = 0;
	config->timeoutMs = 15000;
}

bool mCoreNetplayInit(struct mCoreNetplayContext* ctx, const struct mCoreNetplayConfig* config) {
	memset(ctx, 0, sizeof(*ctx));
	if (!config) {
		return false;
	}
	ctx->config = *config;
	if (ctx->config.inputDelay < 0) {
		ctx->config.inputDelay = 0;
	} else if (ctx->config.inputDelay > 6) {
		ctx->config.inputDelay = 6;
	}
	if (ctx->config.maxRollback < 1) {
		ctx->config.maxRollback = 1;
	} else if (ctx->config.maxRollback > mCORE_NETPLAY_MAX_ROLLBACK) {
		ctx->config.maxRollback = mCORE_NETPLAY_MAX_ROLLBACK;
	}
	if (ctx->config.runAheadFrames < 0) {
		ctx->config.runAheadFrames = 0;
	} else if (ctx->config.runAheadFrames > mCORE_NETPLAY_MAX_RUN_AHEAD) {
		ctx->config.runAheadFrames = mCORE_NETPLAY_MAX_RUN_AHEAD;
	}
	if (ctx->config.timeoutMs <= 0) {
		ctx->config.timeoutMs = 15000;
	}

	SocketSubsystemInit();
	int bindPort = (ctx->config.role == mNETPLAY_ROLE_HOST) ? ctx->config.hostPort : 0;
	ctx->sock = SocketOpenUDP(bindPort, NULL);
	if (SOCKET_FAILED(ctx->sock)) {
		snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Failed to open UDP socket on port %d", bindPort);
		return false;
	}
	SocketSetBlocking(ctx->sock, false);
	ctx->socketOwned = true;
	MutexInit(&ctx->inputMutex);
	ctx->inputMutexInit = true;
	ctx->liveLocalKeys = 0;
	ctx->localSaveMasked = false;
	ctx->confirmedRemoteFrame = UINT32_MAX;
	ctx->remoteAckFrame = UINT32_MAX;
	ctx->nextChecksumFrame = mCORE_NETPLAY_CHECKSUM_INTERVAL;
	ctx->lastSentSchedFrame = UINT32_MAX;
	ctx->lastInputSendMs = 0;

	if (ctx->config.role == mNETPLAY_ROLE_CLIENT) {
		int err = SocketResolveHost(ctx->config.joinHost, &ctx->peerAddr);
		if (err != 0) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Failed to resolve host '%s' (%d)", ctx->config.joinHost, err);
			SocketClose(ctx->sock);
			ctx->sock = INVALID_SOCKET;
			ctx->socketOwned = false;
			return false;
		}
		ctx->peerPort = ctx->config.joinPort;
		ctx->sessionId = (uint32_t) (_nowMs() ^ 0x5A3C9617u);
		if (ctx->sessionId == 0) {
			ctx->sessionId = 1;
		}
	} else {
		ctx->sessionId = (uint32_t) (_nowMs() ^ 0xA51234EFu);
		if (ctx->sessionId == 0) {
			ctx->sessionId = 1;
		}
	}

	if (ctx->config.runAheadFrames > 0) {
		ctx->runAheadBaseSnap = anonymousMemoryMap(sizeof(struct mCoreDualGBASnapshot));
		if (!ctx->runAheadBaseSnap) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Out of memory allocating netplay run-ahead snapshot");
			SocketClose(ctx->sock);
			ctx->sock = INVALID_SOCKET;
			ctx->socketOwned = false;
			SocketSubsystemDeinit();
			MutexDeinit(&ctx->inputMutex);
			ctx->inputMutexInit = false;
			return false;
		}
		memset(ctx->runAheadBaseSnap, 0, sizeof(*ctx->runAheadBaseSnap));
	}

	return true;
}

static void _buildHelloPacket(uint8_t* pkt, uint8_t type, uint32_t sessionId, uint32_t slot0Crc, uint32_t slot1Crc,
                              uint32_t biosCrc, bool skipBios, uint8_t delay, uint8_t maxRb, int64_t rtcEpoch) {
	memset(pkt, 0, NP_HELLO_SIZE);
	_writeHeader(pkt, type, 0, sessionId);
	uint8_t* body = &pkt[NP_HEADER_SIZE];
	STORE_32LE(mPLATFORM_GBA, 0, body);
	STORE_32LE(slot0Crc, 4, body);
	STORE_32LE(slot1Crc, 8, body);
	STORE_32LE(biosCrc, 12, body);
	body[16] = skipBios ? 1 : 0;
	body[17] = delay;
	body[18] = maxRb;
	STORE_64LE((uint64_t) rtcEpoch, 20, body);
}

void mCoreNetplaySetLocalKeys(struct mCoreNetplayContext* ctx, uint16_t keys) {
	if (!ctx) {
		return;
	}
	if (ctx->inputMutexInit) {
		MutexLock(&ctx->inputMutex);
	}
	ctx->liveLocalKeys = (uint16_t) (keys & 0x3FFu);
	if (ctx->inputMutexInit) {
		MutexUnlock(&ctx->inputMutex);
	}
}

void mCoreNetplayAddLocalKeys(struct mCoreNetplayContext* ctx, uint16_t keys) {
	if (!ctx) {
		return;
	}
	if (ctx->inputMutexInit) {
		MutexLock(&ctx->inputMutex);
	}
	ctx->liveLocalKeys = (uint16_t) ((ctx->liveLocalKeys | keys) & 0x3FFu);
	if (ctx->inputMutexInit) {
		MutexUnlock(&ctx->inputMutex);
	}
}

void mCoreNetplayClearLocalKeys(struct mCoreNetplayContext* ctx, uint16_t keys) {
	if (!ctx) {
		return;
	}
	if (ctx->inputMutexInit) {
		MutexLock(&ctx->inputMutex);
	}
	ctx->liveLocalKeys = (uint16_t) ((ctx->liveLocalKeys & ~keys) & 0x3FFu);
	if (ctx->inputMutexInit) {
		MutexUnlock(&ctx->inputMutex);
	}
}

uint16_t mCoreNetplayGetLocalKeys(struct mCoreNetplayContext* ctx) {
	if (!ctx) {
		return 0;
	}
	if (ctx->inputMutexInit) {
		MutexLock(&ctx->inputMutex);
	}
	uint16_t keys = (uint16_t) (ctx->liveLocalKeys & 0x3FFu);
	if (ctx->inputMutexInit) {
		MutexUnlock(&ctx->inputMutex);
	}
	return keys;
}

static void _sendInputPacket(struct mCoreNetplayContext* ctx, uint32_t schedFrame) {
	uint8_t pkt[NP_INPUT_MAX_PKT];
	memset(pkt, 0, sizeof(pkt));
	_writeHeader(pkt, NP_PKT_INPUT, 0, ctx->sessionId);

	uint32_t firstFrame = schedFrame >= (mCORE_NETPLAY_REDUNDANCY - 1) ? (schedFrame - (mCORE_NETPLAY_REDUNDANCY - 1)) : 0;
	if (ctx->remoteAckFrame != UINT32_MAX && ctx->remoteAckFrame + 1 < firstFrame) {
		firstFrame = ctx->remoteAckFrame + 1;
	}
	if (schedFrame - firstFrame >= mCORE_NETPLAY_REDUNDANCY) {
		firstFrame = schedFrame - (mCORE_NETPLAY_REDUNDANCY - 1);
	}
	uint8_t count = 0;
	uint16_t packedKeys[mCORE_NETPLAY_REDUNDANCY] = {0};
	for (uint32_t f = firstFrame; f <= schedFrame && count < mCORE_NETPLAY_REDUNDANCY; ++f) {
		const struct mCoreNetplayInputSlot* slot = &ctx->localInputs[f % mCORE_NETPLAY_INPUT_RING];
		uint16_t keys = (slot->valid && slot->frameTag == f) ? slot->keys : 0;
		packedKeys[count++] = keys;
	}

	// Find latest confirmed local checksum to piggyback
	uint32_t csFrame = UINT32_MAX;
	uint32_t csCrc = 0;
	for (int i = 0; i < mCORE_NETPLAY_CHECKSUM_SLOTS; ++i) {
		const struct mCoreNetplayChecksumSlot* cs = &ctx->localChecksums[i];
		if (cs->valid && (csFrame == UINT32_MAX || cs->frame > csFrame)) {
			csFrame = cs->frame;
			csCrc = cs->crc32;
		}
	}

	uint8_t* body = &pkt[NP_HEADER_SIZE];
	STORE_32LE(firstFrame, 0, body);
	STORE_32LE(ctx->confirmedRemoteFrame, 4, body);
	STORE_32LE(ctx->dual.frame, 8, body);
	STORE_32LE(csFrame, 12, body);
	STORE_32LE(csCrc, 16, body);
	uint16_t rbCap = (ctx->rollbackCount > 0xFFFFu) ? 0xFFFFu : (uint16_t) ctx->rollbackCount;
	body[20] = count;
	STORE_16LE(rbCap, 22, body);
	for (uint8_t i = 0; i < count; ++i) {
		STORE_16LE(packedKeys[i], 24 + i * 2, body);
	}

	size_t pktLen = NP_INPUT_BASE_SIZE + (size_t) count * 2;
	SocketSendTo(ctx->sock, pkt, pktLen, &ctx->peerAddr, ctx->peerPort);
	++ctx->packetsSent;
}

static void _logDesyncDiag(struct mCoreNetplayContext* ctx, uint32_t frame, uint32_t localCrc, uint32_t remoteCrc) {
	const struct mCoreDualGBASnapshot* snap = &ctx->dual.snapshots[frame % mCORE_NETPLAY_RING_SIZE];
	if (snap->valid && snap->frame == frame) {
		uint32_t c0 = crc32(0, snap->coreState[0], mCORE_NETPLAY_GBA_STATE_SIZE);
		uint32_t c1 = crc32(0, snap->coreState[1], mCORE_NETPLAY_GBA_STATE_SIZE);
		mLOG(STATUS, ERROR, "Netplay DESYNC detected at frame %u! local=%08X remote=%08X (slot0=%08X slot1=%08X rollbacks=%llu remoteRollbacks=%u stalls=%llu)",
		     frame, localCrc, remoteCrc, c0, c1,
		     (unsigned long long) ctx->rollbackCount, (unsigned) ctx->remoteRollbackCount, (unsigned long long) ctx->stallsCount);
	} else {
		mLOG(STATUS, ERROR, "Netplay DESYNC detected at frame %u! local=%08X remote=%08X (rollbacks=%llu remoteRollbacks=%u stalls=%llu)",
		     frame, localCrc, remoteCrc,
		     (unsigned long long) ctx->rollbackCount, (unsigned) ctx->remoteRollbackCount, (unsigned long long) ctx->stallsCount);
	}
}

static void _recordLocalChecksum(struct mCoreNetplayContext* ctx, uint32_t frame, uint32_t crc) {
	struct mCoreNetplayChecksumSlot* slot = &ctx->localChecksums[(frame / mCORE_NETPLAY_CHECKSUM_INTERVAL) % mCORE_NETPLAY_CHECKSUM_SLOTS];
	slot->frame = frame;
	slot->crc32 = crc;
	slot->valid = true;

	// Compare against remote checksum if already received
	const struct mCoreNetplayChecksumSlot* rslot = &ctx->remoteChecksums[(frame / mCORE_NETPLAY_CHECKSUM_INTERVAL) % mCORE_NETPLAY_CHECKSUM_SLOTS];
	if (rslot->valid && rslot->frame == frame && rslot->crc32 != crc) {
		++ctx->desyncCount;
		_logDesyncDiag(ctx, frame, crc, rslot->crc32);
	}
}

static void _recordRemoteChecksum(struct mCoreNetplayContext* ctx, uint32_t frame, uint32_t crc) {
	if (frame == UINT32_MAX || (frame % mCORE_NETPLAY_CHECKSUM_INTERVAL) != 0) {
		return;
	}
	struct mCoreNetplayChecksumSlot* rslot = &ctx->remoteChecksums[(frame / mCORE_NETPLAY_CHECKSUM_INTERVAL) % mCORE_NETPLAY_CHECKSUM_SLOTS];
	if (rslot->valid && rslot->frame == frame) {
		return;
	}
	rslot->frame = frame;
	rslot->crc32 = crc;
	rslot->valid = true;

	const struct mCoreNetplayChecksumSlot* lslot = &ctx->localChecksums[(frame / mCORE_NETPLAY_CHECKSUM_INTERVAL) % mCORE_NETPLAY_CHECKSUM_SLOTS];
	if (lslot->valid && lslot->frame == frame && lslot->crc32 != crc) {
		++ctx->desyncCount;
		_logDesyncDiag(ctx, frame, lslot->crc32, crc);
	}
}

static void _drainPackets(struct mCoreNetplayContext* ctx) {
	uint8_t rx[NP_INPUT_MAX_PKT + 16];
	struct Address srcAddr;
	int srcPort = 0;
	ssize_t rxLen;
	while ((rxLen = SocketRecvFrom(ctx->sock, rx, sizeof(rx), &srcAddr, &srcPort)) > 0) {
		++ctx->packetsRecv;
		ctx->lastPacketRecvMs = _nowMs();
		uint8_t type = 0;
		uint32_t sid = 0;
		if (!_readHeader(rx, (size_t) rxLen, &type, NULL, &sid) || sid != ctx->sessionId) {
			continue;
		}
		if (type == NP_PKT_BYE) {
			ctx->disconnected = true;
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Remote peer disconnected");
			break;
		}
		if (type == NP_PKT_START && ctx->config.role == mNETPLAY_ROLE_CLIENT) {
			uint8_t ack[NP_START_ACK_SIZE];
			_writeHeader(ack, NP_PKT_START_ACK, 0, ctx->sessionId);
			SocketSendTo(ctx->sock, ack, sizeof(ack), &ctx->peerAddr, ctx->peerPort);
			++ctx->packetsSent;
			continue;
		}
		if (type != NP_PKT_INPUT || (size_t) rxLen < NP_INPUT_BASE_SIZE) {
			continue;
		}
		const uint8_t* body = &rx[NP_HEADER_SIZE];
		uint32_t startFrame, ackFrame, lastFrame, csFrame, csCrc;
		LOAD_32LE(startFrame, 0, body);
		LOAD_32LE(ackFrame, 4, body);
		LOAD_32LE(lastFrame, 8, body);
		LOAD_32LE(csFrame, 12, body);
		LOAD_32LE(csCrc, 16, body);
		uint8_t count = body[20];
		if (count > mCORE_NETPLAY_REDUNDANCY || (size_t) rxLen < NP_INPUT_BASE_SIZE + (size_t) count * 2) {
			continue;
		}
		uint16_t remoteRb = 0;
		LOAD_16LE(remoteRb, 22, body);
		ctx->remoteRollbackCount = remoteRb;

		ctx->haveRemotePacket = true;
		if (lastFrame > ctx->remoteLatestFrame) {
			ctx->remoteLatestFrame = lastFrame;
		}
		if (ackFrame != UINT32_MAX && (ctx->remoteAckFrame == UINT32_MAX || ackFrame > ctx->remoteAckFrame)) {
			ctx->remoteAckFrame = ackFrame;
		}
		_recordRemoteChecksum(ctx, csFrame, csCrc);

		for (uint8_t i = 0; i < count; ++i) {
			uint32_t kf = startFrame + i;
			if (ctx->confirmedRemoteFrame != UINT32_MAX && kf <= ctx->confirmedRemoteFrame) {
				continue;
			}
			if (kf > ctx->dual.frame + (uint32_t) ctx->config.maxRollback + 32) {
				continue;
			}
			uint16_t keys = 0;
			LOAD_16LE(keys, 24 + i * 2, body);
			struct mCoreNetplayRemoteSlot* rslot = &ctx->remoteInputs[kf % mCORE_NETPLAY_INPUT_RING];
			if (!rslot->confirmed || rslot->frameTag != kf) {
				if (rslot->frameTag != kf) {
					rslot->usedValid = false;
					rslot->usedKeys = 0;
				}
				rslot->frameTag = kf;
				rslot->actualKeys = keys;
				rslot->confirmed = true;
			}
		}

		while (true) {
			uint32_t nextFrame = (ctx->confirmedRemoteFrame == UINT32_MAX) ? 0 : (ctx->confirmedRemoteFrame + 1);
			const struct mCoreNetplayRemoteSlot* nextSlot = &ctx->remoteInputs[nextFrame % mCORE_NETPLAY_INPUT_RING];
			if (!nextSlot->confirmed || nextSlot->frameTag != nextFrame) {
				break;
			}
			ctx->confirmedRemoteFrame = nextFrame;
			ctx->lastConfirmedRemoteKeys = nextSlot->actualKeys;
		}
	}
}

bool mCoreNetplayHandshake(struct mCoreNetplayContext* ctx, struct mCore* localCore, struct mCore* remoteCore, const volatile bool* abortFlag) {
	if (!ctx || !localCore || !remoteCore) {
		return false;
	}
	if (localCore->platform(localCore) != mPLATFORM_GBA || remoteCore->platform(remoteCore) != mPLATFORM_GBA) {
		snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Netplay currently supports GBA only");
		return false;
	}

	struct GBA* localGba = localCore->board;
	struct GBA* remoteGba = remoteCore->board;
	uint32_t mySlot0Crc = (ctx->config.role == mNETPLAY_ROLE_HOST) ? localGba->romCrc32 : remoteGba->romCrc32;
	uint32_t mySlot1Crc = (ctx->config.role == mNETPLAY_ROLE_HOST) ? remoteGba->romCrc32 : localGba->romCrc32;
	uint32_t myBiosCrc = localGba->biosChecksum;
	bool mySkipBios = localCore->opts.skipBios;

	int64_t sessionRtcEpoch = (int64_t) time(NULL);
	uint64_t deadlineMs = _nowMs() + (uint64_t) ctx->config.timeoutMs;
	uint8_t hostHelloAckPkt[NP_HELLO_SIZE];
	memset(hostHelloAckPkt, 0, sizeof(hostHelloAckPkt));

	if (ctx->config.role == mNETPLAY_ROLE_HOST) {
		bool peerJoined = false;
		while (!peerJoined) {
			if (abortFlag && *abortFlag) {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Host wait aborted");
				return false;
			}
			if (_nowMs() >= deadlineMs) {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out waiting for client on UDP port %d", ctx->config.hostPort);
				return false;
			}
			Socket reads[2] = { ctx->sock, INVALID_SOCKET };
			SocketPoll(1, reads, NULL, NULL, 20);

			uint8_t rx[256];
			struct Address srcAddr;
			int srcPort = 0;
			ssize_t rxLen;
			while ((rxLen = SocketRecvFrom(ctx->sock, rx, sizeof(rx), &srcAddr, &srcPort)) > 0) {
				++ctx->packetsRecv;
				uint8_t type = 0;
				uint32_t sid = 0;
				if (!_readHeader(rx, (size_t) rxLen, &type, NULL, &sid) || type != NP_PKT_HELLO || (size_t) rxLen < NP_HELLO_SIZE) {
					continue;
				}
				const uint8_t* body = &rx[NP_HEADER_SIZE];
				uint32_t plat, c0, c1, bc;
				LOAD_32LE(plat, 0, body);
				LOAD_32LE(c0, 4, body);
				LOAD_32LE(c1, 8, body);
				LOAD_32LE(bc, 12, body);
				bool peerSkipBios = body[16] != 0;

				uint32_t rejectReason = 0;
				if (plat != mPLATFORM_GBA) {
					rejectReason = NP_REJECT_PLATFORM;
				} else if (c0 != mySlot0Crc) {
					rejectReason = NP_REJECT_SLOT0_ROM;
				} else if (c1 != mySlot1Crc) {
					rejectReason = NP_REJECT_SLOT1_ROM;
				} else if (bc != myBiosCrc) {
					rejectReason = NP_REJECT_BIOS;
				} else if (peerSkipBios != mySkipBios) {
					rejectReason = NP_REJECT_SKIP_BIOS;
				}

				ctx->peerAddr = srcAddr;
				ctx->peerPort = srcPort;
				ctx->sessionId = sid;

				if (rejectReason != 0) {
					uint8_t rej[NP_REJECT_SIZE];
					_writeHeader(rej, NP_PKT_REJECT, 0, ctx->sessionId);
					STORE_32LE(rejectReason, NP_HEADER_SIZE, rej);
					SocketSendTo(ctx->sock, rej, sizeof(rej), &ctx->peerAddr, ctx->peerPort);
					snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "%s", _rejectReasonStr(rejectReason));
					return false;
				}

				_buildHelloPacket(hostHelloAckPkt, NP_PKT_HELLO_ACK, ctx->sessionId, mySlot0Crc, mySlot1Crc, myBiosCrc,
				                  mySkipBios, (uint8_t) ctx->config.inputDelay, (uint8_t) ctx->config.maxRollback, sessionRtcEpoch);
				SocketSendTo(ctx->sock, hostHelloAckPkt, sizeof(hostHelloAckPkt), &ctx->peerAddr, ctx->peerPort);
				++ctx->packetsSent;
				peerJoined = true;
				break;
			}
		}
	} else {
		uint64_t lastHelloMs = 0;
		bool gotAck = false;
		while (!gotAck) {
			if (abortFlag && *abortFlag) {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Client connection aborted");
				return false;
			}
			if (_nowMs() >= deadlineMs) {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out connecting to %s:%d", ctx->config.joinHost, ctx->config.joinPort);
				return false;
			}
			uint64_t now = _nowMs();
			if (now - lastHelloMs >= 50) {
				lastHelloMs = now;
				uint8_t hello[NP_HELLO_SIZE];
				_buildHelloPacket(hello, NP_PKT_HELLO, ctx->sessionId, mySlot0Crc, mySlot1Crc, myBiosCrc,
				                  mySkipBios, (uint8_t) ctx->config.inputDelay, (uint8_t) ctx->config.maxRollback, 0);
				SocketSendTo(ctx->sock, hello, sizeof(hello), &ctx->peerAddr, ctx->peerPort);
				++ctx->packetsSent;
			}

			Socket reads[2] = { ctx->sock, INVALID_SOCKET };
			SocketPoll(1, reads, NULL, NULL, 20);

			uint8_t rx[256];
			struct Address srcAddr;
			int srcPort = 0;
			ssize_t rxLen;
			while ((rxLen = SocketRecvFrom(ctx->sock, rx, sizeof(rx), &srcAddr, &srcPort)) > 0) {
				++ctx->packetsRecv;
				uint8_t type = 0;
				uint32_t sid = 0;
				if (!_readHeader(rx, (size_t) rxLen, &type, NULL, &sid) || sid != ctx->sessionId) {
					continue;
				}
				if (type == NP_PKT_REJECT && (size_t) rxLen >= NP_REJECT_SIZE) {
					uint32_t reason = 0;
					LOAD_32LE(reason, NP_HEADER_SIZE, rx);
					snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "%s", _rejectReasonStr(reason));
					return false;
				}
				if (type == NP_PKT_HELLO_ACK && (size_t) rxLen >= NP_HELLO_SIZE) {
					const uint8_t* body = &rx[NP_HEADER_SIZE];
					int hostDelay = (int) body[17];
					int hostMaxRb = (int) body[18];
					if (hostDelay < 0) {
						hostDelay = 0;
					} else if (hostDelay > 6) {
						hostDelay = 6;
					}
					if (hostMaxRb < 1) {
						hostMaxRb = 1;
					} else if (hostMaxRb > mCORE_NETPLAY_MAX_ROLLBACK) {
						hostMaxRb = mCORE_NETPLAY_MAX_ROLLBACK;
					}
					ctx->config.inputDelay = hostDelay;
					ctx->config.maxRollback = hostMaxRb;
					uint64_t epochVal = 0;
					LOAD_64LE(epochVal, NP_HEADER_SIZE + 20, rx);
					sessionRtcEpoch = (int64_t) epochVal;
					gotAck = true;
					break;
				}
			}
		}
	}

	// Bidirectional asymmetric save transfer
	struct mNetplaySavePayload* localSave = calloc(1, sizeof(*localSave));
	struct mNetplaySavePayload* remoteSave = calloc(1, sizeof(*remoteSave));
	if (!localSave || !remoteSave) {
		free(localSave);
		free(remoteSave);
		snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Out of memory during save exchange");
		return false;
	}
	_captureSavePayload(localCore, localSave);
	uint8_t hostRecvBmp[16] = {0};
	uint8_t clientRecvBmp[16] = {0};

	bool saveOk = false;
	if (ctx->config.role == mNETPLAY_ROLE_HOST) {
		saveOk = _sendSavePhase(ctx, 0, localSave, NULL, 0, hostHelloAckPkt, abortFlag, deadlineMs) &&
		         _recvSavePhase(ctx, 1, remoteSave, hostRecvBmp, abortFlag, deadlineMs);
	} else {
		saveOk = _recvSavePhase(ctx, 0, remoteSave, clientRecvBmp, abortFlag, deadlineMs) &&
		         _sendSavePhase(ctx, 1, localSave, clientRecvBmp, 0, NULL, abortFlag, deadlineMs);
	}
	if (!saveOk) {
		free(localSave);
		free(remoteSave);
		return false;
	}

	// START / START_ACK barrier
	if (ctx->config.role == mNETPLAY_ROLE_HOST) {
		uint64_t lastStartMs = 0;
		bool gotStartAck = false;
		while (!gotStartAck) {
			if (abortFlag && *abortFlag) {
				free(localSave);
				free(remoteSave);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Start barrier aborted");
				return false;
			}
			if (_nowMs() >= deadlineMs) {
				free(localSave);
				free(remoteSave);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out at start barrier");
				return false;
			}
			uint64_t now = _nowMs();
			if (now - lastStartMs >= 25) {
				lastStartMs = now;
				_sendSaveAck(ctx, 1, hostRecvBmp);
				uint8_t startPkt[NP_START_SIZE];
				memset(startPkt, 0, sizeof(startPkt));
				_writeHeader(startPkt, NP_PKT_START, 0, ctx->sessionId);
				STORE_64LE((uint64_t) sessionRtcEpoch, NP_HEADER_SIZE, startPkt);
				SocketSendTo(ctx->sock, startPkt, sizeof(startPkt), &ctx->peerAddr, ctx->peerPort);
				++ctx->packetsSent;
			}
			Socket reads[2] = { ctx->sock, INVALID_SOCKET };
			SocketPoll(1, reads, NULL, NULL, 10);
			uint8_t rx[NP_SAVE_CHUNK_MAX_PKT];
			struct Address srcAddr;
			int srcPort = 0;
			ssize_t rxLen;
			while ((rxLen = SocketRecvFrom(ctx->sock, rx, sizeof(rx), &srcAddr, &srcPort)) > 0) {
				++ctx->packetsRecv;
				uint8_t type = 0;
				uint32_t sid = 0;
				if (!_readHeader(rx, (size_t) rxLen, &type, NULL, &sid) || sid != ctx->sessionId) {
					continue;
				}
				if (type == NP_PKT_START_ACK || type == NP_PKT_INPUT) {
					gotStartAck = true;
					break;
				}
			}
		}
	} else {
		bool gotStart = false;
		while (!gotStart) {
			if (abortFlag && *abortFlag) {
				free(localSave);
				free(remoteSave);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Start barrier aborted");
				return false;
			}
			if (_nowMs() >= deadlineMs) {
				free(localSave);
				free(remoteSave);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out waiting for Host START");
				return false;
			}
			Socket reads[2] = { ctx->sock, INVALID_SOCKET };
			SocketPoll(1, reads, NULL, NULL, 10);
			uint8_t rx[NP_SAVE_CHUNK_MAX_PKT];
			struct Address srcAddr;
			int srcPort = 0;
			ssize_t rxLen;
			while ((rxLen = SocketRecvFrom(ctx->sock, rx, sizeof(rx), &srcAddr, &srcPort)) > 0) {
				++ctx->packetsRecv;
				uint8_t type = 0;
				uint32_t sid = 0;
				if (!_readHeader(rx, (size_t) rxLen, &type, NULL, &sid) || sid != ctx->sessionId) {
					continue;
				}
				if (type == NP_PKT_SAVE_CHUNK && rx[NP_HEADER_SIZE] == 0) {
					_sendSaveAck(ctx, 0, clientRecvBmp);
				} else if (type == NP_PKT_START || type == NP_PKT_INPUT) {
					if (type == NP_PKT_START && (size_t) rxLen >= NP_START_SIZE) {
						uint64_t val64 = 0;
						LOAD_64LE(val64, NP_HEADER_SIZE, rx);
						sessionRtcEpoch = (int64_t) val64;
					}
					uint8_t ack[NP_START_ACK_SIZE];
					_writeHeader(ack, NP_PKT_START_ACK, 0, ctx->sessionId);
					SocketSendTo(ctx->sock, ack, sizeof(ack), &ctx->peerAddr, ctx->peerPort);
					++ctx->packetsSent;
					gotStart = true;
					break;
				}
			}
		}
	}

	struct mCore* core0 = (ctx->config.role == mNETPLAY_ROLE_HOST) ? localCore : remoteCore;
	struct mCore* core1 = (ctx->config.role == mNETPLAY_ROLE_HOST) ? remoteCore : localCore;
	int localPlayer = (ctx->config.role == mNETPLAY_ROLE_HOST) ? 0 : 1;

	if (!mCoreDualGBAInit(&ctx->dual, core0, core1, localPlayer, sessionRtcEpoch)) {
		free(localSave);
		free(remoteSave);
		snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Failed to initialize Dual-GBA lockstep cores");
		return false;
	}

	_applySavePayload(localCore, localSave);
	ctx->localSaveMasked = true;
	_applySavePayload(remoteCore, remoteSave);
	free(localSave);
	free(remoteSave);

	_forceDeterministicCoreConfig(ctx->dual.cores[0], &ctx->dual.rtcSources[0]);
	_forceDeterministicCoreConfig(ctx->dual.cores[1], &ctx->dual.rtcSources[1]);

	for (int f = 0; f < ctx->config.inputDelay; ++f) {
		ctx->localInputs[f].frameTag = (uint32_t) f;
		ctx->localInputs[f].keys = 0;
		ctx->localInputs[f].valid = true;
		ctx->remoteInputs[f].frameTag = (uint32_t) f;
		ctx->remoteInputs[f].actualKeys = 0;
		ctx->remoteInputs[f].usedKeys = 0;
		ctx->remoteInputs[f].confirmed = true;
		ctx->remoteInputs[f].usedValid = true;
		ctx->confirmedRemoteFrame = (uint32_t) f;
	}
	ctx->verifiedFrame = (uint32_t) ctx->config.inputDelay;

	mCoreDualGBASaveSnapshot(&ctx->dual, 0);
	ctx->lastPacketRecvMs = _nowMs();
	ctx->connected = true;
	return true;
}

static uint16_t _selectRemoteKeysForFrame(struct mCoreNetplayContext* ctx, uint32_t frame) {
	struct mCoreNetplayRemoteSlot* rslot = &ctx->remoteInputs[frame % mCORE_NETPLAY_INPUT_RING];
	uint16_t keys;
	if (rslot->confirmed && rslot->frameTag == frame) {
		keys = rslot->actualKeys;
	} else {
		keys = ctx->lastConfirmedRemoteKeys;
		if (rslot->frameTag != frame) {
			rslot->frameTag = frame;
			rslot->confirmed = false;
			rslot->actualKeys = 0;
		}
	}
	rslot->usedKeys = keys;
	rslot->usedValid = true;
	return keys;
}

static bool _executeShadowJob(struct mCoreNetplayContext* ctx) {
	if (ctx->raJobType == mNETPLAY_RA_JOB_STEP_ONE) {
		mCoreDualGBAStepFrame(&ctx->raDual, ctx->raJobK0[0], ctx->raJobK1[0], false, true, NULL);
		return true;
	}
	if (ctx->raJobType == mNETPLAY_RA_JOB_RESYNC) {
		if (!mCoreDualGBARestoreSnapshotFrom(&ctx->raDual, ctx->runAheadBaseSnap)) {
			return false;
		}
		for (int j = 0; j < ctx->raJobFrames; ++j) {
			bool isFinal = (j == ctx->raJobFrames - 1);
			mCoreDualGBAStepFrame(&ctx->raDual, ctx->raJobK0[j], ctx->raJobK1[j], !isFinal, true, NULL);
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

static void _startShadowJob(struct mCoreNetplayContext* ctx, int jobType, int frames, const uint16_t* k0, const uint16_t* k1) {
	ctx->raJobType = jobType;
	ctx->raJobFrames = frames;
	for (int i = 0; i < frames; ++i) {
		ctx->raJobK0[i] = k0[i];
		ctx->raJobK1[i] = k1[i];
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

bool mCoreNetplayAttachRunAhead(struct mCoreNetplayContext* ctx, struct mCore* raLocalCore, struct mCore* raRemoteCore, bool onThread) {
	if (!ctx || !ctx->connected || !ctx->dual.initialized || ctx->config.runAheadFrames <= 0 ||
	    !ctx->runAheadBaseSnap || !raLocalCore || !raRemoteCore || ctx->raInitialized) {
		return false;
	}

	struct mCore* raCore0 = (ctx->config.role == mNETPLAY_ROLE_HOST) ? raLocalCore : raRemoteCore;
	struct mCore* raCore1 = (ctx->config.role == mNETPLAY_ROLE_HOST) ? raRemoteCore : raLocalCore;
	if (!mCoreDualGBAInitEx(&ctx->raDual, raCore0, raCore1, ctx->dual.localPlayer, ctx->dual.sessionRtcEpoch, false)) {
		return false;
	}

	for (int i = 0; i < 2; ++i) {
		struct GBA* authGba = ctx->dual.cores[i]->board;
		struct GBA* raGba = ctx->raDual.cores[i]->board;
		void* cloned = NULL;
		size_t saveSize = ctx->dual.cores[i]->savedataClone(ctx->dual.cores[i], &cloned);
		if (saveSize > mCORE_NETPLAY_MAX_SAVE_SIZE) {
			saveSize = mCORE_NETPLAY_MAX_SAVE_SIZE;
		}
		struct VFile* memVf = VFileMemChunk((cloned && saveSize > 0) ? cloned : NULL, saveSize);
		if (memVf) {
			GBASavedataMask(&raGba->memory.savedata, memVf, false);
		}
		if (authGba->memory.savedata.type != GBA_SAVEDATA_AUTODETECT &&
		    authGba->memory.savedata.type != GBA_SAVEDATA_FORCE_NONE) {
			GBASavedataForceType(&raGba->memory.savedata, authGba->memory.savedata.type);
			if (cloned && saveSize > 0 && raGba->memory.savedata.data) {
				size_t curSize = GBASavedataSize(&raGba->memory.savedata);
				size_t copySize = saveSize < curSize ? saveSize : curSize;
				memcpy(raGba->memory.savedata.data, cloned, copySize);
			}
		}
		free(cloned);
		raGba->memory.savedata.dirty = 0;
		raGba->memory.savedata.dirtAge = 0;

		if (authGba->memory.hw.devices & HW_RTC) {
			if (!(raGba->memory.hw.devices & HW_RTC)) {
				GBAHardwareInitRTC(&raGba->memory.hw);
			}
			GBAPristineCow(raGba);
			raGba->memory.hw.rtc.control = authGba->memory.hw.rtc.control;
			memcpy(raGba->memory.hw.rtc.time, authGba->memory.hw.rtc.time, sizeof(raGba->memory.hw.rtc.time));
			raGba->memory.hw.rtc.lastLatch = authGba->memory.hw.rtc.lastLatch;
			raGba->memory.hw.rtc.offset = authGba->memory.hw.rtc.offset;
			raGba->memory.hw.rtc.useUtc = true;
		}

		_forceDeterministicCoreConfig(ctx->raDual.cores[i], &ctx->raDual.rtcSources[i]);
		ctx->raDual.cores[i]->setSync(ctx->raDual.cores[i], NULL);
		_setCoreSuppression(ctx->raDual.cores[i], true, true, true);
	}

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

bool mCoreNetplayStep(struct mCoreNetplayContext* ctx, struct mCoreSync* sync, const volatile bool* abortFlag) {
	if (!ctx || !ctx->connected || ctx->disconnected || !ctx->dual.initialized) {
		return false;
	}

	uint16_t liveKeys = mCoreNetplayGetLocalKeys(ctx);

	_drainPackets(ctx);
	if (ctx->disconnected) {
		return false;
	}

	// Schedule local input at frame + inputDelay
	uint32_t curFrame = ctx->dual.frame;
	uint32_t schedFrame = curFrame + (uint32_t) ctx->config.inputDelay;
	struct mCoreNetplayInputSlot* lslot = &ctx->localInputs[schedFrame % mCORE_NETPLAY_INPUT_RING];
	if (!lslot->valid || lslot->frameTag != schedFrame) {
		lslot->frameTag = schedFrame;
		lslot->keys = liveKeys;
		lslot->valid = true;
	}
	uint64_t nowMs = _nowMs();
	if (schedFrame != ctx->lastSentSchedFrame || (nowMs - ctx->lastInputSendMs >= 16)) {
		_sendInputPacket(ctx, schedFrame);
		ctx->lastSentSchedFrame = schedFrame;
		ctx->lastInputSendMs = nowMs;
	}

	// Enforce maxRollback cap against confirmed remote frame
	int64_t confRemote = (ctx->confirmedRemoteFrame == UINT32_MAX) ? -1LL : (int64_t) ctx->confirmedRemoteFrame;
	if ((int64_t) curFrame - confRemote > (int64_t) ctx->config.maxRollback) {
		++ctx->stallsCount;
		Socket reads[2] = { ctx->sock, INVALID_SOCKET };
		SocketPoll(1, reads, NULL, NULL, 2);
		_drainPackets(ctx);
		if (abortFlag && *abortFlag) {
			return false;
		}
		if (_nowMs() - ctx->lastPacketRecvMs > 10000) {
			ctx->disconnected = true;
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Remote peer timed out");
			mLOG(STATUS, ERROR, "Netplay disconnected: %s", ctx->errorMessage);
			return false;
		}
		confRemote = (ctx->confirmedRemoteFrame == UINT32_MAX) ? -1LL : (int64_t) ctx->confirmedRemoteFrame;
		if ((int64_t) curFrame - confRemote > (int64_t) ctx->config.maxRollback) {
			return false;
		}
	}

	// Frame-advantage time sync: gently pace if running noticeably ahead of peer
	if (ctx->haveRemotePacket) {
		int64_t advantage = (int64_t) curFrame - (int64_t) ctx->remoteLatestFrame;
		if (advantage >= 2) {
			Socket reads[2] = { ctx->sock, INVALID_SOCKET };
			SocketPoll(1, reads, NULL, NULL, 2);
			_drainPackets(ctx);
			if (ctx->disconnected) {
				return false;
			}
		}
	}

	// Scan for mispredictions starting at verifiedFrame
	uint32_t mispredictFrame = UINT32_MAX;
	uint32_t scanLimit = curFrame;
	uint32_t newVerified = ctx->verifiedFrame;
	for (uint32_t f = ctx->verifiedFrame; f < scanLimit; ++f) {
		const struct mCoreNetplayRemoteSlot* rslot = &ctx->remoteInputs[f % mCORE_NETPLAY_INPUT_RING];
		if (!rslot->confirmed || rslot->frameTag != f) {
			break;
		}
		if (!rslot->usedValid || rslot->usedKeys != rslot->actualKeys) {
			mispredictFrame = f;
			break;
		}
		newVerified = f + 1;
	}
	ctx->verifiedFrame = newVerified;

	bool didRollback = (mispredictFrame != UINT32_MAX);
	if (didRollback) {
		if (!mCoreDualGBARestoreSnapshot(&ctx->dual, mispredictFrame)) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Rollback failed to restore snapshot for frame %u (cur=%u)", mispredictFrame, curFrame);
			mLOG(STATUS, ERROR, "Netplay disconnected: %s", ctx->errorMessage);
			ctx->disconnected = true;
			return false;
		}
		++ctx->rollbackCount;
		ctx->rollbackFramesTotal += (curFrame - mispredictFrame);

		uint32_t advVerified = mispredictFrame;
		bool stillConfirmed = true;
		for (uint32_t f = mispredictFrame; f < curFrame; ++f) {
			const struct mCoreNetplayInputSlot* ls = &ctx->localInputs[f % mCORE_NETPLAY_INPUT_RING];
			uint16_t lk = (ls->valid && ls->frameTag == f) ? ls->keys : 0;
			uint16_t rk = _selectRemoteKeysForFrame(ctx, f);
			uint16_t k0 = (ctx->dual.localPlayer == 0) ? lk : rk;
			uint16_t k1 = (ctx->dual.localPlayer == 0) ? rk : lk;

			mCoreDualGBASaveSnapshot(&ctx->dual, f);
			mCoreDualGBAStepFrame(&ctx->dual, k0, k1, true, true, NULL);

			const struct mCoreNetplayRemoteSlot* rs = &ctx->remoteInputs[f % mCORE_NETPLAY_INPUT_RING];
			if (stillConfirmed && rs->confirmed && rs->frameTag == f) {
				advVerified = f + 1;
			} else {
				stillConfirmed = false;
			}
		}
		ctx->verifiedFrame = advVerified;
		_drainPackets(ctx);
		if (ctx->disconnected) {
			return false;
		}
	}

	// Step current frame with visible core rendering + audio enabled
	const struct mCoreNetplayInputSlot* curLSlot = &ctx->localInputs[curFrame % mCORE_NETPLAY_INPUT_RING];
	uint16_t lk = (curLSlot->valid && curLSlot->frameTag == curFrame) ? curLSlot->keys : liveKeys;
	uint16_t rk = _selectRemoteKeysForFrame(ctx, curFrame);
	uint16_t k0 = (ctx->dual.localPlayer == 0) ? lk : rk;
	uint16_t k1 = (ctx->dual.localPlayer == 0) ? rk : lk;

	mCoreDualGBASaveSnapshot(&ctx->dual, curFrame);

	// Emit periodic deterministic checksum once a checksum boundary snapshot is saved and verified
	while (ctx->verifiedFrame >= ctx->nextChecksumFrame && ctx->nextChecksumFrame <= curFrame) {
		uint32_t cf = ctx->nextChecksumFrame;
		const struct mCoreDualGBASnapshot* snap = &ctx->dual.snapshots[cf % mCORE_NETPLAY_RING_SIZE];
		if (!snap->valid || snap->frame != cf) {
			break;
		}
		uint32_t crc = mCoreDualGBASnapshotChecksum(snap);
		_recordLocalChecksum(ctx, cf, crc);
		ctx->nextChecksumFrame += mCORE_NETPLAY_CHECKSUM_INTERVAL;
	}

	if (ctx->config.runAheadFrames > 0 && ctx->runAheadBaseSnap && ctx->raInitialized) {
		int raFrames = ctx->config.runAheadFrames;
		uint16_t futureK0[mCORE_NETPLAY_MAX_RUN_AHEAD];
		uint16_t futureK1[mCORE_NETPLAY_MAX_RUN_AHEAD];
		for (int r = 1; r <= raFrames; ++r) {
			uint32_t rf = curFrame + (uint32_t) r;
			const struct mCoreNetplayInputSlot* rls = &ctx->localInputs[rf % mCORE_NETPLAY_INPUT_RING];
			uint16_t rlk = (rls->valid && rls->frameTag == rf) ? rls->keys : liveKeys;
			const struct mCoreNetplayRemoteSlot* rrs = &ctx->remoteInputs[rf % mCORE_NETPLAY_INPUT_RING];
			uint16_t rrk = (rrs->confirmed && rrs->frameTag == rf) ? rrs->actualKeys : ctx->lastConfirmedRemoteKeys;
			futureK0[r - 1] = (ctx->dual.localPlayer == 0) ? rlk : rrk;
			futureK1[r - 1] = (ctx->dual.localPlayer == 0) ? rrk : rlk;
		}

		bool canFastPath = ctx->raSynced && !didRollback &&
		    ctx->raDual.frame == curFrame + (uint32_t) raFrames &&
		    k0 == ctx->raPredK0[0] && k1 == ctx->raPredK1[0];
		for (int j = 0; canFastPath && j < raFrames - 1; ++j) {
			if (futureK0[j] != ctx->raPredK0[j + 1] || futureK1[j] != ctx->raPredK1[j + 1]) {
				canFastPath = false;
			}
		}

		if (canFastPath) {
			_startShadowJob(ctx, mNETPLAY_RA_JOB_STEP_ONE, 1, &futureK0[raFrames - 1], &futureK1[raFrames - 1]);
			mCoreDualGBAStepFrame(&ctx->dual, k0, k1, true, false, NULL);
			bool shadowOk = _finishShadowJob(ctx);
			_drainPackets(ctx);
			if (shadowOk) {
				for (int j = 0; j < raFrames - 1; ++j) {
					ctx->raPredK0[j] = ctx->raPredK0[j + 1];
					ctx->raPredK1[j] = ctx->raPredK1[j + 1];
				}
				ctx->raPredK0[raFrames - 1] = futureK0[raFrames - 1];
				ctx->raPredK1[raFrames - 1] = futureK1[raFrames - 1];
				++ctx->raFastPathCount;
				if (sync) {
					mCoreSyncPostFrame(sync);
				}
			} else {
				ctx->raSynced = false;
			}
		} else {
			mCoreDualGBAStepFrame(&ctx->dual, k0, k1, true, false, NULL);
			_drainPackets(ctx);
			uint32_t authFrame = ctx->dual.frame;
			mCoreDualGBASaveSnapshotTo(&ctx->dual, authFrame, ctx->runAheadBaseSnap);
			_startShadowJob(ctx, mNETPLAY_RA_JOB_RESYNC, raFrames, futureK0, futureK1);
			bool shadowOk = _finishShadowJob(ctx);
			_drainPackets(ctx);
			if (shadowOk) {
				for (int j = 0; j < raFrames; ++j) {
					ctx->raPredK0[j] = futureK0[j];
					ctx->raPredK1[j] = futureK1[j];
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
	} else if (ctx->config.runAheadFrames > 0 && ctx->runAheadBaseSnap) {
		mCoreDualGBAStepFrame(&ctx->dual, k0, k1, true, false, NULL);
		_drainPackets(ctx);
		uint32_t authFrame = ctx->dual.frame;
		mCoreDualGBASaveSnapshotTo(&ctx->dual, authFrame, ctx->runAheadBaseSnap);
		for (int r = 1; r <= ctx->config.runAheadFrames; ++r) {
			uint32_t rf = curFrame + (uint32_t) r;
			const struct mCoreNetplayInputSlot* rls = &ctx->localInputs[rf % mCORE_NETPLAY_INPUT_RING];
			uint16_t rlk = (rls->valid && rls->frameTag == rf) ? rls->keys : liveKeys;
			const struct mCoreNetplayRemoteSlot* rrs = &ctx->remoteInputs[rf % mCORE_NETPLAY_INPUT_RING];
			uint16_t rrk = (rrs->confirmed && rrs->frameTag == rf) ? rrs->actualKeys : ctx->lastConfirmedRemoteKeys;
			uint16_t rk0 = (ctx->dual.localPlayer == 0) ? rlk : rrk;
			uint16_t rk1 = (ctx->dual.localPlayer == 0) ? rrk : rlk;
			bool isFinal = (r == ctx->config.runAheadFrames);
			mCoreDualGBAStepFrame(&ctx->dual, rk0, rk1, !isFinal, true, NULL);
		}
		if (!mCoreDualGBARestoreSnapshotFrom(&ctx->dual, ctx->runAheadBaseSnap)) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Run-ahead failed to restore snapshot at frame %u", authFrame);
			mLOG(STATUS, ERROR, "Netplay disconnected: %s", ctx->errorMessage);
			ctx->disconnected = true;
			return false;
		}
		_drainPackets(ctx);
		if (sync) {
			mCoreSyncPostFrame(sync);
		}
	} else {
		mCoreDualGBAStepFrame(&ctx->dual, k0, k1, false, false, sync);
	}
	return true;
}

void mCoreNetplayDeinit(struct mCoreNetplayContext* ctx) {
	if (!ctx) {
		return;
	}
	if (ctx->raInitialized) {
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
		mCoreDualGBADeinit(&ctx->raDual);
		ctx->raInitialized = false;
		ctx->raSynced = false;
	}
	if (ctx->runAheadBaseSnap) {
		mappedMemoryFree(ctx->runAheadBaseSnap, sizeof(struct mCoreDualGBASnapshot));
		ctx->runAheadBaseSnap = NULL;
	}
	if (ctx->localSaveMasked && ctx->dual.initialized && ctx->dual.cores[ctx->dual.localPlayer]) {
		struct GBA* localGba = ctx->dual.cores[ctx->dual.localPlayer]->board;
		if (localGba && localGba->memory.savedata.realVf) {
			localGba->memory.savedata.maskWriteback = (ctx->desyncCount == 0);
			GBASavedataUnmask(&localGba->memory.savedata);
		}
		ctx->localSaveMasked = false;
	}
	if (ctx->socketOwned && !SOCKET_FAILED(ctx->sock)) {
		if (ctx->connected && !ctx->disconnected) {
			uint8_t bye[NP_BYE_SIZE];
			_writeHeader(bye, NP_PKT_BYE, 0, ctx->sessionId);
			SocketSendTo(ctx->sock, bye, sizeof(bye), &ctx->peerAddr, ctx->peerPort);
		}
		SocketClose(ctx->sock);
		ctx->sock = INVALID_SOCKET;
		ctx->socketOwned = false;
		SocketSubsystemDeinit();
	}
	mCoreDualGBADeinit(&ctx->dual);
	if (ctx->inputMutexInit) {
		MutexDeinit(&ctx->inputMutex);
		ctx->inputMutexInit = false;
	}
	ctx->connected = false;
}
