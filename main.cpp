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
    const char* vsSrc =
        "attribute vec2 aPos;\n"
        "varying vec2 vUv;\n"
        "void main() { vUv = aPos * 0.5 + 0.5; gl_Position = vec4(aPos, 0.0, 1.0); }\n";
    const char* fsSrc =
        "precision mediump float;\n"
        "varying vec2 vUv;\n"
        "uniform sampler2D uTex;\n"
        "uniform vec2 uTexel;\n"
        "uniform float uBloom;\n"
        "uniform float uTime;\n"
        "uniform float uWaterRefl;\n"
        "uniform float uWaterWave;\n"
        "void main() {\n"
        "  vec3 c = texture2D(uTex, vUv).rgb;\n"
        "  float blueness = c.b - c.r;\n"
        "  float greenness = c.g - c.r;\n"
        "  float water = smoothstep(0.04, 0.14, blueness)\n"
        "              * smoothstep(-0.02, 0.06, greenness)\n"
        "              * smoothstep(0.72, 0.48, vUv.y);\n"
        "  if (water > 0.01 && uWaterRefl > 0.01) {\n"
        "    float amp = 0.012 * uWaterWave;\n"
        "    float w1 = sin(vUv.y * 140.0 + uTime * 2.6 + sin(vUv.x * 60.0 + uTime * 1.7) * 2.0);\n"
        "    float w2 = sin(vUv.y * 260.0 - uTime * 3.8 + vUv.x * 90.0);\n"
        "    float w3 = sin((vUv.x + vUv.y) * 90.0
