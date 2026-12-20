/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "rbgba-ui.h"
#include "ui/ui-state.h"

#include <mgba/core/sync.h>

#include "imgui_impl_opengl3.h"

#include "imgui.h"
#include "imgui_impl_sdl2.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace rbgba {
namespace ui {

void syncBuffersFromSettings(AppRuntime& app) {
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

void syncSettingsFromBuffers(AppRuntime& app) {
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

void setWindowFullscreen(AppRuntime& app, bool fs) {
	app.fullscreen = fs;
	app.settings.fullscreen = fs;
	SDL_SetWindowFullscreen(app.window, fs ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
	app.player.fullscreen = fs;
	if (!fs) {
		app.showMenuInFullscreen = false;
	}
}

void setErrorBanner(AppRuntime& app, const std::string& msg) {
	app.statusBanner = msg;
	app.statusIsError = true;
}

void setInfoBanner(AppRuntime& app, const std::string& msg) {
	app.statusBanner = msg;
	app.statusIsError = false;
}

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

} // namespace ui
} // namespace rbgba

using namespace rbgba::ui;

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
	initAppConfig(app);
	initUiLogger(app);
	initSolarSensor(app);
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
	app.isKmsOrHandheld = isKmsOrHandheld;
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
		deinitUiLogger(app);
		deinitAppConfig(app);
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
		deinitUiLogger(app);
		deinitAppConfig(app);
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
		int w = 0, h = 0;
		SDL_GetWindowSize(app.window, &w, &h);
		float minDim = (float) std::min(w, h);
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
	const char* glslVersion = nullptr;
#ifdef RBGBA_UI_USE_GLES
	glslVersion = "#version 100";
#else
	const GLubyte* glVerStr = glGetString(GL_VERSION);
	if (glVerStr && glVerStr[0] == '2') {
		glslVersion = "#version 120";
	} else {
#ifdef __APPLE__
		glslVersion = "#version 150";
#else
		glslVersion = "#version 130";
#endif
	}
#endif
	if (!ImGui_ImplOpenGL3_Init(glslVersion)) {
		printf("Could not initialize ImGui OpenGL3 backend\n");
		ImGui_ImplSDL2_Shutdown();
		ImGui::DestroyContext();
		if (app.gameTex) {
			glDeleteTextures(1, &app.gameTex);
			app.gameTex = 0;
		}
		mSDLDeinitEvents(&app.events);
		deinitUiLogger(app);
		deinitAppConfig(app);
		SDL_GL_DeleteContext(app.glCtx);
		SDL_DestroyWindow(app.window);
		SDL_Quit();
		return 1;
	}
	initShaderPipeline(app);

	handleCliAutoLaunch(app, initialArgs, initialGraphicsOpts);

	while (app.running) {
		SDL_Event ev;
		while (SDL_PollEvent(&ev)) {
			if (ev.type == SDL_JOYDEVICEADDED || ev.type == SDL_JOYDEVICEREMOVED) {
				const struct Configuration* hotplugCfg = (app.state == SESSION_RUNNING && app.core)
				    ? mCoreConfigGetInput(&app.core->config)
				    : (app.coreConfigInit ? mCoreConfigGetInput(&app.coreConfig) : nullptr);
				mSDLHandleHotplugEvent(&app.events, &ev, hotplugCfg);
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
				std::string dropped = ev.drop.file;
				if (app.state == SESSION_IDLE) {
					snprintf(app.bufLastRom, sizeof(app.bufLastRom), "%s", dropped.c_str());
					snprintf(app.bufNetRom, sizeof(app.bufNetRom), "%s", dropped.c_str());
					app.settings.lastRom = dropped;
					app.settings.netplayRom = dropped;
					setInfoBanner(app, "Loaded ROM path: " + basenameOf(dropped));
				} else if (app.state == SESSION_RUNNING) {
					if (app.isNetplay) {
						showOsdToast(app, "Cannot load files during netplay", true);
					} else if (fileMatchesDialogKind(dropped, DIALOG_PATCH)) {
						loadPatchFile(app, dropped);
					} else if (fileMatchesDialogKind(dropped, DIALOG_SAVESTATE)) {
						loadStateFromFile(app, dropped);
					} else if (fileMatchesDialogKind(dropped, DIALOG_ALL_ROMS)) {
						stopSession(app, false);
						if (app.state == SESSION_IDLE) {
							startSinglePlayer(app, dropped, nullptr);
						}
					} else {
						showOsdToast(app, "Unsupported dropped file: " + basenameOf(dropped), true);
					}
				}
				SDL_free(ev.drop.file);
				continue;
			}

			if (ev.type == SDL_CONTROLLERBUTTONDOWN && app.state == SESSION_RUNNING && (app.fullscreen || app.hideMenuBar)) {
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
					if (app.fullscreen) {
						app.showMenuInFullscreen = !app.showMenuInFullscreen;
					} else {
						app.hideMenuBar = false;
					}
					continue;
				}
			}

			if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
				SDL_Keycode sym = ev.key.keysym.sym;
				Uint16 mod = ev.key.keysym.mod;
				if ((mod & KMOD_CTRL) && sym == SDLK_h) {
					app.settings.showHud = !app.settings.showHud;
					saveAppConfig(app);
					continue;
				}
				if ((mod & KMOD_CTRL) && !(mod & KMOD_ALT) && !(mod & KMOD_SHIFT) && sym == SDLK_m && app.state == SESSION_RUNNING) {
					if (app.fullscreen) {
						app.showMenuInFullscreen = !app.showMenuInFullscreen;
					} else {
						app.hideMenuBar = !app.hideMenuBar;
						if (app.hideMenuBar) {
							showOsdToast(app, "Menu hidden (press Ctrl+M to show)");
						}
					}
					continue;
				}
				if ((sym == SDLK_RETURN && (mod & KMOD_ALT)) ||
				    ((mod & KMOD_CTRL) && !(mod & KMOD_ALT) && !(mod & KMOD_SHIFT) && sym == SDLK_f)) {
					setWindowFullscreen(app, !app.fullscreen);
					saveAppConfig(app);
					continue;
				}
			}

			if (ev.type == SDL_WINDOWEVENT) {
				if (ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
					app.windowFocused = true;
					applyAudioVolume(app);
					if (app.pausedByFocus && (!app.settings.pauseOnMinimize || !app.windowMinimized) &&
					    app.state == SESSION_RUNNING && !app.isNetplay && app.thread.impl) {
						mCoreThreadUnpause(&app.thread);
						app.pausedByFocus = false;
					}
				} else if (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
					app.windowFocused = false;
					setFastForwardHeld(app, false);
					setRewindingHeld(app, false);
					applyAudioVolume(app);
					if (app.settings.pauseOnFocusLost &&
					    app.state == SESSION_RUNNING && !app.isNetplay && app.thread.impl &&
					    !mCoreThreadIsPaused(&app.thread)) {
						mCoreThreadPause(&app.thread);
						app.pausedByFocus = true;
					}
				} else if (ev.window.event == SDL_WINDOWEVENT_MINIMIZED || ev.window.event == SDL_WINDOWEVENT_HIDDEN) {
					app.windowMinimized = true;
					setFastForwardHeld(app, false);
					setRewindingHeld(app, false);
					applyAudioVolume(app);
					if (app.settings.pauseOnMinimize &&
					    app.state == SESSION_RUNNING && !app.isNetplay && app.thread.impl &&
					    !mCoreThreadIsPaused(&app.thread)) {
						mCoreThreadPause(&app.thread);
						app.pausedByFocus = true;
					}
				} else if (ev.window.event == SDL_WINDOWEVENT_RESTORED || ev.window.event == SDL_WINDOWEVENT_SHOWN) {
					app.windowMinimized = false;
					applyAudioVolume(app);
					if (app.pausedByFocus && (!app.settings.pauseOnFocusLost || app.windowFocused) &&
					    app.state == SESSION_RUNNING && !app.isNetplay && app.thread.impl) {
						mCoreThreadUnpause(&app.thread);
						app.pausedByFocus = false;
					}
				}
			}

			if (app.state == SESSION_RUNNING) {
				bool uiBlockingGame = app.showControlsWindow || app.showRomInfoWindow || app.showAutofireWindow ||
				                      app.showLayerPlacementWindow || app.showCheatsWindow || app.showOverridesWindow ||
				                      app.showSensorsWindow || app.showLogWindow || app.showSettingsWindow ||
				                      app.showAboutWindow || app.showShadersWindow || app.statePicker.open || app.inputCapture.active ||
				                      io.WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
#ifdef USE_PNG
				if (ev.type == SDL_KEYDOWN && !uiBlockingGame) {
					SDL_Keycode sym = ev.key.keysym.sym;
					Uint16 mod = ev.key.keysym.mod;
					bool ctrl = (mod & KMOD_CTRL) != 0;
					bool shift = (mod & KMOD_SHIFT) != 0;
					bool alt = (mod & KMOD_ALT) != 0;
					if (sym == SDLK_F12 && !ctrl && !alt && !shift && !rbgba::isKeyBoundToGba(app.settings.input, SDLK_F12)) {
						if (!ev.key.repeat) {
							takeScreenshotAuto(app);
						}
						continue;
					}
				}
#endif
				if (ev.type == SDL_KEYUP && !app.isNetplay) {
					SDL_Keycode sym = ev.key.keysym.sym;
					if (sym == SDLK_TAB && !rbgba::isKeyBoundToGba(app.settings.input, SDLK_TAB)) {
						setFastForwardHeld(app, false);
					} else if (sym == SDLK_BACKQUOTE && !rbgba::isKeyBoundToGba(app.settings.input, SDLK_BACKQUOTE)) {
						setRewindingHeld(app, false);
					}
				}
				if (ev.type == SDL_KEYDOWN && !uiBlockingGame && !app.isNetplay) {
					SDL_Keycode sym = ev.key.keysym.sym;
					Uint16 mod = ev.key.keysym.mod;
					bool ctrl = (mod & KMOD_CTRL) != 0;
					bool shift = (mod & KMOD_SHIFT) != 0;
					bool alt = (mod & KMOD_ALT) != 0;
					bool handledHotkey = false;

					if (sym == SDLK_TAB && !ctrl && !alt && !rbgba::isKeyBoundToGba(app.settings.input, SDLK_TAB)) {
						if (shift) {
							if (!ev.key.repeat) {
								setFastForwardToggled(app, !app.fastForwardToggled);
							}
						} else {
							setFastForwardHeld(app, true);
						}
						handledHotkey = true;
					} else if (sym == SDLK_BACKQUOTE && !ctrl && !alt && !rbgba::isKeyBoundToGba(app.settings.input, SDLK_BACKQUOTE)) {
						if (shift) {
							if (!ev.key.repeat) {
								rewindStepBack(app, 0);
							}
						} else {
							setRewindingHeld(app, true);
						}
						handledHotkey = true;
					} else if (sym == SDLK_BACKSLASH && !ctrl && !alt && !rbgba::isKeyBoundToGba(app.settings.input, SDLK_BACKSLASH)) {
						if (!ev.key.repeat) {
							frameAdvanceSession(app);
						}
						handledHotkey = true;
					} else if (ctrl && !alt &&
					           (sym == SDLK_p || sym == SDLK_n || sym == SDLK_r || sym == SDLK_b)) {
						if (!ev.key.repeat) {
							if (sym == SDLK_p) {
								app.pausedByFocus = false;
								mCoreThreadTogglePause(&app.thread);
							} else if (sym == SDLK_n) {
								frameAdvanceSession(app);
							} else if (sym == SDLK_r) {
								app.hasPrevUploadFrame = false;
								resetShaderPipelineHistory(app);
								clearVideoLayerPlacementOffsets(app);
								mCoreThreadReset(&app.thread);
							} else if (sym == SDLK_b) {
								rewindStepBack(app, 1);
							}
						}
						handledHotkey = true;
					} else if (!ctrl && !alt && sym == SDLK_F10) {
						if (!ev.key.repeat) {
							openSavestatePicker(app, shift);
						}
						handledHotkey = true;
					} else if (!ctrl && !alt && sym == SDLK_F11) {
						if (!ev.key.repeat) {
							if (shift) {
								undoSaveState(app);
							} else {
								undoLoadState(app);
							}
						}
						handledHotkey = true;
					} else if (!ctrl && !alt && sym >= SDLK_F1 && sym <= SDLK_F9 &&
					           (shift || !rbgba::isKeyBoundToGba(app.settings.input, sym))) {
						if (!ev.key.repeat) {
							int slot = (int) (sym - SDLK_F1 + 1);
							if (shift) {
								saveStateSlot(app, slot);
							} else {
								loadStateSlot(app, slot);
							}
						}
						handledHotkey = true;
					}
					if (handledHotkey) {
						continue;
					}
				}
				if (ev.type == SDL_KEYDOWN || ev.type == SDL_KEYUP) {
					SDL_Keycode sym = ev.key.keysym.sym;
					bool ctrl = (ev.key.keysym.mod & KMOD_CTRL) != 0;
					bool skipLegacy = (sym == SDLK_TAB || sym == SDLK_BACKQUOTE || sym == SDLK_BACKSLASH ||
					                   (sym >= SDLK_F1 && sym <= SDLK_F12) ||
					                   (ctrl && (sym == SDLK_f || sym == SDLK_p || sym == SDLK_n || sym == SDLK_r || sym == SDLK_b)));
					if (!skipLegacy && !uiBlockingGame &&
					    app.settings.input.sourceMode != rbgba::INPUT_SOURCE_CONTROLLER_ONLY &&
					    !rbgba::isKeyBoundToGba(app.settings.input, sym)) {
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
					tickAutofireFrame(app);
					app.forceFrameRefresh = false;
					uploadGameFrame(app);
				} else if (app.forceFrameRefresh) {
					app.forceFrameRefresh = false;
					uploadGameFrame(app);
				}
				mCoreSyncWaitFrameEnd(&app.thread.impl->sync);
			}
		}

#ifdef __ANDROID__
		pollAndroidFilePick(app);
#endif

		bool allowUiKeyboardNav = (app.state != SESSION_RUNNING) || app.showControlsWindow || app.showRomInfoWindow ||
		                          app.showAutofireWindow || app.showLayerPlacementWindow || app.showCheatsWindow ||
		                          app.showOverridesWindow || app.showSensorsWindow || app.showLogWindow ||
		                          app.showSettingsWindow || app.showAboutWindow || app.showShadersWindow || app.statePicker.open ||
		                          app.wasUiPopupOpen || app.showMenuInFullscreen;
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

		ImGui_ImplOpenGL3_NewFrame();
		ImGui_ImplSDL2_NewFrame();
		ImGui::NewFrame();

		if (app.state == SESSION_RUNNING) {
			bool uiBlockingGame = app.showControlsWindow || app.showRomInfoWindow || app.showAutofireWindow ||
			                      app.showLayerPlacementWindow || app.showCheatsWindow || app.showOverridesWindow ||
			                      app.showSensorsWindow || app.showLogWindow || app.showSettingsWindow ||
			                      app.showAboutWindow || app.showShadersWindow || app.statePicker.open || app.inputCapture.active ||
			                      app.showMenuInFullscreen || io.WantTextInput ||
			                      ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
			if (uiBlockingGame) {
				setFastForwardHeld(app, false);
				setRewindingHeld(app, false);
			}
			bool hasKeyboardFocus = (SDL_GetWindowFlags(app.window) & SDL_WINDOW_INPUT_FOCUS) != 0;
			uint16_t polled = uiBlockingGame ? 0 : (rbgba::pollLiveGbaKeyMask(app.settings.input, &app.events, hasKeyboardFocus) | app.touchKeys);
			uint16_t keys = (uiBlockingGame || app.isNetplay)
			    ? polled
			    : computeAutofireKeys(polled, app.autofireEnabled, app.autofirePulseMask, app.settings.autofireOnlyWhenHeld);
			applyLiveKeysToSession(app, keys);
		}

		if (app.state != SESSION_RUNNING || (app.fullscreen ? app.showMenuInFullscreen : !app.hideMenuBar)) {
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
		if (app.showRomInfoWindow) {
			renderRomInfoWindow(app);
		}
		if (app.showAutofireWindow) {
			renderAutofireWindow(app);
		}
		if (app.showLayerPlacementWindow) {
			renderLayerPlacementWindow(app);
		}
		if (app.showCheatsWindow) {
			renderCheatsWindow(app);
		}
		if (app.showOverridesWindow) {
			renderGameOverridesWindow(app);
		}
		if (app.showSensorsWindow) {
			renderSensorsWindow(app);
		}
		if (app.showLogWindow) {
			renderLogViewerWindow(app);
		}
		if (app.showSettingsWindow) {
			renderSettingsWindow(app);
		}
		if (app.showAboutWindow) {
			renderAboutWindow(app);
		}
		if (app.showShadersWindow) {
			renderShadersWindow(app);
		}
		renderSavestatePickerModal(app);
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
		ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
		SDL_GL_SwapWindow(app.window);
	}

	stopSession(app, false);
	saveAppConfig(app);

	deinitShaderPipeline(app);
	ImGui_ImplOpenGL3_Shutdown();
	ImGui_ImplSDL2_Shutdown();
	ImGui::DestroyContext();

	destroySavestatePickerTextures(app);
	if (app.gameTex) {
		glDeleteTextures(1, &app.gameTex);
		app.gameTex = 0;
	}

	mSDLDeinitEvents(&app.events);
	deinitUiLogger(app);
	deinitAppConfig(app);

	SDL_GL_DeleteContext(app.glCtx);
	SDL_DestroyWindow(app.window);
	SDL_Quit();
	return 0;
}
