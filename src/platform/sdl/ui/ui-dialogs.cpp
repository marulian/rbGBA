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
#include <shobjidl.h>
#include <SDL_syswm.h>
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
#include <cstring>

namespace rbgba {
namespace ui {

static const char* defaultExtForKind(FileDialogKind kind) {
	switch (kind) {
	case DIALOG_GBA_ROMS: return "gba";
	case DIALOG_BIOS: return "bin";
	case DIALOG_SAVESTATE: return "state";
	case DIALOG_CHEATS: return "cheats";
	case DIALOG_SAVEGAME: return "sav";
	case DIALOG_PNG: return "png";
	case DIALOG_SHARKPORT: return "sps";
	case DIALOG_SHADER:
	case DIALOG_ALL_ROMS:
	case DIALOG_PATCH:
	case DIALOG_ANY_FILE:
	default:
		return "";
	}
}

std::string ensureFileExtension(const std::string& path, FileDialogKind kind) {
	const char* defExt = defaultExtForKind(kind);
	if (!defExt[0] || path.empty()) {
		return path;
	}
	size_t slash = path.find_last_of("/\\");
	size_t baseStart = (slash == std::string::npos) ? 0 : (slash + 1);
	if (baseStart >= path.size()) {
		return path;
	}
	size_t dot = path.find_last_of('.');
	if (dot != std::string::npos && dot > baseStart) {
		return path;
	}
	return path + "." + defExt;
}

bool isValidSaveFilename(const std::string& name) {
	std::string trimmed = trimStr(name);
	if (trimmed.empty() || trimmed == "." || trimmed == "..") {
		return false;
	}
	for (size_t i = 0; i < trimmed.size(); ++i) {
		char c = trimmed[i];
		if (c == '/' || c == '\\' || (unsigned char) c < 0x20) {
			return false;
		}
	}
	return true;
}

bool fileMatchesDialogKind(const std::string& name, FileDialogKind kind) {
	if (kind == DIALOG_ANY_FILE) {
		return true;
	}
	if (kind == DIALOG_SHADER) {
		std::string base = basenameOf(name);
		for (size_t i = 0; i < base.size(); ++i) {
			base[i] = (char) tolower((unsigned char) base[i]);
		}
		if (base == "manifest.ini") {
			return true;
		}
	}
	size_t dot = name.find_last_of('.');
	if (dot == std::string::npos) {
		return false;
	}
	std::string ext = name.substr(dot);
	for (size_t i = 0; i < ext.size(); ++i) {
		ext[i] = (char) tolower((unsigned char) ext[i]);
	}
	switch (kind) {
	case DIALOG_ALL_ROMS:
		return ext == ".gba" || ext == ".gb" || ext == ".gbc" || ext == ".zip" || ext == ".7z";
	case DIALOG_GBA_ROMS:
		return ext == ".gba" || ext == ".zip" || ext == ".7z";
	case DIALOG_BIOS:
		return ext == ".bin" || ext == ".rom";
	case DIALOG_SAVESTATE:
		if (ext == ".state") {
			return true;
		}
		return ext.size() == 4 && ext[0] == '.' && ext[1] == 's' && ext[2] == 's' && ext[3] >= '0' && ext[3] <= '9';
	case DIALOG_PATCH:
		return ext == ".ips" || ext == ".ups" || ext == ".bps";
	case DIALOG_CHEATS:
		return ext == ".cheats" || ext == ".cht";
	case DIALOG_SAVEGAME:
		return ext == ".sav" || ext == ".srm";
	case DIALOG_PNG:
		return ext == ".png";
	case DIALOG_SHARKPORT:
		return ext == ".sps" || ext == ".xps" || ext == ".gsv";
	case DIALOG_SHADER:
		return ext == ".shader" || ext == ".zip";
	case DIALOG_ANY_FILE:
	default:
		return true;
	}
}

static std::string defaultDialogTitle(FileDialogKind kind, FileDialogMode mode) {
	if (mode == DIALOG_MODE_FOLDER) {
		return "Select Folder";
	}
	if (mode == DIALOG_MODE_SAVE) {
		switch (kind) {
		case DIALOG_SAVESTATE: return "Save State";
		case DIALOG_CHEATS: return "Save Cheats";
		case DIALOG_SAVEGAME: return "Export Save";
		case DIALOG_PNG: return "Save Screenshot";
		case DIALOG_SHARKPORT: return "Export GameShark Save";
		default: return "Save File";
		}
	}
	switch (kind) {
	case DIALOG_ALL_ROMS: return "Select ROM";
	case DIALOG_GBA_ROMS: return "Select GBA ROM";
	case DIALOG_BIOS: return "Select BIOS File";
	case DIALOG_SAVESTATE: return "Load State";
	case DIALOG_PATCH: return "Select Patch";
	case DIALOG_CHEATS: return "Load Cheats";
	case DIALOG_SAVEGAME: return "Import Save";
	case DIALOG_PNG: return "Select Image";
	case DIALOG_SHARKPORT: return "Import GameShark Save";
	case DIALOG_SHADER: return "Select Shader";
	case DIALOG_ANY_FILE:
	default: return "Select File";
	}
}

#ifdef __ANDROID__
static std::mutex s_androidPickMutex;
static bool s_androidPickReady = false;
static bool s_androidPickCancelled = false;
static std::string s_androidPickedPath;

static const char* mimeTypeForKind(FileDialogKind kind) {
	switch (kind) {
	case DIALOG_PNG: return "image/png";
	case DIALOG_CHEATS: return "text/plain";
	default: return "application/octet-stream";
	}
}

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

static void androidOpenCreateDocumentPicker(int kind, const std::string& defaultName, const std::string& mimeType) {
	JNIEnv* env = (JNIEnv*) SDL_AndroidGetJNIEnv();
	jobject activity = (jobject) SDL_AndroidGetActivity();
	if (!env || !activity) {
		return;
	}
	jclass cls = env->GetObjectClass(activity);
	if (cls) {
		jmethodID mid = env->GetMethodID(cls, "openCreateDocumentPicker", "(ILjava/lang/String;Ljava/lang/String;)V");
		if (mid) {
			jstring jName = env->NewStringUTF(defaultName.c_str());
			jstring jMime = env->NewStringUTF(mimeType.c_str());
			env->CallVoidMethod(activity, mid, (jint) kind, jName, jMime);
			if (jName) {
				env->DeleteLocalRef(jName);
			}
			if (jMime) {
				env->DeleteLocalRef(jMime);
			}
		}
		env->DeleteLocalRef(cls);
	}
	env->DeleteLocalRef(activity);
}

static void androidOpenDocumentTreePicker() {
	JNIEnv* env = (JNIEnv*) SDL_AndroidGetJNIEnv();
	jobject activity = (jobject) SDL_AndroidGetActivity();
	if (!env || !activity) {
		return;
	}
	jclass cls = env->GetObjectClass(activity);
	if (cls) {
		jmethodID mid = env->GetMethodID(cls, "openDocumentTreePicker", "()V");
		if (mid) {
			env->CallVoidMethod(activity, mid);
		}
		env->DeleteLocalRef(cls);
	}
	env->DeleteLocalRef(activity);
}

static void androidCommitExportedFile(const std::string& stagingPath) {
	JNIEnv* env = (JNIEnv*) SDL_AndroidGetJNIEnv();
	jobject activity = (jobject) SDL_AndroidGetActivity();
	if (!env || !activity) {
		return;
	}
	jclass cls = env->GetObjectClass(activity);
	if (cls) {
		jmethodID mid = env->GetMethodID(cls, "commitExportedFile", "(Ljava/lang/String;)V");
		if (mid) {
			jstring jPath = env->NewStringUTF(stagingPath.c_str());
			env->CallVoidMethod(activity, mid, jPath);
			if (jPath) {
				env->DeleteLocalRef(jPath);
			}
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
	if (hasPicked) {
		FilePickCallback cb = app.pendingAndroidCallback;
		FileDialogMode mode = app.pendingAndroidMode;
		app.pendingAndroidCallback = nullptr;
		if (cb) {
			cb(app, pickedPath);
			if (mode == DIALOG_MODE_SAVE) {
				androidCommitExportedFile(pickedPath);
			}
		}
	} else if (wasCancelled) {
		app.pendingAndroidCallback = nullptr;
	}
}
#endif

#ifndef _WIN32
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
		} else if (S_ISREG(st.st_mode) && fb.mode != DIALOG_MODE_FOLDER) {
			if (fb.showAllFiles || fileMatchesDialogKind(name, fb.kind)) {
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
static std::wstring utf8ToWide(const std::string& utf8) {
	if (utf8.empty()) {
		return std::wstring();
	}
	int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
	if (needed <= 0) {
		return std::wstring();
	}
	std::wstring wide((size_t) needed, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, &wide[0], needed);
	if (!wide.empty() && wide.back() == L'\0') {
		wide.pop_back();
	}
	return wide;
}

static std::string wideToUtf8(const wchar_t* wide) {
	if (!wide || !wide[0]) {
		return std::string();
	}
	int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
	if (needed <= 0) {
		return std::string();
	}
	std::string utf8((size_t) needed, '\0');
	WideCharToMultiByte(CP_UTF8, 0, wide, -1, &utf8[0], needed, nullptr, nullptr);
	if (!utf8.empty() && utf8.back() == '\0') {
		utf8.pop_back();
	}
	return utf8;
}

static const wchar_t* winFilterForKind(FileDialogKind kind) {
	switch (kind) {
	case DIALOG_ALL_ROMS:
		return L"Game Boy / GBA ROMs (*.gba;*.gb;*.gbc;*.zip;*.7z)\0*.gba;*.gb;*.gbc;*.zip;*.7z\0All Files (*.*)\0*.*\0";
	case DIALOG_GBA_ROMS:
		return L"GBA ROMs (*.gba;*.zip;*.7z)\0*.gba;*.zip;*.7z\0All Files (*.*)\0*.*\0";
	case DIALOG_BIOS:
		return L"BIOS Files (*.bin;*.rom)\0*.bin;*.rom\0All Files (*.*)\0*.*\0";
	case DIALOG_SAVESTATE:
		return L"Savestate Files (*.ss0;*.ss1;*.ss2;*.ss3;*.ss4;*.ss5;*.ss6;*.ss7;*.ss8;*.ss9;*.state)\0*.ss0;*.ss1;*.ss2;*.ss3;*.ss4;*.ss5;*.ss6;*.ss7;*.ss8;*.ss9;*.state\0All Files (*.*)\0*.*\0";
	case DIALOG_PATCH:
		return L"Patch Files (*.ips;*.ups;*.bps)\0*.ips;*.ups;*.bps\0All Files (*.*)\0*.*\0";
	case DIALOG_CHEATS:
		return L"Cheat Files (*.cheats;*.cht)\0*.cheats;*.cht\0All Files (*.*)\0*.*\0";
	case DIALOG_SAVEGAME:
		return L"Save Files (*.sav;*.srm)\0*.sav;*.srm\0All Files (*.*)\0*.*\0";
	case DIALOG_PNG:
		return L"PNG Images (*.png)\0*.png\0All Files (*.*)\0*.*\0";
	case DIALOG_SHARKPORT:
		return L"GameShark Saves (*.sps;*.xps;*.gsv)\0*.sps;*.xps;*.gsv\0All Files (*.*)\0*.*\0";
	case DIALOG_SHADER:
		return L"mGBA Shaders (*.shader;*.zip;manifest.ini)\0*.shader;*.zip;manifest.ini\0All Files (*.*)\0*.*\0";
	case DIALOG_ANY_FILE:
	default:
		return L"All Files (*.*)\0*.*\0";
	}
}

static const wchar_t* winDefExtForKind(FileDialogKind kind) {
	// Win32 OPENFILENAMEW::lpstrDefExt silently truncates extensions longer than
	// 3 characters ("state" -> ".sta", "cheats" -> ".che"). Only pass <= 3-char
	// defaults here; ensureFileExtension() appends longer defaults after return.
	switch (kind) {
	case DIALOG_GBA_ROMS: return L"gba";
	case DIALOG_BIOS: return L"bin";
	case DIALOG_SAVEGAME: return L"sav";
	case DIALOG_PNG: return L"png";
	case DIALOG_SHARKPORT: return L"sps";
	case DIALOG_SAVESTATE:
	case DIALOG_CHEATS:
	case DIALOG_SHADER:
	default: return nullptr;
	}
}

static HWND winOwnerHwnd(SDL_Window* window) {
	if (!window) {
		return nullptr;
	}
	SDL_SysWMinfo wmInfo;
	SDL_VERSION(&wmInfo.version);
	if (SDL_GetWindowWMInfo(window, &wmInfo) && wmInfo.subsystem == SDL_SYSWM_WINDOWS) {
		return wmInfo.info.win.window;
	}
	return nullptr;
}

static bool openFileDialog(SDL_Window* window, FileDialogKind kind, const std::string& initialDir, const std::string& title, std::string& outPath) {
	wchar_t fileBuf[4096] = {0};
	std::wstring initDirW = utf8ToWide(initialDir);
	std::wstring titleW = utf8ToWide(title.empty() ? defaultDialogTitle(kind, DIALOG_MODE_OPEN) : title);

	OPENFILENAMEW ofn;
	ZeroMemory(&ofn, sizeof(ofn));
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = winOwnerHwnd(window);
	ofn.lpstrFile = fileBuf;
	ofn.nMaxFile = (DWORD) (sizeof(fileBuf) / sizeof(fileBuf[0]));
	ofn.nFilterIndex = 1;
	ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
	if (!initDirW.empty()) {
		ofn.lpstrInitialDir = initDirW.c_str();
	}
	ofn.lpstrFilter = winFilterForKind(kind);
	ofn.lpstrTitle = titleW.c_str();

	if (GetOpenFileNameW(&ofn)) {
		std::string utf8 = wideToUtf8(fileBuf);
		if (!utf8.empty()) {
			outPath = utf8;
			return true;
		}
	}
	return false;
}

static bool saveFileDialog(SDL_Window* window, FileDialogKind kind, const std::string& initialDir, const std::string& defaultName, const std::string& title, std::string& outPath) {
	HWND owner = winOwnerHwnd(window);
	wchar_t fileBuf[4096] = {0};
	std::wstring defNameW = utf8ToWide(defaultName);
	if (!defNameW.empty()) {
		wcsncpy(fileBuf, defNameW.c_str(), (sizeof(fileBuf) / sizeof(fileBuf[0])) - 1);
	}
	std::wstring initDirW = utf8ToWide(initialDir);
	std::wstring titleW = utf8ToWide(title.empty() ? defaultDialogTitle(kind, DIALOG_MODE_SAVE) : title);

	OPENFILENAMEW ofn;
	ZeroMemory(&ofn, sizeof(ofn));
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = owner;
	ofn.lpstrFile = fileBuf;
	ofn.nMaxFile = (DWORD) (sizeof(fileBuf) / sizeof(fileBuf[0]));
	ofn.nFilterIndex = 1;
	ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
	if (!initDirW.empty()) {
		ofn.lpstrInitialDir = initDirW.c_str();
	}
	ofn.lpstrFilter = winFilterForKind(kind);
	ofn.lpstrTitle = titleW.c_str();
	ofn.lpstrDefExt = winDefExtForKind(kind);

	for (;;) {
		if (!GetSaveFileNameW(&ofn)) {
			return false;
		}
		std::string utf8 = wideToUtf8(fileBuf);
		if (utf8.empty()) {
			return false;
		}
		std::string finalPath = ensureFileExtension(utf8, kind);
		if (finalPath != utf8) {
			// lpstrDefExt was null for >3-char extensions, so OFN_OVERWRITEPROMPT
			// did not check finalPath. Prompt here if that resolved path exists.
			std::wstring finalW = utf8ToWide(finalPath);
			DWORD attrs = GetFileAttributesW(finalW.c_str());
			if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
				std::wstring prompt = finalW + L" already exists.\nDo you want to replace it?";
				if (MessageBoxW(owner, prompt.c_str(), titleW.c_str(), MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
					size_t maxChars = sizeof(fileBuf) / sizeof(fileBuf[0]);
					if (finalW.size() < maxChars) {
						wcsncpy(fileBuf, finalW.c_str(), maxChars - 1);
						fileBuf[maxChars - 1] = L'\0';
					}
					ofn.lpstrInitialDir = nullptr;
					continue;
				}
			}
		}
		outPath = finalPath;
		return true;
	}
}

static bool selectFolderDialog(SDL_Window* window, const std::string& initialDir, const std::string& title, std::string& outPath) {
	HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
	if (FAILED(hrInit) && hrInit != RPC_E_CHANGED_MODE) {
		return false;
	}
	bool ok = false;
	IFileOpenDialog* dlg = nullptr;
	HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_IFileOpenDialog, (void**) &dlg);
	if (SUCCEEDED(hr) && dlg) {
		DWORD opts = 0;
		if (SUCCEEDED(dlg->GetOptions(&opts))) {
			dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
		}
		std::wstring titleW = utf8ToWide(title.empty() ? defaultDialogTitle(DIALOG_ANY_FILE, DIALOG_MODE_FOLDER) : title);
		if (!titleW.empty()) {
			dlg->SetTitle(titleW.c_str());
		}
		if (!initialDir.empty()) {
			std::wstring initDirW = utf8ToWide(initialDir);
			IShellItem* initItem = nullptr;
			if (!initDirW.empty() && SUCCEEDED(SHCreateItemFromParsingName(initDirW.c_str(), nullptr, IID_IShellItem, (void**) &initItem)) && initItem) {
				dlg->SetFolder(initItem);
				initItem->Release();
			}
		}
		if (SUCCEEDED(dlg->Show(winOwnerHwnd(window)))) {
			IShellItem* result = nullptr;
			if (SUCCEEDED(dlg->GetResult(&result)) && result) {
				PWSTR pszPath = nullptr;
				if (SUCCEEDED(result->GetDisplayName(SIGDN_FILESYSPATH, &pszPath)) && pszPath) {
					std::string utf8 = wideToUtf8(pszPath);
					CoTaskMemFree(pszPath);
					if (!utf8.empty()) {
						outPath = utf8;
						ok = true;
					}
				}
				result->Release();
			}
		}
		dlg->Release();
	}
	if (SUCCEEDED(hrInit)) {
		CoUninitialize();
	}
	return ok;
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

void requestOpenFile(AppRuntime& app, FileDialogKind kind, const std::string& initialDir, const std::string& title, FilePickCallback onPicked) {
	if (!onPicked) {
		return;
	}
#ifdef _WIN32
	std::string picked;
	if (openFileDialog(app.window, kind, initialDir, title, picked)) {
		onPicked(app, picked);
	}
#elif defined(__ANDROID__)
	(void) initialDir;
	(void) title;
	app.pendingAndroidMode = DIALOG_MODE_OPEN;
	app.pendingAndroidCallback = onPicked;
	androidOpenDocumentPicker((int) kind);
#else
	app.fileBrowser.mode = DIALOG_MODE_OPEN;
	app.fileBrowser.kind = kind;
	app.fileBrowser.popupTitle = title.empty() ? defaultDialogTitle(kind, DIALOG_MODE_OPEN) : title;
	app.fileBrowser.selectedPath.clear();
	app.fileBrowser.saveFilename[0] = '\0';
	app.fileBrowser.pendingOverwritePath.clear();
	app.fileBrowser.saveError.clear();
	app.fileBrowser.saveErrorFor.clear();
	app.fileBrowser.onPicked = onPicked;
	if (!initialDir.empty()) {
		app.fileBrowser.currentDir = initialDir;
	}
	refreshFileBrowserEntries(app.fileBrowser);
	app.fileBrowser.open = true;
	app.fileBrowser.requestPopup = true;
#endif
}

void requestSaveFile(AppRuntime& app, FileDialogKind kind, const std::string& initialDir, const std::string& defaultName, const std::string& title, FilePickCallback onPicked) {
	if (!onPicked) {
		return;
	}
#ifdef _WIN32
	std::string picked;
	if (saveFileDialog(app.window, kind, initialDir, defaultName, title, picked)) {
		onPicked(app, picked);
	}
#elif defined(__ANDROID__)
	(void) initialDir;
	(void) title;
	std::string suggested = ensureFileExtension(defaultName.empty() ? "file" : defaultName, kind);
	app.pendingAndroidMode = DIALOG_MODE_SAVE;
	app.pendingAndroidCallback = onPicked;
	androidOpenCreateDocumentPicker((int) kind, suggested, mimeTypeForKind(kind));
#else
	app.fileBrowser.mode = DIALOG_MODE_SAVE;
	app.fileBrowser.kind = kind;
	app.fileBrowser.popupTitle = title.empty() ? defaultDialogTitle(kind, DIALOG_MODE_SAVE) : title;
	app.fileBrowser.selectedPath.clear();
	snprintf(app.fileBrowser.saveFilename, sizeof(app.fileBrowser.saveFilename), "%s", defaultName.c_str());
	app.fileBrowser.pendingOverwritePath.clear();
	app.fileBrowser.saveError.clear();
	app.fileBrowser.saveErrorFor.clear();
	app.fileBrowser.onPicked = onPicked;
	if (!initialDir.empty()) {
		app.fileBrowser.currentDir = initialDir;
	}
	refreshFileBrowserEntries(app.fileBrowser);
	app.fileBrowser.open = true;
	app.fileBrowser.requestPopup = true;
#endif
}

void requestSelectFolder(AppRuntime& app, const std::string& initialDir, const std::string& title, FilePickCallback onPicked) {
	if (!onPicked) {
		return;
	}
#ifdef _WIN32
	std::string picked;
	if (selectFolderDialog(app.window, initialDir, title, picked)) {
		onPicked(app, picked);
	}
#elif defined(__ANDROID__)
	(void) initialDir;
	(void) title;
	app.pendingAndroidMode = DIALOG_MODE_FOLDER;
	app.pendingAndroidCallback = onPicked;
	androidOpenDocumentTreePicker();
#else
	app.fileBrowser.mode = DIALOG_MODE_FOLDER;
	app.fileBrowser.kind = DIALOG_ANY_FILE;
	app.fileBrowser.popupTitle = title.empty() ? defaultDialogTitle(DIALOG_ANY_FILE, DIALOG_MODE_FOLDER) : title;
	app.fileBrowser.selectedPath.clear();
	app.fileBrowser.saveFilename[0] = '\0';
	app.fileBrowser.pendingOverwritePath.clear();
	app.fileBrowser.saveError.clear();
	app.fileBrowser.saveErrorFor.clear();
	app.fileBrowser.onPicked = onPicked;
	if (!initialDir.empty()) {
		app.fileBrowser.currentDir = initialDir;
	}
	refreshFileBrowserEntries(app.fileBrowser);
	app.fileBrowser.open = true;
	app.fileBrowser.requestPopup = true;
#endif
}

void requestFilePick(AppRuntime& app, FileDialogKind kind, FileTargetKind target, int slotIdx, const std::string& initialDir) {
	requestOpenFile(app, kind, initialDir, std::string(),
	                [target, slotIdx](AppRuntime& a, const std::string& picked) {
		                applyPickedFile(a, target, slotIdx, picked);
	                });
}

#ifndef _WIN32
static void finishFileBrowserPick(AppRuntime& app, const std::string& chosen) {
	FileBrowserState& fb = app.fileBrowser;
	FilePickCallback cb = fb.onPicked;
	fb.onPicked = nullptr;
	fb.pendingOverwritePath.clear();
	fb.saveError.clear();
	fb.saveErrorFor.clear();
	fb.open = false;
	ImGui::CloseCurrentPopup();
	if (cb && !chosen.empty()) {
		cb(app, chosen);
	}
}

void renderFileBrowserModal(AppRuntime& app) {
	FileBrowserState& fb = app.fileBrowser;
	const char* modalTitle = fb.popupTitle.empty() ? "Select File" : fb.popupTitle.c_str();
	if (fb.requestPopup) {
		ImGui::OpenPopup(modalTitle);
		fb.requestPopup = false;
	}
	if (!fb.open) {
		return;
	}
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowSize(ImVec2(std::min(680.0f, vp->WorkSize.x * 0.9f), std::min(480.0f, vp->WorkSize.y * 0.85f)), ImGuiCond_Appearing);
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	if (ImGui::BeginPopupModal(modalTitle, &fb.open, ImGuiWindowFlags_NoCollapse)) {
		if (ImGui::Button("Up")) {
			std::string parent = dirnameOf(fb.currentDir);
			fb.currentDir = parent.empty() ? "/" : parent;
			fb.selectedPath.clear();
			fb.saveError.clear();
			fb.saveErrorFor.clear();
			refreshFileBrowserEntries(fb);
		}
		ImGui::SameLine();
		if (ImGui::Button("Home")) {
			const char* home = getenv("HOME");
			fb.currentDir = (home && home[0]) ? home : "/";
			fb.selectedPath.clear();
			fb.saveError.clear();
			fb.saveErrorFor.clear();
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
					fb.saveError.clear();
					fb.saveErrorFor.clear();
					refreshFileBrowserEntries(fb);
				}
				break;
			}
		}
		if (fb.mode != DIALOG_MODE_FOLDER) {
			ImGui::SameLine();
			if (ImGui::Checkbox("Show All Files", &fb.showAllFiles)) {
				refreshFileBrowserEntries(fb);
			}
		}
		ImGui::TextWrapped("Dir: %s", fb.currentDir.c_str());
		ImGui::Separator();

		std::string trimmedName;
		bool saveNameValid = false;
		std::string saveInlineError;
		if (fb.mode == DIALOG_MODE_SAVE) {
			trimmedName = trimStr(fb.saveFilename);
			saveNameValid = isValidSaveFilename(trimmedName);
			if (!fb.saveError.empty() && trimmedName != fb.saveErrorFor) {
				fb.saveError.clear();
				fb.saveErrorFor.clear();
			}
			if (!trimmedName.empty() && !saveNameValid) {
				saveInlineError = "Invalid file name (cannot contain '/' or '\\' or be '.' / '..').";
			} else if (!fb.saveError.empty()) {
				saveInlineError = fb.saveError;
			}
		}

		const float spacingY = ImGui::GetStyle().ItemSpacing.y;
		float footerHeight = ImGui::GetFrameHeightWithSpacing() + spacingY;
		if (fb.mode == DIALOG_MODE_SAVE) {
			footerHeight = ImGui::GetTextLineHeightWithSpacing()
			             + ImGui::GetFrameHeightWithSpacing() * 2.0f
			             + spacingY;
			if (!saveInlineError.empty()) {
				footerHeight += ImGui::GetTextLineHeightWithSpacing();
			}
		}
		bool requestOverwritePopup = false;

		ImGui::BeginChild("FileList", ImVec2(-1, -footerHeight), ImGuiChildFlags_Border);
		for (size_t i = 0; i < fb.entries.size(); ++i) {
			const FileBrowserEntry& e = fb.entries[i];
			std::string label = (e.isDir ? "[DIR] " : "      ") + e.name;
			bool selected = (fb.selectedPath == e.fullPath);
			if (ImGui::Selectable(label.c_str(), selected, ImGuiSelectableFlags_AllowDoubleClick)) {
				if (e.isDir) {
					bool navActivate = !ImGui::IsMouseClicked(0);
					if (fb.mode != DIALOG_MODE_FOLDER || ImGui::IsMouseDoubleClicked(0) || navActivate) {
						fb.currentDir = e.fullPath;
						fb.selectedPath.clear();
						fb.saveError.clear();
						fb.saveErrorFor.clear();
						refreshFileBrowserEntries(fb);
						break;
					} else {
						fb.selectedPath = e.fullPath;
					}
				} else if (fb.mode == DIALOG_MODE_SAVE) {
					fb.selectedPath = e.fullPath;
					snprintf(fb.saveFilename, sizeof(fb.saveFilename), "%s", e.name.c_str());
					fb.saveError.clear();
					fb.saveErrorFor.clear();
					if (ImGui::IsMouseDoubleClicked(0)) {
						fb.pendingOverwritePath = e.fullPath;
						requestOverwritePopup = true;
						break;
					}
				} else {
					fb.selectedPath = e.fullPath;
					bool navActivate = !ImGui::IsMouseClicked(0);
					if (ImGui::IsMouseDoubleClicked(0) || navActivate) {
						finishFileBrowserPick(app, fb.selectedPath);
						break;
					}
				}
			}
		}
		ImGui::EndChild();

		if (fb.mode == DIALOG_MODE_SAVE) {
			textFieldWithKeys("File Name", "##SaveFileName", fb.saveFilename, sizeof(fb.saveFilename), OSK_TEXT, 128);
			trimmedName = trimStr(fb.saveFilename);
			saveNameValid = isValidSaveFilename(trimmedName);
			if (!saveInlineError.empty()) {
				ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.45f, 1.0f), "%s", saveInlineError.c_str());
			}
			if (!saveNameValid) {
				ImGui::BeginDisabled();
			}
			if (ImGui::Button("Save", ImVec2(110, 0))) {
				std::string base = fb.currentDir;
				if (!base.empty() && base.back() != '/') {
					base += '/';
				}
				std::string full = ensureFileExtension(base + trimmedName, fb.kind);
				struct stat st;
				if (stat(full.c_str(), &st) == 0) {
					if (S_ISDIR(st.st_mode)) {
						fb.saveError = "A folder with that name already exists.";
						fb.saveErrorFor = trimmedName;
					} else {
						fb.pendingOverwritePath = full;
						requestOverwritePopup = true;
					}
				} else {
					finishFileBrowserPick(app, full);
				}
			}
			if (!saveNameValid) {
				ImGui::EndDisabled();
			}
		} else if (fb.mode == DIALOG_MODE_FOLDER) {
			if (ImGui::Button("Select This Folder", ImVec2(160, 0))) {
				finishFileBrowserPick(app, fb.currentDir);
			}
			if (!fb.selectedPath.empty()) {
				ImGui::SameLine();
				if (ImGui::Button("Open Folder", ImVec2(120, 0))) {
					fb.currentDir = fb.selectedPath;
					fb.selectedPath.clear();
					fb.saveError.clear();
					fb.saveErrorFor.clear();
					refreshFileBrowserEntries(fb);
				}
			}
		} else {
			bool canOpen = !fb.selectedPath.empty();
			if (!canOpen) {
				ImGui::BeginDisabled();
			}
			if (ImGui::Button("Select", ImVec2(110, 0))) {
				finishFileBrowserPick(app, fb.selectedPath);
			}
			if (!canOpen) {
				ImGui::EndDisabled();
			}
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel", ImVec2(110, 0))) {
			fb.onPicked = nullptr;
			fb.pendingOverwritePath.clear();
			fb.saveError.clear();
			fb.saveErrorFor.clear();
			fb.open = false;
			ImGui::CloseCurrentPopup();
		}

		if (requestOverwritePopup) {
			ImGui::OpenPopup("Confirm Overwrite");
		}
		bool confirmedOverwrite = false;
		std::string confirmedOverwritePath;
		float confirmMaxW = std::min(520.0f, vp->WorkSize.x * 0.9f);
		ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(280.0f, confirmMaxW), 0.0f),
		                                    ImVec2(confirmMaxW, vp->WorkSize.y * 0.85f));
		ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
		if (ImGui::BeginPopupModal("Confirm Overwrite", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
			ImGui::TextWrapped("File already exists:\n%s\n\nDo you want to replace it?", fb.pendingOverwritePath.c_str());
			ImGui::Separator();
			if (ImGui::Button("Cancel", ImVec2(110, 0))) {
				fb.pendingOverwritePath.clear();
				ImGui::CloseCurrentPopup();
			}
			ImGui::SetItemDefaultFocus();
			ImGui::SameLine();
			if (ImGui::Button("Replace", ImVec2(110, 0))) {
				confirmedOverwritePath = fb.pendingOverwritePath;
				fb.pendingOverwritePath.clear();
				confirmedOverwrite = true;
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
		}
		if (confirmedOverwrite) {
			finishFileBrowserPick(app, confirmedOverwritePath);
		}
		ImGui::EndPopup();
	} else if (!fb.open) {
		fb.onPicked = nullptr;
		fb.pendingOverwritePath.clear();
		fb.saveError.clear();
		fb.saveErrorFor.clear();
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
