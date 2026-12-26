#include <mod/amlmod.h>
#include <mod/config.h>
#include <mod/logger.h>
#include <mod/isautils.h>
#include <GLES2/gl2.h>
#include <EGL/egl.h>
#include <cstdint>
#include <ctime>

MYMODCFG(net.bro.modernshader, ModernShadersV1, 1.0, Bro)
NEEDGAME(com.rockstargames.gtasa)

BEGIN_DEPLIST()
    ADD_DEPENDENCY_VER(net.rusjj.aml, 1.4.0)
END_DEPLIST()

float gBloom = 0.25f, gWave = 1.00f, gSharp = 0.40f;
float gSat = 1.12f, gContrast = 1.06f;
ISAUtils* sautils = nullptr;

void OnBloom(int, int n, void*) { gBloom = n / 100.0f; }
void OnWave(int, int n, void*) { gWave = n / 100.0f; }
void OnSharp(int, int n, void*) { gSharp = n / 100.0f; }
void OnSat(int, int n, void*) { gSat = n / 100.0f; }
void OnContrast(int, int n, void*) { gContrast = n / 100.0f; }

typedef unsigned int (*SwapFn)(void*, void*);
SwapFn origSwap = nullptr;
typedef void (*DrawFn)();
DrawFn origHud = nullptr, origFade = nullptr;
DrawFn origTouch = nullptr, orig2d = nullptr;
bool gAnyHooked = false, gApplied = false;
int gSinceApply = 0, gSurfW = 0, gSurfH = 0;
GLuint gProgram = 0, gTexture = 0;
bool gFailed = false;
EGLContext gCtx = EGL_NO_CONTEXT;
GLint gTexW = 0, gTexH = 0;
uint32_t gHash = 0;
bool gHasHash = false;

float TimeNow()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (float)(ts.tv_sec % 3600)
         + ts.tv_nsec / 1000000000.0f;
}

uint32_t FrameHash(int w, int h)
{
    static unsigned char px[32 * 32 * 4];
    glReadPixels(w / 2 - 16, h / 2 - 16,
                 32, 32, GL_RGBA,
                 GL_UNSIGNED_BYTE, px);
    uint32_t hash = 2166136261u;
    for (int i = 0; i < 32 * 32 * 4; i += 16) {
        hash ^= px[i];
        hash *= 16777619u;
    }
    return hash;
}

GLuint Compile(GLenum type, const char* src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {};
        glGetShaderInfoLog(s, 511, nullptr, log);
        logger->Error("Shader gagal: %s", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

bool InitFX()
{
    const char* vs = R"GLSL(
attribute vec2 aPos;
varying vec2 vUv;
void main() {
    vUv = aPos * 0.5 + 0.5;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)GLSL";
    const char* fs = R"GLSL(
precision mediump float;
varying vec2 vUv;
uniform sampler2D uTex;
uniform vec2 uTexel;
uniform float uTime;
uniform float uBloom;
uniform float uWave;
uniform float uSharp;
uniform float uSat;
uniform float uContrast;
vec3 sampleAt(vec2 uv) {
    return texture2D(uTex,
        clamp(uv, vec2(0.001), vec2(0.999))).rgb;
}
void main() {
    vec3 c = sampleAt(vUv);
    float blue = c.b - c.r;
    float green = c.g - c.r;
    float water = smoothstep(0.04, 0.14, blue)
                * smoothstep(-0.02, 0.06, green)
                * smoothstep(0.72, 0.48, vUv.y);
    if (water > 0.01) {
        float amp = 0.012 * uWave;
        float w1 = sin(vUv.y * 140.0 + uTime * 2.6
                 + sin(vUv.x * 60.0
                 + uTime * 1.7) * 2.0);
        float w2 = sin(vUv.y * 260.0
                 - uTime * 3.8 + vUv.x * 90.0);
        float w3 = sin((vUv.x + vUv.y) * 90.0
                 + uTime * 1.3);
        vec2 ruv = vUv;
        ruv.x += (w1 * 0.7 + w2 * 0.3) * amp;
        ruv.y = vUv.y + 0.16
              + (w3 * 0.5 + w1 * 0.5) * amp * 1.6;
        vec3 refl = sampleAt(ruv);
        refl = mix(refl,
            sampleAt(ruv + vec2(0.0, uTexel.y * 4.0)),
            0.5);
        float spark = smoothstep(0.75, 1.0, w2)
                    * 0.12 * uWave;
        c = mix(c, refl, water * 0.45);
        c += spark * water;
    }
    vec3 blur = sampleAt(vUv + vec2(uTexel.x, 0.0))
              + sampleAt(vUv - vec2(uTexel.x, 0.0))
              + sampleAt(vUv + vec2(0.0, uTexel.y))
              + sampleAt(vUv - vec2(0.0, uTexel.y));
    blur *= 0.25;
    c += (c - blur) * uSharp;
    vec2 b = uTexel * 6.0;
    vec3 glow = sampleAt(vUv + vec2(b.x, b.y))
              + sampleAt(vUv + vec2(-b.x, b.y))
              + sampleAt(vUv + vec2(b.x, -b.y))
              + sampleAt(vUv + vec2(-b.x, -b.y))
              + sampleAt(vUv + vec2(b.x * 2.0, 0.0))
              + sampleAt(vUv + vec2(-b.x * 2.0, 0.0))
              + sampleAt(vUv + vec2(0.0, b.y * 2.0))
              + sampleAt(vUv + vec2(0.0, -b.y * 2.0));
    glow *= 0.125;
    float lum = dot(glow,
        vec3(0.299, 0.587, 0.114));
    c += glow * smoothstep(0.72, 1.0, lum) * uBloom;
    float gray = dot(c,
        vec3(0.299, 0.587, 0.114));
    c = mix(vec3(gray), c, uSat);
    c = (c - 0.5) * uContrast + 0.5;
    gl_FragColor = vec4(clamp(c, 0.0, 1.0), 1.0);
}
)GLSL";
    GLuint v = Compile(GL_VERTEX_SHADER, vs);
    GLuint f = Compile(GL_FRAGMENT_SHADER, fs);
    if (!v || !f) return false;
    gProgram = glCreateProgram();
    glAttachShader(gProgram, v);
    glAttachShader(gProgram, f);
    glLinkProgram(gProgram);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(gProgram, GL_LINK_STATUS, &ok);
    if (!ok) { gProgram = 0; return false; }
    glGenTextures(1, &gTexture);
    glBindTexture(GL_TEXTURE_2D, gTexture);
    glTexParameteri(GL_TEXTURE_2D,
        GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,
        GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,
        GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,
        GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gTexW = gTexH = 0;
    logger->Info("PostFX init OK");
    return true;
}
void ApplyFX(int w, int h, bool checkStatic)
{
    if (w < 100 || h < 100) return;
    EGLContext ctx = eglGetCurrentContext();
    if (ctx == EGL_NO_CONTEXT) return;
    if (checkStatic && gHasHash
        && FrameHash(w, h) == gHash) return;
    if (ctx != gCtx) {
        gCtx = ctx; gProgram = 0;
        gTexture = 0; gFailed = false;
    }
    if (!gProgram && !gFailed && !InitFX())
        gFailed = true;
    if (!gProgram) return;

    GLint prevProg = 0, prevFbo = 0;
    GLint prevTex = 0, prevActive = 0;
    GLint prevArr = 0, prevElem = 0, vp[4];
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActive);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevArr);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING,
                  &prevElem);
    glGetIntegerv(GL_VIEWPORT, vp);
    GLboolean wasDepth = glIsEnabled(GL_DEPTH_TEST);
    GLboolean wasBlend = glIsEnabled(GL_BLEND);
    GLboolean wasScis = glIsEnabled(GL_SCISSOR_TEST);
    GLboolean wasCull = glIsEnabled(GL_CULL_FACE);
    GLboolean dMask = GL_TRUE;
    GLboolean cMask[4] = {1, 1, 1, 1};
    glGetBooleanv(GL_DEPTH_WRITEMASK, &dMask);
    glGetBooleanv(GL_COLOR_WRITEMASK, cMask);

    glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
    glBindTexture(GL_TEXTURE_2D, gTexture);
    GLint alphaBits = 0;
    glGetIntegerv(GL_ALPHA_BITS, &alphaBits);
    GLenum fmt = alphaBits > 0 ? GL_RGBA : GL_RGB;
    if (w == gTexW && h == gTexH)
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0,
            0, 0, 0, 0, w, h);
    else {
        glCopyTexImage2D(GL_TEXTURE_2D, 0, fmt,
            0, 0, w, h, 0);
        gTexW = w; gTexH = h;
    }

    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(1, 1, 1, 1);
    glViewport(0, 0, w, h);
    glUseProgram(gProgram);
    glUniform1i(glGetUniformLocation(
        gProgram, "uTex"), 0);
    glUniform2f(glGetUniformLocation(
        gProgram, "uTexel"),
        1.0f / w, 1.0f / h);
    glUniform1f(glGetUniformLocation(
        gProgram, "uTime"), TimeNow());
    glUniform1f(glGetUniformLocation(
        gProgram, "uBloom"), gBloom);
    glUniform1f(glGetUniformLocation(
        gProgram, "uWave"), gWave);
    glUniform1f(glGetUniformLocation(
        gProgram, "uSharp"), gSharp);
    glUniform1f(glGetUniformLocation(
        gProgram, "uSat"), gSat);
    glUniform1f(glGetUniformLocation(
        gProgram, "uContrast"), gContrast);

    static const float verts[] = {
        -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f
    };
    GLint aPos = glGetAttribLocation(gProgram, "aPos");
    GLint maxAttr = 0;
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &maxAttr);
    if (maxAttr > 16) maxAttr = 16;
    bool attrWas[16] = {};
    for (GLint i = 0; i < maxAttr; i++) {
        GLint en = 0;
        glGetVertexAttribiv(i,
            GL_VERTEX_ATTRIB_ARRAY_ENABLED, &en);
        attrWas[i] = en != 0;
        if (i != aPos && en)
            glDisableVertexAttribArray(i);
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableVertexAttribArray(aPos);
    glVertexAttribPointer(aPos, 2, GL_FLOAT,
                          GL_FALSE, 0, verts);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    if (checkStatic) {
        gHash = FrameHash(w, h);
        gHasHash = true;
    }
    for (GLint i = 0; i < maxAttr; i++) {
        if (attrWas[i]) glEnableVertexAttribArray(i);
        else glDisableVertexAttribArray(i);
    }
    glBindBuffer(GL_ARRAY_BUFFER, prevArr);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, prevElem);
    glBindTexture(GL_TEXTURE_2D, prevTex);
    glActiveTexture(prevActive);
    glUseProgram(prevProg);
    glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glDepthMask(dMask);
    glColorMask(cMask[0], cMask[1],
                cMask[2], cMask[3]);
    if (wasDepth) glEnable(GL_DEPTH_TEST);
    if (wasBlend) glEnable(GL_BLEND);
    if (wasScis) glEnable(GL_SCISSOR_TEST);
    if (wasCull) glEnable(GL_CULL_FACE);
}

void ApplyOnce()
{
    if (gApplied) return;
    gApplied = true;
    gSinceApply = 0;
    gHasHash = false;
    if (gSurfW > 0 && gSurfH > 0)
        ApplyFX(gSurfW, gSurfH, false);
}

void HookHud() { ApplyOnce(); origHud(); }
void HookFade() { ApplyOnce(); origFade(); }
void HookTouch() { ApplyOnce(); origTouch(); }
void Hook2d() { ApplyOnce(); orig2d(); }

unsigned int HookSwap(void* dpy, void* surf)
{
    EGLint w = 0, h = 0;
    if (eglQuerySurface((EGLDisplay)dpy,
            (EGLSurface)surf, EGL_WIDTH, &w)
        && eglQuerySurface((EGLDisplay)dpy,
            (EGLSurface)surf, EGL_HEIGHT, &h)) {
        gSurfW = w; gSurfH = h;
        if (!gApplied) {
            gSinceApply++;
            if (!gAnyHooked || gSinceApply > 90)
                ApplyFX(w, h, true);
        }
    }
    gApplied = false;
    return origSwap(dpy, surf);
}

bool HookSym(void* game, const char* sym,
             void* hook, void** orig)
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
    logger->SetTag("ModernShadersV1");
}

ON_MOD_LOAD()
{
    logger->Info("ModernShader loaded");
    sautils = (ISAUtils*)GetInterface("SAUtils");
    if (sautils) {
        sautils->AddSliderItem(SetType_Mods,
    "ModernShadersV1 Bloom", 25, 0, 200, OnBloom);
sautils->AddSliderItem(SetType_Mods,
    "ModernShadersV1 Water Wave", 100, 0, 300, OnWave);
sautils->AddSliderItem(SetType_Mods,
    "ModernShadersV1 Sharpening", 40, 0, 200, OnSharp);
sautils->AddSliderItem(SetType_Mods,
    "ModernShadersV1 Saturation", 112, 0, 200, OnSat);
sautils->AddSliderItem(SetType_Mods,
    "ModernShadersV1 Contrast", 106, 0, 200, OnContrast);
        logger->Info("SAUtils OK");
    } else {
        logger->Error("SAUtils not found!");
    }
    void* game = aml->GetLibHandle("libGTASA.so");
    gAnyHooked = HookSym(game, "_Z13Render2dStuffv",
        (void*)Hook2d, (void**)&orig2d);
    gAnyHooked |= HookSym(game, "_ZN4CHud4DrawEv",
        (void*)HookHud, (void**)&origHud);
    gAnyHooked |= HookSym(game,
        "_ZN4CHud13DrawAfterFadeEv",
        (void*)HookFade, (void**)&origFade);
    gAnyHooked |= HookSym(game,
        "_ZN15CTouchInterface4DrawEv",
        (void*)HookTouch, (void**)&origTouch);
    void* egl = aml->GetLibHandle("libEGL.so");
    uintptr_t swap = egl
        ? aml->GetSym(egl, "eglSwapBuffers") : 0;
    if (swap && aml->Hook((void*)swap,
            (void*)HookSwap, (void**)&origSwap))
        logger->Info("eglSwapBuffers hooked OK");
    else
        logger->Error("eglSwapBuffers hook gagal!");
}
