/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "netplay-internal.h"

#include <mgba/core/core.h>
#include <mgba/core/log.h>
#include <mgba/internal/gba/gba.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

static void _rvAddPunch(struct mCoreNetplayContext* ctx, const struct Address* addr, int port) {
	uint64_t now = mNetplayNowMs();
	int freeSlot = -1;
	for (size_t i = 0; i < sizeof(ctx->rvPunch) / sizeof(ctx->rvPunch[0]); ++i) {
		if (ctx->rvPunch[i].active) {
			if (mNetplayAddressEqual(&ctx->rvPunch[i].addr, addr) && ctx->rvPunch[i].port == port) {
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

static bool _handshakeLobbyHost(
	struct mCoreNetplayContext* ctx,
	struct mCore* const* hostCores,
	uint32_t myBiosCrc,
	bool mySkipBios,
	uint64_t deadlineMs,
	const volatile bool* abortFlag) {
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
		ctx->rvLastKeepaliveMs = mNetplayNowMs();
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
		uint64_t now = mNetplayNowMs();
		if (now >= deadlineMs) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out waiting for %d player(s) on UDP port %d", (n - 1) - joinedCount, ctx->config.hostPort);
			return false;
		}

		if (ctx->rvActive) {
			_rvHostTick(ctx, n, now);
		}

		if (joinedCount > 0 && now - lastWaitBroadcastMs >= 250) {
			lastWaitBroadcastMs = now;
			mNetplaySendLobbyWait(ctx, n, joinedMask, joinedCount);
		}

		Socket reads[2] = { ctx->sock, INVALID_SOCKET };
		SocketPoll(1, reads, NULL, NULL, 20);

		uint8_t rx[256];
		struct Address srcAddr;
		int srcPort = 0;
		ssize_t rxLen;
		while ((rxLen = SocketRecvFrom(ctx->sock, rx, sizeof(rx), &srcAddr, &srcPort)) > 0) {
			++ctx->packetsRecv;
			if (ctx->rvActive && srcPort == ctx->rvServerPort && mNetplayAddressEqual(&srcAddr, &ctx->rvServerAddr)) {
				struct Address punchAddr;
				int punchPort = 0;
				if (mRendezvousParsePunch(rx, (size_t) rxLen, &punchAddr, &punchPort)) {
					_rvAddPunch(ctx, &punchAddr, punchPort);
				}
				continue;
			}
			struct mNetplayPacketHeader hdr;
			struct mNetplayHelloPacket hello;
			if (!mNetplayReadHeader(rx, (size_t) rxLen, &hdr) || hdr.type != NP_PKT_HELLO ||
			    !mNetplayDecodeHello(rx, (size_t) rxLen, &hello)) {
				continue;
			}

			int existingSlot = -1;
			for (int s = 1; s < n; ++s) {
				if (ctx->peers[s].connected && ctx->peers[s].clientNonce == hello.clientNonce &&
				    mNetplayAddressEqual(&ctx->peers[s].addr, &srcAddr) && ctx->peers[s].port == srcPort) {
					existingSlot = s;
					break;
				}
			}
			if (existingSlot >= 1) {
				mNetplaySendHelloAck(ctx, &srcAddr, srcPort, (uint8_t) existingSlot, hello.clientNonce);
				continue;
			}

			uint32_t rejectReason = 0;
			int assignedSlot = -1;
			if (hello.platform != mPLATFORM_GBA) {
				rejectReason = NP_REJECT_PLATFORM;
			} else if (hello.biosCrc != myBiosCrc) {
				rejectReason = NP_REJECT_BIOS;
			} else if (hello.skipBios != mySkipBios) {
				rejectReason = NP_REJECT_SKIP_BIOS;
			} else if (hello.hasSlotCrcs) {
				for (int i = 0; i < n; ++i) {
					if (hello.slotRomCrcs[i] != ctx->slotRomCrcs[i]) {
						rejectReason = NP_REJECT_SLOT_ROM;
						break;
					}
				}
			}

			if (rejectReason == 0) {
				if (hello.requestedSlot >= 1 && hello.requestedSlot < (uint8_t) n) {
					if (ctx->peers[hello.requestedSlot].connected) {
						rejectReason = NP_REJECT_SLOT_TAKEN;
					} else if (hello.localRomCrc != ctx->slotRomCrcs[hello.requestedSlot]) {
						rejectReason = NP_REJECT_SLOT_ROM;
					} else {
						assignedSlot = (int) hello.requestedSlot;
					}
				} else {
					bool anyOpen = false;
					for (int s = 1; s < n; ++s) {
						if (!ctx->peers[s].connected) {
							anyOpen = true;
							if (hello.localRomCrc == ctx->slotRomCrcs[s]) {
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
				mNetplaySendReject(ctx, &srcAddr, srcPort, rejectReason, hello.clientNonce);
				if (rejectReason == NP_REJECT_SESSION_FULL || rejectReason == NP_REJECT_SLOT_TAKEN) {
					continue;
				}
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "%s", mNetplayRejectReasonStr(rejectReason));
				return false;
			}

			ctx->peers[assignedSlot].connected = true;
			ctx->peers[assignedSlot].addr = srcAddr;
			ctx->peers[assignedSlot].port = srcPort;
			ctx->peers[assignedSlot].clientNonce = hello.clientNonce;
			ctx->peers[assignedSlot].lastRecvMs = mNetplayNowMs();
			joinedMask |= (uint8_t) (1u << assignedSlot);
			++joinedCount;
			ctx->lobbyConnectedMask = joinedMask;
			ctx->lobbyConnectedCount = joinedCount + 1;

			mNetplaySendHelloAck(ctx, &srcAddr, srcPort, (uint8_t) assignedSlot, hello.clientNonce);
			if (n > 2) {
				mLOG(STATUS, INFO, "Lobby: %d/%d players connected (slot %d joined)...", joinedCount + 1, n, assignedSlot);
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
}

static bool _handshakeLobbyClient(
	struct mCoreNetplayContext* ctx,
	uint32_t myLocalRomCrc,
	uint32_t myBiosCrc,
	bool mySkipBios,
	const uint32_t* optionalSlotCrcs,
	uint64_t deadlineMs,
	const volatile bool* abortFlag) {
	if (ctx->rvActive) {
		uint64_t nowLookup = mNetplayNowMs();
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
	uint64_t lastRepunchMs = mNetplayNowMs();
	ctx->lobbyStage = 1;
	ctx->lobbyConnectedCount = 1;
	ctx->lobbyConnectedMask = 0x01;

	while (true) {
		if (abortFlag && *abortFlag) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Client connection aborted");
			return false;
		}
		uint64_t now = mNetplayNowMs();
		if (now >= deadlineMs) {
			if (ctx->rvActive) {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage),
				         "Timed out reaching the host for room %s (the host may have left, or a network is blocking direct peer-to-peer connections)",
				         ctx->config.roomCode);
			} else {
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out connecting to %s:%d",
				         ctx->config.joinHost, ctx->config.joinPort);
			}
			return false;
		}
		if (ctx->rvActive && now - lastRepunchMs >= 1500) {
			lastRepunchMs = now;
			mRendezvousClientRepunch(ctx->sock, &ctx->rvServerAddr, ctx->rvServerPort, ctx->config.roomCode);
		}
		if (now - lastHelloMs >= 50) {
			lastHelloMs = now;
			struct mNetplayHelloPacket hello;
			memset(&hello, 0, sizeof(hello));
			hello.platform = mPLATFORM_GBA;
			hello.localRomCrc = myLocalRomCrc;
			hello.biosCrc = myBiosCrc;
			hello.clientNonce = ctx->clientNonce;
			hello.skipBios = mySkipBios;
			hello.requestedSlot = (ctx->config.requestedSlot >= 1 && ctx->config.requestedSlot < mCORE_NETPLAY_MAX_PLAYERS)
			    ? (uint8_t) ctx->config.requestedSlot : 0xFF;
			if (optionalSlotCrcs) {
				hello.hasSlotCrcs = true;
				memcpy(hello.slotRomCrcs, optionalSlotCrcs, sizeof(hello.slotRomCrcs));
			}
			uint8_t pkt[NP_HELLO_SIZE];
			mNetplayEncodeHello(pkt, &hello);
			SocketSendTo(ctx->sock, pkt, sizeof(pkt), &ctx->peers[0].addr, ctx->peers[0].port);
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
			struct mNetplayPacketHeader hdr;
			if (!mNetplayReadHeader(rx, (size_t) rxLen, &hdr)) {
				continue;
			}
			uint32_t reason = 0;
			uint32_t nonce = 0;
			if (hdr.type == NP_PKT_REJECT && mNetplayDecodeReject(rx, (size_t) rxLen, &reason, &nonce)) {
				if (nonce != ctx->clientNonce) {
					continue;
				}
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "%s", mNetplayRejectReasonStr(reason));
				return false;
			}
			struct mNetplayHelloAckPacket ack;
			if (hdr.type == NP_PKT_HELLO_ACK && mNetplayDecodeHelloAck(rx, (size_t) rxLen, &ack)) {
				if (ack.clientNonce != ctx->clientNonce) {
					continue;
				}
				int np = (int) ack.numPlayers;
				int assigned = (int) ack.assignedSlot;
				if (np < 2 || np > mCORE_NETPLAY_MAX_PLAYERS || assigned < 1 || assigned >= np) {
					continue;
				}
				int hostDelay = (int) ack.inputDelay;
				int hostMaxRb = (int) ack.maxRollback;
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
				ctx->sessionId = hdr.sessionId;
				ctx->numPlayers = np;
				ctx->localPlayer = assigned;
				ctx->config.inputDelay = hostDelay;
				ctx->config.maxRollback = hostMaxRb;
				ctx->sessionRtcEpoch = ack.rtcEpoch;
				for (int i = 0; i < np; ++i) {
					ctx->slotRomCrcs[i] = ack.slotRomCrcs[i];
				}
				ctx->peers[0].connected = true;
				ctx->peers[0].lastRecvMs = mNetplayNowMs();
				ctx->lobbyConnectedMask = (uint8_t) (0x01u | (1u << assigned));
				ctx->lobbyConnectedCount = 2;
				ctx->lobbyDone = true;
				return true;
			}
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
	uint64_t deadlineMs = mNetplayNowMs() + (uint64_t) ctx->config.timeoutMs;

	if (ctx->config.role == mNETPLAY_ROLE_HOST) {
		return _handshakeLobbyHost(ctx, hostCores, myBiosCrc, mySkipBios, deadlineMs, abortFlag);
	}
	return _handshakeLobbyClient(ctx, myLocalRomCrc, myBiosCrc, mySkipBios, optionalSlotCrcs, deadlineMs, abortFlag);
}

static void _ingestSaveChunk(
	struct mCoreNetplayContext* ctx,
	struct mNetplaySavePayload* payloads,
	bool haveMeta[mCORE_NETPLAY_MAX_PLAYERS],
	uint16_t totalChunks[mCORE_NETPLAY_MAX_PLAYERS],
	uint8_t bmp[mCORE_NETPLAY_MAX_PLAYERS][16],
	bool done[mCORE_NETPLAY_MAX_PLAYERS],
	const uint8_t* rx,
	size_t rxLen,
	uint8_t expectedOwner,
	bool requireExactOwner,
	const struct Address* ackAddr,
	int ackPort) {
	struct mNetplaySaveChunkView view;
	if (!mNetplayDecodeSaveChunk(rx, rxLen, &view)) {
		return;
	}
	uint8_t owner = view.ownerSlot;
	if (requireExactOwner) {
		if (owner != expectedOwner) {
			return;
		}
	} else if (owner >= ctx->numPlayers || owner == (uint8_t) ctx->localPlayer) {
		return;
	}

	if (!haveMeta[owner]) {
		totalChunks[owner] = view.totalChunks;
		payloads[owner].totalSize = view.totalSize;
		payloads[owner].saveType = view.saveType;
		payloads[owner].hasRtc = view.hasRtc;
		payloads[owner].rtcControl = view.rtcControl;
		memcpy(payloads[owner].rtcTime, view.rtcTime, 7);
		payloads[owner].rtcLastLatch = view.rtcLastLatch;
		payloads[owner].rtcOffset = view.rtcOffset;
		haveMeta[owner] = true;
	} else if (view.totalChunks != totalChunks[owner] || view.totalSize != payloads[owner].totalSize) {
		return;
	}
	uint32_t offset = (uint32_t) view.chunkIdx * mCORE_NETPLAY_SAVE_CHUNK;
	if (view.chunkLen > 0 && view.data) {
		memcpy(&payloads[owner].data[offset], view.data, view.chunkLen);
	}
	_bitmapSet(bmp[owner], view.chunkIdx);
	if (ackAddr) {
		mNetplaySendSaveAck(ctx, ackAddr, ackPort, owner, bmp[owner]);
	} else {
		mNetplaySendSaveAck(ctx, &ctx->peers[owner].addr, ctx->peers[owner].port, owner, bmp[owner]);
	}
	if (_bitmapAllSet(bmp[owner], totalChunks[owner])) {
		done[owner] = true;
	}
}

static void _sendSaveChunkBurst(
	struct mCoreNetplayContext* ctx,
	const struct Address* addr,
	int port,
	uint8_t ownerSlot,
	const struct mNetplaySavePayload* payload,
	uint16_t totalChunks,
	const uint8_t* ackBmp) {
	int sentThisBurst = 0;
	for (uint16_t c = 0; c < totalChunks && sentThisBurst < 8; ++c) {
		if (_bitmapGet(ackBmp, c)) {
			continue;
		}
		mNetplaySendSaveChunk(ctx, addr, port, ownerSlot, payload, c, totalChunks);
		++sentThisBurst;
	}
}

static bool _handshakeSyncHostGather(
	struct mCoreNetplayContext* ctx,
	struct mNetplaySavePayload* payloads,
	uint8_t gatherBmp[mCORE_NETPLAY_MAX_PLAYERS][16],
	uint64_t deadlineMs,
	const volatile bool* abortFlag) {
	int n = ctx->numPlayers;
	bool gathered[mCORE_NETPLAY_MAX_PLAYERS] = {false};
	bool gatherHaveMeta[mCORE_NETPLAY_MAX_PLAYERS] = {false};
	uint16_t gatherTotal[mCORE_NETPLAY_MAX_PLAYERS] = {0};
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
			return true;
		}
		if (abortFlag && *abortFlag) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Netplay handshake aborted");
			return false;
		}
		uint64_t now = mNetplayNowMs();
		if (now >= deadlineMs) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out gathering client savedata");
			return false;
		}
		if (now - lastReadyMs >= 40) {
			lastReadyMs = now;
			for (int s = 1; s < n; ++s) {
				if (!gatherHaveMeta[s]) {
					mNetplaySendLobbyReady(ctx, &ctx->peers[s].addr, ctx->peers[s].port);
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
			struct mNetplayPacketHeader hdr;
			if (!mNetplayReadHeader(rx, (size_t) rxLen, &hdr)) {
				continue;
			}
			struct mNetplayHelloPacket hello;
			if (hdr.type == NP_PKT_HELLO && mNetplayDecodeHello(rx, (size_t) rxLen, &hello)) {
				for (int s = 1; s < n; ++s) {
					if (ctx->peers[s].clientNonce == hello.clientNonce) {
						mNetplaySendHelloAck(ctx, &srcAddr, srcPort, (uint8_t) s, hello.clientNonce);
						break;
					}
				}
				continue;
			}
			if (hdr.sessionId != ctx->sessionId || hdr.senderSlot < 1 || hdr.senderSlot >= n) {
				continue;
			}
			if (hdr.type == NP_PKT_BYE) {
				mNetplayBroadcastBye(ctx, hdr.senderSlot, hdr.senderSlot, 0);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Player %u (slot %u) disconnected",
				         (unsigned) (hdr.senderSlot + 1), (unsigned) hdr.senderSlot);
				return false;
			}
			if (hdr.type == NP_PKT_SAVE_CHUNK) {
				_ingestSaveChunk(ctx, payloads, gatherHaveMeta, gatherTotal, gatherBmp, gathered,
				                 rx, (size_t) rxLen, hdr.senderSlot, true, NULL, 0);
			}
		}
	}
}

static bool _handshakeSyncHostBroadcast(
	struct mCoreNetplayContext* ctx,
	const struct mNetplaySavePayload* payloads,
	const uint8_t gatherBmp[mCORE_NETPLAY_MAX_PLAYERS][16],
	uint64_t deadlineMs,
	const volatile bool* abortFlag) {
	int n = ctx->numPlayers;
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
			return true;
		}
		if (abortFlag && *abortFlag) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Netplay handshake aborted");
			return false;
		}
		uint64_t now = mNetplayNowMs();
		if (now >= deadlineMs) {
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
					_sendSaveChunkBurst(ctx, &ctx->peers[s].addr, ctx->peers[s].port, (uint8_t) k,
					                    &payloads[k], payloadChunks[k], bcastAck[s][k]);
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
			struct mNetplayPacketHeader hdr;
			if (!mNetplayReadHeader(rx, (size_t) rxLen, &hdr) || hdr.sessionId != ctx->sessionId) {
				continue;
			}
			if (hdr.senderSlot < 1 || hdr.senderSlot >= n) {
				continue;
			}
			if (hdr.type == NP_PKT_BYE) {
				mNetplayBroadcastBye(ctx, hdr.senderSlot, hdr.senderSlot, 0);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Player %u (slot %u) disconnected",
				         (unsigned) (hdr.senderSlot + 1), (unsigned) hdr.senderSlot);
				return false;
			}
			struct mNetplaySaveChunkView lateChunk;
			uint8_t ackOwner = 0;
			uint8_t ackBmp[16];
			if (hdr.type == NP_PKT_SAVE_CHUNK && mNetplayDecodeSaveChunk(rx, (size_t) rxLen, &lateChunk) && lateChunk.ownerSlot == hdr.senderSlot) {
				mNetplaySendSaveAck(ctx, &ctx->peers[hdr.senderSlot].addr, ctx->peers[hdr.senderSlot].port, hdr.senderSlot, gatherBmp[hdr.senderSlot]);
			} else if (hdr.type == NP_PKT_SAVE_ACK && mNetplayDecodeSaveAck(rx, (size_t) rxLen, &ackOwner, ackBmp)) {
				if (ackOwner < n && ackOwner != hdr.senderSlot) {
					for (int i = 0; i < 16; ++i) {
						bcastAck[hdr.senderSlot][ackOwner][i] |= ackBmp[i];
					}
					if (_bitmapAllSet(bcastAck[hdr.senderSlot][ackOwner], payloadChunks[ackOwner])) {
						bcastDone[hdr.senderSlot][ackOwner] = true;
					}
				}
			}
		}
	}
}

static bool _handshakeSyncHostStart(
	struct mCoreNetplayContext* ctx,
	const uint8_t gatherBmp[mCORE_NETPLAY_MAX_PLAYERS][16],
	uint64_t deadlineMs,
	const volatile bool* abortFlag) {
	int n = ctx->numPlayers;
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
			return true;
		}
		if (abortFlag && *abortFlag) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Start barrier aborted");
			return false;
		}
		uint64_t now = mNetplayNowMs();
		if (now >= deadlineMs) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out at start barrier");
			return false;
		}
		if (now - lastStartMs >= 25) {
			lastStartMs = now;
			for (int s = 1; s < n; ++s) {
				if (!startAcked[s]) {
					mNetplaySendStart(ctx, &ctx->peers[s].addr, ctx->peers[s].port);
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
			struct mNetplayPacketHeader hdr;
			if (!mNetplayReadHeader(rx, (size_t) rxLen, &hdr) || hdr.sessionId != ctx->sessionId) {
				continue;
			}
			if (hdr.senderSlot < 1 || hdr.senderSlot >= n) {
				continue;
			}
			if (hdr.type == NP_PKT_BYE) {
				mNetplayBroadcastBye(ctx, hdr.senderSlot, hdr.senderSlot, 0);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Player %u (slot %u) disconnected",
				         (unsigned) (hdr.senderSlot + 1), (unsigned) hdr.senderSlot);
				return false;
			}
			struct mNetplaySaveChunkView lateChunk;
			if (hdr.type == NP_PKT_SAVE_CHUNK && mNetplayDecodeSaveChunk(rx, (size_t) rxLen, &lateChunk) && lateChunk.ownerSlot == hdr.senderSlot) {
				mNetplaySendSaveAck(ctx, &ctx->peers[hdr.senderSlot].addr, ctx->peers[hdr.senderSlot].port, hdr.senderSlot, gatherBmp[hdr.senderSlot]);
			} else if (hdr.type == NP_PKT_START_ACK || hdr.type == NP_PKT_INPUT) {
				startAcked[hdr.senderSlot] = true;
			}
		}
	}
}

static bool _handshakeSyncClient(
	struct mCoreNetplayContext* ctx,
	struct mNetplaySavePayload* payloads,
	uint64_t deadlineMs,
	uint64_t absMaxMs,
	const volatile bool* abortFlag) {
	int n = ctx->numPlayers;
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

	while (true) {
		if (abortFlag && *abortFlag) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Netplay handshake aborted");
			return false;
		}
		uint64_t now = mNetplayNowMs();
		if (now >= deadlineMs) {
			snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Timed out syncing savedata / waiting for Host START");
			return false;
		}
		if (lobbyReady && !sendDone && now - lastBurstMs >= 20) {
			lastBurstMs = now;
			_sendSaveChunkBurst(ctx, &ctx->peers[0].addr, ctx->peers[0].port, (uint8_t) ctx->localPlayer,
			                    &payloads[ctx->localPlayer], myTotalChunks, sendAckBmp);
		}

		Socket reads[2] = { ctx->sock, INVALID_SOCKET };
		SocketPoll(1, reads, NULL, NULL, 10);

		uint8_t rx[NP_SAVE_CHUNK_MAX_PKT];
		struct Address srcAddr;
		int srcPort = 0;
		ssize_t rxLen;
		while ((rxLen = SocketRecvFrom(ctx->sock, rx, sizeof(rx), &srcAddr, &srcPort)) > 0) {
			++ctx->packetsRecv;
			struct mNetplayPacketHeader hdr;
			if (!mNetplayReadHeader(rx, (size_t) rxLen, &hdr) || hdr.sessionId != ctx->sessionId) {
				continue;
			}
			if (hdr.type == NP_PKT_BYE) {
				uint8_t discSlot = 0;
				mNetplayDecodeBye(rx, (size_t) rxLen, &discSlot, NULL);
				snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Player %u (slot %u) disconnected",
				         (unsigned) (discSlot + 1), (unsigned) discSlot);
				return false;
			}
			if (hdr.type == NP_PKT_LOBBY_WAIT) {
				uint64_t newDeadline = mNetplayNowMs() + (uint64_t) ctx->config.timeoutMs;
				deadlineMs = newDeadline < absMaxMs ? newDeadline : absMaxMs;
				uint8_t connMask = 0;
				uint8_t connCount = 0;
				if (mNetplayDecodeLobbyWait(rx, (size_t) rxLen, NULL, &connMask, &connCount)) {
					ctx->lobbyConnectedMask = connMask;
					ctx->lobbyConnectedCount = connCount;
				}
				continue;
			}
			if (hdr.type == NP_PKT_LOBBY_READY) {
				lobbyReady = true;
				ctx->lobbyStage = 2;
				ctx->lobbyConnectedCount = n;
				ctx->lobbyConnectedMask = (uint8_t) ((1u << n) - 1u);
				continue;
			}
			uint8_t ackOwner = 0;
			uint8_t ackBmp[16];
			if (hdr.type == NP_PKT_SAVE_ACK && mNetplayDecodeSaveAck(rx, (size_t) rxLen, &ackOwner, ackBmp)) {
				lobbyReady = true;
				ctx->lobbyStage = 2;
				ctx->lobbyConnectedCount = n;
				ctx->lobbyConnectedMask = (uint8_t) ((1u << n) - 1u);
				if (ackOwner == (uint8_t) ctx->localPlayer) {
					for (int i = 0; i < 16; ++i) {
						sendAckBmp[i] |= ackBmp[i];
					}
					if (_bitmapAllSet(sendAckBmp, myTotalChunks)) {
						sendDone = true;
					}
				}
				continue;
			}
			if (hdr.type == NP_PKT_SAVE_CHUNK) {
				lobbyReady = true;
				ctx->lobbyStage = 2;
				ctx->lobbyConnectedCount = n;
				ctx->lobbyConnectedMask = (uint8_t) ((1u << n) - 1u);
				_ingestSaveChunk(ctx, payloads, recvHaveMeta, recvTotal, recvBmp, recvDone,
				                 rx, (size_t) rxLen, 0, false, &ctx->peers[0].addr, ctx->peers[0].port);
				continue;
			}
			if (hdr.type == NP_PKT_START || hdr.type == NP_PKT_RELAY_INPUT) {
				bool allRecv = sendDone;
				for (int k = 0; k < n && allRecv; ++k) {
					if (!recvDone[k]) {
						allRecv = false;
					}
				}
				if (!allRecv) {
					continue;
				}
				if (hdr.type == NP_PKT_START) {
					int64_t rtcEpoch = 0;
					if (mNetplayDecodeStart(rx, (size_t) rxLen, &rtcEpoch, NULL)) {
						ctx->sessionRtcEpoch = rtcEpoch;
					}
				}
				mNetplaySendStartAck(ctx);
				return true;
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
	mNetplayCaptureSavePayload(cores[ctx->localPlayer], &payloads[ctx->localPlayer]);

	uint64_t startMs = mNetplayNowMs();
	uint64_t deadlineMs = startMs + (uint64_t) ctx->config.timeoutMs;
	uint64_t absMaxMs = startMs + 180000ULL;
	if (deadlineMs > absMaxMs) {
		deadlineMs = absMaxMs;
	}

	bool syncOk = false;
	if (ctx->config.role == mNETPLAY_ROLE_HOST) {
		ctx->lobbyStage = 2;
		ctx->lobbyConnectedCount = n;
		ctx->lobbyConnectedMask = (uint8_t) ((1u << n) - 1u);
		uint8_t gatherBmp[mCORE_NETPLAY_MAX_PLAYERS][16] = {{0}};
		syncOk = _handshakeSyncHostGather(ctx, payloads, gatherBmp, deadlineMs, abortFlag) &&
		         _handshakeSyncHostBroadcast(ctx, payloads, gatherBmp, deadlineMs, abortFlag) &&
		         _handshakeSyncHostStart(ctx, gatherBmp, deadlineMs, abortFlag);
	} else {
		syncOk = _handshakeSyncClient(ctx, payloads, deadlineMs, absMaxMs, abortFlag);
	}

	if (!syncOk) {
		free(payloads);
		return false;
	}

	if (!mCoreMultiGBAInit(&ctx->multi, cores, n, ctx->localPlayer, ctx->sessionRtcEpoch)) {
		free(payloads);
		snprintf(ctx->errorMessage, sizeof(ctx->errorMessage), "Failed to initialize Multi-GBA lockstep cores");
		return false;
	}

	for (int i = 0; i < n; ++i) {
		mNetplayApplySavePayload(cores[i], &payloads[i]);
		mNetplayForceDeterministicCoreConfig(ctx->multi.cores[i], &ctx->multi.rtcSources[i]);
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
	uint64_t nowMs = mNetplayNowMs();
	ctx->lastPacketRecvMs = nowMs;
	for (int s = 0; s < n; ++s) {
		ctx->peers[s].lastRecvMs = nowMs;
	}
	ctx->lobbyStage = 3;
	ctx->connected = true;
	return true;
}
