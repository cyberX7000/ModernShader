#include <mod/amlmod.h>
#include <mod/config.h>
#include <mod/logger.h>
#include <GLES2/gl2.h>
#include <cstring>
#include <string>

MYMODCFG(net.bro.modernshader, Modern Shader GTA VI Style, 1.0, Bro)
NEEDGAME(com.rockstargames.gtasa)

BEGIN_DEPLIST()
    ADD_DEPENDENCY_VER(net.rusjj.aml, 1.4.0)
END_DEPLIST()

float gSaturation = 1.18f;
float gContrast   = 1.08f;
float gBrightness = 1.03f;
float gWarmth     = 0.04f;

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
    uintptr_t pGame = aml->GetLib("libGTASA.so");
    if (!pGame) {
        logger->Error("libGTASA.so not found!");
        return;
    }
    logger->Info("libGTASA.so at 0x%lx", (unsigned long)pGame);
}
