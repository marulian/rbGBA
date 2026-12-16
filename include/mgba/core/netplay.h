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
#include <mgba/core/netplay-rendezvous.h>
#include <mgba-util/socket.h>
#include <mgba-util/threading.h>

struct mCore;
struct mCoreSync;

#define mCORE_NETPLAY_MAGIC 0x4D474E50u
#define mCORE_NETPLAY_VERSION 2u

#define mCORE_NETPLAY_MAX_PLAYERS 4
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
	int numPlayers;
	int requestedSlot;
	int hostPort;
	char joinHost[256];
	int joinPort;
	int inputDelay;
	int maxRollback;
	int runAheadFrames;
	int timeoutMs;

	// Optional NAT traversal via a rendezvous server (see netplay-rendezvous.h).
	// Host: set rendezvousHost to get a room code. Client: set roomCode to join by code.
	char rendezvousHost[256];
	int rendezvousPort;
	char roomCode[RBGBA_RV_CODE_LEN + 2];
};

struct mCoreMultiGBA;

struct mNetplayLockstepUser {
	struct mLockstepUser d;
	struct mCoreMultiGBA* owner;
	int slot;
	bool sleeping;
};

struct mNetplayRTCSource {
	struct mRTCSource d;
	struct mCoreMultiGBA* owner;
};

struct mCoreMultiGBASnapshot {
	uint32_t frame;
	int numPlayers;
	bool valid;
	bool sleeping[mCORE_NETPLAY_MAX_PLAYERS];
	int64_t rtcLastLatch[mCORE_NETPLAY_MAX_PLAYERS];
	int64_t rtcOffset[mCORE_NETPLAY_MAX_PLAYERS];
	int savedataType[mCORE_NETPLAY_MAX_PLAYERS];
	uint32_t savedataSize[mCORE_NETPLAY_MAX_PLAYERS];
	struct GBAudioSquareChannel psgCh1[mCORE_NETPLAY_MAX_PLAYERS];
	struct GBAudioSquareChannel psgCh2[mCORE_NETPLAY_MAX_PLAYERS];
	struct GBAudioWaveChannel psgCh3[mCORE_NETPLAY_MAX_PLAYERS];
	struct GBAudioNoiseChannel psgCh4[mCORE_NETPLAY_MAX_PLAYERS];
	uint16_t soundcntX[mCORE_NETPLAY_MAX_PLAYERS];
	bool psgPlaying[mCORE_NETPLAY_MAX_PLAYERS][4];
	bool psgEnable[mCORE_NETPLAY_MAX_PLAYERS];
	int psgFrame[mCORE_NETPLAY_MAX_PLAYERS];
	bool psgSkipFrame[mCORE_NETPLAY_MAX_PLAYERS];
	int32_t audioLastSample[mCORE_NETPLAY_MAX_PLAYERS];
	unsigned audioSampleIndex[mCORE_NETPLAY_MAX_PLAYERS];
	unsigned videoStallMask[mCORE_NETPLAY_MAX_PLAYERS];
	struct GBADMA dma[mCORE_NETPLAY_MAX_PLAYERS][4];
	int activeDMA[mCORE_NETPLAY_MAX_PLAYERS];
	int performingDMA[mCORE_NETPLAY_MAX_PLAYERS];
	bool cpuBlocked[mCORE_NETPLAY_MAX_PLAYERS];
	bool dmaEventScheduled[mCORE_NETPLAY_MAX_PLAYERS];
	int32_t dmaEventWhen[mCORE_NETPLAY_MAX_PLAYERS];
	enum GBASIOMode sioMode[mCORE_NETPLAY_MAX_PLAYERS];
	uint16_t sioSiocnt[mCORE_NETPLAY_MAX_PLAYERS];
	uint16_t sioRcnt[mCORE_NETPLAY_MAX_PLAYERS];
	bool sioCompleteScheduled[mCORE_NETPLAY_MAX_PLAYERS];
	bool sioCompleteBeforeLockstep[mCORE_NETPLAY_MAX_PLAYERS];
	int32_t sioCompleteWhen[mCORE_NETPLAY_MAX_PLAYERS];
	uint32_t cpuPrefetch[mCORE_NETPLAY_MAX_PLAYERS][2];
	uint32_t biosPrefetch[mCORE_NETPLAY_MAX_PLAYERS];
	uint8_t coreState[mCORE_NETPLAY_MAX_PLAYERS][mCORE_NETPLAY_GBA_STATE_SIZE];
	uint8_t lockstepState[mCORE_NETPLAY_MAX_PLAYERS][GBA_SIO_LOCKSTEP_STATE_SIZE];
	uint8_t savedata[mCORE_NETPLAY_MAX_PLAYERS][mCORE_NETPLAY_MAX_SAVE_SIZE];
};

#define mCoreDualGBASnapshot mCoreMultiGBASnapshot

struct mCoreMultiGBA {
	struct mCore* cores[mCORE_NETPLAY_MAX_PLAYERS];
	int numPlayers;
	int localPlayer;
	int64_t sessionRtcEpoch;
	uint32_t frame;

	struct GBASIOLockstepCoordinator coordinator;
	struct GBASIOLockstepDriver drivers[mCORE_NETPLAY_MAX_PLAYERS];
	struct mNetplayLockstepUser users[mCORE_NETPLAY_MAX_PLAYERS];
	struct mNetplayRTCSource rtcSources[mCORE_NETPLAY_MAX_PLAYERS];

	struct mCoreMultiGBASnapshot* snapshots;
	size_t snapshotSlabSize;
	uint8_t* checksumCoreBuf;
	uint8_t checksumLockBuf[GBA_SIO_LOCKSTEP_STATE_SIZE];
	bool initialized;
};

#define mCoreDualGBA mCoreMultiGBA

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

struct mCoreNetplayPeer {
	bool connected;
	struct Address addr;
	int port;
	uint32_t clientNonce;
	uint64_t lastRecvMs;
	uint32_t latestFrame;
	uint32_t ackFrame;
	uint16_t rollbackCount;
	struct mCoreNetplayChecksumSlot checksums[mCORE_NETPLAY_CHECKSUM_SLOTS];
};

enum mCoreNetplayRAJobType {
	mNETPLAY_RA_JOB_NONE = 0,
	mNETPLAY_RA_JOB_STEP_ONE = 1,
	mNETPLAY_RA_JOB_RESYNC = 2,
};

struct mCoreNetplayContext {
	struct mCoreMultiGBA multi;
	struct mCoreNetplayConfig config;

	Socket sock;
	uint32_t sessionId;
	uint32_t clientNonce;
	int numPlayers;
	int localPlayer;
	int64_t sessionRtcEpoch;
	uint32_t slotRomCrcs[mCORE_NETPLAY_MAX_PLAYERS];
	struct mCoreNetplayPeer peers[mCORE_NETPLAY_MAX_PLAYERS];

	bool socketOwned;
	bool lobbyDone;
	bool connected;
	bool disconnected;
	volatile int lobbyStage;
	volatile int lobbyConnectedCount;
	volatile uint8_t lobbyConnectedMask;
	char errorMessage[256];

	// NAT traversal state. roomCode is published to the UI once the host registers.
	bool rvActive;
	struct Address rvServerAddr;
	int rvServerPort;
	char roomCode[RBGBA_RV_CODE_LEN + 2];
	volatile bool roomCodeReady;
	uint64_t rvLastKeepaliveMs;
	struct {
		bool active;
		struct Address addr;
		int port;
		uint64_t untilMs;
		uint64_t lastSendMs;
	} rvPunch[8];

	struct mCoreNetplayInputSlot localInputs[mCORE_NETPLAY_INPUT_RING];
	struct mCoreNetplayRemoteSlot remoteInputs[mCORE_NETPLAY_MAX_PLAYERS][mCORE_NETPLAY_INPUT_RING];
	uint32_t confirmedRemoteFrame[mCORE_NETPLAY_MAX_PLAYERS];
	uint32_t verifiedFrame;
	uint32_t remoteLatestFrame[mCORE_NETPLAY_MAX_PLAYERS];
	bool haveRemotePacket[mCORE_NETPLAY_MAX_PLAYERS];
	uint16_t lastConfirmedRemoteKeys[mCORE_NETPLAY_MAX_PLAYERS];
	uint64_t lastPacketRecvMs;

	struct mCoreNetplayChecksumSlot localChecksums[mCORE_NETPLAY_CHECKSUM_SLOTS];
	struct mCoreNetplayChecksumSlot remoteChecksums[mCORE_NETPLAY_MAX_PLAYERS][mCORE_NETPLAY_CHECKSUM_SLOTS];
	uint32_t nextChecksumFrame;
	uint32_t verifiedInputHash[mCORE_NETPLAY_MAX_PLAYERS];
	uint32_t verifiedInputHashFrame;
	uint32_t checksumInputHash[mCORE_NETPLAY_CHECKSUM_SLOTS][mCORE_NETPLAY_MAX_PLAYERS];
	bool desyncDumped;

	uint64_t rollbackCount;
	uint64_t rollbackFramesTotal;
	uint64_t desyncCount;
	uint64_t packetsSent;
	uint64_t packetsRecv;
	uint64_t stallsCount;
	uint16_t remoteRollbackCount[mCORE_NETPLAY_MAX_PLAYERS];

	Mutex inputMutex;
	bool inputMutexInit;
	uint16_t liveLocalKeys;
	bool localSaveMasked;
	struct mCoreMultiGBASnapshot* runAheadBaseSnap;

	uint32_t lastSentSchedFrame;
	uint64_t lastInputSendMs;

	uint64_t paceBaseUs;
	uint64_t paceFrames;
	bool paceInitialized;

	struct mCoreMultiGBA raMulti;
	bool raInitialized;
	bool raSynced;
	bool raOnThread;
	uint16_t raPredKeys[mCORE_NETPLAY_MAX_RUN_AHEAD][mCORE_NETPLAY_MAX_PLAYERS];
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
	uint16_t raJobKeys[mCORE_NETPLAY_MAX_RUN_AHEAD][mCORE_NETPLAY_MAX_PLAYERS];
	bool raJobOk;
};

// Multi-GBA (2..4 players) lockstep simulation API
bool mCoreMultiGBAInit(struct mCoreMultiGBA* multi, struct mCore* const* cores, int numPlayers, int localPlayer, int64_t rtcEpoch);
bool mCoreMultiGBAInitEx(struct mCoreMultiGBA* multi, struct mCore* const* cores, int numPlayers, int localPlayer, int64_t rtcEpoch, bool allocSnapshotRing);
void mCoreMultiGBADeinit(struct mCoreMultiGBA* multi);
void mCoreMultiGBASaveSnapshotTo(struct mCoreMultiGBA* multi, uint32_t frame, struct mCoreMultiGBASnapshot* snap);
bool mCoreMultiGBARestoreSnapshotFrom(struct mCoreMultiGBA* multi, const struct mCoreMultiGBASnapshot* snap);
void mCoreMultiGBASaveSnapshot(struct mCoreMultiGBA* multi, uint32_t frame);
bool mCoreMultiGBARestoreSnapshot(struct mCoreMultiGBA* multi, uint32_t frame);
void mCoreMultiGBAStepFrame(struct mCoreMultiGBA* multi, const uint16_t keys[mCORE_NETPLAY_MAX_PLAYERS], bool suppressVisibleVideo, bool suppressVisibleAudio, struct mCoreSync* sync);
uint32_t mCoreMultiGBAChecksum(struct mCoreMultiGBA* multi);
uint32_t mCoreMultiGBASnapshotChecksum(const struct mCoreMultiGBASnapshot* snapshot);

// 2-Player convenience wrappers
bool mCoreDualGBAInit(struct mCoreMultiGBA* dual, struct mCore* core0, struct mCore* core1, int localPlayer, int64_t rtcEpoch);
bool mCoreDualGBAInitEx(struct mCoreMultiGBA* dual, struct mCore* core0, struct mCore* core1, int localPlayer, int64_t rtcEpoch, bool allocSnapshotRing);
void mCoreDualGBADeinit(struct mCoreMultiGBA* dual);
void mCoreDualGBASaveSnapshotTo(struct mCoreMultiGBA* dual, uint32_t frame, struct mCoreMultiGBASnapshot* snap);
bool mCoreDualGBARestoreSnapshotFrom(struct mCoreMultiGBA* dual, const struct mCoreMultiGBASnapshot* snap);
void mCoreDualGBASaveSnapshot(struct mCoreMultiGBA* dual, uint32_t frame);
bool mCoreDualGBARestoreSnapshot(struct mCoreMultiGBA* dual, uint32_t frame);
void mCoreDualGBAStepFrame(struct mCoreMultiGBA* dual, uint16_t keys0, uint16_t keys1, bool suppressVisibleVideo, bool suppressVisibleAudio, struct mCoreSync* sync);
uint32_t mCoreDualGBAChecksum(struct mCoreMultiGBA* dual);
uint32_t mCoreDualGBASnapshotChecksum(const struct mCoreMultiGBASnapshot* snapshot);

void mCoreNetplayConfigInit(struct mCoreNetplayConfig* config);
bool mCoreNetplayInit(struct mCoreNetplayContext* ctx, const struct mCoreNetplayConfig* config);
bool mCoreNetplayHandshakeLobby(struct mCoreNetplayContext* ctx, struct mCore* localCore, struct mCore* const* hostCores, const uint32_t* optionalSlotCrcs, const volatile bool* abortFlag);
bool mCoreNetplayHandshakeSync(struct mCoreNetplayContext* ctx, struct mCore* const* cores, const volatile bool* abortFlag);
bool mCoreNetplayHandshake(struct mCoreNetplayContext* ctx, struct mCore* localCore, struct mCore* remoteCore, const volatile bool* abortFlag);
bool mCoreNetplayAttachRunAheadMulti(struct mCoreNetplayContext* ctx, struct mCore* const* raCores, bool onThread);
bool mCoreNetplayAttachRunAhead(struct mCoreNetplayContext* ctx, struct mCore* raLocalCore, struct mCore* raRemoteCore, bool onThread);
bool mCoreNetplayStep(struct mCoreNetplayContext* ctx, struct mCoreSync* sync, const volatile bool* abortFlag);
void mCoreNetplayDeinit(struct mCoreNetplayContext* ctx);
void mCoreNetplaySetLocalKeys(struct mCoreNetplayContext* ctx, uint16_t keys);
void mCoreNetplayAddLocalKeys(struct mCoreNetplayContext* ctx, uint16_t keys);
void mCoreNetplayClearLocalKeys(struct mCoreNetplayContext* ctx, uint16_t keys);
bool mCoreNetplayGetRoomCode(struct mCoreNetplayContext* ctx, char* out, size_t outLen);
uint16_t mCoreNetplayGetLocalKeys(struct mCoreNetplayContext* ctx);

CXX_GUARD_END

#endif
