/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "ui-state.h"

#include <mgba/core/config.h>
#include <mgba/core/log.h>
#include <mgba/core/serialize.h>

#ifdef M_CORE_GB
#include <mgba/gb/interface.h>
#endif

#include "imgui.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace rbgba {
namespace ui {

static char s_bufGbBios[1024] = {};
static char s_bufGbcBios[1024] = {};
static char s_bufSgbBios[1024] = {};
static char s_bufSavegamePath[1024] = {};
static char s_bufSavestatePath[1024] = {};
static char s_bufScreenshotPath[1024] = {};
static char s_bufPatchPath[1024] = {};
static char s_bufCheatsPath[1024] = {};
static char s_bufLogFile[1024] = {};

static void syncSettingsWindowBuffers(const AppRuntime& app) {
	snprintf(s_bufGbBios, sizeof(s_bufGbBios), "%s", app.settings.gbBiosPath.c_str());
	snprintf(s_bufGbcBios, sizeof(s_bufGbcBios), "%s", app.settings.gbcBiosPath.c_str());
	snprintf(s_bufSgbBios, sizeof(s_bufSgbBios), "%s", app.settings.sgbBiosPath.c_str());
	snprintf(s_bufSavegamePath, sizeof(s_bufSavegamePath), "%s", app.settings.savegamePath.c_str());
	snprintf(s_bufSavestatePath, sizeof(s_bufSavestatePath), "%s", app.settings.savestatePath.c_str());
	snprintf(s_bufScreenshotPath, sizeof(s_bufScreenshotPath), "%s", app.settings.screenshotPath.c_str());
	snprintf(s_bufPatchPath, sizeof(s_bufPatchPath), "%s", app.settings.patchPath.c_str());
	snprintf(s_bufCheatsPath, sizeof(s_bufCheatsPath), "%s", app.settings.cheatsPath.c_str());
	snprintf(s_bufLogFile, sizeof(s_bufLogFile), "%s", app.settings.logFile.c_str());
}

static void applySettingsWindowBuffers(AppRuntime& app) {
	syncSettingsFromBuffers(app);
	app.settings.gbBiosPath = trimStr(s_bufGbBios);
	app.settings.gbcBiosPath = trimStr(s_bufGbcBios);
	app.settings.sgbBiosPath = trimStr(s_bufSgbBios);
	app.settings.savegamePath = trimStr(s_bufSavegamePath);
	app.settings.savestatePath = trimStr(s_bufSavestatePath);
	app.settings.screenshotPath = trimStr(s_bufScreenshotPath);
	app.settings.patchPath = trimStr(s_bufPatchPath);
	app.settings.cheatsPath = trimStr(s_bufCheatsPath);
	app.settings.logFile = trimStr(s_bufLogFile);
}

void openSettingsWindow(AppRuntime& app) {
	syncBuffersFromSettings(app);
	syncSettingsWindowBuffers(app);
	app.gbPalResetPending = false;
	app.showSettingsWindow = true;
}

static void renderFolderSettingRow(AppRuntime& app, const char* label, const char* id, char* buf, size_t cap, std::string& targetField) {
	ImGui::TextUnformatted(label);
	ImGui::SetNextItemWidth(-190.0f);
	ImGui::InputTextWithHint(id, "(Same folder as ROM)", buf, cap);
	ImGui::SameLine();
	std::string browseBtn = std::string("Browse...##") + id;
	if (ImGui::Button(browseBtn.c_str(), ImVec2(85.0f, 0.0f))) {
		std::string initDir = targetField.empty() ? app.settings.lastRomDir : targetField;
		requestSelectFolder(app, initDir, label,
		                    [&targetField, buf, cap](AppRuntime&, const std::string& picked) {
			                    targetField = picked;
			                    snprintf(buf, cap, "%s", picked.c_str());
		                    });
	}
	ImGui::SameLine();
	std::string resetBtn = std::string("ROM Dir##") + id;
	if (ImGui::Button(resetBtn.c_str(), ImVec2(85.0f, 0.0f))) {
		targetField.clear();
		buf[0] = '\0';
	}
}

static void renderBiosSettingRow(AppRuntime& app, const char* label, const char* id, char* buf, size_t cap, std::string& targetField) {
	ImGui::TextUnformatted(label);
	ImGui::SetNextItemWidth(-185.0f);
	ImGui::InputTextWithHint(id, "(Autodetect / Built-in HLE)", buf, cap);
	ImGui::SameLine();
	std::string browseBtn = std::string("Browse...##") + id;
	if (ImGui::Button(browseBtn.c_str(), ImVec2(85.0f, 0.0f))) {
		std::string initDir = targetField.empty() ? app.settings.lastRomDir : dirnameOf(targetField);
		requestOpenFile(app, DIALOG_BIOS, initDir, label,
		                [&targetField, buf, cap](AppRuntime&, const std::string& picked) {
			                targetField = picked;
			                snprintf(buf, cap, "%s", picked.c_str());
		                });
	}
	ImGui::SameLine();
	std::string clearBtn = std::string("Clear##") + id;
	if (ImGui::Button(clearBtn.c_str(), ImVec2(75.0f, 0.0f))) {
		targetField.clear();
		buf[0] = '\0';
	}
}

void renderSettingsWindow(AppRuntime& app) {
	if (!app.showSettingsWindow) {
		return;
	}
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowSize(ImVec2(std::min(720.0f, vp->WorkSize.x * 0.94f), std::min(560.0f, vp->WorkSize.y * 0.90f)), ImGuiCond_Appearing);
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));

	if (ImGui::Begin("Settings & Preferences", &app.showSettingsWindow, ImGuiWindowFlags_NoCollapse)) {
		float footerH = 40.0f;
		ImGui::BeginChild("SettingsContent", ImVec2(0.0f, -footerH), ImGuiChildFlags_None);
		if (ImGui::BeginTabBar("SettingsTabs")) {
			if (ImGui::BeginTabItem("Emulation")) {
				ImGui::Spacing();
				ImGui::Checkbox("Pause on Focus Lost", &app.settings.pauseOnFocusLost);
				ImGui::Checkbox("Pause on Minimize", &app.settings.pauseOnMinimize);
				ImGui::Checkbox("Suspend Screensaver While Playing", &app.settings.suspendScreensaver);
				ImGui::Checkbox("Allow Opposing Directional Inputs", &app.settings.allowOpposingDirections);
				ImGui::Checkbox("Enable Controller Rumble", &app.settings.enableRumble);
				ImGui::Checkbox("Autoload Cheats", &app.settings.cheatAutoload);
				ImGui::Checkbox("Autosave Cheats", &app.settings.cheatAutosave);

				ImGui::Separator();
				ImGui::TextUnformatted("GBA Enhancements & Compatibility");
				ImGui::Checkbox("VBA Bug Compatibility", &app.settings.vbaBugCompat);
				ImGui::Checkbox("Force Game Boy Player Features", &app.settings.forceGbp);
				ImGui::Checkbox("Threaded Software Renderer (next session)", &app.settings.threadedVideo);

				static const char* kIdleModes[] = {"ignore", "remove", "detect"};
				static const char* kIdleLabels[] = {"Ignore", "Remove Known", "Detect"};
				int idleIdx = 0;
				for (int i = 0; i < 3; ++i) {
					if (app.settings.idleOptimization == kIdleModes[i]) {
						idleIdx = i;
						break;
					}
				}
				if (ImGui::Combo("Idle Loop Optimization", &idleIdx, kIdleLabels, 3)) {
					app.settings.idleOptimization = kIdleModes[idleIdx];
				}

				ImGui::Separator();
				ImGui::TextUnformatted("Rewind, Run-Ahead & Autofire");
				ImGui::Checkbox("Enable Rewind", &app.settings.rewindEnable);
				ImGui::SliderInt("Rewind Buffer Capacity", &app.settings.rewindBufferCapacity, 60, 3600, "%d states", ImGuiSliderFlags_AlwaysClamp);
				ImGui::SliderInt("Rewind Save Interval", &app.settings.rewindBufferInterval, 1, 10, "every %d frames", ImGuiSliderFlags_AlwaysClamp);
				ImGui::SliderInt("Run-Ahead Frames (next session)", &app.settings.runAheadFrames, 0, mCORE_RUNAHEAD_MAX_FRAMES, "%d frames", ImGuiSliderFlags_AlwaysClamp);
				ImGui::SliderInt("Autofire Threshold", &app.settings.autofireThreshold, 1, 10, "%d frames", ImGuiSliderFlags_AlwaysClamp);

				ImGui::Separator();
				ImGui::TextUnformatted("Save State Extra Data");
				ImGui::TextDisabled("Save:");
				ImGui::SameLine();
				ImGui::CheckboxFlags("Screenshot##sv", &app.settings.saveStateExtdata, SAVESTATE_SCREENSHOT);
				ImGui::SameLine();
				ImGui::CheckboxFlags("Save Data##sv", &app.settings.saveStateExtdata, SAVESTATE_SAVEDATA);
				ImGui::SameLine();
				ImGui::CheckboxFlags("Cheats##sv", &app.settings.saveStateExtdata, SAVESTATE_CHEATS);
				ImGui::TextDisabled("Load:");
				ImGui::SameLine();
				ImGui::CheckboxFlags("Screenshot##ld", &app.settings.loadStateExtdata, SAVESTATE_SCREENSHOT);
				ImGui::SameLine();
				ImGui::CheckboxFlags("Save Data##ld", &app.settings.loadStateExtdata, SAVESTATE_SAVEDATA);
				ImGui::SameLine();
				ImGui::CheckboxFlags("Cheats##ld", &app.settings.loadStateExtdata, SAVESTATE_CHEATS);
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("Audio / Video")) {
				ImGui::Spacing();
				ImGui::TextUnformatted("Video");
				ImGui::SliderInt("Window Scale (1x-8x, next session)", &app.settings.windowScale, 1, 8, "%dx", ImGuiSliderFlags_AlwaysClamp);
				ImGui::Checkbox("Lock Frame Size", &app.settings.lockFrameSize);
				ImGui::Checkbox("Lock Aspect Ratio", &app.settings.lockAspectRatio);
				ImGui::Checkbox("Integer Scaling", &app.settings.integerScaling);
				ImGui::Checkbox("Interframe Blending", &app.settings.interframeBlending);
				ImGui::Checkbox("Bilinear Filtering", &app.settings.linearFilter);
				ImGui::AlignTextToFramePadding();
				ImGui::Text("Active Shader: %s", getActiveShaderDisplayName(app).c_str());
				ImGui::SameLine();
				if (ImGui::Button("Configure Shaders...")) {
					openShadersWindow(app);
				}
				if (hasCustomShaderActive(app)) {
					ImGui::SameLine();
					if (ImGui::Button("Clear Shader")) {
						clearCustomShader(app);
						saveShaderSettings(app);
					}
				}
				ImGui::Checkbox("Video Sync", &app.settings.videoSync);
				ImGui::SliderInt("Frameskip", &app.settings.frameskip, 0, 10, "%d", ImGuiSliderFlags_AlwaysClamp);
				ImGui::SetNextItemWidth(160.0f);
				ImGui::InputFloat("FPS Target", &app.settings.fpsTarget, 1.0f, 10.0f, "%.4f");
				app.settings.fpsTarget = std::max(15.0f, std::min(240.0f, app.settings.fpsTarget));
				ImGui::SameLine();
				if (ImGui::Button("Native GBA (59.7275)")) {
					app.settings.fpsTarget = kNativeGbaFps;
				}

				ImGui::Separator();
				ImGui::TextUnformatted("Audio");
				if (ImGui::Checkbox("Mute", &app.settings.muted)) {
					applyAudioVolume(app);
				}
				if (ImGui::SliderInt("Volume", &app.settings.volume, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
					applyAudioVolume(app);
				}
				ImGui::Checkbox("Mute During Fast Forward", &app.settings.fastForwardMute);
				ImGui::Checkbox("Mute on Focus Lost", &app.settings.muteOnFocusLost);
				ImGui::Checkbox("Mute on Minimize", &app.settings.muteOnMinimize);
				ImGui::Checkbox("Audio Sync", &app.settings.audioSync);

				static const int kBufSizes[] = {256, 512, 1024, 2048, 4096, 8192};
				static const char* kBufLabels[] = {"256", "512", "1024", "2048", "4096", "8192"};
				int bufIdx = 2;
				for (int i = 0; i < 6; ++i) {
					if (app.settings.audioBuffers == kBufSizes[i]) {
						bufIdx = i;
						break;
					}
				}
				if (ImGui::Combo("Audio Buffer Samples (next session)", &bufIdx, kBufLabels, 6)) {
					app.settings.audioBuffers = kBufSizes[bufIdx];
				}

				static const int kRates[] = {22050, 32000, 44100, 48000, 96000};
				static const char* kRateLabels[] = {"22050 Hz", "32000 Hz", "44100 Hz", "48000 Hz", "96000 Hz"};
				int rateIdx = 2;
				for (int i = 0; i < 5; ++i) {
					if (app.settings.sampleRate == kRates[i]) {
						rateIdx = i;
						break;
					}
				}
				if (ImGui::Combo("Sample Rate (next session)", &rateIdx, kRateLabels, 5)) {
					app.settings.sampleRate = kRates[rateIdx];
				}
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("BIOS")) {
				ImGui::Spacing();
				ImGui::Checkbox("Use External BIOS if Available", &app.settings.useBios);
				ImGui::Checkbox("Skip BIOS Intro Logo", &app.settings.skipBios);
				ImGui::Separator();
				renderBiosSettingRow(app, "GBA BIOS", "##gbaBiosSet", app.bufBios, sizeof(app.bufBios), app.settings.biosPath);
				renderBiosSettingRow(app, "GB BIOS", "##gbBiosSet", s_bufGbBios, sizeof(s_bufGbBios), app.settings.gbBiosPath);
				renderBiosSettingRow(app, "GBC BIOS", "##gbcBiosSet", s_bufGbcBios, sizeof(s_bufGbcBios), app.settings.gbcBiosPath);
				renderBiosSettingRow(app, "SGB BIOS", "##sgbBiosSet", s_bufSgbBios, sizeof(s_bufSgbBios), app.settings.sgbBiosPath);
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("Paths")) {
				ImGui::Spacing();
				renderFolderSettingRow(app, "Save Games Folder", "##savegamePath", s_bufSavegamePath, sizeof(s_bufSavegamePath), app.settings.savegamePath);
				renderFolderSettingRow(app, "Save States Folder", "##savestatePath", s_bufSavestatePath, sizeof(s_bufSavestatePath), app.settings.savestatePath);
				renderFolderSettingRow(app, "Screenshots Folder", "##screenshotPath", s_bufScreenshotPath, sizeof(s_bufScreenshotPath), app.settings.screenshotPath);
				renderFolderSettingRow(app, "Patches Folder", "##patchPath", s_bufPatchPath, sizeof(s_bufPatchPath), app.settings.patchPath);
				renderFolderSettingRow(app, "Cheats Folder", "##cheatsPath", s_bufCheatsPath, sizeof(s_bufCheatsPath), app.settings.cheatsPath);

#ifndef __ANDROID__
				ImGui::Separator();
				bool portable = mCoreConfigIsPortable();
				ImGui::Text("Config Mode: %s", portable ? "Portable (portable.ini next to executable)" : "Standard User Directory");
				if (!portable && ImGui::Button("Make Portable")) {
					applySettingsWindowBuffers(app);
					saveAppConfig(app);
					mCoreConfigMakePortable(&app.coreConfig, nullptr);
					if (app.state == SESSION_RUNNING) {
						showOsdToast(app, "Enabled portable mode");
					} else {
						setInfoBanner(app, "Enabled portable mode.");
					}
				}
#endif
				ImGui::EndTabItem();
			}

#ifdef M_CORE_GB
			if (ImGui::BeginTabItem("Game Boy")) {
				ImGui::Spacing();
				ImGui::Checkbox("Show Super Game Boy Borders", &app.settings.sgbBorders);

				static const enum GBModel kModels[] = {GB_MODEL_DMG, GB_MODEL_SGB, GB_MODEL_MGB, GB_MODEL_SGB2, GB_MODEL_CGB, GB_MODEL_AGB};
				static const char* kModelNames[] = {"Game Boy (DMG)", "Super Game Boy (SGB)", "Game Boy Pocket (MGB)", "Super Game Boy 2 (SGB2)", "Game Boy Color (CGB)", "Game Boy Advance (AGB)"};
				auto modelCombo = [](const char* label, std::string& field) {
					enum GBModel cur = GBNameToModel(field.c_str());
					int idx = 0;
					for (int i = 0; i < 6; ++i) {
						if (cur == kModels[i]) {
							idx = i;
							break;
						}
					}
					if (ImGui::Combo(label, &idx, kModelNames, 6)) {
						field = GBModelToName(kModels[idx]);
					}
				};
				modelCombo("Default GB Model", app.settings.gbModel);
				modelCombo("Default SGB Model", app.settings.sgbModel);
				modelCombo("Default CGB Model", app.settings.cgbModel);
				modelCombo("Default CGB+GB Hybrid Model", app.settings.cgbHybridModel);
				modelCombo("Default CGB+SGB Model", app.settings.cgbSgbModel);

				ImGui::Separator();
				ImGui::TextUnformatted("Color Lookup Mode");
				ImGui::RadioButton("DMG Grayscale / Custom", &app.settings.gbColors, GB_COLORS_NONE);
				ImGui::SameLine();
				ImGui::RadioButton("CGB", &app.settings.gbColors, GB_COLORS_CGB);
				ImGui::SameLine();
				ImGui::RadioButton("SGB", &app.settings.gbColors, GB_COLORS_SGB);
				ImGui::SameLine();
				ImGui::RadioButton("SGB + CGB Fallback", &app.settings.gbColors, GB_COLORS_SGB_CGB_FALLBACK);

				const struct GBColorPreset* presets = nullptr;
				size_t nPresets = GBColorPresetList(&presets);
				if (presets && nPresets > 0 && ImGui::BeginCombo("DMG Palette Preset", "Select Preset...")) {
					for (size_t i = 0; i < nPresets; ++i) {
						if (ImGui::Selectable(presets[i].name)) {
							for (int c = 0; c < 12; ++c) {
								app.settings.gbPal[c] = presets[i].colors[c] | 0xFF000000u;
							}
							app.settings.gbPalCustom = true;
							app.gbPalResetPending = false;
						}
					}
					ImGui::EndCombo();
				}

				static const char* kLayers[] = {"BG", "OBJ0", "OBJ1"};
				for (int row = 0; row < 3; ++row) {
					ImGui::Text("%s:", kLayers[row]);
					for (int col = 0; col < 4; ++col) {
						ImGui::SameLine();
						int idx = row * 4 + col;
						uint32_t c = app.settings.gbPal[idx];
						float rgb[3] = {((c >> 16) & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f, (c & 0xFF) / 255.0f};
						ImGui::PushID(idx);
						if (ImGui::ColorEdit3("##gbPal", rgb, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel)) {
							uint32_t r = (uint32_t) (rgb[0] * 255.0f + 0.5f) & 0xFFu;
							uint32_t g = (uint32_t) (rgb[1] * 255.0f + 0.5f) & 0xFFu;
							uint32_t b = (uint32_t) (rgb[2] * 255.0f + 0.5f) & 0xFFu;
							app.settings.gbPal[idx] = 0xFF000000u | (r << 16) | (g << 8) | b;
							app.settings.gbPalCustom = true;
							app.gbPalResetPending = false;
						}
						ImGui::PopID();
					}
				}
				if (ImGui::SmallButton("Reset DMG Palette")) {
					static const uint32_t kDef[4] = {0xFFF8F8F8u, 0xFFA8A8A8u, 0xFF505050u, 0xFF000000u};
					for (int c = 0; c < 12; ++c) {
						app.settings.gbPal[c] = kDef[c % 4];
					}
					app.settings.gbPalCustom = false;
					app.gbPalResetPending = true;
				}
				ImGui::EndTabItem();
			}
#endif

			if (ImGui::BeginTabItem("Logging")) {
				ImGui::Spacing();
				ImGui::Checkbox("Log to Standard Output", &app.settings.logToStdout);
				ImGui::Checkbox("Log to File", &app.settings.logToFile);
				ImGui::SetNextItemWidth(-185.0f);
				ImGui::InputTextWithHint("##logFilePath", "Log file path...", s_bufLogFile, sizeof(s_bufLogFile));
				ImGui::SameLine();
				if (ImGui::Button("Browse...##logFile", ImVec2(85.0f, 0.0f))) {
					std::string initDir = app.settings.logFile.empty() ? app.settings.lastRomDir : dirnameOf(app.settings.logFile);
					requestSaveFile(app, DIALOG_ANY_FILE, initDir, "rbgba.log", "Select Log File",
					                [](AppRuntime& a, const std::string& picked) {
						                a.settings.logFile = picked;
						                snprintf(s_bufLogFile, sizeof(s_bufLogFile), "%s", picked.c_str());
					                });
				}
				ImGui::SameLine();
				if (ImGui::Button("Clear##logFile", ImVec2(75.0f, 0.0f))) {
					app.settings.logFile.clear();
					s_bufLogFile[0] = '\0';
				}

				ImGui::Separator();
				ImGui::TextUnformatted("Default Log Levels");
				if (app.uiLogger.lockInit) {
					MutexLock(&app.uiLogger.lock);
				}
				int defLevels = app.uiLogger.filter.defaultLevels;
				if (app.uiLogger.lockInit) {
					MutexUnlock(&app.uiLogger.lock);
				}
				bool defChanged = false;
				defChanged |= ImGui::CheckboxFlags("Fatal", &defLevels, mLOG_FATAL);
				ImGui::SameLine();
				defChanged |= ImGui::CheckboxFlags("Error", &defLevels, mLOG_ERROR);
				ImGui::SameLine();
				defChanged |= ImGui::CheckboxFlags("Warn", &defLevels, mLOG_WARN);
				ImGui::SameLine();
				defChanged |= ImGui::CheckboxFlags("Info", &defLevels, mLOG_INFO);
				ImGui::SameLine();
				defChanged |= ImGui::CheckboxFlags("Debug", &defLevels, mLOG_DEBUG);
				ImGui::SameLine();
				defChanged |= ImGui::CheckboxFlags("Stub", &defLevels, mLOG_STUB);
				ImGui::SameLine();
				defChanged |= ImGui::CheckboxFlags("Game Error", &defLevels, mLOG_GAME_ERROR);
				if (defChanged) {
					if (app.uiLogger.lockInit) {
						MutexLock(&app.uiLogger.lock);
					}
					app.uiLogger.filter.defaultLevels = defLevels;
					if (app.uiLogger.lockInit) {
						MutexUnlock(&app.uiLogger.lock);
					}
				}

				ImGui::Separator();
				ImGui::TextUnformatted("Per-Category Overrides");
				if (ImGui::BeginTable("LogCatTable", 9, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY, ImVec2(0.0f, 200.0f))) {
					ImGui::TableSetupColumn("Category", ImGuiTableColumnFlags_WidthStretch);
					ImGui::TableSetupColumn("Fatal", ImGuiTableColumnFlags_WidthFixed, 40.0f);
					ImGui::TableSetupColumn("Error", ImGuiTableColumnFlags_WidthFixed, 40.0f);
					ImGui::TableSetupColumn("Warn", ImGuiTableColumnFlags_WidthFixed, 40.0f);
					ImGui::TableSetupColumn("Info", ImGuiTableColumnFlags_WidthFixed, 40.0f);
					ImGui::TableSetupColumn("Debug", ImGuiTableColumnFlags_WidthFixed, 44.0f);
					ImGui::TableSetupColumn("Stub", ImGuiTableColumnFlags_WidthFixed, 40.0f);
					ImGui::TableSetupColumn("Game", ImGuiTableColumnFlags_WidthFixed, 42.0f);
					ImGui::TableSetupColumn("Reset", ImGuiTableColumnFlags_WidthFixed, 52.0f);
					ImGui::TableHeadersRow();

					static const enum mLogLevel kCols[] = {
						mLOG_FATAL, mLOG_ERROR, mLOG_WARN, mLOG_INFO, mLOG_DEBUG, mLOG_STUB, mLOG_GAME_ERROR
					};
					for (int c = 0; c < 64; ++c) {
						const char* name = mLogCategoryName(c);
						const char* id = mLogCategoryId(c);
						if (!name || !id) {
							break;
						}
						if (app.uiLogger.lockInit) {
							MutexLock(&app.uiLogger.lock);
						}
						int cur = mLogFilterLevels(&app.uiLogger.filter, c);
						int eff = cur ? cur : app.uiLogger.filter.defaultLevels;
						if (app.uiLogger.lockInit) {
							MutexUnlock(&app.uiLogger.lock);
						}
						ImGui::PushID(c);
						ImGui::TableNextRow();
						ImGui::TableNextColumn();
						ImGui::Text("%s%s", name, cur ? " *" : "");
						for (int k = 0; k < 7; ++k) {
							ImGui::TableNextColumn();
							bool bit = (eff & kCols[k]) != 0;
							char cbId[16];
							snprintf(cbId, sizeof(cbId), "##l%d", k);
							if (ImGui::Checkbox(cbId, &bit)) {
								int next = eff;
								if (bit) {
									next |= kCols[k];
								} else {
									next &= ~kCols[k];
								}
								if (app.uiLogger.lockInit) {
									MutexLock(&app.uiLogger.lock);
								}
								mLogFilterSet(&app.uiLogger.filter, id, next & ~0x80);
								if (app.uiLogger.lockInit) {
									MutexUnlock(&app.uiLogger.lock);
								}
							}
						}
						ImGui::TableNextColumn();
						if (cur && ImGui::SmallButton("Reset")) {
							if (app.uiLogger.lockInit) {
								MutexLock(&app.uiLogger.lock);
							}
							mLogFilterReset(&app.uiLogger.filter, id);
							if (app.uiLogger.lockInit) {
								MutexUnlock(&app.uiLogger.lock);
							}
						}
						ImGui::PopID();
					}
					ImGui::EndTable();
				}
				ImGui::EndTabItem();
			}

			ImGui::EndTabBar();
		}
		ImGui::EndChild();

		ImGui::Separator();
		if (ImGui::Button("Apply & Save", ImVec2(140.0f, 0.0f))) {
			applySettingsWindowBuffers(app);
			saveAppConfig(app);
			applyLoggerConfig(app);
			reloadActiveCoreConfig(app);
			syncBuffersFromSettings(app);
			if (app.state == SESSION_RUNNING) {
				showOsdToast(app, "Settings saved & applied");
			} else {
				setInfoBanner(app, "Settings saved.");
			}
		}
		ImGui::SameLine();
		if (ImGui::Button("Close", ImVec2(110.0f, 0.0f))) {
			app.showSettingsWindow = false;
		}
	}
	ImGui::End();
}

} // namespace ui
} // namespace rbgba
