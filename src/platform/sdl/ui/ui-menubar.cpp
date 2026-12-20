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

static void openOrPlayRecentRom(AppRuntime& app, const std::string& path) {
	if (path.empty()) {
		return;
	}
	if (app.state == SESSION_RUNNING) {
		stopSession(app, false);
	}
	if (app.state == SESSION_IDLE) {
		startSinglePlayer(app, path, nullptr);
	}
}

void renderMainMenuBar(AppRuntime& app) {
	if (!ImGui::BeginMainMenuBar()) {
		return;
	}
	bool running = (app.state == SESSION_RUNNING && app.core != nullptr);
	bool singlePlayerRunning = (running && !app.isNetplay);
	bool isGbaRunning = (singlePlayerRunning && app.core->platform(app.core) == mPLATFORM_GBA);

	if (ImGui::BeginMenu("File")) {
		if (ImGui::MenuItem("Open & Play ROM...", nullptr, false, app.state != SESSION_NETPLAY_CONNECTING)) {
			requestOpenFile(app, DIALOG_ALL_ROMS, app.settings.lastRomDir, "Open ROM",
			                [](AppRuntime& a, const std::string& picked) {
				                openOrPlayRecentRom(a, picked);
			                });
		}

		if (ImGui::BeginMenu("Recent ROMs")) {
			if (app.settings.recentRoms.empty()) {
				ImGui::MenuItem("(Empty)", nullptr, false, false);
			} else {
				for (size_t i = 0; i < app.settings.recentRoms.size(); ++i) {
					const std::string& r = app.settings.recentRoms[i];
					std::string label = basenameOf(r) + "##menuRec" + std::to_string(i);
					bool active = (running && app.activeRomPath == r);
					if (ImGui::MenuItem(label.c_str(), nullptr, active, app.state != SESSION_NETPLAY_CONNECTING)) {
						openOrPlayRecentRom(app, r);
					}
					if (ImGui::IsItemHovered()) {
						ImGui::SetTooltip("%s", r.c_str());
					}
				}
				ImGui::Separator();
				if (ImGui::MenuItem("Clear Recent ROMs")) {
					app.settings.recentRoms.clear();
					saveAppConfig(app);
				}
			}
			ImGui::EndMenu();
		}

#ifdef M_CORE_GBA
		if (ImGui::MenuItem("Boot BIOS", nullptr, false, app.state != SESSION_NETPLAY_CONNECTING)) {
			if (!app.settings.biosPath.empty()) {
				startBiosSession(app, app.settings.biosPath);
			} else {
				requestOpenFile(app, DIALOG_BIOS, app.settings.lastRomDir, "Select GBA BIOS",
				                [](AppRuntime& a, const std::string& picked) {
					                startBiosSession(a, picked);
				                });
			}
		}
#endif

		ImGui::Separator();

		if (ImGui::BeginMenu("Save Games", singlePlayerRunning)) {
			std::string saveDir = app.settings.savegamePath.empty() ? app.settings.lastRomDir : app.settings.savegamePath;
			if (ImGui::MenuItem("Load Alternate Save...")) {
				requestOpenFile(app, DIALOG_SAVEGAME, saveDir, "Load Alternate Save",
				                [](AppRuntime& a, const std::string& picked) {
					                loadAlternateSaveFile(a, picked, false);
				                });
			}
			if (ImGui::MenuItem("Load Temporary Save...")) {
				requestOpenFile(app, DIALOG_SAVEGAME, saveDir, "Load Temporary Save",
				                [](AppRuntime& a, const std::string& picked) {
					                loadAlternateSaveFile(a, picked, true);
				                });
			}
#ifdef M_CORE_GBA
			ImGui::Separator();
			if (ImGui::MenuItem("Import GameShark Save...", nullptr, false, isGbaRunning)) {
				requestOpenFile(app, DIALOG_SHARKPORT, saveDir, "Import GameShark Save",
				                [](AppRuntime& a, const std::string& picked) {
					                importSharkportFile(a, picked);
				                });
			}
			if (ImGui::MenuItem("Export GameShark Save...", nullptr, false, isGbaRunning)) {
				std::string defName = app.activeRomName.empty() ? "save.sps" : (app.activeRomName + ".sps");
				requestSaveFile(app, DIALOG_SHARKPORT, saveDir, defName, "Export GameShark Save",
				                [](AppRuntime& a, const std::string& picked) {
					                exportSharkportFile(a, picked);
				                });
			}
#endif
			ImGui::EndMenu();
		}

		if (ImGui::MenuItem("Load Patch...", nullptr, false, singlePlayerRunning)) {
			std::string patchDir = app.settings.patchPath.empty() ? app.settings.lastRomDir : app.settings.patchPath;
			requestOpenFile(app, DIALOG_PATCH, patchDir, "Load Patch (.ips/.ups/.bps)",
			                [](AppRuntime& a, const std::string& picked) {
				                loadPatchFile(a, picked);
			                });
		}

		if (ImGui::MenuItem("ROM Info...", nullptr, false, running)) {
			openRomInfoWindow(app);
		}

		ImGui::Separator();

		if (ImGui::BeginMenu("Save States", singlePlayerRunning)) {
			std::string stateDir = app.settings.savestatePath.empty() ? app.settings.lastRomDir : app.settings.savestatePath;
			if (ImGui::MenuItem("Load State...", "F10")) {
				openSavestatePicker(app, false);
			}
			if (ImGui::MenuItem("Save State...", "Shift+F10")) {
				openSavestatePicker(app, true);
			}
			if (ImGui::MenuItem("Load State File...")) {
				requestOpenFile(app, DIALOG_SAVESTATE, stateDir, "Load State File",
				                [](AppRuntime& a, const std::string& picked) {
					                loadStateFromFile(a, picked);
				                });
			}
			if (ImGui::MenuItem("Save State File...")) {
				std::string defName = app.activeRomName.empty() ? "state.state" : (app.activeRomName + ".state");
				requestSaveFile(app, DIALOG_SAVESTATE, stateDir, defName, "Save State File",
				                [](AppRuntime& a, const std::string& picked) {
					                saveStateToFile(a, picked);
				                });
			}
			ImGui::Separator();
			if (ImGui::BeginMenu("Quick Load")) {
				char recentLbl[48];
				snprintf(recentLbl, sizeof(recentLbl), "Load Recent (Slot %d)", app.lastStateSlot);
				if (ImGui::MenuItem(recentLbl)) {
					loadStateSlot(app, app.lastStateSlot);
				}
				if (ImGui::MenuItem("Undo Load State", "F11", false, canUndoLoadState(app))) {
					undoLoadState(app);
				}
				ImGui::Separator();
				for (int s = 1; s <= 9; ++s) {
					char lbl[32];
					char sc[16];
					snprintf(lbl, sizeof(lbl), "State %d", s);
					snprintf(sc, sizeof(sc), "F%d", s);
					if (ImGui::MenuItem(lbl, sc, app.lastStateSlot == s)) {
						loadStateSlot(app, s);
					}
				}
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Quick Save")) {
				char recentLbl[48];
				snprintf(recentLbl, sizeof(recentLbl), "Save Recent (Slot %d)", app.lastStateSlot);
				if (ImGui::MenuItem(recentLbl)) {
					saveStateSlot(app, app.lastStateSlot);
				}
				if (ImGui::MenuItem("Undo Save State", "Shift+F11", false, canUndoSaveState(app))) {
					undoSaveState(app);
				}
				ImGui::Separator();
				for (int s = 1; s <= 9; ++s) {
					char lbl[32];
					char sc[20];
					snprintf(lbl, sizeof(lbl), "State %d", s);
					snprintf(sc, sizeof(sc), "Shift+F%d", s);
					if (ImGui::MenuItem(lbl, sc, app.lastStateSlot == s)) {
						saveStateSlot(app, s);
					}
				}
				ImGui::EndMenu();
			}
			ImGui::EndMenu();
		}

		if (running) {
			ImGui::Separator();
			if (ImGui::MenuItem("Reset Game", "Ctrl+R", false, !app.isNetplay)) {
				app.hasPrevUploadFrame = false;
				resetShaderPipelineHistory(app);
				clearVideoLayerPlacementOffsets(app);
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

	if (running && ImGui::BeginMenu("Emulation")) {
		bool paused = mCoreThreadIsPaused(&app.thread);
		if (ImGui::MenuItem(paused ? "Resume" : "Pause", "Ctrl+P", paused, !app.isNetplay)) {
			app.pausedByFocus = false;
			mCoreThreadTogglePause(&app.thread);
		}
		if (ImGui::MenuItem("Next Frame", "Ctrl+N", false, !app.isNetplay)) {
			frameAdvanceSession(app);
		}

		ImGui::Separator();
		if (ImGui::MenuItem("Replace ROM...", nullptr, false, !app.isNetplay)) {
			requestOpenFile(app, DIALOG_ALL_ROMS, app.settings.lastRomDir, "Replace ROM",
			                [](AppRuntime& a, const std::string& picked) {
				                replaceRomFile(a, picked);
			                });
		}
		if (ImGui::MenuItem("Yank Game Pak", nullptr, false, !app.isNetplay)) {
			yankGamePak(app);
		}

		ImGui::Separator();
		bool ffOn = app.fastForwardToggled;
		if (ImGui::MenuItem("Fast Forward", "Shift+Tab", &ffOn, !app.isNetplay)) {
			setFastForwardToggled(app, ffOn);
		}
		if (ImGui::BeginMenu("Fast Forward Speed", !app.isNetplay)) {
			if (ImGui::MenuItem("Unbounded", nullptr, app.settings.fastForwardRatio <= 0.0f)) {
				setFastForwardRatio(app, -1.0f);
			}
			ImGui::Separator();
			for (int r = 2; r <= 10; ++r) {
				char lbl[16];
				snprintf(lbl, sizeof(lbl), "%dx", r);
				bool sel = (app.settings.fastForwardRatio > 0.0f &&
				            (int) (app.settings.fastForwardRatio + 0.5f) == r);
				if (ImGui::MenuItem(lbl, nullptr, sel)) {
					setFastForwardRatio(app, (float) r);
				}
			}
			ImGui::Separator();
			if (ImGui::MenuItem("Increase Speed", nullptr, false,
			                    app.settings.fastForwardRatio > 0.0f && app.settings.fastForwardRatio < 10.0f)) {
				setFastForwardRatio(app, app.settings.fastForwardRatio + 1.0f);
			}
			if (ImGui::MenuItem("Decrease Speed", nullptr, false,
			                    app.settings.fastForwardRatio >= 3.0f)) {
				setFastForwardRatio(app, app.settings.fastForwardRatio - 1.0f);
			}
			ImGui::EndMenu();
		}

		if (ImGui::BeginMenu("Rewind", !app.isNetplay)) {
			if (ImGui::MenuItem("Step Backwards", "Ctrl+B", false, app.settings.rewindEnable)) {
				rewindStepBack(app, 1);
			}
			if (ImGui::MenuItem("Rewind to Start", "Shift+`", false, app.settings.rewindEnable)) {
				rewindStepBack(app, 0);
			}
			ImGui::Separator();
			if (ImGui::MenuItem("Enable Rewind", nullptr, &app.settings.rewindEnable)) {
				applyRewindSettings(app);
			}
			if (ImGui::BeginMenu("Buffer Capacity")) {
				static const int kCaps[] = {120, 300, 600, 1200, 1800, 3600};
				for (int c : kCaps) {
					char lbl[32];
					snprintf(lbl, sizeof(lbl), "%d states", c);
					if (ImGui::MenuItem(lbl, nullptr, app.settings.rewindBufferCapacity == c)) {
						app.settings.rewindBufferCapacity = c;
						applyRewindSettings(app);
					}
				}
				ImGui::EndMenu();
			}
			ImGui::EndMenu();
		}

#ifdef M_CORE_GBA
		if (ImGui::BeginMenu("Solar Sensor", isGbaRunning)) {
			if (ImGui::MenuItem("Increase Level", nullptr, false, app.settings.solarLevel < 10)) {
				setSolarLevel(app, app.settings.solarLevel + 1);
			}
			if (ImGui::MenuItem("Decrease Level", nullptr, false, app.settings.solarLevel > 0)) {
				setSolarLevel(app, app.settings.solarLevel - 1);
			}
			if (ImGui::MenuItem("Brightest (10)")) {
				setSolarLevel(app, 10);
			}
			if (ImGui::MenuItem("Darkest (0)")) {
				setSolarLevel(app, 0);
			}
			ImGui::Separator();
			for (int lvl = 0; lvl <= 10; ++lvl) {
				char lbl[32];
				snprintf(lbl, sizeof(lbl), "Brightness %d", lvl);
				if (ImGui::MenuItem(lbl, nullptr, app.settings.solarLevel == lvl)) {
					setSolarLevel(app, lvl);
				}
			}
			ImGui::EndMenu();
		}
#endif

		if (ImGui::MenuItem("Autofire...", nullptr, &app.showAutofireWindow, !app.isNetplay)) {
		}

		ImGui::Separator();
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
		if (ImGui::BeginMenu("Frame Size")) {
			for (int s = 1; s <= 8; ++s) {
				char lbl[16];
				snprintf(lbl, sizeof(lbl), "%dx", s);
				if (ImGui::MenuItem(lbl, nullptr, !app.fullscreen && app.settings.windowScale == s)) {
					applyFrameSize(app, s);
				}
			}
			ImGui::Separator();
			bool fs = app.fullscreen;
			if (ImGui::MenuItem("Fullscreen", "Alt+Enter", &fs)) {
				setWindowFullscreen(app, fs);
				saveAppConfig(app);
			}
			if (ImGui::MenuItem("Lock Frame Size", nullptr, &app.settings.lockFrameSize)) {
				saveAppConfig(app);
			}
			ImGui::EndMenu();
		}
		if (ImGui::MenuItem("Lock Aspect Ratio", nullptr, &app.settings.lockAspectRatio)) {
			saveAppConfig(app);
		}
		if (ImGui::MenuItem("Integer Scaling", nullptr, &app.settings.integerScaling)) {
			saveAppConfig(app);
		}
		if (ImGui::MenuItem("Interframe Blending", nullptr, &app.settings.interframeBlending)) {
			app.hasPrevUploadFrame = false;
			saveAppConfig(app);
		}
		if (ImGui::MenuItem("Bilinear Filtering", nullptr, &app.settings.linearFilter)) {
			saveAppConfig(app);
		}
		if (ImGui::MenuItem("Shaders...", nullptr, app.showShadersWindow)) {
			if (app.showShadersWindow) {
				app.showShadersWindow = false;
			} else {
				openShadersWindow(app);
			}
		}
		if (ImGui::IsItemHovered()) {
			ImGui::SetTooltip("Active: %s", getActiveShaderDisplayName(app).c_str());
		}
		if (ImGui::BeginMenu("Frameskip", !app.isNetplay)) {
			for (int i = 0; i <= 10; ++i) {
				char lbl[16];
				snprintf(lbl, sizeof(lbl), "%d", i);
				if (ImGui::MenuItem(lbl, nullptr, app.settings.frameskip == i)) {
					setFrameskip(app, i);
				}
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("FPS Target", !app.isNetplay)) {
			static const int kFpsPresets[] = {15, 30, 45, 60, 90, 120, 240};
			for (int fps : kFpsPresets) {
				char lbl[16];
				snprintf(lbl, sizeof(lbl), "%d", fps);
				bool sel = (app.settings.fpsTarget > (float) fps - 0.05f &&
				            app.settings.fpsTarget < (float) fps + 0.05f);
				if (ImGui::MenuItem(lbl, nullptr, sel)) {
					setFpsTarget(app, (float) fps);
				}
			}
			ImGui::Separator();
			bool selNative = (app.settings.fpsTarget > kNativeGbaFps - 0.05f &&
			                  app.settings.fpsTarget < kNativeGbaFps + 0.05f);
			if (ImGui::MenuItem("Native (59.7275)", nullptr, selNative)) {
				setFpsTarget(app, kNativeGbaFps);
			}
			ImGui::EndMenu();
		}

#ifdef USE_PNG
		ImGui::Separator();
		if (ImGui::MenuItem("Take Screenshot", "F12", false, running)) {
			takeScreenshotAuto(app);
		}
		if (ImGui::MenuItem("Save Screenshot As...", nullptr, false, running)) {
			std::string defName = app.activeRomName.empty() ? "screenshot.png" : (app.activeRomName + ".png");
			std::string initDir = app.settings.screenshotPath.empty() ? app.settings.lastRomDir : app.settings.screenshotPath;
			requestSaveFile(app, DIALOG_PNG, initDir, defName, "Save Screenshot",
			                [](AppRuntime& a, const std::string& picked) {
				                takeScreenshotToFile(a, picked);
			                });
		}
		if (ImGui::MenuItem("Screenshot Folder...")) {
			std::string initDir = app.settings.screenshotPath.empty() ? app.settings.lastRomDir : app.settings.screenshotPath;
			requestSelectFolder(app, initDir, "Select Screenshot Folder",
			                    [](AppRuntime& a, const std::string& picked) {
				                    setScreenshotDirectory(a, picked);
			                    });
		}
		if (!app.settings.screenshotPath.empty() && ImGui::MenuItem("Use ROM Folder for Screenshots")) {
			setScreenshotDirectory(app, std::string());
		}
#endif

		ImGui::Separator();
		if (ImGui::BeginMenu("Video Layers", running)) {
			const struct mCoreChannelInfo* layers = nullptr;
			size_t n = (app.core && app.core->listVideoLayers) ? app.core->listVideoLayers(app.core, &layers) : 0;
			if (n == 0 || !layers) {
				ImGui::MenuItem("(None)", nullptr, false, false);
			} else {
				for (size_t i = 0; i < n && i < (size_t) kMaxAvChannels; ++i) {
					ImGui::PushID((int) i);
					bool en = app.videoLayerEnabled[i];
					if (ImGui::MenuItem(layers[i].visibleName ? layers[i].visibleName : "Layer", nullptr, &en)) {
						setVideoLayerEnabled(app, i, en);
					}
					ImGui::PopID();
				}
				ImGui::Separator();
				if (ImGui::MenuItem("Reset All Layers")) {
					resetAllVideoLayers(app);
				}
			}
			ImGui::EndMenu();
		}
		if (ImGui::MenuItem("Adjust Layer Placement...", nullptr, &app.showLayerPlacementWindow, running)) {
		}

		ImGui::Separator();
		bool vsync = app.settings.videoSync;
		if (ImGui::MenuItem("Video Sync", nullptr, &vsync, !app.isNetplay)) {
			setVideoSync(app, vsync);
		}
		if (ImGui::MenuItem("Show HUD Overlay", "Ctrl+H", &app.settings.showHud)) {
			saveAppConfig(app);
		}
		if (ImGui::MenuItem("On-Screen Touch Controls", nullptr, &app.settings.showTouchControls)) {
			saveAppConfig(app);
		}
		if (app.settings.showTouchControls &&
		    ImGui::MenuItem("Auto-Hide Touch on Gamepad", nullptr, &app.settings.autoHideTouchWithGamepad)) {
			saveAppConfig(app);
		}
		if (running) {
			ImGui::Separator();
			bool menuHidden = app.fullscreen ? !app.showMenuInFullscreen : app.hideMenuBar;
			if (ImGui::MenuItem("Hide Menu Bar", "Ctrl+M", &menuHidden)) {
				if (app.fullscreen) {
					app.showMenuInFullscreen = !menuHidden;
				} else {
					app.hideMenuBar = menuHidden;
					if (app.hideMenuBar) {
						showOsdToast(app, "Menu hidden (press Ctrl+M to show)");
					}
				}
			}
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
		ImGui::Separator();
		if (ImGui::MenuItem("Mute During Fast Forward", nullptr, &app.settings.fastForwardMute)) {
			applyAudioVolume(app);
			saveAppConfig(app);
		}
		if (ImGui::MenuItem("Mute on Focus Lost", nullptr, &app.settings.muteOnFocusLost)) {
			applyAudioVolume(app);
			saveAppConfig(app);
		}
		if (ImGui::MenuItem("Mute on Minimize", nullptr, &app.settings.muteOnMinimize)) {
			applyAudioVolume(app);
			saveAppConfig(app);
		}
		bool async = app.settings.audioSync;
		if (ImGui::MenuItem("Audio Sync", nullptr, &async, !app.isNetplay)) {
			setAudioSync(app, async);
		}
		ImGui::Separator();
		if (ImGui::BeginMenu("Audio Channels", running)) {
			const struct mCoreChannelInfo* channels = nullptr;
			size_t n = (app.core && app.core->listAudioChannels) ? app.core->listAudioChannels(app.core, &channels) : 0;
			if (n == 0 || !channels) {
				ImGui::MenuItem("(None)", nullptr, false, false);
			} else {
				for (size_t i = 0; i < n && i < (size_t) kMaxAvChannels; ++i) {
					ImGui::PushID((int) i);
					bool en = app.audioChannelEnabled[i];
					if (ImGui::MenuItem(channels[i].visibleName ? channels[i].visibleName : "Channel", nullptr, &en)) {
						setAudioChannelEnabled(app, i, en);
					}
					ImGui::PopID();
				}
				ImGui::Separator();
				if (ImGui::MenuItem("Enable All Channels")) {
					resetAllAudioChannels(app);
				}
			}
			ImGui::EndMenu();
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

	if (ImGui::BeginMenu("Tools")) {
		if (ImGui::MenuItem("Settings...", nullptr, app.showSettingsWindow)) {
			if (app.showSettingsWindow) {
				app.showSettingsWindow = false;
			} else {
				openSettingsWindow(app);
			}
		}
		ImGui::Separator();
		if (ImGui::MenuItem("Cheats...", nullptr, &app.showCheatsWindow, singlePlayerRunning)) {
		}
		bool gsHeld = app.gamesharkButtonHeld;
		if (ImGui::MenuItem("Hold GameShark Button", nullptr, &gsHeld, singlePlayerRunning)) {
			setGamesharkButton(app, gsHeld);
		}
		if (ImGui::MenuItem("Game Overrides...", nullptr, app.showOverridesWindow, singlePlayerRunning && !app.isBiosSession)) {
			if (app.showOverridesWindow) {
				app.showOverridesWindow = false;
			} else {
				openGameOverridesWindow(app);
			}
		}
		if (ImGui::MenuItem("Game Pak Sensors & RTC...", nullptr, app.showSensorsWindow, singlePlayerRunning)) {
			if (app.showSensorsWindow) {
				app.showSensorsWindow = false;
			} else {
				openSensorsWindow(app);
			}
		}
		ImGui::Separator();
		if (ImGui::MenuItem("View Logs...", nullptr, &app.showLogWindow)) {
		}
		ImGui::EndMenu();
	}

	if (ImGui::BeginMenu("Help")) {
		if (ImGui::MenuItem("About rbGBA...", nullptr, &app.showAboutWindow)) {
		}
		ImGui::EndMenu();
	}

	ImGui::EndMainMenuBar();
}

} // namespace ui
} // namespace rbgba
