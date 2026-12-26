// main.cpp - Full replacement template untuk ModernShader (AML 2.10 64-bit / arm64-v8a)
#include <GLES3/gl3.h>
#include <android/log.h>
#include <cmath>
#include <cstdint>
#include <cstring>

#ifndef LOG_TAG
#define LOG_TAG "ModernShaderAML"
#endif

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

// Jika proyekmu sudah punya header AML sendiri (misalnya #include "mod/aml.h"),
// kamu bisa meng-uncomment baris di bawah sesuai struktur folder proyekmu.
// #include "mod/aml.h"

namespace {

struct ShaderConfig {
    float bloomStrength = 0.25f;   // 0.0 - 1.0 (sesuai slider bloom)
    float waveStrength  = 1.00f;   // 0.0 - 2.0 (intensitas riak/gelombang)
    float saturation    = 1.12f;   // 1.0 = normal, >1.0 lebih hidup
    float contrast      = 1.06f;   // 1.0 = normal
    int   skipHudMask   = 1;       // 1 = cegah shading masuk ke area HUD utama
    bool  enabled       = true;
};

struct ShaderState {
    GLuint program        = 0;
    GLuint vao            = 0;
    GLuint vbo            = 0;
    GLint  locScreenTex   = -1;
    GLint  locTime        = -1;
    GLint  locBloom       = -1;
    GLint  locWave        = -1;
    GLint  locSaturation  = -1;
    GLint  locContrast    = -1;
    GLint  locSkipHudMask = -1;
    GLint  locEnabled     = -1;
    float  timeSec        = 0.0f;
    bool   initialized    = false;
    ShaderConfig cfg;
};

ShaderState gShader;

// Vertex Shader (GLSL ES 3.00)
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

// Fragment Shader (GLSL ES 3.00) - Visual enhancement + proteksi area HUD
static const char* kFragmentShaderSrc = R"GLSL(#version 300 es
precision mediump float;

in vec2 vTexCoord;
out vec4 fragColor;

uniform sampler2D uScreenTex;
uniform float uTime;
uniform float uBloomStrength;
uniform float uWaveStrength;
uniform float uSaturation;
uniform float uContrast;
uniform int uSkipHudMask;
uniform int uEnabled;

bool isHudRegion(vec2 uv) {
    // Area pojok kiri atas (Radar/Minimap)
    bool topLeftHud = (uv.x < 0.25 && uv.y > 0.70);
    // Area pojok kanan atas (Jam, uang, health/armor, ikon senjata)
    bool topRightHud = (uv.x > 0.70 && uv.y > 0.70);
    return (topLeftHud || topRightHud);
}

vec3 applyVisualEnhancement(vec2 uv) {
    // Gelombang/riak halus berbasis waktu
    float w1 = sin((uv.x + uv.y) * 80.0 + uTime * 2.5);
    float w2 = sin(uv.y * 260.0 - uTime * 3.0 + uv.x * 80.0);
    float waveOffset = (w1 * 0.5 + w2 * 0.5) * 0.0012 * uWaveStrength;

    vec2 sampleUv = clamp(uv + vec2(waveOffset, waveOffset * 0.65), 0.001, 0.999);
    vec3 col = texture(uScreenTex, sampleUv).rgb;

    // Vibrance / saturasi terkontrol
    float luma = dot(col, vec3(0.299, 0.587, 0.114));
    col = mix(vec3(luma), col, uSaturation);

    // Kontras halus
    col = (col - 0.5) * uContrast + 0.5;

    // Soft bloom ringan pada area terang
    vec3 bright = max(col - vec3(0.76), vec3(0.0));
    col += bright * (0.35 * uBloomStrength);

    // Soft tone mapping agar highlight tidak pecah/clipping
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

    // Fullscreen quad: x, y, u, v (6 vertex = 2 segitiga)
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
    gShader.locTime        = glGetUniformLocation(prog, "uTime");
    gShader.locBloom       = glGetUniformLocation(prog, "uBloomStrength");
    gShader.locWave        = glGetUniformLocation(prog, "uWaveStrength");
    gShader.locSaturation  = glGetUniformLocation(prog, "uSaturation");
    gShader.locContrast    = glGetUniformLocation(prog, "uContrast");
    gShader.locSkipHudMask = glGetUniformLocation(prog, "uSkipHudMask");
    gShader.locEnabled     = glGetUniformLocation(prog, "uEnabled");

    gShader.initialized = true;
    LOGI("ModernShader berhasil diinisialisasi (program=%u, vao=%u, vbo=%u)",
         gShader.program, gShader.vao, gShader.vbo);
    return true;
}

// Panggil fungsi ini saat frame render berjalan dengan texture layar/FBO aktif
void renderShaderPass(GLuint sourceTextureId, float deltaTimeSec) {
    if (!gShader.cfg.enabled) return;
    if (!gShader.initialized && !initShaderPipeline()) return;
    if (gShader.program == 0 || gShader.vao == 0 || sourceTextureId == 0) return;

    gShader.timeSec += (deltaTimeSec > 0.0f && deltaTimeSec < 0.25f) ? deltaTimeSec : (1.0f / 60.0f);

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
    if (gShader.locTime        >= 0) glUniform1f(gShader.locTime, gShader.timeSec);
    if (gShader.locBloom       >= 0) glUniform1f(gShader.locBloom, gShader.cfg.bloomStrength);
    if (gShader.locWave        >= 0) glUniform1f(gShader.locWave, gShader.cfg.waveStrength);
    if (gShader.locSaturation  >= 0) glUniform1f(gShader.locSaturation, gShader.cfg.saturation);
    if (gShader.locContrast    >= 0) glUniform1f(gShader.locContrast, gShader.cfg.contrast);
    if (gShader.locSkipHudMask >= 0) glUniform1i(gShader.locSkipHudMask, gShader.cfg.skipHudMask);
    if (gShader.locEnabled     >= 0) glUniform1i(gShader.locEnabled, gShader.cfg.enabled ? 1 : 0);

    glBindVertexArray(gShader.vao);
    glDrawArrays(GL_TRIANGLES, 0, 6);

    glBindVertexArray(static_cast<GLuint>(prevVao));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex2D));
    glActiveTexture(static_cast<GLenum>(prevActiveTex));
    glUseProgram(static_cast<GLuint>(prevProgram));
}

} // namespace

// API opsional agar bisa dipanggil dari menu/config mod
extern "C" void ModernShader_SetParams(float bloom, float wave, float sat, float contrast, int skipHud) {
    gShader.cfg.bloomStrength = bloom;
    gShader.cfg.waveStrength  = wave;
    gShader.cfg.saturation    = sat;
    gShader.cfg.contrast      = contrast;
    gShader.cfg.skipHudMask   = skipHud;
}

extern "C" void ModernShader_SetEnabled(int enabled) {
    gShader.cfg.enabled = (enabled != 0);
}

extern "C" void ModernShader_RenderFrame(unsigned int texId, float dt) {
    renderShaderPass(static_cast<GLuint>(texId), dt);
}

// Entry point standar mod AML
extern "C" void OnModLoad() {
    LOGI("OnModLoad: ModernShader AML 64-bit dimuat");
    // Jika ingin inisialisasi awal saat konteks GL sudah siap,
    // panggil initShaderPipeline() di hook render frame utama game.
}
