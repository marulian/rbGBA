/* Copyright (c) 2013-2015 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "main.h"

#include <mgba/core/core.h>
#include <mgba/core/thread.h>
#include <mgba/core/version.h>

static bool mSDLSWInit(struct mSDLRenderer* renderer);
static void mSDLSWRunloop(struct mSDLRenderer* renderer, void* user);
static void mSDLSWDeinit(struct mSDLRenderer* renderer);

void mSDLSWCreate(struct mSDLRenderer* renderer) {
	renderer->init = mSDLSWInit;
	renderer->deinit = mSDLSWDeinit;
	renderer->runloop = mSDLSWRunloop;
}

bool mSDLSWInit(struct mSDLRenderer* renderer) {
	unsigned width, height;
	renderer->core->baseVideoSize(renderer->core, &width, &height);
#if SDL_VERSION_ATLEAST(3, 0, 0)
	renderer->window = SDL_CreateWindow("rbGBA", renderer->viewportWidth, renderer->viewportHeight, SDL_WINDOW_FULLSCREEN * renderer->player.fullscreen);
	renderer->sdlRenderer = SDL_CreateRenderer(renderer->window, NULL);
	SDL_SetRenderVSync(renderer->sdlRenderer, 1);
#else
	renderer->window = SDL_CreateWindow("rbGBA", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, renderer->viewportWidth, renderer->viewportHeight, SDL_WINDOW_FULLSCREEN_DESKTOP * renderer->player.fullscreen);
	renderer->sdlRenderer = SDL_CreateRenderer(renderer->window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
#endif
	SDL_GetWindowSize(renderer->window, &renderer->viewportWidth, &renderer->viewportHeight);
	renderer->player.window = renderer->window;
#ifdef COLOR_16_BIT
#ifdef COLOR_5_6_5
	renderer->sdlTex = SDL_CreateTexture(renderer->sdlRenderer, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, width, height);
#else
	renderer->sdlTex = SDL_CreateTexture(renderer->sdlRenderer, SDL_PIXELFORMAT_ABGR1555, SDL_TEXTUREACCESS_STREAMING, width, height);
#endif
#else
	renderer->sdlTex = SDL_CreateTexture(renderer->sdlRenderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, width, height);
#endif

	if (renderer->core->opts.runAheadFrames > 0 || renderer->useNetplay) {
		renderer->outputBuffer = malloc(width * height * BYTES_PER_PIXEL);
		memset(renderer->outputBuffer, 0, width * height * BYTES_PER_PIXEL);
		renderer->outputBufferStride = width;
		renderer->ownOutputBuffer = true;
	} else {
		int stride;
		SDL_LockTexture(renderer->sdlTex, 0, (void**) &renderer->outputBuffer, &stride);
		renderer->outputBufferStride = stride / BYTES_PER_PIXEL;
		renderer->ownOutputBuffer = false;
	}
	renderer->core->setVideoBuffer(renderer->core, renderer->outputBuffer, renderer->outputBufferStride);

	return true;
}

void mSDLSWRunloop(struct mSDLRenderer* renderer, void* user) {
	struct mCoreThread* context = user;
	SDL_Event event;

	while (mCoreThreadIsActive(context)) {
		while (SDL_PollEvent(&event)) {
			mSDLHandleEvent(context, &renderer->player, &event);
		}

		if (mCoreSyncWaitFrameStart(&context->impl->sync)) {
			if (renderer->ownOutputBuffer) {
				unsigned width, height;
				renderer->core->baseVideoSize(renderer->core, &width, &height);
				void* pixels = NULL;
				int stride = 0;
				if (SDL_LockTexture(renderer->sdlTex, 0, &pixels, &stride) == 0 && pixels) {
					size_t rowBytes = width * BYTES_PER_PIXEL;
					const uint8_t* src = (const uint8_t*) renderer->outputBuffer;
					uint8_t* dst = (uint8_t*) pixels;
					unsigned y;
					for (y = 0; y < height; ++y) {
						memcpy(dst, src, rowBytes);
						src += renderer->outputBufferStride * BYTES_PER_PIXEL;
						dst += stride;
					}
					SDL_UnlockTexture(renderer->sdlTex);
				}
			} else {
				SDL_UnlockTexture(renderer->sdlTex);
			}
			SDL_RenderCopy(renderer->sdlRenderer, renderer->sdlTex, 0, 0);
			SDL_RenderPresent(renderer->sdlRenderer);
			if (!renderer->ownOutputBuffer) {
				int stride;
				SDL_LockTexture(renderer->sdlTex, 0, (void**) &renderer->outputBuffer, &stride);
				renderer->outputBufferStride = stride / BYTES_PER_PIXEL;
				mCoreThreadSetVideoBuffer(context, renderer->outputBuffer, renderer->outputBufferStride);
			}
		}
		mCoreSyncWaitFrameEnd(&context->impl->sync);
	}
}

void mSDLSWDeinit(struct mSDLRenderer* renderer) {
	if (renderer->ownOutputBuffer) {
		free(renderer->outputBuffer);
		renderer->outputBuffer = NULL;
		renderer->ownOutputBuffer = false;
	}
}
