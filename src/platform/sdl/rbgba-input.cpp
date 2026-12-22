/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#include "rbgba-input.h"
#include "sdl-events.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace rbgba {

const GBAKey kDisplayKeyOrder[GBA_KEY_MAX] = {
	GBA_KEY_UP,
	GBA_KEY_DOWN,
	GBA_KEY_LEFT,
	GBA_KEY_RIGHT,
	GBA_KEY_A,
	GBA_KEY_B,
	GBA_KEY_L,
	GBA_KEY_R,
	GBA_KEY_START,
	GBA_KEY_SELECT
};

namespace {

static bool isModifierKeycode(SDL_Keycode sym) {
	return sym == SDLK_LALT || sym == SDLK_RALT ||
	       sym == SDLK_LCTRL || sym == SDLK_RCTRL ||
	       sym == SDLK_LSHIFT || sym == SDLK_RSHIFT ||
	       sym == SDLK_LGUI || sym == SDLK_RGUI;
}

static bool isAnyKeyInListBound(const InputConfig& cfg, SDL_Keycode a, SDL_Keycode b) {
	return isKeyBoundToGba(cfg, a) || isKeyBoundToGba(cfg, b);
}

static bool shouldSuppressNonModifierKeys(const InputConfig& cfg, uint16_t modState) {
	const bool suppressForAlt = ((modState & KMOD_ALT) != 0) && !isAnyKeyInListBound(cfg, SDLK_LALT, SDLK_RALT);
	const bool suppressForCtrl = ((modState & KMOD_CTRL) != 0) && !isAnyKeyInListBound(cfg, SDLK_LCTRL, SDLK_RCTRL);
	const bool suppressForGui = ((modState & KMOD_GUI) != 0) && !isAnyKeyInListBound(cfg, SDLK_LGUI, SDLK_RGUI);
	return suppressForAlt || suppressForCtrl || suppressForGui;
}

static int clampDeadzone(int dz) {
	return std::max(kMinDeadzone, std::min(kMaxDeadzone, dz));
}

static std::string sanitizeKeyLabel(SDL_Keycode sym) {
	const char* name = SDL_GetKeyName(sym);
	if (name && name[0] != '\0') {
		bool asciiOnly = true;
		for (const char* p = name; *p; ++p) {
			unsigned char ch = (unsigned char) *p;
			if (ch < 0x20 || ch > 0x7E) {
				asciiOnly = false;
				break;
			}
		}
		if (asciiOnly) {
			return name;
		}
	}
	char buf[32];
	std::snprintf(buf, sizeof(buf), "Key #%d", (int) sym);
	return buf;
}

static std::string sanitizeAsciiText(const std::string& raw, const char* fallback) {
	std::string out;
	out.reserve(raw.size());
	for (size_t i = 0; i < raw.size(); ++i) {
		unsigned char ch = (unsigned char) raw[i];
		if (ch >= 0x20 && ch <= 0x7E) {
			out.push_back((char) ch);
		}
	}
	return out.empty() ? std::string(fallback) : out;
}

static bool parseIntStrict(const std::string& s, int& out) {
	if (s.empty()) {
		return false;
	}
	char* end = nullptr;
	long val = std::strtol(s.c_str(), &end, 10);
	if (!end || *end != '\0') {
		return false;
	}
	out = (int) val;
	return true;
}

static std::vector<std::string> splitColon(const std::string& s, size_t maxParts) {
	std::vector<std::string> parts;
	size_t start = 0;
	while (parts.size() + 1 < maxParts) {
		size_t pos = s.find(':', start);
		if (pos == std::string::npos) {
			break;
		}
		parts.push_back(s.substr(start, pos - start));
		start = pos + 1;
	}
	parts.push_back(s.substr(start));
	return parts;
}

enum ControllerFamily {
	CTRL_FAMILY_DEFAULT = 0,
	CTRL_FAMILY_PLAYSTATION,
	CTRL_FAMILY_NINTENDO
};

static ControllerFamily getControllerFamily(SDL_GameController* controller) {
#if SDL_VERSION_ATLEAST(2, 0, 12)
	SDL_GameControllerType type = controller ? SDL_GameControllerGetType(controller) : SDL_CONTROLLER_TYPE_UNKNOWN;
	if (type == SDL_CONTROLLER_TYPE_PS3 || type == SDL_CONTROLLER_TYPE_PS4
#if SDL_VERSION_ATLEAST(2, 0, 14)
	    || type == SDL_CONTROLLER_TYPE_PS5
#endif
	) {
		return CTRL_FAMILY_PLAYSTATION;
	}
	if (type == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO) {
		return CTRL_FAMILY_NINTENDO;
	}
#else
	(void) controller;
#endif
	return CTRL_FAMILY_DEFAULT;
}

static const char* formatControllerButtonAscii(SDL_GameController* controller, SDL_GameControllerButton btn) {
	const ControllerFamily family = getControllerFamily(controller);
	const bool isPS = (family == CTRL_FAMILY_PLAYSTATION);
	const bool isNintendo = (family == CTRL_FAMILY_NINTENDO);

	switch (btn) {
	case SDL_CONTROLLER_BUTTON_A:
		return isPS ? "Pad: Cross" : "Pad: A";
	case SDL_CONTROLLER_BUTTON_B:
		return isPS ? "Pad: Circle" : "Pad: B";
	case SDL_CONTROLLER_BUTTON_X:
		return isPS ? "Pad: Square" : "Pad: X";
	case SDL_CONTROLLER_BUTTON_Y:
		return isPS ? "Pad: Triangle" : "Pad: Y";
	case SDL_CONTROLLER_BUTTON_BACK:
		if (isPS) return "Pad: Share";
		if (isNintendo) return "Pad: -";
		return "Pad: Back";
	case SDL_CONTROLLER_BUTTON_GUIDE:
		if (isPS) return "Pad: PS";
		if (isNintendo) return "Pad: Home";
		return "Pad: Guide";
	case SDL_CONTROLLER_BUTTON_START:
		if (isPS) return "Pad: Options";
		if (isNintendo) return "Pad: +";
		return "Pad: Start";
	case SDL_CONTROLLER_BUTTON_LEFTSTICK:
		return isPS ? "Pad: L3" : "Pad: LS";
	case SDL_CONTROLLER_BUTTON_RIGHTSTICK:
		return isPS ? "Pad: R3" : "Pad: RS";
	case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
		if (isPS) return "Pad: L1";
		if (isNintendo) return "Pad: L";
		return "Pad: LB";
	case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
		if (isPS) return "Pad: R1";
		if (isNintendo) return "Pad: R";
		return "Pad: RB";
	case SDL_CONTROLLER_BUTTON_DPAD_UP:
		return "Pad: D-Up";
	case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
		return "Pad: D-Down";
	case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
		return "Pad: D-Left";
	case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
		return "Pad: D-Right";
#if SDL_VERSION_ATLEAST(2, 0, 14)
	case SDL_CONTROLLER_BUTTON_MISC1:
		return "Pad: Misc";
	case SDL_CONTROLLER_BUTTON_PADDLE1:
		return "Pad: P1";
	case SDL_CONTROLLER_BUTTON_PADDLE2:
		return "Pad: P2";
	case SDL_CONTROLLER_BUTTON_PADDLE3:
		return "Pad: P3";
	case SDL_CONTROLLER_BUTTON_PADDLE4:
		return "Pad: P4";
	case SDL_CONTROLLER_BUTTON_TOUCHPAD:
		return "Pad: Touch";
#endif
	default:
		return nullptr;
	}
}

static const char* formatControllerAxisAscii(SDL_GameController* controller, SDL_GameControllerAxis axis, int sign) {
	const ControllerFamily family = getControllerFamily(controller);
	const bool isPS = (family == CTRL_FAMILY_PLAYSTATION);
	const bool isNintendo = (family == CTRL_FAMILY_NINTENDO);

	switch (axis) {
	case SDL_CONTROLLER_AXIS_LEFTX:
		return (sign < 0) ? "Pad: L-Stick Left" : "Pad: L-Stick Right";
	case SDL_CONTROLLER_AXIS_LEFTY:
		return (sign < 0) ? "Pad: L-Stick Up" : "Pad: L-Stick Down";
	case SDL_CONTROLLER_AXIS_RIGHTX:
		return (sign < 0) ? "Pad: R-Stick Left" : "Pad: R-Stick Right";
	case SDL_CONTROLLER_AXIS_RIGHTY:
		return (sign < 0) ? "Pad: R-Stick Up" : "Pad: R-Stick Down";
	case SDL_CONTROLLER_AXIS_TRIGGERLEFT:
		if (isPS) return "Pad: L2";
		if (isNintendo) return "Pad: ZL";
		return "Pad: LT";
	case SDL_CONTROLLER_AXIS_TRIGGERRIGHT:
		if (isPS) return "Pad: R2";
		if (isNintendo) return "Pad: ZR";
		return "Pad: RT";
	default:
		return nullptr;
	}
}

static void formatJoystickGuidBuf(SDL_Joystick* joystick, char* outBuf, size_t outSize) {
	if (!outBuf || outSize == 0) {
		return;
	}
	outBuf[0] = '\0';
	if (!joystick) {
		return;
	}
#if SDL_VERSION_ATLEAST(2, 24, 0)
	SDL_GUIDToString(SDL_JoystickGetGUID(joystick), outBuf, (int) outSize);
#else
	SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(joystick), outBuf, (int) outSize);
#endif
}

static bool matchesSelectedDevice(const InputConfig& cfg, const char* guid, int ordinal) {
	if (cfg.selectedDeviceGuid.empty()) {
		return true;
	}
	return cfg.selectedDeviceGuid == guid && cfg.selectedDeviceOrdinal == ordinal;
}

static bool deviceMatchesSelection(const InputConfig& cfg, const ConnectedDeviceInfo& dev) {
	return matchesSelectedDevice(cfg, dev.guid.c_str(), dev.guidOrdinal);
}

static const ConnectedDeviceInfo* findDeviceByInstanceId(const std::vector<ConnectedDeviceInfo>& devices, SDL_JoystickID id) {
	for (size_t i = 0; i < devices.size(); ++i) {
		if (devices[i].instanceId == id) {
			return &devices[i];
		}
	}
	return nullptr;
}

static void recordBaseline(std::vector<AxisBaseline>& baselines, SDL_JoystickID instanceId, bool isController, int axis, int16_t val) {
	for (size_t i = 0; i < baselines.size(); ++i) {
		if (baselines[i].instanceId == instanceId && baselines[i].isController == isController && baselines[i].axis == axis) {
			return;
		}
	}
	AxisBaseline b;
	b.instanceId = instanceId;
	b.isController = isController;
	b.axis = axis;
	b.baseline = val;
	baselines.push_back(b);
}

static AxisBaseline* findBaseline(std::vector<AxisBaseline>& baselines, SDL_JoystickID instanceId, bool isController, int axis) {
	for (size_t i = 0; i < baselines.size(); ++i) {
		if (baselines[i].instanceId == instanceId && baselines[i].isController == isController && baselines[i].axis == axis) {
			return &baselines[i];
		}
	}
	return nullptr;
}

static bool matchesCaptureDevice(const InputConfig& cfg,
                                 const std::vector<ConnectedDeviceInfo>& devices,
                                 SDL_JoystickID which,
                                 const ConnectedDeviceInfo** outDev) {
	const ConnectedDeviceInfo* dev = findDeviceByInstanceId(devices, which);
	if (outDev) {
		*outDev = dev;
	}
	if (!cfg.selectedDeviceGuid.empty() && (!dev || !deviceMatchesSelection(cfg, *dev))) {
		return false;
	}
	return true;
}

static bool checkAxisCaptureThreshold(InputCaptureState& cap,
                                      SDL_JoystickID which,
                                      bool isController,
                                      int axis,
                                      int16_t value,
                                      int deadzone) {
	AxisBaseline* base = findBaseline(cap.baselines, which, isController, axis);
	if (!base) {
		recordBaseline(cap.baselines, which, isController, axis, value);
		return false;
	}
	if (std::abs((int) value) < deadzone / 2) {
		base->baseline = value;
	}
	int delta = std::abs((int) value - (int) base->baseline);
	return delta >= 12000;
}

} // namespace

void initDefaultInputConfig(InputConfig& cfg) {
	for (int k = 0; k < GBA_KEY_MAX; ++k) {
		for (int s = 0; s < kInputSlotCount; ++s) {
			cfg.bindings[k][s] = InputBinding();
		}
	}

	// Slot 0: Keyboard defaults (matches original mSDLInitBindingsGBA)
	cfg.bindings[GBA_KEY_A][0]      = InputBinding{BIND_KEY, SDLK_x, 0, 0, ""};
	cfg.bindings[GBA_KEY_B][0]      = InputBinding{BIND_KEY, SDLK_z, 0, 0, ""};
	cfg.bindings[GBA_KEY_L][0]      = InputBinding{BIND_KEY, SDLK_a, 0, 0, ""};
	cfg.bindings[GBA_KEY_R][0]      = InputBinding{BIND_KEY, SDLK_s, 0, 0, ""};
	cfg.bindings[GBA_KEY_START][0]  = InputBinding{BIND_KEY, SDLK_RETURN, 0, 0, ""};
	cfg.bindings[GBA_KEY_SELECT][0] = InputBinding{BIND_KEY, SDLK_BACKSPACE, 0, 0, ""};
	cfg.bindings[GBA_KEY_UP][0]     = InputBinding{BIND_KEY, SDLK_UP, 0, 0, ""};
	cfg.bindings[GBA_KEY_DOWN][0]   = InputBinding{BIND_KEY, SDLK_DOWN, 0, 0, ""};
	cfg.bindings[GBA_KEY_LEFT][0]   = InputBinding{BIND_KEY, SDLK_LEFT, 0, 0, ""};
	cfg.bindings[GBA_KEY_RIGHT][0]  = InputBinding{BIND_KEY, SDLK_RIGHT, 0, 0, ""};

	// Slot 1: GameController defaults (matches original mSDLInitBindingsGBA)
	cfg.bindings[GBA_KEY_A][1]      = InputBinding{BIND_CONTROLLER_BUTTON, SDL_CONTROLLER_BUTTON_A, 0, 0, ""};
	cfg.bindings[GBA_KEY_B][1]      = InputBinding{BIND_CONTROLLER_BUTTON, SDL_CONTROLLER_BUTTON_B, 0, 0, ""};
	cfg.bindings[GBA_KEY_L][1]      = InputBinding{BIND_CONTROLLER_BUTTON, SDL_CONTROLLER_BUTTON_LEFTSHOULDER, 0, 0, ""};
	cfg.bindings[GBA_KEY_R][1]      = InputBinding{BIND_CONTROLLER_BUTTON, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, 0, 0, ""};
	cfg.bindings[GBA_KEY_START][1]  = InputBinding{BIND_CONTROLLER_BUTTON, SDL_CONTROLLER_BUTTON_START, 0, 0, ""};
	cfg.bindings[GBA_KEY_SELECT][1] = InputBinding{BIND_CONTROLLER_BUTTON, SDL_CONTROLLER_BUTTON_BACK, 0, 0, ""};
	cfg.bindings[GBA_KEY_UP][1]     = InputBinding{BIND_CONTROLLER_BUTTON, SDL_CONTROLLER_BUTTON_DPAD_UP, 0, 0, ""};
	cfg.bindings[GBA_KEY_DOWN][1]   = InputBinding{BIND_CONTROLLER_BUTTON, SDL_CONTROLLER_BUTTON_DPAD_DOWN, 0, 0, ""};
	cfg.bindings[GBA_KEY_LEFT][1]   = InputBinding{BIND_CONTROLLER_BUTTON, SDL_CONTROLLER_BUTTON_DPAD_LEFT, 0, 0, ""};
	cfg.bindings[GBA_KEY_RIGHT][1]  = InputBinding{BIND_CONTROLLER_BUTTON, SDL_CONTROLLER_BUTTON_DPAD_RIGHT, 0, 0, ""};

	cfg.leftStickAsDpad = true;
	cfg.deadzone = kDefaultDeadzone;
	cfg.selectedDeviceGuid.clear();
	cfg.selectedDeviceOrdinal = 0;
	cfg.sourceMode = INPUT_SOURCE_BOTH;
}

const char* gbaKeyDisplayName(GBAKey key) {
	switch (key) {
	case GBA_KEY_A:      return "A";
	case GBA_KEY_B:      return "B";
	case GBA_KEY_SELECT: return "Select";
	case GBA_KEY_START:  return "Start";
	case GBA_KEY_RIGHT:  return "D-Pad Right";
	case GBA_KEY_LEFT:   return "D-Pad Left";
	case GBA_KEY_UP:     return "D-Pad Up";
	case GBA_KEY_DOWN:   return "D-Pad Down";
	case GBA_KEY_R:      return "R (Shoulder)";
	case GBA_KEY_L:      return "L (Shoulder)";
	default:             return "Unknown";
	}
}

const char* gbaKeyConfigName(GBAKey key) {
	switch (key) {
	case GBA_KEY_A:      return "A";
	case GBA_KEY_B:      return "B";
	case GBA_KEY_SELECT: return "Select";
	case GBA_KEY_START:  return "Start";
	case GBA_KEY_RIGHT:  return "Right";
	case GBA_KEY_LEFT:   return "Left";
	case GBA_KEY_UP:     return "Up";
	case GBA_KEY_DOWN:   return "Down";
	case GBA_KEY_R:      return "R";
	case GBA_KEY_L:      return "L";
	default:             return "";
	}
}

bool parseGbaKeyConfigName(const std::string& name, GBAKey& outKey) {
	for (int k = 0; k < GBA_KEY_MAX; ++k) {
		GBAKey gk = (GBAKey) k;
		if (name == gbaKeyConfigName(gk)) {
			outKey = gk;
			return true;
		}
	}
	return false;
}

std::string serializeBinding(const InputBinding& b) {
	char buf[128];
	switch (b.kind) {
	case BIND_NONE:
		return "none";
	case BIND_KEY:
		std::snprintf(buf, sizeof(buf), "key:%d", b.code);
		return buf;
	case BIND_CONTROLLER_BUTTON:
		std::snprintf(buf, sizeof(buf), "cbtn:%d", b.code);
		return buf;
	case BIND_CONTROLLER_AXIS:
		std::snprintf(buf, sizeof(buf), "caxis:%d:%c", b.code, b.sign < 0 ? '-' : '+');
		return buf;
	case BIND_JOY_BUTTON:
		if (b.deviceGuid.empty()) {
			std::snprintf(buf, sizeof(buf), "jbtn:%d", b.code);
			return buf;
		}
		std::snprintf(buf, sizeof(buf), "jbtn:%d:", b.code);
		return std::string(buf) + b.deviceGuid;
	case BIND_JOY_AXIS:
		std::snprintf(buf, sizeof(buf), "jaxis:%d:%c", b.code, b.sign < 0 ? '-' : '+');
		if (b.deviceGuid.empty()) {
			return buf;
		}
		return std::string(buf) + ":" + b.deviceGuid;
	case BIND_JOY_HAT:
		std::snprintf(buf, sizeof(buf), "jhat:%d:%d", b.code, b.hatDir);
		if (b.deviceGuid.empty()) {
			return buf;
		}
		return std::string(buf) + ":" + b.deviceGuid;
	}
	return "none";
}

bool deserializeBinding(const std::string& str, InputBinding& out) {
	if (str.empty() || str == "none") {
		out = InputBinding();
		return true;
	}
	std::vector<std::string> parts = splitColon(str, 4);
	if (parts.empty()) {
		return false;
	}

	const std::string& tag = parts[0];
	if (tag == "key" && parts.size() == 2) {
		int code = 0;
		if (!parseIntStrict(parts[1], code)) {
			return false;
		}
		out = InputBinding();
		out.kind = BIND_KEY;
		out.code = code;
		return true;
	}
	if (tag == "cbtn" && parts.size() == 2) {
		int btn = 0;
		if (!parseIntStrict(parts[1], btn) || btn < 0 || btn >= SDL_CONTROLLER_BUTTON_MAX) {
			return false;
		}
		out = InputBinding();
		out.kind = BIND_CONTROLLER_BUTTON;
		out.code = btn;
		return true;
	}
	if (tag == "caxis" && parts.size() == 3) {
		int axis = 0;
		if (!parseIntStrict(parts[1], axis) || axis < 0 || axis >= SDL_CONTROLLER_AXIS_MAX) {
			return false;
		}
		if (parts[2] != "+" && parts[2] != "-") {
			return false;
		}
		out = InputBinding();
		out.kind = BIND_CONTROLLER_AXIS;
		out.code = axis;
		out.sign = (parts[2] == "-") ? -1 : 1;
		return true;
	}
	if (tag == "jbtn" && (parts.size() == 2 || parts.size() == 3)) {
		int btn = 0;
		if (!parseIntStrict(parts[1], btn) || btn < 0) {
			return false;
		}
		out = InputBinding();
		out.kind = BIND_JOY_BUTTON;
		out.code = btn;
		if (parts.size() == 3) {
			out.deviceGuid = parts[2];
		}
		return true;
	}
	if (tag == "jaxis" && (parts.size() == 3 || parts.size() == 4)) {
		int axis = 0;
		if (!parseIntStrict(parts[1], axis) || axis < 0) {
			return false;
		}
		if (parts[2] != "+" && parts[2] != "-") {
			return false;
		}
		out = InputBinding();
		out.kind = BIND_JOY_AXIS;
		out.code = axis;
		out.sign = (parts[2] == "-") ? -1 : 1;
		if (parts.size() == 4) {
			out.deviceGuid = parts[3];
		}
		return true;
	}
	if (tag == "jhat" && (parts.size() == 3 || parts.size() == 4)) {
		int hat = 0;
		int dir = 0;
		if (!parseIntStrict(parts[1], hat) || hat < 0 || !parseIntStrict(parts[2], dir)) {
			return false;
		}
		if (dir != SDL_HAT_UP && dir != SDL_HAT_RIGHT && dir != SDL_HAT_DOWN && dir != SDL_HAT_LEFT) {
			return false;
		}
		out = InputBinding();
		out.kind = BIND_JOY_HAT;
		out.code = hat;
		out.hatDir = dir;
		if (parts.size() == 4) {
			out.deviceGuid = parts[3];
		}
		return true;
	}
	return false;
}

std::string formatBindingLabel(const InputBinding& b, SDL_GameController* activeController) {
	char buf[64];
	switch (b.kind) {
	case BIND_NONE:
		return "Unbound";
	case BIND_KEY:
		return sanitizeKeyLabel((SDL_Keycode) b.code);
	case BIND_CONTROLLER_BUTTON: {
		const char* lbl = formatControllerButtonAscii(activeController, (SDL_GameControllerButton) b.code);
		if (lbl) {
			return lbl;
		}
		std::snprintf(buf, sizeof(buf), "Pad: Btn %d", b.code + 1);
		return buf;
	}
	case BIND_CONTROLLER_AXIS: {
		const char* lbl = formatControllerAxisAscii(activeController, (SDL_GameControllerAxis) b.code, b.sign);
		if (lbl) {
			return lbl;
		}
		std::snprintf(buf, sizeof(buf), "Pad: Axis %d %c", b.code, b.sign < 0 ? '-' : '+');
		return buf;
	}
	case BIND_JOY_BUTTON:
		std::snprintf(buf, sizeof(buf), "Joy: Btn %d", b.code + 1);
		return buf;
	case BIND_JOY_AXIS:
		std::snprintf(buf, sizeof(buf), "Joy: Axis %d %c", b.code, b.sign < 0 ? '-' : '+');
		return buf;
	case BIND_JOY_HAT: {
		const char* dirName = "?";
		if (b.hatDir == SDL_HAT_UP) dirName = "Up";
		else if (b.hatDir == SDL_HAT_RIGHT) dirName = "Right";
		else if (b.hatDir == SDL_HAT_DOWN) dirName = "Down";
		else if (b.hatDir == SDL_HAT_LEFT) dirName = "Left";
		std::snprintf(buf, sizeof(buf), "Joy: Hat %d %s", b.code, dirName);
		return buf;
	}
	}
	return "Unbound";
}

void assignBindingAndClearConflicts(InputConfig& cfg,
                                    GBAKey targetKey,
                                    int targetSlot,
                                    const InputBinding& binding,
                                    GBAKey* outClearedKey,
                                    int* outClearedSlot) {
	if (outClearedKey) {
		*outClearedKey = GBA_KEY_NONE;
	}
	if (outClearedSlot) {
		*outClearedSlot = -1;
	}
	if (targetKey < 0 || targetKey >= GBA_KEY_MAX || targetSlot < 0 || targetSlot >= kInputSlotCount) {
		return;
	}

	if (binding.isBound()) {
		for (int k = 0; k < GBA_KEY_MAX; ++k) {
			for (int s = 0; s < kInputSlotCount; ++s) {
				if (k == (int) targetKey && s == targetSlot) {
					continue;
				}
				if (cfg.bindings[k][s] == binding) {
					cfg.bindings[k][s] = InputBinding();
					if (outClearedKey && *outClearedKey == GBA_KEY_NONE) {
						*outClearedKey = (GBAKey) k;
						if (outClearedSlot) {
							*outClearedSlot = s;
						}
					}
				}
			}
		}
	}

	cfg.bindings[targetKey][targetSlot] = binding;
}

bool isKeyBoundToGba(const InputConfig& cfg, SDL_Keycode sym) {
	for (int k = 0; k < GBA_KEY_MAX; ++k) {
		for (int s = 0; s < kInputSlotCount; ++s) {
			const InputBinding& b = cfg.bindings[k][s];
			if (b.kind == BIND_KEY && b.code == (int) sym) {
				return true;
			}
		}
	}
	return false;
}

std::string getJoystickGuidString(SDL_Joystick* joystick) {
	char guidBuf[64];
	formatJoystickGuidBuf(joystick, guidBuf, sizeof(guidBuf));
	return guidBuf;
}

std::vector<ConnectedDeviceInfo> listConnectedDevices(const struct mSDLEvents* events) {
	std::vector<ConnectedDeviceInfo> result;
	if (!events) {
		return result;
	}
	size_t count = SDL_JoystickListSize(&events->joysticks);
	for (size_t i = 0; i < count; ++i) {
		const struct SDL_JoystickCombo* combo = SDL_JoystickListGetConstPointer(&events->joysticks, i);
		if (!combo || !combo->joystick) {
			continue;
		}
		ConnectedDeviceInfo info;
		info.eventIndex = i;
		info.instanceId = combo->id;
		info.guid = getJoystickGuidString(combo->joystick);
		info.isGameController = (combo->controller != nullptr);
		const char* rawName = combo->controller ? SDL_GameControllerName(combo->controller) : SDL_JoystickName(combo->joystick);
		info.name = (rawName && rawName[0] != '\0') ? rawName : "Unknown Controller";
		info.numButtons = SDL_JoystickNumButtons(combo->joystick);
		info.numAxes = SDL_JoystickNumAxes(combo->joystick);
		info.numHats = SDL_JoystickNumHats(combo->joystick);

		int ordinal = 0;
		for (size_t prev = 0; prev < result.size(); ++prev) {
			if (result[prev].guid == info.guid) {
				++ordinal;
			}
		}
		info.guidOrdinal = ordinal;
		result.push_back(info);
	}
	return result;
}

struct SDL_JoystickCombo* findSelectedJoystickCombo(const InputConfig& cfg, const struct mSDLEvents* events) {
	if (!events) {
		return nullptr;
	}
	std::vector<ConnectedDeviceInfo> devices = listConnectedDevices(events);
	if (devices.empty()) {
		return nullptr;
	}
	if (!cfg.selectedDeviceGuid.empty()) {
		for (size_t i = 0; i < devices.size(); ++i) {
			if (deviceMatchesSelection(cfg, devices[i])) {
				return SDL_JoystickListGetPointer((struct SDL_JoystickList*) &events->joysticks, devices[i].eventIndex);
			}
		}
		return nullptr;
	}
	return SDL_JoystickListGetPointer((struct SDL_JoystickList*) &events->joysticks, devices[0].eventIndex);
}

SDL_GameController* findSelectedController(const InputConfig& cfg, const struct mSDLEvents* events) {
	struct SDL_JoystickCombo* combo = findSelectedJoystickCombo(cfg, events);
	if (combo && combo->controller) {
		return combo->controller;
	}
	if (!events || !cfg.selectedDeviceGuid.empty()) {
		return nullptr;
	}
	size_t count = SDL_JoystickListSize(&events->joysticks);
	for (size_t i = 0; i < count; ++i) {
		const struct SDL_JoystickCombo* c = SDL_JoystickListGetConstPointer(&events->joysticks, i);
		if (c && c->controller) {
			return c->controller;
		}
	}
	return nullptr;
}

LiveInputEvaluation evaluateGbaInputs(const InputConfig& cfg, const InputSnapshot& snap) {
	LiveInputEvaluation eval;
	uint16_t mask = 0;
	const int deadzone = clampDeadzone(cfg.deadzone);

	if (snap.keyboardFocused && snap.keyState) {
		for (int sc = 0; sc < snap.numKeys; ++sc) {
			if (snap.keyState[sc] != 0) {
				eval.anyKeyboardActive = true;
				break;
			}
		}
	}
	for (size_t d = 0; d < snap.devices.size() && !eval.anyControllerActive; ++d) {
		const ControllerSnapshot& dev = snap.devices[d];
		if (dev.isGameController) {
			for (size_t b = 0; b < dev.controllerButtons.size(); ++b) {
				if (dev.controllerButtons[b]) {
					eval.anyControllerActive = true;
					break;
				}
			}
			for (size_t a = 0; a < dev.controllerAxes.size() && !eval.anyControllerActive; ++a) {
				if (std::abs((int) dev.controllerAxes[a]) > deadzone) {
					eval.anyControllerActive = true;
				}
			}
		} else {
			for (size_t b = 0; b < dev.joyButtons.size(); ++b) {
				if (dev.joyButtons[b]) {
					eval.anyControllerActive = true;
					break;
				}
			}
			for (size_t a = 0; a < dev.joyAxes.size() && !eval.anyControllerActive; ++a) {
				if (std::abs((int) dev.joyAxes[a]) > deadzone) {
					eval.anyControllerActive = true;
				}
			}
			for (size_t h = 0; h < dev.joyHats.size() && !eval.anyControllerActive; ++h) {
				if (dev.joyHats[h] != SDL_HAT_CENTERED) {
					eval.anyControllerActive = true;
				}
			}
		}
	}

	const bool allowKeyboard = (cfg.sourceMode != INPUT_SOURCE_CONTROLLER_ONLY);
	const bool allowController = (cfg.sourceMode != INPUT_SOURCE_KEYBOARD_ONLY);

	const bool suppressNonModifierKeys = shouldSuppressNonModifierKeys(cfg, snap.modState);

	for (int k = 0; k < GBA_KEY_MAX; ++k) {
		for (int s = 0; s < kInputSlotCount; ++s) {
			const InputBinding& b = cfg.bindings[k][s];
			if (!b.isBound()) {
				continue;
			}

			if (b.kind == BIND_KEY) {
				if (allowKeyboard && snap.keyboardFocused && snap.keyState) {
					if (suppressNonModifierKeys && !isModifierKeycode((SDL_Keycode) b.code)) {
						continue;
					}
					SDL_Scancode sc = SDL_GetScancodeFromKey((SDL_Keycode) b.code);
					if (sc > SDL_SCANCODE_UNKNOWN && (int) sc < snap.numKeys && snap.keyState[sc] != 0) {
						mask |= (uint16_t) (1u << k);
						eval.slotActive[k][s] = true;
					}
				}
				continue;
			}

			if (!allowController) {
				continue;
			}

			for (size_t d = 0; d < snap.devices.size(); ++d) {
				const ControllerSnapshot& dev = snap.devices[d];
				if (!matchesSelectedDevice(cfg, dev.guid.c_str(), dev.guidOrdinal)) {
					continue;
				}

				bool triggered = false;
				if (b.kind == BIND_CONTROLLER_BUTTON && dev.isGameController) {
					if (b.code >= 0 && (size_t) b.code < dev.controllerButtons.size() && dev.controllerButtons[b.code]) {
						triggered = true;
					}
				} else if (b.kind == BIND_CONTROLLER_AXIS && dev.isGameController) {
					if (b.code >= 0 && (size_t) b.code < dev.controllerAxes.size()) {
						int16_t val = dev.controllerAxes[b.code];
						if ((b.sign > 0 && val > deadzone) || (b.sign < 0 && val < -deadzone)) {
							triggered = true;
						}
					}
				} else if (b.kind == BIND_JOY_BUTTON && !dev.isGameController) {
					if ((b.deviceGuid.empty() || dev.guid == b.deviceGuid) &&
					    b.code >= 0 && (size_t) b.code < dev.joyButtons.size() && dev.joyButtons[b.code]) {
						triggered = true;
					}
				} else if (b.kind == BIND_JOY_AXIS && !dev.isGameController) {
					if ((b.deviceGuid.empty() || dev.guid == b.deviceGuid) &&
					    b.code >= 0 && (size_t) b.code < dev.joyAxes.size()) {
						int16_t val = dev.joyAxes[b.code];
						if ((b.sign > 0 && val > deadzone) || (b.sign < 0 && val < -deadzone)) {
							triggered = true;
						}
					}
				} else if (b.kind == BIND_JOY_HAT && !dev.isGameController) {
					if ((b.deviceGuid.empty() || dev.guid == b.deviceGuid) &&
					    b.code >= 0 && (size_t) b.code < dev.joyHats.size() &&
					    (dev.joyHats[b.code] & b.hatDir) != 0) {
						triggered = true;
					}
				}

				if (triggered) {
					mask |= (uint16_t) (1u << k);
					eval.slotActive[k][s] = true;
				}
			}
		}
	}

	if (allowController && cfg.leftStickAsDpad) {
		for (size_t d = 0; d < snap.devices.size(); ++d) {
			const ControllerSnapshot& dev = snap.devices[d];
			if (!dev.isGameController || !matchesSelectedDevice(cfg, dev.guid.c_str(), dev.guidOrdinal)) {
				continue;
			}
			if (dev.controllerAxes.size() > SDL_CONTROLLER_AXIS_LEFTY) {
				int16_t lx = dev.controllerAxes[SDL_CONTROLLER_AXIS_LEFTX];
				int16_t ly = dev.controllerAxes[SDL_CONTROLLER_AXIS_LEFTY];
				if (lx < -deadzone) { mask |= (uint16_t) (1u << GBA_KEY_LEFT); eval.leftStickActive[2] = true; }
				if (lx > deadzone)  { mask |= (uint16_t) (1u << GBA_KEY_RIGHT); eval.leftStickActive[3] = true; }
				if (ly < -deadzone) { mask |= (uint16_t) (1u << GBA_KEY_UP); eval.leftStickActive[0] = true; }
				if (ly > deadzone)  { mask |= (uint16_t) (1u << GBA_KEY_DOWN); eval.leftStickActive[1] = true; }
			}
		}
	}

	eval.keyMask = (uint16_t) (mask & 0x3FFu);
	return eval;
}

uint16_t evaluateGbaKeyMask(const InputConfig& cfg, const InputSnapshot& snap) {
	return evaluateGbaInputs(cfg, snap).keyMask;
}

void captureLiveInputSnapshot(const struct mSDLEvents* events,
                              bool windowHasKeyboardFocus,
                              InputSnapshot& snap,
                              std::vector<ConnectedDeviceInfo>& outInfos) {
	snap = InputSnapshot();
	snap.keyboardFocused = windowHasKeyboardFocus;
	snap.keyState = SDL_GetKeyboardState(&snap.numKeys);
	snap.modState = (uint16_t) SDL_GetModState();
	outInfos.clear();

	if (events) {
		std::vector<ConnectedDeviceInfo> infos = listConnectedDevices(events);
		snap.devices.reserve(infos.size());
		outInfos.reserve(infos.size());
		for (size_t i = 0; i < infos.size(); ++i) {
			const ConnectedDeviceInfo& info = infos[i];
			const struct SDL_JoystickCombo* combo = SDL_JoystickListGetConstPointer(&events->joysticks, info.eventIndex);
			if (!combo || !combo->joystick) {
				continue;
			}
			ControllerSnapshot ds;
			ds.guid = info.guid;
			ds.guidOrdinal = info.guidOrdinal;
			ds.isGameController = info.isGameController;
			if (combo->controller) {
				ds.controllerButtons.resize(SDL_CONTROLLER_BUTTON_MAX, false);
				for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; ++b) {
					ds.controllerButtons[b] = SDL_GameControllerGetButton(combo->controller, (SDL_GameControllerButton) b) != 0;
				}
				ds.controllerAxes.resize(SDL_CONTROLLER_AXIS_MAX, 0);
				for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; ++a) {
					ds.controllerAxes[a] = SDL_GameControllerGetAxis(combo->controller, (SDL_GameControllerAxis) a);
				}
			} else {
				ds.joyButtons.resize((size_t) std::max(0, info.numButtons), false);
				for (int b = 0; b < info.numButtons; ++b) {
					ds.joyButtons[b] = SDL_JoystickGetButton(combo->joystick, b) != 0;
				}
				ds.joyAxes.resize((size_t) std::max(0, info.numAxes), 0);
				for (int a = 0; a < info.numAxes; ++a) {
					ds.joyAxes[a] = SDL_JoystickGetAxis(combo->joystick, a);
				}
				ds.joyHats.resize((size_t) std::max(0, info.numHats), 0);
				for (int h = 0; h < info.numHats; ++h) {
					ds.joyHats[h] = SDL_JoystickGetHat(combo->joystick, h);
				}
			}
			snap.devices.push_back(ds);
			outInfos.push_back(info);
		}
	}
}

LiveInputEvaluation pollLiveGbaInputs(const InputConfig& cfg, const struct mSDLEvents* events, bool windowHasKeyboardFocus) {
	InputSnapshot snap;
	std::vector<ConnectedDeviceInfo> infos;
	captureLiveInputSnapshot(events, windowHasKeyboardFocus, snap, infos);
	return evaluateGbaInputs(cfg, snap);
}

uint16_t pollLiveGbaKeyMask(const InputConfig& cfg, const struct mSDLEvents* events, bool windowHasKeyboardFocus) {
	uint16_t mask = 0;
	const int deadzone = clampDeadzone(cfg.deadzone);
	const bool allowKeyboard = (cfg.sourceMode != INPUT_SOURCE_CONTROLLER_ONLY);
	const bool allowController = (cfg.sourceMode != INPUT_SOURCE_KEYBOARD_ONLY);

	if (allowKeyboard && windowHasKeyboardFocus) {
		int numKeys = 0;
		const Uint8* keyState = SDL_GetKeyboardState(&numKeys);
		if (keyState) {
			const bool suppressNonMod = shouldSuppressNonModifierKeys(cfg, (uint16_t) SDL_GetModState());
			for (int k = 0; k < GBA_KEY_MAX; ++k) {
				for (int s = 0; s < kInputSlotCount; ++s) {
					const InputBinding& b = cfg.bindings[k][s];
					if (b.kind != BIND_KEY) {
						continue;
					}
					if (suppressNonMod && !isModifierKeycode((SDL_Keycode) b.code)) {
						continue;
					}
					SDL_Scancode sc = SDL_GetScancodeFromKey((SDL_Keycode) b.code);
					if (sc > SDL_SCANCODE_UNKNOWN && (int) sc < numKeys && keyState[sc] != 0) {
						mask |= (uint16_t) (1u << k);
						break;
					}
				}
			}
		}
	}

	if (allowController && events) {
		const size_t count = SDL_JoystickListSize(&events->joysticks);
		const bool filterDevice = !cfg.selectedDeviceGuid.empty();
		int matchedSelectedOrdinal = 0;

		for (size_t i = 0; i < count; ++i) {
			const struct SDL_JoystickCombo* combo = SDL_JoystickListGetConstPointer(&events->joysticks, i);
			if (!combo || !combo->joystick) {
				continue;
			}
			char guidBuf[64];
			bool haveGuid = false;
			if (filterDevice) {
				formatJoystickGuidBuf(combo->joystick, guidBuf, sizeof(guidBuf));
				haveGuid = true;
				if (cfg.selectedDeviceGuid != guidBuf) {
					continue;
				}
				int ordinal = matchedSelectedOrdinal++;
				if (ordinal != cfg.selectedDeviceOrdinal) {
					continue;
				}
			}

			SDL_GameController* ctrl = combo->controller;
			SDL_Joystick* joy = combo->joystick;
			int numButtons = ctrl ? 0 : SDL_JoystickNumButtons(joy);
			int numAxes = ctrl ? 0 : SDL_JoystickNumAxes(joy);
			int numHats = ctrl ? 0 : SDL_JoystickNumHats(joy);

			for (int k = 0; k < GBA_KEY_MAX; ++k) {
				for (int s = 0; s < kInputSlotCount; ++s) {
					const InputBinding& b = cfg.bindings[k][s];
					if (!b.isBound() || b.kind == BIND_KEY) {
						continue;
					}
					bool triggered = false;
					if (b.kind == BIND_CONTROLLER_BUTTON && ctrl) {
						if (b.code >= 0 && b.code < SDL_CONTROLLER_BUTTON_MAX &&
						    SDL_GameControllerGetButton(ctrl, (SDL_GameControllerButton) b.code) != 0) {
							triggered = true;
						}
					} else if (b.kind == BIND_CONTROLLER_AXIS && ctrl) {
						if (b.code >= 0 && b.code < SDL_CONTROLLER_AXIS_MAX) {
							int16_t val = SDL_GameControllerGetAxis(ctrl, (SDL_GameControllerAxis) b.code);
							if ((b.sign > 0 && val > deadzone) || (b.sign < 0 && val < -deadzone)) {
								triggered = true;
							}
						}
					} else if (!ctrl) {
						if (!b.deviceGuid.empty()) {
							if (!haveGuid) {
								formatJoystickGuidBuf(joy, guidBuf, sizeof(guidBuf));
								haveGuid = true;
							}
							if (b.deviceGuid != guidBuf) {
								continue;
							}
						}
						if (b.kind == BIND_JOY_BUTTON) {
							if (b.code >= 0 && b.code < numButtons && SDL_JoystickGetButton(joy, b.code) != 0) {
								triggered = true;
							}
						} else if (b.kind == BIND_JOY_AXIS) {
							if (b.code >= 0 && b.code < numAxes) {
								int16_t val = SDL_JoystickGetAxis(joy, b.code);
								if ((b.sign > 0 && val > deadzone) || (b.sign < 0 && val < -deadzone)) {
									triggered = true;
								}
							}
						} else if (b.kind == BIND_JOY_HAT) {
							if (b.code >= 0 && b.code < numHats &&
							    (SDL_JoystickGetHat(joy, b.code) & b.hatDir) != 0) {
								triggered = true;
							}
						}
					}
					if (triggered) {
						mask |= (uint16_t) (1u << k);
						break;
					}
				}
			}

			if (ctrl && cfg.leftStickAsDpad) {
				int16_t lx = SDL_GameControllerGetAxis(ctrl, SDL_CONTROLLER_AXIS_LEFTX);
				int16_t ly = SDL_GameControllerGetAxis(ctrl, SDL_CONTROLLER_AXIS_LEFTY);
				if (lx < -deadzone) mask |= (uint16_t) (1u << GBA_KEY_LEFT);
				if (lx > deadzone)  mask |= (uint16_t) (1u << GBA_KEY_RIGHT);
				if (ly < -deadzone) mask |= (uint16_t) (1u << GBA_KEY_UP);
				if (ly > deadzone)  mask |= (uint16_t) (1u << GBA_KEY_DOWN);
			}
			if (filterDevice) {
				break;
			}
		}
	}

	return (uint16_t) (mask & 0x3FFu);
}

std::string describeActiveRawInputs(const InputConfig& cfg,
                                    const InputSnapshot& snap,
                                    const std::vector<ConnectedDeviceInfo>& devices) {
	const int deadzone = clampDeadzone(cfg.deadzone);
	std::vector<std::string> items;

	if (snap.keyboardFocused && snap.keyState) {
		const bool kbIgnored = (cfg.sourceMode == INPUT_SOURCE_CONTROLLER_ONLY);
		for (int sc = 0; sc < snap.numKeys; ++sc) {
			if (snap.keyState[sc] == 0) {
				continue;
			}
			SDL_Keycode sym = SDL_GetKeyFromScancode((SDL_Scancode) sc);
			std::string item = "Key: " + sanitizeKeyLabel(sym);
			if (kbIgnored) {
				item += " [ignored]";
			}
			items.push_back(item);
		}
	}

	for (size_t d = 0; d < snap.devices.size(); ++d) {
		const ControllerSnapshot& dev = snap.devices[d];
		std::string devPrefix;
		if (d < devices.size()) {
			devPrefix = sanitizeAsciiText(devices[d].name, "Device");
		} else {
			char dbuf[32];
			std::snprintf(dbuf, sizeof(dbuf), "Device #%zu", d + 1);
			devPrefix = dbuf;
		}
		if (devPrefix.size() > 18) {
			devPrefix = devPrefix.substr(0, 15) + "...";
		}

		bool devIgnored = (cfg.sourceMode == INPUT_SOURCE_KEYBOARD_ONLY) ||
		                  !matchesSelectedDevice(cfg, dev.guid.c_str(), dev.guidOrdinal);
		const char* ignSuffix = devIgnored ? " [ignored]" : "";

		if (dev.isGameController) {
			for (size_t b = 0; b < dev.controllerButtons.size(); ++b) {
				if (dev.controllerButtons[b]) {
					InputBinding tb(BIND_CONTROLLER_BUTTON, (int) b);
					items.push_back(devPrefix + " -> " + formatBindingLabel(tb, nullptr) + ignSuffix);
				}
			}
			for (size_t a = 0; a < dev.controllerAxes.size(); ++a) {
				int16_t val = dev.controllerAxes[a];
				if (std::abs((int) val) > deadzone) {
					InputBinding tb(BIND_CONTROLLER_AXIS, (int) a, val > 0 ? 1 : -1);
					items.push_back(devPrefix + " -> " + formatBindingLabel(tb, nullptr) + ignSuffix);
				}
			}
		} else {
			for (size_t b = 0; b < dev.joyButtons.size(); ++b) {
				if (dev.joyButtons[b]) {
					InputBinding tb(BIND_JOY_BUTTON, (int) b);
					items.push_back(devPrefix + " -> " + formatBindingLabel(tb, nullptr) + ignSuffix);
				}
			}
			for (size_t a = 0; a < dev.joyAxes.size(); ++a) {
				int16_t val = dev.joyAxes[a];
				if (std::abs((int) val) > deadzone) {
					InputBinding tb(BIND_JOY_AXIS, (int) a, val > 0 ? 1 : -1);
					items.push_back(devPrefix + " -> " + formatBindingLabel(tb, nullptr) + ignSuffix);
				}
			}
			for (size_t h = 0; h < dev.joyHats.size(); ++h) {
				uint8_t hv = dev.joyHats[h];
				if (hv == SDL_HAT_CENTERED) {
					continue;
				}
				const int dirs[4] = { SDL_HAT_UP, SDL_HAT_RIGHT, SDL_HAT_DOWN, SDL_HAT_LEFT };
				for (int di = 0; di < 4; ++di) {
					if (hv & dirs[di]) {
						InputBinding tb(BIND_JOY_HAT, (int) h, 0, dirs[di]);
						items.push_back(devPrefix + " -> " + formatBindingLabel(tb, nullptr) + ignSuffix);
					}
				}
			}
		}
	}

	if (items.empty()) {
		return "";
	}
	const size_t maxItems = 8;
	std::string summary;
	size_t limit = std::min(items.size(), maxItems);
	for (size_t i = 0; i < limit; ++i) {
		if (i > 0) {
			summary += ", ";
		}
		summary += items[i];
	}
	if (items.size() > maxItems) {
		char moreBuf[32];
		std::snprintf(moreBuf, sizeof(moreBuf), ", +%zu more", items.size() - maxItems);
		summary += moreBuf;
	}
	return summary;
}

std::string pollActiveRawInputsSummary(const InputConfig& cfg, const struct mSDLEvents* events, bool windowHasKeyboardFocus) {
	InputSnapshot snap;
	std::vector<ConnectedDeviceInfo> infos;
	captureLiveInputSnapshot(events, windowHasKeyboardFocus, snap, infos);
	return describeActiveRawInputs(cfg, snap, infos);
}

void beginCapture(InputCaptureState& cap,
                  const struct mSDLEvents* events,
                  GBAKey targetKey,
                  int targetSlot,
                  bool mapAllMode,
                  int mapAllIndex,
                  Uint32 nowTicks) {
	cap.active = true;
	cap.targetKey = targetKey;
	cap.targetSlot = targetSlot;
	cap.mapAllMode = mapAllMode;
	cap.mapAllIndex = mapAllIndex;
	cap.ignoreEventsUntilTick = nowTicks + 180u;
	cap.baselines.clear();
	refreshCaptureBaselines(cap, events);
}

void refreshCaptureBaselines(InputCaptureState& cap, const struct mSDLEvents* events) {
	if (!events) {
		return;
	}
	size_t count = SDL_JoystickListSize(&events->joysticks);
	for (size_t i = 0; i < count; ++i) {
		const struct SDL_JoystickCombo* combo = SDL_JoystickListGetConstPointer(&events->joysticks, i);
		if (!combo || !combo->joystick) {
			continue;
		}
		if (combo->controller) {
			for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; ++a) {
				int16_t val = SDL_GameControllerGetAxis(combo->controller, (SDL_GameControllerAxis) a);
				recordBaseline(cap.baselines, combo->id, true, a, val);
			}
		} else {
			int numAxes = SDL_JoystickNumAxes(combo->joystick);
			for (int a = 0; a < numAxes; ++a) {
				int16_t val = SDL_JoystickGetAxis(combo->joystick, a);
				recordBaseline(cap.baselines, combo->id, false, a, val);
			}
		}
	}
}

void cancelCapture(InputCaptureState& cap) {
	cap.active = false;
	cap.mapAllMode = false;
	cap.baselines.clear();
}

CaptureResult processCaptureEvent(InputCaptureState& cap,
                                    const InputConfig& cfg,
                                    const struct mSDLEvents* events,
                                    const SDL_Event& ev,
                                    Uint32 nowTicks,
                                    InputBinding& outBinding) {
	if (!cap.active) {
		return CAPTURE_NONE;
	}

	if (ev.type == SDL_KEYDOWN) {
		if (ev.key.repeat) {
			return CAPTURE_NONE;
		}
		if (ev.key.keysym.sym == SDLK_ESCAPE) {
			cancelCapture(cap);
			return CAPTURE_CANCELLED;
		}
		if (cfg.sourceMode == INPUT_SOURCE_CONTROLLER_ONLY) {
			return CAPTURE_NONE;
		}
		if ((Sint32) (nowTicks - cap.ignoreEventsUntilTick) < 0) {
			return CAPTURE_NONE;
		}
		outBinding = InputBinding();
		outBinding.kind = BIND_KEY;
		outBinding.code = (int) ev.key.keysym.sym;
		return CAPTURE_BOUND;
	}

	if (cfg.sourceMode == INPUT_SOURCE_KEYBOARD_ONLY) {
		return CAPTURE_NONE;
	}

	if ((Sint32) (nowTicks - cap.ignoreEventsUntilTick) < 0) {
		return CAPTURE_NONE;
	}

	const int deadzone = clampDeadzone(cfg.deadzone);
	std::vector<ConnectedDeviceInfo> devices = listConnectedDevices(events);

	if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
		if (!matchesCaptureDevice(cfg, devices, ev.cbutton.which, nullptr)) {
			return CAPTURE_NONE;
		}
		outBinding = InputBinding(BIND_CONTROLLER_BUTTON, (int) ev.cbutton.button);
		return CAPTURE_BOUND;
	}

	if (ev.type == SDL_CONTROLLERAXISMOTION) {
		if (!matchesCaptureDevice(cfg, devices, ev.caxis.which, nullptr)) {
			return CAPTURE_NONE;
		}
		if (!checkAxisCaptureThreshold(cap, ev.caxis.which, true, ev.caxis.axis, ev.caxis.value, deadzone)) {
			return CAPTURE_NONE;
		}
		bool isTrigger = (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ||
		                  ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
		if (isTrigger) {
			if (ev.caxis.value > deadzone) {
				outBinding = InputBinding(BIND_CONTROLLER_AXIS, (int) ev.caxis.axis, 1);
				return CAPTURE_BOUND;
			}
			return CAPTURE_NONE;
		}
		if (ev.caxis.value > deadzone || ev.caxis.value < -deadzone) {
			outBinding = InputBinding(BIND_CONTROLLER_AXIS, (int) ev.caxis.axis, (ev.caxis.value > 0) ? 1 : -1);
			return CAPTURE_BOUND;
		}
		return CAPTURE_NONE;
	}

	// Raw joystick events: ignore if SDL also exposes this device as a GameController
	if (ev.type == SDL_JOYBUTTONDOWN) {
		const ConnectedDeviceInfo* dev = nullptr;
		if (SDL_GameControllerFromInstanceID(ev.jbutton.which) != nullptr ||
		    !matchesCaptureDevice(cfg, devices, ev.jbutton.which, &dev)) {
			return CAPTURE_NONE;
		}
		outBinding = InputBinding(BIND_JOY_BUTTON, (int) ev.jbutton.button, 0, 0, dev ? dev->guid : "");
		return CAPTURE_BOUND;
	}

	if (ev.type == SDL_JOYAXISMOTION) {
		const ConnectedDeviceInfo* dev = nullptr;
		if (SDL_GameControllerFromInstanceID(ev.jaxis.which) != nullptr ||
		    !matchesCaptureDevice(cfg, devices, ev.jaxis.which, &dev)) {
			return CAPTURE_NONE;
		}
		if (!checkAxisCaptureThreshold(cap, ev.jaxis.which, false, ev.jaxis.axis, ev.jaxis.value, deadzone)) {
			return CAPTURE_NONE;
		}
		if (ev.jaxis.value > deadzone || ev.jaxis.value < -deadzone) {
			outBinding = InputBinding(BIND_JOY_AXIS, (int) ev.jaxis.axis, (ev.jaxis.value > 0) ? 1 : -1, 0, dev ? dev->guid : "");
			return CAPTURE_BOUND;
		}
		return CAPTURE_NONE;
	}

	if (ev.type == SDL_JOYHATMOTION) {
		const ConnectedDeviceInfo* dev = nullptr;
		if (SDL_GameControllerFromInstanceID(ev.jhat.which) != nullptr ||
		    !matchesCaptureDevice(cfg, devices, ev.jhat.which, &dev)) {
			return CAPTURE_NONE;
		}
		Uint8 v = ev.jhat.value;
		if (v == SDL_HAT_UP || v == SDL_HAT_RIGHT || v == SDL_HAT_DOWN || v == SDL_HAT_LEFT) {
			outBinding = InputBinding(BIND_JOY_HAT, (int) ev.jhat.hat, 0, (int) v, dev ? dev->guid : "");
			return CAPTURE_BOUND;
		}
		return CAPTURE_NONE;
	}

	return CAPTURE_NONE;
}

} // namespace rbgba
