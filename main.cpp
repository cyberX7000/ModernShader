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

ON_MOD_PRELOAD()
{
    logger->SetTag("ModernShader");
}

ON_MOD_LOAD()
{
    logger->Info("ModernShader loaded - Poco X3 Pro preset");
        sautils = (ISAUtils*)GetInterface("SAUtils");
    if (sautils) {
        sautils->AddSliderItem(SetType_Mods, "Saturation", 118, 0, 200, OnSatChanged);
        sautils->AddSliderItem(SetType_Mods, "Contrast",   108, 0, 200, OnConChanged);
        sautils->AddSliderItem(SetType_Mods, "Brightness", 103, 0, 200, OnBriChanged);
        sautils->AddSliderItem(SetType_Mods, "Warmth",       4, -50, 50, OnWarChanged);
                                sautils->AddOnRenderListener(ROfType_Hud, OnRenderEffects);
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
