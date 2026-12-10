/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#ifndef M_CORE_NETPLAY_H
#define M_CORE_NETPLAY_H

#include <mgba-util/common.h>

CXX_GUARD_START

#include <mgba/core/interface.h>
#include <mgba/core/lockstep.h>
#include <mgba/internal/gb/audio.h>
#include <mgba/internal/gba/dma.h>
#include <mgba/internal/gba/sio.h>
#include <mgba/internal/gba/sio/lockstep.h>
#include <mgba-util/socket.h>
#include <mgba-util/threading.h>

struct mCore;
struct mCoreSync;

#define mCORE_NETPLAY_MAGIC 0x4D474E50u
#define mCORE_NETPLAY_VERSION 1u

#define mCORE_NETPLAY_MAX_ROLLBACK 12
#define mCORE_NETPLAY_MAX_RUN_AHEAD 6
#define mCORE_NETPLAY_RING_SIZE 16
#define mCORE_NETPLAY_INPUT_RING 256
#define mCORE_NETPLAY_REDUNDANCY 24
#define mCORE_NETPLAY_SAVE_CHUNK 1024
#define mCORE_NETPLAY_MAX_SAVE_SIZE 0x20000u
#define mCORE_NETPLAY_CHECKSUM_INTERVAL 60
#define mCORE_NETPLAY_CHECKSUM_SLOTS 64
#define mCORE_NETPLAY_GBA_STATE_SIZE 0x61000u

enum mCoreNetplayRole {
	mNETPLAY_ROLE_HOST = 0,
	mNETPLAY_ROLE_CLIENT = 1,
};

struct mCoreNetplayConfig {
	enum mCoreNetplayRole role;
	int hostPort;
	char joinHost[256];
	int joinPort;
	int inputDelay;
	int maxRollback;
	int runAheadFrames;
	int timeoutMs;
};

struct mCoreDualGBA;

struct mNetplayLockstepUser {
	struct mLockstepUser d;
	struct mCoreDualGBA* owner;
	int slot;
	bool sleeping;
};

struct mNetplayRTCSource {
	struct mRTCSource d;
	struct mCoreDualGBA* owner;
};

struct mCoreDualGBASnapshot {
	uint32_t frame;
	bool valid;
	bool sleeping[2];
	int64_t rtcLastLatch[2];
	int64_t rtcOffset[2];
	int savedataType[2];
	uint32_t savedataSize[2];
	struct GBAudioSquareChannel psgCh1[2];
	struct GBAudioSquareChannel psgCh2[2];
	struct GBAudioWaveChannel psgCh3[2];
	struct GBAudioNoiseChannel psgCh4[2];
	uint16_t soundcntX[2];
	bool psgPlaying[2][4];
	bool psgEnable[2];
	int psgFrame[2];
	bool psgSkipFrame[2];
	int32_t audioLastSample[2];
	unsigned audioSampleIndex[2];
	unsigned videoStallMask[2];
	struct GBADMA dma[2][4];
	int activeDMA[2];
	int performingDMA[2];
	bool cpuBlocked[2];
	bool dmaEventScheduled[2];
	int32_t dmaEventWhen[2];
	enum GBASIOMode sioMode[2];
	uint16_t sioSiocnt[2];
	uint16_t sioRcnt[2];
	bool sioCompleteScheduled[2];
	int32_t sioCompleteWhen[2];
	uint8_t coreState[2][mCORE_NETPLAY_GBA_STATE_SIZE];
	uint8_t lockstepState[2][GBA_SIO_LOCKSTEP_STATE_SIZE];
	uint8_t savedata[2][mCORE_NETPLAY_MAX_SAVE_SIZE];
};

struct mCoreDualGBA {
	struct mCore* cores[2];
	int localPlayer;
	int64_t sessionRtcEpoch;
	uint32_t frame;

	struct GBASIOLockstepCoordinator coordinator;
	struct GBASIOLockstepDriver drivers[2];
	struct mNetplayLockstepUser users[2];
	struct mNetplayRTCSource rtcSources[2];

	struct mCoreDualGBASnapshot* snapshots;
	size_t snapshotSlabSize;
	uint8_t* checksumCoreBuf;
	uint8_t checksumLockBuf[GBA_SIO_LOCKSTEP_STATE_SIZE];
	bool initialized;
};

struct mCoreNetplayInputSlot {
	uint32_t frameTag;
	uint16_t keys;
	bool valid;
};

struct mCoreNetplayRemoteSlot {
	uint32_t frameTag;
	uint16_t actualKeys;
	uint16_t usedKeys;
	bool confirmed;
	bool usedValid;
};

struct mCoreNetplayChecksumSlot {
	uint32_t frame;
	uint32_t crc32;
	bool valid;
};

enum mCoreNetplayRAJobType {
	mNETPLAY_RA_JOB_NONE = 0,
	mNETPLAY_RA_JOB_STEP_ONE = 1,
	mNETPLAY_RA_JOB_RESYNC = 2,
};

struct mCoreNetplayContext {
	struct mCoreDualGBA dual;
	struct mCoreNetplayConfig config;

	Socket sock;
	struct Address peerAddr;
	int peerPort;
	uint32_t sessionId;
	bool socketOwned;
	bool connected;
	bool disconnected;
	char errorMessage[256];

	struct mCoreNetplayInputSlot localInputs[mCORE_NETPLAY_INPUT_RING];
	struct mCoreNetplayRemoteSlot remoteInputs[mCORE_NETPLAY_INPUT_RING];
	uint32_t confirmedRemoteFrame;
	uint32_t verifiedFrame;
	uint32_t remoteLatestFrame;
	uint32_t remoteAckFrame;
	bool haveRemotePacket;
	uint16_t lastConfirmedRemoteKeys;
	uint64_t lastPacketRecvMs;

	struct mCoreNetplayChecksumSlot localChecksums[mCORE_NETPLAY_CHECKSUM_SLOTS];
	struct mCoreNetplayChecksumSlot remoteChecksums[mCORE_NETPLAY_CHECKSUM_SLOTS];
	uint32_t nextChecksumFrame;

	uint64_t rollbackCount;
	uint64_t rollbackFramesTotal;
	uint64_t desyncCount;
	uint64_t packetsSent;
	uint64_t packetsRecv;
	uint64_t stallsCount;
	uint16_t remoteRollbackCount;

	Mutex inputMutex;
	bool inputMutexInit;
	uint16_t liveLocalKeys;
	bool localSaveMasked;
	struct mCoreDualGBASnapshot* runAheadBaseSnap;

	uint32_t lastSentSchedFrame;
	uint64_t lastInputSendMs;

	struct mCoreDualGBA raDual;
	bool raInitialized;
	bool raSynced;
	bool raOnThread;
	uint16_t raPredK0[mCORE_NETPLAY_MAX_RUN_AHEAD];
	uint16_t raPredK1[mCORE_NETPLAY_MAX_RUN_AHEAD];
	uint64_t raFastPathCount;
	uint64_t raResyncCount;
#ifndef DISABLE_THREADING
	Thread raThread;
	Mutex raMutex;
	Condition raWorkCond;
	Condition raDoneCond;
	bool raRunning;
	bool raHasWork;
	bool raWorkDone;
	struct mLogger* raThreadLogger;
#endif
	int raJobType;
	int raJobFrames;
	uint16_t raJobK0[mCORE_NETPLAY_MAX_RUN_AHEAD];
	uint16_t raJobK1[mCORE_NETPLAY_MAX_RUN_AHEAD];
	bool raJobOk;
};

bool mCoreDualGBAInit(struct mCoreDualGBA* dual, struct mCore* core0, struct mCore* core1, int localPlayer, int64_t rtcEpoch);
bool mCoreDualGBAInitEx(struct mCoreDualGBA* dual, struct mCore* core0, struct mCore* core1, int localPlayer, int64_t rtcEpoch, bool allocSnapshotRing);
void mCoreDualGBADeinit(struct mCoreDualGBA* dual);
void mCoreDualGBASaveSnapshotTo(struct mCoreDualGBA* dual, uint32_t frame, struct mCoreDualGBASnapshot* snap);
bool mCoreDualGBARestoreSnapshotFrom(struct mCoreDualGBA* dual, const struct mCoreDualGBASnapshot* snap);
void mCoreDualGBASaveSnapshot(struct mCoreDualGBA* dual, uint32_t frame);
bool mCoreDualGBARestoreSnapshot(struct mCoreDualGBA* dual, uint32_t frame);
void mCoreDualGBAStepFrame(struct mCoreDualGBA* dual, uint16_t keys0, uint16_t keys1, bool suppressVisibleVideo, bool suppressVisibleAudio, struct mCoreSync* sync);
uint32_t mCoreDualGBAChecksum(struct mCoreDualGBA* dual);
uint32_t mCoreDualGBASnapshotChecksum(const struct mCoreDualGBASnapshot* snapshot);

void mCoreNetplayConfigInit(struct mCoreNetplayConfig* config);
bool mCoreNetplayInit(struct mCoreNetplayContext* ctx, const struct mCoreNetplayConfig* config);
bool mCoreNetplayHandshake(struct mCoreNetplayContext* ctx, struct mCore* localCore, struct mCore* remoteCore, const volatile bool* abortFlag);
bool mCoreNetplayAttachRunAhead(struct mCoreNetplayContext* ctx, struct mCore* raLocalCore, struct mCore* raRemoteCore, bool onThread);
bool mCoreNetplayStep(struct mCoreNetplayContext* ctx, struct mCoreSync* sync, const volatile bool* abortFlag);
void mCoreNetplayDeinit(struct mCoreNetplayContext* ctx);
void mCoreNetplaySetLocalKeys(struct mCoreNetplayContext* ctx, uint16_t keys);
void mCoreNetplayAddLocalKeys(struct mCoreNetplayContext* ctx, uint16_t keys);
void mCoreNetplayClearLocalKeys(struct mCoreNetplayContext* ctx, uint16_t keys);
uint16_t mCoreNetplayGetLocalKeys(struct mCoreNetplayContext* ctx);

CXX_GUARD_END

#endif
