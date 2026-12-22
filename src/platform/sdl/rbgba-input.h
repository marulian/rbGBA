/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#ifndef RBGBA_INPUT_H
#define RBGBA_INPUT_H

#include <SDL.h>
#include <mgba/internal/gba/input.h>

#include <cstdint>
#include <string>
#include <vector>

struct mSDLEvents;
struct SDL_JoystickCombo;

namespace rbgba {

static const int kInputSlotCount = 2;
static const int kDefaultDeadzone = 16384;
static const int kMinDeadzone = 4915;
static const int kMaxDeadzone = 27852;

extern const GBAKey kDisplayKeyOrder[GBA_KEY_MAX];

enum InputBindKind {
	BIND_NONE = 0,
	BIND_KEY,
	BIND_CONTROLLER_BUTTON,
	BIND_CONTROLLER_AXIS,
	BIND_JOY_BUTTON,
	BIND_JOY_AXIS,
	BIND_JOY_HAT
};

enum InputSourceMode {
	INPUT_SOURCE_BOTH = 0,
	INPUT_SOURCE_CONTROLLER_ONLY = 1,
	INPUT_SOURCE_KEYBOARD_ONLY = 2
};

struct InputBinding {
	InputBindKind kind = BIND_NONE;
	int code = 0;
	int sign = 0;
	int hatDir = 0;
	std::string deviceGuid;

	InputBinding() = default;
	InputBinding(InputBindKind k, int c, int s = 0, int h = 0, const std::string& g = std::string())
		: kind(k), code(c), sign(s), hatDir(h), deviceGuid(g) {}

	bool isBound() const {
		return kind != BIND_NONE;
	}

	bool operator==(const InputBinding& rhs) const {
		return kind == rhs.kind && code == rhs.code && sign == rhs.sign &&
		       hatDir == rhs.hatDir && deviceGuid == rhs.deviceGuid;
	}

	bool operator!=(const InputBinding& rhs) const {
		return !(*this == rhs);
	}
};

struct InputConfig {
	InputBinding bindings[GBA_KEY_MAX][kInputSlotCount];
	bool leftStickAsDpad = true;
	int deadzone = kDefaultDeadzone;
	std::string selectedDeviceGuid;
	int selectedDeviceOrdinal = 0;
	InputSourceMode sourceMode = INPUT_SOURCE_BOTH;
};

struct LiveInputEvaluation {
	uint16_t keyMask;
	bool slotActive[GBA_KEY_MAX][kInputSlotCount];
	bool leftStickActive[4]; // 0=Up, 1=Down, 2=Left, 3=Right
	bool anyKeyboardActive;
	bool anyControllerActive;

	LiveInputEvaluation()
	    : keyMask(0), anyKeyboardActive(false), anyControllerActive(false) {
		for (int k = 0; k < GBA_KEY_MAX; ++k) {
			for (int s = 0; s < kInputSlotCount; ++s) {
				slotActive[k][s] = false;
			}
		}
		for (int i = 0; i < 4; ++i) {
			leftStickActive[i] = false;
		}
	}
};

struct ConnectedDeviceInfo {
	size_t eventIndex = 0;
	SDL_JoystickID instanceId = -1;
	std::string name;
	std::string guid;
	int guidOrdinal = 0;
	bool isGameController = false;
	int numButtons = 0;
	int numAxes = 0;
	int numHats = 0;
};

struct ControllerSnapshot {
	std::string guid;
	int guidOrdinal = 0;
	bool isGameController = false;
	std::vector<bool> controllerButtons;
	std::vector<int16_t> controllerAxes;
	std::vector<bool> joyButtons;
	std::vector<int16_t> joyAxes;
	std::vector<uint8_t> joyHats;
};

struct InputSnapshot {
	bool keyboardFocused = false;
	const Uint8* keyState = nullptr;
	int numKeys = 0;
	uint16_t modState = 0;
	std::vector<ControllerSnapshot> devices;
};

struct AxisBaseline {
	SDL_JoystickID instanceId = -1;
	bool isController = false;
	int axis = 0;
	int16_t baseline = 0;
};

struct InputCaptureState {
	bool active = false;
	GBAKey targetKey = GBA_KEY_UP;
	int targetSlot = 0;
	bool mapAllMode = false;
	int mapAllIndex = 0;
	Uint32 ignoreEventsUntilTick = 0;
	std::vector<AxisBaseline> baselines;
	std::string feedback;
	bool feedbackIsWarning = false;
};

enum CaptureResult {
	CAPTURE_NONE = 0,
	CAPTURE_BOUND,
	CAPTURE_CANCELLED
};

void initDefaultInputConfig(InputConfig& cfg);

const char* gbaKeyDisplayName(GBAKey key);
const char* gbaKeyConfigName(GBAKey key);
bool parseGbaKeyConfigName(const std::string& name, GBAKey& outKey);

std::string serializeBinding(const InputBinding& b);
bool deserializeBinding(const std::string& str, InputBinding& out);
std::string formatBindingLabel(const InputBinding& b, SDL_GameController* activeController = nullptr);

void assignBindingAndClearConflicts(InputConfig& cfg,
                                    GBAKey targetKey,
                                    int targetSlot,
                                    const InputBinding& binding,
                                    GBAKey* outClearedKey = nullptr,
                                    int* outClearedSlot = nullptr);

bool isKeyBoundToGba(const InputConfig& cfg, SDL_Keycode sym);

std::string getJoystickGuidString(SDL_Joystick* joystick);
std::vector<ConnectedDeviceInfo> listConnectedDevices(const struct mSDLEvents* events);
struct SDL_JoystickCombo* findSelectedJoystickCombo(const InputConfig& cfg, const struct mSDLEvents* events);
SDL_GameController* findSelectedController(const InputConfig& cfg, const struct mSDLEvents* events);

void captureLiveInputSnapshot(const struct mSDLEvents* events,
                              bool windowHasKeyboardFocus,
                              InputSnapshot& outSnap,
                              std::vector<ConnectedDeviceInfo>& outDevices);
LiveInputEvaluation evaluateGbaInputs(const InputConfig& cfg, const InputSnapshot& snap);
LiveInputEvaluation pollLiveGbaInputs(const InputConfig& cfg, const struct mSDLEvents* events, bool windowHasKeyboardFocus);
uint16_t evaluateGbaKeyMask(const InputConfig& cfg, const InputSnapshot& snap);
uint16_t pollLiveGbaKeyMask(const InputConfig& cfg, const struct mSDLEvents* events, bool windowHasKeyboardFocus);
std::string describeActiveRawInputs(const InputConfig& cfg, const InputSnapshot& snap, const std::vector<ConnectedDeviceInfo>& devices);
std::string pollActiveRawInputsSummary(const InputConfig& cfg, const struct mSDLEvents* events, bool windowHasKeyboardFocus);

void beginCapture(InputCaptureState& cap,
                  const struct mSDLEvents* events,
                  GBAKey targetKey,
                  int targetSlot,
                  bool mapAllMode,
                  int mapAllIndex,
                  Uint32 nowTicks);
void refreshCaptureBaselines(InputCaptureState& cap, const struct mSDLEvents* events);
void cancelCapture(InputCaptureState& cap);
CaptureResult processCaptureEvent(InputCaptureState& cap,
                                    const InputConfig& cfg,
                                    const struct mSDLEvents* events,
                                    const SDL_Event& ev,
                                    Uint32 nowTicks,
                                    InputBinding& outBinding);

} // namespace rbgba

#endif
