/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * rbgba-rendezvous: matchmaking / NAT hole-punch helper for rbGBA netplay.
 *
 * Hosts register a room and get a short code. Clients send the code, and the
 * server introduces both sides by telling each one the other's public UDP
 * endpoint. No game traffic ever passes through this server.
 *
 *   rbgba-rendezvous [--port 23457] [--max-rooms 4096] [--ttl 90] [--verbose]
 */
#ifdef _WIN32
#define _CRT_RAND_S
#endif
#include <mgba/core/netplay-rendezvous.h>

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#define JOIN_LIMIT_SLOTS 512
#define JOIN_LIMIT_PER_WINDOW 30
#define REG_LIMIT_PER_WINDOW 15
#define LIMIT_WINDOW_MS 60000ULL

struct Room {
	bool used;
	char code[RBGBA_RV_CODE_LEN + 1];
	struct Address addr;
	int port;
	int players;
	uint64_t lastSeenMs;
};

struct JoinLimiter {
	uint32_t ip;
	uint64_t windowStartMs;
	int count;
};

static struct Room* gRooms;
static size_t gMaxRooms = 4096;
static uint64_t gTtlMs = 90000;
static bool gVerbose = false;
static volatile sig_atomic_t gStop = 0;
static struct JoinLimiter gJoinLimiter[JOIN_LIMIT_SLOTS];
static struct JoinLimiter gRegLimiter[JOIN_LIMIT_SLOTS];

static uint64_t nowMs(void) {
#ifdef _WIN32
	return (uint64_t) GetTickCount64();
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t) ts.tv_sec * 1000ULL + (uint64_t) (ts.tv_nsec / 1000000ULL);
#endif
}

static uint64_t gRngState = 0x9E3779B97F4A7C15ULL;

static void seedRng(void) {
	uint64_t seed = (uint64_t) time(NULL) * 6364136223846793005ULL + nowMs();
#ifdef _WIN32
	unsigned int r1 = 0, r2 = 0;
	if (rand_s(&r1) == 0 && rand_s(&r2) == 0) {
		seed ^= ((uint64_t) r1 << 32) | r2;
	}
#else
	FILE* f = fopen("/dev/urandom", "rb");
	if (f) {
		uint64_t r = 0;
		if (fread(&r, sizeof(r), 1, f) == 1) {
			seed ^= r;
		}
		fclose(f);
	}
	seed ^= (uint64_t) getpid() << 17;
#endif
	gRngState = seed ? seed : 0x9E3779B97F4A7C15ULL;
}

static uint32_t rngNext(void) {
	// xorshift64*
	gRngState ^= gRngState >> 12;
	gRngState ^= gRngState << 25;
	gRngState ^= gRngState >> 27;
	return (uint32_t) ((gRngState * 0x2545F4914F6CDD1DULL) >> 32);
}

static bool sameEndpoint(const struct Address* a, int ap, const struct Address* b, int bp) {
	return a->version == IPV4 && b->version == IPV4 && a->ipv4 == b->ipv4 && ap == bp;
}

static struct Room* findByCode(const char* code) {
	for (size_t i = 0; i < gMaxRooms; ++i) {
		if (gRooms[i].used && memcmp(gRooms[i].code, code, RBGBA_RV_CODE_LEN) == 0) {
			return &gRooms[i];
		}
	}
	return NULL;
}

static struct Room* findByEndpoint(const struct Address* addr, int port) {
	for (size_t i = 0; i < gMaxRooms; ++i) {
		if (gRooms[i].used && sameEndpoint(&gRooms[i].addr, gRooms[i].port, addr, port)) {
			return &gRooms[i];
		}
	}
	return NULL;
}

static struct Room* allocRoom(void) {
	for (size_t i = 0; i < gMaxRooms; ++i) {
		if (!gRooms[i].used) {
			return &gRooms[i];
		}
	}
	return NULL;
}

static void expireRooms(uint64_t now) {
	for (size_t i = 0; i < gMaxRooms; ++i) {
		if (gRooms[i].used && now - gRooms[i].lastSeenMs > gTtlMs) {
			if (gVerbose) {
				printf("room %s expired\n", gRooms[i].code);
			}
			gRooms[i].used = false;
		}
	}
}

static void generateCode(char out[RBGBA_RV_CODE_LEN + 1]) {
	const size_t alphaLen = strlen(RBGBA_RV_CODE_ALPHABET);
	do {
		for (int i = 0; i < RBGBA_RV_CODE_LEN; ++i) {
			out[i] = RBGBA_RV_CODE_ALPHABET[rngNext() % alphaLen];
		}
		out[RBGBA_RV_CODE_LEN] = '\0';
	} while (findByCode(out));
}

static bool rateAllowed(struct JoinLimiter* table, int limit, uint32_t ip, uint64_t now) {
	struct JoinLimiter* slot = &table[(ip * 2654435761u) % JOIN_LIMIT_SLOTS];
	if (slot->ip != ip || now - slot->windowStartMs > LIMIT_WINDOW_MS) {
		slot->ip = ip;
		slot->windowStartMs = now;
		slot->count = 0;
	}
	return ++slot->count <= limit;
}

static bool joinAllowed(uint32_t ip, uint64_t now) {
	return rateAllowed(gJoinLimiter, JOIN_LIMIT_PER_WINDOW, ip, now);
}

static bool registerAllowed(uint32_t ip, uint64_t now) {
	return rateAllowed(gRegLimiter, REG_LIMIT_PER_WINDOW, ip, now);
}

static void sendError(Socket sock, const struct Address* to, int port, uint8_t status) {
	uint8_t pkt[RBGBA_RV_HEADER_SIZE];
	mRendezvousWriteHeader(pkt, RBGBA_RV_ERROR, status);
	SocketSendTo(sock, pkt, sizeof(pkt), to, port);
}

static void handlePacket(Socket sock, const uint8_t* rx, size_t len, const struct Address* src, int srcPort,
                         uint64_t now) {
	uint8_t type = 0, status = 0;
	if (!mRendezvousReadHeader(rx, len, &type, &status) || src->version != IPV4) {
		return;
	}
	if (rx[4] != RBGBA_RV_VERSION) {
		sendError(sock, src, srcPort, RBGBA_RV_ERR_VERSION);
		return;
	}
	const uint8_t* body = rx + RBGBA_RV_HEADER_SIZE;
	size_t bodyLen = len - RBGBA_RV_HEADER_SIZE;

	switch (type) {
	case RBGBA_RV_REGISTER: {
		if (bodyLen < 1) {
			sendError(sock, src, srcPort, RBGBA_RV_ERR_BAD_REQUEST);
			return;
		}
		int players = body[0];
		if (players < 2 || players > 4) {
			sendError(sock, src, srcPort, RBGBA_RV_ERR_BAD_REQUEST);
			return;
		}
		char code[RBGBA_RV_CODE_LEN + 1] = {0};
		bool haveCode = false;
		if (bodyLen >= 1 + RBGBA_RV_CODE_LEN) {
			memcpy(code, body + 1, RBGBA_RV_CODE_LEN);
			haveCode = mRendezvousNormalizeCode(code);
		}
		struct Room* room = findByEndpoint(src, srcPort);
		if (room && haveCode && memcmp(room->code, code, RBGBA_RV_CODE_LEN) != 0) {
			room = NULL; // endpoint reused for a different code; handled below
		}
		if (!room && haveCode) {
			struct Room* existing = findByCode(code);
			if (existing && !sameEndpoint(&existing->addr, existing->port, src, srcPort)) {
				sendError(sock, src, srcPort, RBGBA_RV_ERR_BAD_REQUEST);
				return;
			}
			room = existing;
		}
		if (!room) {
			if (!registerAllowed(src->ipv4, now)) {
				sendError(sock, src, srcPort, RBGBA_RV_ERR_BAD_REQUEST);
				return;
			}
			room = allocRoom();
			if (!room) {
				sendError(sock, src, srcPort, RBGBA_RV_ERR_SERVER_FULL);
				return;
			}
			memset(room, 0, sizeof(*room));
			if (haveCode) {
				memcpy(room->code, code, sizeof(room->code));
			} else {
				generateCode(room->code);
			}
			room->used = true;
			if (gVerbose) {
				printf("room %s created (%d players)\n", room->code, players);
			}
		}
		room->addr = *src;
		room->port = srcPort;
		room->players = players;
		room->lastSeenMs = now;

		uint8_t out[RBGBA_RV_HEADER_SIZE + RBGBA_RV_CODE_LEN];
		mRendezvousWriteHeader(out, RBGBA_RV_REGISTERED, 0);
		memcpy(out + RBGBA_RV_HEADER_SIZE, room->code, RBGBA_RV_CODE_LEN);
		SocketSendTo(sock, out, sizeof(out), src, srcPort);
		break;
	}
	case RBGBA_RV_JOIN: {
		char code[RBGBA_RV_CODE_LEN + 1] = {0};
		if (bodyLen < RBGBA_RV_CODE_LEN) {
			sendError(sock, src, srcPort, RBGBA_RV_ERR_BAD_REQUEST);
			return;
		}
		memcpy(code, body, RBGBA_RV_CODE_LEN);
		if (!mRendezvousNormalizeCode(code) || !joinAllowed(src->ipv4, now)) {
			sendError(sock, src, srcPort, RBGBA_RV_ERR_BAD_REQUEST);
			return;
		}
		struct Room* room = findByCode(code);
		if (!room) {
			sendError(sock, src, srcPort, RBGBA_RV_ERR_NO_ROOM);
			return;
		}
		uint8_t toClient[RBGBA_RV_HEADER_SIZE + 6];
		mRendezvousWriteHeader(toClient, RBGBA_RV_PEER, 0);
		mRendezvousWriteEndpoint(toClient + RBGBA_RV_HEADER_SIZE, &room->addr, room->port);
		SocketSendTo(sock, toClient, sizeof(toClient), src, srcPort);

		uint8_t toHost[RBGBA_RV_HEADER_SIZE + 6];
		mRendezvousWriteHeader(toHost, RBGBA_RV_PUNCH, 0);
		mRendezvousWriteEndpoint(toHost + RBGBA_RV_HEADER_SIZE, src, srcPort);
		SocketSendTo(sock, toHost, sizeof(toHost), &room->addr, room->port);
		if (gVerbose) {
			printf("room %s: client introduced\n", room->code);
		}
		break;
	}
	case RBGBA_RV_CLOSE: {
		if (bodyLen < RBGBA_RV_CODE_LEN) {
			return;
		}
		char code[RBGBA_RV_CODE_LEN + 1] = {0};
		memcpy(code, body, RBGBA_RV_CODE_LEN);
		if (!mRendezvousNormalizeCode(code)) {
			return;
		}
		struct Room* room = findByCode(code);
		if (room && sameEndpoint(&room->addr, room->port, src, srcPort)) {
			if (gVerbose) {
				printf("room %s closed\n", room->code);
			}
			room->used = false;
		}
		break;
	}
	default:
		break;
	}
}

static void onSignal(int sig) {
	(void) sig;
	gStop = 1;
}

int main(int argc, char** argv) {
	int port = RBGBA_RV_DEFAULT_PORT;
	long maxRoomsArg = (long) gMaxRooms;
	long ttlSecArg = (long) (gTtlMs / 1000ULL);
	for (int i = 1; i < argc; ++i) {
		if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
			port = atoi(argv[++i]);
		} else if (strcmp(argv[i], "--max-rooms") == 0 && i + 1 < argc) {
			maxRoomsArg = strtol(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--ttl") == 0 && i + 1 < argc) {
			ttlSecArg = strtol(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--verbose") == 0) {
			gVerbose = true;
		} else {
			fprintf(stderr, "usage: %s [--port N] [--max-rooms N] [--ttl SECONDS] [--verbose]\n", argv[0]);
			return 2;
		}
	}
	if (gVerbose) {
		setvbuf(stdout, NULL, _IONBF, 0);
	}
	if (port < 1 || port > 65535 || maxRoomsArg < 1 || maxRoomsArg > 1000000 || ttlSecArg < 5 || ttlSecArg > 86400) {
		fprintf(stderr, "invalid arguments\n");
		return 2;
	}
	gMaxRooms = (size_t) maxRoomsArg;
	gTtlMs = (uint64_t) ttlSecArg * 1000ULL;

	SocketSubsystemInit();
	Socket sock = SocketOpenUDP(port, NULL);
	if (SOCKET_FAILED(sock)) {
		fprintf(stderr, "failed to bind UDP port %d\n", port);
		return 1;
	}
	SocketSetBlocking(sock, false);
	gRooms = calloc(gMaxRooms, sizeof(*gRooms));
	if (!gRooms) {
		fprintf(stderr, "out of memory\n");
		return 1;
	}
	seedRng();
	signal(SIGINT, onSignal);
	signal(SIGTERM, onSignal);

	printf("rbgba-rendezvous listening on UDP %d (max %zu rooms, ttl %llus)\n", port, gMaxRooms,
	       (unsigned long long) (gTtlMs / 1000));
	fflush(stdout);

	uint64_t lastSweep = nowMs();
	while (!gStop) {
		Socket reads[2] = {sock, INVALID_SOCKET};
		SocketPoll(1, reads, NULL, NULL, 500);
		uint64_t now = nowMs();

		uint8_t rx[RBGBA_RV_MAX_PACKET];
		struct Address src;
		int srcPort = 0;
		ssize_t n;
		while ((n = SocketRecvFrom(sock, rx, sizeof(rx), &src, &srcPort)) > 0) {
			if (gVerbose) {
				printf("rx %d bytes from port %d\n", (int) n, srcPort);
			}
			handlePacket(sock, rx, (size_t) n, &src, srcPort, now);
		}
		if (now - lastSweep >= 1000) {
			expireRooms(now);
			lastSweep = now;
		}
	}
	SocketClose(sock);
	SocketSubsystemDeinit();
	free(gRooms);
	return 0;
}
