/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "rbgba-ui.h"
#include "rbgba-input.h"
#include "main.h"

#include <mgba/core/cheats.h>
#include <mgba/core/config.h>
#include <mgba/core/core.h>
#include <mgba/core/input.h>
#include <mgba/core/log.h>
#include <mgba/core/netplay.h>
#include <mgba/core/serialize.h>
#include <mgba/core/sync.h>
#include <mgba/core/thread.h>
#include <mgba/core/version.h>
#include <mgba/feature/commandline.h>
#include <mgba/internal/gba/input.h>
#include <mgba-util/threading.h>
#include <mgba-util/vfs.h>

#include <SDL.h>
#ifdef RBGBA_UI_USE_GLES
#include <GLES2/gl2.h>
#include "imgui_impl_opengl3.h"
#else
#include <SDL_opengl.h>
#include "imgui_impl_opengl2.h"
#endif

#include "imgui.h"
#include "imgui_impl_sdl2.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#include <direct.h>
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef __ANDROID__
#include <jni.h>
#include <mutex>
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#define RBGBA_PORT "sdl"
#define RBGBA_MAX_RECENTS 10

namespace {

enum SessionState {
	SESSION_IDLE = 0,
	SESSION_NETPLAY_CONNECTING = 1,
	SESSION_RUNNING = 2
};

struct UiSettings {
	// Single-player
	std::string lastRom;
	std::string lastRomDir;
	std::string biosPath;
	bool useBios = true;
	std::vector<std::string> recentRoms;
	int runAheadFrames = 0;
	int windowScale = 3;
	bool fullscreen = false;
	bool lockAspectRatio = true;
	bool integerScaling = false;
	bool linearFilter = false;
	bool showHud = true;
	int volume = 100;
	bool muted = false;

	// Netplay
	int netplayMode = 0; // 0 = Host, 1 = Join
	std::string netplayRom;
	int netplayHostPort = 23456;
	std::string netplayJoinHost = "127.0.0.1";
	int netplayJoinPort = 23456;
	int netplayPlayers = 2;
	int netplayDelay = 1;
	int netplayMaxRollback = 6;
	int netplayRunAhead = 0;
	int netplayAudioBufferMs = 80; // audio jitter buffer, absorbs rollback/stall hitches
	bool netplayMixedRoms = false;
	std::string netplayRemoteRom;
	std::string netplaySlotRoms[mCORE_NETPLAY_MAX_PLAYERS];
	int netplayRequestedSlot = 0; // 0 = Auto, 1..3
	bool netplayUseRoomCode = false; // true: connect through the rendezvous server using a room code
	std::string netplayRendezvousHost;
	int netplayRendezvousPort = RBGBA_RV_DEFAULT_PORT;
	std::string netplayRoomCode;

	// Input
	rbgba::InputConfig input;
#ifdef __ANDROID__
	bool showTouchControls = true;
#else
	bool showTouchControls = false;
#endif
	bool autoHideTouchWithGamepad = true;

	UiSettings() {
		rbgba::initDefaultInputConfig(input);
	}
};

static std::string trimStr(const std::string& s) {
	size_t a = 0;
	while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) {
		++a;
	}
	size_t b = s.size();
	while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) {
		--b;
	}
	return s.substr(a, b - a);
}

static std::string basenameOf(const std::string& path) {
	size_t pos = path.find_last_of("/\\");
	if (pos == std::string::npos) {
		return path;
	}
	return path.substr(pos + 1);
}

static std::string dirnameOf(const std::string& path) {
	size_t pos = path.find_last_of("/\\");
	if (pos == std::string::npos) {
		return "";
	}
	return path.substr(0, pos);
}

static std::string getUiIniPath() {
	char dir[PATH_MAX] = {0};
	const char* dataDir = getenv("RBGBA_DATA_DIR");
	if (dataDir && dataDir[0]) {
		snprintf(dir, sizeof(dir), "%s", dataDir);
	} else {
		mCoreConfigDirectory(dir, sizeof(dir));
	}
#ifdef _WIN32
	_mkdir(dir);
#else
	mkdir(dir, 0755);
#endif
	std::string path(dir);
	if (!path.empty() && path.back() != '/' && path.back() != '\\') {
		path += PATH_SEP;
	}
	path += "rbgba-ui.ini";
	return path;
}

static void addRecentRom(UiSettings& cfg, const std::string& romPath) {
	if (romPath.empty()) {
		return;
	}
	auto it = std::remove(cfg.recentRoms.begin(), cfg.recentRoms.end(), romPath);
	cfg.recentRoms.erase(it, cfg.recentRoms.end());
	cfg.recentRoms.insert(cfg.recentRoms.begin(), romPath);
	if (cfg.recentRoms.size() > RBGBA_MAX_RECENTS) {
		cfg.recentRoms.resize(RBGBA_MAX_RECENTS);
	}
	std::string dir = dirnameOf(romPath);
	if (!dir.empty()) {
		cfg.lastRomDir = dir;
	}
}

static void loadUiSettings(UiSettings& cfg) {
	std::string path = getUiIniPath();
	FILE* f = fopen(path.c_str(), "rb");
	if (!f) {
		return;
	}
	char line[2048];
	while (fgets(line, sizeof(line), f)) {
		std::string s = trimStr(line);
		if (s.empty() || s[0] == '#' || s[0] == ';') {
			continue;
		}
		size_t eq = s.find('=');
		if (eq == std::string::npos) {
			continue;
		}
		std::string k = trimStr(s.substr(0, eq));
		std::string v = trimStr(s.substr(eq + 1));

		if (k == "lastRom") cfg.lastRom = v;
		else if (k == "lastRomDir") cfg.lastRomDir = v;
		else if (k == "biosPath") cfg.biosPath = v;
		else if (k == "useBios") cfg.useBios = (atoi(v.c_str()) != 0);
		else if (k == "runAheadFrames") cfg.runAheadFrames = std::max(0, std::min(mCORE_RUNAHEAD_MAX_FRAMES, atoi(v.c_str())));
		else if (k == "windowScale") cfg.windowScale = std::max(1, std::min(6, atoi(v.c_str())));
		else if (k == "fullscreen") cfg.fullscreen = (atoi(v.c_str()) != 0);
		else if (k == "lockAspectRatio") cfg.lockAspectRatio = (atoi(v.c_str()) != 0);
		else if (k == "integerScaling") cfg.integerScaling = (atoi(v.c_str()) != 0);
		else if (k == "linearFilter") cfg.linearFilter = (atoi(v.c_str()) != 0);
		else if (k == "showHud") cfg.showHud = (atoi(v.c_str()) != 0);
		else if (k == "showTouchControls") cfg.showTouchControls = (atoi(v.c_str()) != 0);
		else if (k == "autoHideTouchWithGamepad") cfg.autoHideTouchWithGamepad = (atoi(v.c_str()) != 0);
		else if (k == "volume") cfg.volume = std::max(0, std::min(100, atoi(v.c_str())));
		else if (k == "muted") cfg.muted = (atoi(v.c_str()) != 0);
		else if (k == "netplayMode") cfg.netplayMode = (atoi(v.c_str()) != 0) ? 1 : 0;
		else if (k == "netplayRom") cfg.netplayRom = v;
		else if (k == "netplayHostPort") cfg.netplayHostPort = std::max(1, std::min(65535, atoi(v.c_str())));
		else if (k == "netplayJoinHost") cfg.netplayJoinHost = v.empty() ? "127.0.0.1" : v;
		else if (k == "netplayJoinPort") cfg.netplayJoinPort = std::max(1, std::min(65535, atoi(v.c_str())));
		else if (k == "netplayPlayers") cfg.netplayPlayers = std::max(2, std::min(mCORE_NETPLAY_MAX_PLAYERS, atoi(v.c_str())));
		else if (k == "netplayDelay") cfg.netplayDelay = std::max(0, std::min(6, atoi(v.c_str())));
		else if (k == "netplayMaxRollback") cfg.netplayMaxRollback = std::max(1, std::min(mCORE_NETPLAY_MAX_ROLLBACK, atoi(v.c_str())));
		else if (k == "netplayRunAhead") cfg.netplayRunAhead = std::max(0, std::min(mCORE_NETPLAY_MAX_RUN_AHEAD, atoi(v.c_str())));
		else if (k == "netplayAudioBufferMs") cfg.netplayAudioBufferMs = std::max(0, std::min(250, atoi(v.c_str())));
		else if (k == "netplayMixedRoms") cfg.netplayMixedRoms = (atoi(v.c_str()) != 0);
		else if (k == "netplayRemoteRom") cfg.netplayRemoteRom = v;
		else if (k == "netplayRequestedSlot") cfg.netplayRequestedSlot = std::max(0, std::min(3, atoi(v.c_str())));
		else if (k == "netplayUseRoomCode") cfg.netplayUseRoomCode = (atoi(v.c_str()) != 0);
		else if (k == "netplayRendezvousHost") cfg.netplayRendezvousHost = v;
		else if (k == "netplayRendezvousPort") cfg.netplayRendezvousPort = std::max(1, std::min(65535, atoi(v.c_str())));
		else if (k == "netplayRoomCode") cfg.netplayRoomCode = v;
		else if (k == "inputLeftStickAsDpad") cfg.input.leftStickAsDpad = (atoi(v.c_str()) != 0);
		else if (k == "inputDeadzone") cfg.input.deadzone = std::max(rbgba::kMinDeadzone, std::min(rbgba::kMaxDeadzone, atoi(v.c_str())));
		else if (k == "inputDeviceGuid") cfg.input.selectedDeviceGuid = v;
		else if (k == "inputDeviceOrdinal") cfg.input.selectedDeviceOrdinal = std::max(0, atoi(v.c_str()));
		else if (k == "inputSourceMode") {
			int m = std::max(0, std::min(2, atoi(v.c_str())));
			cfg.input.sourceMode = (rbgba::InputSourceMode) m;
		}
		else if (k.rfind("inputBind.", 0) == 0) {
			std::string rest = k.substr(10);
			size_t dot = rest.rfind('.');
			if (dot != std::string::npos) {
				std::string keyName = rest.substr(0, dot);
				int slot = atoi(rest.substr(dot + 1).c_str());
				GBAKey gbaKey = GBA_KEY_NONE;
				if (rbgba::parseGbaKeyConfigName(keyName, gbaKey) && slot >= 0 && slot < rbgba::kInputSlotCount) {
					rbgba::InputBinding parsed;
					if (rbgba::deserializeBinding(v, parsed)) {
						cfg.input.bindings[gbaKey][slot] = parsed;
					}
				}
			}
		}
		else if (k.rfind("netplaySlotRom", 0) == 0 && k.size() == 15) {
			int idx = k[14] - '0';
			if (idx >= 0 && idx < mCORE_NETPLAY_MAX_PLAYERS) {
				cfg.netplaySlotRoms[idx] = v;
			}
		} else if (k.rfind("recent", 0) == 0 && !v.empty()) {
			if (cfg.recentRoms.size() < RBGBA_MAX_RECENTS) {
				if (std::find(cfg.recentRoms.begin(), cfg.recentRoms.end(), v) == cfg.recentRoms.end()) {
					cfg.recentRoms.push_back(v);
				}
			}
		}
	}
	fclose(f);
}

static void saveUiSettings(const UiSettings& cfg) {
	std::string path = getUiIniPath();
	FILE* f = fopen(path.c_str(), "wb");
	if (!f) {
		return;
	}
	fprintf(f, "lastRom=%s\n", cfg.lastRom.c_str());
	fprintf(f, "lastRomDir=%s\n", cfg.lastRomDir.c_str());
	fprintf(f, "biosPath=%s\n", cfg.biosPath.c_str());
	fprintf(f, "useBios=%d\n", cfg.useBios ? 1 : 0);
	fprintf(f, "runAheadFrames=%d\n", cfg.runAheadFrames);
	fprintf(f, "windowScale=%d\n", cfg.windowScale);
	fprintf(f, "fullscreen=%d\n", cfg.fullscreen ? 1 : 0);
	fprintf(f, "lockAspectRatio=%d\n", cfg.lockAspectRatio ? 1 : 0);
	fprintf(f, "integerScaling=%d\n", cfg.integerScaling ? 1 : 0);
	fprintf(f, "linearFilter=%d\n", cfg.linearFilter ? 1 : 0);
	fprintf(f, "showHud=%d\n", cfg.showHud ? 1 : 0);
	fprintf(f, "showTouchControls=%d\n", cfg.showTouchControls ? 1 : 0);
	fprintf(f, "autoHideTouchWithGamepad=%d\n", cfg.autoHideTouchWithGamepad ? 1 : 0);
	fprintf(f, "volume=%d\n", cfg.volume);
	fprintf(f, "muted=%d\n", cfg.muted ? 1 : 0);

	fprintf(f, "netplayMode=%d\n", cfg.netplayMode);
	fprintf(f, "netplayRom=%s\n", cfg.netplayRom.c_str());
	fprintf(f, "netplayHostPort=%d\n", cfg.netplayHostPort);
	fprintf(f, "netplayJoinHost=%s\n", cfg.netplayJoinHost.c_str());
	fprintf(f, "netplayJoinPort=%d\n", cfg.netplayJoinPort);
	fprintf(f, "netplayPlayers=%d\n", cfg.netplayPlayers);
	fprintf(f, "netplayDelay=%d\n", cfg.netplayDelay);
	fprintf(f, "netplayMaxRollback=%d\n", cfg.netplayMaxRollback);
	fprintf(f, "netplayRunAhead=%d\n", cfg.netplayRunAhead);
	fprintf(f, "netplayAudioBufferMs=%d\n", cfg.netplayAudioBufferMs);
	fprintf(f, "netplayMixedRoms=%d\n", cfg.netplayMixedRoms ? 1 : 0);
	fprintf(f, "netplayRemoteRom=%s\n", cfg.netplayRemoteRom.c_str());
	fprintf(f, "netplayRequestedSlot=%d\n", cfg.netplayRequestedSlot);
	fprintf(f, "netplayUseRoomCode=%d\n", cfg.netplayUseRoomCode ? 1 : 0);
	fprintf(f, "netplayRendezvousHost=%s\n", cfg.netplayRendezvousHost.c_str());
	fprintf(f, "netplayRendezvousPort=%d\n", cfg.netplayRendezvousPort);
	fprintf(f, "netplayRoomCode=%s\n", cfg.netplayRoomCode.c_str());
	for (int i = 0; i < mCORE_NETPLAY_MAX_PLAYERS; ++i) {
		fprintf(f, "netplaySlotRom%d=%s\n", i, cfg.netplaySlotRoms[i].c_str());
	}
	for (size_t i = 0; i < cfg.recentRoms.size(); ++i) {
		fprintf(f, "recent%zu=%s\n", i, cfg.recentRoms[i].c_str());
	}
	fprintf(f, "inputLeftStickAsDpad=%d\n", cfg.input.leftStickAsDpad ? 1 : 0);
	fprintf(f, "inputDeadzone=%d\n", cfg.input.deadzone);
	fprintf(f, "inputDeviceGuid=%s\n", cfg.input.selectedDeviceGuid.c_str());
	fprintf(f, "inputDeviceOrdinal=%d\n", cfg.input.selectedDeviceOrdinal);
	fprintf(f, "inputSourceMode=%d\n", (int) cfg.input.sourceMode);
	for (int k = 0; k < GBA_KEY_MAX; ++k) {
		for (int s = 0; s < rbgba::kInputSlotCount; ++s) {
			fprintf(f, "inputBind.%s.%d=%s\n",
			        rbgba::gbaKeyConfigName((GBAKey) k),
			        s,
			        rbgba::serializeBinding(cfg.input.bindings[k][s]).c_str());
		}
	}
	fclose(f);
}

enum FileDialogKind {
	DIALOG_ALL_ROMS = 0,
	DIALOG_GBA_ROMS = 1,
	DIALOG_BIOS = 2
};

enum FileTargetKind {
	TARGET_NONE = 0,
	TARGET_SP_ROM,
	TARGET_OPEN_AND_PLAY,
	TARGET_BIOS,
	TARGET_NETPLAY_ROM,
	TARGET_NETPLAY_REMOTE_ROM,
	TARGET_NETPLAY_SLOT_ROM
};

#ifdef __ANDROID__
static std::mutex s_androidPickMutex;
static bool s_androidPickReady = false;
static bool s_androidPickCancelled = false;
static std::string s_androidPickedPath;

static void androidOpenDocumentPicker(int kind) {
	JNIEnv* env = (JNIEnv*) SDL_AndroidGetJNIEnv();
	jobject activity = (jobject) SDL_AndroidGetActivity();
	if (!env || !activity) {
		return;
	}
	jclass cls = env->GetObjectClass(activity);
	if (cls) {
		jmethodID mid = env->GetMethodID(cls, "openDocumentPicker", "(I)V");
		if (mid) {
			env->CallVoidMethod(activity, mid, (jint) kind);
		}
		env->DeleteLocalRef(cls);
	}
	env->DeleteLocalRef(activity);
}
#endif

#ifndef _WIN32
struct FileBrowserEntry {
	std::string name;
	std::string fullPath;
	bool isDir = false;
};

struct FileBrowserState {
	bool open = false;
	bool requestPopup = false;
	bool showAllFiles = false;
	FileDialogKind kind = DIALOG_ALL_ROMS;
	FileTargetKind target = TARGET_NONE;
	int slotIndex = 0;
	std::string currentDir;
	std::string selectedPath;
	std::vector<FileBrowserEntry> entries;
};

static bool hasMatchingExtension(const std::string& name, FileDialogKind kind) {
	size_t dot = name.find_last_of('.');
	if (dot == std::string::npos) {
		return false;
	}
	std::string ext = name.substr(dot);
	for (size_t i = 0; i < ext.size(); ++i) {
		ext[i] = (char) tolower((unsigned char) ext[i]);
	}
	if (kind == DIALOG_ALL_ROMS) {
		return ext == ".gba" || ext == ".gb" || ext == ".gbc" || ext == ".zip" || ext == ".7z";
	}
	if (kind == DIALOG_GBA_ROMS) {
		return ext == ".gba" || ext == ".zip" || ext == ".7z";
	}
	return ext == ".bin" || ext == ".rom";
}

static void refreshFileBrowserEntries(FileBrowserState& fb) {
	fb.entries.clear();
	if (fb.currentDir.empty()) {
		const char* home = getenv("HOME");
		fb.currentDir = (home && home[0]) ? home : "/";
	}
	DIR* dir = opendir(fb.currentDir.c_str());
	if (!dir) {
		fb.currentDir = "/";
		dir = opendir("/");
		if (!dir) {
			return;
		}
	}
	std::vector<FileBrowserEntry> dirs;
	std::vector<FileBrowserEntry> files;
	struct dirent* ent;
	while ((ent = readdir(dir)) != nullptr) {
		std::string name(ent->d_name);
		if (name == "." || name == "..") {
			continue;
		}
		if (!name.empty() && name[0] == '.') {
			continue;
		}
		std::string full = fb.currentDir;
		if (full.back() != '/') {
			full += '/';
		}
		full += name;
		struct stat st;
		if (stat(full.c_str(), &st) != 0) {
			continue;
		}
		if (S_ISDIR(st.st_mode)) {
			FileBrowserEntry e;
			e.name = name;
			e.fullPath = full;
			e.isDir = true;
			dirs.push_back(e);
		} else if (S_ISREG(st.st_mode)) {
			if (fb.showAllFiles || hasMatchingExtension(name, fb.kind)) {
				FileBrowserEntry e;
				e.name = name;
				e.fullPath = full;
				e.isDir = false;
				files.push_back(e);
			}
		}
	}
	closedir(dir);
	auto cmp = [](const FileBrowserEntry& a, const FileBrowserEntry& b) {
		return a.name < b.name;
	};
	std::sort(dirs.begin(), dirs.end(), cmp);
	std::sort(files.begin(), files.end(), cmp);
	fb.entries.insert(fb.entries.end(), dirs.begin(), dirs.end());
	fb.entries.insert(fb.entries.end(), files.begin(), files.end());
}
#endif

#ifdef _WIN32
static bool openFileDialog(SDL_Window* window, FileDialogKind kind, const std::string& initialDir, std::string& outPath) {
	(void) window;
	wchar_t fileBuf[4096] = {0};
	std::wstring initDirW;
	if (!initialDir.empty()) {
		int needed = MultiByteToWideChar(CP_UTF8, 0, initialDir.c_str(), -1, nullptr, 0);
		if (needed > 0) {
			initDirW.resize((size_t) needed);
			MultiByteToWideChar(CP_UTF8, 0, initialDir.c_str(), -1, &initDirW[0], needed);
		}
	}

	OPENFILENAMEW ofn;
	ZeroMemory(&ofn, sizeof(ofn));
	ofn.lStructSize = sizeof(ofn);
	ofn.lpstrFile = fileBuf;
	ofn.nMaxFile = (DWORD) (sizeof(fileBuf) / sizeof(fileBuf[0]));
	ofn.nFilterIndex = 1;
	ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
	if (!initDirW.empty()) {
		ofn.lpstrInitialDir = initDirW.c_str();
	}

	if (kind == DIALOG_ALL_ROMS) {
		ofn.lpstrFilter = L"Game Boy / GBA ROMs (*.gba;*.gb;*.gbc;*.zip;*.7z)\0*.gba;*.gb;*.gbc;*.zip;*.7z\0All Files (*.*)\0*.*\0";
		ofn.lpstrTitle = L"Select ROM";
	} else if (kind == DIALOG_GBA_ROMS) {
		ofn.lpstrFilter = L"GBA ROMs (*.gba;*.zip;*.7z)\0*.gba;*.zip;*.7z\0All Files (*.*)\0*.*\0";
		ofn.lpstrTitle = L"Select GBA ROM";
	} else {
		ofn.lpstrFilter = L"BIOS Files (*.bin;*.rom)\0*.bin;*.rom\0All Files (*.*)\0*.*\0";
		ofn.lpstrTitle = L"Select BIOS File";
	}

	if (GetOpenFileNameW(&ofn)) {
		int needed = WideCharToMultiByte(CP_UTF8, 0, fileBuf, -1, nullptr, 0, nullptr, nullptr);
		if (needed > 0) {
			std::string utf8((size_t) needed, '\0');
			WideCharToMultiByte(CP_UTF8, 0, fileBuf, -1, &utf8[0], needed, nullptr, nullptr);
			if (!utf8.empty() && utf8.back() == '\0') {
				utf8.pop_back();
			}
			outPath = utf8;
			return true;
		}
	}
	return false;
}
#endif

static void applyImGuiTheme() {
	ImGui::StyleColorsDark();
	ImGuiStyle& style = ImGui::GetStyle();
	style.WindowRounding = 8.0f;
	style.ChildRounding = 6.0f;
	style.FrameRounding = 5.0f;
	style.PopupRounding = 6.0f;
	style.ScrollbarRounding = 6.0f;
	style.GrabRounding = 4.0f;
	style.TabRounding = 5.0f;
	style.FramePadding = ImVec2(10.0f, 6.0f);
	style.ItemSpacing = ImVec2(10.0f, 8.0f);
	style.WindowPadding = ImVec2(16.0f, 14.0f);

	ImVec4* c = style.Colors;
	c[ImGuiCol_WindowBg] = ImVec4(0.09f, 0.10f, 0.13f, 1.00f);
	c[ImGuiCol_ChildBg] = ImVec4(0.12f, 0.13f, 0.17f, 1.00f);
	c[ImGuiCol_PopupBg] = ImVec4(0.11f, 0.12f, 0.16f, 0.98f);
	c[ImGuiCol_Border] = ImVec4(0.24f, 0.27f, 0.35f, 0.65f);
	c[ImGuiCol_FrameBg] = ImVec4(0.16f, 0.18f, 0.23f, 1.00f);
	c[ImGuiCol_FrameBgHovered] = ImVec4(0.21f, 0.24f, 0.31f, 1.00f);
	c[ImGuiCol_FrameBgActive] = ImVec4(0.25f, 0.29f, 0.38f, 1.00f);
	c[ImGuiCol_TitleBg] = ImVec4(0.08f, 0.09f, 0.12f, 1.00f);
	c[ImGuiCol_TitleBgActive] = ImVec4(0.12f, 0.14f, 0.19f, 1.00f);
	c[ImGuiCol_MenuBarBg] = ImVec4(0.11f, 0.12f, 0.16f, 1.00f);
	c[ImGuiCol_Button] = ImVec4(0.24f, 0.44f, 0.80f, 1.00f);
	c[ImGuiCol_ButtonHovered] = ImVec4(0.31f, 0.52f, 0.90f, 1.00f);
	c[ImGuiCol_ButtonActive] = ImVec4(0.19f, 0.37f, 0.72f, 1.00f);
	c[ImGuiCol_Header] = ImVec4(0.24f, 0.44f, 0.80f, 0.55f);
	c[ImGuiCol_HeaderHovered] = ImVec4(0.28f, 0.50f, 0.88f, 0.80f);
	c[ImGuiCol_HeaderActive] = ImVec4(0.24f, 0.44f, 0.80f, 1.00f);
	c[ImGuiCol_Tab] = ImVec4(0.14f, 0.16f, 0.21f, 1.00f);
	c[ImGuiCol_TabHovered] = ImVec4(0.27f, 0.47f, 0.84f, 0.85f);
	c[ImGuiCol_TabSelected] = ImVec4(0.24f, 0.44f, 0.80f, 1.00f);
	c[ImGuiCol_CheckMark] = ImVec4(0.45f, 0.72f, 1.00f, 1.00f);
	c[ImGuiCol_SliderGrab] = ImVec4(0.35f, 0.60f, 0.96f, 1.00f);
	c[ImGuiCol_SliderGrabActive] = ImVec4(0.48f, 0.72f, 1.00f, 1.00f);
}

struct NetplayLaunchParams {
	bool isHost = true;
	std::string localRom;
	int hostPort = 23456;
	std::string joinHost = "127.0.0.1";
	int joinPort = 23456;
	int numPlayers = 2;
	int requestedSlot = 0;
	int inputDelay = 1;
	int maxRollback = 6;
	int runAheadFrames = 0;
	bool useRendezvous = false;
	std::string rendezvousHost;
	int rendezvousPort = RBGBA_RV_DEFAULT_PORT;
	std::string roomCode;
	std::string slotRoms[mCORE_NETPLAY_MAX_PLAYERS];
	std::string remoteRom;
	std::string biosPath;
	bool useBios = true;
};

struct AppRuntime {
	SDL_Window* window = nullptr;
	SDL_GLContext glCtx = nullptr;
	GLuint gameTex = 0;
	int texW = 0;
	int texH = 0;

	UiSettings settings;
	SessionState state = SESSION_IDLE;
	bool running = true;
	bool fullscreen = false;
	bool showMenuInFullscreen = false;

	struct mStandardLogger logger = {};
	struct mSDLEvents events = {};
	struct mSDLPlayer player = {};
	struct mSDLAudio audio = {};
	struct mCoreThread thread = {};
	struct mCoreOptions baseOpts = {};

	struct mCore* core = nullptr;
	struct mCore* secondary = nullptr;
	struct mCore* auxCores[mCORE_NETPLAY_MAX_PLAYERS] = {};
	struct mCore* raCores[mCORE_NETPLAY_MAX_PLAYERS] = {};
	mColor* outputBuffer = nullptr;
	size_t outputBufferStride = 0;
	uint32_t* uploadBuffer = nullptr;
	unsigned gameW = 0;
	unsigned gameH = 0;

	bool isNetplay = false;
	volatile bool netplayCtxInit = false;
	struct mCoreNetplayContext netplayCtx = {};
	NetplayLaunchParams npParams;
	Thread handshakeThread = 0;
	bool handshakeThreadActive = false;
	volatile bool handshakeAbort = false;
	volatile bool handshakeDone = false;
	bool handshakeOk = false;

	std::string activeRomName;
	std::string statusBanner;
	bool statusIsError = false;

	// Temporary edit buffers for ImGui inputs
	char bufLastRom[1024] = {};
	char bufBios[1024] = {};
	char bufNetRom[1024] = {};
	char bufJoinHost[256] = {};
	char bufRendezvousHost[256] = {};
	char bufRoomCode[16] = {};
	char bufRemoteRom[1024] = {};
	char bufSlotRoms[mCORE_NETPLAY_MAX_PLAYERS][1024] = {};

	// Active CLI args pointer (only valid on initial launch if supplied)
	struct mArguments* initialArgs = nullptr;
	bool initialLaunchConsumed = false;

	// Controls UI & live input tracking
	bool showControlsWindow = false;
	bool wasUiPopupOpen = false;
	rbgba::InputCaptureState inputCapture;
	uint16_t lastAppliedKeys = 0;
	bool hasAppliedKeys = false;
	uint16_t touchKeys = 0;
#ifndef _WIN32
	FileBrowserState fileBrowser;
#endif
#ifdef __ANDROID__
	FileTargetKind pendingAndroidTarget = TARGET_NONE;
	int pendingAndroidSlot = 0;
#endif
};

static void syncBuffersFromSettings(AppRuntime& app) {
	snprintf(app.bufLastRom, sizeof(app.bufLastRom), "%s", app.settings.lastRom.c_str());
	snprintf(app.bufBios, sizeof(app.bufBios), "%s", app.settings.biosPath.c_str());
	snprintf(app.bufNetRom, sizeof(app.bufNetRom), "%s", app.settings.netplayRom.c_str());
	snprintf(app.bufJoinHost, sizeof(app.bufJoinHost), "%s", app.settings.netplayJoinHost.c_str());
	snprintf(app.bufRendezvousHost, sizeof(app.bufRendezvousHost), "%s", app.settings.netplayRendezvousHost.c_str());
	snprintf(app.bufRoomCode, sizeof(app.bufRoomCode), "%s", app.settings.netplayRoomCode.c_str());
	snprintf(app.bufRemoteRom, sizeof(app.bufRemoteRom), "%s", app.settings.netplayRemoteRom.c_str());
	for (int i = 0; i < mCORE_NETPLAY_MAX_PLAYERS; ++i) {
		snprintf(app.bufSlotRoms[i], sizeof(app.bufSlotRoms[i]), "%s", app.settings.netplaySlotRoms[i].c_str());
	}
}

static void syncSettingsFromBuffers(AppRuntime& app) {
	app.settings.lastRom = trimStr(app.bufLastRom);
	app.settings.biosPath = trimStr(app.bufBios);
	app.settings.netplayRom = trimStr(app.bufNetRom);
	app.settings.netplayJoinHost = trimStr(app.bufJoinHost);
	app.settings.netplayRendezvousHost = trimStr(app.bufRendezvousHost);
	app.settings.netplayRoomCode = trimStr(app.bufRoomCode);
	app.settings.netplayRemoteRom = trimStr(app.bufRemoteRom);
	for (int i = 0; i < mCORE_NETPLAY_MAX_PLAYERS; ++i) {
		app.settings.netplaySlotRoms[i] = trimStr(app.bufSlotRoms[i]);
	}
}

static void setWindowFullscreen(AppRuntime& app, bool fs) {
	app.fullscreen = fs;
	app.settings.fullscreen = fs;
	SDL_SetWindowFullscreen(app.window, fs ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
	app.player.fullscreen = fs;
	if (!fs) {
		app.showMenuInFullscreen = false;
	}
}

static void setErrorBanner(AppRuntime& app, const std::string& msg) {
	app.statusBanner = msg;
	app.statusIsError = true;
}

static void setInfoBanner(AppRuntime& app, const std::string& msg) {
	app.statusBanner = msg;
	app.statusIsError = false;
}

static void initBaseOpts(struct mCoreOptions* opts) {
	memset(opts, 0, sizeof(*opts));
	opts->useBios = true;
	opts->rewindEnable = true;
	opts->rewindBufferCapacity = 600;
	opts->rewindBufferInterval = 1;
	opts->audioBuffers = 1024;
	opts->videoSync = false;
	opts->audioSync = true;
	opts->volume = 0x100;
	opts->logLevel = mLOG_WARN | mLOG_ERROR | mLOG_FATAL;
}

static void applyAudioVolume(AppRuntime& app) {
	int vol = (app.settings.volume * 0x100 + 50) / 100;
	if (vol < 0) {
		vol = 0;
	} else if (vol > 0x100) {
		vol = 0x100;
	}
	mSDLSetAudioVolume(&app.audio, vol);
	mSDLSetAudioMuted(&app.audio, app.settings.muted);
}

static void ensureVideoBuffers(AppRuntime& app, unsigned w, unsigned h) {
	if (w == 0 || h == 0) {
		return;
	}
	if (app.outputBuffer && app.gameW == w && app.gameH == h) {
		return;
	}
	free(app.outputBuffer);
	free(app.uploadBuffer);
	app.gameW = w;
	app.gameH = h;
	app.outputBufferStride = w;
	app.outputBuffer = (mColor*) calloc((size_t) w * h, sizeof(mColor));
	app.uploadBuffer = (uint32_t*) calloc((size_t) w * h, sizeof(uint32_t));

	if (app.core) {
		if (app.state == SESSION_RUNNING && app.thread.impl) {
			mCoreThreadSetVideoBuffer(&app.thread, app.outputBuffer, app.outputBufferStride);
		} else {
			app.core->setVideoBuffer(app.core, app.outputBuffer, app.outputBufferStride);
		}
	}
	for (int i = 0; i < mCORE_NETPLAY_MAX_PLAYERS; ++i) {
		if (app.auxCores[i] && app.auxCores[i] != app.core) {
			app.auxCores[i]->setVideoBuffer(app.auxCores[i], app.outputBuffer, app.outputBufferStride);
		}
		if (app.raCores[i]) {
			app.raCores[i]->setVideoBuffer(app.raCores[i], app.outputBuffer, app.outputBufferStride);
		}
	}
	if (app.secondary) {
		app.secondary->setVideoBuffer(app.secondary, app.outputBuffer, app.outputBufferStride);
	}

	glBindTexture(GL_TEXTURE_2D, app.gameTex);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei) w, (GLsizei) h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
	app.texW = (int) w;
	app.texH = (int) h;
}

static void uploadGameFrame(AppRuntime& app) {
	if (!app.outputBuffer || !app.uploadBuffer || app.gameW == 0 || app.gameH == 0) {
		return;
	}
	const size_t w = app.gameW;
	const size_t h = app.gameH;
	for (size_t y = 0; y < h; ++y) {
		const mColor* src = app.outputBuffer + y * app.outputBufferStride;
		uint32_t* dst = app.uploadBuffer + y * w;
		for (size_t x = 0; x < w; ++x) {
#ifdef COLOR_16_BIT
			uint32_t c = src[x];
			uint32_t r = M_R8(c);
			uint32_t g = M_G8(c);
			uint32_t b = M_B8(c);
			dst[x] = 0xFF000000u | (b << 16) | (g << 8) | r;
#else
			dst[x] = (uint32_t) src[x] | 0xFF000000u;
#endif
		}
	}
	glBindTexture(GL_TEXTURE_2D, app.gameTex);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei) w, (GLsizei) h, GL_RGBA, GL_UNSIGNED_BYTE, app.uploadBuffer);
}

static struct mCore* createNetplayAuxCore(AppRuntime& app, const char* romPath) {
	struct mCore* core = mCoreFind(romPath);
	if (!core) {
		return nullptr;
	}
	if (core->platform(core) != mPLATFORM_GBA || !core->init(core)) {
		free(core);
		return nullptr;
	}
	mCoreInitConfig(core, RBGBA_PORT);
	mCoreLoadForeignConfig(core, &app.core->config);
	mCoreConfigSetOverrideIntValue(&core->config, "threadedVideo", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "cheatAutosave", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "gba.forceGbp", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "allowOpposingDirections", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "vbaBugCompat", 1);
	mCoreConfigSetOverrideIntValue(&core->config, "frameskip", 0);
	mCoreConfigSetOverrideValue(&core->config, "idleOptimization", "ignore");
	mCoreLoadConfig(core);
	if (!mCoreLoadFile(core, romPath)) {
		mCoreConfigDeinit(&core->config);
		core->deinit(core);
		return nullptr;
	}
	core->setVideoBuffer(core, app.outputBuffer, app.outputBufferStride);
	core->reset(core);
	return core;
}

static void destroyAuxCore(struct mCore** corePtr) {
	if (corePtr && *corePtr) {
		struct mCore* core = *corePtr;
		core->unloadROM(core);
		mCoreConfigDeinit(&core->config);
		core->deinit(core);
		*corePtr = nullptr;
	}
}

static void syncPlayerJoystick(AppRuntime& app) {
	if (app.state != SESSION_RUNNING && !app.core) {
		return;
	}
	struct SDL_JoystickCombo* selected = rbgba::findSelectedJoystickCombo(app.settings.input, &app.events);
	if (selected) {
		app.player.joystick = selected;
	}
}

static void attachPlayerToCore(AppRuntime& app) {
	memset(&app.player, 0, sizeof(app.player));
	app.player.bindings = &app.core->inputMap;
	app.player.window = app.window;
	app.player.fullscreen = app.fullscreen;
	mSDLEventsLoadConfig(&app.events, mCoreConfigGetInput(&app.core->config));
	mSDLAttachPlayer(&app.events, &app.player, -1);
	syncPlayerJoystick(app);
	app.core->setPeripheral(app.core, mPERIPH_RUMBLE, &app.player.rumble.d.d);
	app.lastAppliedKeys = 0;
	app.hasAppliedKeys = false;
}

static void cleanupSessionCores(AppRuntime& app) {
	if (app.netplayCtxInit) {
		mCoreNetplayDeinit(&app.netplayCtx);
		app.netplayCtxInit = false;
	}
	for (int i = 0; i < mCORE_NETPLAY_MAX_PLAYERS; ++i) {
		destroyAuxCore(&app.raCores[i]);
		if (app.auxCores[i] && app.auxCores[i] != app.core) {
			destroyAuxCore(&app.auxCores[i]);
		}
		app.auxCores[i] = nullptr;
	}
	if (app.secondary) {
		app.secondary->unloadROM(app.secondary);
		mCoreConfigDeinit(&app.secondary->config);
		app.secondary->deinit(app.secondary);
		app.secondary = nullptr;
	}
	if (app.core) {
		app.core->unloadROM(app.core);
		mInputMapDeinit(&app.core->inputMap);
		mCoreConfigDeinit(&app.core->config);
		app.core->deinit(app.core);
		app.core = nullptr;
	}
	free(app.outputBuffer);
	app.outputBuffer = nullptr;
	free(app.uploadBuffer);
	app.uploadBuffer = nullptr;
	app.outputBufferStride = 0;
	app.gameW = 0;
	app.gameH = 0;
}

static void stopSession(AppRuntime& app, bool fromCoreExit) {
	if (app.state == SESSION_NETPLAY_CONNECTING) {
		app.handshakeAbort = true;
		if (app.handshakeThreadActive) {
			ThreadJoin(&app.handshakeThread);
			app.handshakeThreadActive = false;
		}
		cleanupSessionCores(app);
		app.isNetplay = false;
		app.state = SESSION_IDLE;
		SDL_SetWindowTitle(app.window, "rbGBA");
		return;
	}

	if (app.state != SESSION_RUNNING) {
		return;
	}

	bool crashed = mCoreThreadHasCrashed(&app.thread);
	if (!fromCoreExit) {
		mCoreThreadEnd(&app.thread);
	}
	mSDLResumeScreensaver(&app.events);
	mSDLSetScreensaverSuspendable(&app.events, false);
	mCoreThreadJoin(&app.thread);

	mSDLPauseAudio(&app.audio);
	unsigned audioUnderruns = app.audio.underruns;
	mSDLDeinitAudio(&app.audio);
	memset(&app.audio, 0, sizeof(app.audio));
	mSDLDetachPlayer(&app.events, &app.player);

	if (app.isNetplay && app.netplayCtxInit) {
		if (app.netplayCtx.disconnected && app.netplayCtx.errorMessage[0]) {
			setErrorBanner(app, std::string("Netplay disconnected: ") + app.netplayCtx.errorMessage);
		} else if (fromCoreExit) {
			setInfoBanner(app, "Netplay session ended.");
		}
		printf("Netplay stats: players=%d slot=%d frames=%u rollbacks=%llu (%llu frames) desyncs=%llu stalls=%llu audioUnderruns=%u\n",
		       app.netplayCtx.numPlayers,
		       app.netplayCtx.localPlayer,
		       app.netplayCtx.multi.frame,
		       (unsigned long long) app.netplayCtx.rollbackCount,
		       (unsigned long long) app.netplayCtx.rollbackFramesTotal,
		       (unsigned long long) app.netplayCtx.desyncCount,
		       (unsigned long long) app.netplayCtx.stallsCount,
		       audioUnderruns);
	} else if (crashed) {
		setErrorBanner(app, "Emulation stopped because the game crashed.");
	}

	app.thread.runAheadSecondary = nullptr;
	app.thread.netplay = nullptr;
	memset(&app.thread, 0, sizeof(app.thread));

	cleanupSessionCores(app);
	app.isNetplay = false;
	app.state = SESSION_IDLE;
	app.activeRomName.clear();
	app.lastAppliedKeys = 0;
	app.hasAppliedKeys = false;
	SDL_SetWindowTitle(app.window, "rbGBA");
}

static bool startSinglePlayer(AppRuntime& app, const std::string& romPath, struct mArguments* cliArgs) {
	if (app.state != SESSION_IDLE) {
		return false;
	}
	if (romPath.empty()) {
		setErrorBanner(app, "Please select a ROM file first.");
		return false;
	}

	struct mCore* core = mCoreFind(romPath.c_str());
	if (!core) {
		setErrorBanner(app, "Could not open ROM. Check that the file exists and is a supported GBA/GB/GBC ROM.");
		return false;
	}
	if (!core->init(core)) {
		free(core);
		setErrorBanner(app, "Failed to initialize emulator core.");
		return false;
	}

	app.core = core;
	app.isNetplay = false;
	initBaseOpts(&app.baseOpts);

	unsigned baseW = 0, baseH = 0;
	core->baseVideoSize(core, &baseW, &baseH);
	app.baseOpts.width = (int) baseW * app.settings.windowScale;
	app.baseOpts.height = (int) baseH * app.settings.windowScale;

	mInputMapInit(&core->inputMap, &GBAInputInfo);
	mCoreInitConfig(core, RBGBA_PORT);
	if (cliArgs) {
		mArgumentsApply(cliArgs, nullptr, 0, &core->config);
	}
	mCoreConfigSetDefaultIntValue(&core->config, "logToStdout", true);
	mCoreConfigLoadDefaults(&core->config, &app.baseOpts);

	mCoreConfigSetOverrideIntValue(&core->config, "useBios", app.settings.useBios ? 1 : 0);
	if (!app.settings.biosPath.empty()) {
		mCoreConfigSetOverrideValue(&core->config, "bios", app.settings.biosPath.c_str());
	}
	if (cliArgs && cliArgs->runAheadFrames >= 0) {
		app.settings.runAheadFrames = std::max(0, std::min(mCORE_RUNAHEAD_MAX_FRAMES, cliArgs->runAheadFrames));
	}
	mCoreConfigSetOverrideIntValue(&core->config, "runAheadFrames", app.settings.runAheadFrames);
	mCoreConfigSetOverrideIntValue(&core->config, "volume", 0x100);
	mCoreConfigSetOverrideIntValue(&core->config, "mute", 0);
	mCoreLoadConfig(core);

	if (!mCoreLoadFile(core, romPath.c_str())) {
		cleanupSessionCores(app);
		setErrorBanner(app, "Failed to load ROM file: " + romPath);
		return false;
	}
	mCoreAutoloadSave(core);
	if (cliArgs) {
		mArgumentsApplyFileLoads(cliArgs, core);
	}

	unsigned curW = 0, curH = 0;
	core->currentVideoSize(core, &curW, &curH);
	ensureVideoBuffers(app, curW, curH);

	if (core->opts.runAheadFrames > 0) {
		const char* threadedVideoVal = mCoreConfigGetValue(&core->config, "threadedVideo");
		const char* flushScanlineVal = mCoreConfigGetValue(&core->config, "threadedVideo.flushScanline");
		char* savedThreadedVideo = threadedVideoVal ? strdup(threadedVideoVal) : nullptr;
		char* savedFlushScanline = flushScanlineVal ? strdup(flushScanlineVal) : nullptr;

		mCoreConfigSetOverrideIntValue(&core->config, "threadedVideo", 0);

		struct mCore* sec = mCoreCreate(core->platform(core));
		if (sec && sec->init(sec)) {
			mCoreInitConfig(sec, RBGBA_PORT);
			mCoreLoadForeignConfig(sec, &core->config);
			if (savedThreadedVideo) {
				mCoreConfigSetOverrideValue(&sec->config, "threadedVideo", savedThreadedVideo);
			}
			if (savedFlushScanline) {
				mCoreConfigSetOverrideValue(&sec->config, "threadedVideo.flushScanline", savedFlushScanline);
			}
			mCoreConfigSetOverrideIntValue(&sec->config, "cheatAutosave", 0);

			if (mCoreLoadFile(sec, romPath.c_str())) {
				if (cliArgs) {
					mArgumentsApplyFileLoads(cliArgs, sec);
				}
				struct mCheatDevice* secCheats = sec->cheatDevice(sec);
				if (secCheats) {
					secCheats->autosave = false;
				}
				sec->setVideoBuffer(sec, app.outputBuffer, app.outputBufferStride);
				sec->reset(sec);
				app.secondary = sec;
			} else {
				mCoreConfigDeinit(&sec->config);
				sec->deinit(sec);
			}
		} else if (sec) {
			free(sec);
		}
		free(savedThreadedVideo);
		free(savedFlushScanline);
	}

	attachPlayerToCore(app);

	memset(&app.thread, 0, sizeof(app.thread));
	app.thread.core = app.core;
	app.thread.logger.logger = &app.logger.d;
	app.thread.runAheadSecondary = app.secondary;

	if (!mCoreThreadStart(&app.thread)) {
		mSDLDetachPlayer(&app.events, &app.player);
		cleanupSessionCores(app);
		setErrorBanner(app, "Could not start emulation thread.");
		return false;
	}

	memset(&app.audio, 0, sizeof(app.audio));
	app.audio.samples = app.core->opts.audioBuffers;
	app.audio.sampleRate = 44100;
	applyAudioVolume(app);
	if (!mSDLInitAudio(&app.audio, &app.thread)) {
		mCoreThreadEnd(&app.thread);
		mCoreThreadJoin(&app.thread);
		mSDLDetachPlayer(&app.events, &app.player);
		cleanupSessionCores(app);
		setErrorBanner(app, "Could not initialize SDL audio.");
		return false;
	}

	if (cliArgs && cliArgs->savestate) {
		struct VFile* state = VFileOpen(cliArgs->savestate, O_RDONLY);
		if (state) {
			mCoreLoadStateNamed(app.core, state, SAVESTATE_RTC);
			mCoreThreadRunAheadMarkDirty(&app.thread);
			state->close(state);
		}
	}

	mSDLSetScreensaverSuspendable(&app.events, app.core->opts.suspendScreensaver);
	mSDLSuspendScreensaver(&app.events);

	app.settings.lastRom = romPath;
	addRecentRom(app.settings, romPath);
	saveUiSettings(app.settings);
	syncBuffersFromSettings(app);

	app.activeRomName = basenameOf(romPath);
	std::string title = "rbGBA - " + app.activeRomName;
	SDL_SetWindowTitle(app.window, title.c_str());

	app.statusBanner.clear();
	app.state = SESSION_RUNNING;
	return true;
}

static THREAD_ENTRY netplayHandshakeWorker(void* param) {
	AppRuntime* app = (AppRuntime*) param;
	const NetplayLaunchParams& p = app->npParams;

	struct mCore* core = mCoreFind(p.localRom.c_str());
	if (!core) {
		snprintf(app->netplayCtx.errorMessage, sizeof(app->netplayCtx.errorMessage),
		         "Netplay requires a valid GBA ROM file.");
		app->handshakeOk = false;
		app->handshakeDone = true;
		THREAD_EXIT(0);
	}
	if (core->platform(core) != mPLATFORM_GBA || !core->init(core)) {
		free(core);
		snprintf(app->netplayCtx.errorMessage, sizeof(app->netplayCtx.errorMessage),
		         "Netplay requires a valid GBA ROM file.");
		app->handshakeOk = false;
		app->handshakeDone = true;
		THREAD_EXIT(0);
	}

	app->core = core;
	initBaseOpts(&app->baseOpts);
	mInputMapInit(&core->inputMap, &GBAInputInfo);
	mCoreInitConfig(core, RBGBA_PORT);
	mCoreConfigSetDefaultIntValue(&core->config, "logToStdout", true);
	mCoreConfigLoadDefaults(&core->config, &app->baseOpts);

	mCoreConfigSetOverrideIntValue(&core->config, "useBios", p.useBios ? 1 : 0);
	if (!p.biosPath.empty()) {
		mCoreConfigSetOverrideValue(&core->config, "bios", p.biosPath.c_str());
	}
	mCoreConfigSetOverrideIntValue(&core->config, "rewindEnable", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "runAheadFrames", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "threadedVideo", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "cheatAutosave", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "gba.forceGbp", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "allowOpposingDirections", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "vbaBugCompat", 1);
	mCoreConfigSetOverrideIntValue(&core->config, "frameskip", 0);
	mCoreConfigSetOverrideValue(&core->config, "idleOptimization", "ignore");
	mCoreConfigSetOverrideIntValue(&core->config, "volume", 0x100);
	mCoreConfigSetOverrideIntValue(&core->config, "mute", 0);
	mCoreLoadConfig(core);

	if (!mCoreLoadFile(core, p.localRom.c_str())) {
		snprintf(app->netplayCtx.errorMessage, sizeof(app->netplayCtx.errorMessage),
		         "Failed to load GBA ROM: %s", p.localRom.c_str());
		app->handshakeOk = false;
		app->handshakeDone = true;
		THREAD_EXIT(0);
	}
	mCoreAutoloadSave(core);
	core->reset(core);

	unsigned curW = 0, curH = 0;
	core->currentVideoSize(core, &curW, &curH);
	app->gameW = curW;
	app->gameH = curH;
	app->outputBufferStride = curW;
	app->outputBuffer = (mColor*) calloc((size_t) curW * curH, sizeof(mColor));
	app->uploadBuffer = (uint32_t*) calloc((size_t) curW * curH, sizeof(uint32_t));
	core->setVideoBuffer(core, app->outputBuffer, app->outputBufferStride);

	struct mCoreNetplayConfig npCfg;
	mCoreNetplayConfigInit(&npCfg);
	if (p.isHost) {
		npCfg.role = mNETPLAY_ROLE_HOST;
		npCfg.hostPort = p.hostPort;
		npCfg.numPlayers = p.numPlayers;
		npCfg.timeoutMs = 120000;
		if (p.useRendezvous) {
			snprintf(npCfg.rendezvousHost, sizeof(npCfg.rendezvousHost), "%s", p.rendezvousHost.c_str());
			npCfg.rendezvousPort = p.rendezvousPort;
		}
	} else {
		npCfg.role = mNETPLAY_ROLE_CLIENT;
		if (p.useRendezvous) {
			snprintf(npCfg.rendezvousHost, sizeof(npCfg.rendezvousHost), "%s", p.rendezvousHost.c_str());
			npCfg.rendezvousPort = p.rendezvousPort;
			snprintf(npCfg.roomCode, sizeof(npCfg.roomCode), "%s", p.roomCode.c_str());
		}
		snprintf(npCfg.joinHost, sizeof(npCfg.joinHost), "%s", p.joinHost.c_str());
		npCfg.joinPort = p.joinPort;
		if (p.requestedSlot >= 1) {
			npCfg.requestedSlot = p.requestedSlot;
		}
	}
	npCfg.inputDelay = p.inputDelay;
	npCfg.maxRollback = p.maxRollback;
	npCfg.runAheadFrames = p.runAheadFrames;

	if (!mCoreNetplayInit(&app->netplayCtx, &npCfg)) {
		app->handshakeOk = false;
		app->handshakeDone = true;
		THREAD_EXIT(0);
	}
	app->netplayCtxInit = true;

	const char* slotPaths[mCORE_NETPLAY_MAX_PLAYERS] = {};
	for (int s = 0; s < mCORE_NETPLAY_MAX_PLAYERS; ++s) {
		if (!p.slotRoms[s].empty()) {
			slotPaths[s] = p.slotRoms[s].c_str();
		} else if (s == 1 && !p.remoteRom.empty()) {
			slotPaths[s] = p.remoteRom.c_str();
		} else {
			slotPaths[s] = p.localRom.c_str();
		}
	}

	if (p.isHost) {
		app->auxCores[0] = core;
		for (int s = 1; s < app->netplayCtx.config.numPlayers; ++s) {
			app->auxCores[s] = createNetplayAuxCore(*app, slotPaths[s]);
			if (!app->auxCores[s]) {
				snprintf(app->netplayCtx.errorMessage, sizeof(app->netplayCtx.errorMessage),
				         "Could not load slot %d ROM: %s", s + 1, slotPaths[s]);
				app->handshakeOk = false;
				app->handshakeDone = true;
				THREAD_EXIT(0);
			}
		}
		if (!mCoreNetplayHandshakeLobby(&app->netplayCtx, core, app->auxCores, nullptr, &app->handshakeAbort) ||
		    !mCoreNetplayHandshakeSync(&app->netplayCtx, app->auxCores, &app->handshakeAbort)) {
			app->handshakeOk = false;
			app->handshakeDone = true;
			THREAD_EXIT(0);
		}
	} else {
		if (!mCoreNetplayHandshakeLobby(&app->netplayCtx, core, nullptr, nullptr, &app->handshakeAbort)) {
			app->handshakeOk = false;
			app->handshakeDone = true;
			THREAD_EXIT(0);
		}
		for (int s = 0; s < app->netplayCtx.numPlayers; ++s) {
			if (s == app->netplayCtx.localPlayer) {
				app->auxCores[s] = core;
			} else {
				const char* path = (s == 0 && p.slotRoms[0].empty() && !p.remoteRom.empty())
				    ? p.remoteRom.c_str()
				    : slotPaths[s];
				app->auxCores[s] = createNetplayAuxCore(*app, path);
				if (!app->auxCores[s]) {
					snprintf(app->netplayCtx.errorMessage, sizeof(app->netplayCtx.errorMessage),
					         "Could not load slot %d ROM: %s", s + 1, path);
					app->handshakeOk = false;
					app->handshakeDone = true;
					THREAD_EXIT(0);
				}
			}
		}
		if (!mCoreNetplayHandshakeSync(&app->netplayCtx, app->auxCores, &app->handshakeAbort)) {
			app->handshakeOk = false;
			app->handshakeDone = true;
			THREAD_EXIT(0);
		}
	}

	if (npCfg.runAheadFrames > 0) {
		bool raOk = true;
		for (int s = 0; s < app->netplayCtx.numPlayers; ++s) {
			const char* path = (s == app->netplayCtx.localPlayer)
			    ? p.localRom.c_str()
			    : ((!p.isHost && s == 0 && p.slotRoms[0].empty() && !p.remoteRom.empty())
			           ? p.remoteRom.c_str()
			           : slotPaths[s]);
			app->raCores[s] = createNetplayAuxCore(*app, path);
			if (!app->raCores[s]) {
				raOk = false;
				break;
			}
		}
		if (!raOk || !mCoreNetplayAttachRunAheadMulti(&app->netplayCtx, app->raCores, true)) {
			for (int s = 0; s < mCORE_NETPLAY_MAX_PLAYERS; ++s) {
				destroyAuxCore(&app->raCores[s]);
			}
		}
	}

	app->handshakeOk = true;
	app->handshakeDone = true;
	THREAD_EXIT(0);
}

static bool startNetplay(AppRuntime& app, const NetplayLaunchParams& params) {
	if (app.state != SESSION_IDLE) {
		return false;
	}
	if (params.localRom.empty()) {
		setErrorBanner(app, "Please select a GBA ROM file for netplay.");
		return false;
	}
	struct mCore* probe = mCoreFind(params.localRom.c_str());
	if (!probe || probe->platform(probe) != mPLATFORM_GBA) {
		free(probe);
		setErrorBanner(app, "Netplay currently supports GBA ROMs only.");
		return false;
	}
	free(probe);

	if (params.isHost && (params.hostPort < 1 || params.hostPort > 65535)) {
		setErrorBanner(app, "Host UDP port must be between 1 and 65535.");
		return false;
	}
	if (params.useRendezvous) {
		if (params.rendezvousHost.empty() || params.rendezvousPort < 1 || params.rendezvousPort > 65535) {
			setErrorBanner(app, "Enter the rendezvous server address in the Netplay tab to use room codes.");
			return false;
		}
		if (!params.isHost) {
			char normCode[RBGBA_RV_CODE_LEN + 2];
			snprintf(normCode, sizeof(normCode), "%s", params.roomCode.c_str());
			if (!mRendezvousNormalizeCode(normCode)) {
				setErrorBanner(app, "Please enter the 6-character room code from the host.");
				return false;
			}
		}
	} else if (!params.isHost && (params.joinHost.empty() || params.joinPort < 1 || params.joinPort > 65535)) {
		setErrorBanner(app, "Please enter a valid host IP/address and UDP port.");
		return false;
	}

	app.npParams = params;
	app.isNetplay = true;
	memset(&app.netplayCtx, 0, sizeof(app.netplayCtx));
	app.netplayCtxInit = false;
	app.handshakeAbort = false;
	app.handshakeDone = false;
	app.handshakeOk = false;

	app.settings.netplayRom = params.localRom;
	addRecentRom(app.settings, params.localRom);
	saveUiSettings(app.settings);
	syncBuffersFromSettings(app);

	app.statusBanner.clear();
	app.state = SESSION_NETPLAY_CONNECTING;

	if (ThreadCreate(&app.handshakeThread, netplayHandshakeWorker, &app) != 0) {
		app.state = SESSION_IDLE;
		app.isNetplay = false;
		setErrorBanner(app, "Failed to start netplay connection thread.");
		return false;
	}
	app.handshakeThreadActive = true;
	return true;
}

static void finishNetplayHandshake(AppRuntime& app) {
	if (!app.handshakeDone) {
		return;
	}
	if (app.handshakeThreadActive) {
		ThreadJoin(&app.handshakeThread);
		app.handshakeThreadActive = false;
	}

	if (!app.handshakeOk) {
		std::string err = app.netplayCtx.errorMessage[0]
		    ? app.netplayCtx.errorMessage
		    : "Netplay connection failed.";
		cleanupSessionCores(app);
		app.isNetplay = false;
		app.state = SESSION_IDLE;
		if (!app.handshakeAbort) {
			setErrorBanner(app, err);
		} else {
			setInfoBanner(app, "Netplay connection cancelled.");
		}
		SDL_SetWindowTitle(app.window, "rbGBA");
		return;
	}

	// Ensure GL texture matches buffer allocated on worker thread
	if (app.gameW > 0 && app.gameH > 0) {
		glBindTexture(GL_TEXTURE_2D, app.gameTex);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei) app.gameW, (GLsizei) app.gameH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
		app.texW = (int) app.gameW;
		app.texH = (int) app.gameH;
	}

	attachPlayerToCore(app);

	memset(&app.thread, 0, sizeof(app.thread));
	app.thread.core = app.core;
	app.thread.logger.logger = &app.logger.d;
	app.thread.netplay = &app.netplayCtx;

	if (!mCoreThreadStart(&app.thread)) {
		mSDLDetachPlayer(&app.events, &app.player);
		cleanupSessionCores(app);
		app.isNetplay = false;
		app.state = SESSION_IDLE;
		setErrorBanner(app, "Could not start netplay emulation thread.");
		return;
	}

	memset(&app.audio, 0, sizeof(app.audio));
	app.audio.samples = app.core->opts.audioBuffers;
	app.audio.sampleRate = 44100;
	app.audio.jitterSamples = (size_t) app.settings.netplayAudioBufferMs * app.audio.sampleRate / 1000;
	applyAudioVolume(app);
	if (!mSDLInitAudio(&app.audio, &app.thread)) {
		mCoreThreadEnd(&app.thread);
		mCoreThreadJoin(&app.thread);
		mSDLDetachPlayer(&app.events, &app.player);
		cleanupSessionCores(app);
		app.isNetplay = false;
		app.state = SESSION_IDLE;
		setErrorBanner(app, "Could not initialize SDL audio.");
		return;
	}

	mSDLSetScreensaverSuspendable(&app.events, app.core->opts.suspendScreensaver);
	mSDLSuspendScreensaver(&app.events);

	app.activeRomName = basenameOf(app.npParams.localRom);
	char title[512];
	snprintf(title, sizeof(title), "rbGBA - Netplay P%d/%d - %s",
	         app.netplayCtx.localPlayer + 1,
	         app.netplayCtx.numPlayers,
	         app.activeRomName.c_str());
	SDL_SetWindowTitle(app.window, title);

	app.state = SESSION_RUNNING;
}

static void applyPickedFile(AppRuntime& app, FileTargetKind target, int slotIdx, const std::string& picked) {
	if (picked.empty()) {
		return;
	}
	std::string dir = dirnameOf(picked);
	if (!dir.empty()) {
		app.settings.lastRomDir = dir;
	}
	switch (target) {
	case TARGET_SP_ROM:
		snprintf(app.bufLastRom, sizeof(app.bufLastRom), "%s", picked.c_str());
		app.settings.lastRom = picked;
		break;
	case TARGET_OPEN_AND_PLAY:
		snprintf(app.bufLastRom, sizeof(app.bufLastRom), "%s", picked.c_str());
		app.settings.lastRom = picked;
		startSinglePlayer(app, picked, nullptr);
		break;
	case TARGET_BIOS:
		snprintf(app.bufBios, sizeof(app.bufBios), "%s", picked.c_str());
		app.settings.biosPath = picked;
		break;
	case TARGET_NETPLAY_ROM:
		snprintf(app.bufNetRom, sizeof(app.bufNetRom), "%s", picked.c_str());
		app.settings.netplayRom = picked;
		break;
	case TARGET_NETPLAY_REMOTE_ROM:
		snprintf(app.bufRemoteRom, sizeof(app.bufRemoteRom), "%s", picked.c_str());
		app.settings.netplayRemoteRom = picked;
		break;
	case TARGET_NETPLAY_SLOT_ROM:
		if (slotIdx >= 0 && slotIdx < mCORE_NETPLAY_MAX_PLAYERS) {
			snprintf(app.bufSlotRoms[slotIdx], sizeof(app.bufSlotRoms[slotIdx]), "%s", picked.c_str());
			app.settings.netplaySlotRoms[slotIdx] = picked;
		}
		break;
	case TARGET_NONE:
	default:
		break;
	}
}

static void requestFilePick(AppRuntime& app, FileDialogKind kind, FileTargetKind target, int slotIdx, const std::string& initialDir) {
#ifdef _WIN32
	std::string picked;
	if (openFileDialog(app.window, kind, initialDir, picked)) {
		applyPickedFile(app, target, slotIdx, picked);
	}
#elif defined(__ANDROID__)
	(void) initialDir;
	app.pendingAndroidTarget = target;
	app.pendingAndroidSlot = slotIdx;
	androidOpenDocumentPicker((int) kind);
#else
	app.fileBrowser.kind = kind;
	app.fileBrowser.target = target;
	app.fileBrowser.slotIndex = slotIdx;
	app.fileBrowser.selectedPath.clear();
	if (!initialDir.empty()) {
		app.fileBrowser.currentDir = initialDir;
	}
	refreshFileBrowserEntries(app.fileBrowser);
	app.fileBrowser.open = true;
	app.fileBrowser.requestPopup = true;
#endif
}

#ifndef _WIN32
static void renderFileBrowserModal(AppRuntime& app) {
	FileBrowserState& fb = app.fileBrowser;
	if (fb.requestPopup) {
		ImGui::OpenPopup("Select File");
		fb.requestPopup = false;
	}
	if (!fb.open) {
		return;
	}
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowSize(ImVec2(std::min(680.0f, vp->WorkSize.x * 0.9f), std::min(480.0f, vp->WorkSize.y * 0.85f)), ImGuiCond_Appearing);
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	if (ImGui::BeginPopupModal("Select File", &fb.open, ImGuiWindowFlags_NoCollapse)) {
		if (ImGui::Button("Up")) {
			std::string parent = dirnameOf(fb.currentDir);
			fb.currentDir = parent.empty() ? "/" : parent;
			fb.selectedPath.clear();
			refreshFileBrowserEntries(fb);
		}
		ImGui::SameLine();
		if (ImGui::Button("Home")) {
			const char* home = getenv("HOME");
			fb.currentDir = (home && home[0]) ? home : "/";
			fb.selectedPath.clear();
			refreshFileBrowserEntries(fb);
		}
		static const char* const kHandheldRomDirs[] = {"/mnt/sdcard/ROMS", "/mnt/mmc/ROMS", "/userdata/roms", "/roms"};
		for (const char* romDir : kHandheldRomDirs) {
			struct stat st;
			if (stat(romDir, &st) == 0 && S_ISDIR(st.st_mode)) {
				ImGui::SameLine();
				if (ImGui::Button("ROMs")) {
					fb.currentDir = romDir;
					fb.selectedPath.clear();
					refreshFileBrowserEntries(fb);
				}
				break;
			}
		}
		ImGui::SameLine();
		if (ImGui::Checkbox("Show All Files", &fb.showAllFiles)) {
			refreshFileBrowserEntries(fb);
		}
		ImGui::TextWrapped("Dir: %s", fb.currentDir.c_str());
		ImGui::Separator();

		ImGui::BeginChild("FileList", ImVec2(-1, -42), ImGuiChildFlags_Border);
		for (size_t i = 0; i < fb.entries.size(); ++i) {
			const FileBrowserEntry& e = fb.entries[i];
			std::string label = (e.isDir ? "[DIR] " : "      ") + e.name;
			bool selected = (fb.selectedPath == e.fullPath);
			if (ImGui::Selectable(label.c_str(), selected, ImGuiSelectableFlags_AllowDoubleClick)) {
				if (e.isDir) {
					fb.currentDir = e.fullPath;
					fb.selectedPath.clear();
					refreshFileBrowserEntries(fb);
					break;
				} else {
					fb.selectedPath = e.fullPath;
					bool navActivate = !ImGui::IsMouseClicked(0);
					if (ImGui::IsMouseDoubleClicked(0) || navActivate) {
						std::string chosen = fb.selectedPath;
						FileTargetKind tgt = fb.target;
						int slot = fb.slotIndex;
						fb.open = false;
						ImGui::CloseCurrentPopup();
						applyPickedFile(app, tgt, slot, chosen);
						break;
					}
				}
			}
		}
		ImGui::EndChild();

		bool canOpen = !fb.selectedPath.empty();
		if (!canOpen) {
			ImGui::BeginDisabled();
		}
		if (ImGui::Button("Select", ImVec2(110, 0))) {
			std::string chosen = fb.selectedPath;
			FileTargetKind tgt = fb.target;
			int slot = fb.slotIndex;
			fb.open = false;
			ImGui::CloseCurrentPopup();
			applyPickedFile(app, tgt, slot, chosen);
		}
		if (!canOpen) {
			ImGui::EndDisabled();
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel", ImVec2(110, 0))) {
			fb.open = false;
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
}
#endif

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

enum OskMode {
	OSK_TEXT,   // host names, IP addresses
	OSK_NUMBER, // ports
	OSK_CODE,   // room codes (restricted alphabet)
};

// "Keys" button that opens an on-screen keyboard so every netplay field can be edited
// with a D-pad / gamepad (handhelds have no physical keyboard). Returns true on the
// frame the user confirmed a new value, which is then written into `buf`.
static bool oskButton(const char* id, char* buf, size_t cap, OskMode mode, size_t maxLen) {
	static std::string work;
	bool committed = false;
	ImGui::PushID(id);
	if (ImGui::Button("Keys", ImVec2(ImGui::GetFontSize() * 4.0f, 0))) {
		work = buf;
		ImGui::OpenPopup("On-Screen Keyboard");
	}
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	if (ImGui::BeginPopupModal("On-Screen Keyboard", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
		static const char* const textRows[] = {"1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm._:"};
		static const char* const numberRows[] = {"123", "456", "789", "0"};
		static const char* const codeRows[] = {"ABCDEFGH", "JKLMNPQR", "STUVWXYZ", "23456789"};
		const char* const* rows = textRows;
		if (mode == OSK_NUMBER) {
			rows = numberRows;
		} else if (mode == OSK_CODE) {
			rows = codeRows;
		}

		ImGui::Text("%s_", work.c_str());
		ImGui::Separator();
		int maxCols = (mode == OSK_NUMBER) ? 3 : ((mode == OSK_CODE) ? 8 : 10);
		float spacingX = ImGui::GetStyle().ItemSpacing.x;
		float maxRowW = std::max(200.0f, vp->WorkSize.x - 48.0f);
		float maxKey = (maxRowW - spacingX * (float) (maxCols - 1)) / (float) maxCols;
		const float key = std::max(24.0f, std::min(ImGui::GetFontSize() * 2.4f, maxKey));
		bool first = true;
		for (int r = 0; r < 4; ++r) {
			for (const char* c = rows[r]; *c; ++c) {
				if (c != rows[r]) {
					ImGui::SameLine();
				}
				char label[2] = {*c, 0};
				ImGui::PushID(r * 64 + (int) (c - rows[r]));
				if (ImGui::Button(label, ImVec2(key, key)) && work.size() < maxLen) {
					work.push_back(*c);
				}
				if (first) {
					ImGui::SetItemDefaultFocus();
					first = false;
				}
				ImGui::PopID();
			}
		}
		ImGui::Spacing();
		float actionUnit = std::min(key, (maxRowW - spacingX * 3.0f) / 6.8f);
		if (ImGui::Button("Backspace", ImVec2(actionUnit * 2.2f, 0)) && !work.empty()) {
			work.pop_back();
		}
		ImGui::SameLine();
		if (ImGui::Button("Clear", ImVec2(actionUnit * 1.4f, 0))) {
			work.clear();
		}
		ImGui::SameLine();
		if (ImGui::Button("OK", ImVec2(actionUnit * 1.4f, 0))) {
			snprintf(buf, cap, "%s", work.c_str());
			committed = true;
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel", ImVec2(actionUnit * 1.8f, 0))) {
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
	ImGui::PopID();
	return committed;
}

static void textFieldWithKeys(const char* label, const char* id, char* buf, size_t cap, OskMode mode, size_t maxLen,
                              ImGuiInputTextFlags flags = 0) {
	ImGui::TextUnformatted(label);
	ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 4.5f);
	ImGui::InputText(id, buf, cap, flags);
	ImGui::SameLine();
	oskButton(id, buf, cap, mode, maxLen);
}

static void intFieldWithKeys(const char* label, const char* id, int* value, int lo, int hi) {
	ImGui::TextUnformatted(label);
	ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 4.5f);
	ImGui::InputInt(id, value, 0, 0);
	*value = std::max(lo, std::min(hi, *value));
	ImGui::SameLine();
	char tmp[12];
	snprintf(tmp, sizeof(tmp), "%d", *value);
	if (oskButton(id, tmp, sizeof(tmp), OSK_NUMBER, 5)) {
		*value = std::max(lo, std::min(hi, atoi(tmp)));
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

static void applyLiveKeysToSession(AppRuntime& app, uint16_t keys) {
	if (app.hasAppliedKeys && keys == app.lastAppliedKeys) {
		return;
	}
	if (app.isNetplay) {
		mCoreNetplaySetLocalKeys(&app.netplayCtx, keys);
	} else if (app.core) {
		mCoreThreadInterrupt(&app.thread);
		app.core->setKeys(app.core, keys);
		mCoreThreadContinue(&app.thread);
	}
	app.lastAppliedKeys = keys;
	app.hasAppliedKeys = true;
}

static void advanceOrFinishCapture(AppRuntime& app, const rbgba::InputBinding& bound) {
	GBAKey targetKey = app.inputCapture.targetKey;
	int targetSlot = app.inputCapture.targetSlot;
	GBAKey clearedKey = GBA_KEY_NONE;
	int clearedSlot = -1;
	rbgba::assignBindingAndClearConflicts(app.settings.input, targetKey, targetSlot, bound, &clearedKey, &clearedSlot);
	saveUiSettings(app.settings);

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

static void renderSettingsTab(AppRuntime& app) {
	ImGui::TextUnformatted("Display");
	ImGui::Checkbox("Lock Aspect Ratio", &app.settings.lockAspectRatio);
	ImGui::Checkbox("Integer Scaling", &app.settings.integerScaling);
	ImGui::Checkbox("Bilinear Filtering (Linear vs Nearest)", &app.settings.linearFilter);
	ImGui::Checkbox("Show In-Game HUD Overlay (F3)", &app.settings.showHud);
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
	ImGui::TextDisabled("Hotkeys: Alt+Enter (Fullscreen) | F3 (HUD) | F1 (Fullscreen Menu)");
	ImGui::Spacing();
	if (ImGui::Button("Configure Controls...", ImVec2(200, 32))) {
		app.showControlsWindow = true;
	}

	ImGui::Spacing();
	if (ImGui::Button("Save Settings")) {
		syncSettingsFromBuffers(app);
		saveUiSettings(app.settings);
		setInfoBanner(app, "Settings saved.");
	}
}

static void renderMainMenuBar(AppRuntime& app) {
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
						saveUiSettings(app.settings);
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
			saveUiSettings(app.settings);
		}
		if (ImGui::MenuItem("Lock Aspect Ratio", nullptr, &app.settings.lockAspectRatio)) {
			saveUiSettings(app.settings);
		}
		if (ImGui::MenuItem("Integer Scaling", nullptr, &app.settings.integerScaling)) {
			saveUiSettings(app.settings);
		}
		if (ImGui::MenuItem("Bilinear Filtering", nullptr, &app.settings.linearFilter)) {
			saveUiSettings(app.settings);
		}
		if (ImGui::MenuItem("Show HUD Overlay", "F3", &app.settings.showHud)) {
			saveUiSettings(app.settings);
		}
		if (ImGui::MenuItem("On-Screen Touch Controls", nullptr, &app.settings.showTouchControls)) {
			saveUiSettings(app.settings);
		}
		if (app.settings.showTouchControls &&
		    ImGui::MenuItem("Auto-Hide Touch on Gamepad", nullptr, &app.settings.autoHideTouchWithGamepad)) {
			saveUiSettings(app.settings);
		}
		ImGui::EndMenu();
	}

	if (ImGui::BeginMenu("Audio")) {
		if (ImGui::MenuItem("Mute", nullptr, &app.settings.muted)) {
			applyAudioVolume(app);
			saveUiSettings(app.settings);
		}
		int vol = app.settings.volume;
		if (ImGui::SliderInt("Volume", &vol, 0, 100, "%d%%")) {
			app.settings.volume = vol;
			applyAudioVolume(app);
		}
		if (ImGui::IsItemDeactivatedAfterEdit()) {
			saveUiSettings(app.settings);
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
				saveUiSettings(app.settings);
			}
			if (ImGui::MenuItem("Controller Only", nullptr, app.settings.input.sourceMode == rbgba::INPUT_SOURCE_CONTROLLER_ONLY)) {
				app.settings.input.sourceMode = rbgba::INPUT_SOURCE_CONTROLLER_ONLY;
				saveUiSettings(app.settings);
			}
			if (ImGui::MenuItem("Keyboard Only", nullptr, app.settings.input.sourceMode == rbgba::INPUT_SOURCE_KEYBOARD_ONLY)) {
				app.settings.input.sourceMode = rbgba::INPUT_SOURCE_KEYBOARD_ONLY;
				saveUiSettings(app.settings);
			}
			ImGui::EndMenu();
		}
		if (ImGui::MenuItem("Left Analog Stick -> D-Pad", nullptr, &app.settings.input.leftStickAsDpad)) {
			saveUiSettings(app.settings);
		}
		if (ImGui::MenuItem("Reset Controls to Defaults")) {
			rbgba::cancelCapture(app.inputCapture);
			rbgba::initDefaultInputConfig(app.settings.input);
			app.inputCapture.feedback = "Controls reset to defaults.";
			app.inputCapture.feedbackIsWarning = false;
			saveUiSettings(app.settings);
		}
		ImGui::EndMenu();
	}

	ImGui::EndMainMenuBar();
}

static void renderControlsWindow(AppRuntime& app) {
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

	std::vector<rbgba::ConnectedDeviceInfo> devices = rbgba::listConnectedDevices(&app.events);
	SDL_GameController* activeCtrl = rbgba::findSelectedController(app.settings.input, &app.events);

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
		saveUiSettings(app.settings);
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
			saveUiSettings(app.settings);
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
				saveUiSettings(app.settings);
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
		saveUiSettings(app.settings);
	}
	int dzPct = (int) ((app.settings.input.deadzone * 100 + 16383) / 32767);
	dzPct = std::max(15, std::min(85, dzPct));
	ImGui::SetNextItemWidth(220.0f);
	if (ImGui::SliderInt("Analog Deadzone", &dzPct, 15, 85, "%d%%")) {
		app.settings.input.deadzone = std::max(rbgba::kMinDeadzone, std::min(rbgba::kMaxDeadzone, (dzPct * 32767) / 100));
	}
	if (ImGui::IsItemDeactivatedAfterEdit()) {
		saveUiSettings(app.settings);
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
		saveUiSettings(app.settings);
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
	bool focused = (SDL_GetWindowFlags(app.window) & SDL_WINDOW_INPUT_FOCUS) != 0;
	rbgba::LiveInputEvaluation liveEval;
	std::string rawInputsSummary;
	if (!app.inputCapture.active) {
		liveEval = rbgba::pollLiveGbaInputs(app.settings.input, &app.events, focused);
		rawInputsSummary = rbgba::pollActiveRawInputsSummary(app.settings.input, &app.events, focused);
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
					saveUiSettings(app.settings);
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
					saveUiSettings(app.settings);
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

	ImGui::TextDisabled("Hotkeys: Alt+Enter Fullscreen | F3 HUD | F1 Fullscreen Menu | Tab Fast-Forward | ` Rewind");
	ImGui::SameLine(ImGui::GetContentRegionAvail().x - 86);
	if (ImGui::Button("Close", ImVec2(90, 0))) {
		app.showControlsWindow = false;
		rbgba::cancelCapture(app.inputCapture);
	}

	ImGui::End();
}

static void renderLauncher(AppRuntime& app) {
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

static void renderLobbyModal(AppRuntime& app) {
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
	if (app.fullscreen) {
		ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 12.0f, vp->WorkPos.y + 12.0f), ImGuiCond_Always, ImVec2(0.0f, 0.0f));
		if (ImGui::Begin("TouchMenuBtn", nullptr, ovFlags)) {
			if (ImGui::Button(app.showMenuInFullscreen ? "Hide Menu" : "Menu")) {
				app.showMenuInFullscreen = !app.showMenuInFullscreen;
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

static void renderGameView(AppRuntime& app) {
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowPos(vp->WorkPos);
	ImGui::SetNextWindowSize(vp->WorkSize);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 1.0f));
	ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;

	ImGui::Begin("GameViewport", nullptr, flags);

	if (app.gameTex && app.texW > 0 && app.texH > 0) {
		glBindTexture(GL_TEXTURE_2D, app.gameTex);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, app.settings.linearFilter ? GL_LINEAR : GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, app.settings.linearFilter ? GL_LINEAR : GL_NEAREST);

		ImVec2 avail = ImGui::GetContentRegionAvail();
		float drawW = avail.x;
		float drawH = avail.y;
		if (app.settings.integerScaling) {
			int scaleX = std::max(1, (int) (avail.x / (float) app.texW));
			int scaleY = std::max(1, (int) (avail.y / (float) app.texH));
			int scale = std::min(scaleX, scaleY);
			drawW = (float) (app.texW * scale);
			drawH = (float) (app.texH * scale);
		} else if (app.settings.lockAspectRatio) {
			float scale = std::min(avail.x / (float) app.texW, avail.y / (float) app.texH);
			drawW = (float) app.texW * scale;
			drawH = (float) app.texH * scale;
		}
		float offX = std::max(0.0f, (avail.x - drawW) * 0.5f);
		float offY = std::max(0.0f, (avail.y - drawH) * 0.5f);
		ImGui::SetCursorPos(ImVec2(offX, offY));
		ImGui::Image((ImTextureID) (intptr_t) app.gameTex, ImVec2(drawW, drawH));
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
			}
		}
		ImGui::End();
	}

	renderTouchControlsOverlay(app);
}

static void handleCliAutoLaunch(AppRuntime& app, struct mArguments* args, struct mGraphicsOpts* gfx) {
	if (app.initialLaunchConsumed) {
		return;
	}
	app.initialLaunchConsumed = true;

	if (gfx) {
		if (gfx->multiplier > 0) {
			app.settings.windowScale = std::max(1, std::min(6, gfx->multiplier));
		}
		if (gfx->fullscreen) {
			setWindowFullscreen(app, true);
		}
	}
	if (!args || !args->fname) {
		return;
	}

	bool useNetplay = args->netplayHostPort > 0 || args->netplayJoin != nullptr;
	if (useNetplay) {
		NetplayLaunchParams p;
		p.isHost = (args->netplayHostPort > 0);
		p.localRom = args->fname;
		p.hostPort = args->netplayHostPort > 0 ? args->netplayHostPort : 23456;
		if (args->netplayJoin) {
			const char* colon = strrchr(args->netplayJoin, ':');
			if (colon && colon > args->netplayJoin) {
				p.joinHost.assign(args->netplayJoin, (size_t) (colon - args->netplayJoin));
				p.joinPort = atoi(colon + 1);
			} else {
				p.joinHost = args->netplayJoin;
				p.joinPort = 23456;
			}
		}
		p.numPlayers = args->netplayPlayers > 0 ? std::max(2, std::min(mCORE_NETPLAY_MAX_PLAYERS, args->netplayPlayers)) : 2;
		p.requestedSlot = args->netplaySlot >= 1 ? args->netplaySlot : 0;
		p.inputDelay = args->netplayDelay >= 0 ? args->netplayDelay : 1;
		p.maxRollback = args->netplayMaxRollback >= 1 ? args->netplayMaxRollback : 6;
		p.runAheadFrames = args->runAheadFrames >= 0 ? std::max(0, std::min(mCORE_NETPLAY_MAX_RUN_AHEAD, args->runAheadFrames)) : 0;
		if (args->bios) {
			p.biosPath = args->bios;
			p.useBios = true;
		} else {
			p.biosPath = app.settings.biosPath;
			p.useBios = app.settings.useBios;
		}
		if (args->remoteRom) {
			p.remoteRom = args->remoteRom;
		}
		if (args->slotRoms) {
			std::string s(args->slotRoms);
			size_t start = 0;
			for (int idx = 0; idx < mCORE_NETPLAY_MAX_PLAYERS && start <= s.size(); ++idx) {
				size_t comma = s.find(',', start);
				if (comma == std::string::npos) {
					p.slotRoms[idx] = s.substr(start);
					break;
				} else {
					p.slotRoms[idx] = s.substr(start, comma - start);
					start = comma + 1;
				}
			}
		}
		startNetplay(app, p);
	} else {
		if (args->bios) {
			app.settings.biosPath = args->bios;
			app.settings.useBios = true;
			snprintf(app.bufBios, sizeof(app.bufBios), "%s", args->bios);
		}
		startSinglePlayer(app, args->fname, args);
	}
}

} // namespace

extern "C" int rbgbaRunUI(struct mArguments* initialArgs, struct mGraphicsOpts* initialGraphicsOpts) {
	if (!SDL_OK(SDL_Init(SDL_INIT_VIDEO))) {
		printf("Could not initialize video: %s\n", SDL_GetError());
		return 1;
	}

	SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
#ifdef RBGBA_UI_USE_GLES
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#endif

	std::unique_ptr<AppRuntime> appPtr(new AppRuntime());
	AppRuntime& app = *appPtr;
	loadUiSettings(app.settings);
	syncBuffersFromSettings(app);
	app.initialArgs = initialArgs;

	int initW = 960;
	int initH = 640;
	Uint32 winFlags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE;
	const char* videoDriver = SDL_GetCurrentVideoDriver();
	bool isKmsOrHandheld = (videoDriver &&
	                        (strcmp(videoDriver, "KMSDRM") == 0 || strcmp(videoDriver, "mali") == 0 ||
	                         strcmp(videoDriver, "fbdev") == 0)) ||
	                       (getenv("RBGBA_HANDHELD") && atoi(getenv("RBGBA_HANDHELD")) != 0);
#ifdef __ANDROID__
	winFlags |= SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_ALLOW_HIGHDPI;
	app.fullscreen = true;
#endif
	if (isKmsOrHandheld || app.settings.fullscreen || (initialGraphicsOpts && initialGraphicsOpts->fullscreen)) {
		winFlags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
		app.fullscreen = true;
	}

	app.window = SDL_CreateWindow("rbGBA", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, initW, initH, winFlags);
	if (!app.window) {
		printf("Could not create window: %s\n", SDL_GetError());
		SDL_Quit();
		return 1;
	}
#ifndef __ANDROID__
	if (!isKmsOrHandheld) {
		SDL_SetWindowMinimumSize(app.window, 640, 440);
	}
#endif

	app.glCtx = SDL_GL_CreateContext(app.window);
	if (!app.glCtx) {
		printf("Could not create OpenGL context: %s\n", SDL_GetError());
		SDL_DestroyWindow(app.window);
		SDL_Quit();
		return 1;
	}
	SDL_GL_MakeCurrent(app.window, app.glCtx);
	SDL_GL_SetSwapInterval(1);

	glGenTextures(1, &app.gameTex);
	glBindTexture(GL_TEXTURE_2D, app.gameTex);
#ifdef GL_CLAMP_TO_EDGE
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
#else
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
#endif
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

	mStandardLoggerInit(&app.logger);
	mLogSetDefaultLogger(&app.logger.d);
	mSDLInitEvents(&app.events);
	SDL_EventState(SDL_DROPFILE, SDL_ENABLE);

	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
	applyImGuiTheme();
#ifdef __ANDROID__
	{
		int initW = 0, initH = 0;
		SDL_GetWindowSize(app.window, &initW, &initH);
		float minDim = (float) std::min(initW, initH);
		float maxScaleForScreen = (minDim > 0.0f) ? std::max(1.1f, minDim / 520.0f) : 2.5f;
		float ddpi = 160.0f;
		if (SDL_GetDisplayDPI(0, &ddpi, nullptr, nullptr) == 0 && ddpi > 160.0f) {
			float scale = std::max(1.2f, std::min(std::min(2.5f, maxScaleForScreen), ddpi / 160.0f));
			ImGui::GetStyle().ScaleAllSizes(scale * 0.7f);
			io.FontGlobalScale = scale;
		} else {
			io.FontGlobalScale = std::min(1.6f, maxScaleForScreen);
		}
	}
#endif

	ImGui_ImplSDL2_InitForOpenGL(app.window, app.glCtx);
	ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual, nullptr, 0);
#ifdef RBGBA_UI_USE_GLES
	ImGui_ImplOpenGL3_Init("#version 100");
#else
	ImGui_ImplOpenGL2_Init();
#endif

	handleCliAutoLaunch(app, initialArgs, initialGraphicsOpts);

	while (app.running) {
		SDL_Event ev;
		while (SDL_PollEvent(&ev)) {
			if (ev.type == SDL_JOYDEVICEADDED || ev.type == SDL_JOYDEVICEREMOVED) {
				mSDLHandleHotplugEvent(&app.events, &ev, app.core ? mCoreConfigGetInput(&app.core->config) : nullptr);
				if (app.state == SESSION_RUNNING) {
					syncPlayerJoystick(app);
				}
				if (app.inputCapture.active) {
					rbgba::refreshCaptureBaselines(app.inputCapture, &app.events);
				}
			}

			if (app.inputCapture.active &&
			    (ev.type == SDL_KEYDOWN || ev.type == SDL_KEYUP ||
			     ev.type == SDL_CONTROLLERBUTTONDOWN || ev.type == SDL_CONTROLLERBUTTONUP ||
			     ev.type == SDL_CONTROLLERAXISMOTION ||
			     ev.type == SDL_JOYBUTTONDOWN || ev.type == SDL_JOYBUTTONUP ||
			     ev.type == SDL_JOYAXISMOTION || ev.type == SDL_JOYHATMOTION)) {
				rbgba::InputBinding captured;
				rbgba::CaptureResult res = rbgba::processCaptureEvent(app.inputCapture, app.settings.input, &app.events, ev, SDL_GetTicks(), captured);
				if (res == rbgba::CAPTURE_CANCELLED) {
					app.inputCapture.feedback = "Rebinding cancelled.";
					app.inputCapture.feedbackIsWarning = false;
				} else if (res == rbgba::CAPTURE_BOUND) {
					advanceOrFinishCapture(app, captured);
				}
				continue;
			}

			ImGui_ImplSDL2_ProcessEvent(&ev);

			if (ev.type == SDL_QUIT) {
				app.running = false;
				break;
			}

			if (ev.type == SDL_DROPFILE && ev.drop.file) {
				if (app.state == SESSION_IDLE) {
					std::string dropped = ev.drop.file;
					snprintf(app.bufLastRom, sizeof(app.bufLastRom), "%s", dropped.c_str());
					snprintf(app.bufNetRom, sizeof(app.bufNetRom), "%s", dropped.c_str());
					app.settings.lastRom = dropped;
					app.settings.netplayRom = dropped;
					setInfoBanner(app, "Loaded ROM path: " + basenameOf(dropped));
				}
				SDL_free(ev.drop.file);
				continue;
			}

			if (ev.type == SDL_CONTROLLERBUTTONDOWN && app.fullscreen && app.state == SESSION_RUNNING) {
				bool toggleMenu = (ev.cbutton.button == SDL_CONTROLLER_BUTTON_GUIDE);
				if (!toggleMenu &&
				    (ev.cbutton.button == SDL_CONTROLLER_BUTTON_START || ev.cbutton.button == SDL_CONTROLLER_BUTTON_BACK)) {
					SDL_GameController* ctrl = SDL_GameControllerFromInstanceID(ev.cbutton.which);
					if (ctrl &&
					    SDL_GameControllerGetButton(ctrl, SDL_CONTROLLER_BUTTON_START) &&
					    SDL_GameControllerGetButton(ctrl, SDL_CONTROLLER_BUTTON_BACK)) {
						toggleMenu = true;
					}
				}
				if (toggleMenu) {
					app.showMenuInFullscreen = !app.showMenuInFullscreen;
					continue;
				}
			}

			if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
				SDL_Keycode sym = ev.key.keysym.sym;
				Uint16 mod = ev.key.keysym.mod;
				if (sym == SDLK_F3 && !rbgba::isKeyBoundToGba(app.settings.input, SDLK_F3)) {
					app.settings.showHud = !app.settings.showHud;
					saveUiSettings(app.settings);
					continue;
				}
				if (sym == SDLK_F1 && app.fullscreen && !rbgba::isKeyBoundToGba(app.settings.input, SDLK_F1)) {
					app.showMenuInFullscreen = !app.showMenuInFullscreen;
					continue;
				}
				if (sym == SDLK_RETURN && (mod & KMOD_ALT)) {
					setWindowFullscreen(app, !app.fullscreen);
					saveUiSettings(app.settings);
					continue;
				}
			}

			if (app.state == SESSION_RUNNING) {
				bool uiBlockingGame = app.showControlsWindow || app.inputCapture.active ||
				                      io.WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
				if (ev.type == SDL_KEYDOWN || ev.type == SDL_KEYUP) {
					if (!uiBlockingGame &&
					    app.settings.input.sourceMode != rbgba::INPUT_SOURCE_CONTROLLER_ONLY &&
					    !rbgba::isKeyBoundToGba(app.settings.input, ev.key.keysym.sym)) {
						mSDLHandleEvent(&app.thread, &app.player, &ev);
					}
				} else if (ev.type == SDL_WINDOWEVENT) {
					mSDLHandleEvent(&app.thread, &app.player, &ev);
				}
			}
		}

		if (!app.running) {
			break;
		}

		if (app.state == SESSION_NETPLAY_CONNECTING && app.handshakeDone) {
			finishNetplayHandshake(app);
		}

		if (app.state == SESSION_RUNNING) {
			if (!mCoreThreadIsActive(&app.thread)) {
				stopSession(app, true);
			} else {
				unsigned w = 0, h = 0;
				app.core->currentVideoSize(app.core, &w, &h);
				if (w != app.gameW || h != app.gameH) {
					ensureVideoBuffers(app, w, h);
				}
				if (mCoreSyncWaitFrameStart(&app.thread.impl->sync)) {
					uploadGameFrame(app);
				}
				mCoreSyncWaitFrameEnd(&app.thread.impl->sync);
			}
		}

#ifdef __ANDROID__
		{
			std::string pickedPath;
			bool hasPicked = false;
			bool wasCancelled = false;
			{
				std::lock_guard<std::mutex> lock(s_androidPickMutex);
				if (s_androidPickReady) {
					pickedPath = s_androidPickedPath;
					hasPicked = true;
					s_androidPickReady = false;
				} else if (s_androidPickCancelled) {
					wasCancelled = true;
					s_androidPickCancelled = false;
				}
			}
			if (hasPicked && app.pendingAndroidTarget != TARGET_NONE) {
				FileTargetKind tgt = app.pendingAndroidTarget;
				int slot = app.pendingAndroidSlot;
				app.pendingAndroidTarget = TARGET_NONE;
				applyPickedFile(app, tgt, slot, pickedPath);
			} else if (wasCancelled) {
				app.pendingAndroidTarget = TARGET_NONE;
			}
		}
#endif

		bool allowUiKeyboardNav = (app.state != SESSION_RUNNING) || app.showControlsWindow || app.wasUiPopupOpen || app.showMenuInFullscreen;
		bool allowUiGamepadNav = allowUiKeyboardNav && !app.inputCapture.active;
		if (allowUiKeyboardNav) {
			io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
		} else {
			io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
		}
		if (allowUiGamepadNav) {
			io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
			std::vector<SDL_GameController*> navPads;
			size_t joyCount = SDL_JoystickListSize(&app.events.joysticks);
			navPads.reserve(joyCount);
			for (size_t i = 0; i < joyCount; ++i) {
				const struct SDL_JoystickCombo* combo = SDL_JoystickListGetConstPointer(&app.events.joysticks, i);
				if (combo && combo->controller) {
					navPads.push_back(combo->controller);
				}
			}
			ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual,
			                              navPads.empty() ? nullptr : navPads.data(),
			                              (int) navPads.size());
		} else {
			io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
			ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual, nullptr, 0);
		}

#ifdef RBGBA_UI_USE_GLES
		ImGui_ImplOpenGL3_NewFrame();
#else
		ImGui_ImplOpenGL2_NewFrame();
#endif
		ImGui_ImplSDL2_NewFrame();
		ImGui::NewFrame();

		if (app.state == SESSION_RUNNING) {
			bool uiBlockingGame = app.showControlsWindow || app.inputCapture.active || app.showMenuInFullscreen ||
			                      io.WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
			bool hasKeyboardFocus = (SDL_GetWindowFlags(app.window) & SDL_WINDOW_INPUT_FOCUS) != 0;
			uint16_t keys = uiBlockingGame ? 0 : (rbgba::pollLiveGbaKeyMask(app.settings.input, &app.events, hasKeyboardFocus) | app.touchKeys);
			applyLiveKeysToSession(app, keys);
		}

		if (!app.fullscreen || app.state != SESSION_RUNNING || app.showMenuInFullscreen) {
			renderMainMenuBar(app);
		}

		if (app.state == SESSION_IDLE) {
			renderLauncher(app);
		} else if (app.state == SESSION_NETPLAY_CONNECTING) {
			renderLauncher(app);
			renderLobbyModal(app);
		} else if (app.state == SESSION_RUNNING) {
			renderGameView(app);
		}

		if (app.showControlsWindow) {
			renderControlsWindow(app);
		}
#ifndef _WIN32
		renderFileBrowserModal(app);
#endif

		app.wasUiPopupOpen = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
		ImGui::Render();
		int winW = 0, winH = 0;
		SDL_GL_GetDrawableSize(app.window, &winW, &winH);
		glViewport(0, 0, winW, winH);
		glClearColor(0.06f, 0.07f, 0.09f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
#ifdef RBGBA_UI_USE_GLES
		ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
#else
		ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
#endif
		SDL_GL_SwapWindow(app.window);
	}

	stopSession(app, false);
	saveUiSettings(app.settings);

#ifdef RBGBA_UI_USE_GLES
	ImGui_ImplOpenGL3_Shutdown();
#else
	ImGui_ImplOpenGL2_Shutdown();
#endif
	ImGui_ImplSDL2_Shutdown();
	ImGui::DestroyContext();

	if (app.gameTex) {
		glDeleteTextures(1, &app.gameTex);
		app.gameTex = 0;
	}

	mSDLDeinitEvents(&app.events);
	mStandardLoggerDeinit(&app.logger);

	SDL_GL_DeleteContext(app.glCtx);
	SDL_DestroyWindow(app.window);
	SDL_Quit();
	return 0;
}

#ifdef __ANDROID__
extern "C" JNIEXPORT void JNICALL
Java_io_github_marulian_rbgba_RbGbaActivity_nativeOnFilePicked(JNIEnv* env, jclass clazz, jstring jpath) {
	(void) clazz;
	if (!jpath) {
		return;
	}
	const char* utf = env->GetStringUTFChars(jpath, nullptr);
	if (utf) {
		std::lock_guard<std::mutex> lock(s_androidPickMutex);
		s_androidPickedPath = utf;
		s_androidPickReady = true;
		s_androidPickCancelled = false;
		env->ReleaseStringUTFChars(jpath, utf);
	}
}

extern "C" JNIEXPORT void JNICALL
Java_io_github_marulian_rbgba_RbGbaActivity_nativeOnFilePickCancelled(JNIEnv* env, jclass clazz) {
	(void) env;
	(void) clazz;
	std::lock_guard<std::mutex> lock(s_androidPickMutex);
	s_androidPickCancelled = true;
}
#endif
