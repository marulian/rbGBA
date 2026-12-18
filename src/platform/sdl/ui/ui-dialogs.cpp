/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "ui-state.h"

#include "imgui.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

#ifdef __ANDROID__
#include <jni.h>
#include <mutex>
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace rbgba {
namespace ui {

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

void pollAndroidFilePick(AppRuntime& app) {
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

#ifndef _WIN32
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

void applyPickedFile(AppRuntime& app, FileTargetKind target, int slotIdx, const std::string& picked) {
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

void requestFilePick(AppRuntime& app, FileDialogKind kind, FileTargetKind target, int slotIdx, const std::string& initialDir) {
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
void renderFileBrowserModal(AppRuntime& app) {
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

// "Keys" button that opens an on-screen keyboard so every netplay field can be edited
// with a D-pad / gamepad (handhelds have no physical keyboard). Returns true on the
// frame the user confirmed a new value, which is then written into `buf`.
bool oskButton(const char* id, char* buf, size_t cap, OskMode mode, size_t maxLen) {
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

void textFieldWithKeys(const char* label, const char* id, char* buf, size_t cap, OskMode mode, size_t maxLen,
                       int inputTextFlags) {
	ImGui::TextUnformatted(label);
	ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 4.5f);
	ImGui::InputText(id, buf, cap, (ImGuiInputTextFlags) inputTextFlags);
	ImGui::SameLine();
	oskButton(id, buf, cap, mode, maxLen);
}

void intFieldWithKeys(const char* label, const char* id, int* value, int lo, int hi) {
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

} // namespace ui
} // namespace rbgba

#ifdef __ANDROID__
extern "C" JNIEXPORT void JNICALL
Java_io_github_marulian_rbgba_RbGbaActivity_nativeOnFilePicked(JNIEnv* env, jclass clazz, jstring jpath) {
	(void) clazz;
	if (!jpath) {
		return;
	}
	const char* utf = env->GetStringUTFChars(jpath, nullptr);
	if (utf) {
		std::lock_guard<std::mutex> lock(rbgba::ui::s_androidPickMutex);
		rbgba::ui::s_androidPickedPath = utf;
		rbgba::ui::s_androidPickReady = true;
		rbgba::ui::s_androidPickCancelled = false;
		env->ReleaseStringUTFChars(jpath, utf);
	}
}

extern "C" JNIEXPORT void JNICALL
Java_io_github_marulian_rbgba_RbGbaActivity_nativeOnFilePickCancelled(JNIEnv* env, jclass clazz) {
	(void) env;
	(void) clazz;
	std::lock_guard<std::mutex> lock(rbgba::ui::s_androidPickMutex);
	rbgba::ui::s_androidPickCancelled = true;
}
#endif
