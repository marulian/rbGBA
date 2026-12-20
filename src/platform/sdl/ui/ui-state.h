/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#ifndef RBGBA_UI_STATE_H
#define RBGBA_UI_STATE_H

#include "rbgba-input.h"
#include "main.h"

#include <mgba/core/cheats.h>
#include <mgba/core/config.h>
#include <mgba/core/core.h>
#include <mgba/core/log.h>
#include <mgba/core/netplay.h>
#include <mgba/core/serialize.h>
#include <mgba/core/thread.h>
#include <mgba/feature/commandline.h>
#ifdef M_CORE_GBA
#include <mgba/gba/interface.h>
#endif
#ifdef M_CORE_GB
#include <mgba/gb/interface.h>
#endif
#include <mgba-util/threading.h>

#include <SDL.h>
#if !defined(BUILD_GLES2) && !defined(BUILD_GLES3) && !defined(USE_EPOXY)
#ifdef RBGBA_UI_USE_GLES
#include <GLES2/gl2.h>
#else
#include <SDL_opengl.h>
#endif
#endif

#include <atomic>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#define RBGBA_PORT "sdl"
#define RBGBA_MAX_RECENTS 10

namespace rbgba {
namespace ui {

static const int kMaxAvChannels = 16;
static const float kNativeGbaFps = 16777216.0f / 280896.0f;

enum SessionState {
	SESSION_IDLE = 0,
	SESSION_NETPLAY_CONNECTING = 1,
	SESSION_RUNNING = 2
};

enum FileDialogKind {
	DIALOG_ALL_ROMS = 0,
	DIALOG_GBA_ROMS = 1,
	DIALOG_BIOS = 2,
	DIALOG_SAVESTATE = 3,
	DIALOG_PATCH = 4,
	DIALOG_CHEATS = 5,
	DIALOG_SAVEGAME = 6,
	DIALOG_PNG = 7,
	DIALOG_ANY_FILE = 8,
	DIALOG_SHARKPORT = 9,
	DIALOG_SHADER = 10
};

enum FileDialogMode {
	DIALOG_MODE_OPEN = 0,
	DIALOG_MODE_SAVE = 1,
	DIALOG_MODE_FOLDER = 2
};

struct AppRuntime;
typedef std::function<void(AppRuntime&, const std::string&)> FilePickCallback;

enum FileTargetKind {
	TARGET_NONE = 0,
	TARGET_SP_ROM,
	TARGET_OPEN_AND_PLAY,
	TARGET_BIOS,
	TARGET_NETPLAY_ROM,
	TARGET_NETPLAY_REMOTE_ROM,
	TARGET_NETPLAY_SLOT_ROM
};

enum OskMode {
	OSK_TEXT,
	OSK_NUMBER,
	OSK_CODE
};

struct UiSettings {
	// Single-player
	std::string lastRom;
	std::string lastRomDir;
	std::string biosPath;
	std::string gbBiosPath;
	std::string gbcBiosPath;
	std::string sgbBiosPath;
	bool useBios = true;
	bool skipBios = false;
	std::vector<std::string> recentRoms;
	int runAheadFrames = 0;
	int windowScale = 3;
	bool lockFrameSize = false;
	bool fullscreen = false;
	bool lockAspectRatio = true;
	bool integerScaling = false;
	bool interframeBlending = false;
	bool linearFilter = false;
	std::string shaderPath;
	int frameskip = 0;
	float fpsTarget = 60.0f;
	bool audioSync = true;
	bool videoSync = false;
	bool showHud = true;
	int volume = 100;
	bool muted = false;
	bool fastForwardMute = false;
	bool muteOnFocusLost = false;
	bool muteOnMinimize = false;
	bool pauseOnFocusLost = false;
	bool pauseOnMinimize = false;
	bool suspendScreensaver = true;
	bool allowOpposingDirections = false;
	bool vbaBugCompat = true;
	bool forceGbp = false;
	bool threadedVideo = false;
	std::string idleOptimization = "ignore";
	bool cheatAutoload = true;
	bool cheatAutosave = true;
	bool enableRumble = true;
	int loadStateExtdata = SAVESTATE_SCREENSHOT | SAVESTATE_RTC;
	int saveStateExtdata = SAVESTATE_SCREENSHOT | SAVESTATE_SAVEDATA | SAVESTATE_CHEATS | SAVESTATE_RTC | SAVESTATE_METADATA;
	int audioBuffers = 1024;
	int sampleRate = 44100;
	std::string savegamePath;
	std::string savestatePath;
	std::string screenshotPath;
	std::string patchPath;
	std::string cheatsPath;
#ifdef M_CORE_GB
	std::string gbModel = "DMG";
	std::string sgbModel = "SGB";
	std::string cgbModel = "CGB";
	std::string cgbHybridModel = "CGB";
	std::string cgbSgbModel = "CGB";
	bool sgbBorders = true;
	int gbColors = GB_COLORS_CGB;
	uint32_t gbPal[12];
	bool gbPalCustom = false;
#endif
	bool logToStdout = true;
	bool logToFile = false;
	std::string logFile;
	float fastForwardRatio = -1.0f; // -1.0f = Unbounded, else 2.0f..10.0f
	bool rewindEnable = true;
	int rewindBufferCapacity = 600;
	int rewindBufferInterval = 1;
	int autofireThreshold = 1;
	bool autofireOnlyWhenHeld = false;
	int solarLevel = 0;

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
#ifdef M_CORE_GB
		static const uint32_t kDefaultDmgPal[4] = {0xFFF8F8F8u, 0xFFA8A8A8u, 0xFF505050u, 0xFF000000u};
		for (int i = 0; i < 12; ++i) {
			gbPal[i] = kDefaultDmgPal[i % 4];
		}
#endif
	}
};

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
	std::string configIniSnapshot;
};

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
	FileDialogMode mode = DIALOG_MODE_OPEN;
	FileDialogKind kind = DIALOG_ALL_ROMS;
	std::string popupTitle;
	std::string currentDir;
	std::string selectedPath;
	char saveFilename[256] = {};
	std::string pendingOverwritePath;
	std::string saveError;
	std::string saveErrorFor;
	std::vector<FileBrowserEntry> entries;
	FilePickCallback onPicked;
};
#endif

struct SavestateSlotPreview {
	int status = 0; // 0 = empty, 1 = valid, 2 = corrupted
	GLuint tex = 0;
	int texW = 0;
	int texH = 0;
	std::string timestamp;
};

struct SavestatePickerState {
	bool open = false;
	bool requestPopup = false;
	bool saveMode = false;
	bool pausedByPicker = false;
	SavestateSlotPreview slots[9];
};

struct RomInfoSnapshot {
	std::string platform;
	std::string title;
	std::string code;
	std::string maker;
	int version = 0;
	size_t romSize = 0;
	std::string crc32;
	std::string md5;
	std::string sha1;
	std::string romPath;
	std::string savePath;
	bool patched = false;
};

#ifdef M_CORE_GBA
struct SolarSensorDriver {
	struct GBALuminanceSource d;
	std::atomic<uint8_t> value;
	SolarSensorDriver() : d(), value(0xE9) {}
};
#endif

struct LogEntry {
	int category = 0;
	enum mLogLevel level = mLOG_INFO;
	std::string categoryName;
	std::string message;
};

struct UiLogger {
	struct mLogger d = {};
	struct mLogFilter filter = {};
	bool filterInit = false;
	Mutex lock;
	bool lockInit = false;
	std::deque<LogEntry> entries;
	bool logToStdout = true;
	struct VFile* logFile = nullptr;
	size_t maxEntries = 2000;
};

struct GameOverrideEditorState {
	int platform = 0;
	char gbaId[5] = {};
	int gbaSaveType = -1;
	bool hwAutodetect = true;
	bool hwRtc = false;
	bool hwGyro = false;
	bool hwLight = false;
	bool hwTilt = false;
	bool hwRumble = false;
	bool hwGbPlayer = false;
	int vbaBugCompatMode = 0; // 0 = Default, 1 = On, 2 = Off
	char idleLoopBuf[16] = {};

	uint32_t gbHeaderCrc32 = 0;
	int gbModel = 0xFF;
	int gbMbc = -1;
	uint32_t gbColors[12] = {};
	bool gbColorsCustom = false;
	int gbPresetIdx = 0;
};

struct SensorRtcEditorState {
	int rtcMode = 0; // 0 = System, 1 = Fixed, 2 = FakeEpoch, 3 = Offset
	int year = 2026;
	int month = 1;
	int day = 1;
	int hour = 12;
	int minute = 0;
	int second = 0;
	int offsetSeconds = 0;
};

struct ShaderCatalogEntry {
	std::string id;
	std::string name;
	std::string author;
	std::string description;
	std::string path;
	bool isUserDir = false;
};

struct ShaderPipelineState {
	bool supported = false;
	bool initialized = false;
	int maxTexSize = 2048;
#if defined(BUILD_GLES2) || defined(BUILD_GLES3) || defined(USE_EPOXY)
	struct mGLES2Context gl2 = {};
	struct VideoShader activeShader = {};
	union mGLES2UniformValue preprocessDefaults[4] = {};
	std::vector<std::vector<union mGLES2UniformValue>> passDefaults;
#endif
	std::vector<std::vector<std::string>> passUniformOrder;
	std::string activeShaderPath;
	std::string activeShaderResolvedPath;
	std::string activeShaderKey;
	int srcW = 0;
	int srcH = 0;
	int fboW = 0;
	int fboH = 0;
	bool lastFilter = false;
	bool frameUploaded = false;
	bool needsResize = true;
	bool dirty = true;
	std::string lastError;
	std::vector<ShaderCatalogEntry> catalog;
	bool catalogScanned = false;
	char filterBuf[128] = {};
};

struct AppRuntime {
	SDL_Window* window = nullptr;
	SDL_GLContext glCtx = nullptr;
	GLuint gameTex = 0;
	int texW = 0;
	int texH = 0;

	UiSettings settings;
	struct mCoreConfig coreConfig = {};
	bool coreConfigInit = false;

	SessionState state = SESSION_IDLE;
	bool running = true;
	bool fullscreen = false;
	bool isKmsOrHandheld = false;
	bool showMenuInFullscreen = false;
	bool hideMenuBar = false;
	bool windowFocused = true;
	bool windowMinimized = false;
	bool pausedByFocus = false;

	UiLogger uiLogger;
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
	uint32_t* prevUploadBuffer = nullptr;
	bool hasPrevUploadFrame = false;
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
	std::string activeRomPath;
	std::string activeSavePath;
	bool romPatched = false;
	bool isBiosSession = false;
	bool forceFrameRefresh = false;

	// Save states & visual picker
	int lastStateSlot = 1;
	struct VFile* backupLoadState = nullptr;
	std::vector<uint8_t> backupSaveBytes;
	int backupSaveSlot = 0;
	std::string backupSavePath;
	SavestatePickerState statePicker;

	// ROM info & emulation windows/state
	bool showRomInfoWindow = false;
	RomInfoSnapshot romInfo;
	bool showAutofireWindow = false;
	bool autofireEnabled[GBA_KEY_MAX] = {};
	int autofireCounter[GBA_KEY_MAX] = {};
	uint16_t autofirePulseMask = 0;
	bool fastForwardHeld = false;
	bool fastForwardToggled = false;
	float baseFpsTarget = 60.0f;
	bool rewindingHeld = false;
#ifdef M_CORE_GBA
	SolarSensorDriver solarSensor;
#endif

	// Non-intrusive in-game OSD toast
	std::string osdToast;
	Uint32 osdToastUntilMs = 0;
	bool osdToastIsError = false;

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
	FileDialogMode pendingAndroidMode = DIALOG_MODE_OPEN;
	FilePickCallback pendingAndroidCallback;
#endif

	// Audio / Video layer toggles & placement
	bool videoLayerEnabled[kMaxAvChannels];
	bool audioChannelEnabled[kMaxAvChannels];
	bool showLayerPlacementWindow = false;
	int layerGlobalOffsetX = 0;
	int layerGlobalOffsetY = 0;
	int layerOffsetX[kMaxAvChannels] = {};
	int layerOffsetY[kMaxAvChannels] = {};

	// Milestone C tools, cheats, overrides, sensors, logs, settings & about
	bool showCheatsWindow = false;
	bool showOverridesWindow = false;
	bool showSensorsWindow = false;
	bool showLogWindow = false;
	bool showSettingsWindow = false;
	bool showAboutWindow = false;
	bool showShadersWindow = false;
	ShaderPipelineState shader;

	bool gamesharkButtonHeld = false;
	bool gamesharkWidgetHeld = false;
	int selectedCheatSet = -1;
	int cheatCodeType = 0;
	char cheatSetNameBuf[128] = {};
	char cheatRenameBuf[128] = {};
	char cheatCodeBuf[4096] = {};
	GameOverrideEditorState overrideEditor;
	SensorRtcEditorState sensorEditor;
	bool logAutoScroll = true;
	int logCategoryFilter = -1;
	char logSearchBuf[128] = {};
	bool gbPalResetPending = false;

	AppRuntime() {
		for (int i = 0; i < kMaxAvChannels; ++i) {
			videoLayerEnabled[i] = true;
			audioChannelEnabled[i] = true;
		}
	}
};

// Shared utility helpers (rbgba-ui.cpp / ui-config.cpp)
std::string trimStr(const std::string& s);
std::string basenameOf(const std::string& path);
std::string dirnameOf(const std::string& path);
void syncBuffersFromSettings(AppRuntime& app);
void syncSettingsFromBuffers(AppRuntime& app);
void setWindowFullscreen(AppRuntime& app, bool fs);
void setErrorBanner(AppRuntime& app, const std::string& msg);
void setInfoBanner(AppRuntime& app, const std::string& msg);

// Unified configuration & migration (ui-config.cpp)
void initBaseOpts(struct mCoreOptions* opts);
void initAppConfig(AppRuntime& app);
void deinitAppConfig(AppRuntime& app);
void syncCoreConfigFromSettings(AppRuntime& app);
void saveAppConfig(AppRuntime& app);
void addRecentRom(UiSettings& cfg, const std::string& romPath);
std::string serializeAppConfigSnapshot(const AppRuntime& app);
bool applyAppConfigToCore(AppRuntime& app, struct mCore* core, struct mArguments* cliArgs);
bool applyNetplayConfigSnapshotToCore(const NetplayLaunchParams& npParams, struct mCore* core);
void reloadActiveCoreConfig(AppRuntime& app);

// Emulation & netplay session management (ui-session.cpp)
bool isEffectivelyMuted(const AppRuntime& app);
void applyAudioVolume(AppRuntime& app);
void ensureVideoBuffers(AppRuntime& app, unsigned w, unsigned h);
void uploadGameFrame(AppRuntime& app);
void syncPlayerJoystick(AppRuntime& app);
void applyLiveKeysToSession(AppRuntime& app, uint16_t keys);
void stopSession(AppRuntime& app, bool fromCoreExit);
bool startPreparedSinglePlayerCore(AppRuntime& app, struct mCore* core, const std::string& displayName,
                                   const std::string& romPath, bool isBios, struct mArguments* cliArgs);
bool startSinglePlayer(AppRuntime& app, const std::string& romPath, struct mArguments* cliArgs);
bool startNetplay(AppRuntime& app, const NetplayLaunchParams& params);
void finishNetplayHandshake(AppRuntime& app);
void handleCliAutoLaunch(AppRuntime& app, struct mArguments* args, struct mGraphicsOpts* gfx);

// Save states & visual picker (ui-savestates.cpp)
bool saveStateSlot(AppRuntime& app, int slot);
bool loadStateSlot(AppRuntime& app, int slot);
bool saveStateToFile(AppRuntime& app, const std::string& path);
bool loadStateFromFile(AppRuntime& app, const std::string& path);
bool undoLoadState(AppRuntime& app);
bool undoSaveState(AppRuntime& app);
bool canUndoLoadState(const AppRuntime& app);
bool canUndoSaveState(const AppRuntime& app);
void clearSavestateUndoBuffers(AppRuntime& app);
void openSavestatePicker(AppRuntime& app, bool saveMode);
void closeSavestatePicker(AppRuntime& app);
void destroySavestatePickerTextures(AppRuntime& app);
void renderSavestatePickerModal(AppRuntime& app);

// Emulation, ROM & peripheral controls (ui-emulation.cpp)
void showOsdToast(AppRuntime& app, const std::string& msg, bool isError = false, Uint32 durationMs = 2200);
bool loadAlternateSaveFile(AppRuntime& app, const std::string& path, bool temporary);
bool importSharkportFile(AppRuntime& app, const std::string& path);
bool exportSharkportFile(AppRuntime& app, const std::string& path);
bool loadPatchFile(AppRuntime& app, const std::string& path);
bool startBiosSession(AppRuntime& app, const std::string& biosPathOverride);
bool replaceRomFile(AppRuntime& app, const std::string& path);
void yankGamePak(AppRuntime& app);
void openRomInfoWindow(AppRuntime& app);
void renderRomInfoWindow(AppRuntime& app);
void frameAdvanceSession(AppRuntime& app);
void applyFastForwardState(AppRuntime& app, bool flushAudio);
void setFastForwardHeld(AppRuntime& app, bool held);
void setFastForwardToggled(AppRuntime& app, bool toggled);
void setFastForwardRatio(AppRuntime& app, float ratio);
void setRewindingHeld(AppRuntime& app, bool held);
bool rewindStepBack(AppRuntime& app, int states);
void applyRewindSettings(AppRuntime& app);
uint8_t solarLevelToRawLuminance(int level);
void initSolarSensor(AppRuntime& app);
void attachSolarSensor(AppRuntime& app, struct mCore* core);
void setSolarLevel(AppRuntime& app, int level, bool notify = true);
uint16_t computeAutofireKeys(uint16_t polledKeys, const bool enabled[GBA_KEY_MAX], uint16_t pulseMask, bool onlyWhenHeld);
void tickAutofireFrame(AppRuntime& app);
void clearAllAutofire(AppRuntime& app);
bool hasAnyAutofireEnabled(const AppRuntime& app);
void renderAutofireWindow(AppRuntime& app);

// Audio, video, layers & screenshot controls (ui-av.cpp)
uint32_t blendRgbaPixel(uint32_t cur, uint32_t prev);
void clearVideoLayerPlacementOffsets(AppRuntime& app);
void resetAvChannelStates(AppRuntime& app);
void applyFrameSize(AppRuntime& app, int scale);
void setFrameskip(AppRuntime& app, int skip);
void setFpsTarget(AppRuntime& app, float fps);
void setAudioSync(AppRuntime& app, bool enabled);
void setVideoSync(AppRuntime& app, bool enabled);
bool takeScreenshotAuto(AppRuntime& app);
bool takeScreenshotToFile(AppRuntime& app, const std::string& path);
bool setScreenshotDirectory(AppRuntime& app, const std::string& dirPath);
void setVideoLayerEnabled(AppRuntime& app, size_t layerIdx, bool enabled);
void resetAllVideoLayers(AppRuntime& app);
void setAudioChannelEnabled(AppRuntime& app, size_t chIdx, bool enabled);
void resetAllAudioChannels(AppRuntime& app);
void applyVideoLayerPlacement(AppRuntime& app, int layerIdx);
void resetVideoLayerPlacement(AppRuntime& app);
void renderLayerPlacementWindow(AppRuntime& app);

// File pickers & On-Screen Keyboard (ui-dialogs.cpp)
std::string ensureFileExtension(const std::string& path, FileDialogKind kind);
bool isValidSaveFilename(const std::string& name);
bool fileMatchesDialogKind(const std::string& name, FileDialogKind kind);
void applyPickedFile(AppRuntime& app, FileTargetKind target, int slotIdx, const std::string& picked);
void requestFilePick(AppRuntime& app, FileDialogKind kind, FileTargetKind target, int slotIdx, const std::string& initialDir);
void requestOpenFile(AppRuntime& app, FileDialogKind kind, const std::string& initialDir, const std::string& title, FilePickCallback onPicked);
void requestSaveFile(AppRuntime& app, FileDialogKind kind, const std::string& initialDir, const std::string& defaultName, const std::string& title, FilePickCallback onPicked);
void requestSelectFolder(AppRuntime& app, const std::string& initialDir, const std::string& title, FilePickCallback onPicked);
#ifndef _WIN32
void renderFileBrowserModal(AppRuntime& app);
#endif
#ifdef __ANDROID__
void pollAndroidFilePick(AppRuntime& app);
#endif
bool oskButton(const char* id, char* buf, size_t cap, OskMode mode, size_t maxLen);
void textFieldWithKeys(const char* label, const char* id, char* buf, size_t cap, OskMode mode, size_t maxLen, int inputTextFlags = 0);
void intFieldWithKeys(const char* label, const char* id, int* value, int lo, int hi);

// Main menu bar (ui-menubar.cpp)
void renderMainMenuBar(AppRuntime& app);

// Launcher & netplay lobby (ui-launcher.cpp)
void renderLauncher(AppRuntime& app);
void renderLobbyModal(AppRuntime& app);

// Controls configuration & capture (ui-controls.cpp)
void advanceOrFinishCapture(AppRuntime& app, const rbgba::InputBinding& bound);
void renderControlsWindow(AppRuntime& app);

// In-game viewport, HUD & touch overlay (ui-gameview.cpp)
void renderGameView(AppRuntime& app);

// Tools, cheats, overrides, sensors, logs & about (ui-tools.cpp)
void initUiLogger(AppRuntime& app);
void deinitUiLogger(AppRuntime& app);
void applyLoggerConfig(AppRuntime& app);
void clearUiLogEntries(AppRuntime& app);
bool saveUiLogToFile(AppRuntime& app, const std::string& path);
int addCheatLinesToSet(struct mCheatDevice* device, struct mCheatSet* set, const std::string& text, int codeType, int* outFailed = nullptr);
bool loadCheatsFromFile(AppRuntime& app, const std::string& path);
bool saveCheatsToFile(AppRuntime& app, const std::string& path);
void setGamesharkButton(AppRuntime& app, bool down);
void renderCheatsWindow(AppRuntime& app);
void openGameOverridesWindow(AppRuntime& app);
void renderGameOverridesWindow(AppRuntime& app);
void openSensorsWindow(AppRuntime& app);
void applyRtcOverride(AppRuntime& app);
void renderSensorsWindow(AppRuntime& app);
void renderLogViewerWindow(AppRuntime& app);
void renderAboutWindow(AppRuntime& app);

// Tabbed preferences / settings window (ui-settings.cpp)
void openSettingsWindow(AppRuntime& app);
void renderSettingsWindow(AppRuntime& app);

// GLSL Shader pipeline & uniform editor (ui-shaders.cpp)
void initShaderPipeline(AppRuntime& app);
void deinitShaderPipeline(AppRuntime& app);
bool isShaderPipelineActive(const AppRuntime& app);
bool hasCustomShaderActive(const AppRuntime& app);
void notifyShaderVideoSizeChanged(AppRuntime& app, int w, int h);
void uploadShaderGameFrame(AppRuntime& app, const uint32_t* rgbaPixels, int w, int h);
GLuint renderShaderPipelineFrame(AppRuntime& app, int targetW, int h);
void resetShaderPipelineHistory(AppRuntime& app);
void scanShaderCatalog(AppRuntime& app);
bool loadShaderByPath(AppRuntime& app, const std::string& path, bool applySavedUniforms = true);
void clearCustomShader(AppRuntime& app);
void saveShaderSettings(AppRuntime& app);
void revertShaderSettings(AppRuntime& app);
void restoreShaderDefaults(AppRuntime& app);
std::string getActiveShaderDisplayName(const AppRuntime& app);
void openShadersWindow(AppRuntime& app);
void renderShadersWindow(AppRuntime& app);

} // namespace ui
} // namespace rbgba

#endif
