/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "ui-state.h"

#include <mgba/core/rewind.h>
#include <mgba-util/configuration.h>
#include <mgba-util/vfs.h>

#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace rbgba {
namespace ui {

std::string trimStr(const std::string& s) {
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

std::string basenameOf(const std::string& path) {
	size_t pos = path.find_last_of("/\\");
	if (pos == std::string::npos) {
		return path;
	}
	return path.substr(pos + 1);
}

std::string dirnameOf(const std::string& path) {
	size_t pos = path.find_last_of("/\\");
	if (pos == std::string::npos) {
		return "";
	}
	return path.substr(0, pos);
}

void addRecentRom(UiSettings& cfg, const std::string& romPath) {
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

void initBaseOpts(struct mCoreOptions* opts) {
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
	opts->lockAspectRatio = true;
	opts->lockIntegerScaling = false;
	opts->interframeBlending = false;
	opts->resampleVideo = false;
	opts->frameskip = 0;
	opts->fpsTarget = 60.0f;
	opts->fullscreen = 0;
}

static std::string getConfigDir(bool* outFromEnv) {
	char dir[PATH_MAX] = {0};
	const char* dataDir = getenv("RBGBA_DATA_DIR");
	bool fromEnv = (dataDir && dataDir[0] != '\0');
	if (fromEnv) {
		snprintf(dir, sizeof(dir), "%s", dataDir);
	} else {
		mCoreConfigDirectory(dir, sizeof(dir));
	}
#ifdef _WIN32
	_mkdir(dir);
#else
	mkdir(dir, 0755);
#endif
	if (outFromEnv) {
		*outFromEnv = fromEnv;
	}
	return std::string(dir);
}

static std::string getConfigIniPath(bool* outUseCustomPath) {
	bool fromEnv = false;
	std::string path = getConfigDir(&fromEnv);
	if (!path.empty() && path.back() != '/' && path.back() != '\\') {
		path += PATH_SEP;
	}
	path += "config.ini";
	if (outUseCustomPath) {
		*outUseCustomPath = fromEnv;
	}
	return path;
}

static std::string getLegacyUiIniPath() {
	std::string path = getConfigDir(nullptr);
	if (!path.empty() && path.back() != '/' && path.back() != '\\') {
		path += PATH_SEP;
	}
	path += "rbgba-ui.ini";
	return path;
}

static bool loadLegacyUiIni(UiSettings& cfg) {
	std::string path = getLegacyUiIniPath();
	FILE* f = fopen(path.c_str(), "rb");
	if (!f) {
		return false;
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
		else if (k == "windowScale") cfg.windowScale = std::max(1, std::min(8, atoi(v.c_str())));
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
		} else if (k.rfind("inputBind.", 0) == 0) {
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
		} else if (k.rfind("netplaySlotRom", 0) == 0 && k.size() == 15) {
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
	return true;
}

static std::string getSectionStr(const struct Configuration* table, const char* section, const char* key, const std::string& defVal = std::string()) {
	const char* v = ConfigurationGetValue(table, section, key);
	return v ? std::string(v) : defVal;
}

static int getSectionInt(const struct Configuration* table, const char* section, const char* key, int defVal) {
	const char* v = ConfigurationGetValue(table, section, key);
	if (!v || !v[0]) {
		return defVal;
	}
	return atoi(v);
}

static bool getSectionBool(const struct Configuration* table, const char* section, const char* key, bool defVal) {
	const char* v = ConfigurationGetValue(table, section, key);
	if (!v || !v[0]) {
		return defVal;
	}
	return atoi(v) != 0;
}

static void loadSettingsFromCoreConfig(const struct mCoreConfig* cfg, UiSettings& s) {
	const char* bios = mCoreConfigGetValue(cfg, "bios");
	if (bios) {
		s.biosPath = bios;
	}
	bool bVal = false;
	int iVal = 0;
	if (mCoreConfigGetBoolValue(cfg, "useBios", &bVal)) {
		s.useBios = bVal;
	}
	if (mCoreConfigGetIntValue(cfg, "runAheadFrames", &iVal)) {
		s.runAheadFrames = std::max(0, std::min(mCORE_RUNAHEAD_MAX_FRAMES, iVal));
	}
	if (mCoreConfigGetIntValue(cfg, "fullscreen", &iVal)) {
		s.fullscreen = (iVal != 0);
	}
	if (mCoreConfigGetBoolValue(cfg, "lockAspectRatio", &bVal)) {
		s.lockAspectRatio = bVal;
	}
	if (mCoreConfigGetBoolValue(cfg, "lockIntegerScaling", &bVal)) {
		s.integerScaling = bVal;
	}
	if (mCoreConfigGetBoolValue(cfg, "interframeBlending", &bVal)) {
		s.interframeBlending = bVal;
	}
	if (mCoreConfigGetBoolValue(cfg, "resampleVideo", &bVal)) {
		s.linearFilter = bVal;
	}
	if (mCoreConfigGetIntValue(cfg, "frameskip", &iVal)) {
		s.frameskip = std::max(0, std::min(10, iVal));
	}
	float fVal = 0.0f;
	if (mCoreConfigGetFloatValue(cfg, "fpsTarget", &fVal) && fVal > 0.0f) {
		s.fpsTarget = std::max(15.0f, std::min(240.0f, fVal));
	}
	if (mCoreConfigGetBoolValue(cfg, "audioSync", &bVal)) {
		s.audioSync = bVal;
	}
	if (mCoreConfigGetBoolValue(cfg, "videoSync", &bVal)) {
		s.videoSync = bVal;
	}
	if (mCoreConfigGetBoolValue(cfg, "lockFrameSize", &bVal)) {
		s.lockFrameSize = bVal;
	}
	if (mCoreConfigGetIntValue(cfg, "volume", &iVal)) {
		int pct = (iVal * 100 + 128) / 256;
		s.volume = std::max(0, std::min(100, pct));
	}
	if (mCoreConfigGetBoolValue(cfg, "mute", &bVal)) {
		s.muted = bVal;
	}
	if (mCoreConfigGetBoolValue(cfg, "fastForwardMute", &bVal)) {
		s.fastForwardMute = bVal;
	}
	if (mCoreConfigGetBoolValue(cfg, "muteOnFocusLost", &bVal)) {
		s.muteOnFocusLost = bVal;
	}
	if (mCoreConfigGetBoolValue(cfg, "muteOnMinimize", &bVal)) {
		s.muteOnMinimize = bVal;
	}
	const char* ssPath = mCoreConfigGetValue(cfg, "screenshotPath");
	if (ssPath) {
		s.screenshotPath = ssPath;
	}
	if (mCoreConfigGetFloatValue(cfg, "fastForwardRatio", &fVal)) {
		if (fVal <= 0.0f) {
			s.fastForwardRatio = -1.0f;
		} else {
			s.fastForwardRatio = std::max(2.0f, std::min(10.0f, fVal));
		}
	}
	if (mCoreConfigGetBoolValue(cfg, "rewindEnable", &bVal)) {
		s.rewindEnable = bVal;
	}
	if (mCoreConfigGetIntValue(cfg, "rewindBufferCapacity", &iVal)) {
		s.rewindBufferCapacity = std::max(60, std::min(36000, iVal));
	}
	if (mCoreConfigGetIntValue(cfg, "rewindBufferInterval", &iVal)) {
		s.rewindBufferInterval = std::max(1, std::min(60, iVal));
	}
	if (mCoreConfigGetIntValue(cfg, "autofireThreshold", &iVal)) {
		s.autofireThreshold = std::max(1, std::min(10, iVal));
	}

	const struct Configuration* tbl = &cfg->configTable;

	// [rbgba.ui]
	s.lastRom = getSectionStr(tbl, "rbgba.ui", "lastRom", s.lastRom);
	s.lastRomDir = getSectionStr(tbl, "rbgba.ui", "lastRomDir", s.lastRomDir);
	s.windowScale = std::max(1, std::min(8, getSectionInt(tbl, "rbgba.ui", "windowScale", s.windowScale)));
	s.showHud = getSectionBool(tbl, "rbgba.ui", "showHud", s.showHud);
	s.showTouchControls = getSectionBool(tbl, "rbgba.ui", "showTouchControls", s.showTouchControls);
	s.autoHideTouchWithGamepad = getSectionBool(tbl, "rbgba.ui", "autoHideTouchWithGamepad", s.autoHideTouchWithGamepad);
	s.autofireOnlyWhenHeld = getSectionBool(tbl, "rbgba.ui", "autofireOnlyWhenHeld", s.autofireOnlyWhenHeld);
	s.solarLevel = std::max(0, std::min(10, getSectionInt(tbl, "rbgba.ui", "solarLevel", s.solarLevel)));

	// [rbgba.netplay]
	s.netplayMode = getSectionInt(tbl, "rbgba.netplay", "mode", s.netplayMode) != 0 ? 1 : 0;
	s.netplayRom = getSectionStr(tbl, "rbgba.netplay", "rom", s.netplayRom);
	s.netplayHostPort = std::max(1, std::min(65535, getSectionInt(tbl, "rbgba.netplay", "hostPort", s.netplayHostPort)));
	{
		std::string jh = getSectionStr(tbl, "rbgba.netplay", "joinHost", s.netplayJoinHost);
		s.netplayJoinHost = jh.empty() ? "127.0.0.1" : jh;
	}
	s.netplayJoinPort = std::max(1, std::min(65535, getSectionInt(tbl, "rbgba.netplay", "joinPort", s.netplayJoinPort)));
	s.netplayPlayers = std::max(2, std::min(mCORE_NETPLAY_MAX_PLAYERS, getSectionInt(tbl, "rbgba.netplay", "players", s.netplayPlayers)));
	s.netplayDelay = std::max(0, std::min(6, getSectionInt(tbl, "rbgba.netplay", "delay", s.netplayDelay)));
	s.netplayMaxRollback = std::max(1, std::min(mCORE_NETPLAY_MAX_ROLLBACK, getSectionInt(tbl, "rbgba.netplay", "maxRollback", s.netplayMaxRollback)));
	s.netplayRunAhead = std::max(0, std::min(mCORE_NETPLAY_MAX_RUN_AHEAD, getSectionInt(tbl, "rbgba.netplay", "runAhead", s.netplayRunAhead)));
	s.netplayAudioBufferMs = std::max(0, std::min(250, getSectionInt(tbl, "rbgba.netplay", "audioBufferMs", s.netplayAudioBufferMs)));
	s.netplayMixedRoms = getSectionBool(tbl, "rbgba.netplay", "mixedRoms", s.netplayMixedRoms);
	s.netplayRemoteRom = getSectionStr(tbl, "rbgba.netplay", "remoteRom", s.netplayRemoteRom);
	for (int i = 0; i < mCORE_NETPLAY_MAX_PLAYERS; ++i) {
		char key[32];
		snprintf(key, sizeof(key), "slotRom%d", i);
		s.netplaySlotRoms[i] = getSectionStr(tbl, "rbgba.netplay", key, s.netplaySlotRoms[i]);
	}
	s.netplayRequestedSlot = std::max(0, std::min(3, getSectionInt(tbl, "rbgba.netplay", "requestedSlot", s.netplayRequestedSlot)));
	s.netplayUseRoomCode = getSectionBool(tbl, "rbgba.netplay", "useRoomCode", s.netplayUseRoomCode);
	s.netplayRendezvousHost = getSectionStr(tbl, "rbgba.netplay", "rendezvousHost", s.netplayRendezvousHost);
	s.netplayRendezvousPort = std::max(1, std::min(65535, getSectionInt(tbl, "rbgba.netplay", "rendezvousPort", s.netplayRendezvousPort)));
	s.netplayRoomCode = getSectionStr(tbl, "rbgba.netplay", "roomCode", s.netplayRoomCode);

	// [rbgba.input]
	s.input.leftStickAsDpad = getSectionBool(tbl, "rbgba.input", "leftStickAsDpad", s.input.leftStickAsDpad);
	s.input.deadzone = std::max(rbgba::kMinDeadzone, std::min(rbgba::kMaxDeadzone, getSectionInt(tbl, "rbgba.input", "deadzone", s.input.deadzone)));
	s.input.selectedDeviceGuid = getSectionStr(tbl, "rbgba.input", "deviceGuid", s.input.selectedDeviceGuid);
	s.input.selectedDeviceOrdinal = std::max(0, getSectionInt(tbl, "rbgba.input", "deviceOrdinal", s.input.selectedDeviceOrdinal));
	{
		int m = std::max(0, std::min(2, getSectionInt(tbl, "rbgba.input", "sourceMode", (int) s.input.sourceMode)));
		s.input.sourceMode = (rbgba::InputSourceMode) m;
	}
	for (int k = 0; k < GBA_KEY_MAX; ++k) {
		for (int slot = 0; slot < rbgba::kInputSlotCount; ++slot) {
			char key[64];
			snprintf(key, sizeof(key), "bind.%s.%d", rbgba::gbaKeyConfigName((GBAKey) k), slot);
			const char* val = ConfigurationGetValue(tbl, "rbgba.input", key);
			if (val) {
				rbgba::InputBinding parsed;
				if (rbgba::deserializeBinding(val, parsed)) {
					s.input.bindings[k][slot] = parsed;
				}
			}
		}
	}

	// [rbgba.recents]
	s.recentRoms.clear();
	for (int i = 0; i < RBGBA_MAX_RECENTS; ++i) {
		char key[32];
		snprintf(key, sizeof(key), "recent%d", i);
		const char* val = ConfigurationGetValue(tbl, "rbgba.recents", key);
		if (val && val[0]) {
			std::string r(val);
			if (std::find(s.recentRoms.begin(), s.recentRoms.end(), r) == s.recentRoms.end()) {
				s.recentRoms.push_back(r);
			}
		}
	}
}

void syncCoreConfigFromSettings(AppRuntime& app) {
	if (!app.coreConfigInit) {
		return;
	}
	const UiSettings& s = app.settings;
	struct mCoreConfig* cfg = &app.coreConfig;

	mCoreConfigSetValue(cfg, "bios", s.biosPath.c_str());
	mCoreConfigSetIntValue(cfg, "useBios", s.useBios ? 1 : 0);
	mCoreConfigSetIntValue(cfg, "runAheadFrames", s.runAheadFrames);
	mCoreConfigSetIntValue(cfg, "fullscreen", s.fullscreen ? 1 : 0);
	mCoreConfigSetIntValue(cfg, "lockAspectRatio", s.lockAspectRatio ? 1 : 0);
	mCoreConfigSetIntValue(cfg, "lockIntegerScaling", s.integerScaling ? 1 : 0);
	mCoreConfigSetIntValue(cfg, "lockFrameSize", s.lockFrameSize ? 1 : 0);
	mCoreConfigSetIntValue(cfg, "interframeBlending", s.interframeBlending ? 1 : 0);
	mCoreConfigSetIntValue(cfg, "resampleVideo", s.linearFilter ? 1 : 0);
	mCoreConfigSetIntValue(cfg, "frameskip", s.frameskip);
	mCoreConfigSetFloatValue(cfg, "fpsTarget", s.fpsTarget);
	mCoreConfigSetIntValue(cfg, "audioSync", s.audioSync ? 1 : 0);
	mCoreConfigSetIntValue(cfg, "videoSync", s.videoSync ? 1 : 0);
	int vol = std::max(0, std::min(0x100, (s.volume * 0x100 + 50) / 100));
	mCoreConfigSetIntValue(cfg, "volume", vol);
	mCoreConfigSetIntValue(cfg, "mute", s.muted ? 1 : 0);
	mCoreConfigSetIntValue(cfg, "fastForwardMute", s.fastForwardMute ? 1 : 0);
	mCoreConfigSetIntValue(cfg, "muteOnFocusLost", s.muteOnFocusLost ? 1 : 0);
	mCoreConfigSetIntValue(cfg, "muteOnMinimize", s.muteOnMinimize ? 1 : 0);
	if (!s.screenshotPath.empty()) {
		mCoreConfigSetValue(cfg, "screenshotPath", s.screenshotPath.c_str());
	} else {
		ConfigurationClearValue(&cfg->configTable, cfg->port, "screenshotPath");
	}
	mCoreConfigSetFloatValue(cfg, "fastForwardRatio", s.fastForwardRatio);
	mCoreConfigSetIntValue(cfg, "rewindEnable", s.rewindEnable ? 1 : 0);
	mCoreConfigSetIntValue(cfg, "rewindBufferCapacity", s.rewindBufferCapacity);
	mCoreConfigSetIntValue(cfg, "rewindBufferInterval", s.rewindBufferInterval);
	mCoreConfigSetIntValue(cfg, "autofireThreshold", s.autofireThreshold);

	struct Configuration* tbl = &cfg->configTable;

	// [rbgba.ui]
	ConfigurationSetValue(tbl, "rbgba.ui", "lastRom", s.lastRom.c_str());
	ConfigurationSetValue(tbl, "rbgba.ui", "lastRomDir", s.lastRomDir.c_str());
	ConfigurationSetIntValue(tbl, "rbgba.ui", "windowScale", s.windowScale);
	ConfigurationSetIntValue(tbl, "rbgba.ui", "showHud", s.showHud ? 1 : 0);
	ConfigurationSetIntValue(tbl, "rbgba.ui", "showTouchControls", s.showTouchControls ? 1 : 0);
	ConfigurationSetIntValue(tbl, "rbgba.ui", "autoHideTouchWithGamepad", s.autoHideTouchWithGamepad ? 1 : 0);
	ConfigurationSetIntValue(tbl, "rbgba.ui", "autofireOnlyWhenHeld", s.autofireOnlyWhenHeld ? 1 : 0);
	ConfigurationSetIntValue(tbl, "rbgba.ui", "solarLevel", s.solarLevel);

	// [rbgba.netplay]
	ConfigurationSetIntValue(tbl, "rbgba.netplay", "mode", s.netplayMode);
	ConfigurationSetValue(tbl, "rbgba.netplay", "rom", s.netplayRom.c_str());
	ConfigurationSetIntValue(tbl, "rbgba.netplay", "hostPort", s.netplayHostPort);
	ConfigurationSetValue(tbl, "rbgba.netplay", "joinHost", s.netplayJoinHost.c_str());
	ConfigurationSetIntValue(tbl, "rbgba.netplay", "joinPort", s.netplayJoinPort);
	ConfigurationSetIntValue(tbl, "rbgba.netplay", "players", s.netplayPlayers);
	ConfigurationSetIntValue(tbl, "rbgba.netplay", "delay", s.netplayDelay);
	ConfigurationSetIntValue(tbl, "rbgba.netplay", "maxRollback", s.netplayMaxRollback);
	ConfigurationSetIntValue(tbl, "rbgba.netplay", "runAhead", s.netplayRunAhead);
	ConfigurationSetIntValue(tbl, "rbgba.netplay", "audioBufferMs", s.netplayAudioBufferMs);
	ConfigurationSetIntValue(tbl, "rbgba.netplay", "mixedRoms", s.netplayMixedRoms ? 1 : 0);
	ConfigurationSetValue(tbl, "rbgba.netplay", "remoteRom", s.netplayRemoteRom.c_str());
	for (int i = 0; i < mCORE_NETPLAY_MAX_PLAYERS; ++i) {
		char key[32];
		snprintf(key, sizeof(key), "slotRom%d", i);
		ConfigurationSetValue(tbl, "rbgba.netplay", key, s.netplaySlotRoms[i].c_str());
	}
	ConfigurationSetIntValue(tbl, "rbgba.netplay", "requestedSlot", s.netplayRequestedSlot);
	ConfigurationSetIntValue(tbl, "rbgba.netplay", "useRoomCode", s.netplayUseRoomCode ? 1 : 0);
	ConfigurationSetValue(tbl, "rbgba.netplay", "rendezvousHost", s.netplayRendezvousHost.c_str());
	ConfigurationSetIntValue(tbl, "rbgba.netplay", "rendezvousPort", s.netplayRendezvousPort);
	ConfigurationSetValue(tbl, "rbgba.netplay", "roomCode", s.netplayRoomCode.c_str());

	// [rbgba.input]
	ConfigurationSetIntValue(tbl, "rbgba.input", "leftStickAsDpad", s.input.leftStickAsDpad ? 1 : 0);
	ConfigurationSetIntValue(tbl, "rbgba.input", "deadzone", s.input.deadzone);
	ConfigurationSetValue(tbl, "rbgba.input", "deviceGuid", s.input.selectedDeviceGuid.c_str());
	ConfigurationSetIntValue(tbl, "rbgba.input", "deviceOrdinal", s.input.selectedDeviceOrdinal);
	ConfigurationSetIntValue(tbl, "rbgba.input", "sourceMode", (int) s.input.sourceMode);
	for (int k = 0; k < GBA_KEY_MAX; ++k) {
		for (int slot = 0; slot < rbgba::kInputSlotCount; ++slot) {
			char key[64];
			snprintf(key, sizeof(key), "bind.%s.%d", rbgba::gbaKeyConfigName((GBAKey) k), slot);
			ConfigurationSetValue(tbl, "rbgba.input", key, rbgba::serializeBinding(s.input.bindings[k][slot]).c_str());
		}
	}

	// [rbgba.recents]
	ConfigurationDeleteSection(tbl, "rbgba.recents");
	for (size_t i = 0; i < s.recentRoms.size() && i < RBGBA_MAX_RECENTS; ++i) {
		char key[32];
		snprintf(key, sizeof(key), "recent%zu", i);
		ConfigurationSetValue(tbl, "rbgba.recents", key, s.recentRoms[i].c_str());
	}
}

void initAppConfig(AppRuntime& app) {
	initBaseOpts(&app.baseOpts);
	mCoreConfigInit(&app.coreConfig, RBGBA_PORT);
	app.coreConfigInit = true;
	mCoreConfigLoadDefaults(&app.coreConfig, &app.baseOpts);
	mCoreConfigSetDefaultIntValue(&app.coreConfig, "logToStdout", true);

	bool useCustomPath = false;
	std::string configPath = getConfigIniPath(&useCustomPath);
	if (useCustomPath) {
		mCoreConfigLoadPath(&app.coreConfig, configPath.c_str());
	} else {
		mCoreConfigLoad(&app.coreConfig);
	}

	if (!ConfigurationHasSection(&app.coreConfig.configTable, "rbgba.ui") && loadLegacyUiIni(app.settings)) {
		saveAppConfig(app);
	} else {
		loadSettingsFromCoreConfig(&app.coreConfig, app.settings);
	}
}

void deinitAppConfig(AppRuntime& app) {
	if (app.coreConfigInit) {
		mCoreConfigDeinit(&app.coreConfig);
		app.coreConfigInit = false;
	}
	mCoreConfigFreeOpts(&app.baseOpts);
}

void saveAppConfig(AppRuntime& app) {
	if (!app.coreConfigInit) {
		return;
	}
	syncCoreConfigFromSettings(app);
	bool useCustomPath = false;
	std::string configPath = getConfigIniPath(&useCustomPath);
	if (useCustomPath) {
		mCoreConfigSavePath(&app.coreConfig, configPath.c_str());
	} else {
		mCoreConfigSave(&app.coreConfig);
	}
}

static void copyAppConfigToCoreConfig(const struct mCoreConfig* src, struct mCoreConfig* dst) {
	struct VFile* vf = VFileMemChunk(nullptr, 0);
	if (!vf) {
		return;
	}
	if (mCoreConfigSaveVFile(src, vf)) {
		vf->seek(vf, 0, SEEK_SET);
		mCoreConfigLoadVFile(dst, vf);
	}
	vf->close(vf);
}

std::string serializeAppConfigSnapshot(const AppRuntime& app) {
	if (!app.coreConfigInit) {
		return std::string();
	}
	struct VFile* vf = VFileMemChunk(nullptr, 0);
	if (!vf) {
		return std::string();
	}
	std::string out;
	if (mCoreConfigSaveVFile(&app.coreConfig, vf)) {
		ssize_t len = vf->size(vf);
		if (len > 0) {
			out.resize((size_t) len);
			vf->seek(vf, 0, SEEK_SET);
			ssize_t got = vf->read(vf, &out[0], (size_t) len);
			if (got < 0) {
				out.clear();
			} else if (got < len) {
				out.resize((size_t) got);
			}
		}
	}
	vf->close(vf);
	return out;
}

bool applyAppConfigToCore(AppRuntime& app, struct mCore* core, struct mArguments* cliArgs) {
	if (!core) {
		return false;
	}
	mCoreInitConfig(core, RBGBA_PORT);
	mCoreConfigLoadDefaults(&core->config, &app.baseOpts);
	mCoreConfigSetDefaultIntValue(&core->config, "logToStdout", true);

	if (app.coreConfigInit) {
		copyAppConfigToCoreConfig(&app.coreConfig, &core->config);
	}

	if (cliArgs) {
		mArgumentsApply(cliArgs, nullptr, 0, &core->config);
	}

	// Keep core audio unattenuated; SDL applies user volume/mute without stalling audio sync.
	mCoreConfigSetOverrideIntValue(&core->config, "volume", 0x100);
	mCoreConfigSetOverrideIntValue(&core->config, "mute", 0);

	mCoreLoadForeignConfig(core, &core->config);
	return true;
}

bool applyNetplayConfigSnapshotToCore(const NetplayLaunchParams& npParams, struct mCore* core) {
	if (!core) {
		return false;
	}
	struct mCoreOptions opts;
	initBaseOpts(&opts);

	mCoreInitConfig(core, RBGBA_PORT);
	mCoreConfigLoadDefaults(&core->config, &opts);
	mCoreConfigSetDefaultIntValue(&core->config, "logToStdout", true);

	if (!npParams.configIniSnapshot.empty()) {
		struct VFile* vf = VFileFromConstMemory(npParams.configIniSnapshot.data(), npParams.configIniSnapshot.size());
		if (vf) {
			mCoreConfigLoadVFile(&core->config, vf);
			vf->close(vf);
		}
	}

	// Keep core audio unattenuated; SDL applies user volume/mute without stalling audio sync.
	mCoreConfigSetOverrideIntValue(&core->config, "volume", 0x100);
	mCoreConfigSetOverrideIntValue(&core->config, "mute", 0);

	// Deterministic netplay overrides applied identically to primary, aux, and run-ahead cores.
	mCoreConfigSetOverrideIntValue(&core->config, "useBios", npParams.useBios ? 1 : 0);
	if (!npParams.biosPath.empty()) {
		mCoreConfigSetOverrideValue(&core->config, "bios", npParams.biosPath.c_str());
	}
	mCoreConfigSetOverrideIntValue(&core->config, "rewindEnable", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "runAheadFrames", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "threadedVideo", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "cheatAutosave", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "gba.forceGbp", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "allowOpposingDirections", 0);
	mCoreConfigSetOverrideIntValue(&core->config, "vbaBugCompat", 1);
	mCoreConfigSetOverrideIntValue(&core->config, "frameskip", 0);
	mCoreConfigSetOverrideFloatValue(&core->config, "fpsTarget", 60.0f);
	mCoreConfigSetOverrideValue(&core->config, "idleOptimization", "ignore");

	mCoreLoadForeignConfig(core, &core->config);
	return true;
}

void reloadActiveCoreConfig(AppRuntime& app) {
	syncCoreConfigFromSettings(app);
	applyAudioVolume(app);

	if (app.state == SESSION_RUNNING && app.core && !app.isNetplay) {
		mCoreThreadInterrupt(&app.thread);
		if (app.coreConfigInit) {
			copyAppConfigToCoreConfig(&app.coreConfig, &app.core->config);
		}
		mCoreConfigSetOverrideIntValue(&app.core->config, "volume", 0x100);
		mCoreConfigSetOverrideIntValue(&app.core->config, "mute", 0);
		mCoreLoadForeignConfig(app.core, &app.core->config);
		if (app.thread.impl) {
			mCoreRewindContextDeinit(&app.thread.impl->rewind);
		}
		mCoreThreadRewindParamsChanged(&app.thread);
		unsigned curW = 0, curH = 0;
		app.core->currentVideoSize(app.core, &curW, &curH);
		if (curW != app.gameW || curH != app.gameH) {
			ensureVideoBuffers(app, curW, curH);
		}
		mCoreThreadContinue(&app.thread);
	}
}

} // namespace ui
} // namespace rbgba
