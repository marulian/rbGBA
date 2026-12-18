/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "ui-state.h"

#include "imgui.h"

#include <cstdio>

namespace rbgba {
namespace ui {

void renderMainMenuBar(AppRuntime& app) {
	if (!ImGui::BeginMainMenuBar()) {
		return;
	}
	if (ImGui::BeginMenu("File")) {
		if (app.state == SESSION_IDLE) {
			if (ImGui::MenuItem("Open & Play ROM...")) {
				requestFilePick(app, DIALOG_ALL_ROMS, TARGET_OPEN_AND_PLAY, 0, app.settings.lastRomDir);
			}
		} else if (app.state == SESSION_RUNNING) {
			if (ImGui::MenuItem("Reset Game", nullptr, false, !app.isNetplay)) {
				mCoreThreadReset(&app.thread);
			}
			if (ImGui::MenuItem(app.isNetplay ? "Disconnect & Return to Launcher" : "Stop & Return to Launcher")) {
				stopSession(app, false);
			}
		}
		ImGui::Separator();
		if (ImGui::MenuItem("Exit", "Alt+F4")) {
			app.running = false;
		}
		ImGui::EndMenu();
	}

	if (app.state == SESSION_RUNNING && ImGui::BeginMenu("Emulation")) {
		bool paused = mCoreThreadIsPaused(&app.thread);
		if (ImGui::MenuItem(paused ? "Resume" : "Pause", nullptr, paused, !app.isNetplay)) {
			mCoreThreadTogglePause(&app.thread);
		}
		if (ImGui::BeginMenu("Run-Ahead")) {
			if (app.isNetplay) {
				ImGui::MenuItem("Configured at netplay launch", nullptr, false, false);
			} else {
				for (int f = 0; f <= mCORE_RUNAHEAD_MAX_FRAMES; ++f) {
					char lbl[32];
					snprintf(lbl, sizeof(lbl), f == 0 ? "Off (0 frames)" : "%d frames", f);
					if (ImGui::MenuItem(lbl, nullptr, app.settings.runAheadFrames == f)) {
						app.settings.runAheadFrames = f;
						saveAppConfig(app);
					}
				}
			}
			ImGui::EndMenu();
		}
		ImGui::EndMenu();
	}

	if (ImGui::BeginMenu("Video")) {
		bool fs = app.fullscreen;
		if (ImGui::MenuItem("Fullscreen", "Alt+Enter", &fs)) {
			setWindowFullscreen(app, fs);
			saveAppConfig(app);
		}
		if (ImGui::MenuItem("Lock Aspect Ratio", nullptr, &app.settings.lockAspectRatio)) {
			saveAppConfig(app);
		}
		if (ImGui::MenuItem("Integer Scaling", nullptr, &app.settings.integerScaling)) {
			saveAppConfig(app);
		}
		if (ImGui::MenuItem("Bilinear Filtering", nullptr, &app.settings.linearFilter)) {
			saveAppConfig(app);
		}
		if (ImGui::MenuItem("Show HUD Overlay", "F3", &app.settings.showHud)) {
			saveAppConfig(app);
		}
		if (ImGui::MenuItem("On-Screen Touch Controls", nullptr, &app.settings.showTouchControls)) {
			saveAppConfig(app);
		}
		if (app.settings.showTouchControls &&
		    ImGui::MenuItem("Auto-Hide Touch on Gamepad", nullptr, &app.settings.autoHideTouchWithGamepad)) {
			saveAppConfig(app);
		}
		ImGui::EndMenu();
	}

	if (ImGui::BeginMenu("Audio")) {
		if (ImGui::MenuItem("Mute", nullptr, &app.settings.muted)) {
			applyAudioVolume(app);
			saveAppConfig(app);
		}
		int vol = app.settings.volume;
		if (ImGui::SliderInt("Volume", &vol, 0, 100, "%d%%")) {
			app.settings.volume = vol;
			applyAudioVolume(app);
		}
		if (ImGui::IsItemDeactivatedAfterEdit()) {
			saveAppConfig(app);
		}
		ImGui::EndMenu();
	}

	if (ImGui::BeginMenu("Controls")) {
		if (ImGui::MenuItem("Configure Controls...", nullptr, &app.showControlsWindow)) {
			if (!app.showControlsWindow) {
				rbgba::cancelCapture(app.inputCapture);
			}
		}
		ImGui::Separator();
		if (ImGui::BeginMenu("Input Source")) {
			if (ImGui::MenuItem("Keyboard + Controller", nullptr, app.settings.input.sourceMode == rbgba::INPUT_SOURCE_BOTH)) {
				app.settings.input.sourceMode = rbgba::INPUT_SOURCE_BOTH;
				saveAppConfig(app);
			}
			if (ImGui::MenuItem("Controller Only", nullptr, app.settings.input.sourceMode == rbgba::INPUT_SOURCE_CONTROLLER_ONLY)) {
				app.settings.input.sourceMode = rbgba::INPUT_SOURCE_CONTROLLER_ONLY;
				saveAppConfig(app);
			}
			if (ImGui::MenuItem("Keyboard Only", nullptr, app.settings.input.sourceMode == rbgba::INPUT_SOURCE_KEYBOARD_ONLY)) {
				app.settings.input.sourceMode = rbgba::INPUT_SOURCE_KEYBOARD_ONLY;
				saveAppConfig(app);
			}
			ImGui::EndMenu();
		}
		if (ImGui::MenuItem("Left Analog Stick -> D-Pad", nullptr, &app.settings.input.leftStickAsDpad)) {
			saveAppConfig(app);
		}
		if (ImGui::MenuItem("Reset Controls to Defaults")) {
			rbgba::cancelCapture(app.inputCapture);
			rbgba::initDefaultInputConfig(app.settings.input);
			app.inputCapture.feedback = "Controls reset to defaults.";
			app.inputCapture.feedbackIsWarning = false;
			saveAppConfig(app);
		}
		ImGui::EndMenu();
	}

	ImGui::EndMainMenuBar();
}

} // namespace ui
} // namespace rbgba
