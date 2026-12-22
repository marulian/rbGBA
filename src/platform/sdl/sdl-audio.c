/* Copyright (c) 2013-2015 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "sdl-audio.h"

#include <mgba/core/core.h>
#include <mgba/core/thread.h>

mLOG_DEFINE_CATEGORY(SDL_AUDIO, "SDL Audio", "platform.sdl.audio");

#if SDL_VERSION_ATLEAST(3, 0, 0)
static void _mSDLAudioCallback(void* context, SDL_AudioStream* stream, int additionalLen, int totalLen);
#else
static void _mSDLAudioCallback(void* context, Uint8* data, int len);
#endif

bool mSDLInitAudio(struct mSDLAudio* context, struct mCoreThread* threadContext) {
#if defined(_WIN32) && SDL_VERSION_ATLEAST(2, 0, 8) && !SDL_VERSION_ATLEAST(3, 0, 0)
	if (!getenv("SDL_AUDIODRIVER")) {
		_putenv_s("SDL_AUDIODRIVER", "directsound");
	}
#endif
	if (!SDL_OK(SDL_InitSubSystem(SDL_INIT_AUDIO))) {
		mLOG(SDL_AUDIO, ERROR, "Could not initialize SDL sound system: %s", SDL_GetError());
		return false;
	}

	memset(&context->desiredSpec, 0, sizeof(context->desiredSpec));
	memset(&context->obtainedSpec, 0, sizeof(context->obtainedSpec));
	context->desiredSpec.freq = context->sampleRate;
	context->desiredSpec.channels = 2;
#if SDL_VERSION_ATLEAST(3, 0, 0)
	context->desiredSpec.format = SDL_AUDIO_S16;
	char hint[21];
	snprintf(hint, sizeof(hint), "%" PRIz "u", context->samples);
	SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, hint);
	context->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &context->desiredSpec, _mSDLAudioCallback, context);
	if (!context->stream) {
#else
	context->desiredSpec.callback = _mSDLAudioCallback;
	context->desiredSpec.userdata = context;
	context->desiredSpec.samples = context->samples;
	context->desiredSpec.format = AUDIO_S16SYS;
#if SDL_VERSION_ATLEAST(2, 0, 0)
	context->deviceId = SDL_OpenAudioDevice(0, 0, &context->desiredSpec, &context->obtainedSpec, SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
	if (context->deviceId == 0) {
#else
	if (SDL_OpenAudio(&context->desiredSpec, &context->obtainedSpec) < 0) {
#endif
#endif
		mLOG(SDL_AUDIO, ERROR, "Could not open SDL sound system");
		return false;
	}
	context->core = NULL;

#if SDL_VERSION_ATLEAST(3, 0, 0)
	SDL_GetAudioStreamFormat(context->stream, &context->obtainedSpec, NULL);
#endif
	if (context->obtainedSpec.channels == 0) {
		// This should never happen, but let's make sure
#if SDL_VERSION_ATLEAST(3, 0, 0)
		SDL_DestroyAudioStream(context->stream);
#elif SDL_VERSION_ATLEAST(2, 0, 0)
		SDL_PauseAudioDevice(context->deviceId, 1);
		SDL_CloseAudioDevice(context->deviceId);
#else
		SDL_PauseAudio(1);
		SDL_CloseAudio();
#endif
		return false;
	}

	size_t destFrames = context->samples;
#if !SDL_VERSION_ATLEAST(3, 0, 0)
	// The callback treats a short read as an underrun, so the resampled
	// buffer must be able to hold a full device period.
	if (context->obtainedSpec.samples > destFrames) {
		destFrames = context->obtainedSpec.samples;
	}
#endif
	mAudioBufferInit(&context->buffer, destFrames, context->obtainedSpec.channels);
	mAudioResamplerInit(&context->resampler, mINTERPOLATOR_SINC);
	context->lastFrame[0] = 0;
	context->lastFrame[1] = 0;
	context->fadeInPos = 0;
	context->starved = false;
	context->prebuffering = false;
	context->rateSkew = 0.0;
	context->underruns = 0;
	mAudioResamplerSetDestination(&context->resampler, &context->buffer, context->obtainedSpec.freq);

	if (!context->volumeSet) {
		context->volume = 0x100;
	}

	if (threadContext) {
		context->core = threadContext->core;
		context->sync = &threadContext->impl->sync;
		context->prebuffering = !context->sync->audioWait;

		mSDLResumeAudio(context);
	}

	return true;
}

void mSDLDeinitAudio(struct mSDLAudio* context) {
	UNUSED(context);
#if SDL_VERSION_ATLEAST(3, 0, 0)
	SDL_DestroyAudioStream(context->stream);
#elif SDL_VERSION_ATLEAST(2, 0, 0)
	SDL_PauseAudioDevice(context->deviceId, 1);
	SDL_CloseAudioDevice(context->deviceId);
#else
	SDL_PauseAudio(1);
	SDL_CloseAudio();
#endif
	mAudioBufferDeinit(&context->buffer);
	mAudioResamplerDeinit(&context->resampler);
	SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void mSDLPauseAudio(struct mSDLAudio* context) {
#if SDL_VERSION_ATLEAST(3, 0, 0)
	SDL_PauseAudioStreamDevice(context->stream);
#elif SDL_VERSION_ATLEAST(2, 0, 0)
	SDL_PauseAudioDevice(context->deviceId, 1);
#else
	UNUSED(context);
	SDL_PauseAudio(1);
#endif
}

void mSDLResumeAudio(struct mSDLAudio* context) {
#if SDL_VERSION_ATLEAST(3, 0, 0)
	SDL_ResumeAudioStreamDevice(context->stream);
#elif SDL_VERSION_ATLEAST(2, 0, 0)
	SDL_PauseAudioDevice(context->deviceId, 0);
#else
	UNUSED(context);
	SDL_PauseAudio(0);
#endif
}

void mSDLSetAudioVolume(struct mSDLAudio* context, int volume) {
	if (!context) {
		return;
	}
	if (volume < 0) {
		volume = 0;
	} else if (volume > 0x100) {
		volume = 0x100;
	}
	context->volume = volume;
	context->volumeSet = true;
}

void mSDLSetAudioMuted(struct mSDLAudio* context, bool muted) {
	if (!context) {
		return;
	}
	context->muted = muted;
}

static void _mSDLApplyAudioGain(int16_t* samples, int sampleCount, int gain) {
	if (gain <= 0) {
		memset(samples, 0, (size_t) sampleCount * sizeof(int16_t));
	} else if (gain < 0x100) {
		for (int i = 0; i < sampleCount; ++i) {
			samples[i] = (int16_t) (((int32_t) samples[i] * gain) / 0x100);
		}
	}
}

// Length of the click-free ramps used when the device runs dry and when
// playback resumes (~2 ms at 44.1 kHz).
#define mSDL_AUDIO_FADE_FRAMES 96

static void _mSDLAudioFadeIn(struct mSDLAudio* context, int16_t* samples, size_t frames, unsigned channels) {
	size_t i;
	for (i = 0; i < frames && context->fadeInPos < mSDL_AUDIO_FADE_FRAMES; ++i, ++context->fadeInPos) {
		unsigned c;
		for (c = 0; c < channels; ++c) {
			int32_t s = samples[i * channels + c];
			samples[i * channels + c] = (int16_t) ((s * (int32_t) context->fadeInPos) / mSDL_AUDIO_FADE_FRAMES);
		}
	}
}

static void _mSDLAudioRemember(struct mSDLAudio* context, const int16_t* samples, size_t frames, unsigned channels) {
	if (!frames) {
		return;
	}
	unsigned c;
	for (c = 0; c < channels && c < 2; ++c) {
		context->lastFrame[c] = samples[(frames - 1) * channels + c];
	}
}

// Writes a ramp from the last emitted frame down to silence instead of
// letting the waveform jump straight to zero (which is what produces the
// audible "crackle" when the emulation thread falls behind).
static size_t _mSDLAudioFadeOut(struct mSDLAudio* context, int16_t* out, size_t frames, unsigned channels) {
	size_t n = frames < mSDL_AUDIO_FADE_FRAMES ? frames : mSDL_AUDIO_FADE_FRAMES;
	size_t i;
	for (i = 0; i < n; ++i) {
		unsigned c;
		for (c = 0; c < channels; ++c) {
			int32_t s = c < 2 ? context->lastFrame[c] : 0;
			out[i * channels + c] = (int16_t) ((s * (int32_t) (n - 1 - i)) / (int32_t) n);
		}
	}
	context->lastFrame[0] = 0;
	context->lastFrame[1] = 0;
	return n;
}

// Must be called with audioContext->sync locked. Computes the dynamic resampler
// source rate and returns true if playback should hold silent while refilling.
static bool _mSDLAudioComputeRateAndHold(struct mSDLAudio* audioContext,
                                         struct mAudioBuffer* buffer,
                                         unsigned sampleRate,
                                         double fauxClock,
                                         size_t periodFrames,
                                         double* effectiveRate) {
	bool hold = false;
	double toSource = sampleRate / (fauxClock * audioContext->obtainedSpec.freq);

	size_t baseTarget = (size_t) ((periodFrames + audioContext->resampler.highWaterMark + audioContext->resampler.lowWaterMark + (periodFrames >> 6)) * toSource);
	double jitterSrc = (double) audioContext->jitterSamples * toSource;

	size_t srcCapacity = mAudioBufferCapacity(buffer);
	size_t maxHighWater = srcCapacity > 64 ? srcCapacity - 64 : srcCapacity;
	size_t maxTarget = srcCapacity > 256 ? (srcCapacity * 3) / 4 : maxHighWater;

	// Coupled audioWait high-water mark (preserved for single-player / audioWait == true).
	audioContext->sync->audioHighWater = baseTarget + (size_t) jitterSrc;
	if (audioContext->sync->audioHighWater > maxHighWater) {
		audioContext->sync->audioHighWater = maxHighWater;
	}

	bool decoupled = !audioContext->sync->audioWait;
	size_t targetFill = baseTarget + (size_t) jitterSrc;
	if (targetFill > maxTarget) {
		targetFill = maxTarget;
	}
	size_t srcAvail = mAudioBufferAvailable(buffer);

	// In decoupled mode (e.g. netplay), hold silent until the initial
	// jitter buffer is filled so playback starts with full cushion.
	if (audioContext->prebuffering) {
		if (srcAvail < targetFill) {
			hold = true;
		} else {
			audioContext->prebuffering = false;
		}
	}

	// After running dry, wait until half of the jitter buffer has been
	// refilled before resuming. One clean gap sounds far better than a
	// burst of tiny underruns while emulation hovers at the edge.
	if (!hold && audioContext->starved && (decoupled || audioContext->jitterSamples)) {
		size_t resumeLevel = baseTarget + (size_t) (jitterSrc * 0.5);
		if (resumeLevel > targetFill) {
			resumeLevel = targetFill;
		}
		if (audioContext->sync->audioWait && resumeLevel > audioContext->sync->audioHighWater / 2) {
			resumeLevel = audioContext->sync->audioHighWater / 2;
		}
		hold = srcAvail < resumeLevel;
	}

	if (!hold && decoupled) {
		double controlSpan = jitterSrc > (double) baseTarget ? jitterSrc : (double) baseTarget;
		if (controlSpan < 1.0) {
			controlSpan = 1.0;
		}
		size_t maxFill = targetFill + (size_t) (controlSpan * 1.5);
		if (maxFill > maxHighWater) {
			maxFill = maxHighWater;
		}
		// Emergency overflow valve if emulation bursts far ahead of audio.
		if (srcAvail > maxFill && srcAvail > targetFill) {
			size_t drop = srcAvail - targetFill;
			mAudioBufferRead(buffer, NULL, drop);
			audioContext->resampler.timestamp = 0;
			srcAvail = mAudioBufferAvailable(buffer);
		}

		// Bidirectional DRC with EMA smoothing: gently speed up or slow down
		// resampling (up to +/-1.5%) to absorb clock/network drift silently.
		double error = (double) srcAvail - (double) targetFill;
		double rawSkew = (error / controlSpan) * 0.015;
		if (rawSkew > 0.015) {
			rawSkew = 0.015;
		} else if (rawSkew < -0.015) {
			rawSkew = -0.015;
		}
		audioContext->rateSkew += (rawSkew - audioContext->rateSkew) * 0.15;
		*effectiveRate *= 1.0 + audioContext->rateSkew;
	} else if (!hold && audioContext->jitterSamples) {
		double lowTarget = (double) audioContext->sync->audioHighWater - jitterSrc * 0.25;
		if (jitterSrc > 1.0 && (double) srcAvail < lowTarget) {
			double deficit = (lowTarget - (double) srcAvail) / (jitterSrc * 0.75);
			if (deficit > 1.0) {
				deficit = 1.0;
			}
			*effectiveRate *= 1.0 - 0.01 * deficit;
		}
	}
	return hold;
}

#if SDL_VERSION_ATLEAST(3, 0, 0)
static void _mSDLAudioCallback(void* context, SDL_AudioStream* stream, int additionalLen, int len) {
	UNUSED(additionalLen);
#else
static void _mSDLAudioCallback(void* context, Uint8* data, int len) {
#endif
	struct mSDLAudio* audioContext = context;
	if (!context || !audioContext->core) {
#if SDL_VERSION_ATLEAST(3, 0, 0)
		return;
#else
		memset(data, 0, len);
		return;
#endif
	}
	struct mAudioBuffer* buffer = audioContext->core->getAudioBuffer(audioContext->core);
	unsigned sampleRate = audioContext->core->audioSampleRate(audioContext->core);
	unsigned channels = audioContext->obtainedSpec.channels;
	double fauxClock = 1;
	bool hold = false;
	if (audioContext->sync && audioContext->sync->fpsTarget > 0 && audioContext->core) {
		fauxClock = mCoreCalculateFramerateRatio(audioContext->core, audioContext->sync->fpsTarget);
	}
	double effectiveRate = sampleRate / fauxClock;
	size_t periodFrames = audioContext->samples;
#if !SDL_VERSION_ATLEAST(3, 0, 0)
	if (audioContext->obtainedSpec.samples > 0) {
		periodFrames = audioContext->obtainedSpec.samples;
	}
#endif
	if (audioContext->sync) {
		mCoreSyncLockAudio(audioContext->sync);
		hold = _mSDLAudioComputeRateAndHold(audioContext, buffer, sampleRate, fauxClock, periodFrames, &effectiveRate);
	}
	if (!hold) {
		mAudioResamplerSetSource(&audioContext->resampler, buffer, effectiveRate, true);
		mAudioResamplerProcess(&audioContext->resampler);
	}
	if (audioContext->sync) {
		mCoreSyncConsumeAudio(audioContext->sync);
	}
	int gain = audioContext->muted ? 0 : audioContext->volume;
#if SDL_VERSION_ATLEAST(3, 0, 0)
	int16_t data[2048];
	size_t frameBytes = channels * sizeof(int16_t);
	while (len > 0 && !hold) {
		int thisRead = sizeof(data);
		if (len < thisRead) {
			thisRead = len;
		}
		size_t frames = mAudioBufferRead(&audioContext->buffer, data, thisRead / frameBytes);
		if (!frames) {
			break;
		}
		audioContext->starved = false;
		_mSDLApplyAudioGain(data, (int) (frames * channels), gain);
		_mSDLAudioFadeIn(audioContext, data, frames, channels);
		_mSDLAudioRemember(audioContext, data, frames, channels);
		SDL_PutAudioStreamData(stream, data, (int) (frames * frameBytes));
		len -= (int) (frames * frameBytes);
	}
	if (len > 0) {
		if (!audioContext->prebuffering && !audioContext->starved) {
			audioContext->starved = true;
			audioContext->rateSkew = 0.0;
			++audioContext->underruns;
			size_t maxFrames = len / frameBytes;
			if (maxFrames > sizeof(data) / frameBytes) {
				maxFrames = sizeof(data) / frameBytes;
			}
			size_t tail = _mSDLAudioFadeOut(audioContext, data, maxFrames, channels);
			if (tail) {
				SDL_PutAudioStreamData(stream, data, (int) (tail * frameBytes));
			}
		}
		audioContext->fadeInPos = 0;
	}
#else
	int16_t* out = (int16_t*) data;
	size_t frames = len / (2 * channels);
	size_t available = 0;
	if (!hold) {
		available = mAudioBufferRead(&audioContext->buffer, out, frames);
	}
	if (available) {
		audioContext->starved = false;
		_mSDLApplyAudioGain(out, (int) (available * channels), gain);
		_mSDLAudioFadeIn(audioContext, out, available, channels);
		_mSDLAudioRemember(audioContext, out, available, channels);
	}
	if (available < frames) {
		size_t tail = 0;
		if (!audioContext->prebuffering && !audioContext->starved) {
			audioContext->starved = true;
			audioContext->rateSkew = 0.0;
			++audioContext->underruns;
			tail = _mSDLAudioFadeOut(audioContext, out + available * channels, frames - available, channels);
		}
		memset(out + (available + tail) * channels, 0, (frames - available - tail) * channels * sizeof(int16_t));
		audioContext->fadeInPos = 0;
	}
#endif
}
