/* Copyright (c) 2013-2026 Jeffrey Pfau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "ui-state.h"

#include <mgba/core/config.h>
#include <mgba/core/log.h>
#include <mgba-util/configuration.h>
#include <mgba-util/formatting.h>
#include <mgba-util/vfs.h>

#include "imgui.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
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

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace rbgba {
namespace ui {

#if defined(BUILD_GLES2) || defined(BUILD_GLES3) || defined(USE_EPOXY)

static std::string toLowerCopy(const std::string& s) {
	std::string out = s;
	for (size_t i = 0; i < out.size(); ++i) {
		out[i] = (char) tolower((unsigned char) out[i]);
	}
	return out;
}

static bool endsWithInsensitive(const std::string& str, const std::string& suffix) {
	if (str.size() < suffix.size()) {
		return false;
	}
	return toLowerCopy(str.substr(str.size() - suffix.size())) == toLowerCopy(suffix);
}

static std::string joinPath(const std::string& base, const std::string& child) {
	if (base.empty()) {
		return child;
	}
	if (base.back() == '/' || base.back() == '\\') {
		return base + child;
	}
	return base + PATH_SEP + child;
}

static std::string shaderStemKey(const std::string& path) {
	std::string base = basenameOf(path);
	if (endsWithInsensitive(base, ".shader")) {
		base = base.substr(0, base.size() - 7);
	} else if (endsWithInsensitive(base, ".zip")) {
		base = base.substr(0, base.size() - 4);
	}
	return base;
}

#ifdef _WIN32
static std::wstring utf8ToWide(const std::string& utf8) {
	if (utf8.empty()) {
		return std::wstring();
	}
	int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int) utf8.size(), nullptr, 0);
	if (len <= 0) {
		return std::wstring();
	}
	std::wstring out((size_t) len, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int) utf8.size(), &out[0], len);
	return out;
}

static std::string wideToUtf8(const wchar_t* wide) {
	if (!wide || !wide[0]) {
		return std::string();
	}
	int len = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
	if (len <= 1) {
		return std::string();
	}
	std::string out((size_t) (len - 1), '\0');
	WideCharToMultiByte(CP_UTF8, 0, wide, -1, &out[0], len, nullptr, nullptr);
	return out;
}
#endif

static std::string stripTrailingSlashes(std::string p) {
	while (!p.empty() && (p.back() == '/' || p.back() == '\\')) {
		if (p.size() == 1) {
			break;
		}
#ifdef _WIN32
		if (p.size() == 3 && p[1] == ':') {
			break;
		}
#endif
		p.pop_back();
	}
	return p;
}

static std::string parentDirOf(const std::string& path) {
	std::string clean = stripTrailingSlashes(path);
	if (clean.empty() || clean == "/") {
		return std::string();
	}
#ifdef _WIN32
	if (clean.size() == 3 && clean[1] == ':' && (clean[2] == '\\' || clean[2] == '/')) {
		return std::string();
	}
#endif
	size_t pos = clean.find_last_of("/\\");
	if (pos == std::string::npos) {
		return std::string();
	}
	if (pos == 0) {
		return "/";
	}
#ifdef _WIN32
	if (pos == 2 && clean[1] == ':') {
		return clean.substr(0, 3);
	}
#endif
	return clean.substr(0, pos);
}

static bool pathExistsDirOrFile(const std::string& path) {
#ifdef _WIN32
	std::wstring wpath = utf8ToWide(path);
	if (wpath.empty()) {
		return false;
	}
	DWORD attr = GetFileAttributesW(wpath.c_str());
	return attr != INVALID_FILE_ATTRIBUTES;
#else
	struct stat st;
	return stat(path.c_str(), &st) == 0;
#endif
}

static std::string normalizePathForCompare(const std::string& p) {
	std::string out = p;
	for (size_t i = 0; i < out.size(); ++i) {
		if (out[i] == '\\') {
			out[i] = '/';
		}
#ifdef _WIN32
		out[i] = (char) tolower((unsigned char) out[i]);
#endif
	}
	while (out.size() > 1 && out.back() == '/') {
		out.pop_back();
	}
	return out;
}

struct ShaderSearchDir {
	std::string path;
	bool isUserDir;
};

static std::vector<ShaderSearchDir> getShaderSearchDirs() {
	std::vector<ShaderSearchDir> out;
	std::vector<std::string> seen;

	auto addDir = [&out, &seen](const std::string& dir, bool isUser) {
		if (dir.empty() || !pathExistsDirOrFile(dir)) {
			return;
		}
		std::string norm = normalizePathForCompare(dir);
		for (size_t i = 0; i < seen.size(); ++i) {
			if (seen[i] == norm) {
				return;
			}
		}
		seen.push_back(norm);
		ShaderSearchDir entry;
		entry.path = dir;
		entry.isUserDir = isUser;
		out.push_back(entry);
	};

	// User config shaders directory (<configDir>/shaders)
	{
		char cfgDir[PATH_MAX] = {0};
		const char* dataDir = getenv("RBGBA_DATA_DIR");
		if (dataDir && dataDir[0] != '\0') {
			snprintf(cfgDir, sizeof(cfgDir), "%s", dataDir);
		} else {
			mCoreConfigDirectory(cfgDir, sizeof(cfgDir));
		}
		if (cfgDir[0] != '\0') {
			addDir(joinPath(cfgDir, "shaders"), true);
		}
	}

#ifdef __ANDROID__
	const char* internalPath = SDL_AndroidGetInternalStoragePath();
	if (internalPath && internalPath[0] != '\0') {
		addDir(joinPath(internalPath, "shaders"), false);
	}
#endif

	char* basePath = SDL_GetBasePath();
	if (basePath) {
		std::string cleanBase = stripTrailingSlashes(std::string(basePath));
		SDL_free(basePath);
		addDir(joinPath(cleanBase, "shaders"), false);
		std::string parent1 = parentDirOf(cleanBase);
		if (!parent1.empty()) {
			addDir(joinPath(joinPath(joinPath(parent1, "share"), "rbGBA"), "shaders"), false);
			addDir(joinPath(joinPath(parent1, "res"), "shaders"), false);
			std::string parent2 = parentDirOf(parent1);
			if (!parent2.empty()) {
				addDir(joinPath(joinPath(parent2, "res"), "shaders"), false);
			}
		}
	}

	addDir("shaders", false);
	addDir(joinPath("res", "shaders"), false);

	return out;
}

static void unbindTransientGlState(bool hasVao) {
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glUseProgram(0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
#ifdef BUILD_GLES3
	if (hasVao) {
		glBindVertexArray(0);
	}
#else
	(void) hasVao;
#endif
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, 0);
}

static bool contextSupportsVao() {
#ifdef BUILD_GLES3
	const GLubyte* version = glGetString(GL_VERSION);
	if (!version) {
		return false;
	}
	bool isGLES = strncmp((const char*) version, "OpenGL ES ", strlen("OpenGL ES ")) == 0;
	bool isGLES3 = strncmp((const char*) version, "OpenGL ES 3.", strlen("OpenGL ES 3.")) == 0;
	if ((isGLES && isGLES3) || (!isGLES && version[0] >= '3')) {
		return true;
	}
	if (!isGLES) {
		const GLubyte* ext = glGetString(GL_EXTENSIONS);
		if (ext && strstr((const char*) ext, "_vertex_array_object") != nullptr) {
			return true;
		}
	}
#endif
	return false;
}

static bool validateShaderObject(const struct mGLES2Shader* shader, std::string& errOut) {
	if (!shader || !shader->program) {
		errOut = "Shader program failed to create.";
		return false;
	}
	GLint status = GL_FALSE;
	if (shader->vertexShader) {
		glGetShaderiv(shader->vertexShader, GL_COMPILE_STATUS, &status);
		if (status != GL_TRUE) {
			char log[512] = {0};
			glGetShaderInfoLog(shader->vertexShader, sizeof(log) - 1, nullptr, log);
			errOut = log[0] ? std::string("Vertex shader error: ") + log : "Vertex shader failed to compile.";
			return false;
		}
	}
	if (shader->fragmentShader) {
		glGetShaderiv(shader->fragmentShader, GL_COMPILE_STATUS, &status);
		if (status != GL_TRUE) {
			char log[512] = {0};
			glGetShaderInfoLog(shader->fragmentShader, sizeof(log) - 1, nullptr, log);
			errOut = log[0] ? std::string("Fragment shader error: ") + log : "Fragment shader failed to compile.";
			return false;
		}
	}
	glGetProgramiv(shader->program, GL_LINK_STATUS, &status);
	if (status != GL_TRUE) {
		char log[512] = {0};
		glGetProgramInfoLog(shader->program, sizeof(log) - 1, nullptr, log);
		errOut = log[0] ? std::string("Shader link error: ") + log : "Shader program failed to link.";
		return false;
	}
	if (!shader->fbo || !shader->tex) {
		errOut = "Shader framebuffer/texture allocation failed.";
		return false;
	}
	glBindFramebuffer(GL_FRAMEBUFFER, shader->fbo);
	GLenum fbStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	if (fbStatus != GL_FRAMEBUFFER_COMPLETE) {
		char msg[96];
		snprintf(msg, sizeof(msg), "Shader framebuffer incomplete (0x%04X).", (unsigned) fbStatus);
		errOut = msg;
		return false;
	}
	return true;
}

static bool parseFloatLocaleSafe(const char* str, float* out) {
	if (!str || !str[0]) {
		return false;
	}
	char* end = nullptr;
	float v = strtof_u(str, &end);
	if (!end || *end != '\0') {
		return false;
	}
	*out = v;
	return true;
}

static std::string formatFloatDot(float v) {
	char buf[64];
	snprintf(buf, sizeof(buf), "%.6g", v);
	for (size_t i = 0; buf[i] != '\0'; ++i) {
		if (buf[i] == ',') {
			buf[i] = '.';
		}
	}
	return std::string(buf);
}

static void loadUniformValueFromConfig(const struct Configuration* cfg, const std::string& section, const char* name, GLenum type, union mGLES2UniformValue* val) {
	if (!cfg || !name) {
		return;
	}
	auto readFloatKey = [&](const std::string& key, float& target) {
		const char* v = ConfigurationGetValue(cfg, section.c_str(), key.c_str());
		float parsed = 0.0f;
		if (parseFloatLocaleSafe(v, &parsed)) {
			target = parsed;
		}
	};
	auto readIntKey = [&](const std::string& key, GLint& target) {
		const char* v = ConfigurationGetValue(cfg, section.c_str(), key.c_str());
		if (v && v[0]) {
			char* end = nullptr;
			long parsed = strtol(v, &end, 10);
			if (end && *end == '\0') {
				target = (GLint) parsed;
			}
		}
	};
	auto readBoolKey = [&](const std::string& key, GLboolean& target) {
		const char* v = ConfigurationGetValue(cfg, section.c_str(), key.c_str());
		if (v && v[0]) {
			if (strcmp(v, "true") == 0) {
				target = GL_TRUE;
			} else if (strcmp(v, "false") == 0) {
				target = GL_FALSE;
			} else {
				target = (atoi(v) != 0) ? GL_TRUE : GL_FALSE;
			}
		}
	};

	std::string base(name);
	switch (type) {
	case GL_FLOAT:
		readFloatKey(base, val->f);
		break;
	case GL_FLOAT_VEC2:
		readFloatKey(base + "[0]", val->fvec2[0]);
		readFloatKey(base + "[1]", val->fvec2[1]);
		break;
	case GL_FLOAT_VEC3:
		readFloatKey(base + "[0]", val->fvec3[0]);
		readFloatKey(base + "[1]", val->fvec3[1]);
		readFloatKey(base + "[2]", val->fvec3[2]);
		break;
	case GL_FLOAT_VEC4:
		readFloatKey(base + "[0]", val->fvec4[0]);
		readFloatKey(base + "[1]", val->fvec4[1]);
		readFloatKey(base + "[2]", val->fvec4[2]);
		readFloatKey(base + "[3]", val->fvec4[3]);
		break;
	case GL_FLOAT_MAT2:
		for (int r = 0; r < 2; ++r) {
			for (int c = 0; c < 2; ++c) {
				char k[128];
				snprintf(k, sizeof(k), "%s[%d,%d]", name, r, c);
				readFloatKey(k, val->fmat2x2[r * 2 + c]);
			}
		}
		break;
	case GL_FLOAT_MAT3:
		for (int r = 0; r < 3; ++r) {
			for (int c = 0; c < 3; ++c) {
				char k[128];
				snprintf(k, sizeof(k), "%s[%d,%d]", name, r, c);
				readFloatKey(k, val->fmat3x3[r * 3 + c]);
			}
		}
		break;
	case GL_FLOAT_MAT4:
		for (int r = 0; r < 4; ++r) {
			for (int c = 0; c < 4; ++c) {
				char k[128];
				snprintf(k, sizeof(k), "%s[%d,%d]", name, r, c);
				readFloatKey(k, val->fmat4x4[r * 4 + c]);
			}
		}
		break;
	case GL_INT:
		readIntKey(base, val->i);
		break;
	case GL_INT_VEC2:
		readIntKey(base + "[0]", val->ivec2[0]);
		readIntKey(base + "[1]", val->ivec2[1]);
		break;
	case GL_INT_VEC3:
		readIntKey(base + "[0]", val->ivec3[0]);
		readIntKey(base + "[1]", val->ivec3[1]);
		readIntKey(base + "[2]", val->ivec3[2]);
		break;
	case GL_INT_VEC4:
		readIntKey(base + "[0]", val->ivec4[0]);
		readIntKey(base + "[1]", val->ivec4[1]);
		readIntKey(base + "[2]", val->ivec4[2]);
		readIntKey(base + "[3]", val->ivec4[3]);
		break;
	case GL_BOOL:
		readBoolKey(base, val->b);
		break;
	case GL_BOOL_VEC2:
		readBoolKey(base + "[0]", val->bvec2[0]);
		readBoolKey(base + "[1]", val->bvec2[1]);
		break;
	case GL_BOOL_VEC3:
		readBoolKey(base + "[0]", val->bvec3[0]);
		readBoolKey(base + "[1]", val->bvec3[1]);
		readBoolKey(base + "[2]", val->bvec3[2]);
		break;
	case GL_BOOL_VEC4:
		readBoolKey(base + "[0]", val->bvec4[0]);
		readBoolKey(base + "[1]", val->bvec4[1]);
		readBoolKey(base + "[2]", val->bvec4[2]);
		readBoolKey(base + "[3]", val->bvec4[3]);
		break;
	default:
		break;
	}
}

static void saveUniformValueToConfig(struct Configuration* cfg, const std::string& section, const char* name, GLenum type, const union mGLES2UniformValue* val) {
	if (!cfg || !name) {
		return;
	}
	auto writeFloatKey = [&](const std::string& key, float v) {
		ConfigurationSetValue(cfg, section.c_str(), key.c_str(), formatFloatDot(v).c_str());
	};
	auto writeIntKey = [&](const std::string& key, GLint v) {
		ConfigurationSetIntValue(cfg, section.c_str(), key.c_str(), (int) v);
	};
	auto writeBoolKey = [&](const std::string& key, GLboolean v) {
		ConfigurationSetIntValue(cfg, section.c_str(), key.c_str(), v ? 1 : 0);
	};

	std::string base(name);
	switch (type) {
	case GL_FLOAT:
		writeFloatKey(base, val->f);
		break;
	case GL_FLOAT_VEC2:
		writeFloatKey(base + "[0]", val->fvec2[0]);
		writeFloatKey(base + "[1]", val->fvec2[1]);
		break;
	case GL_FLOAT_VEC3:
		writeFloatKey(base + "[0]", val->fvec3[0]);
		writeFloatKey(base + "[1]", val->fvec3[1]);
		writeFloatKey(base + "[2]", val->fvec3[2]);
		break;
	case GL_FLOAT_VEC4:
		writeFloatKey(base + "[0]", val->fvec4[0]);
		writeFloatKey(base + "[1]", val->fvec4[1]);
		writeFloatKey(base + "[2]", val->fvec4[2]);
		writeFloatKey(base + "[3]", val->fvec4[3]);
		break;
	case GL_FLOAT_MAT2:
		for (int r = 0; r < 2; ++r) {
			for (int c = 0; c < 2; ++c) {
				char k[128];
				snprintf(k, sizeof(k), "%s[%d,%d]", name, r, c);
				writeFloatKey(k, val->fmat2x2[r * 2 + c]);
			}
		}
		break;
	case GL_FLOAT_MAT3:
		for (int r = 0; r < 3; ++r) {
			for (int c = 0; c < 3; ++c) {
				char k[128];
				snprintf(k, sizeof(k), "%s[%d,%d]", name, r, c);
				writeFloatKey(k, val->fmat3x3[r * 3 + c]);
			}
		}
		break;
	case GL_FLOAT_MAT4:
		for (int r = 0; r < 4; ++r) {
			for (int c = 0; c < 4; ++c) {
				char k[128];
				snprintf(k, sizeof(k), "%s[%d,%d]", name, r, c);
				writeFloatKey(k, val->fmat4x4[r * 4 + c]);
			}
		}
		break;
	case GL_INT:
		writeIntKey(base, val->i);
		break;
	case GL_INT_VEC2:
		writeIntKey(base + "[0]", val->ivec2[0]);
		writeIntKey(base + "[1]", val->ivec2[1]);
		break;
	case GL_INT_VEC3:
		writeIntKey(base + "[0]", val->ivec3[0]);
		writeIntKey(base + "[1]", val->ivec3[1]);
		writeIntKey(base + "[2]", val->ivec3[2]);
		break;
	case GL_INT_VEC4:
		writeIntKey(base + "[0]", val->ivec4[0]);
		writeIntKey(base + "[1]", val->ivec4[1]);
		writeIntKey(base + "[2]", val->ivec4[2]);
		writeIntKey(base + "[3]", val->ivec4[3]);
		break;
	case GL_BOOL:
		writeBoolKey(base, val->b);
		break;
	case GL_BOOL_VEC2:
		writeBoolKey(base + "[0]", val->bvec2[0]);
		writeBoolKey(base + "[1]", val->bvec2[1]);
		break;
	case GL_BOOL_VEC3:
		writeBoolKey(base + "[0]", val->bvec3[0]);
		writeBoolKey(base + "[1]", val->bvec3[1]);
		writeBoolKey(base + "[2]", val->bvec3[2]);
		break;
	case GL_BOOL_VEC4:
		writeBoolKey(base + "[0]", val->bvec4[0]);
		writeBoolKey(base + "[1]", val->bvec4[1]);
		writeBoolKey(base + "[2]", val->bvec4[2]);
		writeBoolKey(base + "[3]", val->bvec4[3]);
		break;
	default:
		break;
	}
}

static void applySavedUniformsToShader(const AppRuntime& app, struct mGLES2Shader* shader, const std::string& section) {
	if (!app.coreConfigInit || !shader) {
		return;
	}
	for (size_t u = 0; u < shader->nUniforms; ++u) {
		loadUniformValueFromConfig(&app.coreConfig.configTable, section, shader->uniforms[u].name, shader->uniforms[u].type, &shader->uniforms[u].value);
	}
}

static void saveShaderUniformsToConfig(AppRuntime& app, const struct mGLES2Shader* shader, const std::string& section) {
	if (!app.coreConfigInit || !shader) {
		return;
	}
	for (size_t u = 0; u < shader->nUniforms; ++u) {
		saveUniformValueToConfig(&app.coreConfig.configTable, section, shader->uniforms[u].name, shader->uniforms[u].type, &shader->uniforms[u].value);
	}
}

static void parseManifestUniformOrder(struct VDir* dir, size_t nPasses, std::vector<std::vector<std::string> >& outOrder) {
	outOrder.clear();
	outOrder.resize(nPasses);
	if (!dir || nPasses == 0) {
		return;
	}
	struct VFile* vf = dir->openFile(dir, "manifest.ini", O_RDONLY);
	if (!vf) {
		return;
	}
	ssize_t sz = vf->size(vf);
	if (sz <= 0 || sz > 256 * 1024) {
		vf->close(vf);
		return;
	}
	std::string text((size_t) sz, '\0');
	ssize_t rd = vf->read(vf, &text[0], (size_t) sz);
	vf->close(vf);
	if (rd <= 0) {
		return;
	}
	text.resize((size_t) rd);

	size_t pos = 0;
	while (pos < text.size()) {
		size_t nl = text.find('\n', pos);
		std::string line = (nl == std::string::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
		pos = (nl == std::string::npos) ? text.size() : (nl + 1);
		line = trimStr(line);
		if (line.size() > 14 && line[0] == '[' && line.back() == ']' && line.compare(1, 5, "pass.") == 0) {
			std::string inner = line.substr(6, line.size() - 7);
			size_t dot = inner.find(".uniform.");
			if (dot != std::string::npos && dot > 0) {
				char* end = nullptr;
				unsigned long passIdx = strtoul(inner.substr(0, dot).c_str(), &end, 10);
				if (end && *end == '\0' && passIdx < nPasses) {
					std::string uName = inner.substr(dot + 9);
					if (!uName.empty()) {
						std::vector<std::string>& list = outOrder[passIdx];
						if (std::find(list.begin(), list.end(), uName) == list.end()) {
							list.push_back(uName);
						}
					}
				}
			}
		}
	}
}

static struct VDir* openShaderDirOrArchive(const std::string& path) {
	if (path.empty()) {
		return nullptr;
	}
	struct VDir* dir = VDirOpen(path.c_str());
	if (!dir) {
		dir = VDirOpenArchive(path.c_str());
	}
	return dir;
}

static std::string resolveShaderPath(const std::string& rawPath, bool* outIsBundledStem = nullptr) {
	if (outIsBundledStem) {
		*outIsBundledStem = false;
	}
	std::string path = stripTrailingSlashes(trimStr(rawPath));
	if (path.empty()) {
		return std::string();
	}
	if (endsWithInsensitive(path, "/manifest.ini") || endsWithInsensitive(path, "\\manifest.ini")) {
		path = stripTrailingSlashes(path.substr(0, path.size() - strlen("/manifest.ini")));
	}
	if (pathExistsDirOrFile(path)) {
		// Check if it sits directly inside a bundled (non-user) shader directory
		std::vector<ShaderSearchDir> dirs = getShaderSearchDirs();
		std::string normParent = normalizePathForCompare(dirnameOf(path));
		for (size_t i = 0; i < dirs.size(); ++i) {
			if (!dirs[i].isUserDir && normalizePathForCompare(dirs[i].path) == normParent) {
				if (outIsBundledStem) {
					*outIsBundledStem = true;
				}
				break;
			}
		}
		return path;
	}

	std::string base = basenameOf(path);
	std::vector<ShaderSearchDir> dirs = getShaderSearchDirs();
	for (size_t i = 0; i < dirs.size(); ++i) {
		std::string candidate = joinPath(dirs[i].path, base);
		if (pathExistsDirOrFile(candidate)) {
			if (outIsBundledStem && !dirs[i].isUserDir) {
				*outIsBundledStem = true;
			}
			return candidate;
		}
	}
	return path;
}

static void readShaderManifestMetadata(struct VDir* dir, ShaderCatalogEntry& entry) {
	struct VFile* vf = dir->openFile(dir, "manifest.ini", O_RDONLY);
	if (!vf) {
		return;
	}
	struct Configuration cfg;
	ConfigurationInit(&cfg);
	if (ConfigurationReadVFile(&cfg, vf)) {
		const char* name = ConfigurationGetValue(&cfg, "shader", "name");
		const char* author = ConfigurationGetValue(&cfg, "shader", "author");
		const char* desc = ConfigurationGetValue(&cfg, "shader", "description");
		if (name && name[0]) {
			entry.name = name;
		}
		if (author && author[0]) {
			entry.author = author;
		}
		if (desc && desc[0]) {
			entry.description = desc;
		}
	}
	ConfigurationDeinit(&cfg);
	vf->close(vf);
}

void initShaderPipeline(AppRuntime& app) {
	ShaderPipelineState& s = app.shader;
	if (s.initialized) {
		return;
	}
	s.supported = false;
	s.lastError.clear();

	const GLubyte* version = glGetString(GL_VERSION);
	if (!version) {
		return;
	}

	bool isGLES = strncmp((const char*) version, "OpenGL ES ", strlen("OpenGL ES ")) == 0;
#ifdef USE_EPOXY
	if (!isGLES) {
		int glVer = epoxy_gl_version();
		bool hasFbo = (glVer >= 30) ||
		              epoxy_has_gl_extension("GL_ARB_framebuffer_object") ||
		              epoxy_has_gl_extension("GL_EXT_framebuffer_object");
		if (glVer < 20 || !hasFbo) {
			return;
		}
	}
#else
	if (!isGLES && version[0] < '2') {
		return;
	}
#endif

	GLint maxTex = 2048;
	glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTex);
	s.maxTexSize = std::max(512, std::min(8192, (int) maxTex));

	memset(&s.gl2, 0, sizeof(s.gl2));
	memset(&s.activeShader, 0, sizeof(s.activeShader));
	mGLES2ContextCreate(&s.gl2);
	s.gl2.d.init(&s.gl2.d, 0);
	mGLES2ContextUseFramebuffer(&s.gl2);

	glBindTexture(GL_TEXTURE_2D, s.gl2.finalShader.tex);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
	glBindTexture(GL_TEXTURE_2D, 0);

	std::string err;
	bool ok = validateShaderObject(&s.gl2.initialShader, err) &&
	          validateShaderObject(&s.gl2.overlayShader, err) &&
	          validateShaderObject(&s.gl2.finalShader, err);
	unbindTransientGlState(contextSupportsVao());

	if (!ok) {
		if (s.gl2.d.deinit) {
			s.gl2.d.deinit(&s.gl2.d);
		}
		memset(&s.gl2, 0, sizeof(s.gl2));
		return;
	}

	s.supported = true;
	s.initialized = true;
	s.activeShader.preprocessShader = &s.gl2.initialShader;
	for (size_t i = 0; i < s.gl2.initialShader.nUniforms && i < 4; ++i) {
		s.preprocessDefaults[i] = s.gl2.initialShader.uniforms[i].value;
	}
	applySavedUniformsToShader(app, &s.gl2.initialShader, "shader.default.0");
	s.needsResize = true;
	s.dirty = true;

	if (!app.settings.shaderPath.empty()) {
		loadShaderByPath(app, app.settings.shaderPath, true);
	}
}

void deinitShaderPipeline(AppRuntime& app) {
	ShaderPipelineState& s = app.shader;
	if (!s.initialized) {
		return;
	}
	if (s.activeShader.passes) {
		mGLES2ShaderDetach(&s.gl2);
		mGLES2ShaderFree(&s.activeShader);
	}
	s.activeShader.preprocessShader = nullptr;
	if (s.gl2.d.deinit) {
		s.gl2.d.deinit(&s.gl2.d);
	}
	memset(&s.gl2, 0, sizeof(s.gl2));
	s.passDefaults.clear();
	s.passUniformOrder.clear();
	s.activeShaderPath.clear();
	s.activeShaderResolvedPath.clear();
	s.activeShaderKey.clear();
	s.srcW = 0;
	s.srcH = 0;
	s.fboW = 0;
	s.fboH = 0;
	s.frameUploaded = false;
	s.initialized = false;
	s.supported = false;
}

bool isShaderPipelineActive(const AppRuntime& app) {
	return app.shader.supported && app.shader.initialized;
}

bool hasCustomShaderActive(const AppRuntime& app) {
	return app.shader.initialized && app.shader.activeShader.passes != nullptr;
}

void resetShaderPipelineHistory(AppRuntime& app) {
	ShaderPipelineState& s = app.shader;
	if (!s.supported || !s.initialized) {
		return;
	}
	GLint prevFbo = 0;
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
	GLboolean hadScissor = glIsEnabled(GL_SCISSOR_TEST);
	glDisable(GL_SCISSOR_TEST);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);

	if (s.gl2.initialShader.fbo) {
		glBindFramebuffer(GL_FRAMEBUFFER, s.gl2.initialShader.fbo);
		glClear(GL_COLOR_BUFFER_BIT);
	}
	if (s.gl2.interframeShader.fbo) {
		glBindFramebuffer(GL_FRAMEBUFFER, s.gl2.interframeShader.fbo);
		glClear(GL_COLOR_BUFFER_BIT);
	}
	if (s.gl2.finalShader.fbo) {
		glBindFramebuffer(GL_FRAMEBUFFER, s.gl2.finalShader.fbo);
		glClear(GL_COLOR_BUFFER_BIT);
	}
	for (size_t i = 0; i < s.gl2.nShaders; ++i) {
		if (s.gl2.shaders[i].fbo) {
			glBindFramebuffer(GL_FRAMEBUFFER, s.gl2.shaders[i].fbo);
			glClear(GL_COLOR_BUFFER_BIT);
		}
	}

	glBindFramebuffer(GL_FRAMEBUFFER, (GLuint) prevFbo);
	if (hadScissor) {
		glEnable(GL_SCISSOR_TEST);
	}
	s.dirty = true;
}

void notifyShaderVideoSizeChanged(AppRuntime& app, int w, int h) {
	ShaderPipelineState& s = app.shader;
	if (!s.supported || !s.initialized || w <= 0 || h <= 0) {
		return;
	}
	s.srcW = w;
	s.srcH = h;
	s.frameUploaded = false;
	s.needsResize = true;
	s.dirty = true;

	struct mRectangle dims = {0, 0, w, h};
	s.gl2.d.setLayerDimensions(&s.gl2.d, VIDEO_LAYER_IMAGE, &dims);
	glBindTexture(GL_TEXTURE_2D, s.gl2.tex[VIDEO_LAYER_IMAGE]);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei) w, (GLsizei) h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
	glBindTexture(GL_TEXTURE_2D, 0);

	resetShaderPipelineHistory(app);
}

void uploadShaderGameFrame(AppRuntime& app, const uint32_t* rgbaPixels, int w, int h) {
	ShaderPipelineState& s = app.shader;
	if (!s.supported || !s.initialized || !rgbaPixels || w <= 0 || h <= 0) {
		return;
	}
	if (s.srcW != w || s.srcH != h) {
		notifyShaderVideoSizeChanged(app, w, h);
	}
	glBindTexture(GL_TEXTURE_2D, s.gl2.tex[VIDEO_LAYER_IMAGE]);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei) w, (GLsizei) h, GL_RGBA, GL_UNSIGNED_BYTE, rgbaPixels);
	glBindTexture(GL_TEXTURE_2D, 0);
	s.frameUploaded = true;
	s.dirty = true;
}

GLuint renderShaderPipelineFrame(AppRuntime& app, int targetW, int targetH) {
	ShaderPipelineState& s = app.shader;
	if (!s.supported || !s.initialized) {
		return 0;
	}
	int fboW = std::min(s.maxTexSize, std::max(targetW, std::max(1, s.srcW)));
	int fboH = std::min(s.maxTexSize, std::max(targetH, std::max(1, s.srcH)));

	if (s.lastFilter != app.settings.linearFilter) {
		s.lastFilter = app.settings.linearFilter;
		s.dirty = true;
	}
	s.gl2.d.filter = app.settings.linearFilter;
	s.gl2.d.lockAspectRatio = false;
	s.gl2.d.lockIntegerScaling = false;
	s.gl2.d.interframeBlending = false;

	bool needRedraw = s.dirty || s.needsResize || s.fboW != fboW || s.fboH != fboH;
	if (needRedraw) {
		GLint prevViewport[4] = {0, 0, 0, 0};
		GLint prevScissor[4] = {0, 0, 0, 0};
		GLint prevFbo = 0;
		glGetIntegerv(GL_VIEWPORT, prevViewport);
		glGetIntegerv(GL_SCISSOR_BOX, prevScissor);
		glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);

		GLboolean hadScissor = glIsEnabled(GL_SCISSOR_TEST);
		GLboolean hadBlend = glIsEnabled(GL_BLEND);
		GLboolean hadDepth = glIsEnabled(GL_DEPTH_TEST);
		GLboolean hadCull = glIsEnabled(GL_CULL_FACE);
		GLboolean hadStencil = glIsEnabled(GL_STENCIL_TEST);

		glDisable(GL_SCISSOR_TEST);
		glDisable(GL_DEPTH_TEST);
		glDisable(GL_CULL_FACE);
		glDisable(GL_STENCIL_TEST);
		glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
		glBlendEquation(GL_FUNC_ADD);
		glActiveTexture(GL_TEXTURE0);

		if (s.needsResize || s.fboW != fboW || s.fboH != fboH) {
			s.gl2.d.contextResized(&s.gl2.d, (unsigned) fboW, (unsigned) fboH, 0, 0);
			s.fboW = fboW;
			s.fboH = fboH;
			s.needsResize = false;
		}
		glViewport(0, 0, fboW, fboH);
		s.gl2.d.drawFrame(&s.gl2.d);

		unbindTransientGlState(contextSupportsVao());
		glBindFramebuffer(GL_FRAMEBUFFER, (GLuint) prevFbo);
		glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
		glScissor(prevScissor[0], prevScissor[1], prevScissor[2], prevScissor[3]);
		if (hadScissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
		if (hadBlend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
		if (hadDepth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
		if (hadCull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
		if (hadStencil) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST);

		s.dirty = false;
	}

	glBindTexture(GL_TEXTURE_2D, s.gl2.finalShader.tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, app.settings.linearFilter ? GL_LINEAR : GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, app.settings.linearFilter ? GL_LINEAR : GL_NEAREST);
	glBindTexture(GL_TEXTURE_2D, 0);

	return s.gl2.finalShader.tex;
}

void scanShaderCatalog(AppRuntime& app) {
	ShaderPipelineState& s = app.shader;
	s.catalog.clear();
	s.catalogScanned = true;

	std::vector<ShaderSearchDir> dirs = getShaderSearchDirs();
	std::vector<std::string> seenKeys;

	for (size_t d = 0; d < dirs.size(); ++d) {
		const std::string& dirPath = dirs[d].path;
		bool isUser = dirs[d].isUserDir;
#ifdef _WIN32
		std::wstring wpattern = utf8ToWide(joinPath(dirPath, "*"));
		if (wpattern.empty()) {
			continue;
		}
		WIN32_FIND_DATAW fd;
		HANDLE hFind = FindFirstFileW(wpattern.c_str(), &fd);
		if (hFind == INVALID_HANDLE_VALUE) {
			continue;
		}
		do {
			std::string name = wideToUtf8(fd.cFileName);
			if (name.empty() || name == "." || name == "..") {
				continue;
			}
			bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
		DIR* dir = opendir(dirPath.c_str());
		if (!dir) {
			continue;
		}
		struct dirent* ent;
		while ((ent = readdir(dir)) != nullptr) {
			std::string name(ent->d_name);
			if (name == "." || name == "..") {
				continue;
			}
			std::string fullProbe = joinPath(dirPath, name);
			struct stat st;
			if (stat(fullProbe.c_str(), &st) != 0) {
				continue;
			}
			bool isDir = S_ISDIR(st.st_mode);
#endif
			bool isShaderExt = endsWithInsensitive(name, ".shader") || (!isDir && endsWithInsensitive(name, ".zip"));
			if (isShaderExt) {
				std::string full = joinPath(dirPath, name);
				struct VDir* vdir = openShaderDirOrArchive(full);
				if (vdir) {
					struct VFile* manifest = vdir->openFile(vdir, "manifest.ini", O_RDONLY);
					if (manifest) {
						manifest->close(manifest);
						std::string id = toLowerCopy(name) + (isUser ? "#user" : "#bundled");
						if (std::find(seenKeys.begin(), seenKeys.end(), id) == seenKeys.end()) {
							seenKeys.push_back(id);
							ShaderCatalogEntry entry;
							entry.id = name;
							entry.name = shaderStemKey(name);
							entry.path = full;
							entry.isUserDir = isUser;
							readShaderManifestMetadata(vdir, entry);
							s.catalog.push_back(entry);
						}
					}
					vdir->close(vdir);
				}
			}
#ifdef _WIN32
		} while (FindNextFileW(hFind, &fd));
		FindClose(hFind);
#else
		}
		closedir(dir);
#endif
	}

	std::sort(s.catalog.begin(), s.catalog.end(), [](const ShaderCatalogEntry& a, const ShaderCatalogEntry& b) {
		std::string la = toLowerCopy(a.name);
		std::string lb = toLowerCopy(b.name);
		if (la != lb) {
			return la < lb;
		}
		return a.isUserDir && !b.isUserDir;
	});
}

bool loadShaderByPath(AppRuntime& app, const std::string& path, bool applySavedUniforms) {
	ShaderPipelineState& s = app.shader;
	if (!s.supported || !s.initialized) {
		s.lastError = "Shaders require OpenGL 2.0+ or OpenGL ES 2.0+ with framebuffer support.";
		return false;
	}
	bool isBundled = false;
	std::string resolved = resolveShaderPath(path, &isBundled);
	struct VDir* dir = openShaderDirOrArchive(resolved);
	if (!dir) {
		s.lastError = "Could not open shader: " + path;
		return false;
	}

	struct VideoShader next;
	memset(&next, 0, sizeof(next));
	bool loaded = mGLES2ShaderLoad(&next, dir);
	std::vector<std::vector<std::string> > uniformOrder;
	if (loaded) {
		parseManifestUniformOrder(dir, next.nPasses, uniformOrder);
	}
	dir->close(dir);

	if (!loaded) {
		unbindTransientGlState(contextSupportsVao());
		while (glGetError() != GL_NO_ERROR) {}
		s.lastError = "Invalid shader manifest or missing shader source: " + basenameOf(resolved);
		return false;
	}

	std::string validateErr;
	struct mGLES2Shader* passes = (struct mGLES2Shader*) next.passes;
	for (size_t p = 0; p < next.nPasses; ++p) {
		if (!validateShaderObject(&passes[p], validateErr)) {
			mGLES2ShaderFree(&next);
			unbindTransientGlState(contextSupportsVao());
			while (glGetError() != GL_NO_ERROR) {}
			s.lastError = validateErr;
			return false;
		}
	}

	if (s.activeShader.passes) {
		mGLES2ShaderDetach(&s.gl2);
		mGLES2ShaderFree(&s.activeShader);
	}
	s.activeShader.name = next.name;
	s.activeShader.author = next.author;
	s.activeShader.description = next.description;
	s.activeShader.passes = next.passes;
	s.activeShader.nPasses = next.nPasses;

	mGLES2ShaderAttach(&s.gl2, (struct mGLES2Shader*) s.activeShader.passes, s.activeShader.nPasses);
	unbindTransientGlState(contextSupportsVao());

	s.passDefaults.clear();
	s.passDefaults.resize(s.activeShader.nPasses);
	struct mGLES2Shader* activePasses = (struct mGLES2Shader*) s.activeShader.passes;
	for (size_t p = 0; p < s.activeShader.nPasses; ++p) {
		s.passDefaults[p].resize(activePasses[p].nUniforms);
		for (size_t u = 0; u < activePasses[p].nUniforms; ++u) {
			s.passDefaults[p][u] = activePasses[p].uniforms[u].value;
		}
	}

	s.passUniformOrder = uniformOrder;
	s.activeShaderResolvedPath = resolved;
	s.activeShaderPath = isBundled ? basenameOf(resolved) : resolved;
	s.activeShaderKey = shaderStemKey(resolved);

	if (applySavedUniforms) {
		for (size_t p = 0; p < s.activeShader.nPasses; ++p) {
			char sec[256];
			snprintf(sec, sizeof(sec), "shader.%s.%zu", s.activeShaderKey.c_str(), p);
			applySavedUniformsToShader(app, &activePasses[p], sec);
		}
	}

	s.needsResize = true;
	s.dirty = true;
	s.lastError.clear();
	return true;
}

void clearCustomShader(AppRuntime& app) {
	ShaderPipelineState& s = app.shader;
	if (!s.supported || !s.initialized) {
		return;
	}
	if (s.activeShader.passes) {
		mGLES2ShaderDetach(&s.gl2);
		mGLES2ShaderFree(&s.activeShader);
		unbindTransientGlState(contextSupportsVao());
	}
	s.passDefaults.clear();
	s.passUniformOrder.clear();
	s.activeShaderPath.clear();
	s.activeShaderResolvedPath.clear();
	s.activeShaderKey.clear();
	s.lastError.clear();
	s.needsResize = true;
	s.dirty = true;
}

void saveShaderSettings(AppRuntime& app) {
	ShaderPipelineState& s = app.shader;
	app.settings.shaderPath = s.activeShaderPath;
	if (s.supported && s.initialized) {
		saveShaderUniformsToConfig(app, &s.gl2.initialShader, "shader.default.0");
		if (s.activeShader.passes && !s.activeShaderKey.empty()) {
			struct mGLES2Shader* passes = (struct mGLES2Shader*) s.activeShader.passes;
			for (size_t p = 0; p < s.activeShader.nPasses; ++p) {
				char sec[256];
				snprintf(sec, sizeof(sec), "shader.%s.%zu", s.activeShaderKey.c_str(), p);
				saveShaderUniformsToConfig(app, &passes[p], sec);
			}
		}
	}
	saveAppConfig(app);
}

void revertShaderSettings(AppRuntime& app) {
	ShaderPipelineState& s = app.shader;
	if (!s.supported || !s.initialized) {
		return;
	}
	for (size_t i = 0; i < s.gl2.initialShader.nUniforms && i < 4; ++i) {
		s.gl2.initialShader.uniforms[i].value = s.preprocessDefaults[i];
	}
	applySavedUniformsToShader(app, &s.gl2.initialShader, "shader.default.0");

	if (app.settings.shaderPath.empty()) {
		clearCustomShader(app);
	} else {
		loadShaderByPath(app, app.settings.shaderPath, true);
	}
	s.dirty = true;
}

void restoreShaderDefaults(AppRuntime& app) {
	ShaderPipelineState& s = app.shader;
	if (!s.supported || !s.initialized) {
		return;
	}
	for (size_t i = 0; i < s.gl2.initialShader.nUniforms && i < 4; ++i) {
		s.gl2.initialShader.uniforms[i].value = s.preprocessDefaults[i];
	}
	if (s.activeShader.passes) {
		struct mGLES2Shader* passes = (struct mGLES2Shader*) s.activeShader.passes;
		for (size_t p = 0; p < s.activeShader.nPasses && p < s.passDefaults.size(); ++p) {
			for (size_t u = 0; u < passes[p].nUniforms && u < s.passDefaults[p].size(); ++u) {
				passes[p].uniforms[u].value = s.passDefaults[p][u];
			}
		}
	}
	s.dirty = true;
}

std::string getActiveShaderDisplayName(const AppRuntime& app) {
	const ShaderPipelineState& s = app.shader;
	if (s.activeShader.passes) {
		if (s.activeShader.name && s.activeShader.name[0]) {
			return std::string(s.activeShader.name);
		}
		if (!s.activeShaderKey.empty()) {
			return s.activeShaderKey;
		}
	}
	if (!s.initialized && !app.settings.shaderPath.empty()) {
		return shaderStemKey(app.settings.shaderPath);
	}
	return "None";
}

static bool renderUniformEditorWidget(struct mGLES2Uniform* u) {
	if (!u || !u->name) {
		return false;
	}
	const char* label = (u->readableName && u->readableName[0]) ? u->readableName : u->name;
	bool changed = false;
	ImGui::PushID(u->name);

	auto floatWidget = [&](const char* wLabel, float* v, float minV, float maxV) -> bool {
		if (minV < maxV) {
			return ImGui::SliderFloat(wLabel, v, minV, maxV, "%.3f", ImGuiSliderFlags_AlwaysClamp);
		}
		return ImGui::DragFloat(wLabel, v, 0.005f, 0.0f, 0.0f, "%.3f");
	};
	auto intWidget = [&](const char* wLabel, GLint* v, GLint minV, GLint maxV) -> bool {
		int iv = (int) *v;
		bool ed = false;
		if (minV < maxV) {
			ed = ImGui::SliderInt(wLabel, &iv, (int) minV, (int) maxV, "%d", ImGuiSliderFlags_AlwaysClamp);
		} else {
			ed = ImGui::DragInt(wLabel, &iv, 0.2f);
		}
		if (ed) {
			*v = (GLint) iv;
		}
		return ed;
	};
	auto boolWidget = [&](const char* wLabel, GLboolean* v) -> bool {
		bool bv = (*v != 0);
		if (ImGui::Checkbox(wLabel, &bv)) {
			*v = bv ? GL_TRUE : GL_FALSE;
			return true;
		}
		return false;
	};

	switch (u->type) {
	case GL_FLOAT:
		changed |= floatWidget(label, &u->value.f, u->min.f, u->max.f);
		break;
	case GL_FLOAT_VEC2:
		ImGui::TextUnformatted(label);
		changed |= floatWidget("X##0", &u->value.fvec2[0], u->min.fvec2[0], u->max.fvec2[0]);
		changed |= floatWidget("Y##1", &u->value.fvec2[1], u->min.fvec2[1], u->max.fvec2[1]);
		break;
	case GL_FLOAT_VEC3:
		ImGui::TextUnformatted(label);
		changed |= floatWidget("X / R##0", &u->value.fvec3[0], u->min.fvec3[0], u->max.fvec3[0]);
		changed |= floatWidget("Y / G##1", &u->value.fvec3[1], u->min.fvec3[1], u->max.fvec3[1]);
		changed |= floatWidget("Z / B##2", &u->value.fvec3[2], u->min.fvec3[2], u->max.fvec3[2]);
		break;
	case GL_FLOAT_VEC4:
		ImGui::TextUnformatted(label);
		changed |= floatWidget("X / R##0", &u->value.fvec4[0], u->min.fvec4[0], u->max.fvec4[0]);
		changed |= floatWidget("Y / G##1", &u->value.fvec4[1], u->min.fvec4[1], u->max.fvec4[1]);
		changed |= floatWidget("Z / B##2", &u->value.fvec4[2], u->min.fvec4[2], u->max.fvec4[2]);
		changed |= floatWidget("W / A##3", &u->value.fvec4[3], u->min.fvec4[3], u->max.fvec4[3]);
		break;
	case GL_FLOAT_MAT2:
		ImGui::TextUnformatted(label);
		for (int i = 0; i < 4; ++i) {
			char id[16];
			snprintf(id, sizeof(id), "[%d,%d]", i / 2, i % 2);
			changed |= floatWidget(id, &u->value.fmat2x2[i], u->min.fmat2x2[i], u->max.fmat2x2[i]);
		}
		break;
	case GL_FLOAT_MAT3:
		ImGui::TextUnformatted(label);
		for (int i = 0; i < 9; ++i) {
			char id[16];
			snprintf(id, sizeof(id), "[%d,%d]", i / 3, i % 3);
			changed |= floatWidget(id, &u->value.fmat3x3[i], u->min.fmat3x3[i], u->max.fmat3x3[i]);
		}
		break;
	case GL_FLOAT_MAT4:
		ImGui::TextUnformatted(label);
		for (int i = 0; i < 16; ++i) {
			char id[16];
			snprintf(id, sizeof(id), "[%d,%d]", i / 4, i % 4);
			changed |= floatWidget(id, &u->value.fmat4x4[i], u->min.fmat4x4[i], u->max.fmat4x4[i]);
		}
		break;
	case GL_INT:
		changed |= intWidget(label, &u->value.i, u->min.i, u->max.i);
		break;
	case GL_INT_VEC2:
		ImGui::TextUnformatted(label);
		changed |= intWidget("X##0", &u->value.ivec2[0], u->min.ivec2[0], u->max.ivec2[0]);
		changed |= intWidget("Y##1", &u->value.ivec2[1], u->min.ivec2[1], u->max.ivec2[1]);
		break;
	case GL_INT_VEC3:
		ImGui::TextUnformatted(label);
		changed |= intWidget("X##0", &u->value.ivec3[0], u->min.ivec3[0], u->max.ivec3[0]);
		changed |= intWidget("Y##1", &u->value.ivec3[1], u->min.ivec3[1], u->max.ivec3[1]);
		changed |= intWidget("Z##2", &u->value.ivec3[2], u->min.ivec3[2], u->max.ivec3[2]);
		break;
	case GL_INT_VEC4:
		ImGui::TextUnformatted(label);
		changed |= intWidget("X##0", &u->value.ivec4[0], u->min.ivec4[0], u->max.ivec4[0]);
		changed |= intWidget("Y##1", &u->value.ivec4[1], u->min.ivec4[1], u->max.ivec4[1]);
		changed |= intWidget("Z##2", &u->value.ivec4[2], u->min.ivec4[2], u->max.ivec4[2]);
		changed |= intWidget("W##3", &u->value.ivec4[3], u->min.ivec4[3], u->max.ivec4[3]);
		break;
	case GL_BOOL:
		changed |= boolWidget(label, &u->value.b);
		break;
	case GL_BOOL_VEC2:
		ImGui::TextUnformatted(label);
		changed |= boolWidget("X##0", &u->value.bvec2[0]);
		changed |= boolWidget("Y##1", &u->value.bvec2[1]);
		break;
	case GL_BOOL_VEC3:
		ImGui::TextUnformatted(label);
		changed |= boolWidget("X##0", &u->value.bvec3[0]);
		changed |= boolWidget("Y##1", &u->value.bvec3[1]);
		changed |= boolWidget("Z##2", &u->value.bvec3[2]);
		break;
	case GL_BOOL_VEC4:
		ImGui::TextUnformatted(label);
		changed |= boolWidget("X##0", &u->value.bvec4[0]);
		changed |= boolWidget("Y##1", &u->value.bvec4[1]);
		changed |= boolWidget("Z##2", &u->value.bvec4[2]);
		changed |= boolWidget("W##3", &u->value.bvec4[3]);
		break;
	default:
		break;
	}
	ImGui::PopID();
	return changed;
}

void openShadersWindow(AppRuntime& app) {
	if (!app.shader.catalogScanned) {
		scanShaderCatalog(app);
	}
	app.showShadersWindow = true;
}

void renderShadersWindow(AppRuntime& app) {
	if (!app.showShadersWindow) {
		return;
	}
	ShaderPipelineState& s = app.shader;
	if (!s.catalogScanned) {
		scanShaderCatalog(app);
	}

	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowSize(ImVec2(std::min(760.0f, vp->WorkSize.x * 0.94f), std::min(560.0f, vp->WorkSize.y * 0.90f)), ImGuiCond_Appearing);
	ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));

	if (ImGui::Begin("Shaders & Color Correction", &app.showShadersWindow, ImGuiWindowFlags_NoCollapse)) {
		if (!s.supported || !s.initialized) {
			ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.45f, 1.0f), "GLSL shaders are unavailable on this OpenGL driver.");
			ImGui::TextWrapped("Shaders require OpenGL 2.0+ or OpenGL ES 2.0+ with framebuffer object support.");
			ImGui::Spacing();
			if (ImGui::Button("Close", ImVec2(110.0f, 0.0f))) {
				app.showShadersWindow = false;
			}
			ImGui::End();
			return;
		}

		float footerH = 42.0f;
		if (ImGui::BeginTable("ShaderLayout", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV, ImVec2(0.0f, -footerH))) {
			ImGui::TableSetupColumn("Catalog", ImGuiTableColumnFlags_WidthFixed, 250.0f);
			ImGui::TableSetupColumn("Details", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableNextRow();

			// Left pane: catalog + load buttons
			ImGui::TableNextColumn();
			ImGui::SetNextItemWidth(-1.0f);
			ImGui::InputTextWithHint("##shaderFilter", "Filter shaders...", s.filterBuf, sizeof(s.filterBuf));
			std::string needle = toLowerCopy(trimStr(s.filterBuf));

			ImGui::BeginChild("ShaderList", ImVec2(0.0f, -64.0f), ImGuiChildFlags_Borders);
			bool noneSelected = !s.activeShader.passes;
			if (ImGui::Selectable("(None - Preprocessing Only)", noneSelected)) {
				clearCustomShader(app);
			}
			for (size_t i = 0; i < s.catalog.size(); ++i) {
				const ShaderCatalogEntry& e = s.catalog[i];
				if (!needle.empty()) {
					std::string hayName = toLowerCopy(e.name);
					std::string hayId = toLowerCopy(e.id);
					if (hayName.find(needle) == std::string::npos && hayId.find(needle) == std::string::npos) {
						continue;
					}
				}
				bool isSel = s.activeShader.passes &&
				             normalizePathForCompare(s.activeShaderResolvedPath) == normalizePathForCompare(e.path);
				std::string label = e.isUserDir ? (e.name + " [User]") : e.name;
				ImGui::PushID((int) i);
				if (ImGui::Selectable(label.c_str(), isSel)) {
					loadShaderByPath(app, e.path, true);
				}
				if (ImGui::IsItemHovered() && (!e.description.empty() || !e.author.empty())) {
					ImGui::BeginTooltip();
					if (!e.author.empty()) {
						ImGui::Text("Author: %s", e.author.c_str());
					}
					if (!e.description.empty()) {
						ImGui::PushTextWrapPos(300.0f);
						ImGui::TextUnformatted(e.description.c_str());
						ImGui::PopTextWrapPos();
					}
					ImGui::EndTooltip();
				}
				ImGui::PopID();
			}
			ImGui::EndChild();

			auto pickInitialShaderDir = [&app]() -> std::string {
				std::vector<ShaderSearchDir> dirs = getShaderSearchDirs();
				return dirs.empty() ? app.settings.lastRomDir : dirs[0].path;
			};
			if (ImGui::Button("Folder...", ImVec2(76.0f, 0.0f))) {
				requestSelectFolder(app, pickInitialShaderDir(), "Select .shader Folder",
				                    [](AppRuntime& a, const std::string& picked) {
					                    loadShaderByPath(a, picked, true);
				                    });
			}
			ImGui::SameLine();
			if (ImGui::Button("File...", ImVec2(72.0f, 0.0f))) {
				requestOpenFile(app, DIALOG_SHADER, pickInitialShaderDir(), "Load Shader (.shader / manifest.ini)",
				                [](AppRuntime& a, const std::string& picked) {
					                loadShaderByPath(a, picked, true);
				                });
			}
			ImGui::SameLine();
			if (ImGui::Button("Refresh", ImVec2(76.0f, 0.0f))) {
				scanShaderCatalog(app);
			}
			if (ImGui::Button("Unload Shader", ImVec2(-1.0f, 0.0f))) {
				clearCustomShader(app);
			}

			// Right pane: metadata & pass tabs
			ImGui::TableNextColumn();
			ImGui::BeginChild("ShaderDetails", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
			if (s.activeShader.passes) {
				ImGui::Text("%s", getActiveShaderDisplayName(app).c_str());
				if (s.activeShader.author && s.activeShader.author[0]) {
					ImGui::TextDisabled("by %s", s.activeShader.author);
				}
				if (s.activeShader.description && s.activeShader.description[0]) {
					ImGui::TextWrapped("%s", s.activeShader.description);
				}
			} else {
				ImGui::TextUnformatted("No custom shader active");
				ImGui::TextDisabled("Built-in Preprocessing (Gamma / Scale / Bias / Desaturation) is active.");
			}

			if (!s.lastError.empty()) {
				ImGui::Spacing();
				ImGui::TextColored(ImVec4(1.0f, 0.40f, 0.40f, 1.0f), "%s", s.lastError.c_str());
			}

			ImGui::Separator();
			if (ImGui::BeginTabBar("ShaderPassTabs")) {
				if (ImGui::BeginTabItem("Preprocessing")) {
					ImGui::Spacing();
					for (size_t u = 0; u < s.gl2.initialShader.nUniforms; ++u) {
						if (renderUniformEditorWidget(&s.gl2.initialShader.uniforms[u])) {
							s.dirty = true;
						}
					}
					ImGui::EndTabItem();
				}

				if (s.activeShader.passes) {
					struct mGLES2Shader* passes = (struct mGLES2Shader*) s.activeShader.passes;
					for (size_t p = 0; p < s.activeShader.nPasses; ++p) {
						if (passes[p].nUniforms == 0) {
							continue;
						}
						char tabName[32];
						snprintf(tabName, sizeof(tabName), "Pass %zu", p + 1);
						if (ImGui::BeginTabItem(tabName)) {
							ImGui::Spacing();
							std::vector<bool> rendered(passes[p].nUniforms, false);
							if (p < s.passUniformOrder.size()) {
								const std::vector<std::string>& order = s.passUniformOrder[p];
								for (size_t k = 0; k < order.size(); ++k) {
									for (size_t u = 0; u < passes[p].nUniforms; ++u) {
										if (!rendered[u] && passes[p].uniforms[u].name && order[k] == passes[p].uniforms[u].name) {
											if (renderUniformEditorWidget(&passes[p].uniforms[u])) {
												s.dirty = true;
											}
											rendered[u] = true;
										}
									}
								}
							}
							for (size_t u = 0; u < passes[p].nUniforms; ++u) {
								if (!rendered[u]) {
									if (renderUniformEditorWidget(&passes[p].uniforms[u])) {
										s.dirty = true;
									}
								}
							}
							ImGui::EndTabItem();
						}
					}
				}
				ImGui::EndTabBar();
			}
			ImGui::EndChild();

			ImGui::EndTable();
		}

		ImGui::Separator();
		if (ImGui::Button("Save", ImVec2(95.0f, 0.0f))) {
			saveShaderSettings(app);
			if (app.state == SESSION_RUNNING) {
				showOsdToast(app, "Shader settings saved");
			} else {
				setInfoBanner(app, "Shader settings saved.");
			}
		}
		ImGui::SameLine();
		if (ImGui::Button("Revert", ImVec2(95.0f, 0.0f))) {
			revertShaderSettings(app);
		}
		ImGui::SameLine();
		if (ImGui::Button("Restore Defaults", ImVec2(135.0f, 0.0f))) {
			restoreShaderDefaults(app);
		}
		ImGui::SameLine();
		if (ImGui::Button("Close", ImVec2(95.0f, 0.0f))) {
			app.showShadersWindow = false;
		}
	}
	ImGui::End();
}

#else

void initShaderPipeline(AppRuntime& app) { (void) app; }
void deinitShaderPipeline(AppRuntime& app) { (void) app; }
bool isShaderPipelineActive(const AppRuntime& app) { (void) app; return false; }
bool hasCustomShaderActive(const AppRuntime& app) { (void) app; return false; }
void notifyShaderVideoSizeChanged(AppRuntime& app, int w, int h) { (void) app; (void) w; (void) h; }
void uploadShaderGameFrame(AppRuntime& app, const uint32_t* rgbaPixels, int w, int h) { (void) app; (void) rgbaPixels; (void) w; (void) h; }
GLuint renderShaderPipelineFrame(AppRuntime& app, int targetW, int targetH) { (void) app; (void) targetW; (void) targetH; return 0; }
void resetShaderPipelineHistory(AppRuntime& app) { (void) app; }
void scanShaderCatalog(AppRuntime& app) { (void) app; }
bool loadShaderByPath(AppRuntime& app, const std::string& path, bool applySavedUniforms) { (void) app; (void) path; (void) applySavedUniforms; return false; }
void clearCustomShader(AppRuntime& app) { (void) app; }
void saveShaderSettings(AppRuntime& app) { (void) app; }
void revertShaderSettings(AppRuntime& app) { (void) app; }
void restoreShaderDefaults(AppRuntime& app) { (void) app; }
std::string getActiveShaderDisplayName(const AppRuntime& app) { (void) app; return "None"; }
void openShadersWindow(AppRuntime& app) { app.showShadersWindow = true; }
void renderShadersWindow(AppRuntime& app) {
	if (!app.showShadersWindow) {
		return;
	}
	if (ImGui::Begin("Shaders & Color Correction", &app.showShadersWindow, ImGuiWindowFlags_AlwaysAutoResize)) {
		ImGui::TextUnformatted("GLSL shaders are not enabled in this build.");
		if (ImGui::Button("Close", ImVec2(100.0f, 0.0f))) {
			app.showShadersWindow = false;
		}
	}
	ImGui::End();
}

#endif

} // namespace ui
} // namespace rbgba
