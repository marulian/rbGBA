/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Loopback integration test for the rendezvous client library against a running
 * rbgba-rendezvous server. Usage: rbgba-rendezvous-test <server-port>
 */
#include <mgba/core/netplay-rendezvous.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond, msg) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); \
			++failures; \
		} else { \
			printf("ok: %s\n", msg); \
		} \
	} while (0)

static bool recvPunchFrom(Socket sock, const struct Address* expectSrc, int expectPort, int waitMs) {
	for (int elapsed = 0; elapsed < waitMs; elapsed += 20) {
		Socket reads[2] = {sock, INVALID_SOCKET};
		SocketPoll(1, reads, NULL, NULL, 20);
		uint8_t rx[64];
		struct Address src;
		int srcPort = 0;
		ssize_t n;
		while ((n = SocketRecvFrom(sock, rx, sizeof(rx), &src, &srcPort)) > 0) {
			if (n == RBGBA_RV_PUNCH_SIZE && memcmp(rx, "RBPN", 4) == 0 && srcPort == expectPort &&
			    src.ipv4 == expectSrc->ipv4) {
				return true;
			}
		}
	}
	return false;
}

int main(int argc, char** argv) {
	if (argc < 2) {
		fprintf(stderr, "usage: %s <server-port>\n", argv[0]);
		return 2;
	}
	int serverPort = atoi(argv[1]);
	SocketSubsystemInit();

	struct Address server;
	CHECK(mRendezvousResolve("127.0.0.1", &server) == 0, "resolve loopback");

	Socket host = SocketOpenUDP(0, NULL);
	Socket client = SocketOpenUDP(0, NULL);
	CHECK(!SOCKET_FAILED(host) && !SOCKET_FAILED(client), "open sockets");
	SocketSetBlocking(host, false);
	SocketSetBlocking(client, false);

	char err[128] = {0};
	char code[RBGBA_RV_CODE_LEN + 1] = {0};
	CHECK(mRendezvousHostRegister(host, &server, serverPort, 2, code, 3000, NULL, err, sizeof(err)),
	      "host registers room");
	printf("room code: %s\n", code);
	CHECK(strlen(code) == RBGBA_RV_CODE_LEN, "code length");

	// Registering again from the same endpoint is idempotent.
	char code2[RBGBA_RV_CODE_LEN + 1] = {0};
	CHECK(mRendezvousHostRegister(host, &server, serverPort, 2, code2, 3000, NULL, err, sizeof(err)) &&
	          strcmp(code, code2) == 0,
	      "re-register returns same code");

	// Client lookup (lower-case input must be normalised).
	char lower[RBGBA_RV_CODE_LEN + 1];
	for (int i = 0; i <= RBGBA_RV_CODE_LEN; ++i) {
		lower[i] = (code[i] >= 'A' && code[i] <= 'Z') ? (char) (code[i] - 'A' + 'a') : code[i];
	}
	struct Address hostAddr;
	int hostPort = 0;
	CHECK(mRendezvousClientLookup(client, &server, serverPort, lower, &hostAddr, &hostPort, 3000, NULL, err,
	                              sizeof(err)),
	      "client looks up room");

	// The server must report the host's real (loopback) endpoint, and the host must
	// be told about the client's endpoint so it can punch.
	struct sockaddr_in hostLocal;
	socklen_t hostLocalLen = sizeof(hostLocal);
	getsockname(host, (struct sockaddr*) &hostLocal, &hostLocalLen);
	CHECK(hostPort == ntohs(hostLocal.sin_port), "server reported host port");
	CHECK(hostAddr.ipv4 == 0x7F000001u, "server reported host address");

	struct Address clientAddr = {IPV4, {0}};
	int clientPort = 0;
	bool gotPunch = false;
	for (int i = 0; i < 100 && !gotPunch; ++i) {
		Socket reads[2] = {host, INVALID_SOCKET};
		SocketPoll(1, reads, NULL, NULL, 20);
		uint8_t rx[64];
		struct Address src;
		int srcPort = 0;
		ssize_t n;
		while ((n = SocketRecvFrom(host, rx, sizeof(rx), &src, &srcPort)) > 0) {
			if (mRendezvousParsePunch(rx, (size_t) n, &clientAddr, &clientPort)) {
				gotPunch = true;
			}
		}
	}
	CHECK(gotPunch, "host receives PUNCH notification");

	struct sockaddr_in clientLocal;
	socklen_t clientLocalLen = sizeof(clientLocal);
	getsockname(client, (struct sockaddr*) &clientLocal, &clientLocalLen);
	CHECK(clientPort == ntohs(clientLocal.sin_port), "PUNCH carries client endpoint");

	// Direct peer-to-peer punch datagrams flow both ways.
	mRendezvousSendPunch(host, &clientAddr, clientPort);
	CHECK(recvPunchFrom(client, &hostAddr, hostPort, 1000), "client receives host punch");
	mRendezvousSendPunch(client, &hostAddr, hostPort);
	struct Address clientSeen = clientAddr;
	CHECK(recvPunchFrom(host, &clientSeen, clientPort, 1000), "host receives client punch");

	// Unknown room and malformed code.
	CHECK(!mRendezvousClientLookup(client, &server, serverPort, "AAAAAA", &hostAddr, &hostPort, 2000, NULL, err,
	                               sizeof(err)),
	      "unknown room is rejected");
	CHECK(!mRendezvousClientLookup(client, &server, serverPort, "bad", &hostAddr, &hostPort, 500, NULL, err,
	                               sizeof(err)),
	      "malformed code is rejected");

	// Closing the room makes it unreachable.
	mRendezvousHostClose(host, &server, serverPort, code);
	for (int i = 0; i < 5; ++i) {
		Socket reads[2] = {client, INVALID_SOCKET};
		SocketPoll(1, reads, NULL, NULL, 20);
	}
	CHECK(!mRendezvousClientLookup(client, &server, serverPort, code, &hostAddr, &hostPort, 2000, NULL, err,
	                               sizeof(err)),
	      "closed room is rejected");

	SocketClose(host);
	SocketClose(client);
	SocketSubsystemDeinit();
	if (failures) {
		fprintf(stderr, "%d check(s) failed\n", failures);
		return 1;
	}
	printf("all checks passed\n");
	return 0;
}
