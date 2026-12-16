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
#include <stdio.h>

#ifndef _WIN32
#include <sched.h>
#include <time.h>
#endif

static_assert(sizeof(struct GBASerializedState) == mCORE_NETPLAY_GBA_STATE_SIZE, "Unexpected GBASerializedState size");

#define NP_HEADER_SIZE 12
#define NP_HELLO_SIZE (NP_HEADER_SIZE + 36)
#define NP_HELLO_ACK_SIZE (NP_HEADER_SIZE + 32)
#define NP_REJECT_SIZE (NP_HEADER_SIZE + 8)
#define NP_LOBBY_WAIT_SIZE (NP_HEADER_SIZE + 4)
#define NP_LOBBY_READY_SIZE NP_HEADER_SIZE
#define NP_SAVE_HEADER_SIZE 44
#define NP_SAVE_CHUNK_MAX_PKT (NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE + mCORE_NETPLAY_SAVE_CHUNK)
#define NP_SAVE_ACK_SIZE (NP_HEADER_SIZE + 20)
#define NP_START_SIZE (NP_HEADER_SIZE + 12)
#define NP_START_ACK_SIZE NP_HEADER_SIZE
#define NP_INPUT_BASE_SIZE (NP_HEADER_SIZE + 24)
#define NP_INPUT_MAX_PKT (NP_INPUT_BASE_SIZE + mCORE_NETPLAY_REDUNDANCY * 2)
#define NP_RELAY_BASE_SIZE (NP_HEADER_SIZE + 16)
#define NP_RELAY_SLOT_BASE_SIZE 16
#define NP_RELAY_MAX_PKT (NP_RELAY_BASE_SIZE + mCORE_NETPLAY_MAX_PLAYERS * (NP_RELAY_SLOT_BASE_SIZE + mCORE_NETPLAY_REDUNDANCY * 2))
#define NP_BYE_SIZE (NP_HEADER_SIZE + 4)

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
	NP_PKT_LOBBY_WAIT = 10,
	NP_PKT_LOBBY_READY = 11,
	NP_PKT_RELAY_INPUT = 12,
};

enum mCoreNetplayRejectReason {
	NP_REJECT_VERSION = 1,
	NP_REJECT_PLATFORM = 2,
	NP_REJECT_SLOT_ROM = 3,
	NP_REJECT_BIOS = 4,
	NP_REJECT_SKIP_BIOS = 5,
	NP_REJECT_SESSION_FULL = 6,
	NP_REJECT_SLOT_TAKEN = 7,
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

static uint64_t _nowUs(void) {
#ifdef _WIN32
	static LARGE_INTEGER freq = {{0}};
	if (freq.QuadPart == 0) {
		QueryPerformanceFrequency(&freq);
	}
	if (freq.QuadPart > 0) {
		LARGE_INTEGER now;
		QueryPerformanceCounter(&now);
		uint64_t q = (uint64_t) now.QuadPart;
		uint64_t f = (uint64_t) freq.QuadPart;
		return (q / f) * 1000000ULL + ((q % f) * 1000000ULL) / f;
	}
	return (uint64_t) GetTickCount64() * 1000ULL;
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t) ts.tv_sec * 1000000ULL + (uint64_t) (ts.tv_nsec / 1000ULL);
#endif
}

static void _yieldCpu(void) {
#ifdef _WIN32
	SwitchToThread();
#else
	sched_yield();
#endif
}

static bool _addressEqual(const struct Address* a, const struct Address* b) {
	if (!a || !b || a->version != b->version) {
		return false;
	}
	if (a->version == IPV4) {
		return a->ipv4 == b->ipv4;
	}
	return memcmp(a->ipv6, b->ipv6, sizeof(a->ipv6)) == 0;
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
	const struct mCoreMultiGBA* multi = rtc->owner;
	int64_t elapsedSec = ((int64_t) multi->frame * (int64_t) VIDEO_TOTAL_LENGTH) / (int64_t) GBA_ARM7TDMI_FREQUENCY;
	return (time_t) (multi->sessionRtcEpoch + elapsedSec);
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
	uint8_t* checksumCoreBuf = NULL;
	if (allocSnapshotRing) {
		slabSize = sizeof(struct mCoreMultiGBASnapshot) * mCORE_NETPLAY_RING_SIZE;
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

	for (int i = 0; i < numPlayers; ++i) {
		multi->cores[i] = cores[i];
	}
	multi->numPlayers = numPlayers;
	multi->localPlayer = localPlayer;
	multi->sessionRtcEpoch = rtcEpoch;
	multi->frame = 0;
	multi->snapshots = snapshots;
	multi->snapshotSlabSize = slabSize;
	multi->checksumCoreBuf = checksumCoreBuf;

	for (int i = 0; i < numPlayers; ++i) {
		multi->rtcSources[i].owner = multi;
		multi->rtcSources[i].d.sample = NULL;
		multi->rtcSources[i].d.unixTime = _netplayRtcUnixTime;
		multi->rtcSources[i].d.serialize = NULL;
		multi->rtcSources[i].d.deserialize = NULL;

		_forceDeterministicCoreConfig(multi->cores[i], &multi->rtcSources[i]);
		multi->cores[i]->reset(multi->cores[i]);
		_forceDeterministicCoreConfig(multi->cores[i], &multi->rtcSources[i]);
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
			_setCoreSuppression(multi->cores[i], false, true, false);
		} else {
			multi->cores[i]->setSync(multi->cores[i], NULL);
			_setCoreSuppression(multi->cores[i], true, true, true);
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
			_setCoreSuppression(multi->cores[i], false, false, false);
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
	free(multi->checksumCoreBuf);
	multi->checksumCoreBuf = NULL;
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

void mCoreMultiGBASaveSnapshotTo(struct mCoreMultiGBA* multi, uint32_t frame, struct mCoreMultiGBASnapshot* snap) {
	if (!multi || !multi->initialized || !snap) {
		return;
	}
	int n = multi->numPlayers;
	snap->frame = frame;
	snap->numPlayers = n;
	snap->valid = true;

	for (int i = 0; i < n; ++i) {
		memset(snap->coreState[i], 0, mCORE_NETPLAY_GBA_STATE_SIZE);
		memset(snap->lockstepState[i], 0, GBA_SIO_LOCKSTEP_STATE_SIZE);

		struct GBA* gba = multi->cores[i]->board;
		multi->cores[i]->saveState(multi->cores[i], snap->coreState[i]);
		GBASIOLockstepDriverSaveStateInPlace(&multi->drivers[i].d, snap->lockstepState[i], GBA_SIO_LOCKSTEP_STATE_SIZE);
		snap->sleeping[i] = multi->users[i].sleeping;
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
		snap->sioCompleteBeforeLockstep[i] = snap->sioCompleteScheduled[i] &&
		    _eventPrecedes(&gba->timing, &gba->sio.completeEvent, &multi->drivers[i].event);
		snap->sioCompleteWhen[i] = (int32_t) (gba->sio.completeEvent.when - mTimingCurrentTime(&gba->timing));
		snap->cpuPrefetch[i][0] = gba->cpu->prefetch[0];
		snap->cpuPrefetch[i][1] = gba->cpu->prefetch[1];
		snap->biosPrefetch[i] = gba->memory.biosPrefetch;
		snap->rtcLastLatch[i] = (int64_t) gba->memory.hw.rtc.lastLatch;
		snap->rtcOffset[i] = (int64_t) gba->memory.hw.rtc.offset;
		snap->savedataType[i] = (int) gba->memory.savedata.type;
		snap->savedataSize[i] = (uint32_t) _copySavedataOut(&gba->memory.savedata, snap->savedata[i], mCORE_NETPLAY_MAX_SAVE_SIZE);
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
		if (!multi->cores[i]->loadState(multi->cores[i], snap->coreState[i])) {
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
		struct GBA* gba = multi->cores[i]->board;
		mTimingDeschedule(&gba->timing, &gba->sio.completeEvent);
		if (snap->sioCompleteScheduled[i] && snap->sioCompleteBeforeLockstep[i]) {
			mTimingSchedule(&gba->timing, &gba->sio.completeEvent, snap->sioCompleteWhen[i]);
		}
		if (!GBASIOLockstepDriverLoadStateInPlace(&multi->drivers[i].d, snap->lockstepState[i], GBA_SIO_LOCKSTEP_STATE_SIZE)) {
			return false;
		}
		multi->users[i].sleeping = snap->sleeping[i];
		gba->cpu->prefetch[0] = snap->cpuPrefetch[i][0];
		gba->cpu->prefetch[1] = snap->cpuPrefetch[i][1];
		gba->memory.biosPrefetch = snap->biosPrefetch[i];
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
		if (snap->sioCompleteScheduled[i] && !snap->sioCompleteBeforeLockstep[i]) {
			mTimingSchedule(&gba->timing, &gba->sio.completeEvent, snap->sioCompleteWhen[i]);
		} else if (!snap->sioCompleteScheduled[i]) {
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
			_setCoreSuppression(multi->cores[i], suppressVisibleVideo, true, suppressVisibleAudio);
		} else {
			_setCoreSuppression(multi->cores[i], true, true, true);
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
		_flushVideoLogger(multi->cores[multi->localPlayer]);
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
		crc = crc32(crc, snap->coreState[i], mCORE_NETPLAY_GBA_STATE_SIZE);
		crc = crc32(crc, snap->lockstepState[i], GBA_SIO_LOCKSTEP_STATE_SIZE);
		if (snap->savedataSize[i] > 0) {
			crc = crc32(crc, snap->savedata[i], snap->savedataSize[i]);
		}
		int64_t rtcData[2] = { snap->rtcLastLatch[i], snap->rtcOffset[i] };
		crc = crc32(crc, (const uint8_t*) rtcData, sizeof(rtcData));
	}
	return crc;
}

uint32_t mCoreMultiGBAChecksum(struct mCoreMultiGBA* multi) {
	if (!multi || !multi->initialized || !multi->checksumCoreBuf) {
		return 0;
	}
	uint32_t crc = 0;
	for (int i = 0; i < multi->numPlayers; ++i) {
		struct GBA* gba = multi->cores[i]->board;
		memset(multi->checksumCoreBuf, 0, mCORE_NETPLAY_GBA_STATE_SIZE);
		memset(multi->checksumLockBuf, 0, GBA_SIO_LOCKSTEP_STATE_SIZE);
		multi->cores[i]->saveState(multi->cores[i], multi->checksumCoreBuf);
		GBASIOLockstepDriverSaveStateInPlace(&multi->drivers[i].d, multi->checksumLockBuf, GBA_SIO_LOCKSTEP_STATE_SIZE);
		crc = crc32(crc, multi->checksumCoreBuf, mCORE_NETPLAY_GBA_STATE_SIZE);
		crc = crc32(crc, multi->checksumLockBuf, GBA_SIO_LOCKSTEP_STATE_SIZE);
		if (gba->memory.savedata.data &&
		    gba->memory.savedata.type != GBA_SAVEDATA_AUTODETECT &&
		    gba->memory.savedata.type != GBA_SAVEDATA_FORCE_NONE) {
			size_t size = GBASavedataSize(&gba->memory.savedata);
			if (size > 0 && size <= mCORE_NETPLAY_MAX_SAVE_SIZE) {
				crc = crc32(crc, gba->memory.savedata.data, size);
			}
		}
		int64_t rtcData[2] = { (int64_t) gba->memory.hw.rtc.lastLatch, (int64_t) gba->memory.hw.rtc.offset };
		crc = crc32(crc, (const uint8_t*) rtcData, sizeof(rtcData));
	}
	return crc;
}

// --- 2-Player Convenience Wrappers ---

bool mCoreDualGBAInitEx(struct mCoreMultiGBA* dual, struct mCore* core0, struct mCore* core1, int localPlayer, int64_t rtcEpoch, bool allocSnapshotRing) {
	struct mCore* cores[2] = { core0, core1 };
	return mCoreMultiGBAInitEx(dual, cores, 2, localPlayer, rtcEpoch, allocSnapshotRing);
}

bool mCoreDualGBAInit(struct mCoreMultiGBA* dual, struct mCore* core0, struct mCore* core1, int localPlayer, int64_t rtcEpoch) {
	return mCoreDualGBAInitEx(dual, core0, core1, localPlayer, rtcEpoch, true);
}

void mCoreDualGBADeinit(struct mCoreMultiGBA* dual) {
	mCoreMultiGBADeinit(dual);
}

void mCoreDualGBASaveSnapshotTo(struct mCoreMultiGBA* dual, uint32_t frame, struct mCoreMultiGBASnapshot* snap) {
	mCoreMultiGBASaveSnapshotTo(dual, frame, snap);
}

bool mCoreDualGBARestoreSnapshotFrom(struct mCoreMultiGBA* dual, const struct mCoreMultiGBASnapshot* snap) {
	return mCoreMultiGBARestoreSnapshotFrom(dual, snap);
}

void mCoreDualGBASaveSnapshot(struct mCoreMultiGBA* dual, uint32_t frame) {
	mCoreMultiGBASaveSnapshot(dual, frame);
}

bool mCoreDualGBARestoreSnapshot(struct mCoreMultiGBA* dual, uint32_t frame) {
	return mCoreMultiGBARestoreSnapshot(dual, frame);
}

void mCoreDualGBAStepFrame(struct mCoreMultiGBA* dual, uint16_t keys0, uint16_t keys1, bool suppressVisibleVideo, bool suppressVisibleAudio, struct mCoreSync* sync) {
	uint16_t keys[mCORE_NETPLAY_MAX_PLAYERS] = { keys0, keys1, 0, 0 };
	mCoreMultiGBAStepFrame(dual, keys, suppressVisibleVideo, suppressVisibleAudio, sync);
}

uint32_t mCoreDualGBAChecksum(struct mCoreMultiGBA* dual) {
	return mCoreMultiGBAChecksum(dual);
}

uint32_t mCoreDualGBASnapshotChecksum(const struct mCoreMultiGBASnapshot* snapshot) {
	return mCoreMultiGBASnapshotChecksum(snapshot);
}

// --- Direct-UDP Host-Star Multi-Peer Rollback Netplay (v2) ---

static void _writeHeader(uint8_t* buf, uint8_t type, uint8_t senderSlot, uint8_t flags, uint32_t sessionId) {
	STORE_32LE(mCORE_NETPLAY_MAGIC, 0, buf);
	buf[4] = (uint8_t) mCORE_NETPLAY_VERSION;
	buf[5] = type;
	buf[6] = senderSlot;
	buf[7] = flags;
	STORE_32LE(sessionId, 8, buf);
}

static bool _readHeader(const uint8_t* buf, size_t len, uint8_t* outType, uint8_t* outSenderSlot, uint8_t* outFlags, uint32_t* outSessionId) {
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
	if (outSenderSlot) {
		*outSenderSlot = buf[6];
	}
	if (outFlags) {
		*outFlags = buf[7];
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
	case NP_REJECT_SLOT_ROM:
		return "ROM mismatch between peers";
	case NP_REJECT_BIOS:
		return "GBA BIOS checksum mismatch between peers";
	case NP_REJECT_SKIP_BIOS:
		return "BIOS boot setting (skipBios) mismatch between peers";
	case NP_REJECT_SESSION_FULL:
		return "Netplay session is already full";
	case NP_REJECT_SLOT_TAKEN:
		return "Requested player slot is already taken";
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

static uint16_t _payloadTotalChunks(const struct mNetplaySavePayload* payload) {
	uint16_t totalChunks = payload->totalSize > 0
	    ? (uint16_t) ((payload->totalSize + mCORE_NETPLAY_SAVE_CHUNK - 1) / mCORE_NETPLAY_SAVE_CHUNK)
	    : 1;
	if (totalChunks > 128) {
		totalChunks = 128;
	}
	return totalChunks;
}

static void _sendSaveChunkTo(struct mCoreNetplayContext* ctx, const struct Address* addr, int port, uint8_t ownerSlot,
                             const struct mNetplaySavePayload* payload, uint16_t chunkIdx, uint16_t totalChunks) {
	uint32_t offset = (uint32_t) chunkIdx * mCORE_NETPLAY_SAVE_CHUNK;
	uint16_t chunkLen = 0;
	if (offset < payload->totalSize) {
		uint32_t rem = payload->totalSize - offset;
		chunkLen = rem > mCORE_NETPLAY_SAVE_CHUNK ? mCORE_NETPLAY_SAVE_CHUNK : (uint16_t) rem;
	}

	uint8_t pkt[NP_SAVE_CHUNK_MAX_PKT];
	memset(pkt, 0, NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE);
	_writeHeader(pkt, NP_PKT_SAVE_CHUNK, (uint8_t) ctx->localPlayer, 0, ctx->sessionId);
	uint8_t* sh = &pkt[NP_HEADER_SIZE];
	sh[0] = ownerSlot;
	sh[1] = payload->hasRtc;
	sh[2] = payload->rtcControl;
	STORE_16LE(chunkIdx, 4, sh);
	STORE_16LE(totalChunks, 6, sh);
	STORE_32LE(payload->totalSize, 8, sh);
	STORE_32LE((uint32_t) payload->saveType, 12, sh);
	STORE_16LE(chunkLen, 16, sh);
	memcpy(&sh[18], payload->rtcTime, 7);
	STORE_64LE((uint64_t) payload->rtcLastLatch, 25, sh);
	STORE_64LE((uint64_t) payload->rtcOffset, 33, sh);
	if (chunkLen > 0) {
		memcpy(sh + NP_SAVE_HEADER_SIZE, &payload->data[offset], chunkLen);
	}
	SocketSendTo(ctx->sock, pkt, NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE + chunkLen, addr, port);
	++ctx->packetsSent;
}

static void _sendSaveAckTo(struct mCoreNetplayContext* ctx, const struct Address* addr, int port, uint8_t ownerSlot, const uint8_t* recvBmp) {
	uint8_t pkt[NP_SAVE_ACK_SIZE];
	memset(pkt, 0, sizeof(pkt));
	_writeHeader(pkt, NP_PKT_SAVE_ACK, (uint8_t) ctx->localPlayer, 0, ctx->sessionId);
	pkt[NP_HEADER_SIZE + 0] = ownerSlot;
	memcpy(&pkt[NP_HEADER_SIZE + 4], recvBmp, 16);
	SocketSendTo(ctx->sock, pkt, sizeof(pkt), addr, port);
	++ctx->packetsSent;
}

static void _sendByeTo(struct mCoreNetplayContext* ctx, const struct Address* addr, int port, uint8_t discSlot, uint8_t reason) {
	uint8_t pkt[NP_BYE_SIZE];
	memset(pkt, 0, sizeof(pkt));
	_writeHeader(pkt, NP_PKT_BYE, (uint8_t) ctx->localPlayer, 0, ctx->sessionId);
	pkt[NP_HEADER_SIZE + 0] = discSlot;
	pkt[NP_HEADER_SIZE + 1] = reason;
	SocketSendTo(ctx->sock, pkt, sizeof(pkt), addr, port);
	++ctx->packetsSent;
}

static void _broadcastBye(struct mCoreNetplayContext* ctx, int excludeSlot, uint8_t discSlot, uint8_t reason) {
	if (ctx->config.role != mNETPLAY_ROLE_HOST) {
		return;
	}
	for (int s = 1; s < ctx->numPlayers; ++s) {
		if (s != excludeSlot && ctx->peers[s].connected) {
			_sendByeTo(ctx, &ctx->peers[s].addr, ctx->peers[s].port, discSlot, reason);
		}
	}
}

void mCoreNetplayConfigInit(struct mCoreNetplayConfig* config) {
	memset(config, 0, sizeof(*config));
	config->role = mNETPLAY_ROLE_HOST;
	config->numPlayers = 2;
	config->requestedSlot = -1;
	config->hostPort = 23456;
	config->joinPort = 23456;
	config->inputDelay = 1;
	config->maxRollback = 6;
	config->runAheadFrames = 0;
	config->timeoutMs = 15000;
	config->rendezvousPort = RBGBA_RV_DEFAULT_PORT;
}

bool mCoreNetplayInit(struct mCoreNetplayContext* ctx, const struct mCoreNetplayConfig* config) {
	memset(ctx, 0, sizeof(*ctx));
	if (!config) {
		return false;
	}
	ctx->config = *config;
	if (ctx->config.numPlayers < 2) {
		ctx->config.numPlayers = 2;
	} else if (ctx->config.numPlayers > mCORE_NETPLAY_MAX_PLAYERS) {
		ctx->config.numPlayers = mCORE_NETPLAY_MAX_PLAYERS;
	}
	if (ctx->config.requestedSlot < 1 || ctx->config.requestedSlot >= mCORE_NETPLAY_MAX_PLAYERS) {
		ctx->config.requestedSlot = -1;
	}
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

	bool wantRendezvous = (ctx->config.role == mNETPLAY_ROLE_HOST) ? (ctx->config.rendezvousHost[0] != '\0')
	                                                                : (ctx->config.roomCode[0] != '\0');
	SocketSubsystemInit();
	int bindPort = (ctx->config.role == mNETPLAY_ROLE_HOST && !wantRendezvous) ? ctx->config.hostPort : 0;
	ctx->sock = SocketOpenUDP(bindPort, NULL);
	if (SOCKET_FAILED(ctx->sock)) {
		snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Failed to open UDP socket on port %d", bindPort);
		SocketSubsystemDeinit();
		return false;
	}
	SocketSetBlocking(ctx->sock, false);
	ctx->socketOwned = true;
	MutexInit(&ctx->inputMutex);
	ctx->inputMutexInit = true;
	ctx->liveLocalKeys = 0;
	ctx->localSaveMasked = false;
	for (int s = 0; s < mCORE_NETPLAY_MAX_PLAYERS; ++s) {
		ctx->confirmedRemoteFrame[s] = UINT32_MAX;
		ctx->peers[s].ackFrame = UINT32_MAX;
	}
	ctx->nextChecksumFrame = mCORE_NETPLAY_CHECKSUM_INTERVAL;
	ctx->lastSentSchedFrame = UINT32_MAX;
	ctx->lastInputSendMs = 0;
	ctx->paceBaseUs = 0;
	ctx->paceFrames = 0;
	ctx->paceInitialized = false;

	if (wantRendezvous) {
		int rvErr = -1;
		if (!ctx->config.rendezvousHost[0]) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "No rendezvous server configured for room codes");
		} else {
			rvErr = mRendezvousResolve(ctx->config.rendezvousHost, &ctx->rvServerAddr);
			if (rvErr != 0) {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Failed to resolve rendezvous server '%s' (%d)", ctx->config.rendezvousHost, rvErr);
			}
		}
		if (rvErr != 0) {
			SocketClose(ctx->sock);
			ctx->sock = INVALID_SOCKET;
			ctx->socketOwned = false;
			SocketSubsystemDeinit();
			MutexDeinit(&ctx->inputMutex);
			ctx->inputMutexInit = false;
			return false;
		}
		ctx->rvServerPort = ctx->config.rendezvousPort > 0 ? ctx->config.rendezvousPort : RBGBA_RV_DEFAULT_PORT;
		ctx->rvActive = true;
	}

	if (ctx->config.role == mNETPLAY_ROLE_CLIENT) {
		if (!ctx->rvActive) {
			int err = SocketResolveHost(ctx->config.joinHost, &ctx->peers[0].addr);
			if (err != 0) {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Failed to resolve host '%s' (%d)", ctx->config.joinHost, err);
				SocketClose(ctx->sock);
				ctx->sock = INVALID_SOCKET;
				ctx->socketOwned = false;
				SocketSubsystemDeinit();
				MutexDeinit(&ctx->inputMutex);
				ctx->inputMutexInit = false;
				return false;
			}
			ctx->peers[0].port = ctx->config.joinPort;
		}
		ctx->clientNonce = (uint32_t) (_nowMs() ^ ((uintptr_t) ctx >> 4) ^ 0x5A3C9617u);
		if (ctx->clientNonce == 0) {
			ctx->clientNonce = 1;
		}
	} else {
		ctx->numPlayers = ctx->config.numPlayers;
		ctx->localPlayer = 0;
		ctx->sessionId = (uint32_t) (_nowMs() ^ 0xA51234EFu);
		if (ctx->sessionId == 0) {
			ctx->sessionId = 1;
		}
	}

	if (ctx->config.runAheadFrames > 0) {
		ctx->runAheadBaseSnap = anonymousMemoryMap(sizeof(struct mCoreMultiGBASnapshot));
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

static void _buildHelloPacket(uint8_t* pkt, uint32_t localRomCrc, uint32_t biosCrc, uint32_t clientNonce,
                              bool skipBios, int requestedSlot, const uint32_t* optionalSlotCrcs) {
	memset(pkt, 0, NP_HELLO_SIZE);
	_writeHeader(pkt, NP_PKT_HELLO, 0xFF, 0, 0);
	uint8_t* body = &pkt[NP_HEADER_SIZE];
	STORE_32LE(mPLATFORM_GBA, 0, body);
	STORE_32LE(localRomCrc, 4, body);
	STORE_32LE(biosCrc, 8, body);
	STORE_32LE(clientNonce, 12, body);
	body[16] = skipBios ? 1 : 0;
	body[17] = (requestedSlot >= 1 && requestedSlot < mCORE_NETPLAY_MAX_PLAYERS) ? (uint8_t) requestedSlot : 0xFF;
	body[18] = optionalSlotCrcs ? 1 : 0;
	if (optionalSlotCrcs) {
		for (int i = 0; i < mCORE_NETPLAY_MAX_PLAYERS; ++i) {
			STORE_32LE(optionalSlotCrcs[i], 20 + i * 4, body);
		}
	}
}

static void _buildHelloAckPacket(uint8_t* pkt, uint32_t sessionId, uint8_t numPlayers, uint8_t assignedSlot,
                                 uint8_t delay, uint8_t maxRb, uint32_t clientNonce, int64_t rtcEpoch,
                                 const uint32_t slotRomCrcs[mCORE_NETPLAY_MAX_PLAYERS]) {
	memset(pkt, 0, NP_HELLO_ACK_SIZE);
	_writeHeader(pkt, NP_PKT_HELLO_ACK, 0, 0, sessionId);
	uint8_t* body = &pkt[NP_HEADER_SIZE];
	body[0] = numPlayers;
	body[1] = assignedSlot;
	body[2] = delay;
	body[3] = maxRb;
	STORE_32LE(clientNonce, 4, body);
	STORE_64LE((uint64_t) rtcEpoch, 8, body);
	for (int i = 0; i < mCORE_NETPLAY_MAX_PLAYERS; ++i) {
		STORE_32LE(slotRomCrcs[i], 16 + i * 4, body);
	}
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

static void _getLatestLocalChecksum(const struct mCoreNetplayContext* ctx, uint32_t* outFrame, uint32_t* outCrc) {
	uint32_t csFrame = UINT32_MAX;
	uint32_t csCrc = 0;
	for (int i = 0; i < mCORE_NETPLAY_CHECKSUM_SLOTS; ++i) {
		const struct mCoreNetplayChecksumSlot* cs = &ctx->localChecksums[i];
		if (cs->valid && (csFrame == UINT32_MAX || cs->frame > csFrame)) {
			csFrame = cs->frame;
			csCrc = cs->crc32;
		}
	}
	*outFrame = csFrame;
	*outCrc = csCrc;
}

static void _sendClientInputPacket(struct mCoreNetplayContext* ctx, uint32_t schedFrame) {
	uint8_t pkt[NP_INPUT_MAX_PKT];
	memset(pkt, 0, sizeof(pkt));
	_writeHeader(pkt, NP_PKT_INPUT, (uint8_t) ctx->localPlayer, 0, ctx->sessionId);

	uint32_t ackFrame = ctx->peers[0].ackFrame;
	uint32_t firstFrame = schedFrame >= (mCORE_NETPLAY_REDUNDANCY - 1) ? (schedFrame - (mCORE_NETPLAY_REDUNDANCY - 1)) : 0;
	if (ackFrame != UINT32_MAX && ackFrame + 1 < firstFrame) {
		firstFrame = ackFrame + 1;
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

	uint32_t minConf = UINT32_MAX;
	for (int s = 0; s < ctx->numPlayers; ++s) {
		if (s == ctx->localPlayer) {
			continue;
		}
		if (ctx->confirmedRemoteFrame[s] == UINT32_MAX) {
			minConf = UINT32_MAX;
			break;
		}
		if (minConf == UINT32_MAX || ctx->confirmedRemoteFrame[s] < minConf) {
			minConf = ctx->confirmedRemoteFrame[s];
		}
	}

	uint32_t csFrame = UINT32_MAX;
	uint32_t csCrc = 0;
	_getLatestLocalChecksum(ctx, &csFrame, &csCrc);

	uint8_t* body = &pkt[NP_HEADER_SIZE];
	STORE_32LE(firstFrame, 0, body);
	STORE_32LE(minConf, 4, body);
	STORE_32LE(ctx->multi.frame, 8, body);
	STORE_32LE(csFrame, 12, body);
	STORE_32LE(csCrc, 16, body);
	uint16_t rbCap = (ctx->rollbackCount > 0xFFFFu) ? 0xFFFFu : (uint16_t) ctx->rollbackCount;
	body[20] = count;
	STORE_16LE(rbCap, 22, body);
	for (uint8_t i = 0; i < count; ++i) {
		STORE_16LE(packedKeys[i], 24 + i * 2, body);
	}

	size_t pktLen = NP_INPUT_BASE_SIZE + (size_t) count * 2;
	SocketSendTo(ctx->sock, pkt, pktLen, &ctx->peers[0].addr, ctx->peers[0].port);
	++ctx->packetsSent;
}

static void _sendHostRelayPacket(struct mCoreNetplayContext* ctx, int excludeSlot, uint32_t hostSchedFrame) {
	uint8_t pkt[NP_RELAY_MAX_PKT];
	memset(pkt, 0, NP_RELAY_BASE_SIZE);
	_writeHeader(pkt, NP_PKT_RELAY_INPUT, 0, 0, ctx->sessionId);

	uint32_t minClientAck = UINT32_MAX;
	for (int s = 1; s < ctx->numPlayers; ++s) {
		uint32_t ack = ctx->peers[s].ackFrame;
		if (ack == UINT32_MAX) {
			minClientAck = UINT32_MAX;
			break;
		}
		if (minClientAck == UINT32_MAX || ack < minClientAck) {
			minClientAck = ack;
		}
	}

	uint32_t hostCsFrame = UINT32_MAX;
	uint32_t hostCsCrc = 0;
	_getLatestLocalChecksum(ctx, &hostCsFrame, &hostCsCrc);

	uint16_t hostRbCap = (ctx->rollbackCount > 0xFFFFu) ? 0xFFFFu : (uint16_t) ctx->rollbackCount;
	uint8_t* body = &pkt[NP_HEADER_SIZE];
	body[0] = (uint8_t) ctx->numPlayers;
	STORE_16LE(hostRbCap, 2, body);
	STORE_32LE(ctx->multi.frame, 4, body);
	STORE_32LE(hostCsFrame, 8, body);
	STORE_32LE(hostCsCrc, 12, body);

	size_t offset = NP_RELAY_BASE_SIZE;
	for (int s = 0; s < ctx->numPlayers; ++s) {
		uint32_t endFrame = (s == 0) ? hostSchedFrame : ctx->confirmedRemoteFrame[s];
		uint32_t firstFrame = 0;
		uint8_t count = 0;
		uint16_t packedKeys[mCORE_NETPLAY_REDUNDANCY] = {0};

		if (endFrame != UINT32_MAX) {
			firstFrame = endFrame >= (mCORE_NETPLAY_REDUNDANCY - 1) ? (endFrame - (mCORE_NETPLAY_REDUNDANCY - 1)) : 0;
			if (minClientAck != UINT32_MAX && minClientAck + 1 < firstFrame) {
				firstFrame = minClientAck + 1;
			}
			if (endFrame - firstFrame >= mCORE_NETPLAY_REDUNDANCY) {
				firstFrame = endFrame - (mCORE_NETPLAY_REDUNDANCY - 1);
			}
			for (uint32_t f = firstFrame; f <= endFrame && count < mCORE_NETPLAY_REDUNDANCY; ++f) {
				uint16_t keys = 0;
				if (s == 0) {
					const struct mCoreNetplayInputSlot* lslot = &ctx->localInputs[f % mCORE_NETPLAY_INPUT_RING];
					keys = (lslot->valid && lslot->frameTag == f) ? lslot->keys : 0;
				} else {
					const struct mCoreNetplayRemoteSlot* rslot = &ctx->remoteInputs[s][f % mCORE_NETPLAY_INPUT_RING];
					keys = (rslot->confirmed && rslot->frameTag == f) ? rslot->actualKeys : 0;
				}
				packedKeys[count++] = keys;
			}
		}

		uint32_t slotLatest = (s == 0) ? ctx->multi.frame : ctx->remoteLatestFrame[s];
		uint32_t slotConf = (s == 0) ? hostSchedFrame : ctx->confirmedRemoteFrame[s];
		uint16_t slotRb = (s == 0) ? hostRbCap : ctx->remoteRollbackCount[s];

		uint8_t* sb = &pkt[offset];
		memset(sb, 0, NP_RELAY_SLOT_BASE_SIZE);
		STORE_32LE(firstFrame, 0, sb);
		STORE_32LE(slotLatest, 4, sb);
		STORE_32LE(slotConf, 8, sb);
		STORE_16LE(slotRb, 12, sb);
		sb[14] = count;
		for (uint8_t i = 0; i < count; ++i) {
			STORE_16LE(packedKeys[i], NP_RELAY_SLOT_BASE_SIZE + i * 2, sb);
		}
		offset += NP_RELAY_SLOT_BASE_SIZE + (size_t) count * 2;
	}

	for (int s = 1; s < ctx->numPlayers; ++s) {
		if (s != excludeSlot && ctx->peers[s].connected) {
			SocketSendTo(ctx->sock, pkt, offset, &ctx->peers[s].addr, ctx->peers[s].port);
			++ctx->packetsSent;
		}
	}
}

static void _advanceVerifiedInputHash(struct mCoreNetplayContext* ctx, uint32_t upToFrame) {
	for (uint32_t f = ctx->verifiedInputHashFrame; f < upToFrame; ++f) {
		for (int s = 0; s < ctx->numPlayers; ++s) {
			uint16_t k = 0;
			if (s == ctx->localPlayer) {
				const struct mCoreNetplayInputSlot* lslot = &ctx->localInputs[f % mCORE_NETPLAY_INPUT_RING];
				k = (lslot->valid && lslot->frameTag == f) ? lslot->keys : 0;
			} else {
				const struct mCoreNetplayRemoteSlot* rslot = &ctx->remoteInputs[s][f % mCORE_NETPLAY_INPUT_RING];
				k = (rslot->confirmed && rslot->frameTag == f) ? rslot->actualKeys : 0;
			}
			ctx->verifiedInputHash[s] = crc32(ctx->verifiedInputHash[s], (const uint8_t*) &k, sizeof(k));
		}
		ctx->verifiedInputHashFrame = f + 1;
		if (((f + 1) % mCORE_NETPLAY_CHECKSUM_INTERVAL) == 0) {
			size_t idx = ((f + 1) / mCORE_NETPLAY_CHECKSUM_INTERVAL) % mCORE_NETPLAY_CHECKSUM_SLOTS;
			memcpy(ctx->checksumInputHash[idx], ctx->verifiedInputHash, sizeof(ctx->checksumInputHash[idx]));
		}
	}
}

static void _logDesyncDiag(struct mCoreNetplayContext* ctx, int peerSlot, uint32_t frame, uint32_t localCrc, uint32_t remoteCrc) {
	const struct mCoreMultiGBASnapshot* snap = &ctx->multi.snapshots[frame % mCORE_NETPLAY_RING_SIZE];
	const uint32_t* inH = ctx->checksumInputHash[(frame / mCORE_NETPLAY_CHECKSUM_INTERVAL) % mCORE_NETPLAY_CHECKSUM_SLOTS];
	if (snap->valid && snap->frame == frame && snap->numPlayers >= 2) {
		uint32_t c[mCORE_NETPLAY_MAX_PLAYERS] = {0};
		for (int i = 0; i < snap->numPlayers; ++i) {
			c[i] = crc32(0, snap->coreState[i], mCORE_NETPLAY_GBA_STATE_SIZE);
		}
		if (snap->numPlayers == 2) {
			mLOG(STATUS, ERROR, "Netplay DESYNC detected at frame %u (peer=slot%d)! local=%08X remote=%08X (slot0=%08X slot1=%08X in=(%08X,%08X) rollbacks=%llu remoteRollbacks=%u stalls=%llu)",
			     frame, peerSlot, localCrc, remoteCrc, c[0], c[1], inH[0], inH[1],
			     (unsigned long long) ctx->rollbackCount, (unsigned) ctx->remoteRollbackCount[peerSlot],
			     (unsigned long long) ctx->stallsCount);
		} else {
			mLOG(STATUS, ERROR, "Netplay DESYNC detected at frame %u (peer=slot%d)! local=%08X remote=%08X (slot0=%08X slot1=%08X slot2=%08X slot3=%08X in=(%08X,%08X,%08X) rollbacks=%llu remoteRollbacks=%u stalls=%llu)",
			     frame, peerSlot, localCrc, remoteCrc, c[0], c[1], c[2], c[3], inH[0], inH[1], inH[2],
			     (unsigned long long) ctx->rollbackCount, (unsigned) ctx->remoteRollbackCount[peerSlot],
			     (unsigned long long) ctx->stallsCount);
		}
		if (!ctx->desyncDumped) {
			ctx->desyncDumped = true;
			for (int i = 0; i < snap->numPlayers; ++i) {
				uint32_t cyc = 0;
				LOAD_32LE(cyc, 0x0C, snap->coreState[i]);
				uint32_t hdr = crc32(0, snap->coreState[i] + 0x00000, 0x00400);
				uint32_t io = crc32(0, snap->coreState[i] + 0x00400, 0x00400);
				uint32_t vid = crc32(0, snap->coreState[i] + 0x00800, 0x18800);
				uint32_t iw = crc32(0, snap->coreState[i] + 0x19000, 0x08000);
				uint32_t ew = crc32(0, snap->coreState[i] + 0x21000, 0x40000);
				uint32_t lock = crc32(0, snap->lockstepState[i], GBA_SIO_LOCKSTEP_STATE_SIZE);
				uint32_t sav = snap->savedataSize[i] > 0 ? crc32(0, snap->savedata[i], snap->savedataSize[i]) : 0;
				mLOG(STATUS, ERROR, "  DESYNC detail f=%u slot%d: cyc=%08X hdr=%08X io=%08X vid=%08X iw=%08X ew=%08X lock=%08X sav=%08X(%u)",
				     frame, i, cyc, hdr, io, vid, iw, ew, lock, sav, snap->savedataSize[i]);
			}
		}
	} else {
		mLOG(STATUS, ERROR, "Netplay DESYNC detected at frame %u (peer=slot%d)! local=%08X remote=%08X (rollbacks=%llu remoteRollbacks=%u stalls=%llu)",
		     frame, peerSlot, localCrc, remoteCrc,
		     (unsigned long long) ctx->rollbackCount, (unsigned) ctx->remoteRollbackCount[peerSlot],
		     (unsigned long long) ctx->stallsCount);
	}
}

static void _recordLocalChecksum(struct mCoreNetplayContext* ctx, uint32_t frame, uint32_t crc) {
	struct mCoreNetplayChecksumSlot* slot = &ctx->localChecksums[(frame / mCORE_NETPLAY_CHECKSUM_INTERVAL) % mCORE_NETPLAY_CHECKSUM_SLOTS];
	slot->frame = frame;
	slot->crc32 = crc;
	slot->valid = true;

	for (int s = 0; s < ctx->numPlayers; ++s) {
		if (s == ctx->localPlayer) {
			continue;
		}
		if (ctx->config.role == mNETPLAY_ROLE_CLIENT && s != 0) {
			continue;
		}
		const struct mCoreNetplayChecksumSlot* rslot = &ctx->remoteChecksums[s][(frame / mCORE_NETPLAY_CHECKSUM_INTERVAL) % mCORE_NETPLAY_CHECKSUM_SLOTS];
		if (rslot->valid && rslot->frame == frame && rslot->crc32 != crc) {
			++ctx->desyncCount;
			_logDesyncDiag(ctx, s, frame, crc, rslot->crc32);
		}
	}
}

static void _recordRemoteChecksum(struct mCoreNetplayContext* ctx, int peerSlot, uint32_t frame, uint32_t crc) {
	if (peerSlot < 0 || peerSlot >= ctx->numPlayers || peerSlot == ctx->localPlayer) {
		return;
	}
	if (frame == UINT32_MAX || (frame % mCORE_NETPLAY_CHECKSUM_INTERVAL) != 0) {
		return;
	}
	struct mCoreNetplayChecksumSlot* rslot = &ctx->remoteChecksums[peerSlot][(frame / mCORE_NETPLAY_CHECKSUM_INTERVAL) % mCORE_NETPLAY_CHECKSUM_SLOTS];
	if (rslot->valid && rslot->frame == frame) {
		return;
	}
	rslot->frame = frame;
	rslot->crc32 = crc;
	rslot->valid = true;

	const struct mCoreNetplayChecksumSlot* lslot = &ctx->localChecksums[(frame / mCORE_NETPLAY_CHECKSUM_INTERVAL) % mCORE_NETPLAY_CHECKSUM_SLOTS];
	if (lslot->valid && lslot->frame == frame && lslot->crc32 != crc) {
		++ctx->desyncCount;
		_logDesyncDiag(ctx, peerSlot, frame, lslot->crc32, crc);
	}
}

static bool _ingestSlotInputs(struct mCoreNetplayContext* ctx, int slot, uint32_t startFrame, uint8_t count, const uint8_t* keysPtr) {
	bool advanced = false;
	for (uint8_t i = 0; i < count; ++i) {
		uint32_t kf = startFrame + i;
		if (ctx->confirmedRemoteFrame[slot] != UINT32_MAX && kf <= ctx->confirmedRemoteFrame[slot]) {
			continue;
		}
		if (kf > ctx->multi.frame + (uint32_t) ctx->config.maxRollback + 32) {
			continue;
		}
		uint16_t keys = 0;
		LOAD_16LE(keys, i * 2, keysPtr);
		struct mCoreNetplayRemoteSlot* rslot = &ctx->remoteInputs[slot][kf % mCORE_NETPLAY_INPUT_RING];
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
		uint32_t nextFrame = (ctx->confirmedRemoteFrame[slot] == UINT32_MAX) ? 0 : (ctx->confirmedRemoteFrame[slot] + 1);
		const struct mCoreNetplayRemoteSlot* nextSlot = &ctx->remoteInputs[slot][nextFrame % mCORE_NETPLAY_INPUT_RING];
		if (!nextSlot->confirmed || nextSlot->frameTag != nextFrame) {
			break;
		}
		ctx->confirmedRemoteFrame[slot] = nextFrame;
		ctx->lastConfirmedRemoteKeys[slot] = nextSlot->actualKeys;
		advanced = true;
	}
	return advanced;
}

static void _drainPackets(struct mCoreNetplayContext* ctx) {
	uint8_t rx[NP_RELAY_MAX_PKT + 16];
	struct Address srcAddr;
	int srcPort = 0;
	ssize_t rxLen;
	uint64_t nowMs = _nowMs();

	while ((rxLen = SocketRecvFrom(ctx->sock, rx, sizeof(rx), &srcAddr, &srcPort)) > 0) {
		++ctx->packetsRecv;
		uint8_t type = 0;
		uint8_t senderSlot = 0;
		uint32_t sid = 0;
		if (!_readHeader(rx, (size_t) rxLen, &type, &senderSlot, NULL, &sid) || sid != ctx->sessionId) {
			continue;
		}
		if (type == NP_PKT_BYE) {
			uint8_t discSlot = senderSlot;
			uint8_t reason = 0;
			if ((size_t) rxLen >= NP_BYE_SIZE) {
				discSlot = rx[NP_HEADER_SIZE + 0];
				reason = rx[NP_HEADER_SIZE + 1];
			}
			ctx->disconnected = true;
			if (discSlot < ctx->numPlayers) {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Player %u (slot %u) %s",
				         (unsigned) (discSlot + 1), (unsigned) discSlot,
				         reason == 1 ? "timed out" : "disconnected");
			} else {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Remote peer disconnected");
			}
			if (ctx->config.role == mNETPLAY_ROLE_HOST) {
				_broadcastBye(ctx, senderSlot, discSlot, reason);
			}
			break;
		}
		if (type == NP_PKT_START && ctx->config.role == mNETPLAY_ROLE_CLIENT) {
			ctx->lastPacketRecvMs = nowMs;
			ctx->peers[0].lastRecvMs = nowMs;
			uint8_t ack[NP_START_ACK_SIZE];
			_writeHeader(ack, NP_PKT_START_ACK, (uint8_t) ctx->localPlayer, 0, ctx->sessionId);
			SocketSendTo(ctx->sock, ack, sizeof(ack), &ctx->peers[0].addr, ctx->peers[0].port);
			++ctx->packetsSent;
			continue;
		}

		if (ctx->config.role == mNETPLAY_ROLE_HOST) {
			if (type != NP_PKT_INPUT || (size_t) rxLen < NP_INPUT_BASE_SIZE) {
				continue;
			}
			if (senderSlot < 1 || senderSlot >= ctx->numPlayers) {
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
			uint16_t remoteRb = 0;
			LOAD_16LE(remoteRb, 22, body);
			if (count > mCORE_NETPLAY_REDUNDANCY || (size_t) rxLen < NP_INPUT_BASE_SIZE + (size_t) count * 2) {
				continue;
			}

			ctx->peers[senderSlot].lastRecvMs = nowMs;
			ctx->haveRemotePacket[senderSlot] = true;
			ctx->remoteRollbackCount[senderSlot] = remoteRb;
			ctx->peers[senderSlot].rollbackCount = remoteRb;
			if (lastFrame > ctx->remoteLatestFrame[senderSlot]) {
				ctx->remoteLatestFrame[senderSlot] = lastFrame;
				ctx->peers[senderSlot].latestFrame = lastFrame;
			}
			if (ackFrame != UINT32_MAX && (ctx->peers[senderSlot].ackFrame == UINT32_MAX || ackFrame > ctx->peers[senderSlot].ackFrame)) {
				ctx->peers[senderSlot].ackFrame = ackFrame;
			}
			_recordRemoteChecksum(ctx, senderSlot, csFrame, csCrc);

			bool advanced = _ingestSlotInputs(ctx, senderSlot, startFrame, count, &body[24]);
			if (advanced && ctx->numPlayers > 2) {
				_sendHostRelayPacket(ctx, senderSlot, ctx->lastSentSchedFrame);
			}
		} else {
			if (type != NP_PKT_RELAY_INPUT || (size_t) rxLen < NP_RELAY_BASE_SIZE) {
				continue;
			}
			const uint8_t* body = &rx[NP_HEADER_SIZE];
			uint8_t pktNumPlayers = body[0];
			if (pktNumPlayers != ctx->numPlayers) {
				continue;
			}
			uint16_t hostRb = 0;
			LOAD_16LE(hostRb, 2, body);
			uint32_t hostCurFrame, hostCsFrame, hostCsCrc;
			LOAD_32LE(hostCurFrame, 4, body);
			LOAD_32LE(hostCsFrame, 8, body);
			LOAD_32LE(hostCsCrc, 12, body);

			ctx->lastPacketRecvMs = nowMs;
			ctx->peers[0].lastRecvMs = nowMs;
			ctx->haveRemotePacket[0] = true;
			ctx->remoteRollbackCount[0] = hostRb;
			if (hostCurFrame > ctx->remoteLatestFrame[0]) {
				ctx->remoteLatestFrame[0] = hostCurFrame;
			}
			_recordRemoteChecksum(ctx, 0, hostCsFrame, hostCsCrc);

			size_t offset = NP_RELAY_BASE_SIZE;
			for (int s = 0; s < pktNumPlayers; ++s) {
				if ((size_t) rxLen < offset + NP_RELAY_SLOT_BASE_SIZE) {
					break;
				}
				const uint8_t* sb = &rx[offset];
				uint32_t firstFrame, slotLatest, slotConf;
				uint16_t slotRb;
				LOAD_32LE(firstFrame, 0, sb);
				LOAD_32LE(slotLatest, 4, sb);
				LOAD_32LE(slotConf, 8, sb);
				LOAD_16LE(slotRb, 12, sb);
				uint8_t count = sb[14];
				if (count > mCORE_NETPLAY_REDUNDANCY || (size_t) rxLen < offset + NP_RELAY_SLOT_BASE_SIZE + (size_t) count * 2) {
					break;
				}

				if (s == ctx->localPlayer) {
					if (slotConf != UINT32_MAX && (ctx->peers[0].ackFrame == UINT32_MAX || slotConf > ctx->peers[0].ackFrame)) {
						ctx->peers[0].ackFrame = slotConf;
					}
				} else {
					ctx->haveRemotePacket[s] = true;
					ctx->remoteRollbackCount[s] = slotRb;
					if (slotLatest > ctx->remoteLatestFrame[s]) {
						ctx->remoteLatestFrame[s] = slotLatest;
					}
					_ingestSlotInputs(ctx, s, firstFrame, count, &sb[NP_RELAY_SLOT_BASE_SIZE]);
				}
				offset += NP_RELAY_SLOT_BASE_SIZE + (size_t) count * 2;
			}
		}
	}
}

static void _rvAddPunch(struct mCoreNetplayContext* ctx, const struct Address* addr, int port) {
	uint64_t now = _nowMs();
	int freeSlot = -1;
	for (size_t i = 0; i < sizeof(ctx->rvPunch) / sizeof(ctx->rvPunch[0]); ++i) {
		if (ctx->rvPunch[i].active) {
			if (_addressEqual(&ctx->rvPunch[i].addr, addr) && ctx->rvPunch[i].port == port) {
				ctx->rvPunch[i].untilMs = now + 10000;
				return;
			}
		} else if (freeSlot < 0) {
			freeSlot = (int) i;
		}
	}
	if (freeSlot < 0) {
		return;
	}
	ctx->rvPunch[freeSlot].active = true;
	ctx->rvPunch[freeSlot].addr = *addr;
	ctx->rvPunch[freeSlot].port = port;
	ctx->rvPunch[freeSlot].untilMs = now + 10000;
	ctx->rvPunch[freeSlot].lastSendMs = 0;
}

// Keeps the room alive and opens NAT pinholes toward clients the server introduced.
static void _rvHostTick(struct mCoreNetplayContext* ctx, int numPlayers, uint64_t now) {
	if (now - ctx->rvLastKeepaliveMs >= 2000) {
		ctx->rvLastKeepaliveMs = now;
		mRendezvousHostKeepalive(ctx->sock, &ctx->rvServerAddr, ctx->rvServerPort, numPlayers, ctx->roomCode);
	}
	for (size_t i = 0; i < sizeof(ctx->rvPunch) / sizeof(ctx->rvPunch[0]); ++i) {
		if (!ctx->rvPunch[i].active) {
			continue;
		}
		if (now >= ctx->rvPunch[i].untilMs) {
			ctx->rvPunch[i].active = false;
			continue;
		}
		if (now - ctx->rvPunch[i].lastSendMs >= 100) {
			ctx->rvPunch[i].lastSendMs = now;
			mRendezvousSendPunch(ctx->sock, &ctx->rvPunch[i].addr, ctx->rvPunch[i].port);
		}
	}
}

bool mCoreNetplayHandshakeLobby(struct mCoreNetplayContext* ctx, struct mCore* localCore, struct mCore* const* hostCores, const uint32_t* optionalSlotCrcs, const volatile bool* abortFlag) {
	if (!ctx || !localCore) {
		return false;
	}
	if (localCore->platform(localCore) != mPLATFORM_GBA) {
		snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Netplay currently supports GBA only");
		return false;
	}

	struct GBA* localGba = localCore->board;
	uint32_t myLocalRomCrc = localGba->romCrc32;
	uint32_t myBiosCrc = localGba->biosChecksum;
	bool mySkipBios = localCore->opts.skipBios;

	uint64_t startMs = _nowMs();
	uint64_t deadlineMs = startMs + (uint64_t) ctx->config.timeoutMs;

	if (ctx->config.role == mNETPLAY_ROLE_HOST) {
		if (!hostCores) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Host cores array is NULL");
			return false;
		}
		int n = ctx->numPlayers;
		for (int i = 0; i < n; ++i) {
			if (!hostCores[i] || hostCores[i]->platform(hostCores[i]) != mPLATFORM_GBA) {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "All netplay slots must be GBA ROMs");
				return false;
			}
			struct GBA* g = hostCores[i]->board;
			ctx->slotRomCrcs[i] = g->romCrc32;
		}
		ctx->sessionRtcEpoch = (int64_t) time(NULL);

		int joinedCount = 0;
		uint8_t joinedMask = 0x01;
		uint64_t lastWaitBroadcastMs = 0;
		ctx->lobbyStage = 1;
		ctx->lobbyConnectedCount = 1;
		ctx->lobbyConnectedMask = 0x01;

		if (ctx->rvActive) {
			char regCode[RBGBA_RV_CODE_LEN + 1] = {0};
			if (!mRendezvousHostRegister(ctx->sock, &ctx->rvServerAddr, ctx->rvServerPort, n, regCode, 8000,
			                             abortFlag, ctx->errorMessage, sizeof(ctx->errorMessage))) {
				if (!ctx->errorMessage[0]) {
					snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Could not register room with rendezvous server");
				}
				return false;
			}
			ctx->rvLastKeepaliveMs = _nowMs();
			if (ctx->inputMutexInit) {
				MutexLock(&ctx->inputMutex);
			}
			memcpy(ctx->roomCode, regCode, sizeof(regCode));
			ctx->roomCodeReady = true;
			if (ctx->inputMutexInit) {
				MutexUnlock(&ctx->inputMutex);
			}
		}

		while (joinedCount < n - 1) {
			if (abortFlag && *abortFlag) {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Host wait aborted");
				return false;
			}
			uint64_t now = _nowMs();
			if (now >= deadlineMs) {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out waiting for %d player(s) on UDP port %d", (n - 1) - joinedCount, ctx->config.hostPort);
				return false;
			}

			if (ctx->rvActive) {
				_rvHostTick(ctx, n, now);
			}

			if (joinedCount > 0 && now - lastWaitBroadcastMs >= 250) {
				lastWaitBroadcastMs = now;
				uint8_t waitPkt[NP_LOBBY_WAIT_SIZE];
				memset(waitPkt, 0, sizeof(waitPkt));
				_writeHeader(waitPkt, NP_PKT_LOBBY_WAIT, 0, 0, ctx->sessionId);
				waitPkt[NP_HEADER_SIZE + 0] = (uint8_t) n;
				waitPkt[NP_HEADER_SIZE + 1] = joinedMask;
				waitPkt[NP_HEADER_SIZE + 2] = (uint8_t) (joinedCount + 1);
				for (int s = 1; s < n; ++s) {
					if (ctx->peers[s].connected) {
						SocketSendTo(ctx->sock, waitPkt, sizeof(waitPkt), &ctx->peers[s].addr, ctx->peers[s].port);
						++ctx->packetsSent;
					}
				}
			}

			Socket reads[2] = { ctx->sock, INVALID_SOCKET };
			SocketPoll(1, reads, NULL, NULL, 20);

			uint8_t rx[256];
			struct Address srcAddr;
			int srcPort = 0;
			ssize_t rxLen;
			while ((rxLen = SocketRecvFrom(ctx->sock, rx, sizeof(rx), &srcAddr, &srcPort)) > 0) {
				++ctx->packetsRecv;
				if (ctx->rvActive && srcPort == ctx->rvServerPort && _addressEqual(&srcAddr, &ctx->rvServerAddr)) {
					struct Address punchAddr;
					int punchPort = 0;
					if (mRendezvousParsePunch(rx, (size_t) rxLen, &punchAddr, &punchPort)) {
						_rvAddPunch(ctx, &punchAddr, punchPort);
					}
					continue;
				}
				uint8_t type = 0;
				uint32_t sid = 0;
				if (!_readHeader(rx, (size_t) rxLen, &type, NULL, NULL, &sid) || type != NP_PKT_HELLO || (size_t) rxLen < NP_HELLO_SIZE) {
					continue;
				}
				const uint8_t* body = &rx[NP_HEADER_SIZE];
				uint32_t plat, cLocal, bc, nonce;
				LOAD_32LE(plat, 0, body);
				LOAD_32LE(cLocal, 4, body);
				LOAD_32LE(bc, 8, body);
				LOAD_32LE(nonce, 12, body);
				bool peerSkipBios = body[16] != 0;
				uint8_t reqSlot = body[17];
				bool hasSlotCrcs = body[18] != 0;

				// Check idempotent retry from an already-assigned client
				int existingSlot = -1;
				for (int s = 1; s < n; ++s) {
					if (ctx->peers[s].connected && ctx->peers[s].clientNonce == nonce &&
					    _addressEqual(&ctx->peers[s].addr, &srcAddr) && ctx->peers[s].port == srcPort) {
						existingSlot = s;
						break;
					}
				}
				if (existingSlot >= 1) {
					uint8_t ackPkt[NP_HELLO_ACK_SIZE];
					_buildHelloAckPacket(ackPkt, ctx->sessionId, (uint8_t) n, (uint8_t) existingSlot,
					                     (uint8_t) ctx->config.inputDelay, (uint8_t) ctx->config.maxRollback,
					                     nonce, ctx->sessionRtcEpoch, ctx->slotRomCrcs);
					SocketSendTo(ctx->sock, ackPkt, sizeof(ackPkt), &srcAddr, srcPort);
					++ctx->packetsSent;
					continue;
				}

				uint32_t rejectReason = 0;
				int assignedSlot = -1;
				if (plat != mPLATFORM_GBA) {
					rejectReason = NP_REJECT_PLATFORM;
				} else if (bc != myBiosCrc) {
					rejectReason = NP_REJECT_BIOS;
				} else if (peerSkipBios != mySkipBios) {
					rejectReason = NP_REJECT_SKIP_BIOS;
				} else if (hasSlotCrcs) {
					for (int i = 0; i < n; ++i) {
						uint32_t sc = 0;
						LOAD_32LE(sc, 20 + i * 4, body);
						if (sc != ctx->slotRomCrcs[i]) {
							rejectReason = NP_REJECT_SLOT_ROM;
							break;
						}
					}
				}

				if (rejectReason == 0) {
					if (reqSlot >= 1 && reqSlot < (uint8_t) n) {
						if (ctx->peers[reqSlot].connected) {
							rejectReason = NP_REJECT_SLOT_TAKEN;
						} else if (cLocal != ctx->slotRomCrcs[reqSlot]) {
							rejectReason = NP_REJECT_SLOT_ROM;
						} else {
							assignedSlot = (int) reqSlot;
						}
					} else {
						bool anyOpen = false;
						for (int s = 1; s < n; ++s) {
							if (!ctx->peers[s].connected) {
								anyOpen = true;
								if (cLocal == ctx->slotRomCrcs[s]) {
									assignedSlot = s;
									break;
								}
							}
						}
						if (assignedSlot < 0) {
							rejectReason = anyOpen ? NP_REJECT_SLOT_ROM : NP_REJECT_SESSION_FULL;
						}
					}
				}

				if (rejectReason != 0) {
					uint8_t rej[NP_REJECT_SIZE];
					memset(rej, 0, sizeof(rej));
					_writeHeader(rej, NP_PKT_REJECT, 0, 0, ctx->sessionId);
					STORE_32LE(rejectReason, NP_HEADER_SIZE, rej);
					STORE_32LE(nonce, NP_HEADER_SIZE + 4, rej);
					SocketSendTo(ctx->sock, rej, sizeof(rej), &srcAddr, srcPort);
					++ctx->packetsSent;
					if (rejectReason == NP_REJECT_SESSION_FULL || rejectReason == NP_REJECT_SLOT_TAKEN) {
						continue;
					}
					snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "%s", _rejectReasonStr(rejectReason));
					return false;
				}

				ctx->peers[assignedSlot].connected = true;
				ctx->peers[assignedSlot].addr = srcAddr;
				ctx->peers[assignedSlot].port = srcPort;
				ctx->peers[assignedSlot].clientNonce = nonce;
				ctx->peers[assignedSlot].lastRecvMs = _nowMs();
				joinedMask |= (uint8_t) (1u << assignedSlot);
				++joinedCount;
				ctx->lobbyConnectedMask = joinedMask;
				ctx->lobbyConnectedCount = joinedCount + 1;

				uint8_t ackPkt[NP_HELLO_ACK_SIZE];
				_buildHelloAckPacket(ackPkt, ctx->sessionId, (uint8_t) n, (uint8_t) assignedSlot,
				                     (uint8_t) ctx->config.inputDelay, (uint8_t) ctx->config.maxRollback,
				                     nonce, ctx->sessionRtcEpoch, ctx->slotRomCrcs);
				SocketSendTo(ctx->sock, ackPkt, sizeof(ackPkt), &srcAddr, srcPort);
				++ctx->packetsSent;

				if (n > 2) {
					printf("Lobby: %d/%d players connected (slot %d joined)...\n", joinedCount + 1, n, assignedSlot);
					fflush(stdout);
				}
			}
		}
		if (ctx->rvActive && ctx->roomCodeReady) {
			mRendezvousHostClose(ctx->sock, &ctx->rvServerAddr, ctx->rvServerPort, ctx->roomCode);
			if (ctx->inputMutexInit) {
				MutexLock(&ctx->inputMutex);
			}
			ctx->roomCodeReady = false;
			if (ctx->inputMutexInit) {
				MutexUnlock(&ctx->inputMutex);
			}
		}
		ctx->lobbyDone = true;
		return true;
	} else {
		if (ctx->rvActive) {
			uint64_t nowLookup = _nowMs();
			uint64_t remaining = deadlineMs > nowLookup ? deadlineMs - nowLookup : 0;
			uint32_t lookupTimeout = remaining > 10000 ? 10000 : (uint32_t) remaining;
			if (lookupTimeout < 3000) {
				lookupTimeout = 3000;
			}
			if (!mRendezvousClientLookup(ctx->sock, &ctx->rvServerAddr, ctx->rvServerPort, ctx->config.roomCode,
			                             &ctx->peers[0].addr, &ctx->peers[0].port, lookupTimeout, abortFlag,
			                             ctx->errorMessage, sizeof(ctx->errorMessage))) {
				return false;
			}
		}
		uint64_t lastHelloMs = 0;
		uint64_t lastRepunchMs = _nowMs();
		ctx->lobbyStage = 1;
		ctx->lobbyConnectedCount = 1;
		ctx->lobbyConnectedMask = 0x01;
		while (true) {
			if (abortFlag && *abortFlag) {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Client connection aborted");
				return false;
			}
			uint64_t now = _nowMs();
			if (now >= deadlineMs) {
				if (ctx->rvActive) {
					snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out reaching the host for room %s (the host may have left, or a network is blocking direct peer-to-peer connections)", ctx->config.roomCode);
				} else {
					snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out connecting to %s:%d", ctx->config.joinHost, ctx->config.joinPort);
				}
				return false;
			}
			if (ctx->rvActive && now - lastRepunchMs >= 1500) {
				lastRepunchMs = now;
				mRendezvousClientRepunch(ctx->sock, &ctx->rvServerAddr, ctx->rvServerPort, ctx->config.roomCode);
			}
			if (now - lastHelloMs >= 50) {
				lastHelloMs = now;
				uint8_t hello[NP_HELLO_SIZE];
				_buildHelloPacket(hello, myLocalRomCrc, myBiosCrc, ctx->clientNonce, mySkipBios,
				                  ctx->config.requestedSlot, optionalSlotCrcs);
				SocketSendTo(ctx->sock, hello, sizeof(hello), &ctx->peers[0].addr, ctx->peers[0].port);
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
				if (!_readHeader(rx, (size_t) rxLen, &type, NULL, NULL, &sid)) {
					continue;
				}
				if (type == NP_PKT_REJECT && (size_t) rxLen >= NP_REJECT_SIZE) {
					uint32_t reason = 0;
					uint32_t nonce = 0;
					LOAD_32LE(reason, NP_HEADER_SIZE, rx);
					LOAD_32LE(nonce, NP_HEADER_SIZE + 4, rx);
					if (nonce != ctx->clientNonce) {
						continue;
					}
					snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "%s", _rejectReasonStr(reason));
					return false;
				}
				if (type == NP_PKT_HELLO_ACK && (size_t) rxLen >= NP_HELLO_ACK_SIZE) {
					const uint8_t* body = &rx[NP_HEADER_SIZE];
					uint32_t nonce = 0;
					LOAD_32LE(nonce, 4, body);
					if (nonce != ctx->clientNonce) {
						continue;
					}
					int np = (int) body[0];
					int assigned = (int) body[1];
					if (np < 2 || np > mCORE_NETPLAY_MAX_PLAYERS || assigned < 1 || assigned >= np) {
						continue;
					}
					int hostDelay = (int) body[2];
					int hostMaxRb = (int) body[3];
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
					ctx->sessionId = sid;
					ctx->numPlayers = np;
					ctx->localPlayer = assigned;
					ctx->config.inputDelay = hostDelay;
					ctx->config.maxRollback = hostMaxRb;
					uint64_t epochVal = 0;
					LOAD_64LE(epochVal, 8, body);
					ctx->sessionRtcEpoch = (int64_t) epochVal;
					for (int i = 0; i < np; ++i) {
						LOAD_32LE(ctx->slotRomCrcs[i], 16 + i * 4, body);
					}
					ctx->peers[0].connected = true;
					ctx->peers[0].lastRecvMs = _nowMs();
					ctx->lobbyConnectedMask = (uint8_t) (0x01u | (1u << assigned));
					ctx->lobbyConnectedCount = 2;
					ctx->lobbyDone = true;
					return true;
				}
			}
		}
	}
}

bool mCoreNetplayHandshakeSync(struct mCoreNetplayContext* ctx, struct mCore* const* cores, const volatile bool* abortFlag) {
	if (!ctx || !ctx->lobbyDone || !cores) {
		return false;
	}
	int n = ctx->numPlayers;
	if (n < 2 || n > mCORE_NETPLAY_MAX_PLAYERS) {
		return false;
	}
	for (int i = 0; i < n; ++i) {
		if (!cores[i] || cores[i]->platform(cores[i]) != mPLATFORM_GBA) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Missing or non-GBA core for slot %d", i);
			return false;
		}
		struct GBA* g = cores[i]->board;
		if (g->romCrc32 != ctx->slotRomCrcs[i]) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "ROM CRC mismatch on slot %d", i);
			return false;
		}
	}

	struct mNetplaySavePayload* payloads = calloc((size_t) n, sizeof(*payloads));
	if (!payloads) {
		snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Out of memory during save exchange");
		return false;
	}
	_captureSavePayload(cores[ctx->localPlayer], &payloads[ctx->localPlayer]);

	uint64_t startMs = _nowMs();
	uint64_t deadlineMs = startMs + (uint64_t) ctx->config.timeoutMs;
	uint64_t absMaxMs = startMs + 180000ULL;
	if (deadlineMs > absMaxMs) {
		deadlineMs = absMaxMs;
	}

	if (ctx->config.role == mNETPLAY_ROLE_HOST) {
		ctx->lobbyStage = 2;
		ctx->lobbyConnectedCount = n;
		ctx->lobbyConnectedMask = (uint8_t) ((1u << n) - 1u);
		// Phase 2A: Gather saves from all Clients (1..n-1)
		bool gathered[mCORE_NETPLAY_MAX_PLAYERS] = {false};
		bool gatherHaveMeta[mCORE_NETPLAY_MAX_PLAYERS] = {false};
		uint16_t gatherTotal[mCORE_NETPLAY_MAX_PLAYERS] = {0};
		uint8_t gatherBmp[mCORE_NETPLAY_MAX_PLAYERS][16] = {{0}};
		gathered[0] = true;

		uint64_t lastReadyMs = 0;
		while (true) {
			bool allGathered = true;
			for (int s = 1; s < n; ++s) {
				if (!gathered[s]) {
					allGathered = false;
					break;
				}
			}
			if (allGathered) {
				break;
			}
			if (abortFlag && *abortFlag) {
				free(payloads);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Netplay handshake aborted");
				return false;
			}
			uint64_t now = _nowMs();
			if (now >= deadlineMs) {
				free(payloads);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out gathering client savedata");
				return false;
			}
			if (now - lastReadyMs >= 40) {
				lastReadyMs = now;
				uint8_t readyPkt[NP_LOBBY_READY_SIZE];
				_writeHeader(readyPkt, NP_PKT_LOBBY_READY, 0, 0, ctx->sessionId);
				for (int s = 1; s < n; ++s) {
					if (!gatherHaveMeta[s]) {
						SocketSendTo(ctx->sock, readyPkt, sizeof(readyPkt), &ctx->peers[s].addr, ctx->peers[s].port);
						++ctx->packetsSent;
					}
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
				uint8_t type = 0, senderSlot = 0;
				uint32_t sid = 0;
				if (!_readHeader(rx, (size_t) rxLen, &type, &senderSlot, NULL, &sid)) {
					continue;
				}
				if (type == NP_PKT_HELLO && (size_t) rxLen >= NP_HELLO_SIZE) {
					uint32_t nonce = 0;
					LOAD_32LE(nonce, NP_HEADER_SIZE + 12, rx);
					for (int s = 1; s < n; ++s) {
						if (ctx->peers[s].clientNonce == nonce) {
							uint8_t ackPkt[NP_HELLO_ACK_SIZE];
							_buildHelloAckPacket(ackPkt, ctx->sessionId, (uint8_t) n, (uint8_t) s,
							                     (uint8_t) ctx->config.inputDelay, (uint8_t) ctx->config.maxRollback,
							                     nonce, ctx->sessionRtcEpoch, ctx->slotRomCrcs);
							SocketSendTo(ctx->sock, ackPkt, sizeof(ackPkt), &srcAddr, srcPort);
							++ctx->packetsSent;
							break;
						}
					}
					continue;
				}
				if (sid != ctx->sessionId || senderSlot < 1 || senderSlot >= n) {
					continue;
				}
				if (type == NP_PKT_BYE) {
					free(payloads);
					_broadcastBye(ctx, senderSlot, senderSlot, 0);
					snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Player %u (slot %u) disconnected", (unsigned) (senderSlot + 1), (unsigned) senderSlot);
					return false;
				}
				if (type == NP_PKT_SAVE_CHUNK && (size_t) rxLen >= NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE) {
					const uint8_t* sh = &rx[NP_HEADER_SIZE];
					uint8_t owner = sh[0];
					if (owner != senderSlot) {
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
					if (!gatherHaveMeta[owner]) {
						gatherTotal[owner] = tc;
						payloads[owner].totalSize = totalSize;
						payloads[owner].saveType = (int32_t) st;
						payloads[owner].hasRtc = sh[1];
						payloads[owner].rtcControl = sh[2];
						memcpy(payloads[owner].rtcTime, &sh[18], 7);
						uint64_t val64 = 0;
						LOAD_64LE(val64, 25, sh);
						payloads[owner].rtcLastLatch = (int64_t) val64;
						LOAD_64LE(val64, 33, sh);
						payloads[owner].rtcOffset = (int64_t) val64;
						gatherHaveMeta[owner] = true;
					}
					uint32_t offset = (uint32_t) chunkIdx * mCORE_NETPLAY_SAVE_CHUNK;
					if (chunkLen > 0 && offset + chunkLen <= mCORE_NETPLAY_MAX_SAVE_SIZE) {
						memcpy(&payloads[owner].data[offset], sh + NP_SAVE_HEADER_SIZE, chunkLen);
					}
					_bitmapSet(gatherBmp[owner], chunkIdx);
					_sendSaveAckTo(ctx, &ctx->peers[owner].addr, ctx->peers[owner].port, owner, gatherBmp[owner]);
					if (_bitmapAllSet(gatherBmp[owner], gatherTotal[owner])) {
						gathered[owner] = true;
					}
				}
			}
		}

		// Phase 2B: Broadcast all other slots' saves to each Client
		uint16_t payloadChunks[mCORE_NETPLAY_MAX_PLAYERS] = {0};
		for (int k = 0; k < n; ++k) {
			payloadChunks[k] = _payloadTotalChunks(&payloads[k]);
		}
		uint8_t bcastAck[mCORE_NETPLAY_MAX_PLAYERS][mCORE_NETPLAY_MAX_PLAYERS][16] = {{{0}}};
		bool bcastDone[mCORE_NETPLAY_MAX_PLAYERS][mCORE_NETPLAY_MAX_PLAYERS] = {{false}};
		for (int s = 1; s < n; ++s) {
			bcastDone[s][s] = true;
		}
		uint64_t lastBurstMs = 0;

		while (true) {
			bool allBcast = true;
			for (int s = 1; s < n && allBcast; ++s) {
				for (int k = 0; k < n; ++k) {
					if (!bcastDone[s][k]) {
						allBcast = false;
						break;
					}
				}
			}
			if (allBcast) {
				break;
			}
			if (abortFlag && *abortFlag) {
				free(payloads);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Netplay handshake aborted");
				return false;
			}
			uint64_t now = _nowMs();
			if (now >= deadlineMs) {
				free(payloads);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out broadcasting savedata");
				return false;
			}
			if (now - lastBurstMs >= 20) {
				lastBurstMs = now;
				for (int s = 1; s < n; ++s) {
					for (int k = 0; k < n; ++k) {
						if (bcastDone[s][k]) {
							continue;
						}
						int sentThisBurst = 0;
						for (uint16_t c = 0; c < payloadChunks[k] && sentThisBurst < 8; ++c) {
							if (_bitmapGet(bcastAck[s][k], c)) {
								continue;
							}
							_sendSaveChunkTo(ctx, &ctx->peers[s].addr, ctx->peers[s].port, (uint8_t) k, &payloads[k], c, payloadChunks[k]);
							++sentThisBurst;
						}
						break;
					}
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
				uint8_t type = 0, senderSlot = 0;
				uint32_t sid = 0;
				if (!_readHeader(rx, (size_t) rxLen, &type, &senderSlot, NULL, &sid) || sid != ctx->sessionId) {
					continue;
				}
				if (senderSlot < 1 || senderSlot >= n) {
					continue;
				}
				if (type == NP_PKT_BYE) {
					free(payloads);
					_broadcastBye(ctx, senderSlot, senderSlot, 0);
					snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Player %u (slot %u) disconnected", (unsigned) (senderSlot + 1), (unsigned) senderSlot);
					return false;
				}
				if (type == NP_PKT_SAVE_CHUNK && (size_t) rxLen >= NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE && rx[NP_HEADER_SIZE] == senderSlot) {
					_sendSaveAckTo(ctx, &ctx->peers[senderSlot].addr, ctx->peers[senderSlot].port, senderSlot, gatherBmp[senderSlot]);
				} else if (type == NP_PKT_SAVE_ACK && (size_t) rxLen >= NP_SAVE_ACK_SIZE) {
					uint8_t owner = rx[NP_HEADER_SIZE];
					if (owner < n && owner != senderSlot) {
						for (int i = 0; i < 16; ++i) {
							bcastAck[senderSlot][owner][i] |= rx[NP_HEADER_SIZE + 4 + i];
						}
						if (_bitmapAllSet(bcastAck[senderSlot][owner], payloadChunks[owner])) {
							bcastDone[senderSlot][owner] = true;
						}
					}
				}
			}
		}

		// Phase 3: START / START_ACK barrier
		bool startAcked[mCORE_NETPLAY_MAX_PLAYERS] = {false};
		startAcked[0] = true;
		uint64_t lastStartMs = 0;
		while (true) {
			bool allAcked = true;
			for (int s = 1; s < n; ++s) {
				if (!startAcked[s]) {
					allAcked = false;
					break;
				}
			}
			if (allAcked) {
				break;
			}
			if (abortFlag && *abortFlag) {
				free(payloads);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Start barrier aborted");
				return false;
			}
			uint64_t now = _nowMs();
			if (now >= deadlineMs) {
				free(payloads);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out at start barrier");
				return false;
			}
			if (now - lastStartMs >= 25) {
				lastStartMs = now;
				uint8_t startPkt[NP_START_SIZE];
				memset(startPkt, 0, sizeof(startPkt));
				_writeHeader(startPkt, NP_PKT_START, 0, 0, ctx->sessionId);
				STORE_64LE((uint64_t) ctx->sessionRtcEpoch, NP_HEADER_SIZE, startPkt);
				startPkt[NP_HEADER_SIZE + 8] = (uint8_t) n;
				for (int s = 1; s < n; ++s) {
					if (!startAcked[s]) {
						SocketSendTo(ctx->sock, startPkt, sizeof(startPkt), &ctx->peers[s].addr, ctx->peers[s].port);
						++ctx->packetsSent;
					}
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
				uint8_t type = 0, senderSlot = 0;
				uint32_t sid = 0;
				if (!_readHeader(rx, (size_t) rxLen, &type, &senderSlot, NULL, &sid) || sid != ctx->sessionId) {
					continue;
				}
				if (senderSlot < 1 || senderSlot >= n) {
					continue;
				}
				if (type == NP_PKT_BYE) {
					free(payloads);
					_broadcastBye(ctx, senderSlot, senderSlot, 0);
					snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Player %u (slot %u) disconnected", (unsigned) (senderSlot + 1), (unsigned) senderSlot);
					return false;
				}
				if (type == NP_PKT_SAVE_CHUNK && (size_t) rxLen >= NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE && rx[NP_HEADER_SIZE] == senderSlot) {
					_sendSaveAckTo(ctx, &ctx->peers[senderSlot].addr, ctx->peers[senderSlot].port, senderSlot, gatherBmp[senderSlot]);
				} else if (type == NP_PKT_START_ACK || type == NP_PKT_INPUT) {
					startAcked[senderSlot] = true;
				}
			}
		}
	} else {
		// Client: wait for LOBBY_READY (while LOBBY_WAIT extends timeout), upload own save, receive all other saves, wait for START
		bool lobbyReady = false;
		uint16_t myTotalChunks = _payloadTotalChunks(&payloads[ctx->localPlayer]);
		uint8_t sendAckBmp[16] = {0};
		bool sendDone = false;

		uint8_t recvBmp[mCORE_NETPLAY_MAX_PLAYERS][16] = {{0}};
		uint16_t recvTotal[mCORE_NETPLAY_MAX_PLAYERS] = {0};
		bool recvHaveMeta[mCORE_NETPLAY_MAX_PLAYERS] = {false};
		bool recvDone[mCORE_NETPLAY_MAX_PLAYERS] = {false};
		recvDone[ctx->localPlayer] = true;

		uint64_t lastBurstMs = 0;
		bool gotStart = false;

		while (!gotStart) {
			if (abortFlag && *abortFlag) {
				free(payloads);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Netplay handshake aborted");
				return false;
			}
			uint64_t now = _nowMs();
			if (now >= deadlineMs) {
				free(payloads);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out syncing savedata / waiting for Host START");
				return false;
			}
			if (lobbyReady && !sendDone && now - lastBurstMs >= 20) {
				lastBurstMs = now;
				int sentThisBurst = 0;
				for (uint16_t c = 0; c < myTotalChunks && sentThisBurst < 8; ++c) {
					if (_bitmapGet(sendAckBmp, c)) {
						continue;
					}
					_sendSaveChunkTo(ctx, &ctx->peers[0].addr, ctx->peers[0].port, (uint8_t) ctx->localPlayer, &payloads[ctx->localPlayer], c, myTotalChunks);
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
				uint8_t type = 0, senderSlot = 0;
				uint32_t sid = 0;
				if (!_readHeader(rx, (size_t) rxLen, &type, &senderSlot, NULL, &sid) || sid != ctx->sessionId) {
					continue;
				}
				if (type == NP_PKT_BYE) {
					uint8_t discSlot = (size_t) rxLen >= NP_BYE_SIZE ? rx[NP_HEADER_SIZE] : 0;
					free(payloads);
					snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Player %u (slot %u) disconnected", (unsigned) (discSlot + 1), (unsigned) discSlot);
					return false;
				}
				if (type == NP_PKT_LOBBY_WAIT) {
					uint64_t newDeadline = _nowMs() + (uint64_t) ctx->config.timeoutMs;
					deadlineMs = newDeadline < absMaxMs ? newDeadline : absMaxMs;
					if ((size_t) rxLen >= NP_LOBBY_WAIT_SIZE) {
						ctx->lobbyConnectedMask = rx[NP_HEADER_SIZE + 1];
						ctx->lobbyConnectedCount = rx[NP_HEADER_SIZE + 2];
					}
					continue;
				}
				if (type == NP_PKT_LOBBY_READY) {
					lobbyReady = true;
					ctx->lobbyStage = 2;
					ctx->lobbyConnectedCount = n;
					ctx->lobbyConnectedMask = (uint8_t) ((1u << n) - 1u);
					continue;
				}
				if (type == NP_PKT_SAVE_ACK && (size_t) rxLen >= NP_SAVE_ACK_SIZE) {
					lobbyReady = true;
					ctx->lobbyStage = 2;
					ctx->lobbyConnectedCount = n;
					ctx->lobbyConnectedMask = (uint8_t) ((1u << n) - 1u);
					uint8_t owner = rx[NP_HEADER_SIZE];
					if (owner == (uint8_t) ctx->localPlayer) {
						for (int i = 0; i < 16; ++i) {
							sendAckBmp[i] |= rx[NP_HEADER_SIZE + 4 + i];
						}
						if (_bitmapAllSet(sendAckBmp, myTotalChunks)) {
							sendDone = true;
						}
					}
					continue;
				}
				if (type == NP_PKT_SAVE_CHUNK && (size_t) rxLen >= NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE) {
					lobbyReady = true;
					ctx->lobbyStage = 2;
					ctx->lobbyConnectedCount = n;
					ctx->lobbyConnectedMask = (uint8_t) ((1u << n) - 1u);
					const uint8_t* sh = &rx[NP_HEADER_SIZE];
					uint8_t owner = sh[0];
					if (owner >= n || owner == (uint8_t) ctx->localPlayer) {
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
					if (!recvHaveMeta[owner]) {
						recvTotal[owner] = tc;
						payloads[owner].totalSize = totalSize;
						payloads[owner].saveType = (int32_t) st;
						payloads[owner].hasRtc = sh[1];
						payloads[owner].rtcControl = sh[2];
						memcpy(payloads[owner].rtcTime, &sh[18], 7);
						uint64_t val64 = 0;
						LOAD_64LE(val64, 25, sh);
						payloads[owner].rtcLastLatch = (int64_t) val64;
						LOAD_64LE(val64, 33, sh);
						payloads[owner].rtcOffset = (int64_t) val64;
						recvHaveMeta[owner] = true;
					}
					uint32_t offset = (uint32_t) chunkIdx * mCORE_NETPLAY_SAVE_CHUNK;
					if (chunkLen > 0 && offset + chunkLen <= mCORE_NETPLAY_MAX_SAVE_SIZE) {
						memcpy(&payloads[owner].data[offset], sh + NP_SAVE_HEADER_SIZE, chunkLen);
					}
					_bitmapSet(recvBmp[owner], chunkIdx);
					_sendSaveAckTo(ctx, &ctx->peers[0].addr, ctx->peers[0].port, owner, recvBmp[owner]);
					if (_bitmapAllSet(recvBmp[owner], recvTotal[owner])) {
						recvDone[owner] = true;
					}
					continue;
				}
				if (type == NP_PKT_START || type == NP_PKT_RELAY_INPUT) {
					bool allRecv = sendDone;
					for (int k = 0; k < n && allRecv; ++k) {
						if (!recvDone[k]) {
							allRecv = false;
						}
					}
					if (!allRecv) {
						continue;
					}
					if (type == NP_PKT_START && (size_t) rxLen >= NP_START_SIZE) {
						uint64_t val64 = 0;
						LOAD_64LE(val64, NP_HEADER_SIZE, rx);
						ctx->sessionRtcEpoch = (int64_t) val64;
					}
					uint8_t ack[NP_START_ACK_SIZE];
					_writeHeader(ack, NP_PKT_START_ACK, (uint8_t) ctx->localPlayer, 0, ctx->sessionId);
					SocketSendTo(ctx->sock, ack, sizeof(ack), &ctx->peers[0].addr, ctx->peers[0].port);
					++ctx->packetsSent;
					gotStart = true;
					break;
				}
			}
		}
	}

	if (!mCoreMultiGBAInit(&ctx->multi, cores, n, ctx->localPlayer, ctx->sessionRtcEpoch)) {
		free(payloads);
		snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Failed to initialize Multi-GBA lockstep cores");
		return false;
	}

	for (int i = 0; i < n; ++i) {
		_applySavePayload(cores[i], &payloads[i]);
		_forceDeterministicCoreConfig(ctx->multi.cores[i], &ctx->multi.rtcSources[i]);
	}
	ctx->localSaveMasked = true;
	free(payloads);

	for (int f = 0; f < ctx->config.inputDelay; ++f) {
		ctx->localInputs[f].frameTag = (uint32_t) f;
		ctx->localInputs[f].keys = 0;
		ctx->localInputs[f].valid = true;
		for (int s = 0; s < n; ++s) {
			if (s == ctx->localPlayer) {
				continue;
			}
			ctx->remoteInputs[s][f].frameTag = (uint32_t) f;
			ctx->remoteInputs[s][f].actualKeys = 0;
			ctx->remoteInputs[s][f].usedKeys = 0;
			ctx->remoteInputs[s][f].confirmed = true;
			ctx->remoteInputs[s][f].usedValid = true;
			ctx->confirmedRemoteFrame[s] = (uint32_t) f;
		}
	}
	ctx->verifiedFrame = (uint32_t) ctx->config.inputDelay;

	mCoreMultiGBASaveSnapshot(&ctx->multi, 0);
	uint64_t nowMs = _nowMs();
	ctx->lastPacketRecvMs = nowMs;
	for (int s = 0; s < n; ++s) {
		ctx->peers[s].lastRecvMs = nowMs;
	}
	ctx->lobbyStage = 3;
	ctx->connected = true;
	return true;
}

bool mCoreNetplayHandshake(struct mCoreNetplayContext* ctx, struct mCore* localCore, struct mCore* remoteCore, const volatile bool* abortFlag) {
	if (!ctx || !localCore || !remoteCore) {
		return false;
	}
	if (ctx->config.role == mNETPLAY_ROLE_HOST) {
		ctx->config.numPlayers = 2;
		ctx->numPlayers = 2;
		struct mCore* hostCores[2] = { localCore, remoteCore };
		if (!mCoreNetplayHandshakeLobby(ctx, localCore, hostCores, NULL, abortFlag)) {
			return false;
		}
		return mCoreNetplayHandshakeSync(ctx, hostCores, abortFlag);
	} else {
		if (!mCoreNetplayHandshakeLobby(ctx, localCore, NULL, NULL, abortFlag)) {
			return false;
		}
		struct mCore* clientCores[mCORE_NETPLAY_MAX_PLAYERS] = {0};
		clientCores[0] = remoteCore;
		clientCores[1] = localCore;
		return mCoreNetplayHandshakeSync(ctx, clientCores, abortFlag);
	}
}

static uint16_t _selectRemoteKeysForFrame(struct mCoreNetplayContext* ctx, int slot, uint32_t frame) {
	struct mCoreNetplayRemoteSlot* rslot = &ctx->remoteInputs[slot][frame % mCORE_NETPLAY_INPUT_RING];
	uint16_t keys;
	if (rslot->confirmed && rslot->frameTag == frame) {
		keys = rslot->actualKeys;
	} else {
		keys = ctx->lastConfirmedRemoteKeys[slot];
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

	for (int i = 0; i < n; ++i) {
		struct GBA* authGba = ctx->multi.cores[i]->board;
		struct GBA* raGba = ctx->raMulti.cores[i]->board;
		void* cloned = NULL;
		size_t saveSize = ctx->multi.cores[i]->savedataClone(ctx->multi.cores[i], &cloned);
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

		_forceDeterministicCoreConfig(ctx->raMulti.cores[i], &ctx->raMulti.rtcSources[i]);
		ctx->raMulti.cores[i]->setSync(ctx->raMulti.cores[i], NULL);
		_setCoreSuppression(ctx->raMulti.cores[i], true, true, true);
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

bool mCoreNetplayAttachRunAhead(struct mCoreNetplayContext* ctx, struct mCore* raLocalCore, struct mCore* raRemoteCore, bool onThread) {
	if (!ctx || !raLocalCore || !raRemoteCore) {
		return false;
	}
	struct mCore* raCores[2];
	if (ctx->config.role == mNETPLAY_ROLE_HOST) {
		raCores[0] = raLocalCore;
		raCores[1] = raRemoteCore;
	} else {
		raCores[0] = raRemoteCore;
		raCores[1] = raLocalCore;
	}
	return mCoreNetplayAttachRunAheadMulti(ctx, raCores, onThread);
}

static bool _checkPeerTimeouts(struct mCoreNetplayContext* ctx, uint64_t nowMs) {
	if (ctx->config.role == mNETPLAY_ROLE_HOST) {
		for (int s = 1; s < ctx->numPlayers; ++s) {
			if (nowMs - ctx->peers[s].lastRecvMs > 10000) {
				ctx->disconnected = true;
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Player %d (slot %d) timed out", s + 1, s);
				mLOG(STATUS, ERROR, "Netplay disconnected: %s", ctx->errorMessage);
				_broadcastBye(ctx, s, (uint8_t) s, 1);
				return false;
			}
		}
	} else {
		if (nowMs - ctx->lastPacketRecvMs > 10000) {
			ctx->disconnected = true;
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Host (Player 1) timed out");
			mLOG(STATUS, ERROR, "Netplay disconnected: %s", ctx->errorMessage);
			return false;
		}
	}
	return true;
}

static int64_t _minConfirmedRemoteFrame(const struct mCoreNetplayContext* ctx) {
	int64_t minConf = INT64_MAX;
	for (int s = 0; s < ctx->numPlayers; ++s) {
		if (s == ctx->localPlayer) {
			continue;
		}
		int64_t c = (ctx->confirmedRemoteFrame[s] == UINT32_MAX) ? -1LL : (int64_t) ctx->confirmedRemoteFrame[s];
		if (c < minConf) {
			minConf = c;
		}
	}
	return minConf;
}

static void _assembleFrameKeys(struct mCoreNetplayContext* ctx, uint32_t frame, uint16_t lk, uint16_t outKeys[mCORE_NETPLAY_MAX_PLAYERS]) {
	for (int s = 0; s < ctx->numPlayers; ++s) {
		if (s == ctx->localPlayer) {
			outKeys[s] = lk;
		} else {
			outKeys[s] = _selectRemoteKeysForFrame(ctx, s, frame);
		}
	}
}

bool mCoreNetplayStep(struct mCoreNetplayContext* ctx, struct mCoreSync* sync, const volatile bool* abortFlag) {
	if (!ctx || !ctx->connected || ctx->disconnected || !ctx->multi.initialized) {
		return false;
	}

	bool usePacer = (sync != NULL && !sync->audioWait);
	if (usePacer) {
		_drainPackets(ctx);
		if (ctx->disconnected) {
			return false;
		}
		double targetFps = (sync->fpsTarget > 0.f)
		    ? (double) sync->fpsTarget
		    : ((double) GBA_ARM7TDMI_FREQUENCY / (double) VIDEO_TOTAL_LENGTH);
		double framePeriodUs = 1000000.0 / targetFps;
		uint64_t nowUs = _nowUs();
		if (!ctx->paceInitialized) {
			ctx->paceBaseUs = nowUs;
			ctx->paceFrames = 0;
			ctx->paceInitialized = true;
		}
		uint64_t deadlineUs = ctx->paceBaseUs + (uint64_t) ((double) ctx->paceFrames * framePeriodUs + 0.5);
		if (nowUs < deadlineUs) {
			while (nowUs < deadlineUs) {
				if (abortFlag && *abortFlag) {
					return false;
				}
				if (ctx->lastSentSchedFrame != UINT32_MAX) {
					uint64_t waitNowMs = _nowMs();
					if (waitNowMs - ctx->lastInputSendMs >= 16) {
						if (ctx->config.role == mNETPLAY_ROLE_HOST) {
							_sendHostRelayPacket(ctx, -1, ctx->lastSentSchedFrame);
						} else {
							_sendClientInputPacket(ctx, ctx->lastSentSchedFrame);
						}
						ctx->lastInputSendMs = waitNowMs;
					}
				}
				if (!_checkPeerTimeouts(ctx, _nowMs())) {
					return false;
				}
				uint64_t remUs = deadlineUs - nowUs;
				if (remUs > 2000ULL) {
					int pollMs = (int) ((remUs - 1000ULL) / 1000ULL);
					if (pollMs < 1) {
						pollMs = 1;
					} else if (pollMs > 2) {
						pollMs = 2;
					}
					Socket reads[2] = { ctx->sock, INVALID_SOCKET };
					SocketPoll(1, reads, NULL, NULL, pollMs);
					_drainPackets(ctx);
					return false;
				}
				_drainPackets(ctx);
				if (ctx->disconnected) {
					return false;
				}
				_yieldCpu();
				nowUs = _nowUs();
			}
		} else if (nowUs > deadlineUs + 50000ULL) {
			ctx->paceBaseUs = nowUs;
			ctx->paceFrames = 0;
		}
	}

	uint16_t liveKeys = mCoreNetplayGetLocalKeys(ctx);

	_drainPackets(ctx);
	if (ctx->disconnected) {
		return false;
	}

	int n = ctx->numPlayers;
	uint32_t curFrame = ctx->multi.frame;
	uint32_t schedFrame = curFrame + (uint32_t) ctx->config.inputDelay;
	struct mCoreNetplayInputSlot* lslot = &ctx->localInputs[schedFrame % mCORE_NETPLAY_INPUT_RING];
	if (!lslot->valid || lslot->frameTag != schedFrame) {
		lslot->frameTag = schedFrame;
		lslot->keys = liveKeys;
		lslot->valid = true;
	}
	uint64_t nowMs = _nowMs();
	if (schedFrame != ctx->lastSentSchedFrame || (nowMs - ctx->lastInputSendMs >= 16)) {
		if (ctx->config.role == mNETPLAY_ROLE_HOST) {
			_sendHostRelayPacket(ctx, -1, schedFrame);
		} else {
			_sendClientInputPacket(ctx, schedFrame);
		}
		ctx->lastSentSchedFrame = schedFrame;
		ctx->lastInputSendMs = nowMs;
	}

	// Enforce maxRollback cap against earliest confirmed remote slot
	int64_t minConf = _minConfirmedRemoteFrame(ctx);
	if ((int64_t) curFrame - minConf > (int64_t) ctx->config.maxRollback) {
		++ctx->stallsCount;
		Socket reads[2] = { ctx->sock, INVALID_SOCKET };
		SocketPoll(1, reads, NULL, NULL, 2);
		_drainPackets(ctx);
		if (ctx->disconnected || (abortFlag && *abortFlag)) {
			return false;
		}
		if (!_checkPeerTimeouts(ctx, _nowMs())) {
			return false;
		}
		minConf = _minConfirmedRemoteFrame(ctx);
		if ((int64_t) curFrame - minConf > (int64_t) ctx->config.maxRollback) {
			if (usePacer) {
				ctx->paceBaseUs = _nowUs();
				ctx->paceFrames = 0;
			}
			return false;
		}
	}

	// Frame-advantage time sync: gently pace if running ahead of slowest peer
	bool allHavePacket = true;
	uint32_t minLatest = UINT32_MAX;
	for (int s = 0; s < n; ++s) {
		if (s == ctx->localPlayer) {
			continue;
		}
		if (!ctx->haveRemotePacket[s]) {
			allHavePacket = false;
			break;
		}
		if (ctx->remoteLatestFrame[s] < minLatest) {
			minLatest = ctx->remoteLatestFrame[s];
		}
	}
	if (allHavePacket) {
		int64_t advantage = (int64_t) curFrame - (int64_t) minLatest;
		if (advantage >= 2) {
			if (usePacer) {
				ctx->paceBaseUs += 2000ULL;
				_drainPackets(ctx);
				if (ctx->disconnected) {
					return false;
				}
			} else {
				Socket reads[2] = { ctx->sock, INVALID_SOCKET };
				SocketPoll(1, reads, NULL, NULL, 2);
				_drainPackets(ctx);
				if (ctx->disconnected) {
					return false;
				}
			}
		}
	}

	// Scan for mispredictions starting at verifiedFrame across all remote slots
	uint32_t mispredictFrame = UINT32_MAX;
	uint32_t newVerified = ctx->verifiedFrame;
	bool allConfirmedSoFar = true;
	for (uint32_t f = ctx->verifiedFrame; f < curFrame; ++f) {
		bool frameAllConfirmed = true;
		for (int s = 0; s < n; ++s) {
			if (s == ctx->localPlayer) {
				continue;
			}
			const struct mCoreNetplayRemoteSlot* rslot = &ctx->remoteInputs[s][f % mCORE_NETPLAY_INPUT_RING];
			if (!rslot->confirmed || rslot->frameTag != f) {
				frameAllConfirmed = false;
				continue;
			}
			if (!rslot->usedValid || rslot->usedKeys != rslot->actualKeys) {
				mispredictFrame = f;
				break;
			}
		}
		if (mispredictFrame != UINT32_MAX) {
			break;
		}
		if (allConfirmedSoFar && frameAllConfirmed) {
			newVerified = f + 1;
		} else {
			allConfirmedSoFar = false;
		}
	}
	ctx->verifiedFrame = newVerified;

	bool didRollback = (mispredictFrame != UINT32_MAX);
	if (didRollback) {
		if (!mCoreMultiGBARestoreSnapshot(&ctx->multi, mispredictFrame)) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Rollback failed to restore snapshot for frame %u (cur=%u)", mispredictFrame, curFrame);
			mLOG(STATUS, ERROR, "Netplay disconnected: %s", ctx->errorMessage);
			ctx->disconnected = true;
			return false;
		}
		++ctx->rollbackCount;
		ctx->rollbackFramesTotal += (curFrame - mispredictFrame);

		uint32_t oldVerified = ctx->verifiedFrame;
		uint32_t advVerified = mispredictFrame;
		bool stillConfirmed = (mispredictFrame == oldVerified);
		for (uint32_t f = mispredictFrame; f < curFrame; ++f) {
			const struct mCoreNetplayInputSlot* ls = &ctx->localInputs[f % mCORE_NETPLAY_INPUT_RING];
			uint16_t lk = (ls->valid && ls->frameTag == f) ? ls->keys : 0;
			uint16_t stepKeys[mCORE_NETPLAY_MAX_PLAYERS] = {0};
			_assembleFrameKeys(ctx, f, lk, stepKeys);

			mCoreMultiGBASaveSnapshot(&ctx->multi, f);
			mCoreMultiGBAStepFrame(&ctx->multi, stepKeys, true, true, NULL);

			if (stillConfirmed) {
				bool frameAllConf = true;
				for (int s = 0; s < n; ++s) {
					if (s == ctx->localPlayer) {
						continue;
					}
					const struct mCoreNetplayRemoteSlot* rs = &ctx->remoteInputs[s][f % mCORE_NETPLAY_INPUT_RING];
					if (!rs->confirmed || rs->frameTag != f) {
						frameAllConf = false;
						break;
					}
				}
				if (frameAllConf) {
					advVerified = f + 1;
				} else {
					stillConfirmed = false;
				}
			}
		}
		ctx->verifiedFrame = (mispredictFrame == oldVerified) ? advVerified : oldVerified;
		_drainPackets(ctx);
		if (ctx->disconnected) {
			return false;
		}
	}

	// Step current frame
	const struct mCoreNetplayInputSlot* curLSlot = &ctx->localInputs[curFrame % mCORE_NETPLAY_INPUT_RING];
	uint16_t curLk = (curLSlot->valid && curLSlot->frameTag == curFrame) ? curLSlot->keys : liveKeys;
	uint16_t curKeys[mCORE_NETPLAY_MAX_PLAYERS] = {0};
	_assembleFrameKeys(ctx, curFrame, curLk, curKeys);

	mCoreMultiGBASaveSnapshot(&ctx->multi, curFrame);

	_advanceVerifiedInputHash(ctx, ctx->verifiedFrame);

	while (ctx->verifiedFrame >= ctx->nextChecksumFrame && ctx->nextChecksumFrame <= curFrame) {
		uint32_t cf = ctx->nextChecksumFrame;
		const struct mCoreMultiGBASnapshot* snap = &ctx->multi.snapshots[cf % mCORE_NETPLAY_RING_SIZE];
		if (!snap->valid || snap->frame != cf) {
			break;
		}
		uint32_t crc = mCoreMultiGBASnapshotChecksum(snap);
		_recordLocalChecksum(ctx, cf, crc);
		ctx->nextChecksumFrame += mCORE_NETPLAY_CHECKSUM_INTERVAL;
	}

	if (ctx->config.runAheadFrames > 0 && ctx->runAheadBaseSnap && ctx->raInitialized) {
		int raFrames = ctx->config.runAheadFrames;
		uint16_t futureKeys[mCORE_NETPLAY_MAX_RUN_AHEAD][mCORE_NETPLAY_MAX_PLAYERS] = {{0}};
		for (int r = 1; r <= raFrames; ++r) {
			uint32_t rf = curFrame + (uint32_t) r;
			const struct mCoreNetplayInputSlot* rls = &ctx->localInputs[rf % mCORE_NETPLAY_INPUT_RING];
			uint16_t rlk = (rls->valid && rls->frameTag == rf) ? rls->keys : liveKeys;
			for (int s = 0; s < n; ++s) {
				if (s == ctx->localPlayer) {
					futureKeys[r - 1][s] = rlk;
				} else {
					const struct mCoreNetplayRemoteSlot* rrs = &ctx->remoteInputs[s][rf % mCORE_NETPLAY_INPUT_RING];
					futureKeys[r - 1][s] = (rrs->confirmed && rrs->frameTag == rf) ? rrs->actualKeys : ctx->lastConfirmedRemoteKeys[s];
				}
			}
		}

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
			_drainPackets(ctx);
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
			_drainPackets(ctx);
			uint32_t authFrame = ctx->multi.frame;
			mCoreMultiGBASaveSnapshotTo(&ctx->multi, authFrame, ctx->runAheadBaseSnap);
			_startShadowJob(ctx, mNETPLAY_RA_JOB_RESYNC, raFrames, futureKeys);
			bool shadowOk = _finishShadowJob(ctx);
			_drainPackets(ctx);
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
	} else if (ctx->config.runAheadFrames > 0 && ctx->runAheadBaseSnap) {
		mCoreMultiGBAStepFrame(&ctx->multi, curKeys, true, false, NULL);
		_drainPackets(ctx);
		uint32_t authFrame = ctx->multi.frame;
		mCoreMultiGBASaveSnapshotTo(&ctx->multi, authFrame, ctx->runAheadBaseSnap);
		for (int r = 1; r <= ctx->config.runAheadFrames; ++r) {
			uint32_t rf = curFrame + (uint32_t) r;
			const struct mCoreNetplayInputSlot* rls = &ctx->localInputs[rf % mCORE_NETPLAY_INPUT_RING];
			uint16_t rlk = (rls->valid && rls->frameTag == rf) ? rls->keys : liveKeys;
			uint16_t rk[mCORE_NETPLAY_MAX_PLAYERS] = {0};
			for (int s = 0; s < n; ++s) {
				if (s == ctx->localPlayer) {
					rk[s] = rlk;
				} else {
					const struct mCoreNetplayRemoteSlot* rrs = &ctx->remoteInputs[s][rf % mCORE_NETPLAY_INPUT_RING];
					rk[s] = (rrs->confirmed && rrs->frameTag == rf) ? rrs->actualKeys : ctx->lastConfirmedRemoteKeys[s];
				}
			}
			bool isFinal = (r == ctx->config.runAheadFrames);
			mCoreMultiGBAStepFrame(&ctx->multi, rk, !isFinal, true, NULL);
		}
		if (!mCoreMultiGBARestoreSnapshotFrom(&ctx->multi, ctx->runAheadBaseSnap)) {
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
		mCoreMultiGBAStepFrame(&ctx->multi, curKeys, false, false, sync);
	}
	if (usePacer) {
		++ctx->paceFrames;
	}
	return true;
}

bool mCoreNetplayGetRoomCode(struct mCoreNetplayContext* ctx, char* out, size_t outLen) {
	if (!ctx || !out || outLen == 0) {
		return false;
	}
	bool ready = false;
	if (ctx->inputMutexInit) {
		MutexLock(&ctx->inputMutex);
	}
	if (ctx->roomCodeReady) {
		snprintf(out, outLen, "%s", ctx->roomCode);
		ready = true;
	}
	if (ctx->inputMutexInit) {
		MutexUnlock(&ctx->inputMutex);
	}
	return ready;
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
		mCoreMultiGBADeinit(&ctx->raMulti);
		ctx->raInitialized = false;
		ctx->raSynced = false;
	}
	if (ctx->runAheadBaseSnap) {
		mappedMemoryFree(ctx->runAheadBaseSnap, sizeof(struct mCoreMultiGBASnapshot));
		ctx->runAheadBaseSnap = NULL;
	}
	if (ctx->rvActive && ctx->roomCodeReady && ctx->config.role == mNETPLAY_ROLE_HOST && !SOCKET_FAILED(ctx->sock)) {
		mRendezvousHostClose(ctx->sock, &ctx->rvServerAddr, ctx->rvServerPort, ctx->roomCode);
		ctx->roomCodeReady = false;
	}
	if (ctx->connected && !ctx->disconnected && !SOCKET_FAILED(ctx->sock)) {
		if (ctx->config.role == mNETPLAY_ROLE_HOST) {
			_broadcastBye(ctx, -1, 0, 0);
		} else if (ctx->peers[0].connected) {
			_sendByeTo(ctx, &ctx->peers[0].addr, ctx->peers[0].port, (uint8_t) ctx->localPlayer, 0);
		}
	}
	if (ctx->localSaveMasked && ctx->multi.initialized) {
		struct mCore* localCore = ctx->multi.cores[ctx->multi.localPlayer];
		if (localCore) {
			struct GBA* localGba = localCore->board;
			if (localGba) {
				localGba->memory.savedata.maskWriteback = false;
				GBASavedataUnmask(&localGba->memory.savedata);
			}
		}
		ctx->localSaveMasked = false;
	}
	if (ctx->multi.initialized) {
		mCoreMultiGBADeinit(&ctx->multi);
	}
	if (ctx->socketOwned && !SOCKET_FAILED(ctx->sock)) {
		SocketClose(ctx->sock);
		ctx->sock = INVALID_SOCKET;
		ctx->socketOwned = false;
		SocketSubsystemDeinit();
	}
	if (ctx->inputMutexInit) {
		MutexDeinit(&ctx->inputMutex);
		ctx->inputMutexInit = false;
	}
	ctx->connected = false;
}
