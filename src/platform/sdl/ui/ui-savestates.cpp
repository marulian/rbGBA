/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "ui-state.h"

#include <mgba/core/serialize.h>
#include <mgba-util/memory.h>
#include <mgba-util/vfs.h>

#include "imgui.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

namespace rbgba {
namespace ui {

static int saveStateFlags(const AppRuntime& app) {
	return app.settings.saveStateExtdata | SAVESTATE_RTC | SAVESTATE_METADATA;
}

static int loadStateFlags(const AppRuntime& app) {
	return app.settings.loadStateExtdata | SAVESTATE_RTC;
}

static struct VFile* createUndoLoadSnapshot(struct mCore* core) {
	struct VFile* vf = VFileMemChunk(nullptr, 0);
	if (!vf) {
		return nullptr;
	}
	if (!mCoreSaveStateNamed(core, vf, SAVESTATE_ALL)) {
		vf->close(vf);
		return nullptr;
	}
	return vf;
}

static void commitUndoLoadSnapshot(AppRuntime& app, struct VFile* snap) {
	if (app.backupLoadState) {
		app.backupLoadState->close(app.backupLoadState);
		app.backupLoadState = nullptr;
	}
	app.backupLoadState = snap;
}

static bool readAllAndClose(struct VFile* vf, std::vector<uint8_t>& out) {
	out.clear();
	if (!vf) {
		return false;
	}
	bool ok = false;
	ssize_t sz = vf->size(vf);
	if (sz > 0) {
		out.resize((size_t) sz);
		ssize_t rd = vf->read(vf, out.data(), (size_t) sz);
		if (rd == sz) {
			ok = true;
		} else {
			out.clear();
		}
	}
	vf->close(vf);
	return ok;
}

void clearSavestateUndoBuffers(AppRuntime& app) {
	if (app.backupLoadState) {
		app.backupLoadState->close(app.backupLoadState);
		app.backupLoadState = nullptr;
	}
	app.backupSaveBytes.clear();
	app.backupSaveSlot = 0;
	app.backupSavePath.clear();
}

bool canUndoLoadState(const AppRuntime& app) {
	return app.state == SESSION_RUNNING && app.core && !app.isNetplay && app.backupLoadState != nullptr;
}

bool canUndoSaveState(const AppRuntime& app) {
	return app.state == SESSION_RUNNING && app.core && !app.isNetplay && !app.backupSaveBytes.empty() &&
	       (app.backupSaveSlot > 0 || !app.backupSavePath.empty());
}

bool saveStateSlot(AppRuntime& app, int slot) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl) {
		return false;
	}
	if (slot < 1 || slot > 9) {
		return false;
	}

	std::vector<uint8_t> prevBytes;
	mCoreThreadInterrupt(&app.thread);
	readAllAndClose(mCoreGetState(app.core, slot, false), prevBytes);
	bool ok = mCoreSaveState(app.core, slot, saveStateFlags(app));
	mCoreThreadContinue(&app.thread);

	if (ok) {
		app.lastStateSlot = slot;
		app.backupSaveBytes.swap(prevBytes);
		app.backupSaveSlot = app.backupSaveBytes.empty() ? 0 : slot;
		app.backupSavePath.clear();
	}

	char msg[64];
	snprintf(msg, sizeof(msg), ok ? "Saved state slot %d" : "Failed to save state slot %d", slot);
	showOsdToast(app, msg, !ok);
	return ok;
}

bool loadStateSlot(AppRuntime& app, int slot) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl) {
		return false;
	}
	if (slot < 1 || slot > 9) {
		return false;
	}

	mCoreThreadInterrupt(&app.thread);
	struct VFile* stateVf = mCoreGetState(app.core, slot, false);
	if (!stateVf) {
		mCoreThreadContinue(&app.thread);
		char msg[64];
		snprintf(msg, sizeof(msg), "No save state in slot %d", slot);
		showOsdToast(app, msg, true);
		return false;
	}
	struct VFile* snap = createUndoLoadSnapshot(app.core);
	bool ok = mCoreLoadStateNamed(app.core, stateVf, loadStateFlags(app));
	stateVf->close(stateVf);
	if (ok) {
		commitUndoLoadSnapshot(app, snap);
		app.lastStateSlot = slot;
		mCoreThreadRunAheadMarkDirty(&app.thread);
		app.forceFrameRefresh = true;
		app.hasPrevUploadFrame = false;
		app.selectedCheatSet = -1;
		app.cheatRenameBuf[0] = '\0';
	} else if (snap) {
		snap->close(snap);
	}
	mCoreThreadContinue(&app.thread);
	if (ok) {
		mCoreThreadClearCrashed(&app.thread);
	}

	char msg[64];
	snprintf(msg, sizeof(msg), ok ? "Loaded state slot %d" : "Failed to load state slot %d", slot);
	showOsdToast(app, msg, !ok);
	return ok;
}

bool saveStateToFile(AppRuntime& app, const std::string& path) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl || path.empty()) {
		return false;
	}

	std::vector<uint8_t> prevBytes;
	mCoreThreadInterrupt(&app.thread);
	readAllAndClose(VFileOpen(path.c_str(), O_RDONLY), prevBytes);
	struct VFile* vf = VFileOpen(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
	bool ok = false;
	if (vf) {
		ok = mCoreSaveStateNamed(app.core, vf, saveStateFlags(app));
		vf->close(vf);
	}
	mCoreThreadContinue(&app.thread);

	if (ok) {
		app.backupSaveBytes.swap(prevBytes);
		app.backupSaveSlot = 0;
		app.backupSavePath = app.backupSaveBytes.empty() ? std::string() : path;
	}

	showOsdToast(app, ok ? ("Saved state: " + basenameOf(path)) : ("Failed to save state: " + basenameOf(path)), !ok);
	return ok;
}

bool loadStateFromFile(AppRuntime& app, const std::string& path) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl || path.empty()) {
		return false;
	}
	struct VFile* vf = VFileOpen(path.c_str(), O_RDONLY);
	if (!vf) {
		showOsdToast(app, "Failed to open state file: " + basenameOf(path), true);
		return false;
	}

	mCoreThreadInterrupt(&app.thread);
	struct VFile* snap = createUndoLoadSnapshot(app.core);
	bool ok = mCoreLoadStateNamed(app.core, vf, loadStateFlags(app));
	vf->close(vf);
	if (ok) {
		commitUndoLoadSnapshot(app, snap);
		mCoreThreadRunAheadMarkDirty(&app.thread);
		app.forceFrameRefresh = true;
		app.hasPrevUploadFrame = false;
		app.selectedCheatSet = -1;
		app.cheatRenameBuf[0] = '\0';
	} else if (snap) {
		snap->close(snap);
	}
	mCoreThreadContinue(&app.thread);
	if (ok) {
		mCoreThreadClearCrashed(&app.thread);
	}

	showOsdToast(app, ok ? ("Loaded state: " + basenameOf(path)) : ("Invalid state file: " + basenameOf(path)), !ok);
	return ok;
}

bool undoLoadState(AppRuntime& app) {
	if (!canUndoLoadState(app) || !app.thread.impl) {
		showOsdToast(app, "Nothing to undo", true);
		return false;
	}
	mCoreThreadClearCrashed(&app.thread);

	mCoreThreadInterrupt(&app.thread);
	app.backupLoadState->seek(app.backupLoadState, 0, SEEK_SET);
	bool ok = mCoreLoadStateNamed(app.core, app.backupLoadState, loadStateFlags(app));
	app.backupLoadState->close(app.backupLoadState);
	app.backupLoadState = nullptr;
	if (ok) {
		mCoreThreadRunAheadMarkDirty(&app.thread);
		app.forceFrameRefresh = true;
		app.hasPrevUploadFrame = false;
		app.selectedCheatSet = -1;
		app.cheatRenameBuf[0] = '\0';
	}
	mCoreThreadContinue(&app.thread);

	showOsdToast(app, ok ? "Undid load state" : "Failed to undo load state", !ok);
	return ok;
}

bool undoSaveState(AppRuntime& app) {
	if (!canUndoSaveState(app) || !app.thread.impl) {
		showOsdToast(app, "Nothing to undo", true);
		return false;
	}

	mCoreThreadInterrupt(&app.thread);
	struct VFile* vf = (app.backupSaveSlot > 0)
	    ? mCoreGetState(app.core, app.backupSaveSlot, true)
	    : VFileOpen(app.backupSavePath.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
	bool ok = false;
	if (vf) {
		ssize_t wr = vf->write(vf, app.backupSaveBytes.data(), app.backupSaveBytes.size());
		ok = (wr == (ssize_t) app.backupSaveBytes.size());
		vf->close(vf);
	}
	app.backupSaveBytes.clear();
	app.backupSaveSlot = 0;
	app.backupSavePath.clear();
	mCoreThreadContinue(&app.thread);

	showOsdToast(app, ok ? "Undid save state" : "Failed to undo save state", !ok);
	return ok;
}

struct ExtractedSlotPixels {
	int status = 0;
	int w = 0;
	int h = 0;
	std::vector<uint32_t> rgba;
	std::string timestamp;
};

static std::string formatExtdataTime(uint64_t usec) {
	time_t secs = (time_t) (usec / 1000000ULL);
	struct tm* local = localtime(&secs);
	if (!local) {
		return std::string();
	}
	char buf[48];
	if (strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", local) == 0) {
		return std::string();
	}
	return std::string(buf);
}

void destroySavestatePickerTextures(AppRuntime& app) {
	for (int i = 0; i < 9; ++i) {
		SavestateSlotPreview& p = app.statePicker.slots[i];
		if (p.tex) {
			glDeleteTextures(1, &p.tex);
			p.tex = 0;
		}
		p.texW = 0;
		p.texH = 0;
		p.status = 0;
		p.timestamp.clear();
	}
}

static void populateSavestatePickerSlots(AppRuntime& app) {
	destroySavestatePickerTextures(app);
	if (!app.core || !app.thread.impl) {
		return;
	}

	ExtractedSlotPixels extracted[9];

	mCoreThreadInterrupt(&app.thread);
	unsigned baseW = app.gameW ? app.gameW : 240;
	unsigned baseH = app.gameH ? app.gameH : 160;
	size_t stateBytes = app.core->stateSize(app.core);

	for (int i = 0; i < 9; ++i) {
		int slot = i + 1;
		struct VFile* vf = mCoreGetState(app.core, slot, false);
		if (!vf) {
			extracted[i].status = 0;
			continue;
		}
		struct mStateExtdata extdata;
		mStateExtdataInit(&extdata);
		void* state = mCoreExtractState(app.core, vf, &extdata);
		vf->close(vf);
		if (!state) {
			extracted[i].status = 2;
			mStateExtdataDeinit(&extdata);
			continue;
		}

		extracted[i].status = 1;
		struct mStateExtdataItem item;
		if (mStateExtdataGet(&extdata, EXTDATA_META_TIME, &item) && item.size == (int32_t) sizeof(uint64_t)) {
			uint64_t usec = 0;
			LOAD_64LE(usec, 0, item.data);
			if (usec > 0) {
				extracted[i].timestamp = formatExtdataTime(usec);
			}
		}

		if (mStateExtdataGet(&extdata, EXTDATA_SCREENSHOT, &item) && item.data) {
			unsigned w = baseW;
			unsigned h = baseH;
			struct mStateExtdataItem dims;
			if (mStateExtdataGet(&extdata, EXTDATA_SCREENSHOT_DIMENSIONS, &dims) && dims.size == (int32_t) sizeof(uint16_t[2])) {
				const uint16_t* wh = (const uint16_t*) dims.data;
				if (wh[0] > 0 && wh[1] > 0) {
					w = wh[0];
					h = wh[1];
				}
			}
			if (item.size > 0 && w <= 0x4000 && h <= 0x4000 &&
			    (size_t) item.size >= (size_t) w * (size_t) h * sizeof(mColor)) {
				extracted[i].w = (int) w;
				extracted[i].h = (int) h;
				extracted[i].rgba.resize((size_t) w * h);
				const mColor* src = (const mColor*) item.data;
				for (size_t px = 0; px < (size_t) w * h; ++px) {
#ifdef COLOR_16_BIT
					uint32_t c = src[px];
					uint32_t r = M_R8(c);
					uint32_t g = M_G8(c);
					uint32_t b = M_B8(c);
					extracted[i].rgba[px] = 0xFF000000u | (b << 16) | (g << 8) | r;
#else
					extracted[i].rgba[px] = (uint32_t) src[px] | 0xFF000000u;
#endif
				}
			}
		}

		mStateExtdataDeinit(&extdata);
		mappedMemoryFree(state, stateBytes);
	}
	mCoreThreadContinue(&app.thread);

	// Upload preview textures on the main GL thread
	for (int i = 0; i < 9; ++i) {
		SavestateSlotPreview& dst = app.statePicker.slots[i];
		dst.status = extracted[i].status;
		dst.timestamp = extracted[i].timestamp;
		if (extracted[i].status == 1 && !extracted[i].rgba.empty() && extracted[i].w > 0 && extracted[i].h > 0) {
			glGenTextures(1, &dst.tex);
			glBindTexture(GL_TEXTURE_2D, dst.tex);
#ifdef GL_CLAMP_TO_EDGE
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
#else
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
#endif
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, extracted[i].w, extracted[i].h, 0,
			             GL_RGBA, GL_UNSIGNED_BYTE, extracted[i].rgba.data());
			dst.texW = extracted[i].w;
			dst.texH = extracted[i].h;
		}
	}
}

void openSavestatePicker(AppRuntime& app, bool saveMode) {
	if (app.state != SESSION_RUNNING || !app.core || app.isNetplay || !app.thread.impl) {
		return;
	}
	setFastForwardHeld(app, false);
	setRewindingHeld(app, false);

	if (!mCoreThreadIsPaused(&app.thread)) {
		mCoreThreadPause(&app.thread);
		app.statePicker.pausedByPicker = true;
	} else {
		app.statePicker.pausedByPicker = false;
	}

	populateSavestatePickerSlots(app);
	app.statePicker.saveMode = saveMode;
	app.statePicker.open = true;
	app.statePicker.requestPopup = true;
}

void closeSavestatePicker(AppRuntime& app) {
	destroySavestatePickerTextures(app);
	app.statePicker.open = false;
	app.statePicker.requestPopup = false;
	if (app.statePicker.pausedByPicker) {
		app.statePicker.pausedByPicker = false;
		if (app.state == SESSION_RUNNING && app.thread.impl) {
			mCoreThreadUnpause(&app.thread);
		}
	}
}

void renderSavestatePickerModal(AppRuntime& app) {
	SavestatePickerState& sp = app.statePicker;
	const char* title = sp.saveMode ? "Save State (Select Slot)" : "Load State (Select Slot)";
	bool justOpened = false;
	if (sp.requestPopup) {
		ImGui::OpenPopup(title);
		sp.requestPopup = false;
		justOpened = true;
	}
	if (!sp.open) {
		return;
	}

	const ImGuiViewport* vp = ImGui::GetMainViewport();
	float winW = std::min(760.0f, vp->WorkSize.x * 0.92f);
	float winH = std::min(580.0f, vp->WorkSize.y * 0.90f);
	ImGui::SetNextWindowSize(ImVec2(winW, winH), ImGuiCond_Appearing);
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));

	bool modalOpen = sp.open;
	if (ImGui::BeginPopupModal(title, &modalOpen, ImGuiWindowFlags_NoCollapse)) {
		int triggeredSlot = 0;

		if (!modalOpen || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
			closeSavestatePicker(app);
			ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
			return;
		}
		for (int i = 0; i < 9; ++i) {
			ImGuiKey rowKey = (ImGuiKey) (ImGuiKey_1 + i);
			ImGuiKey padKey = (ImGuiKey) (ImGuiKey_Keypad1 + i);
			if (ImGui::IsKeyPressed(rowKey, false) || ImGui::IsKeyPressed(padKey, false)) {
				if (sp.saveMode || sp.slots[i].status == 1) {
					triggeredSlot = i + 1;
				}
				break;
			}
		}

		float footerH = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
		float gridAvailH = std::max(200.0f, ImGui::GetContentRegionAvail().y - footerH);
		float cellH = std::max(90.0f, (gridAvailH - ImGui::GetStyle().ItemSpacing.y * 2.0f) / 3.0f);

		if (ImGui::BeginTable("SavestateGrid", 3, ImGuiTableFlags_SizingStretchSame)) {
			for (int i = 0; i < 9; ++i) {
				if (i % 3 == 0) {
					ImGui::TableNextRow();
				}
				ImGui::TableNextColumn();
				const SavestateSlotPreview& slot = sp.slots[i];
				bool canTrigger = sp.saveMode || (slot.status == 1);

				ImGui::PushID(i);
				ImGui::BeginChild("SlotCard", ImVec2(-1.0f, cellH), ImGuiChildFlags_Border);

				char hdr[32];
				snprintf(hdr, sizeof(hdr), "Slot %d", i + 1);
				if (app.lastStateSlot == (i + 1)) {
					ImGui::TextColored(ImVec4(0.45f, 0.78f, 1.0f, 1.0f), "%s *", hdr);
				} else {
					ImGui::TextUnformatted(hdr);
				}
				if (!slot.timestamp.empty()) {
					ImGui::SameLine();
					ImGui::TextDisabled("%s", slot.timestamp.c_str());
				}

				float btnH = ImGui::GetFrameHeightWithSpacing();
				ImVec2 thumbAvail = ImGui::GetContentRegionAvail();
				float thumbH = std::max(36.0f, thumbAvail.y - btnH);

				if (slot.tex && slot.texW > 0 && slot.texH > 0) {
					float scale = std::min(thumbAvail.x / (float) slot.texW, thumbH / (float) slot.texH);
					float drawW = (float) slot.texW * scale;
					float drawH = (float) slot.texH * scale;
					float padX = std::max(0.0f, (thumbAvail.x - drawW) * 0.5f);
					float padY = std::max(0.0f, (thumbH - drawH) * 0.5f);
					ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + padX, ImGui::GetCursorPosY() + padY));
					ImGui::Image((ImTextureID) (intptr_t) slot.tex, ImVec2(drawW, drawH));
				} else {
					const char* placeholder = (slot.status == 2) ? "Corrupted" : ((slot.status == 1) ? "No Preview" : "Empty");
					ImVec2 textSz = ImGui::CalcTextSize(placeholder);
					ImGui::SetCursorPos(ImVec2(
					    ImGui::GetCursorPosX() + std::max(0.0f, (thumbAvail.x - textSz.x) * 0.5f),
					    ImGui::GetCursorPosY() + std::max(0.0f, (thumbH - textSz.y) * 0.5f)));
					ImGui::TextDisabled("%s", placeholder);
				}

				ImGui::SetCursorPosY(cellH - btnH - ImGui::GetStyle().WindowPadding.y * 0.5f);
				if (!canTrigger) {
					ImGui::BeginDisabled();
				}
				if (ImGui::Button(sp.saveMode ? "Save Here" : "Load Slot", ImVec2(-1.0f, 0.0f))) {
					triggeredSlot = i + 1;
				}
				if (!canTrigger) {
					ImGui::EndDisabled();
				}

				ImGui::EndChild();
				ImGui::PopID();
			}
			ImGui::EndTable();
		}

		if (ImGui::Button(sp.saveMode ? "Save to File..." : "Load from File...", ImVec2(150.0f, 0.0f))) {
			bool saveMode = sp.saveMode;
			closeSavestatePicker(app);
			ImGui::CloseCurrentPopup();
			if (saveMode) {
				std::string defName = app.activeRomName.empty() ? "state.state" : (app.activeRomName + ".state");
				requestSaveFile(app, DIALOG_SAVESTATE, app.settings.lastRomDir, defName, "Save State File",
				                [](AppRuntime& a, const std::string& p) { saveStateToFile(a, p); });
			} else {
				requestOpenFile(app, DIALOG_SAVESTATE, app.settings.lastRomDir, "Load State File",
				                [](AppRuntime& a, const std::string& p) { loadStateFromFile(a, p); });
			}
			ImGui::EndPopup();
			return;
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel", ImVec2(110.0f, 0.0f))) {
			closeSavestatePicker(app);
			ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
			return;
		}

		if (triggeredSlot >= 1 && triggeredSlot <= 9) {
			bool saveMode = sp.saveMode;
			if (saveMode) {
				saveStateSlot(app, triggeredSlot);
			} else {
				loadStateSlot(app, triggeredSlot);
			}
			closeSavestatePicker(app);
			ImGui::CloseCurrentPopup();
		}

		ImGui::EndPopup();
	} else if (sp.open && !justOpened) {
		closeSavestatePicker(app);
	}
}

} // namespace ui
} // namespace rbgba
