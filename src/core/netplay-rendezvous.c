/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include <mgba/core/netplay-rendezvous.h>

#include <stdio.h>
#include <string.h>
#include <time.h>

static uint64_t _rvNowMs(void) {
#ifdef _WIN32
	return (uint64_t) GetTickCount64();
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t) ts.tv_sec * 1000ULL + (uint64_t) (ts.tv_nsec / 1000000ULL);
#endif
}

static bool _rvAddressEqual(const struct Address* a, const struct Address* b) {
	return a && b && a->version == IPV4 && b->version == IPV4 && a->ipv4 == b->ipv4;
}

bool mRendezvousNormalizeCode(char* code) {
	if (!code) {
		return false;
	}
	size_t len = strlen(code);
	if (len != RBGBA_RV_CODE_LEN) {
		return false;
	}
	for (size_t i = 0; i < len; ++i) {
		char c = code[i];
		if (c >= 'a' && c <= 'z') {
			c = (char) (c - 'a' + 'A');
		}
		if (!strchr(RBGBA_RV_CODE_ALPHABET, c) || c == '\0') {
			return false;
		}
		code[i] = c;
	}
	return true;
}

size_t mRendezvousWriteHeader(uint8_t* buf, uint8_t type, uint8_t status) {
	buf[0] = RBGBA_RV_MAGIC_0;
	buf[1] = RBGBA_RV_MAGIC_1;
	buf[2] = RBGBA_RV_MAGIC_2;
	buf[3] = RBGBA_RV_MAGIC_3;
	buf[4] = RBGBA_RV_VERSION;
	buf[5] = type;
	buf[6] = status;
	buf[7] = 0;
	return RBGBA_RV_HEADER_SIZE;
}

bool mRendezvousReadHeader(const uint8_t* buf, size_t len, uint8_t* type, uint8_t* status) {
	if (len < RBGBA_RV_HEADER_SIZE || buf[0] != RBGBA_RV_MAGIC_0 || buf[1] != RBGBA_RV_MAGIC_1 ||
	    buf[2] != RBGBA_RV_MAGIC_2 || buf[3] != RBGBA_RV_MAGIC_3) {
		return false;
	}
	if (type) {
		*type = buf[5];
	}
	if (status) {
		*status = buf[6];
	}
	return true;
}

void mRendezvousWriteEndpoint(uint8_t* out, const struct Address* addr, int port) {
	uint32_t ip = addr->ipv4;
	out[0] = (uint8_t) (ip >> 24);
	out[1] = (uint8_t) (ip >> 16);
	out[2] = (uint8_t) (ip >> 8);
	out[3] = (uint8_t) ip;
	out[4] = (uint8_t) (port >> 8);
	out[5] = (uint8_t) port;
}

bool mRendezvousReadEndpoint(const uint8_t* in, struct Address* addr, int* port) {
	addr->version = IPV4;
	addr->ipv4 = ((uint32_t) in[0] << 24) | ((uint32_t) in[1] << 16) | ((uint32_t) in[2] << 8) | (uint32_t) in[3];
	*port = ((int) in[4] << 8) | (int) in[5];
	return addr->ipv4 != 0 && *port != 0;
}

int mRendezvousResolve(const char* host, struct Address* out) {
	if (!host || !host[0] || !out) {
		return -1;
	}
	struct addrinfo hints;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_DGRAM;
	struct addrinfo* res = NULL;
	int rc = getaddrinfo(host, NULL, &hints, &res);
	if (rc != 0 || !res) {
		return rc ? rc : -1;
	}
	int result = -1;
	if (res->ai_family == AF_INET && res->ai_addrlen >= sizeof(struct sockaddr_in)) {
		const struct sockaddr_in* a4 = (const struct sockaddr_in*) res->ai_addr;
		out->version = IPV4;
		out->ipv4 = ntohl(a4->sin_addr.s_addr);
		result = 0;
	}
	freeaddrinfo(res);
	return result;
}

static void _setErr(char* err, size_t errLen, const char* msg) {
	if (err && errLen) {
		snprintf(err, errLen, "%s", msg);
	}
}

static const char* _errorText(uint8_t status) {
	switch (status) {
	case RBGBA_RV_ERR_NO_ROOM:
		return "Room code not found (it may have expired or been mistyped)";
	case RBGBA_RV_ERR_SERVER_FULL:
		return "Rendezvous server is full, try again later";
	case RBGBA_RV_ERR_VERSION:
		return "Rendezvous server uses an incompatible protocol version";
	default:
		return "Rendezvous server rejected the request";
	}
}

/*
 * Sends `pkt` every 400ms until a datagram from the server with the wanted
 * type arrives (or an ERROR does). Returns 1 on success, 0 on timeout/abort,
 * -1 on server error (`*errStatus` set).
 */
static int _transact(Socket sock, const struct Address* server, int serverPort, const uint8_t* pkt, size_t pktLen,
                     uint8_t wantType, uint8_t* reply, size_t* replyLen, uint32_t timeoutMs,
                     const volatile bool* abortFlag, uint8_t* errStatus) {
	uint64_t start = _rvNowMs();
	uint64_t lastSend = 0;
	bool sent = false;
	while (true) {
		if (abortFlag && *abortFlag) {
			return 0;
		}
		uint64_t now = _rvNowMs();
		if (now - start >= timeoutMs) {
			return 0;
		}
		if (!sent || now - lastSend >= 400) {
			SocketSendTo(sock, pkt, pktLen, server, serverPort);
			lastSend = now;
			sent = true;
		}
		Socket reads[2] = {sock, INVALID_SOCKET};
		SocketPoll(1, reads, NULL, NULL, 50);

		uint8_t rx[RBGBA_RV_MAX_PACKET];
		struct Address src;
		int srcPort = 0;
		ssize_t n;
		while ((n = SocketRecvFrom(sock, rx, sizeof(rx), &src, &srcPort)) > 0) {
			if (!_rvAddressEqual(&src, server) || srcPort != serverPort) {
				continue;
			}
			uint8_t type = 0, status = 0;
			if (!mRendezvousReadHeader(rx, (size_t) n, &type, &status)) {
				continue;
			}
			if (type == RBGBA_RV_ERROR) {
				*errStatus = status;
				return -1;
			}
			if (rx[4] != RBGBA_RV_VERSION) {
				continue;
			}
			if (type == wantType) {
				memcpy(reply, rx, (size_t) n);
				*replyLen = (size_t) n;
				return 1;
			}
		}
	}
}

bool mRendezvousHostRegister(Socket sock, const struct Address* server, int serverPort, int numPlayers,
                             char outCode[RBGBA_RV_CODE_LEN + 1], uint32_t timeoutMs,
                             const volatile bool* abortFlag, char* err, size_t errLen) {
	uint8_t pkt[RBGBA_RV_HEADER_SIZE + 1 + RBGBA_RV_CODE_LEN];
	memset(pkt, 0, sizeof(pkt));
	mRendezvousWriteHeader(pkt, RBGBA_RV_REGISTER, 0);
	pkt[RBGBA_RV_HEADER_SIZE] = (uint8_t) numPlayers;

	uint8_t reply[RBGBA_RV_MAX_PACKET];
	size_t replyLen = 0;
	uint8_t errStatus = 0;
	int rc = _transact(sock, server, serverPort, pkt, sizeof(pkt), RBGBA_RV_REGISTERED, reply, &replyLen, timeoutMs,
	                   abortFlag, &errStatus);
	if (rc < 0) {
		_setErr(err, errLen, _errorText(errStatus));
		return false;
	}
	if (rc == 0) {
		_setErr(err, errLen, (abortFlag && *abortFlag) ? "Cancelled" : "Rendezvous server did not respond");
		return false;
	}
	if (replyLen < RBGBA_RV_HEADER_SIZE + RBGBA_RV_CODE_LEN) {
		_setErr(err, errLen, "Malformed reply from rendezvous server");
		return false;
	}
	memcpy(outCode, &reply[RBGBA_RV_HEADER_SIZE], RBGBA_RV_CODE_LEN);
	outCode[RBGBA_RV_CODE_LEN] = '\0';
	return mRendezvousNormalizeCode(outCode);
}

void mRendezvousHostKeepalive(Socket sock, const struct Address* server, int serverPort, int numPlayers,
                              const char* code) {
	uint8_t pkt[RBGBA_RV_HEADER_SIZE + 1 + RBGBA_RV_CODE_LEN];
	mRendezvousWriteHeader(pkt, RBGBA_RV_REGISTER, 0);
	pkt[RBGBA_RV_HEADER_SIZE] = (uint8_t) numPlayers;
	memcpy(&pkt[RBGBA_RV_HEADER_SIZE + 1], code, RBGBA_RV_CODE_LEN);
	SocketSendTo(sock, pkt, sizeof(pkt), server, serverPort);
}

void mRendezvousHostClose(Socket sock, const struct Address* server, int serverPort, const char* code) {
	uint8_t pkt[RBGBA_RV_HEADER_SIZE + RBGBA_RV_CODE_LEN];
	mRendezvousWriteHeader(pkt, RBGBA_RV_CLOSE, 0);
	memcpy(&pkt[RBGBA_RV_HEADER_SIZE], code, RBGBA_RV_CODE_LEN);
	SocketSendTo(sock, pkt, sizeof(pkt), server, serverPort);
}

bool mRendezvousParsePunch(const uint8_t* buf, size_t len, struct Address* clientAddr, int* clientPort) {
	uint8_t type = 0;
	if (!mRendezvousReadHeader(buf, len, &type, NULL) || buf[4] != RBGBA_RV_VERSION || type != RBGBA_RV_PUNCH ||
	    len < RBGBA_RV_HEADER_SIZE + 6) {
		return false;
	}
	return mRendezvousReadEndpoint(&buf[RBGBA_RV_HEADER_SIZE], clientAddr, clientPort);
}

void mRendezvousSendPunch(Socket sock, const struct Address* addr, int port) {
	static const uint8_t punch[RBGBA_RV_PUNCH_SIZE] = {'R', 'B', 'P', 'N', 0, 0, 0, 0};
	SocketSendTo(sock, punch, sizeof(punch), addr, port);
}

bool mRendezvousClientLookup(Socket sock, const struct Address* server, int serverPort, const char* code,
                             struct Address* hostAddr, int* hostPort, uint32_t timeoutMs,
                             const volatile bool* abortFlag, char* err, size_t errLen) {
	char norm[RBGBA_RV_CODE_LEN + 8];
	snprintf(norm, sizeof(norm), "%s", code ? code : "");
	if (!mRendezvousNormalizeCode(norm)) {
		_setErr(err, errLen, "Invalid room code (expected 6 letters/digits)");
		return false;
	}
	uint8_t pkt[RBGBA_RV_HEADER_SIZE + RBGBA_RV_CODE_LEN];
	mRendezvousWriteHeader(pkt, RBGBA_RV_JOIN, 0);
	memcpy(&pkt[RBGBA_RV_HEADER_SIZE], norm, RBGBA_RV_CODE_LEN);

	uint8_t reply[RBGBA_RV_MAX_PACKET];
	size_t replyLen = 0;
	uint8_t errStatus = 0;
	int rc = _transact(sock, server, serverPort, pkt, sizeof(pkt), RBGBA_RV_PEER, reply, &replyLen, timeoutMs,
	                   abortFlag, &errStatus);
	if (rc < 0) {
		_setErr(err, errLen, _errorText(errStatus));
		return false;
	}
	if (rc == 0) {
		_setErr(err, errLen, (abortFlag && *abortFlag) ? "Cancelled" : "Rendezvous server did not respond");
		return false;
	}
	if (replyLen < RBGBA_RV_HEADER_SIZE + 6 ||
	    !mRendezvousReadEndpoint(&reply[RBGBA_RV_HEADER_SIZE], hostAddr, hostPort)) {
		_setErr(err, errLen, "Malformed reply from rendezvous server");
		return false;
	}
	return true;
}

void mRendezvousClientRepunch(Socket sock, const struct Address* server, int serverPort, const char* code) {
	char norm[RBGBA_RV_CODE_LEN + 8];
	snprintf(norm, sizeof(norm), "%s", code ? code : "");
	if (!mRendezvousNormalizeCode(norm)) {
		return;
	}
	uint8_t pkt[RBGBA_RV_HEADER_SIZE + RBGBA_RV_CODE_LEN];
	mRendezvousWriteHeader(pkt, RBGBA_RV_JOIN, 0);
	memcpy(&pkt[RBGBA_RV_HEADER_SIZE], norm, RBGBA_RV_CODE_LEN);
	SocketSendTo(sock, pkt, sizeof(pkt), server, serverPort);
}
