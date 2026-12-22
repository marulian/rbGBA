/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "netplay-internal.h"

#include <string.h>

void mNetplayWriteHeader(uint8_t* buf, uint8_t type, uint8_t senderSlot, uint8_t flags, uint32_t sessionId) {
	STORE_32LE(mCORE_NETPLAY_MAGIC, 0, buf);
	buf[4] = (uint8_t) mCORE_NETPLAY_VERSION;
	buf[5] = type;
	buf[6] = senderSlot;
	buf[7] = flags;
	STORE_32LE(sessionId, 8, buf);
}

bool mNetplayReadHeader(const uint8_t* buf, size_t len, struct mNetplayPacketHeader* out) {
	if (!buf || len < NP_HEADER_SIZE) {
		return false;
	}
	uint32_t magic;
	LOAD_32LE(magic, 0, buf);
	if (magic != mCORE_NETPLAY_MAGIC || buf[4] != (uint8_t) mCORE_NETPLAY_VERSION) {
		return false;
	}
	if (out) {
		out->type = buf[5];
		out->senderSlot = buf[6];
		out->flags = buf[7];
		LOAD_32LE(out->sessionId, 8, buf);
	}
	return true;
}

const char* mNetplayRejectReasonStr(uint32_t reason) {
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

void mNetplayGetLatestLocalChecksum(const struct mCoreNetplayContext* ctx, uint32_t* outFrame, uint32_t* outCrc) {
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

size_t mNetplayEncodeHello(uint8_t* pkt, const struct mNetplayHelloPacket* in) {
	memset(pkt, 0, NP_HELLO_SIZE);
	mNetplayWriteHeader(pkt, NP_PKT_HELLO, 0xFF, 0, 0);
	uint8_t* body = &pkt[NP_HEADER_SIZE];
	STORE_32LE(in->platform, 0, body);
	STORE_32LE(in->localRomCrc, 4, body);
	STORE_32LE(in->biosCrc, 8, body);
	STORE_32LE(in->clientNonce, 12, body);
	body[16] = in->skipBios ? 1 : 0;
	body[17] = in->requestedSlot;
	body[18] = in->hasSlotCrcs ? 1 : 0;
	if (in->hasSlotCrcs) {
		for (int i = 0; i < mCORE_NETPLAY_MAX_PLAYERS; ++i) {
			STORE_32LE(in->slotRomCrcs[i], 20 + i * 4, body);
		}
	}
	return NP_HELLO_SIZE;
}

bool mNetplayDecodeHello(const uint8_t* buf, size_t len, struct mNetplayHelloPacket* out) {
	if (!buf || len < NP_HELLO_SIZE || !out) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	const uint8_t* body = &buf[NP_HEADER_SIZE];
	LOAD_32LE(out->platform, 0, body);
	LOAD_32LE(out->localRomCrc, 4, body);
	LOAD_32LE(out->biosCrc, 8, body);
	LOAD_32LE(out->clientNonce, 12, body);
	out->skipBios = body[16] != 0;
	out->requestedSlot = body[17];
	out->hasSlotCrcs = body[18] != 0;
	if (out->hasSlotCrcs) {
		for (int i = 0; i < mCORE_NETPLAY_MAX_PLAYERS; ++i) {
			LOAD_32LE(out->slotRomCrcs[i], 20 + i * 4, body);
		}
	}
	return true;
}

size_t mNetplayEncodeHelloAck(uint8_t* pkt, uint32_t sessionId, const struct mNetplayHelloAckPacket* in) {
	memset(pkt, 0, NP_HELLO_ACK_SIZE);
	mNetplayWriteHeader(pkt, NP_PKT_HELLO_ACK, 0, 0, sessionId);
	uint8_t* body = &pkt[NP_HEADER_SIZE];
	body[0] = in->numPlayers;
	body[1] = in->assignedSlot;
	body[2] = in->inputDelay;
	body[3] = in->maxRollback;
	STORE_32LE(in->clientNonce, 4, body);
	STORE_64LE((uint64_t) in->rtcEpoch, 8, body);
	for (int i = 0; i < mCORE_NETPLAY_MAX_PLAYERS; ++i) {
		STORE_32LE(in->slotRomCrcs[i], 16 + i * 4, body);
	}
	return NP_HELLO_ACK_SIZE;
}

bool mNetplayDecodeHelloAck(const uint8_t* buf, size_t len, struct mNetplayHelloAckPacket* out) {
	if (!buf || len < NP_HELLO_ACK_SIZE || !out) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	const uint8_t* body = &buf[NP_HEADER_SIZE];
	out->numPlayers = body[0];
	out->assignedSlot = body[1];
	out->inputDelay = body[2];
	out->maxRollback = body[3];
	LOAD_32LE(out->clientNonce, 4, body);
	uint64_t epochVal = 0;
	LOAD_64LE(epochVal, 8, body);
	out->rtcEpoch = (int64_t) epochVal;
	for (int i = 0; i < mCORE_NETPLAY_MAX_PLAYERS; ++i) {
		LOAD_32LE(out->slotRomCrcs[i], 16 + i * 4, body);
	}
	return true;
}

void mNetplaySendHelloAck(struct mCoreNetplayContext* ctx, const struct Address* addr, int port, uint8_t assignedSlot, uint32_t clientNonce) {
	struct mNetplayHelloAckPacket pktIn;
	pktIn.numPlayers = (uint8_t) ctx->numPlayers;
	pktIn.assignedSlot = assignedSlot;
	pktIn.inputDelay = (uint8_t) ctx->config.inputDelay;
	pktIn.maxRollback = (uint8_t) ctx->config.maxRollback;
	pktIn.clientNonce = clientNonce;
	pktIn.rtcEpoch = ctx->sessionRtcEpoch;
	memcpy(pktIn.slotRomCrcs, ctx->slotRomCrcs, sizeof(pktIn.slotRomCrcs));

	uint8_t pkt[NP_HELLO_ACK_SIZE];
	mNetplayEncodeHelloAck(pkt, ctx->sessionId, &pktIn);
	SocketSendTo(ctx->sock, pkt, sizeof(pkt), addr, port);
	++ctx->packetsSent;
}

void mNetplaySendReject(struct mCoreNetplayContext* ctx, const struct Address* addr, int port, uint32_t reason, uint32_t clientNonce) {
	uint8_t rej[NP_REJECT_SIZE];
	memset(rej, 0, sizeof(rej));
	mNetplayWriteHeader(rej, NP_PKT_REJECT, 0, 0, ctx->sessionId);
	STORE_32LE(reason, NP_HEADER_SIZE, rej);
	STORE_32LE(clientNonce, NP_HEADER_SIZE + 4, rej);
	SocketSendTo(ctx->sock, rej, sizeof(rej), addr, port);
	++ctx->packetsSent;
}

bool mNetplayDecodeReject(const uint8_t* buf, size_t len, uint32_t* outReason, uint32_t* outClientNonce) {
	if (!buf || len < NP_REJECT_SIZE) {
		return false;
	}
	uint32_t reason = 0;
	uint32_t nonce = 0;
	LOAD_32LE(reason, NP_HEADER_SIZE, buf);
	LOAD_32LE(nonce, NP_HEADER_SIZE + 4, buf);
	if (outReason) {
		*outReason = reason;
	}
	if (outClientNonce) {
		*outClientNonce = nonce;
	}
	return true;
}

void mNetplaySendLobbyWait(struct mCoreNetplayContext* ctx, int numPlayers, uint8_t joinedMask, int joinedCount) {
	uint8_t waitPkt[NP_LOBBY_WAIT_SIZE];
	memset(waitPkt, 0, sizeof(waitPkt));
	mNetplayWriteHeader(waitPkt, NP_PKT_LOBBY_WAIT, 0, 0, ctx->sessionId);
	waitPkt[NP_HEADER_SIZE + 0] = (uint8_t) numPlayers;
	waitPkt[NP_HEADER_SIZE + 1] = joinedMask;
	waitPkt[NP_HEADER_SIZE + 2] = (uint8_t) (joinedCount + 1);
	for (int s = 1; s < numPlayers; ++s) {
		if (ctx->peers[s].connected) {
			SocketSendTo(ctx->sock, waitPkt, sizeof(waitPkt), &ctx->peers[s].addr, ctx->peers[s].port);
			++ctx->packetsSent;
		}
	}
}

bool mNetplayDecodeLobbyWait(const uint8_t* buf, size_t len, uint8_t* outNumPlayers, uint8_t* outConnectedMask, uint8_t* outConnectedCount) {
	if (!buf || len < NP_LOBBY_WAIT_SIZE) {
		return false;
	}
	if (outNumPlayers) {
		*outNumPlayers = buf[NP_HEADER_SIZE + 0];
	}
	if (outConnectedMask) {
		*outConnectedMask = buf[NP_HEADER_SIZE + 1];
	}
	if (outConnectedCount) {
		*outConnectedCount = buf[NP_HEADER_SIZE + 2];
	}
	return true;
}

void mNetplaySendLobbyReady(struct mCoreNetplayContext* ctx, const struct Address* addr, int port) {
	uint8_t readyPkt[NP_LOBBY_READY_SIZE];
	mNetplayWriteHeader(readyPkt, NP_PKT_LOBBY_READY, 0, 0, ctx->sessionId);
	SocketSendTo(ctx->sock, readyPkt, sizeof(readyPkt), addr, port);
	++ctx->packetsSent;
}

size_t mNetplayEncodeSaveChunk(uint8_t* pkt, uint8_t senderSlot, uint32_t sessionId, const struct mNetplaySaveChunkView* chunk) {
	memset(pkt, 0, NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE);
	mNetplayWriteHeader(pkt, NP_PKT_SAVE_CHUNK, senderSlot, 0, sessionId);
	uint8_t* sh = &pkt[NP_HEADER_SIZE];
	sh[0] = chunk->ownerSlot;
	sh[1] = chunk->hasRtc;
	sh[2] = chunk->rtcControl;
	STORE_16LE(chunk->chunkIdx, 4, sh);
	STORE_16LE(chunk->totalChunks, 6, sh);
	STORE_32LE(chunk->totalSize, 8, sh);
	STORE_32LE((uint32_t) chunk->saveType, 12, sh);
	STORE_16LE(chunk->chunkLen, 16, sh);
	memcpy(&sh[18], chunk->rtcTime, 7);
	STORE_64LE((uint64_t) chunk->rtcLastLatch, 25, sh);
	STORE_64LE((uint64_t) chunk->rtcOffset, 33, sh);
	if (chunk->chunkLen > 0 && chunk->data) {
		memcpy(sh + NP_SAVE_HEADER_SIZE, chunk->data, chunk->chunkLen);
	}
	return NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE + (size_t) chunk->chunkLen;
}

bool mNetplayDecodeSaveChunk(const uint8_t* buf, size_t len, struct mNetplaySaveChunkView* out) {
	if (!buf || len < NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE || !out) {
		return false;
	}
	const uint8_t* sh = &buf[NP_HEADER_SIZE];
	uint16_t chunkIdx = 0;
	uint16_t totalChunks = 0;
	uint32_t totalSize = 0;
	uint32_t saveType = 0;
	uint16_t chunkLen = 0;
	LOAD_16LE(chunkIdx, 4, sh);
	LOAD_16LE(totalChunks, 6, sh);
	LOAD_32LE(totalSize, 8, sh);
	LOAD_32LE(saveType, 12, sh);
	LOAD_16LE(chunkLen, 16, sh);

	if (totalChunks == 0 || totalChunks > 128 || chunkIdx >= totalChunks || totalSize > mCORE_NETPLAY_MAX_SAVE_SIZE) {
		return false;
	}
	if (chunkLen > mCORE_NETPLAY_SAVE_CHUNK || len < (size_t) (NP_HEADER_SIZE + NP_SAVE_HEADER_SIZE + chunkLen)) {
		return false;
	}
	if (totalSize == 0) {
		if (totalChunks != 1 || chunkLen != 0) {
			return false;
		}
	} else {
		uint32_t offset = (uint32_t) chunkIdx * mCORE_NETPLAY_SAVE_CHUNK;
		if (offset >= totalSize || chunkLen == 0 || offset + chunkLen > totalSize) {
			return false;
		}
	}

	out->ownerSlot = sh[0];
	out->hasRtc = sh[1];
	out->rtcControl = sh[2];
	out->chunkIdx = chunkIdx;
	out->totalChunks = totalChunks;
	out->totalSize = totalSize;
	out->saveType = (int32_t) saveType;
	out->chunkLen = chunkLen;
	memcpy(out->rtcTime, &sh[18], 7);
	uint64_t val64 = 0;
	LOAD_64LE(val64, 25, sh);
	out->rtcLastLatch = (int64_t) val64;
	LOAD_64LE(val64, 33, sh);
	out->rtcOffset = (int64_t) val64;
	out->data = chunkLen > 0 ? (sh + NP_SAVE_HEADER_SIZE) : NULL;
	return true;
}

void mNetplaySendSaveChunk(struct mCoreNetplayContext* ctx, const struct Address* addr, int port, uint8_t ownerSlot,
                           const struct mNetplaySavePayload* payload, uint16_t chunkIdx, uint16_t totalChunks) {
	uint32_t offset = (uint32_t) chunkIdx * mCORE_NETPLAY_SAVE_CHUNK;
	uint16_t chunkLen = 0;
	if (offset < payload->totalSize) {
		uint32_t rem = payload->totalSize - offset;
		chunkLen = rem > mCORE_NETPLAY_SAVE_CHUNK ? mCORE_NETPLAY_SAVE_CHUNK : (uint16_t) rem;
	}

	struct mNetplaySaveChunkView view;
	view.ownerSlot = ownerSlot;
	view.hasRtc = payload->hasRtc;
	view.rtcControl = payload->rtcControl;
	view.chunkIdx = chunkIdx;
	view.totalChunks = totalChunks;
	view.totalSize = payload->totalSize;
	view.saveType = payload->saveType;
	view.chunkLen = chunkLen;
	memcpy(view.rtcTime, payload->rtcTime, 7);
	view.rtcLastLatch = payload->rtcLastLatch;
	view.rtcOffset = payload->rtcOffset;
	view.data = chunkLen > 0 ? &payload->data[offset] : NULL;

	uint8_t pkt[NP_SAVE_CHUNK_MAX_PKT];
	size_t pktLen = mNetplayEncodeSaveChunk(pkt, (uint8_t) ctx->localPlayer, ctx->sessionId, &view);
	SocketSendTo(ctx->sock, pkt, pktLen, addr, port);
	++ctx->packetsSent;
}

void mNetplaySendSaveAck(struct mCoreNetplayContext* ctx, const struct Address* addr, int port, uint8_t ownerSlot, const uint8_t* recvBmp) {
	uint8_t pkt[NP_SAVE_ACK_SIZE];
	memset(pkt, 0, sizeof(pkt));
	mNetplayWriteHeader(pkt, NP_PKT_SAVE_ACK, (uint8_t) ctx->localPlayer, 0, ctx->sessionId);
	pkt[NP_HEADER_SIZE + 0] = ownerSlot;
	memcpy(&pkt[NP_HEADER_SIZE + 4], recvBmp, 16);
	SocketSendTo(ctx->sock, pkt, sizeof(pkt), addr, port);
	++ctx->packetsSent;
}

bool mNetplayDecodeSaveAck(const uint8_t* buf, size_t len, uint8_t* outOwnerSlot, uint8_t outBmp[16]) {
	if (!buf || len < NP_SAVE_ACK_SIZE) {
		return false;
	}
	if (outOwnerSlot) {
		*outOwnerSlot = buf[NP_HEADER_SIZE + 0];
	}
	if (outBmp) {
		memcpy(outBmp, &buf[NP_HEADER_SIZE + 4], 16);
	}
	return true;
}

void mNetplaySendStart(struct mCoreNetplayContext* ctx, const struct Address* addr, int port) {
	uint8_t startPkt[NP_START_SIZE];
	memset(startPkt, 0, sizeof(startPkt));
	mNetplayWriteHeader(startPkt, NP_PKT_START, 0, 0, ctx->sessionId);
	STORE_64LE((uint64_t) ctx->sessionRtcEpoch, NP_HEADER_SIZE, startPkt);
	startPkt[NP_HEADER_SIZE + 8] = (uint8_t) ctx->numPlayers;
	SocketSendTo(ctx->sock, startPkt, sizeof(startPkt), addr, port);
	++ctx->packetsSent;
}

bool mNetplayDecodeStart(const uint8_t* buf, size_t len, int64_t* outRtcEpoch, uint8_t* outNumPlayers) {
	if (!buf || len < NP_START_SIZE) {
		return false;
	}
	uint64_t val64 = 0;
	LOAD_64LE(val64, NP_HEADER_SIZE, buf);
	if (outRtcEpoch) {
		*outRtcEpoch = (int64_t) val64;
	}
	if (outNumPlayers) {
		*outNumPlayers = buf[NP_HEADER_SIZE + 8];
	}
	return true;
}

void mNetplaySendStartAck(struct mCoreNetplayContext* ctx) {
	uint8_t ack[NP_START_ACK_SIZE];
	mNetplayWriteHeader(ack, NP_PKT_START_ACK, (uint8_t) ctx->localPlayer, 0, ctx->sessionId);
	SocketSendTo(ctx->sock, ack, sizeof(ack), &ctx->peers[0].addr, ctx->peers[0].port);
	++ctx->packetsSent;
}

void mNetplaySendBye(struct mCoreNetplayContext* ctx, const struct Address* addr, int port, uint8_t discSlot, uint8_t reason) {
	uint8_t pkt[NP_BYE_SIZE];
	memset(pkt, 0, sizeof(pkt));
	mNetplayWriteHeader(pkt, NP_PKT_BYE, (uint8_t) ctx->localPlayer, 0, ctx->sessionId);
	pkt[NP_HEADER_SIZE + 0] = discSlot;
	pkt[NP_HEADER_SIZE + 1] = reason;
	SocketSendTo(ctx->sock, pkt, sizeof(pkt), addr, port);
	++ctx->packetsSent;
}

bool mNetplayDecodeBye(const uint8_t* buf, size_t len, uint8_t* outDiscSlot, uint8_t* outReason) {
	if (!buf || len < NP_BYE_SIZE) {
		return false;
	}
	if (outDiscSlot) {
		*outDiscSlot = buf[NP_HEADER_SIZE + 0];
	}
	if (outReason) {
		*outReason = buf[NP_HEADER_SIZE + 1];
	}
	return true;
}

void mNetplayBroadcastBye(struct mCoreNetplayContext* ctx, int excludeSlot, uint8_t discSlot, uint8_t reason) {
	if (ctx->config.role != mNETPLAY_ROLE_HOST) {
		return;
	}
	for (int s = 1; s < ctx->numPlayers; ++s) {
		if (s != excludeSlot && ctx->peers[s].connected) {
			mNetplaySendBye(ctx, &ctx->peers[s].addr, ctx->peers[s].port, discSlot, reason);
		}
	}
}

size_t mNetplayEncodeInput(uint8_t* pkt, uint8_t senderSlot, uint32_t sessionId, const struct mNetplayInputPacket* in) {
	uint8_t count = in->count > mCORE_NETPLAY_REDUNDANCY ? mCORE_NETPLAY_REDUNDANCY : in->count;
	memset(pkt, 0, NP_INPUT_BASE_SIZE);
	mNetplayWriteHeader(pkt, NP_PKT_INPUT, senderSlot, 0, sessionId);
	uint8_t* body = &pkt[NP_HEADER_SIZE];
	STORE_32LE(in->startFrame, 0, body);
	STORE_32LE(in->ackFrame, 4, body);
	STORE_32LE(in->latestFrame, 8, body);
	STORE_32LE(in->checksumFrame, 12, body);
	STORE_32LE(in->checksumCrc, 16, body);
	body[20] = count;
	STORE_16LE(in->rollbackCount, 22, body);
	for (uint8_t i = 0; i < count; ++i) {
		STORE_16LE(in->keys[i], 24 + i * 2, body);
	}
	return NP_INPUT_BASE_SIZE + (size_t) count * 2;
}

bool mNetplayDecodeInput(const uint8_t* buf, size_t len, struct mNetplayInputPacket* out) {
	if (!buf || len < NP_INPUT_BASE_SIZE || !out) {
		return false;
	}
	const uint8_t* body = &buf[NP_HEADER_SIZE];
	uint8_t count = body[20];
	if (count > mCORE_NETPLAY_REDUNDANCY || len < NP_INPUT_BASE_SIZE + (size_t) count * 2) {
		return false;
	}
	LOAD_32LE(out->startFrame, 0, body);
	LOAD_32LE(out->ackFrame, 4, body);
	LOAD_32LE(out->latestFrame, 8, body);
	LOAD_32LE(out->checksumFrame, 12, body);
	LOAD_32LE(out->checksumCrc, 16, body);
	LOAD_16LE(out->rollbackCount, 22, body);
	out->count = count;
	for (uint8_t i = 0; i < count; ++i) {
		LOAD_16LE(out->keys[i], 24 + i * 2, body);
	}
	return true;
}

void mNetplaySendClientInput(struct mCoreNetplayContext* ctx, uint32_t schedFrame) {
	uint32_t ackFrame = ctx->peers[0].ackFrame;
	uint32_t firstFrame = schedFrame >= (mCORE_NETPLAY_REDUNDANCY - 1) ? (schedFrame - (mCORE_NETPLAY_REDUNDANCY - 1)) : 0;
	if (ackFrame != UINT32_MAX && ackFrame + 1 < firstFrame) {
		firstFrame = ackFrame + 1;
	}
	if (schedFrame - firstFrame >= mCORE_NETPLAY_REDUNDANCY) {
		firstFrame = schedFrame - (mCORE_NETPLAY_REDUNDANCY - 1);
	}

	struct mNetplayInputPacket in;
	memset(&in, 0, sizeof(in));
	in.startFrame = firstFrame;
	for (uint32_t f = firstFrame; f <= schedFrame && in.count < mCORE_NETPLAY_REDUNDANCY; ++f) {
		const struct mCoreNetplayInputSlot* slot = &ctx->localInputs[f % mCORE_NETPLAY_INPUT_RING];
		in.keys[in.count++] = (slot->valid && slot->frameTag == f) ? slot->keys : 0;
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
	in.ackFrame = minConf;
	in.latestFrame = ctx->multi.frame;
	mNetplayGetLatestLocalChecksum(ctx, &in.checksumFrame, &in.checksumCrc);
	in.rollbackCount = (ctx->rollbackCount > 0xFFFFu) ? 0xFFFFu : (uint16_t) ctx->rollbackCount;

	uint8_t pkt[NP_INPUT_MAX_PKT];
	size_t pktLen = mNetplayEncodeInput(pkt, (uint8_t) ctx->localPlayer, ctx->sessionId, &in);
	SocketSendTo(ctx->sock, pkt, pktLen, &ctx->peers[0].addr, ctx->peers[0].port);
	++ctx->packetsSent;
}

size_t mNetplayEncodeRelay(uint8_t* pkt, uint32_t sessionId, const struct mNetplayRelayPacket* in) {
	memset(pkt, 0, NP_RELAY_BASE_SIZE);
	mNetplayWriteHeader(pkt, NP_PKT_RELAY_INPUT, 0, 0, sessionId);
	uint8_t* body = &pkt[NP_HEADER_SIZE];
	body[0] = in->numPlayers;
	STORE_16LE(in->hostRollbackCount, 2, body);
	STORE_32LE(in->hostFrame, 4, body);
	STORE_32LE(in->hostChecksumFrame, 8, body);
	STORE_32LE(in->hostChecksumCrc, 12, body);

	size_t offset = NP_RELAY_BASE_SIZE;
	int n = in->numPlayers > mCORE_NETPLAY_MAX_PLAYERS ? mCORE_NETPLAY_MAX_PLAYERS : (int) in->numPlayers;
	for (int s = 0; s < n; ++s) {
		const struct mNetplayRelaySlot* slot = &in->slots[s];
		uint8_t count = slot->count > mCORE_NETPLAY_REDUNDANCY ? mCORE_NETPLAY_REDUNDANCY : slot->count;
		uint8_t* sb = &pkt[offset];
		memset(sb, 0, NP_RELAY_SLOT_BASE_SIZE);
		STORE_32LE(slot->firstFrame, 0, sb);
		STORE_32LE(slot->latestFrame, 4, sb);
		STORE_32LE(slot->confirmedFrame, 8, sb);
		STORE_16LE(slot->rollbackCount, 12, sb);
		sb[14] = count;
		for (uint8_t i = 0; i < count; ++i) {
			STORE_16LE(slot->keys[i], NP_RELAY_SLOT_BASE_SIZE + i * 2, sb);
		}
		offset += NP_RELAY_SLOT_BASE_SIZE + (size_t) count * 2;
	}
	return offset;
}

bool mNetplayDecodeRelay(const uint8_t* buf, size_t len, struct mNetplayRelayPacket* out) {
	if (!buf || len < NP_RELAY_BASE_SIZE || !out) {
		return false;
	}
	const uint8_t* body = &buf[NP_HEADER_SIZE];
	uint8_t numPlayers = body[0];
	if (numPlayers < 2 || numPlayers > mCORE_NETPLAY_MAX_PLAYERS) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	out->numPlayers = numPlayers;
	LOAD_16LE(out->hostRollbackCount, 2, body);
	LOAD_32LE(out->hostFrame, 4, body);
	LOAD_32LE(out->hostChecksumFrame, 8, body);
	LOAD_32LE(out->hostChecksumCrc, 12, body);

	size_t offset = NP_RELAY_BASE_SIZE;
	for (int s = 0; s < numPlayers; ++s) {
		if (len < offset + NP_RELAY_SLOT_BASE_SIZE) {
			return false;
		}
		const uint8_t* sb = &buf[offset];
		struct mNetplayRelaySlot* slot = &out->slots[s];
		uint8_t count = sb[14];
		if (count > mCORE_NETPLAY_REDUNDANCY || len < offset + NP_RELAY_SLOT_BASE_SIZE + (size_t) count * 2) {
			return false;
		}
		LOAD_32LE(slot->firstFrame, 0, sb);
		LOAD_32LE(slot->latestFrame, 4, sb);
		LOAD_32LE(slot->confirmedFrame, 8, sb);
		LOAD_16LE(slot->rollbackCount, 12, sb);
		slot->count = count;
		for (uint8_t i = 0; i < count; ++i) {
			LOAD_16LE(slot->keys[i], NP_RELAY_SLOT_BASE_SIZE + i * 2, sb);
		}
		offset += NP_RELAY_SLOT_BASE_SIZE + (size_t) count * 2;
	}
	return true;
}

void mNetplaySendHostRelay(struct mCoreNetplayContext* ctx, int excludeSlot, uint32_t hostSchedFrame) {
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

	struct mNetplayRelayPacket relay;
	memset(&relay, 0, sizeof(relay));
	relay.numPlayers = (uint8_t) ctx->numPlayers;
	relay.hostRollbackCount = (ctx->rollbackCount > 0xFFFFu) ? 0xFFFFu : (uint16_t) ctx->rollbackCount;
	relay.hostFrame = ctx->multi.frame;
	mNetplayGetLatestLocalChecksum(ctx, &relay.hostChecksumFrame, &relay.hostChecksumCrc);

	for (int s = 0; s < ctx->numPlayers; ++s) {
		struct mNetplayRelaySlot* slot = &relay.slots[s];
		uint32_t endFrame = (s == 0) ? hostSchedFrame : ctx->confirmedRemoteFrame[s];
		if (endFrame != UINT32_MAX) {
			uint32_t firstFrame = endFrame >= (mCORE_NETPLAY_REDUNDANCY - 1) ? (endFrame - (mCORE_NETPLAY_REDUNDANCY - 1)) : 0;
			if (minClientAck != UINT32_MAX && minClientAck + 1 < firstFrame) {
				firstFrame = minClientAck + 1;
			}
			if (endFrame - firstFrame >= mCORE_NETPLAY_REDUNDANCY) {
				firstFrame = endFrame - (mCORE_NETPLAY_REDUNDANCY - 1);
			}
			slot->firstFrame = firstFrame;
			for (uint32_t f = firstFrame; f <= endFrame && slot->count < mCORE_NETPLAY_REDUNDANCY; ++f) {
				uint16_t keys = 0;
				if (s == 0) {
					const struct mCoreNetplayInputSlot* lslot = &ctx->localInputs[f % mCORE_NETPLAY_INPUT_RING];
					keys = (lslot->valid && lslot->frameTag == f) ? lslot->keys : 0;
				} else {
					const struct mCoreNetplayRemoteSlot* rslot = &ctx->remoteInputs[s][f % mCORE_NETPLAY_INPUT_RING];
					keys = (rslot->confirmed && rslot->frameTag == f) ? rslot->actualKeys : 0;
				}
				slot->keys[slot->count++] = keys;
			}
		}
		slot->latestFrame = (s == 0) ? ctx->multi.frame : ctx->remoteLatestFrame[s];
		slot->confirmedFrame = (s == 0) ? hostSchedFrame : ctx->confirmedRemoteFrame[s];
		slot->rollbackCount = (s == 0) ? relay.hostRollbackCount : ctx->remoteRollbackCount[s];
	}

	uint8_t pkt[NP_RELAY_MAX_PKT];
	size_t pktLen = mNetplayEncodeRelay(pkt, ctx->sessionId, &relay);
	for (int s = 1; s < ctx->numPlayers; ++s) {
		if (s != excludeSlot && ctx->peers[s].connected) {
			SocketSendTo(ctx->sock, pkt, pktLen, &ctx->peers[s].addr, ctx->peers[s].port);
			++ctx->packetsSent;
		}
	}
}
