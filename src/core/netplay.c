/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "netplay-internal.h"

#include <mgba/core/core.h>
#include <mgba/core/log.h>
#include <mgba/core/sync.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/savedata.h>
#include <mgba-util/crc32.h>
#include <mgba-util/memory.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <sched.h>
#include <time.h>
#endif

uint64_t mNetplayNowMs(void) {
	return mNetplayMonotonicMs();
}

uint64_t mNetplayNowUs(void) {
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

void mNetplayYieldCpu(void) {
#ifdef _WIN32
	SwitchToThread();
#else
	sched_yield();
#endif
}

bool mNetplayAddressEqual(const struct Address* a, const struct Address* b) {
	if (!a || !b || a->version != b->version) {
		return false;
	}
	if (a->version == IPV4) {
		return a->ipv4 == b->ipv4;
	}
	return memcmp(a->ipv6, b->ipv6, sizeof(a->ipv6)) == 0;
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
			goto fail;
		}
		ctx->rvServerPort = ctx->config.rendezvousPort > 0 ? ctx->config.rendezvousPort : RBGBA_RV_DEFAULT_PORT;
		ctx->rvActive = true;
	}

	if (ctx->config.role == mNETPLAY_ROLE_CLIENT) {
		if (!ctx->rvActive) {
			int err = SocketResolveHost(ctx->config.joinHost, &ctx->peers[0].addr);
			if (err != 0) {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Failed to resolve host '%s' (%d)", ctx->config.joinHost, err);
				goto fail;
			}
			ctx->peers[0].port = ctx->config.joinPort;
		}
		ctx->clientNonce = (uint32_t) (mNetplayNowMs() ^ ((uintptr_t) ctx >> 4) ^ 0x5A3C9617u);
		if (ctx->clientNonce == 0) {
			ctx->clientNonce = 1;
		}
	} else {
		ctx->numPlayers = ctx->config.numPlayers;
		ctx->localPlayer = 0;
		ctx->sessionId = (uint32_t) (mNetplayNowMs() ^ 0xA51234EFu);
		if (ctx->sessionId == 0) {
			ctx->sessionId = 1;
		}
	}

	if (ctx->config.runAheadFrames > 0) {
		ctx->runAheadBaseSnap = anonymousMemoryMap(sizeof(struct mCoreMultiGBASnapshot));
		if (!ctx->runAheadBaseSnap) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Out of memory allocating netplay run-ahead snapshot");
			goto fail;
		}
		memset(ctx->runAheadBaseSnap, 0, sizeof(*ctx->runAheadBaseSnap));
	}

	return true;

fail:
	if (ctx->runAheadBaseSnap) {
		mappedMemoryFree(ctx->runAheadBaseSnap, sizeof(struct mCoreMultiGBASnapshot));
		ctx->runAheadBaseSnap = NULL;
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
	return false;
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
			c[i] = crc32(0, snap->slots[i].coreState, mCORE_NETPLAY_GBA_STATE_SIZE);
		}
		if (snap->numPlayers == 2) {
			mLOG(STATUS, ERROR, "Netplay DESYNC detected at frame %u (peer=slot%d)! local=%08X remote=%08X (slot0=%08X slot1=%08X in=(%08X,%08X) rollbacks=%llu remoteRollbacks=%u stalls=%llu)",
			     frame, peerSlot, localCrc, remoteCrc, c[0], c[1], inH[0], inH[1],
			     (unsigned long long) ctx->rollbackCount, (unsigned) ctx->remoteRollbackCount[peerSlot],
			     (unsigned long long) ctx->stallsCount);
		} else {
			mLOG(STATUS, ERROR, "Netplay DESYNC detected at frame %u (peer=slot%d)! local=%08X remote=%08X (slot0=%08X slot1=%08X slot2=%08X slot3=%08X in=(%08X,%08X,%08X,%08X) rollbacks=%llu remoteRollbacks=%u stalls=%llu)",
			     frame, peerSlot, localCrc, remoteCrc, c[0], c[1], c[2], c[3], inH[0], inH[1], inH[2], inH[3],
			     (unsigned long long) ctx->rollbackCount, (unsigned) ctx->remoteRollbackCount[peerSlot],
			     (unsigned long long) ctx->stallsCount);
		}
		if (!ctx->desyncDumped) {
			ctx->desyncDumped = true;
			for (int i = 0; i < snap->numPlayers; ++i) {
				const struct mCoreGBASlotSnapshot* slot = &snap->slots[i];
				uint32_t cyc = 0;
				LOAD_32LE(cyc, 0x0C, slot->coreState);
				uint32_t hdr = crc32(0, slot->coreState + 0x00000, 0x00400);
				uint32_t io = crc32(0, slot->coreState + 0x00400, 0x00400);
				uint32_t vid = crc32(0, slot->coreState + 0x00800, 0x18800);
				uint32_t iw = crc32(0, slot->coreState + 0x19000, 0x08000);
				uint32_t ew = crc32(0, slot->coreState + 0x21000, 0x40000);
				uint32_t lock = crc32(0, slot->lockstepState, GBA_SIO_LOCKSTEP_STATE_SIZE);
				uint32_t sav = slot->savedataSize > 0 ? crc32(0, slot->savedata, slot->savedataSize) : 0;
				mLOG(STATUS, ERROR, "  DESYNC detail f=%u slot%d: cyc=%08X hdr=%08X io=%08X vid=%08X iw=%08X ew=%08X lock=%08X sav=%08X(%u)",
				     frame, i, cyc, hdr, io, vid, iw, ew, lock, sav, slot->savedataSize);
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

static bool _ingestSlotInputs(struct mCoreNetplayContext* ctx, int slot, uint32_t startFrame, uint8_t count, const uint16_t* keys) {
	bool advanced = false;
	for (uint8_t i = 0; i < count; ++i) {
		uint32_t kf = startFrame + i;
		if (ctx->confirmedRemoteFrame[slot] != UINT32_MAX && kf <= ctx->confirmedRemoteFrame[slot]) {
			continue;
		}
		if (kf > ctx->multi.frame + (uint32_t) ctx->config.maxRollback + 32) {
			continue;
		}
		struct mCoreNetplayRemoteSlot* rslot = &ctx->remoteInputs[slot][kf % mCORE_NETPLAY_INPUT_RING];
		if (!rslot->confirmed || rslot->frameTag != kf) {
			if (rslot->frameTag != kf) {
				rslot->usedValid = false;
				rslot->usedKeys = 0;
			}
			rslot->frameTag = kf;
			rslot->actualKeys = keys[i];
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

void mNetplayDrainPackets(struct mCoreNetplayContext* ctx) {
	uint8_t rx[NP_RELAY_MAX_PKT + 16];
	struct Address srcAddr;
	int srcPort = 0;
	ssize_t rxLen;
	uint64_t nowMs = mNetplayNowMs();

	while ((rxLen = SocketRecvFrom(ctx->sock, rx, sizeof(rx), &srcAddr, &srcPort)) > 0) {
		++ctx->packetsRecv;
		struct mNetplayPacketHeader hdr;
		if (!mNetplayReadHeader(rx, (size_t) rxLen, &hdr) || hdr.sessionId != ctx->sessionId) {
			continue;
		}
		if (hdr.type == NP_PKT_BYE) {
			uint8_t discSlot = hdr.senderSlot;
			uint8_t reason = 0;
			mNetplayDecodeBye(rx, (size_t) rxLen, &discSlot, &reason);
			ctx->disconnected = true;
			if (discSlot < ctx->numPlayers) {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Player %u (slot %u) %s",
				         (unsigned) (discSlot + 1), (unsigned) discSlot,
				         reason == 1 ? "timed out" : "disconnected");
			} else {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Remote peer disconnected");
			}
			if (ctx->config.role == mNETPLAY_ROLE_HOST) {
				mNetplayBroadcastBye(ctx, hdr.senderSlot, discSlot, reason);
			}
			break;
		}
		if (hdr.type == NP_PKT_START && ctx->config.role == mNETPLAY_ROLE_CLIENT) {
			ctx->lastPacketRecvMs = nowMs;
			ctx->peers[0].lastRecvMs = nowMs;
			mNetplaySendStartAck(ctx);
			continue;
		}

		if (ctx->config.role == mNETPLAY_ROLE_HOST) {
			struct mNetplayInputPacket inp;
			if (hdr.type != NP_PKT_INPUT || hdr.senderSlot < 1 || hdr.senderSlot >= ctx->numPlayers ||
			    !mNetplayDecodeInput(rx, (size_t) rxLen, &inp)) {
				continue;
			}
			ctx->peers[hdr.senderSlot].lastRecvMs = nowMs;
			ctx->haveRemotePacket[hdr.senderSlot] = true;
			ctx->remoteRollbackCount[hdr.senderSlot] = inp.rollbackCount;
			if (inp.latestFrame > ctx->remoteLatestFrame[hdr.senderSlot]) {
				ctx->remoteLatestFrame[hdr.senderSlot] = inp.latestFrame;
			}
			if (inp.ackFrame != UINT32_MAX &&
			    (ctx->peers[hdr.senderSlot].ackFrame == UINT32_MAX || inp.ackFrame > ctx->peers[hdr.senderSlot].ackFrame)) {
				ctx->peers[hdr.senderSlot].ackFrame = inp.ackFrame;
			}
			_recordRemoteChecksum(ctx, hdr.senderSlot, inp.checksumFrame, inp.checksumCrc);

			bool advanced = _ingestSlotInputs(ctx, hdr.senderSlot, inp.startFrame, inp.count, inp.keys);
			if (advanced && ctx->numPlayers > 2) {
				mNetplaySendHostRelay(ctx, hdr.senderSlot, ctx->lastSentSchedFrame);
			}
		} else {
			struct mNetplayRelayPacket relay;
			if (hdr.type != NP_PKT_RELAY_INPUT || !mNetplayDecodeRelay(rx, (size_t) rxLen, &relay) ||
			    relay.numPlayers != ctx->numPlayers) {
				continue;
			}
			ctx->lastPacketRecvMs = nowMs;
			ctx->peers[0].lastRecvMs = nowMs;
			ctx->haveRemotePacket[0] = true;
			ctx->remoteRollbackCount[0] = relay.hostRollbackCount;
			if (relay.hostFrame > ctx->remoteLatestFrame[0]) {
				ctx->remoteLatestFrame[0] = relay.hostFrame;
			}
			_recordRemoteChecksum(ctx, 0, relay.hostChecksumFrame, relay.hostChecksumCrc);

			for (int s = 0; s < relay.numPlayers; ++s) {
				const struct mNetplayRelaySlot* rs = &relay.slots[s];
				if (s == ctx->localPlayer) {
					if (rs->confirmedFrame != UINT32_MAX &&
					    (ctx->peers[0].ackFrame == UINT32_MAX || rs->confirmedFrame > ctx->peers[0].ackFrame)) {
						ctx->peers[0].ackFrame = rs->confirmedFrame;
					}
				} else {
					ctx->haveRemotePacket[s] = true;
					ctx->remoteRollbackCount[s] = rs->rollbackCount;
					if (rs->latestFrame > ctx->remoteLatestFrame[s]) {
						ctx->remoteLatestFrame[s] = rs->latestFrame;
					}
					_ingestSlotInputs(ctx, s, rs->firstFrame, rs->count, rs->keys);
				}
			}
		}
	}
}

static bool _checkPeerTimeouts(struct mCoreNetplayContext* ctx, uint64_t nowMs) {
	if (ctx->config.role == mNETPLAY_ROLE_HOST) {
		for (int s = 1; s < ctx->numPlayers; ++s) {
			if (nowMs - ctx->peers[s].lastRecvMs > 10000) {
				ctx->disconnected = true;
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Player %d (slot %d) timed out", s + 1, s);
				mLOG(STATUS, ERROR, "Netplay disconnected: %s", ctx->errorMessage);
				mNetplayBroadcastBye(ctx, s, (uint8_t) s, 1);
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

static void _assembleFrameKeys(struct mCoreNetplayContext* ctx, uint32_t frame, uint16_t lk, uint16_t outKeys[mCORE_NETPLAY_MAX_PLAYERS]) {
	for (int s = 0; s < ctx->numPlayers; ++s) {
		if (s == ctx->localPlayer) {
			outKeys[s] = lk;
		} else {
			outKeys[s] = _selectRemoteKeysForFrame(ctx, s, frame);
		}
	}
}

static bool _paceBeforeStep(struct mCoreNetplayContext* ctx, struct mCoreSync* sync, const volatile bool* abortFlag) {
	mNetplayDrainPackets(ctx);
	if (ctx->disconnected) {
		return false;
	}
	double targetFps = (sync->fpsTarget > 0.f)
	    ? (double) sync->fpsTarget
	    : ((double) GBA_ARM7TDMI_FREQUENCY / (double) VIDEO_TOTAL_LENGTH);
	double framePeriodUs = 1000000.0 / targetFps;
	uint64_t nowUs = mNetplayNowUs();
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
				uint64_t waitNowMs = mNetplayNowMs();
				if (waitNowMs - ctx->lastInputSendMs >= 16) {
					if (ctx->config.role == mNETPLAY_ROLE_HOST) {
						mNetplaySendHostRelay(ctx, -1, ctx->lastSentSchedFrame);
					} else {
						mNetplaySendClientInput(ctx, ctx->lastSentSchedFrame);
					}
					ctx->lastInputSendMs = waitNowMs;
				}
			}
			if (!_checkPeerTimeouts(ctx, mNetplayNowMs())) {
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
				mNetplayDrainPackets(ctx);
				return false;
			}
			mNetplayDrainPackets(ctx);
			if (ctx->disconnected) {
				return false;
			}
			mNetplayYieldCpu();
			nowUs = mNetplayNowUs();
		}
	} else if (nowUs > deadlineUs + 50000ULL) {
		ctx->paceBaseUs = nowUs;
		ctx->paceFrames = 0;
	}
	return true;
}

static bool _waitForRollbackWindow(struct mCoreNetplayContext* ctx, uint32_t curFrame, bool usePacer, const volatile bool* abortFlag) {
	int64_t minConf = _minConfirmedRemoteFrame(ctx);
	if ((int64_t) curFrame - minConf <= (int64_t) ctx->config.maxRollback) {
		return true;
	}
	++ctx->stallsCount;
	Socket reads[2] = { ctx->sock, INVALID_SOCKET };
	SocketPoll(1, reads, NULL, NULL, 2);
	mNetplayDrainPackets(ctx);
	if (ctx->disconnected || (abortFlag && *abortFlag)) {
		return false;
	}
	if (!_checkPeerTimeouts(ctx, mNetplayNowMs())) {
		return false;
	}
	minConf = _minConfirmedRemoteFrame(ctx);
	if ((int64_t) curFrame - minConf > (int64_t) ctx->config.maxRollback) {
		if (usePacer) {
			ctx->paceBaseUs = mNetplayNowUs();
			ctx->paceFrames = 0;
		}
		return false;
	}
	return true;
}

static bool _applyFrameAdvantagePacing(struct mCoreNetplayContext* ctx, uint32_t curFrame, bool usePacer) {
	int n = ctx->numPlayers;
	uint32_t minLatest = UINT32_MAX;
	for (int s = 0; s < n; ++s) {
		if (s == ctx->localPlayer) {
			continue;
		}
		if (!ctx->haveRemotePacket[s]) {
			return true;
		}
		if (ctx->remoteLatestFrame[s] < minLatest) {
			minLatest = ctx->remoteLatestFrame[s];
		}
	}
	int64_t advantage = (int64_t) curFrame - (int64_t) minLatest;
	if (advantage >= 2) {
		if (usePacer) {
			ctx->paceBaseUs += 2000ULL;
		} else {
			Socket reads[2] = { ctx->sock, INVALID_SOCKET };
			SocketPoll(1, reads, NULL, NULL, 2);
		}
		mNetplayDrainPackets(ctx);
		if (ctx->disconnected) {
			return false;
		}
	}
	return true;
}

static bool _scanAndPerformRollback(struct mCoreNetplayContext* ctx, uint32_t curFrame, bool* outDidRollback) {
	int n = ctx->numPlayers;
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

	*outDidRollback = (mispredictFrame != UINT32_MAX);
	if (!*outDidRollback) {
		return true;
	}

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
	mNetplayDrainPackets(ctx);
	return !ctx->disconnected;
}

static void _updateChecksums(struct mCoreNetplayContext* ctx, uint32_t curFrame) {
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
}

bool mCoreNetplayStep(struct mCoreNetplayContext* ctx, struct mCoreSync* sync, const volatile bool* abortFlag) {
	if (!ctx || !ctx->connected || ctx->disconnected || !ctx->multi.initialized) {
		return false;
	}

	bool usePacer = (sync != NULL && !sync->audioWait);
	if (usePacer && !_paceBeforeStep(ctx, sync, abortFlag)) {
		return false;
	}

	uint16_t liveKeys = mCoreNetplayGetLocalKeys(ctx);

	mNetplayDrainPackets(ctx);
	if (ctx->disconnected) {
		return false;
	}

	uint32_t curFrame = ctx->multi.frame;
	uint32_t schedFrame = curFrame + (uint32_t) ctx->config.inputDelay;
	struct mCoreNetplayInputSlot* lslot = &ctx->localInputs[schedFrame % mCORE_NETPLAY_INPUT_RING];
	if (!lslot->valid || lslot->frameTag != schedFrame) {
		lslot->frameTag = schedFrame;
		lslot->keys = liveKeys;
		lslot->valid = true;
	}
	uint64_t nowMs = mNetplayNowMs();
	if (schedFrame != ctx->lastSentSchedFrame || (nowMs - ctx->lastInputSendMs >= 16)) {
		if (ctx->config.role == mNETPLAY_ROLE_HOST) {
			mNetplaySendHostRelay(ctx, -1, schedFrame);
		} else {
			mNetplaySendClientInput(ctx, schedFrame);
		}
		ctx->lastSentSchedFrame = schedFrame;
		ctx->lastInputSendMs = nowMs;
	}

	if (!_waitForRollbackWindow(ctx, curFrame, usePacer, abortFlag)) {
		return false;
	}
	if (!_applyFrameAdvantagePacing(ctx, curFrame, usePacer)) {
		return false;
	}

	bool didRollback = false;
	if (!_scanAndPerformRollback(ctx, curFrame, &didRollback)) {
		return false;
	}

	const struct mCoreNetplayInputSlot* curLSlot = &ctx->localInputs[curFrame % mCORE_NETPLAY_INPUT_RING];
	uint16_t curLk = (curLSlot->valid && curLSlot->frameTag == curFrame) ? curLSlot->keys : liveKeys;
	uint16_t curKeys[mCORE_NETPLAY_MAX_PLAYERS] = {0};
	_assembleFrameKeys(ctx, curFrame, curLk, curKeys);

	mCoreMultiGBASaveSnapshot(&ctx->multi, curFrame);
	_updateChecksums(ctx, curFrame);

	if (ctx->config.runAheadFrames > 0 && ctx->runAheadBaseSnap) {
		if (!mNetplayStepWithRunAhead(ctx, curFrame, liveKeys, curKeys, didRollback, sync)) {
			return false;
		}
	} else {
		mCoreMultiGBAStepFrame(&ctx->multi, curKeys, false, false, sync);
	}
	if (usePacer) {
		++ctx->paceFrames;
	}
	return true;
}

void mCoreNetplayDeinit(struct mCoreNetplayContext* ctx) {
	if (!ctx) {
		return;
	}
	mNetplayRunAheadDeinit(ctx);
	if (ctx->runAheadBaseSnap) {
		mappedMemoryFree(ctx->runAheadBaseSnap, sizeof(struct mCoreMultiGBASnapshot));
		ctx->runAheadBaseSnap = NULL;
	}
	if (ctx->rvActive && ctx->config.role == mNETPLAY_ROLE_HOST && !SOCKET_FAILED(ctx->sock)) {
		char closeCode[RBGBA_RV_CODE_LEN + 2] = {0};
		bool hadCode = false;
		if (ctx->inputMutexInit) {
			MutexLock(&ctx->inputMutex);
		}
		if (ctx->roomCodeReady) {
			memcpy(closeCode, ctx->roomCode, sizeof(closeCode));
			ctx->roomCodeReady = false;
			hadCode = true;
		}
		if (ctx->inputMutexInit) {
			MutexUnlock(&ctx->inputMutex);
		}
		if (hadCode) {
			mRendezvousHostClose(ctx->sock, &ctx->rvServerAddr, ctx->rvServerPort, closeCode);
		}
	}
	if (ctx->connected && !ctx->disconnected && !SOCKET_FAILED(ctx->sock)) {
		if (ctx->config.role == mNETPLAY_ROLE_HOST) {
			mNetplayBroadcastBye(ctx, -1, 0, 0);
		} else if (ctx->peers[0].connected) {
			mNetplaySendBye(ctx, &ctx->peers[0].addr, ctx->peers[0].port, (uint8_t) ctx->localPlayer, 0);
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
