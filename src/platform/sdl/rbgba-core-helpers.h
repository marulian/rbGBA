/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#ifndef RBGBA_CORE_HELPERS_H
#define RBGBA_CORE_HELPERS_H

#include <mgba-util/common.h>

CXX_GUARD_START

#include <mgba/core/netplay.h>
#include <mgba-util/image.h>

struct mArguments;
struct mCore;
struct mCoreConfig;
struct mCoreOptions;
struct mCoreThread;

#define RBGBA_DEFAULT_PORT "sdl"
#define RBGBA_NETPLAY_DEFAULT_PORT 23456
#define RBGBA_NETPLAY_HOST_TIMEOUT_MS 120000

void rbgbaInitBaseCoreOptions(struct mCoreOptions* opts);
void rbgbaApplyNetplayDeterministicOverrides(struct mCoreConfig* config);
int rbgbaNetplayHostTimeoutMs(int numPlayers);

struct mCore* rbgbaCreateNetplayAuxCore(
	const struct mCoreConfig* primaryConfig,
	const char* romPath,
	const char* port,
	mColor* outputBuffer,
	size_t outputBufferStride);
void rbgbaDestroyAuxCore(struct mCore** corePtr);

struct mCore* rbgbaCreateRunAheadSecondaryCore(
	struct mCore* primaryCore,
	const char* romPath,
	const struct mArguments* cliArgs,
	const char* port,
	mColor* outputBuffer,
	size_t outputBufferStride);

bool rbgbaParseHostPort(
	const char* spec,
	char* outHost,
	size_t outHostSize,
	int* outPort,
	int defaultPort);

void rbgbaParseSlotRoms(
	const char* csv,
	char** ownedBufOut,
	const char* outSlots[mCORE_NETPLAY_MAX_PLAYERS]);

const char* rbgbaResolveNetplaySlotRom(
	enum mCoreNetplayRole role,
	int slot,
	int localPlayer,
	const char* localRom,
	const char* remoteRom,
	const char* const slotRoms[mCORE_NETPLAY_MAX_PLAYERS]);

bool rbgbaLoadSavestateFile(struct mCoreThread* thread, const char* path);
void rbgbaLogNetplayStats(const struct mCoreNetplayContext* ctx, unsigned audioUnderruns);

CXX_GUARD_END

#endif
