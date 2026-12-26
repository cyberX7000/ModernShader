#include <GLES3/gl3.h>
#include <EGL/egl.h>
#include <android/log.h>
#include <dlfcn.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#ifndef LOG_TAG
#define LOG_TAG "ModernShaderV1"
#endif

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

struct ShaderConfig {
    float bloomStrength    = 0.25f;
    float waveStrength     = 1.00f;
    float saturation       = 1.12f;
    float contrast         = 1.06f;
    float shadowStrength   = 0.45f;
    float shadowSoftness   = 0.30f;
    float lightDirX        = -0.55f;
    float lightDirY        = 0.65f;
    float sharpenStrength  = 0.40f;
    int   skipHudMask      = 1;
    bool  enabled          = true;
    int   menuVisible      = 0;
    int   selectedParam    = 0;
    int   presetIndex      = 0;
    int   autoReloadSec    = 1;
};

struct ShaderState {
    GLuint program         = 0;
    GLuint vao             = 0;
    GLuint vbo             = 0;
    GLuint screenTex       = 0;
    int    screenWidth     = 0;
    int    screenHeight    = 0;
    GLint  locScreenTex    = -1;
    GLint  locTexelSize    = -1;
    GLint  locTime         = -1;
    GLint  locBloom        = -1;
    GLint  locWave         = -1;
    GLint  locSaturation   = -1;
    GLint  locContrast     = -1;
    GLint  locShadowStr    = -1;
    GLint  locShadowSoft   = -1;
    GLint  locLightDir     = -1;
    GLint  locSharpen      = -1;
    GLint  locSkipHudMask  = -1;
    GLint  locEnabled      = -1;
    float  timeSec         = 0.0f;
    float  reloadTimerSec  = 0.0f;
    long   lastIniMtime    = 0;
    bool   initialized     = false;
    bool   configLoaded    = false;
    ShaderConfig cfg;
    std::string activeConfigPath;
};

ShaderState gShader;

using EglSwapBuffersFn = EGLBoolean (*)(EGLDisplay, EGLSurface);
EglSwapBuffersFn gOrigEglSwapBuffers = nullptr;
bool gHookInstalled = false;

std::string trimStr(const std::string& s) {
    size_t start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

void ensureParentDirs(const std::string& filePath) {
    std::string current;
    for (size_t i = 0; i < filePath.size(); ++i) {
        char c = filePath[i];
        current.push_back(c);
        if (c == '/' && current.size() > 1) {
            mkdir(current.c_str(), 0777);
        }
    }
}

std::vector<std::string> getCandidateConfigPaths() {
    std::vector<std::string> paths;
    if (!gShader.activeConfigPath.empty()) {
        paths.push_back(gShader.activeConfigPath);
    }
    paths.push_back("/storage/emulated/0/Android_unprotected/data/com.rockstargames.gtasa/configs/modernshaderV1.ini");
    paths.push_back("/sdcard/Android_unprotected/data/com.rockstargames.gtasa/configs/modernshaderV1.ini");
    paths.push_back("/storage/emulated/0/Android_unprotected/data/com.rockstargames.gtasa/configs/ModernShader.ini");
    paths.push_back("/sdcard/Android_unprotected/data/com.rockstargames.gtasa/configs/ModernShader.ini");
    paths.push_back("/storage/emulated/0/Android_unprotected/data/com.rockstargames.gtasa/files/modernshaderV1.ini");
    paths.push_back("/sdcard/Android/data/com.rockstargames.gtasa/configs/modernshaderV1.ini");
    paths.push_back("/sdcard/modernshaderV1.ini");
    return paths;
}

long getFileMtime(const std::string& path) {
    struct stat st {};
    if (stat(path.c_str(), &st) == 0) {
        return static_cast<long>(st.st_mtime);
    }
    return 0;
}

void applyPresetInternal(int preset) {
    gShader.cfg.presetIndex = preset;
    if (preset == 1) {
        gShader.cfg.bloomStrength   = 0.15f;
        gShader.cfg.waveStrength    = 0.20f;
        gShader.cfg.saturation      = 1.15f;
        gShader.cfg.contrast        = 1.10f;
        gShader.cfg.shadowStrength  = 0.35f;
        gShader.cfg.shadowSoftness  = 0.22f;
        gShader.cfg.sharpenStrength = 0.70f;
    } else if (preset == 2) {
        gShader.cfg.bloomStrength   = 0.45f;
        gShader.cfg.waveStrength    = 1.10f;
        gShader.cfg.saturation      = 1.24f;
        gShader.cfg.contrast        = 1.16f;
        gShader.cfg.shadowStrength  = 0.60f;
        gShader.cfg.shadowSoftness  = 0.36f;
        gShader.cfg.sharpenStrength = 0.50f;
    } else {
        gShader.cfg.presetIndex     = 0;
        gShader.cfg.bloomStrength   = 0.25f;
        gShader.cfg.waveStrength    = 1.00f;
        gShader.cfg.saturation      = 1.12f;
        gShader.cfg.contrast        = 1.06f;
        gShader.cfg.shadowStrength  = 0.45f;
        gShader.cfg.shadowSoftness  = 0.30f;
        gShader.cfg.lightDirX       = -0.55f;
        gShader.cfg.lightDirY       = 0.65f;
        gShader.cfg.sharpenStrength = 0.40f;
        gShader.cfg.skipHudMask     = 1;
    }
}

bool writeIniFile(const std::string& path) {
    if (path.empty()) return false;
    ensureParentDirs(path);

    FILE* f = std::fopen(path.c_str(), "w");
    if (!f) {
        LOGE("Gagal menulis config ke: %s", path.c_str());
        return false;
    }

    std::fprintf(f, "[modernshaderV1]\n");
    std::fprintf(f, "Enabled=%d\n", gShader.cfg.enabled ? 1 : 0);
    std::fprintf(f, "MenuVisible=%d\n", gShader.cfg.menuVisible);
    std::fprintf(f, "SelectedParam=%d\n", gShader.cfg.selectedParam);
    std::fprintf(f, "PresetIndex=%d\n", gShader.cfg.presetIndex);
    std::fprintf(f, "AutoReloadSec=%d\n", gShader.cfg.autoReloadSec);
    std::fprintf(f, "BloomStrength=%.3f\n", gShader.cfg.bloomStrength);
    std::fprintf(f, "WaveStrength=%.3f\n", gShader.cfg.waveStrength);
    std::fprintf(f, "Saturation=%.3f\n", gShader.cfg.saturation);
    std::fprintf(f, "Contrast=%.3f\n", gShader.cfg.contrast);
    std::fprintf(f, "ShadowStrength=%.3f\n", gShader.cfg.shadowStrength);
    std::fprintf(f, "ShadowSoftness=%.3f\n", gShader.cfg.shadowSoftness);
    std::fprintf(f, "LightDirX=%.3f\n", gShader.cfg.lightDirX);
    std::fprintf(f, "LightDirY=%.3f\n", gShader.cfg.lightDirY);
    std::fprintf(f, "SharpenStrength=%.3f\n", gShader.cfg.sharpenStrength);
    std::fprintf(f, "SkipHudMask=%d\n", gShader.cfg.skipHudMask);
    std::fclose(f);

    gShader.activeConfigPath = path;
    gShader.lastIniMtime = getFileMtime(path);
    LOGI("Config modernshaderV1 disimpan ke: %s", path.c_str());
    return true;
}

bool parseIniFile(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return false;

    char lineBuf[256];
    while (std::fgets(lineBuf, sizeof(lineBuf), f)) {
        std::string line = trimStr(lineBuf);
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') {
            continue;
        }

        size_t eqPos = line.find('=');
        if (eqPos == std::string::npos) continue;

        std::string key = trimStr(line.substr(0, eqPos));
        std::string val = trimStr(line.substr(eqPos + 1));

        if (key == "Enabled") {
            gShader.cfg.enabled = (std::atoi(val.c_str()) != 0);
        } else if (key == "MenuVisible") {
            gShader.cfg.menuVisible = (std::atoi(val.c_str()) != 0) ? 1 : 0;
        } else if (key == "SelectedParam") {
            gShader.cfg.selectedParam = std::atoi(val.c_str());
        } else if (key == "PresetIndex") {
            gShader.cfg.presetIndex = std::atoi(val.c_str());
        } else if (key == "AutoReloadSec") {
            gShader.cfg.autoReloadSec = std::atoi(val.c_str());
        } else if (key == "BloomStrength") {
            gShader.cfg.bloomStrength = std::strtof(val.c_str(), nullptr);
        } else if (key == "WaveStrength") {
            gShader.cfg.waveStrength = std::strtof(val.c_str(), nullptr);
        } else if (key == "Saturation") {
            gShader.cfg.saturation = std::strtof(val.c_str(), nullptr);
        } else if (key == "Contrast") {
            gShader.cfg.contrast = std::strtof(val.c_str(), nullptr);
        } else if (key == "ShadowStrength") {
            gShader.cfg.shadowStrength = std::strtof(val.c_str(), nullptr);
        } else if (key == "ShadowSoftness") {
            gShader.cfg.shadowSoftness = std::strtof(val.c_str(), nullptr);
        } else if (key == "LightDirX") {
            gShader.cfg.lightDirX = std::strtof(val.c_str(), nullptr);
        } else if (key == "LightDirY") {
            gShader.cfg.lightDirY = std::strtof(val.c_str(), nullptr);
        } else if (key == "SharpenStrength") {
            gShader.cfg.sharpenStrength = std::strtof(val.c_str(), nullptr);
        } else if (key == "SkipHudMask") {
            gShader.cfg.skipHudMask = (std::atoi(val.c_str()) != 0) ? 1 : 0;
        }
    }

    std::fclose(f);
    gShader.activeConfigPath = path;
    gShader.lastIniMtime = getFileMtime(path);
    gShader.configLoaded = true;
    LOGI("modernshaderV1 dimuat dari %s: Enabled=%d Sharp=%.2f Shadow=%.2f Soft=%.2f Bloom=%.2f Wave=%.2f Sat=%.2f Contrast=%.2f",
         path.c_str(),
         gShader.cfg.enabled ? 1 : 0,
         gShader.cfg.sharpenStrength,
         gShader.cfg.shadowStrength,
         gShader.cfg.shadowSoftness,
         gShader.cfg.bloomStrength,
         gShader.cfg.waveStrength,
         gShader.cfg.saturation,
         gShader.cfg.contrast);
    return true;
}

bool loadOrCreateConfig() {
    std::vector<std::string> candidates = getCandidateConfigPaths();

    for (const auto& p : candidates) {
        if (parseIniFile(p)) {
            return true;
        }
    }

    for (const auto& p : candidates) {
        if (writeIniFile(p)) {
            gShader.configLoaded = true;
            return true;
        }
    }

    LOGE("Tidak ada path config modernshaderV1 yang bisa diakses");
    return false;
}

void pollLiveConfigReload(float dt) {
    if (gShader.cfg.autoReloadSec <= 0 || gShader.activeConfigPath.empty()) return;
    gShader.reloadTimerSec += dt;
    if (gShader.reloadTimerSec < static_cast<float>(gShader.cfg.autoReloadSec)) return;
    gShader.reloadTimerSec = 0.0f;

    long currentMtime = getFileMtime(gShader.activeConfigPath);
    if (currentMtime > 0 && currentMtime != gShader.lastIniMtime) {
        LOGI("Perubahan terdeteksi pada %s, memuat ulang pengaturan secara live...", gShader.activeConfigPath.c_str());
        parseIniFile(gShader.activeConfigPath);
    }
}

float adjustParameterStep(int index, float delta) {
    switch (index) {
        case 0:
            gShader.cfg.sharpenStrength = std::fmax(0.0f, std::fmin(2.0f, gShader.cfg.sharpenStrength + delta));
            return gShader.cfg.sharpenStrength;
        case 1:
            gShader.cfg.shadowStrength = std::fmax(0.0f, std::fmin(1.5f, gShader.cfg.shadowStrength + delta));
            return gShader.cfg.shadowStrength;
        case 2:
            gShader.cfg.shadowSoftness = std::fmax(0.05f, std::fmin(1.0f, gShader.cfg.shadowSoftness + delta));
            return gShader.cfg.shadowSoftness;
        case 3:
            gShader.cfg.bloomStrength = std::fmax(0.0f, std::fmin(2.0f, gShader.cfg.bloomStrength + delta));
            return gShader.cfg.bloomStrength;
        case 4:
            gShader.cfg.waveStrength = std::fmax(0.0f, std::fmin(3.0f, gShader.cfg.waveStrength + delta));
            return gShader.cfg.waveStrength;
        case 5:
            gShader.cfg.saturation = std::fmax(0.0f, std::fmin(2.5f, gShader.cfg.saturation + delta));
            return gShader.cfg.saturation;
        case 6:
            gShader.cfg.contrast = std::fmax(0.5f, std::fmin(2.0f, gShader.cfg.contrast + delta));
            return gShader.cfg.contrast;
        case 7:
            gShader.cfg.lightDirX = std::fmax(-1.0f, std::fmin(1.0f, gShader.cfg.lightDirX + delta));
            return gShader.cfg.lightDirX;
        case 8:
            gShader.cfg.lightDirY = std::fmax(-1.0f, std::fmin(1.0f, gShader.cfg.lightDirY + delta));
            return gShader.cfg.lightDirY;
        default:
            return 0.0f;
    }
}

void logCurrentIngameControlState(const char* actionLabel) {
    static const char* kParamNames[] = {
        "SharpenStrength",
        "ShadowStrength",
        "ShadowSoftness",
        "BloomStrength",
        "WaveStrength",
        "Saturation",
        "Contrast",
        "LightDirX",
        "LightDirY"
    };
    int idx = gShader.cfg.selectedParam;
    if (idx < 0 || idx > 8) idx = 0;
    float val = adjustParameterStep(idx, 0.0f);
    LOGI("[modernshaderV1 UI | %s] Enabled=%d Preset=%d Selected=%s (%.3f) | Sharp=%.2f Shadow=%.2f Soft=%.2f Bloom=%.2f Wave=%.2f Sat=%.2f Con=%.2f",
         actionLabel ? actionLabel : "Update",
         gShader.cfg.enabled ? 1 : 0,
         gShader.cfg.presetIndex,
         kParamNames[idx],
         val,
         gShader.cfg.sharpenStrength,
         gShader.cfg.shadowStrength,
         gShader.cfg.shadowSoftness,
         gShader.cfg.bloomStrength,
         gShader.cfg.waveStrength,
         gShader.cfg.saturation,
         gShader.cfg.contrast);
}

static const char* kVertexShaderSrc = R"GLSL(#version 300 es
precision highp float;

layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aTexCoord;

out vec2 vTexCoord;

void main() {
    vTexCoord = aTexCoord;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)GLSL";

static const char* kFragmentShaderSrc = R"GLSL(#version 300 es
precision mediump float;

in vec2 vTexCoord;
out vec4 fragColor;

uniform sampler2D uScreenTex;
uniform vec2 uTexelSize;
uniform float uTime;
uniform float uBloomStrength;
uniform float uWaveStrength;
uniform float uSaturation;
uniform float uContrast;
uniform float uShadowStrength;
uniform float uShadowSoftness;
uniform vec2 uLightDir;
uniform float uSharpenStrength;
uniform int uSkipHudMask;
uniform int uEnabled;

bool isHudRegion(vec2 uv) {
    bool topLeftHud = (uv.x < 0.25 && uv.y > 0.70);
    bool topRightHud = (uv.x > 0.70 && uv.y > 0.70);
    return (topLeftHud || topRightHud);
}

vec3 applySharpenFilter(vec2 uv, vec3 centerCol) {
    float sharpAmt = clamp(uSharpenStrength, 0.0, 2.0);
    if (sharpAmt <= 0.001) {
        return centerCol;
    }

    vec2 stepUv = max(uTexelSize, vec2(1.0 / 1920.0, 1.0 / 1080.0));
    vec3 n = texture(uScreenTex, clamp(uv + vec2(0.0, stepUv.y), 0.001, 0.999)).rgb;
    vec3 s = texture(uScreenTex, clamp(uv - vec2(0.0, stepUv.y), 0.001, 0.999)).rgb;
    vec3 e = texture(uScreenTex, clamp(uv + vec2(stepUv.x, 0.0), 0.001, 0.999)).rgb;
    vec3 w = texture(uScreenTex, clamp(uv - vec2(stepUv.x, 0.0), 0.001, 0.999)).rgb;
    vec3 ne = texture(uScreenTex, clamp(uv + vec2(stepUv.x, stepUv.y), 0.001, 0.999)).rgb;
    vec3 nw = texture(uScreenTex, clamp(uv + vec2(-stepUv.x, stepUv.y), 0.001, 0.999)).rgb;
    vec3 se = texture(uScreenTex, clamp(uv + vec2(stepUv.x, -stepUv.y), 0.001, 0.999)).rgb;
    vec3 sw = texture(uScreenTex, clamp(uv + vec2(-stepUv.x, -stepUv.y), 0.001, 0.999)).rgb;

    vec3 cardinalAvg = (n + s + e + w) * 0.25;
    vec3 diagonalAvg = (ne + nw + se + sw) * 0.25;
    vec3 localBlur = cardinalAvg * 0.65 + diagonalAvg * 0.35;

    vec3 highPass = centerCol - localBlur;
    float edgeMask = clamp(length(highPass) * 3.2, 0.0, 1.0);

    float luma = dot(centerCol, vec3(0.299, 0.587, 0.114));
    float highlightGuard = 1.0 - smoothstep(0.75, 0.98, luma) * 0.65;

    vec3 sharpened = centerCol + highPass * (sharpAmt * 1.45 * edgeMask * highlightGuard);
    return clamp(sharpened, 0.0, 1.0);
}

float calcRealtimeShadow(vec2 uv, float centerLuma) {
    vec2 baseDir = length(uLightDir) > 0.001 ? normalize(uLightDir) : vec2(-0.55, 0.65);

    float angleDrift = sin(uTime * 0.65) * 0.28 + cos(uTime * 0.31) * 0.14;
    float cs = cos(angleDrift);
    float sn = sin(angleDrift);
    vec2 dir = normalize(vec2(baseDir.x * cs - baseDir.y * sn, baseDir.x * sn + baseDir.y * cs));

    float softness = clamp(uShadowSoftness, 0.05, 1.0);
    float maxStep = mix(0.012, 0.036, softness);

    float occlusion = 0.0;
    const int SAMPLES = 6;
    for (int i = 1; i <= SAMPLES; ++i) {
        float fi = float(i) / float(SAMPLES);
        float dist = fi * maxStep;
        vec2 sampleUv = clamp(uv + dir * dist, 0.001, 0.999);
        vec3 sCol = texture(uScreenTex, sampleUv).rgb;
        float sLuma = dot(sCol, vec3(0.299, 0.587, 0.114));

        float heightDiff = (sLuma - centerLuma) - (fi * 0.08);
        float occSample = smoothstep(0.02, 0.24, heightDiff) * (1.0 - fi * 0.65);
        occlusion = max(occlusion, occSample);
    }

    vec2 texel = max(uTexelSize, vec2(1.0 / 1280.0, 1.0 / 720.0)) * mix(1.4, 3.8, softness);
    float lN = dot(texture(uScreenTex, clamp(uv + vec2(0.0, texel.y), 0.001, 0.999)).rgb, vec3(0.299, 0.587, 0.114));
    float lS = dot(texture(uScreenTex, clamp(uv - vec2(0.0, texel.y), 0.001, 0.999)).rgb, vec3(0.299, 0.587, 0.114));
    float lE = dot(texture(uScreenTex, clamp(uv + vec2(texel.x, 0.0), 0.001, 0.999)).rgb, vec3(0.299, 0.587, 0.114));
    float lW = dot(texture(uScreenTex, clamp(uv - vec2(texel.x, 0.0), 0.001, 0.999)).rgb, vec3(0.299, 0.587, 0.114));

    float localCrevice = clamp(((lN + lS + lE + lW) * 0.25) - centerLuma, 0.0, 0.45) * 1.4;
    float totalShadow = clamp((occlusion * 0.75 + localCrevice * 0.45) * max(uShadowStrength, 0.0), 0.0, 0.78);
    return totalShadow;
}

vec3 applyVisualEnhancement(vec2 uv) {
    float w1 = sin((uv.x + uv.y) * 80.0 + uTime * 2.5);
    float w2 = sin(uv.y * 260.0 - uTime * 3.0 + uv.x * 80.0);
    float waveOffset = (w1 * 0.5 + w2 * 0.5) * 0.0012 * uWaveStrength;

    vec2 sampleUv = clamp(uv + vec2(waveOffset, waveOffset * 0.65), 0.001, 0.999);
    vec3 rawSample = texture(uScreenTex, sampleUv).rgb;
    vec3 col = applySharpenFilter(sampleUv, rawSample);

    float luma = dot(col, vec3(0.299, 0.587, 0.114));
    float shadowAmt = calcRealtimeShadow(sampleUv, luma);

    vec3 shadowTint = vec3(0.68, 0.74, 0.88);
    vec3 shadowedCol = mix(col, col * shadowTint, shadowAmt);

    float newLuma = dot(shadowedCol, vec3(0.299, 0.587, 0.114));
    col = mix(vec3(newLuma), shadowedCol, uSaturation);

    col = (col - 0.5) * uContrast + 0.5;

    vec3 bright = max(col - vec3(0.76), vec3(0.0));
    col += bright * (0.35 * uBloomStrength);

    col = (col * (2.51 * col + 0.03)) / (col * (2.43 * col + 0.59) + 0.14);

    return clamp(col, 0.0, 1.0);
}

void main() {
    vec3 rawColor = texture(uScreenTex, vTexCoord).rgb;

    if (uEnabled == 0) {
        fragColor = vec4(rawColor, 1.0);
        return;
    }

    if (uSkipHudMask == 1 && isHudRegion(vTexCoord)) {
        fragColor = vec4(rawColor, 1.0);
        return;
    }

    vec3 enhanced = applyVisualEnhancement(vTexCoord);
    fragColor = vec4(enhanced, 1.0);
}
)GLSL";

GLuint compileStage(GLenum type, const char* src) {
    GLuint shader = glCreateShader(type);
    if (shader == 0) {
        LOGE("glCreateShader gagal untuk stage 0x%x", type);
        return 0;
    }

    glShaderSource(shader, 1, &src, nullptr);
    glCompileShader(shader);

    GLint compiled = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        GLint infoLen = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &infoLen);
        if (infoLen > 1) {
            char* logBuf = new char[infoLen];
            glGetShaderInfoLog(shader, infoLen, nullptr, logBuf);
            LOGE("Shader compile error: %s", logBuf);
            delete[] logBuf;
        }
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

bool initQuadBuffers() {
    if (gShader.vao != 0 && gShader.vbo != 0) {
        return true;
    }

    static const float kQuadVerts[] = {
        -1.0f, -1.0f, 0.0f, 0.0f,
         1.0f, -1.0f, 1.0f, 0.0f,
        -1.0f,  1.0f, 0.0f, 1.0f,

        -1.0f,  1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 1.0f, 0.0f,
         1.0f,  1.0f, 1.0f, 1.0f
    };

    GLint prevVao = 0;
    GLint prevVbo = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevVbo);

    glGenVertexArrays(1, &gShader.vao);
    glGenBuffers(1, &gShader.vbo);

    if (gShader.vao == 0 || gShader.vbo == 0) {
        if (gShader.vao != 0) {
            glDeleteVertexArrays(1, &gShader.vao);
            gShader.vao = 0;
        }
        if (gShader.vbo != 0) {
            glDeleteBuffers(1, &gShader.vbo);
            gShader.vbo = 0;
        }
        glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prevVbo));
        glBindVertexArray(static_cast<GLuint>(prevVao));
        LOGE("Gagal membuat VAO/VBO untuk fullscreen quad");
        return false;
    }

    glBindVertexArray(gShader.vao);
    glBindBuffer(GL_ARRAY_BUFFER, gShader.vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kQuadVerts), kQuadVerts, GL_STATIC_DRAW);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<const void*>(0));

    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<const void*>(2 * sizeof(float)));

    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prevVbo));
    glBindVertexArray(static_cast<GLuint>(prevVao));
    return true;
}

bool ensureScreenTexture(int width, int height) {
    if (width <= 0 || height <= 0) return false;
    if (gShader.screenTex != 0 && gShader.screenWidth == width && gShader.screenHeight == height) {
        return true;
    }

    GLint prevTex = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);

    if (gShader.screenTex == 0) {
        glGenTextures(1, &gShader.screenTex);
    }

    glBindTexture(GL_TEXTURE_2D, gShader.screenTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex));

    gShader.screenWidth = width;
    gShader.screenHeight = height;
    return true;
}

bool initShaderPipeline() {
    if (gShader.initialized && gShader.program != 0 && gShader.vao != 0 && gShader.vbo != 0) {
        return true;
    }

    GLuint vs = compileStage(GL_VERTEX_SHADER, kVertexShaderSrc);
    GLuint fs = compileStage(GL_FRAGMENT_SHADER, kFragmentShaderSrc);
    if (vs == 0 || fs == 0) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        LOGE("Gagal kompilasi vertex/fragment shader");
        return false;
    }

    GLuint prog = glCreateProgram();
    if (prog == 0) {
        glDeleteShader(vs);
        glDeleteShader(fs);
        LOGE("glCreateProgram gagal");
        return false;
    }

    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);

    GLint linked = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    glDetachShader(prog, vs);
    glDetachShader(prog, fs);
    glDeleteShader(vs);
    glDeleteShader(fs);

    if (!linked) {
        GLint infoLen = 0;
        glGetProgramiv(prog, GL_INFO_LOG_LENGTH, &infoLen);
        if (infoLen > 1) {
            char* logBuf = new char[infoLen];
            glGetProgramInfoLog(prog, infoLen, nullptr, logBuf);
            LOGE("Program link error: %s", logBuf);
            delete[] logBuf;
        }
        glDeleteProgram(prog);
        return false;
    }

    if (!initQuadBuffers()) {
        glDeleteProgram(prog);
        return false;
    }

    gShader.program        = prog;
    gShader.locScreenTex   = glGetUniformLocation(prog, "uScreenTex");
    gShader.locTexelSize   = glGetUniformLocation(prog, "uTexelSize");
    gShader.locTime        = glGetUniformLocation(prog, "uTime");
    gShader.locBloom       = glGetUniformLocation(prog, "uBloomStrength");
    gShader.locWave        = glGetUniformLocation(prog, "uWaveStrength");
    gShader.locSaturation  = glGetUniformLocation(prog, "uSaturation");
    gShader.locContrast    = glGetUniformLocation(prog, "uContrast");
    gShader.locShadowStr   = glGetUniformLocation(prog, "uShadowStrength");
    gShader.locShadowSoft  = glGetUniformLocation(prog, "uShadowSoftness");
    gShader.locLightDir    = glGetUniformLocation(prog, "uLightDir");
    gShader.locSharpen     = glGetUniformLocation(prog, "uSharpenStrength");
    gShader.locSkipHudMask = glGetUniformLocation(prog, "uSkipHudMask");
    gShader.locEnabled     = glGetUniformLocation(prog, "uEnabled");

    gShader.initialized = true;
    LOGI("Shader bayangan dinamis + sharpening berhasil diinisialisasi (program=%u, vao=%u, vbo=%u)",
         gShader.program, gShader.vao, gShader.vbo);
    return true;
}

void renderShaderPass(GLuint sourceTextureId, float deltaTimeSec) {
    if (!gShader.configLoaded) {
        loadOrCreateConfig();
    }
    float dt = (deltaTimeSec > 0.0f && deltaTimeSec < 0.25f) ? deltaTimeSec : (1.0f / 60.0f);
    pollLiveConfigReload(dt);

    if (!gShader.cfg.enabled) return;
    if (!gShader.initialized && !initShaderPipeline()) return;
    if (gShader.program == 0 || gShader.vao == 0 || sourceTextureId == 0) return;

    gShader.timeSec += dt;

    float texW = (gShader.screenWidth > 0) ? static_cast<float>(gShader.screenWidth) : 1280.0f;
    float texH = (gShader.screenHeight > 0) ? static_cast<float>(gShader.screenHeight) : 720.0f;

    GLint prevProgram = 0;
    GLint prevActiveTex = 0;
    GLint prevTex2D = 0;
    GLint prevVao = 0;

    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTex);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex2D);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);

    glUseProgram(gShader.program);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sourceTextureId);

    if (gShader.locScreenTex   >= 0) glUniform1i(gShader.locScreenTex, 0);
    if (gShader.locTexelSize   >= 0) glUniform2f(gShader.locTexelSize, 1.0f / texW, 1.0f / texH);
    if (gShader.locTime        >= 0) glUniform1f(gShader.locTime, gShader.timeSec);
    if (gShader.locBloom       >= 0) glUniform1f(gShader.locBloom, gShader.cfg.bloomStrength);
    if (gShader.locWave        >= 0) glUniform1f(gShader.locWave, gShader.cfg.waveStrength);
    if (gShader.locSaturation  >= 0) glUniform1f(gShader.locSaturation, gShader.cfg.saturation);
    if (gShader.locContrast    >= 0) glUniform1f(gShader.locContrast, gShader.cfg.contrast);
    if (gShader.locShadowStr   >= 0) glUniform1f(gShader.locShadowStr, gShader.cfg.shadowStrength);
    if (gShader.locShadowSoft  >= 0) glUniform1f(gShader.locShadowSoft, gShader.cfg.shadowSoftness);
    if (gShader.locLightDir    >= 0) glUniform2f(gShader.locLightDir, gShader.cfg.lightDirX, gShader.cfg.lightDirY);
    if (gShader.locSharpen     >= 0) glUniform1f(gShader.locSharpen, gShader.cfg.sharpenStrength);
    if (gShader.locSkipHudMask >= 0) glUniform1i(gShader.locSkipHudMask, gShader.cfg.skipHudMask);
    if (gShader.locEnabled     >= 0) glUniform1i(gShader.locEnabled, gShader.cfg.enabled ? 1 : 0);

    glBindVertexArray(gShader.vao);
    glDrawArrays(GL_TRIANGLES, 0, 6);

    glBindVertexArray(static_cast<GLuint>(prevVao));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex2D));
    glActiveTexture(static_cast<GLenum>(prevActiveTex));
    glUseProgram(static_cast<GLuint>(prevProgram));
}

void applyPostProcessOnCurrentFramebuffer(EGLDisplay dpy, EGLSurface surface) {
    if (!gShader.configLoaded) {
        loadOrCreateConfig();
    }
    pollLiveConfigReload(1.0f / 60.0f);
    if (!gShader.cfg.enabled) return;

    EGLContext ctx = eglGetCurrentContext();
    if (dpy == EGL_NO_DISPLAY || surface == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT) {
        return;
    }

    EGLint width = 0;
    EGLint height = 0;
    if (!eglQuerySurface(dpy, surface, EGL_WIDTH, &width) ||
        !eglQuerySurface(dpy, surface, EGL_HEIGHT, &height) ||
        width <= 0 || height <= 0) {
        return;
    }

    if (!initShaderPipeline()) return;
    if (!ensureScreenTexture(width, height)) return;

    GLint prevActiveTex = 0;
    GLint prevTex2D = 0;
    GLint prevFbo = 0;
    GLint prevViewport[4] = {0, 0, width, height};
    GLboolean prevDepthTest = glIsEnabled(GL_DEPTH_TEST);
    GLboolean prevBlend = glIsEnabled(GL_BLEND);

    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTex);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex2D);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_VIEWPORT, prevViewport);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, width, height);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, gShader.screenTex);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, width, height);

    if (prevDepthTest) glDisable(GL_DEPTH_TEST);
    if (prevBlend) glDisable(GL_BLEND);

    renderShaderPass(gShader.screenTex, 1.0f / 60.0f);

    if (prevDepthTest) glEnable(GL_DEPTH_TEST);
    if (prevBlend) glEnable(GL_BLEND);

    glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex2D));
    glActiveTexture(static_cast<GLenum>(prevActiveTex));
}

EGLBoolean HookedEglSwapBuffers(EGLDisplay dpy, EGLSurface surface) {
    applyPostProcessOnCurrentFramebuffer(dpy, surface);
    if (gOrigEglSwapBuffers) {
        return gOrigEglSwapBuffers(dpy, surface);
    }
    return EGL_FALSE;
}

bool installInlineHook(void* target, void* replacement, void** outTrampoline) {
    if (!target || !replacement) return false;
#if defined(__aarch64__)
    const long pageSize = sysconf(_SC_PAGESIZE);
    if (pageSize <= 0) return false;

    uintptr_t addr = reinterpret_cast<uintptr_t>(target);
    uintptr_t pageStart = addr & ~(static_cast<uintptr_t>(pageSize) - 1);

    void* trampMem = mmap(nullptr, static_cast<size_t>(pageSize),
                          PROT_READ | PROT_WRITE | PROT_EXEC,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (trampMem == MAP_FAILED) {
        LOGE("mmap trampoline gagal");
        return false;
    }

    uint32_t* trampCode = reinterpret_cast<uint32_t*>(trampMem);
    std::memcpy(trampCode, target, 16);
    uintptr_t afterHook = addr + 16;
    trampCode[4] = 0x58000050;
    trampCode[5] = 0xD61F0200;
    std::memcpy(&trampCode[6], &afterHook, sizeof(afterHook));
    __builtin___clear_cache(reinterpret_cast<char*>(trampMem),
                            reinterpret_cast<char*>(trampMem) + 32);

    if (mprotect(reinterpret_cast<void*>(pageStart), static_cast<size_t>(pageSize * 2),
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        munmap(trampMem, static_cast<size_t>(pageSize));
        LOGE("mprotect gagal pada %p", target);
        return false;
    }

    uint32_t* code = reinterpret_cast<uint32_t*>(target);
    uint64_t dest = reinterpret_cast<uint64_t>(replacement);

    code[0] = 0x58000050;
    code[1] = 0xD61F0200;
    std::memcpy(&code[2], &dest, sizeof(dest));

    __builtin___clear_cache(reinterpret_cast<char*>(target),
                            reinterpret_cast<char*>(target) + 16);

    if (outTrampoline) {
        *outTrampoline = trampMem;
    }
    return true;
#else
    return false;
#endif
}

void installEglSwapBuffersHook() {
    if (gHookInstalled) return;

    void* eglHandle = dlopen("libEGL.so", RTLD_NOW);
    if (!eglHandle) {
        LOGE("Gagal membuka libEGL.so");
        return;
    }

    void* swapSym = dlsym(eglHandle, "eglSwapBuffers");
    if (!swapSym) {
        LOGE("Gagal menemukan simbol eglSwapBuffers");
        return;
    }

    void* trampolinePtr = nullptr;
    if (installInlineHook(swapSym, reinterpret_cast<void*>(HookedEglSwapBuffers), &trampolinePtr) &&
        trampolinePtr != nullptr) {
        gOrigEglSwapBuffers = reinterpret_cast<EglSwapBuffersFn>(trampolinePtr);
        gHookInstalled = true;
        LOGI("Hook eglSwapBuffers berhasil dipasang (trampoline=%p)", trampolinePtr);
    } else {
        LOGE("Gagal memasang inline hook pada eglSwapBuffers");
    }
}

}

extern "C" void modernshaderV1_SetConfigPath(const char* path) {
    if (path && path[0] != '\0') {
        gShader.activeConfigPath = path;
        loadOrCreateConfig();
    }
}

extern "C" int modernshaderV1_LoadConfig() {
    return loadOrCreateConfig() ? 1 : 0;
}

extern "C" int modernshaderV1_SaveConfig() {
    std::string target = gShader.activeConfigPath;
    if (target.empty()) {
        auto candidates = getCandidateConfigPaths();
        if (!candidates.empty()) target = candidates[0];
    }
    return writeIniFile(target) ? 1 : 0;
}

extern "C" void modernshaderV1_ToggleMenu(int visible) {
    gShader.cfg.menuVisible = (visible != 0) ? 1 : 0;
    logCurrentIngameControlState(gShader.cfg.menuVisible ? "Menu Dibuka" : "Menu Ditutup");
    modernshaderV1_SaveConfig();
}

extern "C" void modernshaderV1_SelectNextParam() {
    gShader.cfg.selectedParam = (gShader.cfg.selectedParam + 1) % 9;
    logCurrentIngameControlState("Pilih Parameter Berikutnya");
    modernshaderV1_SaveConfig();
}

extern "C" void modernshaderV1_SelectPrevParam() {
    gShader.cfg.selectedParam = (gShader.cfg.selectedParam + 8) % 9;
    logCurrentIngameControlState("Pilih Parameter Sebelumnya");
    modernshaderV1_SaveConfig();
}

extern "C" float modernshaderV1_AdjustSelectedValue(float delta) {
    float val = adjustParameterStep(gShader.cfg.selectedParam, delta);
    logCurrentIngameControlState("Ubah Nilai Parameter");
    modernshaderV1_SaveConfig();
    return val;
}

extern "C" void modernshaderV1_SetSharpenStrength(float sharpen) {
    gShader.cfg.sharpenStrength = std::fmax(0.0f, std::fmin(2.0f, sharpen));
    logCurrentIngameControlState("Set SharpenStrength");
    modernshaderV1_SaveConfig();
}

extern "C" void modernshaderV1_SetParams(float bloom, float wave, float sat, float contrast, int skipHud) {
    gShader.cfg.bloomStrength = bloom;
    gShader.cfg.waveStrength  = wave;
    gShader.cfg.saturation    = sat;
    gShader.cfg.contrast      = contrast;
    gShader.cfg.skipHudMask   = (skipHud != 0) ? 1 : 0;
    modernshaderV1_SaveConfig();
}

extern "C" void modernshaderV1_SetShadowParams(float shadowStr, float shadowSoft, float lightX, float lightY) {
    gShader.cfg.shadowStrength = shadowStr;
    gShader.cfg.shadowSoftness = shadowSoft;
    gShader.cfg.lightDirX      = lightX;
    gShader.cfg.lightDirY      = lightY;
    modernshaderV1_SaveConfig();
}

extern "C" void modernshaderV1_ApplyPreset(int presetIndex) {
    int p = (presetIndex < 0) ? 0 : (presetIndex > 2 ? 2 : presetIndex);
    applyPresetInternal(p);
    logCurrentIngameControlState("Terapkan Preset");
    modernshaderV1_SaveConfig();
}

extern "C" void modernshaderV1_ResetDefaults() {
    applyPresetInternal(0);
    logCurrentIngameControlState("Reset Default");
    modernshaderV1_SaveConfig();
}

extern "C" void modernshaderV1_SetEnabled(int enabled) {
    gShader.cfg.enabled = (enabled != 0);
    logCurrentIngameControlState(gShader.cfg.enabled ? "Aktifkan Shader" : "Nonaktifkan Shader");
    modernshaderV1_SaveConfig();
}

extern "C" void modernshaderV1_RenderFrame(unsigned int texId, float dt) {
    renderShaderPass(static_cast<GLuint>(texId), dt);
}

extern "C" void OnModLoad() {
    LOGI("OnModLoad: modernshaderV1 dimuat");
    loadOrCreateConfig();
    installEglSwapBuffersHook();
}
