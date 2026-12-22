/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#ifndef M_CORE_NETPLAY_INTERNAL_H
#define M_CORE_NETPLAY_INTERNAL_H

#include <mgba/core/netplay.h>
#include <mgba/core/run-ahead.h>

#include <mgba/internal/gb/audio.h>
#include <mgba/internal/gba/dma.h>
#include <mgba/internal/gba/sio.h>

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

struct mCoreGBASlotSnapshot {
	bool sleeping;
	int64_t rtcLastLatch;
	int64_t rtcOffset;
	int savedataType;
	uint32_t savedataSize;
	struct GBAudioSquareChannel psgCh1;
	struct GBAudioSquareChannel psgCh2;
	struct GBAudioWaveChannel psgCh3;
	struct GBAudioNoiseChannel psgCh4;
	uint16_t soundcntX;
	bool psgPlaying[4];
	bool psgEnable;
	int psgFrame;
	bool psgSkipFrame;
	int32_t audioLastSample;
	unsigned audioSampleIndex;
	unsigned videoStallMask;
	struct GBADMA dma[4];
	int activeDMA;
	int performingDMA;
	bool cpuBlocked;
	bool dmaEventScheduled;
	int32_t dmaEventWhen;
	enum GBASIOMode sioMode;
	uint16_t sioSiocnt;
	uint16_t sioRcnt;
	bool sioCompleteScheduled;
	bool sioCompleteBeforeLockstep;
	int32_t sioCompleteWhen;
	uint32_t cpuPrefetch[2];
	uint32_t biosPrefetch;
	uint8_t coreState[mCORE_NETPLAY_GBA_STATE_SIZE];
	uint8_t lockstepState[GBA_SIO_LOCKSTEP_STATE_SIZE];
	uint8_t savedata[mCORE_NETPLAY_MAX_SAVE_SIZE];
};

struct mCoreMultiGBASnapshot {
	uint32_t frame;
	int numPlayers;
	bool valid;
	struct mCoreGBASlotSnapshot slots[mCORE_NETPLAY_MAX_PLAYERS];
};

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

struct mNetplayPacketHeader {
	uint8_t type;
	uint8_t senderSlot;
	uint8_t flags;
	uint32_t sessionId;
};

struct mNetplayHelloPacket {
	uint32_t platform;
	uint32_t localRomCrc;
	uint32_t biosCrc;
	uint32_t clientNonce;
	bool skipBios;
	uint8_t requestedSlot;
	bool hasSlotCrcs;
	uint32_t slotRomCrcs[mCORE_NETPLAY_MAX_PLAYERS];
};

struct mNetplayHelloAckPacket {
	uint8_t numPlayers;
	uint8_t assignedSlot;
	uint8_t inputDelay;
	uint8_t maxRollback;
	uint32_t clientNonce;
	int64_t rtcEpoch;
	uint32_t slotRomCrcs[mCORE_NETPLAY_MAX_PLAYERS];
};

struct mNetplaySaveChunkView {
	uint8_t ownerSlot;
	uint8_t hasRtc;
	uint8_t rtcControl;
	uint16_t chunkIdx;
	uint16_t totalChunks;
	uint32_t totalSize;
	int32_t saveType;
	uint16_t chunkLen;
	uint8_t rtcTime[7];
	int64_t rtcLastLatch;
	int64_t rtcOffset;
	const uint8_t* data;
};

struct mNetplayInputPacket {
	uint32_t startFrame;
	uint32_t ackFrame;
	uint32_t latestFrame;
	uint32_t checksumFrame;
	uint32_t checksumCrc;
	uint16_t rollbackCount;
	uint8_t count;
	uint16_t keys[mCORE_NETPLAY_REDUNDANCY];
};

struct mNetplayRelaySlot {
	uint32_t firstFrame;
	uint32_t latestFrame;
	uint32_t confirmedFrame;
	uint16_t rollbackCount;
	uint8_t count;
	uint16_t keys[mCORE_NETPLAY_REDUNDANCY];
};

struct mNetplayRelayPacket {
	uint8_t numPlayers;
	uint16_t hostRollbackCount;
	uint32_t hostFrame;
	uint32_t hostChecksumFrame;
	uint32_t hostChecksumCrc;
	struct mNetplayRelaySlot slots[mCORE_NETPLAY_MAX_PLAYERS];
};

// Shared runtime helpers (netplay.c)
uint64_t mNetplayNowMs(void);
uint64_t mNetplayNowUs(void);
void mNetplayYieldCpu(void);
bool mNetplayAddressEqual(const struct Address* a, const struct Address* b);
void mNetplayDrainPackets(struct mCoreNetplayContext* ctx);

// Multi-GBA & save state helpers (netplay-multi.c)
void mNetplayForceDeterministicCoreConfig(struct mCore* core, struct mNetplayRTCSource* rtcSource);
void mNetplayCaptureSavePayload(struct mCore* core, struct mNetplaySavePayload* out);
void mNetplayApplySavePayload(struct mCore* core, const struct mNetplaySavePayload* in);

// Wire protocol codec & packet senders (netplay-protocol.c)
void mNetplayWriteHeader(uint8_t* buf, uint8_t type, uint8_t senderSlot, uint8_t flags, uint32_t sessionId);
bool mNetplayReadHeader(const uint8_t* buf, size_t len, struct mNetplayPacketHeader* out);
const char* mNetplayRejectReasonStr(uint32_t reason);
void mNetplayGetLatestLocalChecksum(const struct mCoreNetplayContext* ctx, uint32_t* outFrame, uint32_t* outCrc);

size_t mNetplayEncodeHello(uint8_t* pkt, const struct mNetplayHelloPacket* in);
bool mNetplayDecodeHello(const uint8_t* buf, size_t len, struct mNetplayHelloPacket* out);

size_t mNetplayEncodeHelloAck(uint8_t* pkt, uint32_t sessionId, const struct mNetplayHelloAckPacket* in);
bool mNetplayDecodeHelloAck(const uint8_t* buf, size_t len, struct mNetplayHelloAckPacket* out);
void mNetplaySendHelloAck(struct mCoreNetplayContext* ctx, const struct Address* addr, int port, uint8_t assignedSlot, uint32_t clientNonce);

void mNetplaySendReject(struct mCoreNetplayContext* ctx, const struct Address* addr, int port, uint32_t reason, uint32_t clientNonce);
bool mNetplayDecodeReject(const uint8_t* buf, size_t len, uint32_t* outReason, uint32_t* outClientNonce);
void mNetplaySendLobbyWait(struct mCoreNetplayContext* ctx, int numPlayers, uint8_t joinedMask, int joinedCount);
bool mNetplayDecodeLobbyWait(const uint8_t* buf, size_t len, uint8_t* outNumPlayers, uint8_t* outConnectedMask, uint8_t* outConnectedCount);
void mNetplaySendLobbyReady(struct mCoreNetplayContext* ctx, const struct Address* addr, int port);

size_t mNetplayEncodeSaveChunk(uint8_t* pkt, uint8_t senderSlot, uint32_t sessionId, const struct mNetplaySaveChunkView* chunk);
bool mNetplayDecodeSaveChunk(const uint8_t* buf, size_t len, struct mNetplaySaveChunkView* out);
void mNetplaySendSaveChunk(struct mCoreNetplayContext* ctx, const struct Address* addr, int port, uint8_t ownerSlot, const struct mNetplaySavePayload* payload, uint16_t chunkIdx, uint16_t totalChunks);
void mNetplaySendSaveAck(struct mCoreNetplayContext* ctx, const struct Address* addr, int port, uint8_t ownerSlot, const uint8_t* recvBmp);
bool mNetplayDecodeSaveAck(const uint8_t* buf, size_t len, uint8_t* outOwnerSlot, uint8_t outBmp[16]);

void mNetplaySendStart(struct mCoreNetplayContext* ctx, const struct Address* addr, int port);
bool mNetplayDecodeStart(const uint8_t* buf, size_t len, int64_t* outRtcEpoch, uint8_t* outNumPlayers);
void mNetplaySendStartAck(struct mCoreNetplayContext* ctx);
void mNetplaySendBye(struct mCoreNetplayContext* ctx, const struct Address* addr, int port, uint8_t discSlot, uint8_t reason);
bool mNetplayDecodeBye(const uint8_t* buf, size_t len, uint8_t* outDiscSlot, uint8_t* outReason);
void mNetplayBroadcastBye(struct mCoreNetplayContext* ctx, int excludeSlot, uint8_t discSlot, uint8_t reason);

size_t mNetplayEncodeInput(uint8_t* pkt, uint8_t senderSlot, uint32_t sessionId, const struct mNetplayInputPacket* in);
bool mNetplayDecodeInput(const uint8_t* buf, size_t len, struct mNetplayInputPacket* out);
void mNetplaySendClientInput(struct mCoreNetplayContext* ctx, uint32_t schedFrame);

size_t mNetplayEncodeRelay(uint8_t* pkt, uint32_t sessionId, const struct mNetplayRelayPacket* in);
bool mNetplayDecodeRelay(const uint8_t* buf, size_t len, struct mNetplayRelayPacket* out);
void mNetplaySendHostRelay(struct mCoreNetplayContext* ctx, int excludeSlot, uint32_t hostSchedFrame);

// Shadow run-ahead (netplay-runahead.c)
void mNetplayRunAheadDeinit(struct mCoreNetplayContext* ctx);
bool mNetplayStepWithRunAhead(struct mCoreNetplayContext* ctx, uint32_t curFrame, uint16_t liveKeys, const uint16_t curKeys[mCORE_NETPLAY_MAX_PLAYERS], bool didRollback, struct mCoreSync* sync);

#endif
