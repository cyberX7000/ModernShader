#include <mod/amlmod.h>
#include <mod/config.h>
#include <mod/logger.h>
#include <mod/isautils.h>
#include <GLES2/gl2.h>
#include <EGL/egl.h>
#include <cstring>
#include <string>
#include <cstdint>
#include <ctime>

MYMODCFG(net.bro.bloomwater, Bloom Water Shader, 1.0, Bro)
NEEDGAME(com.rockstargames.gtasa)

BEGIN_DEPLIST()
    ADD_DEPENDENCY_VER(net.rusjj.aml, 1.4.0)
END_DEPLIST()

float gBloom = 0.30f;
float gWaterRefl = 0.45f, gWaterWave = 0.50f;
ISAUtils* sautils = nullptr;

void OnBloomChanged(int, int n, void*) { gBloom = n / 100.0f; }
void OnWaterReflChanged(int, int n, void*) { gWaterRefl = n / 100.0f; }
void OnWaterWaveChanged(int, int n, void*) { gWaterWave = n / 100.0f; }

typedef unsigned int (*SwapBuffersFn)(void* dpy, void* surf);
SwapBuffersFn origSwapBuffers = nullptr;
typedef void (*DrawFn)();
DrawFn origHudDraw = nullptr;
DrawFn origHudAfterFade = nullptr;
DrawFn origTouchDraw = nullptr;
DrawFn origRender2d = nullptr;
bool gAnyHooked = false;
bool gAppliedThisFrame = false;
int gFramesSinceApply = 0;
int gSurfW = 0, gSurfH = 0;
GLuint gProgram = 0, gTexture = 0;
bool gShaderFailed = false;
EGLContext gCtx = EGL_NO_CONTEXT;
GLint gTexW = 0, gTexH = 0;
uint32_t gLastPostHash = 0;
bool gHasPostHash = false;

float TimeNow()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (float)(ts.tv_sec % 3600) + ts.tv_nsec / 1000000000.0f;
}

uint32_t FrameHash(int w, int h)
{
    static unsigned char px[32 * 32 * 4];
    glReadPixels(w / 2 - 16, h / 2 - 16, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, px);
    uint32_t hash = 2166136261u;
    for (int i = 0; i < 32 * 32 * 4; i += 16) {
        hash ^= px[i];
        hash *= 16777619u;
    }
    return hash;
}

GLuint CompileShader(GLenum type, const char* src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {};
        glGetShaderInfoLog(s, sizeof(log) - 1, nullptr, log);
        logger->Error("Shader compile gagal: %s", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

bool InitPostFX()
{
    const char* vsSrc = R"GLSL(
attribute vec2 aPos;
varying vec2 vUv;
void main() {
    vUv = aPos * 0.5 + 0.5;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)GLSL";
    const char* fsSrc = R"GLSL(
precision mediump float;
varying vec2 vUv;
uniform sampler2D uTex;
uniform vec2 uTexel;
uniform float uBloom;
uniform float uTime;
uniform float uWaterRefl;
uniform float uWaterWave;
void main() {
    vec3 c = texture2D(uTex, vUv).rgb;
    float blueness = c.b - c.r;
    float greenness = c.g - c.r;
    float water = smoothstep(0.04, 0.14, blueness)
                * smoothstep(-0.02, 0.06, greenness)
                * smoothstep(0.72, 0.48, vUv.y);
    if (water > 0.01 && uWaterRefl > 0.01) {
        float amp = 0.012 * uWaterWave;
        float w1 = sin(vUv.y * 140.0 + uTime * 2.6
                 + sin(vUv.x * 60.0 + uTime * 1.7) * 2.0);
        float w2 = sin(vUv.y * 260.0 - uTime * 3.8
                 + vUv.x * 90.0);
        float w3 = sin((vUv.x + vUv.y) * 90.0
                 + uTime * 1.3);
        vec2 ruv = vUv;
        ruv.x += (w1 * 0.7 + w2 * 0.3) * amp;
        ruv.y = vUv.y + 0.16
              + (w3 * 0.5 + w1 * 0.5) * amp * 1.6;
        ruv = clamp(ruv, vec2(0.001), vec2(0.999));
        vec3 refl = texture2D(uTex, ruv).rgb;
        vec2 ruv2 = ruv + vec2(0.0, uTexel.y * 4.0);
        ruv2 = clamp(ruv2, vec2(0.001), vec2(0.999));
        vec3 refl2 = texture2D(uTex, ruv2).rgb;
        refl = mix(refl, refl2, 0.5);
        float sparkle = smoothstep(0.75, 1.0, w2)
                      * 0.12 * uWaterWave;
        c = mix(c, refl, water * uWaterRefl);
        c += sparkle * water;
    }
    vec2 b = uTexel * 6.0;
    vec3 glow = texture2D(uTex, vUv + vec2(b.x, b.y)).rgb
              + texture2D(uTex, vUv + vec2(-b.x, b.y)).rgb
              + texture2D(uTex, vUv + vec2(b.x, -b.y)).rgb
              + texture2D(uTex, vUv + vec2(-b.x, -b.y)).rgb
              + texture2D(uTex, vUv + vec2(b.x * 2.0, 0.0)).rgb
              + texture2D(uTex, vUv + vec2(-b.x * 2.0, 0.0)).rgb
              + texture2D(uTex, vUv + vec2(0.0, b.y * 2.0)).rgb
              + texture2D(uTex, vUv + vec2(0.0, -b.y * 2.0)).rgb;
    glow *= 0.125;
    float lum = dot(glow, vec3(0.299, 0.587, 0.114));
    c += glow * smoothstep(0.72, 1.0, lum) * uBloom;
    gl_FragColor = vec4(clamp(c, 0.0, 1.0), 1.0);
}
)GLSL";
    GLuint vs = CompileShader(GL_VERTEX_SHADER, vsSrc);
    GLuint fs = CompileShader(GL_FRAGMENT_SHADER, fsSrc);
    if (!vs || !fs) return false;
    gProgram = glCreateProgram();
    glAttachShader(gProgram, vs);
    glAttachShader(gProgram, fs);
    glLinkProgram(gProgram);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(gProgram, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512] = {};
        glGetProgramInfoLog(gProgram, sizeof(log) - 1, nullptr, log);
        logger->Error("Program link gagal: %s", log);
        gProgram = 0;
        return false;
    }
    glGenTextures(1, &gTexture);
    glBindTexture(GL_TEXTURE_2D, gTexture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gTexW = gTexH = 0;
    logger->Info("PostFX init OK");
    return true;
}

void ApplyPostFX(int w, int h, bool checkStatic)
{
    if (w < 100 || h < 100) return;
    EGLContext ctx = eglGetCurrentContext();
    if (ctx == EGL_NO_CONTEXT) return;
    if (checkStatic && gHasPostHash && FrameHash(w, h) == gLastPostHash)
        return;
    if (ctx != gCtx) { gCtx = ctx; gProgram = 0; gTexture = 0; gShaderFailed = false; }
    if (!gProgram && !gShaderFailed && !InitPostFX()) gShaderFailed = true;
    if (!gProgram) return;

    GLint prevProgram = 0, prevFbo = 0, prevTex = 0, prevActive = 0;
    GLint prevArrayBuf = 0, prevElemBuf = 0, vp[4];
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActive);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevArrayBuf);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prevElemBuf);
    glGetIntegerv(GL_VIEWPORT, vp);
    GLboolean wasDepth = glIsEnabled(GL_DEPTH_TEST);
    GLboolean wasBlend = glIsEnabled(GL_BLEND);
    GLboolean wasScissor = glIsEnabled(GL_SCISSOR_TEST);
    GLboolean wasCull = glIsEnabled(GL_CULL_FACE);
    GLboolean depthMask = GL_TRUE, colorMask[4] = {1,1,1,1};
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
    glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);

    glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
    glBindTexture(GL_TEXTURE_2D, gTexture);
    GLint alphaBits = 0;
    glGetIntegerv(GL_ALPHA_BITS, &alphaBits);
    GLenum fmt = alphaBits > 0 ? GL_RGBA : GL_RGB;
    if (w == gTexW && h == gTexH)
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h);
    else {
        glCopyTexImage2D(GL_TEXTURE_2D, 0, fmt, 0, 0, w, h, 0);
        gTexW = w; gTexH = h;
    }

    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(0, 0, w, h);
    glUseProgram(gProgram);
    glUniform1i(glGetUniformLocation(gProgram, "uTex"), 0);
    glUniform2f(glGetUniformLocation(gProgram, "uTexel"), 1.0f / w, 1.0f / h);
    glUniform1f(glGetUniformLocation(gProgram, "uBloom"), gBloom);
    glUniform1f(glGetUniformLocation(gProgram, "uTime"), TimeNow());
    glUniform1f(glGetUniformLocation(gProgram, "uWaterRefl"), gWaterRefl);
    glUniform1f(glGetUniformLocation(gProgram, "uWaterWave"), gWaterWave);

    static const float verts[] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
    GLint aPos = glGetAttribLocation(gProgram, "aPos");
    GLint maxAttribs = 0;
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &maxAttribs);
    bool attribWas[16] = {};
    if (maxAttribs > 16) maxAttribs = 16;
    for (GLint i = 0; i < maxAttribs; i++) {
        GLint en = 0;
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &en);
        attribWas[i] = en != 0;
        if (i != aPos && en) glDisableVertexAttribArray(i);
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableVertexAttribArray(aPos);
    glVertexAttribPointer(aPos, 2, GL_FLOAT, GL_FALSE, 0, verts);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    if (checkStatic) {
        gLastPostHash = FrameHash(w, h);
        gHasPostHash = true;
    }

    for (GLint i = 0; i < maxAttribs; i++) {
        if (attribWas[i]) glEnableVertexAttribArray(i);
        else glDisableVertexAttribArray(i);
    }
    glBindBuffer(GL_ARRAY_BUFFER, prevArrayBuf);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, prevElemBuf);
    glBindTexture(GL_TEXTURE_2D, prevTex);
    glActiveTexture(prevActive);
    glUseProgram(prevProgram);
    glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glDepthMask(depthMask);
    glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
    if (wasDepth) glEnable(GL_DEPTH_TEST);
    if (wasBlend) glEnable(GL_BLEND);
    if (wasScissor) glEnable(GL_SCISSOR_TEST);
    if (wasCull) glEnable(GL_CULL_FACE);
}

void ApplyOnce()
{
    if (gAppliedThisFrame) return;
    gAppliedThisFrame = true;
    gFramesSinceApply = 0;
    gHasPostHash = false;
    if (gSurfW > 0 && gSurfH > 0)
        ApplyPostFX(gSurfW, gSurfH, false);
}

void HookedHudDraw() { ApplyOnce(); origHudDraw(); }
void HookedHudAfterFade() { ApplyOnce(); origHudAfterFade(); }
void HookedTouchDraw() { ApplyOnce(); origTouchDraw(); }
void HookedRender2d() { ApplyOnce(); origRender2d(); }

unsigned int HookedSwapBuffers(void* dpy, void* surf)
{
    EGLint w = 0, h = 0;
    if (eglQuerySurface((EGLDisplay)dpy, (EGLSurface)surf, EGL_WIDTH, &w) &&
        eglQuerySurface((EGLDisplay)dpy, (EGLSurface)surf, EGL_HEIGHT, &h)) {
        gSurfW = w; gSurfH = h;
        if (!gAppliedThisFrame) {
            gFramesSinceApply++;
            if (!gAnyHooked || gFramesSinceApply > 90)
                ApplyPostFX(w, h, true);
        }
    }
    gAppliedThisFrame = false;
    return origSwapBuffers(dpy, surf);
}

bool HookSym(void* game, const char* sym, void* hook, void** orig)
{
    uintptr_t addr = game ? aml->GetSym(game, sym) : 0;
    if (addr && aml->Hook((void*)addr, hook, orig)) {
        logger->Info("Hooked %s OK", sym);
        return true;
    }
    logger->Error("Gagal hook %s", sym);
    return false;
}

ON_MOD_PRELOAD()
{
    logger->SetTag("BloomWater");
}

ON_MOD_LOAD()
{
    logger->Info("BloomWater loaded");
    sautils = (ISAUtils*)GetInterface("SAUtils");
    if (sautils) {
        sautils->AddSliderItem(SetType_Mods, "Bloom Soft", 30, 0, 100, OnBloomChanged);
        sautils->AddSliderItem(SetType_Mods, "Water Reflection", 45, 0, 100, OnWaterReflChanged);
        sautils->AddSliderItem(SetType_Mods, "Water Wave", 50, 0, 100, OnWaterWaveChanged);
        logger->Info("SAUtils OK, sliders added");
    } else {
        logger->Error("SAUtils not found!");
    }
    void* game = aml->GetLibHandle("libGTASA.so");
    gAnyHooked = HookSym(game, "_Z13Render2dStuffv",
        (void*)HookedRender2d, (void**)&origRender2d);
    gAnyHooked |= HookSym(game, "_ZN4CHud4DrawEv",
        (void*)HookedHudDraw, (void**)&origHudDraw);
    gAnyHooked |= HookSym(game, "_ZN4CHud13DrawAfterFadeEv",
        (void*)HookedHudAfterFade, (void**)&origHudAfterFade);
    gAnyHooked |= HookSym(game, "_ZN15CTouchInterface4DrawEv",
        (void*)HookedTouchDraw, (void**)&origTouchDraw);
    void* egl = aml->GetLibHandle("libEGL.so");
    uintptr_t swapSym = egl ? aml->GetSym(egl, "eglSwapBuffers") : 0;
    if (swapSym && aml->Hook((void*)swapSym,
            (void*)HookedSwapBuffers, (void**)&origSwapBuffers))
        logger->Info("eglSwapBuffers hooked OK");
    else
        logger->Error("Failed to hook eglSwapBuffers!");
    uintptr_t pGame = aml->GetLib("libGTASA.so");
    if (!pGame) { logger->Error("libGTASA.so not found!"); return; }
    logger->Info("libGTASA.so at 0x%lx", (unsigned long)pGame);
}
