/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "ui-state.h"

#include "imgui.h"

#include <algorithm>
#include <cstdio>

namespace rbgba {
namespace ui {

void advanceOrFinishCapture(AppRuntime& app, const rbgba::InputBinding& bound) {
	GBAKey targetKey = app.inputCapture.targetKey;
	int targetSlot = app.inputCapture.targetSlot;
	GBAKey clearedKey = GBA_KEY_NONE;
	int clearedSlot = -1;
	rbgba::assignBindingAndClearConflicts(app.settings.input, targetKey, targetSlot, bound, &clearedKey, &clearedSlot);
	saveAppConfig(app);

	SDL_GameController* activeCtrl = rbgba::findSelectedController(app.settings.input, &app.events);
	std::string boundLabel = rbgba::formatBindingLabel(bound, activeCtrl);
	std::string msg = std::string("Bound ") + rbgba::gbaKeyDisplayName(targetKey) + " (Input " + std::to_string(targetSlot + 1) + ") to " + boundLabel;
	if (clearedKey != GBA_KEY_NONE) {
		msg += std::string(" (cleared duplicate on ") + rbgba::gbaKeyDisplayName(clearedKey) + " Input " + std::to_string(clearedSlot + 1) + ")";
	}
	msg += ".";
	app.inputCapture.feedback = msg;
	app.inputCapture.feedbackIsWarning = false;

	if (app.inputCapture.mapAllMode) {
		int nextIdx = app.inputCapture.mapAllIndex + 1;
		if (nextIdx < GBA_KEY_MAX) {
			rbgba::beginCapture(app.inputCapture, &app.events, rbgba::kDisplayKeyOrder[nextIdx], targetSlot, true, nextIdx, SDL_GetTicks());
		} else {
			rbgba::cancelCapture(app.inputCapture);
			app.inputCapture.feedback = "Mapped all buttons for Input " + std::to_string(targetSlot + 1) + ".";
			app.inputCapture.feedbackIsWarning = false;
		}
	} else {
		rbgba::cancelCapture(app.inputCapture);
	}
}

void renderControlsWindow(AppRuntime& app) {
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	float maxW = std::max(360.0f, vp->WorkSize.x - 24.0f);
	float maxH = std::max(320.0f, vp->WorkSize.y - 24.0f);
	ImVec2 initSize(std::min(640.0f, maxW), std::min(560.0f, maxH));
	ImGui::SetNextWindowSize(initSize, ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowSizeConstraints(ImVec2(420.0f, 360.0f), ImVec2(maxW, maxH));
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));

	bool open = app.showControlsWindow;
	if (!ImGui::Begin("Controls Configuration", &open, ImGuiWindowFlags_NoCollapse)) {
		ImGui::End();
		if (!open) {
			app.showControlsWindow = false;
			rbgba::cancelCapture(app.inputCapture);
		}
		return;
	}
	if (!open) {
		app.showControlsWindow = false;
		rbgba::cancelCapture(app.inputCapture);
		ImGui::End();
		return;
	}

	bool focused = (SDL_GetWindowFlags(app.window) & SDL_WINDOW_INPUT_FOCUS) != 0;
	rbgba::InputSnapshot liveSnap;
	std::vector<rbgba::ConnectedDeviceInfo> devices;
	if (!app.inputCapture.active) {
		rbgba::captureLiveInputSnapshot(&app.events, focused, liveSnap, devices);
	} else {
		devices = rbgba::listConnectedDevices(&app.events);
	}

	// Input source selector
	const char* sourceLabels[] = {
		"Keyboard + Controller (Both)",
		"Controller Only (Ignores Keyboard)",
		"Keyboard Only (Ignores Controllers)"
	};
	int srcIdx = (int) app.settings.input.sourceMode;
	if (srcIdx < 0 || srcIdx > 2) {
		srcIdx = 0;
	}
	ImGui::TextUnformatted("Input Source:");
	ImGui::SetNextItemWidth(-1);
	if (ImGui::Combo("##inputSource", &srcIdx, sourceLabels, 3)) {
		app.settings.input.sourceMode = (rbgba::InputSourceMode) srcIdx;
		saveAppConfig(app);
	}
	if (app.settings.input.sourceMode == rbgba::INPUT_SOURCE_CONTROLLER_ONLY) {
		ImGui::TextDisabled("Keyboard input ignored in-game and while binding (Esc still cancels).");
	}
	ImGui::Spacing();

	// Connected device selector
	int selectedIdx = -1;
	std::string currentDevLabel = "Any Connected Device (Recommended)";
	if (!app.settings.input.selectedDeviceGuid.empty()) {
		for (size_t i = 0; i < devices.size(); ++i) {
			if (devices[i].guid == app.settings.input.selectedDeviceGuid &&
			    devices[i].guidOrdinal == app.settings.input.selectedDeviceOrdinal) {
				selectedIdx = (int) i;
				currentDevLabel = devices[i].name + (devices[i].isGameController ? " [GameController]" : " [Joystick]");
				break;
			}
		}
		if (selectedIdx == -1) {
			currentDevLabel = "Saved Device (Disconnected)";
		}
	}

	ImGui::Text("Input Device (%zu connected):", devices.size());
	ImGui::SetNextItemWidth(-1);
	if (ImGui::BeginCombo("##inputDevice", currentDevLabel.c_str())) {
		bool anySelected = app.settings.input.selectedDeviceGuid.empty();
		if (ImGui::Selectable("Any Connected Device (Recommended)", anySelected)) {
			app.settings.input.selectedDeviceGuid.clear();
			app.settings.input.selectedDeviceOrdinal = 0;
			syncPlayerJoystick(app);
			saveAppConfig(app);
		}
		if (anySelected) {
			ImGui::SetItemDefaultFocus();
		}

		for (size_t i = 0; i < devices.size(); ++i) {
			const rbgba::ConnectedDeviceInfo& dev = devices[i];
			char label[256];
			if (dev.guidOrdinal > 0) {
				snprintf(label, sizeof(label), "%s #%d [%s]##dev%zu",
				         dev.name.c_str(), dev.guidOrdinal + 1,
				         dev.isGameController ? "GameController" : "Joystick", i);
			} else {
				snprintf(label, sizeof(label), "%s [%s]##dev%zu",
				         dev.name.c_str(),
				         dev.isGameController ? "GameController" : "Joystick", i);
			}
			bool isSel = (selectedIdx == (int) i);
			if (ImGui::Selectable(label, isSel)) {
				app.settings.input.selectedDeviceGuid = dev.guid;
				app.settings.input.selectedDeviceOrdinal = dev.guidOrdinal;
				syncPlayerJoystick(app);
				saveAppConfig(app);
			}
			if (isSel) {
				ImGui::SetItemDefaultFocus();
			}
		}
		ImGui::EndCombo();
	}

	if (!app.settings.input.selectedDeviceGuid.empty() && selectedIdx == -1) {
		ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.28f, 1.0f),
		                   "Saved controller is currently disconnected. Connect it or choose 'Any Connected Device'.");
	}

	ImGui::Spacing();
	if (ImGui::Checkbox("Left Analog Stick mirrors D-Pad", &app.settings.input.leftStickAsDpad)) {
		saveAppConfig(app);
	}
	int dzPct = (int) ((app.settings.input.deadzone * 100 + 16383) / 32767);
	dzPct = std::max(15, std::min(85, dzPct));
	ImGui::SetNextItemWidth(220.0f);
	if (ImGui::SliderInt("Analog Deadzone", &dzPct, 15, 85, "%d%%")) {
		app.settings.input.deadzone = std::max(rbgba::kMinDeadzone, std::min(rbgba::kMaxDeadzone, (dzPct * 32767) / 100));
	}
	if (ImGui::IsItemDeactivatedAfterEdit()) {
		saveAppConfig(app);
	}

	ImGui::Spacing();
	if (ImGui::Button("Map All (Input 1)")) {
		rbgba::beginCapture(app.inputCapture, &app.events, rbgba::kDisplayKeyOrder[0], 0, true, 0, SDL_GetTicks());
		app.inputCapture.feedback.clear();
	}
	ImGui::SameLine();
	if (ImGui::Button("Map All (Input 2)")) {
		rbgba::beginCapture(app.inputCapture, &app.events, rbgba::kDisplayKeyOrder[0], 1, true, 0, SDL_GetTicks());
		app.inputCapture.feedback.clear();
	}
	ImGui::SameLine();
	if (ImGui::Button("Reset Defaults")) {
		rbgba::cancelCapture(app.inputCapture);
		rbgba::initDefaultInputConfig(app.settings.input);
		app.inputCapture.feedback = "Controls reset to defaults.";
		app.inputCapture.feedbackIsWarning = false;
		saveAppConfig(app);
	}

	ImGui::Spacing();
	if (app.inputCapture.active) {
		ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.16f, 0.30f, 0.55f, 0.92f));
		ImGui::BeginChild("CapturePrompt", ImVec2(-1, 44), ImGuiChildFlags_Border);
		ImGui::AlignTextToFramePadding();
		ImGui::Text("Press any key or controller input for %s (Input %d)... [Esc to cancel]",
		            rbgba::gbaKeyDisplayName(app.inputCapture.targetKey),
		            app.inputCapture.targetSlot + 1);
		if (app.inputCapture.mapAllMode) {
			ImGui::SameLine(ImGui::GetContentRegionAvail().x - 135);
			if (ImGui::SmallButton("Skip")) {
				int nextIdx = app.inputCapture.mapAllIndex + 1;
				if (nextIdx < GBA_KEY_MAX) {
					rbgba::beginCapture(app.inputCapture, &app.events, rbgba::kDisplayKeyOrder[nextIdx],
					                    app.inputCapture.targetSlot, true, nextIdx, SDL_GetTicks());
				} else {
					rbgba::cancelCapture(app.inputCapture);
					app.inputCapture.feedback = "Finished mapping Input " + std::to_string(app.inputCapture.targetSlot + 1) + ".";
					app.inputCapture.feedbackIsWarning = false;
				}
			}
			ImGui::SameLine();
		} else {
			ImGui::SameLine(ImGui::GetContentRegionAvail().x - 68);
		}
		if (ImGui::SmallButton("Cancel")) {
			rbgba::cancelCapture(app.inputCapture);
			app.inputCapture.feedback = "Rebinding cancelled.";
			app.inputCapture.feedbackIsWarning = false;
		}
		ImGui::EndChild();
		ImGui::PopStyleColor();
	} else if (!app.inputCapture.feedback.empty()) {
		ImVec4 col = app.inputCapture.feedbackIsWarning ? ImVec4(1.0f, 0.72f, 0.28f, 1.0f) : ImVec4(0.45f, 0.85f, 0.55f, 1.0f);
		ImGui::TextColored(col, "%s", app.inputCapture.feedback.c_str());
	} else {
		ImGui::TextDisabled("Click any slot to rebind (keyboard or controller). Right-click or 'X' to clear.");
	}

	ImGui::Spacing();
	SDL_GameController* activeCtrl = nullptr;
	if (!devices.empty()) {
		if (!app.settings.input.selectedDeviceGuid.empty()) {
			for (const auto& dev : devices) {
				if (dev.guid == app.settings.input.selectedDeviceGuid &&
				    dev.guidOrdinal == app.settings.input.selectedDeviceOrdinal) {
					const struct SDL_JoystickCombo* combo = SDL_JoystickListGetConstPointer(&app.events.joysticks, dev.eventIndex);
					if (combo) {
						activeCtrl = combo->controller;
					}
					break;
				}
			}
		} else {
			for (const auto& dev : devices) {
				const struct SDL_JoystickCombo* combo = SDL_JoystickListGetConstPointer(&app.events.joysticks, dev.eventIndex);
				if (combo && combo->controller) {
					activeCtrl = combo->controller;
					break;
				}
			}
		}
	}

	rbgba::LiveInputEvaluation liveEval;
	std::string rawInputsSummary;
	if (!app.inputCapture.active) {
		liveEval = rbgba::evaluateGbaInputs(app.settings.input, liveSnap);
		rawInputsSummary = rbgba::describeActiveRawInputs(app.settings.input, liveSnap, devices);
	}

	float monitorHeight = (app.settings.input.sourceMode == rbgba::INPUT_SOURCE_BOTH && liveEval.anyKeyboardActive && liveEval.anyControllerActive) ? 98.0f : 78.0f;
	float tableHeight = std::max(160.0f, ImGui::GetContentRegionAvail().y - monitorHeight);
	ImGuiTableFlags tableFlags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
	if (ImGui::BeginTable("ControlsTable", 3, tableFlags, ImVec2(-1, tableHeight))) {
		ImGui::TableSetupColumn("GBA Button", ImGuiTableColumnFlags_WidthFixed, 145.0f);
		ImGui::TableSetupColumn("Input 1 (Keyboard)", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Input 2 (Controller)", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableHeadersRow();

		for (int i = 0; i < GBA_KEY_MAX; ++i) {
			GBAKey gbaKey = rbgba::kDisplayKeyOrder[i];
			bool isPressed = (liveEval.keyMask & (1u << gbaKey)) != 0;
			bool fromStick = (gbaKey == GBA_KEY_UP && liveEval.leftStickActive[0]) ||
			                 (gbaKey == GBA_KEY_DOWN && liveEval.leftStickActive[1]) ||
			                 (gbaKey == GBA_KEY_LEFT && liveEval.leftStickActive[2]) ||
			                 (gbaKey == GBA_KEY_RIGHT && liveEval.leftStickActive[3]);
			ImGui::TableNextRow();

			ImGui::TableSetColumnIndex(0);
			ImGui::AlignTextToFramePadding();
			if (isPressed) {
				ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.45f, 1.0f), "%s [ON]%s",
				                   rbgba::gbaKeyDisplayName(gbaKey),
				                   fromStick ? " (Stick)" : "");
			} else {
				ImGui::TextUnformatted(rbgba::gbaKeyDisplayName(gbaKey));
			}

			for (int slot = 0; slot < rbgba::kInputSlotCount; ++slot) {
				ImGui::TableSetColumnIndex(slot + 1);
				ImGui::PushID(i * 10 + slot);

				bool isListeningThis = app.inputCapture.active &&
				                       app.inputCapture.targetKey == gbaKey &&
				                       app.inputCapture.targetSlot == slot;
				bool isSlotActive = !isListeningThis && liveEval.slotActive[gbaKey][slot];
				const rbgba::InputBinding& b = app.settings.input.bindings[gbaKey][slot];
				std::string btnLabel = isListeningThis ? "Listening..." : rbgba::formatBindingLabel(b, activeCtrl);

				bool pushedColors = false;
				if (isListeningThis) {
					ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.80f, 0.50f, 0.16f, 1.0f));
					ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.88f, 0.58f, 0.22f, 1.0f));
					pushedColors = true;
				} else if (isSlotActive) {
					ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.56f, 0.28f, 1.0f));
					ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.66f, 0.36f, 1.0f));
					pushedColors = true;
				} else if (!b.isBound()) {
					ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.20f, 0.26f, 1.0f));
					ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.27f, 0.34f, 1.0f));
					pushedColors = true;
				}

				float availW = ImGui::GetContentRegionAvail().x;
				float clearW = 26.0f;
				float bindW = std::max(60.0f, availW - clearW - ImGui::GetStyle().ItemSpacing.x);
				if (ImGui::Button(btnLabel.c_str(), ImVec2(bindW, 0))) {
					rbgba::beginCapture(app.inputCapture, &app.events, gbaKey, slot, false, 0, SDL_GetTicks());
					app.inputCapture.feedback.clear();
				}
				if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
					app.settings.input.bindings[gbaKey][slot] = rbgba::InputBinding();
					if (isListeningThis) {
						rbgba::cancelCapture(app.inputCapture);
					}
					saveAppConfig(app);
				}

				if (pushedColors) {
					ImGui::PopStyleColor(2);
				}

				ImGui::SameLine();
				ImGui::BeginDisabled(!b.isBound());
				if (ImGui::Button("X", ImVec2(clearW, 0))) {
					app.settings.input.bindings[gbaKey][slot] = rbgba::InputBinding();
					if (isListeningThis) {
						rbgba::cancelCapture(app.inputCapture);
					}
					saveAppConfig(app);
				}
				ImGui::EndDisabled();

				ImGui::PopID();
			}
		}
		ImGui::EndTable();
	}

	ImGui::Spacing();
	if (!app.inputCapture.active) {
		if (rawInputsSummary.empty()) {
			ImGui::TextDisabled("Live Inputs: (none)");
		} else {
			ImGui::TextWrapped("Live Inputs: %s", rawInputsSummary.c_str());
		}
		if (app.settings.input.sourceMode == rbgba::INPUT_SOURCE_BOTH && liveEval.anyKeyboardActive && liveEval.anyControllerActive) {
			ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.28f, 1.0f),
			                   "Warning: Keyboard and Controller are both firing! If Steam/DS4Windows is mapping buttons to keys, switch Input Source to 'Controller Only'.");
		}
	}

	ImGui::TextDisabled("Hotkeys: Alt+Enter Fullscreen | Ctrl+H HUD | Ctrl+M Menu | F12 Screenshot | Tab FF | ` Rewind");
	ImGui::SameLine(ImGui::GetContentRegionAvail().x - 86);
	if (ImGui::Button("Close", ImVec2(90, 0))) {
		app.showControlsWindow = false;
		rbgba::cancelCapture(app.inputCapture);
	}

	ImGui::End();
}

} // namespace ui
} // namespace rbgba
