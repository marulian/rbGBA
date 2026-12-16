/* Copyright (c) 2013-2014 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#ifndef SDL_AUDIO_H
#define SDL_AUDIO_H

#include "sdl-common.h"

CXX_GUARD_START

#include <mgba/core/log.h>
#include <mgba-util/audio-buffer.h>
#include <mgba-util/audio-resampler.h>

mLOG_DECLARE_CATEGORY(SDL_AUDIO);

struct mSDLAudio {
	// Input
	size_t samples;
	unsigned sampleRate;

	// State
	struct mAudioBuffer buffer;
	struct mAudioResampler resampler;
	SDL_AudioSpec desiredSpec;
	SDL_AudioSpec obtainedSpec;
#if SDL_VERSION_ATLEAST(3, 0, 0)
	SDL_AudioStream* stream;
#elif SDL_VERSION_ATLEAST(2, 0, 0)
	SDL_AudioDeviceID deviceId;
#endif

	struct mCore* core;
	struct mCoreSync* sync;
	volatile int volume;
	volatile bool muted;
	bool volumeSet;

	// Jitter buffer: extra audio (in output-rate sample frames) the emulation
	// thread may queue ahead of the device. 0 keeps the classic ~1 device
	// period of headroom. Used by netplay so rollbacks/stalls do not starve
	// the device. Set before mSDLInitAudio.
	size_t jitterSamples;

	// Underrun concealment & decoupled DRC state (audio callback thread only)
	int16_t lastFrame[2];
	unsigned fadeInPos;
	bool starved;
	bool prebuffering;
	double rateSkew;
	volatile unsigned underruns;
};

struct mCoreThread;
bool mSDLInitAudio(struct mSDLAudio* context, struct mCoreThread*);
void mSDLDeinitAudio(struct mSDLAudio* context);
void mSDLPauseAudio(struct mSDLAudio* context);
void mSDLResumeAudio(struct mSDLAudio* context);
void mSDLSetAudioVolume(struct mSDLAudio* context, int volume);
void mSDLSetAudioMuted(struct mSDLAudio* context, bool muted);

CXX_GUARD_END

#endif
