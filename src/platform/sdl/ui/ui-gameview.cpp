/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "ui-state.h"

#include "imgui.h"

#include <algorithm>
#include <cstdint>

namespace rbgba {
namespace ui {

static void renderTouchControlsOverlay(AppRuntime& app) {
	app.touchKeys = 0;
	if (!app.settings.showTouchControls) {
		return;
	}
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	float minDim = std::min(vp->WorkSize.x, vp->WorkSize.y);
	float pad = std::max(10.0f, minDim * 0.02f);
	float btnSize = std::max(40.0f, std::min(72.0f, minDim * 0.105f));
	bool hasGamepad = SDL_JoystickListSize(&app.events.joysticks) > 0;
	bool showPadButtons = !(app.settings.autoHideTouchWithGamepad && hasGamepad);
	ImGuiWindowFlags ovFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
	                           ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
	                           ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove;

	ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.05f, 0.06f, 0.08f, 0.35f));
	ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.28f, 0.38f, 0.65f));
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.30f, 0.42f, 0.60f, 0.75f));
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.38f, 0.58f, 0.88f, 0.90f));

	// Top-left Menu toggle button (for fullscreen/touch devices without F1)
	if (app.fullscreen || app.hideMenuBar) {
		ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 12.0f, vp->WorkPos.y + 12.0f), ImGuiCond_Always, ImVec2(0.0f, 0.0f));
		if (ImGui::Begin("TouchMenuBtn", nullptr, ovFlags)) {
			bool menuShown = app.fullscreen ? app.showMenuInFullscreen : !app.hideMenuBar;
			if (ImGui::Button(menuShown ? "Hide Menu" : "Menu")) {
				if (app.fullscreen) {
					app.showMenuInFullscreen = !app.showMenuInFullscreen;
				} else {
					app.hideMenuBar = false;
				}
			}
		}
		ImGui::End();
	}

	if (!showPadButtons) {
		ImGui::PopStyleColor(4);
		return;
	}

	// Left side: L shoulder + D-Pad
	ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + pad, vp->WorkPos.y + vp->WorkSize.y - pad), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
	if (ImGui::Begin("TouchDPad", nullptr, ovFlags)) {
		ImGui::Button("L##touchL", ImVec2(btnSize * 1.4f, btnSize * 0.65f));
		if (ImGui::IsItemActive()) app.touchKeys |= (1u << GBA_KEY_L);

		ImGui::Dummy(ImVec2(btnSize, 2.0f));
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + btnSize + 4.0f);
		ImGui::Button("^##touchUp", ImVec2(btnSize, btnSize));
		if (ImGui::IsItemActive()) app.touchKeys |= (1u << GBA_KEY_UP);

		ImGui::Button("<##touchLeft", ImVec2(btnSize, btnSize));
		if (ImGui::IsItemActive()) app.touchKeys |= (1u << GBA_KEY_LEFT);
		ImGui::SameLine(0.0f, btnSize + 8.0f);
		ImGui::Button(">##touchRight", ImVec2(btnSize, btnSize));
		if (ImGui::IsItemActive()) app.touchKeys |= (1u << GBA_KEY_RIGHT);

		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + btnSize + 4.0f);
		ImGui::Button("v##touchDown", ImVec2(btnSize, btnSize));
		if (ImGui::IsItemActive()) app.touchKeys |= (1u << GBA_KEY_DOWN);
	}
	ImGui::End();

	// Right side: R shoulder + A / B + Start / Select
	ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - pad, vp->WorkPos.y + vp->WorkSize.y - pad), ImGuiCond_Always, ImVec2(1.0f, 1.0f));
	if (ImGui::Begin("TouchButtons", nullptr, ovFlags)) {
		float rightAlign = ImGui::GetCursorPosX() + btnSize * 0.7f;
		ImGui::SetCursorPosX(rightAlign);
		ImGui::Button("R##touchR", ImVec2(btnSize * 1.4f, btnSize * 0.65f));
		if (ImGui::IsItemActive()) app.touchKeys |= (1u << GBA_KEY_R);

		ImGui::Dummy(ImVec2(btnSize, 8.0f));
		ImGui::Button("B##touchB", ImVec2(btnSize * 1.1f, btnSize * 1.1f));
		if (ImGui::IsItemActive()) app.touchKeys |= (1u << GBA_KEY_B);
		ImGui::SameLine(0.0f, 12.0f);
		ImGui::Button("A##touchA", ImVec2(btnSize * 1.1f, btnSize * 1.1f));
		if (ImGui::IsItemActive()) app.touchKeys |= (1u << GBA_KEY_A);

		ImGui::Dummy(ImVec2(btnSize, 6.0f));
		ImGui::Button("SEL##touchSel", ImVec2(btnSize * 1.05f, btnSize * 0.6f));
		if (ImGui::IsItemActive()) app.touchKeys |= (1u << GBA_KEY_SELECT);
		ImGui::SameLine(0.0f, 10.0f);
		ImGui::Button("START##touchStart", ImVec2(btnSize * 1.15f, btnSize * 0.6f));
		if (ImGui::IsItemActive()) app.touchKeys |= (1u << GBA_KEY_START);
	}
	ImGui::End();

	ImGui::PopStyleColor(4);
}

void renderGameView(AppRuntime& app) {
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowPos(vp->WorkPos);
	ImGui::SetNextWindowSize(vp->WorkSize);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 1.0f));
	ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;

	ImGui::Begin("GameViewport", nullptr, flags);

	bool useShader = isShaderPipelineActive(app) && app.shader.frameUploaded;
	int srcW = useShader ? app.shader.srcW : app.texW;
	int srcH = useShader ? app.shader.srcH : app.texH;
	if ((useShader || app.gameTex) && srcW > 0 && srcH > 0) {
		ImVec2 avail = ImGui::GetContentRegionAvail();
		float maxW = avail.x;
		float maxH = avail.y;
		if (app.settings.lockFrameSize && app.settings.windowScale > 0) {
			maxW = std::min(avail.x, (float) (srcW * app.settings.windowScale));
			maxH = std::min(avail.y, (float) (srcH * app.settings.windowScale));
		}
		float drawW = maxW;
		float drawH = maxH;
		if (app.settings.integerScaling) {
			int scaleX = std::max(1, (int) (maxW / (float) srcW));
			int scaleY = std::max(1, (int) (maxH / (float) srcH));
			int scale = std::min(scaleX, scaleY);
			drawW = (float) (srcW * scale);
			drawH = (float) (srcH * scale);
		} else if (app.settings.lockAspectRatio) {
			float scale = std::min(maxW / (float) srcW, maxH / (float) srcH);
			drawW = (float) srcW * scale;
			drawH = (float) srcH * scale;
		}
		float offX = std::max(0.0f, (avail.x - drawW) * 0.5f);
		float offY = std::max(0.0f, (avail.y - drawH) * 0.5f);
		ImGui::SetCursorPos(ImVec2(offX, offY));
		if (useShader) {
			const ImGuiIO& io = ImGui::GetIO();
			int targetW = std::max(1, (int) (drawW * io.DisplayFramebufferScale.x + 0.5f));
			int targetH = std::max(1, (int) (drawH * io.DisplayFramebufferScale.y + 0.5f));
			GLuint outTex = renderShaderPipelineFrame(app, targetW, targetH);
			ImGui::Image((ImTextureID) (intptr_t) outTex, ImVec2(drawW, drawH), ImVec2(0.0f, 1.0f), ImVec2(1.0f, 0.0f));
		} else {
			glBindTexture(GL_TEXTURE_2D, app.gameTex);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, app.settings.linearFilter ? GL_LINEAR : GL_NEAREST);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, app.settings.linearFilter ? GL_LINEAR : GL_NEAREST);
			ImGui::Image((ImTextureID) (intptr_t) app.gameTex, ImVec2(drawW, drawH));
		}
	}

	ImGui::End();
	ImGui::PopStyleColor();
	ImGui::PopStyleVar(2);

	if (app.settings.showHud) {
		ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - 12.0f, vp->WorkPos.y + 12.0f), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
		ImGui::SetNextWindowBgAlpha(0.72f);
		ImGuiWindowFlags hudFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove;
		if (ImGui::Begin("HudOverlay", nullptr, hudFlags)) {
			if (app.isNetplay) {
				bool desynced = app.netplayCtx.desyncCount > 0;
				ImGui::Text("P%d/%d | Frame %u | RB: %llu",
				            app.netplayCtx.localPlayer + 1,
				            app.netplayCtx.numPlayers,
				            app.netplayCtx.multi.frame,
				            (unsigned long long) app.netplayCtx.rollbackCount);
				ImGui::SameLine();
				if (desynced) {
					ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "| DESYNC (%llu)", (unsigned long long) app.netplayCtx.desyncCount);
				} else {
					ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.45f, 1.0f), "| Sync: OK");
				}
				if (app.netplayCtx.raInitialized) {
					ImGui::SameLine();
					ImGui::Text("| RA: %df", app.netplayCtx.config.runAheadFrames);
				}
				if (app.audio.underruns) {
					ImGui::SameLine();
					ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "| Audio gaps: %u", app.audio.underruns);
				}
			} else {
				ImGui::Text("%.1f FPS", ImGui::GetIO().Framerate);
				if (app.core && app.core->opts.runAheadFrames > 0) {
					ImGui::SameLine();
					ImGui::Text("| RA: %df", app.core->opts.runAheadFrames);
				}
				if (mCoreThreadIsPaused(&app.thread)) {
					ImGui::SameLine();
					ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.25f, 1.0f), "| PAUSED");
				}
				if (app.fastForwardHeld || app.fastForwardToggled) {
					ImGui::SameLine();
					if (app.settings.fastForwardRatio > 0.0f) {
						ImGui::TextColored(ImVec4(0.40f, 0.85f, 1.0f, 1.0f), "| FF %.0fx", app.settings.fastForwardRatio);
					} else {
						ImGui::TextColored(ImVec4(0.40f, 0.85f, 1.0f, 1.0f), "| FF");
					}
				}
				if (app.rewindingHeld) {
					ImGui::SameLine();
					ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.95f, 1.0f), "| REWIND");
				}
				if (hasAnyAutofireEnabled(app)) {
					ImGui::SameLine();
					ImGui::TextColored(ImVec4(0.55f, 0.95f, 0.55f, 1.0f), "| AF");
				}
			}
			if (isEffectivelyMuted(app)) {
				ImGui::SameLine();
				ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.45f, 1.0f), "| MUTE");
			}
		}
		ImGui::End();
	}

	if (!app.osdToast.empty() && SDL_GetTicks() < app.osdToastUntilMs) {
		ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 12.0f, vp->WorkPos.y + vp->WorkSize.y - 12.0f), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
		ImGui::SetNextWindowBgAlpha(0.78f);
		ImGuiWindowFlags toastFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
		                              ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
		                              ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove;
		if (ImGui::Begin("OsdToast", nullptr, toastFlags)) {
			if (app.osdToastIsError) {
				ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.45f, 1.0f), "%s", app.osdToast.c_str());
			} else {
				ImGui::TextUnformatted(app.osdToast.c_str());
			}
		}
		ImGui::End();
	}

	renderTouchControlsOverlay(app);
}

} // namespace ui
} // namespace rbgba
