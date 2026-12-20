/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "ui-state.h"

#include <mgba/core/core.h>
#include <mgba/core/sync.h>
#include <mgba-util/vfs.h>

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace rbgba {
namespace ui {

uint32_t blendRgbaPixel(uint32_t cur, uint32_t prev) {
	uint32_t avg = (((cur & 0x00FEFEFEu) + (prev & 0x00FEFEFEu)) >> 1) + (cur & prev & 0x00010101u);
	return 0xFF000000u | avg;
}

void clearVideoLayerPlacementOffsets(AppRuntime& app) {
	app.layerGlobalOffsetX = 0;
	app.layerGlobalOffsetY = 0;
	for (int i = 0; i < kMaxAvChannels; ++i) {
		app.layerOffsetX[i] = 0;
		app.layerOffsetY[i] = 0;
	}
}

void resetAvChannelStates(AppRuntime& app) {
	for (int i = 0; i < kMaxAvChannels; ++i) {
		app.videoLayerEnabled[i] = true;
		app.audioChannelEnabled[i] = true;
	}
	clearVideoLayerPlacementOffsets(app);
}

void applyFrameSize(AppRuntime& app, int scale) {
	int clamped = std::max(1, std::min(8, scale));
	app.settings.windowScale = clamped;
	saveAppConfig(app);

#ifndef __ANDROID__
	if (app.window && !app.isKmsOrHandheld) {
		if (app.fullscreen) {
			setWindowFullscreen(app, false);
		}
		if (app.state == SESSION_RUNNING) {
			SDL_SetWindowMinimumSize(app.window, 240, 180);
		}
		int baseW = (app.gameW > 0) ? (int) app.gameW : 240;
		int baseH = (app.gameH > 0) ? (int) app.gameH : 160;
		int menuH = (app.state != SESSION_RUNNING || !app.hideMenuBar) ? 26 : 0;
		int targetW = baseW * clamped;
		int targetH = baseH * clamped + menuH;
		SDL_Rect bounds;
		if (SDL_GetDisplayUsableBounds(SDL_GetWindowDisplayIndex(app.window), &bounds) == 0) {
			targetW = std::min(targetW, bounds.w);
			targetH = std::min(targetH, bounds.h);
		}
		SDL_SetWindowSize(app.window, targetW, targetH);
	}
#endif
}

void setFrameskip(AppRuntime& app, int skip) {
	int clamped = std::max(0, std::min(10, skip));
	app.settings.frameskip = clamped;
	saveAppConfig(app);
	if (app.state == SESSION_RUNNING && app.core && !app.isNetplay && app.thread.impl) {
		mCoreThreadInterrupt(&app.thread);
		app.core->opts.frameskip = clamped;
		mCoreConfigSetIntValue(&app.core->config, "frameskip", clamped);
		app.core->reloadConfigOption(app.core, "frameskip", &app.core->config);
		mCoreThreadContinue(&app.thread);
		char msg[48];
		snprintf(msg, sizeof(msg), "Frameskip: %d", clamped);
		showOsdToast(app, msg);
	}
}

void setFpsTarget(AppRuntime& app, float fps) {
	float clamped = std::max(15.0f, std::min(240.0f, fps));
	app.settings.fpsTarget = clamped;
	saveAppConfig(app);
	if (app.state == SESSION_RUNNING && app.core && !app.isNetplay && app.thread.impl) {
		app.baseFpsTarget = clamped;
		mCoreThreadInterrupt(&app.thread);
		app.core->opts.fpsTarget = clamped;
		mCoreConfigSetFloatValue(&app.core->config, "fpsTarget", clamped);
		mCoreThreadContinue(&app.thread);
		applyFastForwardState(app, false);
		if (fabsf(clamped - kNativeGbaFps) < 0.05f) {
			showOsdToast(app, "FPS Target: Native (59.73)");
		} else {
			char msg[48];
			snprintf(msg, sizeof(msg), "FPS Target: %.0f", clamped);
			showOsdToast(app, msg);
		}
	}
}

void setAudioSync(AppRuntime& app, bool enabled) {
	app.settings.audioSync = enabled;
	saveAppConfig(app);
	if (app.state == SESSION_RUNNING && app.core && !app.isNetplay && app.thread.impl) {
		mCoreThreadInterrupt(&app.thread);
		app.core->opts.audioSync = enabled;
		mCoreConfigSetIntValue(&app.core->config, "audioSync", enabled ? 1 : 0);
		mCoreThreadContinue(&app.thread);
		applyFastForwardState(app, false);
	}
}

void setVideoSync(AppRuntime& app, bool enabled) {
	app.settings.videoSync = enabled;
	saveAppConfig(app);
	if (app.state == SESSION_RUNNING && app.core && !app.isNetplay && app.thread.impl) {
		mCoreThreadInterrupt(&app.thread);
		app.core->opts.videoSync = enabled;
		mCoreConfigSetIntValue(&app.core->config, "videoSync", enabled ? 1 : 0);
		mCoreThreadContinue(&app.thread);
		applyFastForwardState(app, false);
	}
}

bool takeScreenshotAuto(AppRuntime& app) {
#ifdef USE_PNG
	if (app.state != SESSION_RUNNING || !app.core || !app.thread.impl) {
		return false;
	}
	bool ok = false;
	mCoreThreadInterrupt(&app.thread);
	struct VDir* dir = app.core->dirs.screenshot;
	bool ownedDir = false;
	if (!dir && !app.settings.screenshotPath.empty()) {
		dir = VDirOpen(app.settings.screenshotPath.c_str());
		ownedDir = (dir != nullptr);
	}
	if (!dir && !app.settings.lastRomDir.empty()) {
		dir = VDirOpen(app.settings.lastRomDir.c_str());
		ownedDir = (dir != nullptr);
	}
	const char* base = app.core->dirs.baseName[0]
	    ? app.core->dirs.baseName
	    : (app.activeRomName.empty() ? "rbgba" : app.activeRomName.c_str());
	struct VFile* vf = dir ? VDirFindNextAvailable(dir, base, "-", ".png", O_CREAT | O_TRUNC | O_WRONLY) : nullptr;
	if (vf) {
		ok = mCoreTakeScreenshotVF(app.core, vf);
		vf->close(vf);
	}
	if (ownedDir && dir) {
		dir->close(dir);
	}
	mCoreThreadContinue(&app.thread);

	showOsdToast(app, ok ? "Screenshot saved" : "Failed to take screenshot", !ok);
	return ok;
#else
	(void) app;
	return false;
#endif
}

bool takeScreenshotToFile(AppRuntime& app, const std::string& path) {
#ifdef USE_PNG
	if (app.state != SESSION_RUNNING || !app.core || !app.thread.impl || path.empty()) {
		return false;
	}
	struct VFile* vf = VFileOpen(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
	if (!vf) {
		showOsdToast(app, "Failed to save screenshot: " + basenameOf(path), true);
		return false;
	}
	mCoreThreadInterrupt(&app.thread);
	bool ok = mCoreTakeScreenshotVF(app.core, vf);
	vf->close(vf);
	mCoreThreadContinue(&app.thread);

	showOsdToast(app, ok ? ("Saved screenshot: " + basenameOf(path)) : ("Failed to save screenshot: " + basenameOf(path)), !ok);
	return ok;
#else
	(void) app;
	(void) path;
	return false;
#endif
}

bool setScreenshotDirectory(AppRuntime& app, const std::string& dirPath) {
	std::string trimmed = trimStr(dirPath);
	if (trimmed.empty()) {
		app.settings.screenshotPath.clear();
		saveAppConfig(app);
		if (app.state == SESSION_RUNNING && app.core && app.thread.impl) {
			mCoreThreadInterrupt(&app.thread);
			if (app.core->dirs.screenshot && app.core->dirs.screenshot != app.core->dirs.base) {
				app.core->dirs.screenshot->close(app.core->dirs.screenshot);
			}
			app.core->dirs.screenshot = app.core->dirs.base;
			mCoreThreadContinue(&app.thread);
			showOsdToast(app, "Screenshot folder reset to ROM folder");
		}
		return true;
	}

	struct VDir* dir = VDirOpen(trimmed.c_str());
	if (!dir && VDirCreate(trimmed.c_str())) {
		dir = VDirOpen(trimmed.c_str());
	}
	if (!dir) {
		if (app.state == SESSION_RUNNING) {
			showOsdToast(app, "Invalid screenshot folder: " + trimmed, true);
		} else {
			setErrorBanner(app, "Invalid screenshot folder: " + trimmed);
		}
		return false;
	}

	app.settings.screenshotPath = trimmed;
	saveAppConfig(app);
	if (app.state == SESSION_RUNNING && app.core && app.thread.impl) {
		mCoreThreadInterrupt(&app.thread);
		if (app.core->dirs.screenshot && app.core->dirs.screenshot != app.core->dirs.base) {
			app.core->dirs.screenshot->close(app.core->dirs.screenshot);
		}
		app.core->dirs.screenshot = dir;
		mCoreThreadContinue(&app.thread);
		showOsdToast(app, "Screenshot folder: " + basenameOf(trimmed));
	} else {
		dir->close(dir);
	}
	return true;
}

static void applyVideoLayerToRenderCores(AppRuntime& app, size_t id, bool enable) {
	if (app.core && app.core->enableVideoLayer) {
		app.core->enableVideoLayer(app.core, id, enable);
	}
	if (app.secondary && app.secondary->enableVideoLayer) {
		app.secondary->enableVideoLayer(app.secondary, id, enable);
	}
	if (app.isNetplay && app.netplayCtxInit &&
	    app.netplayCtx.localPlayer >= 0 && app.netplayCtx.localPlayer < mCORE_NETPLAY_MAX_PLAYERS) {
		struct mCore* raCore = app.raCores[app.netplayCtx.localPlayer];
		if (raCore && raCore->enableVideoLayer) {
			raCore->enableVideoLayer(raCore, id, enable);
		}
	}
}

static void applyLayerOffsetToRenderCores(AppRuntime& app, size_t id, int32_t x, int32_t y) {
	if (app.core && app.core->adjustVideoLayer) {
		app.core->adjustVideoLayer(app.core, id, x, y);
	}
	if (app.secondary && app.secondary->adjustVideoLayer) {
		app.secondary->adjustVideoLayer(app.secondary, id, x, y);
	}
	if (app.isNetplay && app.netplayCtxInit &&
	    app.netplayCtx.localPlayer >= 0 && app.netplayCtx.localPlayer < mCORE_NETPLAY_MAX_PLAYERS) {
		struct mCore* raCore = app.raCores[app.netplayCtx.localPlayer];
		if (raCore && raCore->adjustVideoLayer) {
			raCore->adjustVideoLayer(raCore, id, x, y);
		}
	}
}

void setVideoLayerEnabled(AppRuntime& app, size_t layerIdx, bool enabled) {
	if (app.state != SESSION_RUNNING || !app.core || !app.thread.impl || layerIdx >= (size_t) kMaxAvChannels) {
		return;
	}
	const struct mCoreChannelInfo* layers = nullptr;
	size_t n = app.core->listVideoLayers ? app.core->listVideoLayers(app.core, &layers) : 0;
	if (layerIdx >= n || !layers) {
		return;
	}
	app.videoLayerEnabled[layerIdx] = enabled;
	mCoreThreadInterrupt(&app.thread);
	applyVideoLayerToRenderCores(app, layers[layerIdx].id, enabled);
	mCoreThreadContinue(&app.thread);
}

void resetAllVideoLayers(AppRuntime& app) {
	if (app.state != SESSION_RUNNING || !app.core || !app.thread.impl) {
		return;
	}
	const struct mCoreChannelInfo* layers = nullptr;
	size_t n = app.core->listVideoLayers ? app.core->listVideoLayers(app.core, &layers) : 0;
	mCoreThreadInterrupt(&app.thread);
	for (size_t i = 0; i < n && i < (size_t) kMaxAvChannels; ++i) {
		app.videoLayerEnabled[i] = true;
		if (layers) {
			applyVideoLayerToRenderCores(app, layers[i].id, true);
		}
	}
	mCoreThreadContinue(&app.thread);
}

void setAudioChannelEnabled(AppRuntime& app, size_t chIdx, bool enabled) {
	if (app.state != SESSION_RUNNING || !app.core || !app.thread.impl || chIdx >= (size_t) kMaxAvChannels) {
		return;
	}
	const struct mCoreChannelInfo* channels = nullptr;
	size_t n = app.core->listAudioChannels ? app.core->listAudioChannels(app.core, &channels) : 0;
	if (chIdx >= n || !channels) {
		return;
	}
	app.audioChannelEnabled[chIdx] = enabled;
	mCoreThreadInterrupt(&app.thread);
	if (app.core->enableAudioChannel) {
		app.core->enableAudioChannel(app.core, channels[chIdx].id, enabled);
	}
	mCoreThreadContinue(&app.thread);
}

void resetAllAudioChannels(AppRuntime& app) {
	if (app.state != SESSION_RUNNING || !app.core || !app.thread.impl) {
		return;
	}
	const struct mCoreChannelInfo* channels = nullptr;
	size_t n = app.core->listAudioChannels ? app.core->listAudioChannels(app.core, &channels) : 0;
	mCoreThreadInterrupt(&app.thread);
	for (size_t i = 0; i < n && i < (size_t) kMaxAvChannels; ++i) {
		app.audioChannelEnabled[i] = true;
		if (channels && app.core->enableAudioChannel) {
			app.core->enableAudioChannel(app.core, channels[i].id, true);
		}
	}
	mCoreThreadContinue(&app.thread);
}

void applyVideoLayerPlacement(AppRuntime& app, int layerIdx) {
	if (app.state != SESSION_RUNNING || !app.core || !app.thread.impl) {
		return;
	}
	const struct mCoreChannelInfo* layers = nullptr;
	size_t n = app.core->listVideoLayers ? app.core->listVideoLayers(app.core, &layers) : 0;
	if (!layers || n == 0) {
		return;
	}
	mCoreThreadInterrupt(&app.thread);
	if (layerIdx < 0) {
		for (size_t i = 0; i < n && i < (size_t) kMaxAvChannels; ++i) {
			applyLayerOffsetToRenderCores(app, layers[i].id,
			                              app.layerGlobalOffsetX + app.layerOffsetX[i],
			                              app.layerGlobalOffsetY + app.layerOffsetY[i]);
		}
	} else if ((size_t) layerIdx < n && layerIdx < kMaxAvChannels) {
		applyLayerOffsetToRenderCores(app, layers[layerIdx].id,
		                              app.layerGlobalOffsetX + app.layerOffsetX[layerIdx],
		                              app.layerGlobalOffsetY + app.layerOffsetY[layerIdx]);
	}
	mCoreThreadContinue(&app.thread);
}

void resetVideoLayerPlacement(AppRuntime& app) {
	clearVideoLayerPlacementOffsets(app);
	applyVideoLayerPlacement(app, -1);
}

void renderLayerPlacementWindow(AppRuntime& app) {
	if (!app.showLayerPlacementWindow || app.state != SESSION_RUNNING || !app.core) {
		return;
	}
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowSize(ImVec2(std::min(460.0f, vp->WorkSize.x * 0.9f), 0.0f), ImGuiCond_Appearing);
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	if (ImGui::Begin("Adjust Layer Placement", &app.showLayerPlacementWindow, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
		bool globalChanged = false;
		ImGui::SetNextItemWidth(140.0f);
		if (ImGui::SliderInt("Global X", &app.layerGlobalOffsetX, -128, 127)) {
			globalChanged = true;
		}
		ImGui::SameLine();
		ImGui::SetNextItemWidth(140.0f);
		if (ImGui::SliderInt("Global Y", &app.layerGlobalOffsetY, -128, 127)) {
			globalChanged = true;
		}
		if (globalChanged) {
			applyVideoLayerPlacement(app, -1);
		}

		ImGui::Separator();
		const struct mCoreChannelInfo* layers = nullptr;
		size_t n = app.core->listVideoLayers ? app.core->listVideoLayers(app.core, &layers) : 0;
		if (layers && n > 0 && ImGui::BeginTable("LayerPlacementTable", 3, ImGuiTableFlags_SizingStretchProp)) {
			ImGui::TableSetupColumn("Layer", ImGuiTableColumnFlags_WidthFixed, 110.0f);
			ImGui::TableSetupColumn("X Offset", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Y Offset", ImGuiTableColumnFlags_WidthStretch);
			for (size_t i = 0; i < n && i < (size_t) kMaxAvChannels; ++i) {
				ImGui::PushID((int) i);
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::AlignTextToFramePadding();
				ImGui::TextUnformatted(layers[i].visibleName ? layers[i].visibleName : "Layer");
				bool rowChanged = false;
				ImGui::TableNextColumn();
				ImGui::SetNextItemWidth(-1.0f);
				if (ImGui::SliderInt("##x", &app.layerOffsetX[i], -128, 127)) {
					rowChanged = true;
				}
				ImGui::TableNextColumn();
				ImGui::SetNextItemWidth(-1.0f);
				if (ImGui::SliderInt("##y", &app.layerOffsetY[i], -128, 127)) {
					rowChanged = true;
				}
				if (rowChanged) {
					applyVideoLayerPlacement(app, (int) i);
				}
				ImGui::PopID();
			}
			ImGui::EndTable();
		}

		ImGui::Spacing();
		if (ImGui::Button("Reset All", ImVec2(110.0f, 0.0f))) {
			resetVideoLayerPlacement(app);
		}
		ImGui::SameLine();
		if (ImGui::Button("Close", ImVec2(110.0f, 0.0f))) {
			app.showLayerPlacementWindow = false;
		}
	}
	ImGui::End();
}

} // namespace ui
} // namespace rbgba
