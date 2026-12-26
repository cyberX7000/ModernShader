#include <mod/amlmod.h>
#include <mod/config.h>
#include <mod/logger.h>
#include <mod/isautils.h>
#include <GLES2/gl2.h>
#include <EGL/egl.h>
#include <cstring>
#include <string>

MYMODCFG(net.bro.modernshader, Modern Shader GTA VI Style, 1.0, Bro)
NEEDGAME(com.rockstargames.gtasa)

BEGIN_DEPLIST()
    ADD_DEPENDENCY_VER(net.rusjj.aml, 1.4.0)
END_DEPLIST()

float gSaturation = 1.18f, gContrast = 1.08f, gBrightness = 1.04f;
float gWarmth = 0.04f, gBloom = 0.35f, gVignette = 0.25f, gSharpen = 0.30f;
ISAUtils* sautils = nullptr;

void OnSatChanged(int, int n, void*) { gSaturation = n / 50.0f; }
void OnConChanged(int, int n, void*) { gContrast   = n / 50.0f; }
void OnBriChanged(int, int n, void*) { gBrightness = n / 50.0f; }
void OnWarChanged(int, int n, void*) { gWarmth     = (n - 50) / 100.0f; }
void OnBloomChanged(int, int n, void*) { gBloom    = n / 100.0f; }
void OnVigChanged(int, int n, void*) { gVignette   = n / 100.0f; }
void OnSharpChanged(int, int n, void*) { gSharpen  = n / 100.0f; }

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
    const char* vsSrc =
        "attribute vec2 aPos;\n"
        "varying vec2 vUv;\n"
        "void main() { vUv = aPos * 0.5 + 0.5; gl_Position = vec4(aPos, 0.0, 1.0); }\n";
    const char* fsSrc =
        "precision mediump float;\n"
        "varying vec2 vUv;\n"
        "uniform sampler2D uTex;\n"
        "uniform vec2 uTexel;\n"
        "uniform float uSat;\n"
        "uniform float uCon;\n"
        "uniform float uBri;\n"
        "uniform float uWarm;\n"
        "uniform float uBloom;\n"
        "uniform float uVig;\n"
        "uniform float uSharp;\n"
        "void main() {\n"
        "  vec3 c = texture2D(uTex, vUv).rgb;\n"
        "  vec3 blur = texture2D(uTex, vUv + vec2(uTexel.x, 0.0)).rgb\n"
        "            + texture2D(uTex, vUv - vec2(uTexel.x, 0.0)).rgb\n"
        "            + texture2D(uTex, vUv + vec2(0.0, uTexel.y)).rgb\n"
        "            + texture2D(uTex, vUv - vec2(0.0, uTexel.y)).rgb;\n"
        "  blur *= 0.25;\n"
        "  c += (c - blur) * uSharp;\n"
        "  vec2 b = uTexel * 6.0;\n"
        "  vec3 glow = texture2D(uTex, vUv + vec2(b.x, b.y)).rgb\n"
        "            + texture2D(uTex, vUv + vec2(-b.x, b.y)).rgb\n"
        "            + texture2D(uTex, vUv + vec2(b.x, -b.y)).rgb\n"
        "            + texture2D(uTex, vUv + vec2(-b.x, -b.y)).rgb\n"
        "            + texture2D(uTex, vUv + vec2(b.x * 2.0, 0.0)).rgb\n"
        "            + texture2D(uTex, vUv + vec2(-b.x * 2.0, 0.0)).rgb\n"
        "            + texture2D(uTex, vUv + vec2(0.0, b.y * 2.0)).rgb\n"
        "            + texture2D(uTex, vUv + vec2(0.0, -b.y * 2.0)).rgb;\n"
        "  glow *= 0.125;\n"
        "  float lum = dot(glow, vec3(0.299, 0.587, 0.114));\n"
        "  c += glow * smoothstep(0.65, 1.0, lum) * uBloom;\n"
        "  c = (c - 0.5) * uCon + 0.5;\n"
        "  c *= uBri;\n"
        "  float gray = dot(c, vec3(0.299, 0.587, 0.114));\n"
        "  c = mix(vec3(gray), c, uSat);\n"
        "  c.r += uWarm;\n"
        "  c.b -= uWarm * 0.7;\n"
        "  float d = distance(vUv, vec2(0.5));\n"
        "  c *= 1.0 - uVig * smoothstep(0.45, 0.95, d);\n"
        "  gl_FragColor = vec4(clamp(c, 0.0, 1.0), 1.0);\n"
        "}\n";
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

void ApplyPostFX(int w, int h)
{
    if (w < 100 || h < 100) return;
    EGLContext ctx = eglGetCurrentContext();
    if (ctx == EGL_NO_CONTEXT) return;
    if (ctx != gCtx) { gCtx = ctx; gProgram = 0; gTexture = 0; gShaderFailed = false; }
    if (!gProgram && !gShaderFailed && !InitPostFX()) gShaderFailed = true;
    if (!gProgram) {
        glEnable(GL_SCISSOR_TEST);
        glScissor(w / 2 - 100, h / 2 - 100, 200, 200);
        glClearColor(1.0f, 0.0f, 1.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
        return;
    }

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
    glUniform1f(glGetUniformLocation(gProgram, "uSat"), gSaturation);
    glUniform1f(glGetUniformLocation(gProgram, "uCon"), gContrast);
    glUniform1f(glGetUniformLocation(gProgram, "uBri"), gBrightness);
    glUniform1f(glGetUniformLocation(gProgram, "uWarm"), gWarmth);
    glUniform1f(glGetUniformLocation(gProgram, "uBloom"), gBloom);
    glUniform1f(glGetUniformLocation(gProgram, "uVig"), gVignette);
    glUniform1f(glGetUniformLocation(gProgram, "uSharp"), gSharpen);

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
    if (gSurfW > 0 && gSurfH > 0)
        ApplyPostFX(gSurfW, gSurfH);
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
                ApplyPostFX(w, h);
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
    logger->SetTag("ModernShader");
}

ON_MOD_LOAD()
{
    logger->Info("ModernShader loaded - Poco X3 Pro preset");
    sautils = (ISAUtils*)GetInterface("SAUtils");
    if (sautils) {
        sautils->AddSliderItem(SetType_Mods, "Saturation V5", 59, 0, 100, OnSatChanged);
        sautils->AddSliderItem(SetType_Mods, "Contrast V3",   54, 0, 100, OnConChanged);
        sautils->AddSliderItem(SetType_Mods, "Brightness V3", 52, 0, 100, OnBriChanged);
        sautils->AddSliderItem(SetType_Mods, "Warmth V3",     54, 0, 100, OnWarChanged);
        sautils->AddSliderItem(SetType_Mods, "Bloom V3",      35, 0, 100, OnBloomChanged);
        sautils->AddSliderItem(SetType_Mods, "Vignette V4",   25, 0, 100, OnVigChanged);
        sautils->AddSliderItem(SetType_Mods, "Sharpen V4",    30, 0, 100, OnSharpChanged);
        logger->Info("SAUtils OK, sliders added");
    } else {
        logger->Error("SAUtils not found!");
    }
    void* game = aml->GetLibHandle("libGTASA.so");
    gAnyHooked  = HookSym(game, "_Z13Render2dStuffv", (void*)HookedRender2d, (void**)&origRender2d);
    gAnyHooked |= HookSym(game, "_ZN4CHud4DrawEv", (void*)HookedHudDraw, (void**)&origHudDraw);
    gAnyHooked |= HookSym(game, "_ZN4CHud13DrawAfterFadeEv", (void*)HookedHudAfterFade, (void**)&origHudAfterFade);
    gAnyHooked |= HookSym(game, "_ZN15CTouchInterface4DrawEv", (void*)HookedTouchDraw, (void**)&origTouchDraw);
    void* egl = aml->GetLibHandle("libEGL.so");
    uintptr_t swapSym = egl ? aml->GetSym(egl, "eglSwapBuffers") : 0;
    if (swapSym && aml->Hook((void*)swapSym, (void*)HookedSwapBuffers, (void**)&origSwapBuffers))
        logger->Info("eglSwapBuffers hooked OK");
    else
        logger->Error("Failed to hook eglSwapBuffers!");
    uintptr_t pGame = aml->GetLib("libGTASA.so");
    if (!pGame) { logger->Error("libGTASA.so not found!"); return; }
    logger->Info("libGTASA.so at 0x%lx", (unsigned long)pGame);
}
