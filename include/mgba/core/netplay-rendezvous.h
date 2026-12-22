/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#ifndef M_CORE_NETPLAY_RENDEZVOUS_H
#define M_CORE_NETPLAY_RENDEZVOUS_H

#include <mgba-util/common.h>

CXX_GUARD_START

#include <mgba-util/socket.h>

static inline uint64_t mNetplayMonotonicMs(void) {
#ifdef _WIN32
	return (uint64_t) GetTickCount64();
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t) ts.tv_sec * 1000ULL + (uint64_t) (ts.tv_nsec / 1000000ULL);
#endif
}

/*
 * rbGBA rendezvous protocol (UDP, IPv4).
 *
 * A tiny public server maps short room codes to the *public* UDP endpoint of
 * a host, and tells both sides about each other so they can hole-punch through
 * NAT. It never carries game traffic.
 *
 * Every datagram starts with an 8 byte header:
 *   [0..3] "RBRV"   [4] version   [5] type   [6] status/flags   [7] reserved
 * followed by a type-specific payload.
 */
#define RBGBA_RV_MAGIC_0 'R'
#define RBGBA_RV_MAGIC_1 'B'
#define RBGBA_RV_MAGIC_2 'R'
#define RBGBA_RV_MAGIC_3 'V'
#define RBGBA_RV_VERSION 1
#define RBGBA_RV_HEADER_SIZE 8
#define RBGBA_RV_CODE_LEN 6
#define RBGBA_RV_DEFAULT_PORT 23457
#define RBGBA_RV_MAX_PACKET 64

/* Hole-punch datagrams exchanged peer to peer. They are ignored by netplay. */
#define RBGBA_RV_PUNCH_SIZE 8

/* Room code alphabet: no 0/O/1/I, so codes survive being read aloud. */
#define RBGBA_RV_CODE_ALPHABET "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"

enum mRendezvousPacketType {
	RBGBA_RV_REGISTER = 1,   // host -> server: [players:1][code:6, zero = allocate]
	RBGBA_RV_REGISTERED = 2, // server -> host: [code:6]
	RBGBA_RV_JOIN = 3,       // client -> server: [code:6]
	RBGBA_RV_PEER = 4,       // server -> client: [ipv4:4][port:2] host public endpoint
	RBGBA_RV_ERROR = 5,      // server -> any: status byte holds enum mRendezvousError
	RBGBA_RV_PUNCH = 6,      // server -> host: [ipv4:4][port:2] client public endpoint
	RBGBA_RV_CLOSE = 7,      // host -> server: [code:6]
};

enum mRendezvousError {
	RBGBA_RV_ERR_NONE = 0,
	RBGBA_RV_ERR_NO_ROOM = 1,
	RBGBA_RV_ERR_SERVER_FULL = 2,
	RBGBA_RV_ERR_VERSION = 3,
	RBGBA_RV_ERR_BAD_REQUEST = 4,
};

/* Uppercases `code` in place and validates it. Returns false on bad input. */
bool mRendezvousNormalizeCode(char* code);

/* Packet helpers (shared by the client library and the server). */
size_t mRendezvousWriteHeader(uint8_t* buf, uint8_t type, uint8_t status);
bool mRendezvousReadHeader(const uint8_t* buf, size_t len, uint8_t* type, uint8_t* status);
void mRendezvousWriteEndpoint(uint8_t* out, const struct Address* addr, int port);
bool mRendezvousReadEndpoint(const uint8_t* in, struct Address* addr, int* port);

/* Resolves `host` to an IPv4 address. Returns 0 on success. */
int mRendezvousResolve(const char* host, struct Address* out);

/*
 * Host side: registers a room with the server using the already-bound netplay
 * socket (so the NAT mapping the server observes is the one peers will use).
 * On success `outCode` holds the NUL-terminated room code.
 */
bool mRendezvousHostRegister(Socket sock, const struct Address* server, int serverPort, int numPlayers,
                             char outCode[RBGBA_RV_CODE_LEN + 1], uint32_t timeoutMs,
                             const volatile bool* abortFlag, char* err, size_t errLen);
void mRendezvousHostKeepalive(Socket sock, const struct Address* server, int serverPort, int numPlayers,
                              const char* code);
void mRendezvousHostClose(Socket sock, const struct Address* server, int serverPort, const char* code);

/* Host side: decodes a PUNCH datagram received from the server. */
bool mRendezvousParsePunch(const uint8_t* buf, size_t len, struct Address* clientAddr, int* clientPort);
void mRendezvousSendPunch(Socket sock, const struct Address* addr, int port);

/*
 * Client side: asks the server for the host endpoint behind `code`, using the
 * netplay socket. The server simultaneously tells the host to start punching.
 */
bool mRendezvousClientLookup(Socket sock, const struct Address* server, int serverPort, const char* code,
                             struct Address* hostAddr, int* hostPort, uint32_t timeoutMs,
                             const volatile bool* abortFlag, char* err, size_t errLen);
void mRendezvousClientRepunch(Socket sock, const struct Address* server, int serverPort, const char* code);

CXX_GUARD_END

#endif
