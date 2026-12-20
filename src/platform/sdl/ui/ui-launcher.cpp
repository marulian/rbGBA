/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "ui-state.h"

#include <mgba/core/version.h>

#include "imgui.h"

#include <algorithm>
#include <cstdio>

namespace rbgba {
namespace ui {

static void renderBanner(AppRuntime& app) {
	if (app.statusBanner.empty()) {
		return;
	}
	ImVec4 bg = app.statusIsError ? ImVec4(0.45f, 0.14f, 0.14f, 0.90f) : ImVec4(0.14f, 0.28f, 0.45f, 0.90f);
	ImGui::PushStyleColor(ImGuiCol_ChildBg, bg);
	ImGui::BeginChild("StatusBanner", ImVec2(-1, 38), ImGuiChildFlags_Border);
	ImGui::AlignTextToFramePadding();
	ImGui::TextWrapped("%s", app.statusBanner.c_str());
	ImGui::SameLine(ImGui::GetContentRegionAvail().x - 24);
	if (ImGui::SmallButton("X")) {
		app.statusBanner.clear();
	}
	ImGui::EndChild();
	ImGui::PopStyleColor();
	ImGui::Spacing();
}

static void renderSinglePlayerTab(AppRuntime& app) {
	ImGui::TextUnformatted("ROM File (GBA / GB / GBC)");
	ImGui::SetNextItemWidth(-105);
	ImGui::InputText("##lastRom", app.bufLastRom, sizeof(app.bufLastRom));
	ImGui::SameLine();
	if (ImGui::Button("Browse...##spRom", ImVec2(95, 0))) {
		requestFilePick(app, DIALOG_ALL_ROMS, TARGET_SP_ROM, 0, app.settings.lastRomDir);
	}
	ImGui::TextDisabled("Tip: You can also drag and drop a ROM file onto this window.");

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();

	ImGui::SliderInt("Run-Ahead Frames", &app.settings.runAheadFrames, 0, mCORE_RUNAHEAD_MAX_FRAMES, "%d frames");
	ImGui::TextDisabled("0 = disabled. 1-4 frames reduces input latency on GBA & GB/GBC.");

	ImGui::Spacing();
	ImGui::Checkbox("Use External BIOS", &app.settings.useBios);
	if (app.settings.useBios) {
		ImGui::SetNextItemWidth(-105);
		ImGui::InputText("##biosPath", app.bufBios, sizeof(app.bufBios));
		ImGui::SameLine();
		if (ImGui::Button("Browse...##bios", ImVec2(95, 0))) {
			requestFilePick(app, DIALOG_BIOS, TARGET_BIOS, 0, app.settings.lastRomDir);
		}
	}

	ImGui::Spacing();
	if (!app.settings.recentRoms.empty()) {
		ImGui::TextUnformatted("Recent ROMs");
		ImGui::BeginChild("RecentList", ImVec2(-1, 130), ImGuiChildFlags_Border);
		for (size_t i = 0; i < app.settings.recentRoms.size(); ++i) {
			const std::string& r = app.settings.recentRoms[i];
			std::string label = basenameOf(r) + "##rec" + std::to_string(i);
			if (ImGui::Selectable(label.c_str(), app.settings.lastRom == r, ImGuiSelectableFlags_AllowDoubleClick)) {
				snprintf(app.bufLastRom, sizeof(app.bufLastRom), "%s", r.c_str());
				app.settings.lastRom = r;
				if (ImGui::IsMouseDoubleClicked(0)) {
					syncSettingsFromBuffers(app);
					startSinglePlayer(app, app.settings.lastRom, nullptr);
				}
			}
			if (ImGui::IsItemHovered()) {
				ImGui::SetTooltip("%s", r.c_str());
			}
		}
		ImGui::EndChild();
	}

	ImGui::Spacing();
	if (ImGui::Button("Play Single Player", ImVec2(200, 38))) {
		syncSettingsFromBuffers(app);
		startSinglePlayer(app, app.settings.lastRom, nullptr);
	}
}

static void renderNetplayTab(AppRuntime& app) {
	ImGui::TextUnformatted("Role");
	ImGui::RadioButton("Host Game", &app.settings.netplayMode, 0);
	ImGui::SameLine();
	ImGui::RadioButton("Join Game", &app.settings.netplayMode, 1);

	ImGui::Spacing();
	ImGui::TextUnformatted("Your GBA ROM");
	ImGui::SetNextItemWidth(-105);
	ImGui::InputText("##netRom", app.bufNetRom, sizeof(app.bufNetRom));
	ImGui::SameLine();
	if (ImGui::Button("Browse...##npRom", ImVec2(95, 0))) {
		requestFilePick(app, DIALOG_GBA_ROMS, TARGET_NETPLAY_ROM, 0, app.settings.lastRomDir);
	}

	ImGui::Spacing();
	ImGui::Checkbox("Online (room code, works behind NAT / routers)", &app.settings.netplayUseRoomCode);
	if (app.settings.netplayUseRoomCode) {
		ImGui::TextDisabled("A rendezvous server only introduces the players; game traffic then flows peer-to-peer.");
		textFieldWithKeys("Rendezvous server", "##rvHost", app.bufRendezvousHost, sizeof(app.bufRendezvousHost), OSK_TEXT, 200);
		intFieldWithKeys("Server port", "##rvPort", &app.settings.netplayRendezvousPort, 1, 65535);
		if (app.settings.netplayMode == 0) {
			ImGui::SliderInt("Players", &app.settings.netplayPlayers, 2, mCORE_NETPLAY_MAX_PLAYERS, "%d players");
			ImGui::TextDisabled("Your room code is shown once the session is created.");
		} else {
			textFieldWithKeys("Room code", "##roomCode", app.bufRoomCode, sizeof(app.bufRoomCode), OSK_CODE, RBGBA_RV_CODE_LEN,
			                  ImGuiInputTextFlags_CharsUppercase | ImGuiInputTextFlags_CharsNoBlank);
		}
	} else if (app.settings.netplayMode == 0) {
		intFieldWithKeys("UDP Port", "##hostPort", &app.settings.netplayHostPort, 1, 65535);
		ImGui::SliderInt("Players", &app.settings.netplayPlayers, 2, mCORE_NETPLAY_MAX_PLAYERS, "%d players");
	} else {
		textFieldWithKeys("Host IP / Address", "##joinHost", app.bufJoinHost, sizeof(app.bufJoinHost), OSK_TEXT, 200);
		intFieldWithKeys("UDP Port", "##joinPort", &app.settings.netplayJoinPort, 1, 65535);
	}

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();

	ImGui::SliderInt("Input Delay", &app.settings.netplayDelay, 0, 6, "%d frames");
	ImGui::SliderInt("Max Rollback", &app.settings.netplayMaxRollback, 1, mCORE_NETPLAY_MAX_ROLLBACK, "%d frames");
	ImGui::SliderInt("Netplay Run-Ahead", &app.settings.netplayRunAhead, 0, mCORE_NETPLAY_MAX_RUN_AHEAD, "%d frames");
	ImGui::TextDisabled("Shadow run-ahead uses 2xN GBA cores on a dedicated thread.");
	ImGui::SliderInt("Audio Buffer", &app.settings.netplayAudioBufferMs, 0, 250, "%d ms");
	ImGui::TextDisabled("Extra audio queued during netplay so rollbacks and peer waits\ndo not crackle. Higher = smoother music, later sound effects.");

	ImGui::Spacing();
	ImGui::Checkbox("Paired / Mixed ROMs per Slot", &app.settings.netplayMixedRoms);
	if (app.settings.netplayMixedRoms) {
		ImGui::BeginChild("MixedRomsBox", ImVec2(-1, 155), ImGuiChildFlags_Border);
		if (app.settings.netplayMode == 1) {
			const char* slotItems[] = { "Auto (match ROM)", "Slot 2 (P2)", "Slot 3 (P3)", "Slot 4 (P4)" };
			ImGui::Combo("Requested Slot", &app.settings.netplayRequestedSlot, slotItems, 4);
		}
		ImGui::TextUnformatted("2P Remote ROM (optional shorthand):");
		ImGui::SetNextItemWidth(-105);
		ImGui::InputText("##remoteRom", app.bufRemoteRom, sizeof(app.bufRemoteRom));
		ImGui::SameLine();
		if (ImGui::Button("Browse##remRom", ImVec2(95, 0))) {
			requestFilePick(app, DIALOG_GBA_ROMS, TARGET_NETPLAY_REMOTE_ROM, 0, app.settings.lastRomDir);
		}
		for (int s = 0; s < mCORE_NETPLAY_MAX_PLAYERS; ++s) {
			char label[32];
			snprintf(label, sizeof(label), "Slot %d ROM", s + 1);
			ImGui::SetNextItemWidth(-105);
			ImGui::InputText(label, app.bufSlotRoms[s], sizeof(app.bufSlotRoms[s]));
			ImGui::SameLine();
			char btn[32];
			snprintf(btn, sizeof(btn), "Browse##s%d", s);
			if (ImGui::Button(btn, ImVec2(95, 0))) {
				requestFilePick(app, DIALOG_GBA_ROMS, TARGET_NETPLAY_SLOT_ROM, s, app.settings.lastRomDir);
			}
		}
		ImGui::EndChild();
	}

	ImGui::Spacing();
	const char* actionLabel = (app.settings.netplayMode == 0) ? "Host Session" : "Join Session";
	if (ImGui::Button(actionLabel, ImVec2(200, 38))) {
		syncSettingsFromBuffers(app);
		NetplayLaunchParams p;
		p.isHost = (app.settings.netplayMode == 0);
		p.localRom = app.settings.netplayRom;
		p.hostPort = app.settings.netplayHostPort;
		p.joinHost = app.settings.netplayJoinHost;
		p.joinPort = app.settings.netplayJoinPort;
		p.useRendezvous = app.settings.netplayUseRoomCode;
		p.rendezvousHost = app.settings.netplayRendezvousHost;
		p.rendezvousPort = app.settings.netplayRendezvousPort;
		p.roomCode = app.settings.netplayRoomCode;
		p.numPlayers = app.settings.netplayPlayers;
		p.requestedSlot = app.settings.netplayRequestedSlot;
		p.inputDelay = app.settings.netplayDelay;
		p.maxRollback = app.settings.netplayMaxRollback;
		p.runAheadFrames = app.settings.netplayRunAhead;
		p.biosPath = app.settings.biosPath;
		p.useBios = app.settings.useBios;
		if (app.settings.netplayMixedRoms) {
			p.remoteRom = app.settings.netplayRemoteRom;
			for (int s = 0; s < mCORE_NETPLAY_MAX_PLAYERS; ++s) {
				p.slotRoms[s] = app.settings.netplaySlotRoms[s];
			}
		}
		startNetplay(app, p);
	}
}

static void renderSettingsTab(AppRuntime& app) {
	ImGui::TextUnformatted("Display");
	ImGui::Checkbox("Lock Aspect Ratio", &app.settings.lockAspectRatio);
	ImGui::Checkbox("Integer Scaling", &app.settings.integerScaling);
	ImGui::Checkbox("Interframe Blending", &app.settings.interframeBlending);
	ImGui::Checkbox("Bilinear Filtering (Linear vs Nearest)", &app.settings.linearFilter);
	ImGui::Checkbox("Show In-Game HUD Overlay (Ctrl+H)", &app.settings.showHud);
	ImGui::Checkbox("On-Screen Touch Controls", &app.settings.showTouchControls);
	if (app.settings.showTouchControls) {
		ImGui::Checkbox("Auto-Hide Touch Overlay When Gamepad Connected", &app.settings.autoHideTouchWithGamepad);
	}

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();
	ImGui::TextUnformatted("Audio");
	if (ImGui::Checkbox("Mute Audio", &app.settings.muted)) {
		applyAudioVolume(app);
	}
	ImGui::Checkbox("Mute During Fast Forward", &app.settings.fastForwardMute);
	if (ImGui::SliderInt("Volume", &app.settings.volume, 0, 100, "%d%%")) {
		applyAudioVolume(app);
	}

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();
	ImGui::TextUnformatted("Controls");
	SDL_GameController* activeCtrl = rbgba::findSelectedController(app.settings.input, &app.events);
	for (int i = 0; i < GBA_KEY_MAX; ++i) {
		GBAKey k = rbgba::kDisplayKeyOrder[i];
		std::string s0 = rbgba::formatBindingLabel(app.settings.input.bindings[k][0], activeCtrl);
		std::string s1 = rbgba::formatBindingLabel(app.settings.input.bindings[k][1], activeCtrl);
		ImGui::BulletText("%s: %s  |  %s", rbgba::gbaKeyDisplayName(k), s0.c_str(), s1.c_str());
	}
	ImGui::TextDisabled("Hotkeys: Alt+Enter (Fullscreen) | Ctrl+H (HUD) | Ctrl+M (Menu) | F12 (Screenshot) | Tab (FF)");
	ImGui::Spacing();
	if (ImGui::Button("Configure Controls...", ImVec2(200, 32))) {
		app.showControlsWindow = true;
	}
	ImGui::SameLine();
	if (ImGui::Button("Open Full Settings...", ImVec2(200, 32))) {
		openSettingsWindow(app);
	}

	ImGui::Spacing();
	if (ImGui::Button("Save Settings")) {
		syncSettingsFromBuffers(app);
		saveAppConfig(app);
		setInfoBanner(app, "Settings saved.");
	}
}

void renderLauncher(AppRuntime& app) {
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowPos(vp->WorkPos);
	ImGui::SetNextWindowSize(vp->WorkSize);
	ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings;

	ImGui::Begin("Launcher", nullptr, flags);

	ImGui::TextColored(ImVec4(0.45f, 0.72f, 1.0f, 1.0f), "rbGBA");
	ImGui::SameLine();
	if (vp->WorkSize.x < 780.0f) {
		ImGui::TextDisabled("GBA/GB/GBC | Netplay & Run-Ahead (mGBA %s)", projectVersion);
	} else {
		ImGui::TextDisabled("GBA / GB / GBC Emulator with Rollback Netplay & Run-Ahead (based on mGBA %s)", projectVersion);
	}
	ImGui::Separator();
	ImGui::Spacing();

	renderBanner(app);

	if (ImGui::BeginTabBar("MainTabs")) {
		if (ImGui::BeginTabItem("Single Player")) {
			ImGui::Spacing();
			renderSinglePlayerTab(app);
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem("Netplay (2-4P GBA)")) {
			ImGui::Spacing();
			renderNetplayTab(app);
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem("Settings")) {
			ImGui::Spacing();
			renderSettingsTab(app);
			ImGui::EndTabItem();
		}
		ImGui::EndTabBar();
	}

	ImGui::End();
}

void renderLobbyModal(AppRuntime& app) {
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
	ImGui::SetNextWindowSize(ImVec2(std::min(460.0f, vp->WorkSize.x - 24.0f), 0));
	ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;

	ImGui::Begin("Netplay Lobby", nullptr, flags);

	if (app.npParams.isHost) {
		if (app.npParams.useRendezvous) {
			ImGui::Text("Hosting %dP GBA Netplay online", app.npParams.numPlayers);
		} else {
			ImGui::Text("Hosting %dP GBA Netplay on UDP port %d", app.npParams.numPlayers, app.npParams.hostPort);
		}
	} else if (app.npParams.useRendezvous) {
		ImGui::Text("Joining room %s...", app.npParams.roomCode.c_str());
	} else {
		ImGui::Text("Connecting to %s:%d...", app.npParams.joinHost.c_str(), app.npParams.joinPort);
	}
	ImGui::Separator();
	ImGui::Spacing();
	if (app.npParams.isHost && app.npParams.useRendezvous) {
		char roomCodeBuf[RBGBA_RV_CODE_LEN + 2] = {};
		if (app.netplayCtxInit && mCoreNetplayGetRoomCode(&app.netplayCtx, roomCodeBuf, sizeof(roomCodeBuf))) {
			ImGui::TextUnformatted("Room code (share it with your friends):");
			ImGui::SetWindowFontScale(2.2f);
			ImGui::TextColored(ImVec4(0.35f, 0.90f, 0.45f, 1.0f), "%s", roomCodeBuf);
			ImGui::SetWindowFontScale(1.0f);
		} else {
			ImGui::TextUnformatted("Registering room with the rendezvous server...");
		}
		ImGui::Spacing();
	}

	int stage = app.netplayCtx.lobbyStage;
	int count = app.netplayCtx.lobbyConnectedCount;
	uint8_t mask = app.netplayCtx.lobbyConnectedMask;
	int total = app.npParams.isHost ? app.npParams.numPlayers : (app.netplayCtx.numPlayers > 0 ? app.netplayCtx.numPlayers : 2);

	const char* stageText = "Initializing...";
	if (stage == 1) {
		stageText = app.npParams.isHost ? "Waiting for players to join..." : "Joining lobby...";
	} else if (stage == 2) {
		stageText = "Synchronizing save files & starting lockstep...";
	} else if (stage == 3) {
		stageText = "Ready! Starting game...";
	}
	ImGui::TextUnformatted(stageText);
	ImGui::Spacing();

	if (stage >= 1) {
		ImGui::Text("Connected Players: %d / %d", count, total);
		for (int s = 0; s < total; ++s) {
			bool connected = (mask & (1u << s)) != 0;
			ImGui::TextColored(connected ? ImVec4(0.35f, 0.90f, 0.45f, 1.0f) : ImVec4(0.60f, 0.62f, 0.68f, 1.0f),
			                   "  Player %d: %s", s + 1, connected ? "Connected" : "Waiting...");
		}
	}

	ImGui::Spacing();
	if (ImGui::Button("Cancel", ImVec2(120, 32))) {
		app.handshakeAbort = true;
	}
	ImGui::End();
}

} // namespace ui
} // namespace rbgba
