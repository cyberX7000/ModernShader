#include <mod/amlmod.h>
#include <mod/config.h>
#include <mod/logger.h>
#include <GLES2/gl2.h>
#include <cstring>
#include <string>
#include <mod/isautils.h>

MYMODCFG(net.bro.modernshader, Modern Shader GTA VI Style, 1.0, Bro)
NEEDGAME(com.rockstargames.gtasa)

BEGIN_DEPLIST()
    ADD_DEPENDENCY_VER(net.rusjj.aml, 1.4.0)
END_DEPLIST()

float gSaturation = 1.18f;
float gContrast   = 1.08f;
float gBrightness = 1.03f;
float gWarmth     = 0.04f;
ISAUtils* sautils = nullptr;

void OnSatChanged(int nOld, int nNew, void* pData) { gSaturation = nNew / 100.0f; }
void OnConChanged(int nOld, int nNew, void* pData) { gContrast   = nNew / 100.0f; }
void OnBriChanged(int nOld, int nNew, void* pData) { gBrightness = nNew / 100.0f; }
void OnWarChanged(int nOld, int nNew, void* pData) { gWarmth     = nNew / 100.0f; }
float gBloom = 0.55f;
float gVignette = 0.35f;
float gSharpen = 0.45f;
void OnBloomChanged(int nOld, int nNew, void* pData) { gBloom = nNew / 100.0f; }
void OnVigChanged(int nOld, int nNew, void* pData) { gVignette = nNew / 100.0f; }
void OnSharpChanged(int nOld, int nNew, void* pData) { gSharpen = nNew / 100.0f; }
void OnRenderEffects(void* pData)
{
    GLint vp[4];
    glGetIntegerv(GL_VIEWPORT, vp);
    glEnable(GL_SCISSOR_TEST);
    glScissor(vp[0], vp[1] + vp[3] - 200, 200, 200);
    glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
}
const char* kColorGradeGLSL = R"(
vec3 ModernGrade(vec3 c) {
    c = (c - 0.5) * 1.08 + 0.5;
    c *= 1.03;
    float avg = (c.r + c.g + c.b) / 3.0;
    float mx = max(c.r, max(c.g, c.b));
    float amt = (mx - avg) * -0.25;
    c = mix(c, vec3(mx), amt);
    float gray = dot(c, vec3(0.299, 0.587, 0.114));
    c = mix(vec3(gray), c, 1.18);
    c.r += 0.04 * c.r;
    c.b += 0.02 * (1.0 - c.b);
    return clamp(c, 0.0, 1.0);
}
)";
typedef unsigned int (*SwapBuffersFn)(void* dpy, void* surf);
SwapBuffersFn origSwapBuffers = nullptr;
GLuint gProgram = 0;
GLuint gTexture = 0;
bool gShaderFailed = false;

GLuint CompileShader(GLenum type, const char* src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { glDeleteShader(s); return 0; }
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
        "  c += glow * smoothstep(0.55, 1.0, lum) * uBloom;\n"
        "  c = (c - 0.5) * uCon + 0.5;\n"
        "  c *= uBri;\n"
        "  float gray = dot(c, vec3(0.299, 0.587, 0.114));\n"
        "  c = mix(vec3(gray), c, uSat);\n"
        "  c.r += uWarm;\n"
        "  c.b -= uWarm * 0.7;\n"
        "  float d = distance(vUv, vec2(0.5));\n"
        "  c *= 1.0 - smoothstep(0.5, 0.95, d) * uVig;\n"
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
    if (!ok) return false;
    glGenTextures(1, &gTexture);
    glBindTexture(GL_TEXTURE_2D, gTexture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return true;
}

unsigned int HookedSwapBuffers(void* dpy, void* surf)
{
        
    GLint vp[4];
    glGetIntegerv(GL_VIEWPORT, vp);
    int w = vp[2];
    int h = vp[3];
    if (w > 0 && h > 0 && !gProgram && !gShaderFailed)
    {
        if (!InitPostFX()) gShaderFailed = true;
    }
    if (w > 0 && h > 0 && gProgram)
    {
        GLint prevProgram = 0, prevFbo = 0, prevTex = 0, prevActive = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActive);
                GLint prevArrayBuf = 0, prevElemBuf = 0;
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevArrayBuf);
        glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prevElemBuf);
        GLboolean wasDepth = glIsEnabled(GL_DEPTH_TEST);
        GLboolean wasBlend = glIsEnabled(GL_BLEND);
        GLboolean wasScissor = glIsEnabled(GL_SCISSOR_TEST);
        GLboolean wasCull = glIsEnabled(GL_CULL_FACE);
        glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
        glBindTexture(GL_TEXTURE_2D, gTexture);
        glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 0, 0, w, h, 0);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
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
        glEnableVertexAttribArray(aPos);
        glVertexAttribPointer(aPos, 2, GL_FLOAT, GL_FALSE, 0, verts);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDisableVertexAttribArray(aPos);
        glBindTexture(GL_TEXTURE_2D, prevTex);
        glActiveTexture(prevActive);
        glUseProgram(prevProgram);
        glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
        glViewport(vp[0], vp[1], vp[2], vp[3]);
                glBindBuffer(GL_ARRAY_BUFFER, prevArrayBuf);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, prevElemBuf);
        if (wasDepth) glEnable(GL_DEPTH_TEST);
        if (wasBlend) glEnable(GL_BLEND);
        if (wasScissor) glEnable(GL_SCISSOR_TEST);
        if (wasCull) glEnable(GL_CULL_FACE);
    }
    else if (gShaderFailed && w > 0 && h > 0)
    {
        glEnable(GL_SCISSOR_TEST);
        glScissor(w / 2 - 100, h / 2 - 100, 200, 200);
        glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    }
    return origSwapBuffers(dpy, surf);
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
        sautils->AddSliderItem(SetType_Mods, "Saturation V3", 118, 0, 200, OnSatChanged);
        sautils->AddSliderItem(SetType_Mods, "Contrast",   108, 0, 200, OnConChanged);
        sautils->AddSliderItem(SetType_Mods, "Brightness", 103, 0, 200, OnBriChanged);
        sautils->AddSliderItem(SetType_Mods, "Warmth",       4, -50, 50, OnWarChanged);
                sautils->AddSliderItem(SetType_Mods, "Bloom",    55, 0, 150, OnBloomChanged);
        sautils->AddSliderItem(SetType_Mods, "Vignette", 35, 0, 100, OnVigChanged);
        sautils->AddSliderItem(SetType_Mods, "Sharpen",  45, 0, 150, OnSharpChanged);
                                        void* egl = aml->GetLibHandle("libEGL.so");
                uintptr_t swapSym = egl ? aml->GetSym(egl, "eglSwapBuffers") : 0;
                        if (swapSym && aml->Hook((void*)swapSym, (void*)HookedSwapBuffers, (void**)&origSwapBuffers)) {
            logger->Info("eglSwapBuffers hooked OK");
        } else {
            logger->Error("Failed to hook eglSwapBuffers!");
        }
        logger->Info("SAUtils OK, sliders added");
    } else {
        logger->Error("SAUtils not found!");
    }
    uintptr_t pGame = aml->GetLib("libGTASA.so");
    if (!pGame) {
        logger->Error("libGTASA.so not found!");
        return;
    }
    logger->Info("libGTASA.so at 0x%lx", (unsigned long)pGame);
}
