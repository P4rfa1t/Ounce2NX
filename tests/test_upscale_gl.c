/* Software regression test for the actual fragment shaders. Run from the
   repository root after building the runtime (for the generated variants).
   gcc -std=c11 -Wall -Wextra -Werror -Iinclude tests/test_upscale_gl.c \
       src/common/upscale.c -lEGL -lGL -o /tmp/upscale-gl
   LIBGL_ALWAYS_SOFTWARE=1 /tmp/upscale-gl */
#define GL_GLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/glcorearb.h>
#include <stdio.h>
#include <string.h>
#include "o2n/upscale.h"

static GLuint shader(GLenum type, const char *source)
{
    GLuint id = glCreateShader(type);
    glShaderSource(id, 1, &source, NULL);
    glCompileShader(id);
    GLint ok;
    glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(id, sizeof(log), NULL, log);
        fprintf(stderr, "%s\n", log);
    }
    assert(ok);
    return id;
}

static GLuint texture(unsigned n, GLenum format, GLenum type, const void *pixels)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, format, n, n, 0, GL_RGBA, type, pixels);
    return t;
}

static void draw(const char *name, bool hdr, GLuint src, GLuint weights, GLuint dst,
                 unsigned size, unsigned offset, unsigned crop, unsigned rect)
{
    char path[128], code[16384] = "#version 450\n";
    bool generated = hdr || !strcmp(name, "catroms") || !strcmp(name, "smaawfast");
    snprintf(path, sizeof(path), "%s/up%s%s_fsh.glsl",
             generated ? "app/build/game" : "src/runtime/shaders", name, hdr ? "tm" : "");
    FILE *f = fopen(path, "r");
    char version[64];
    assert(f && fgets(version, sizeof(version), f));
    size_t start = strlen(code);
    size_t bytes = fread(code + start, 1, sizeof(code) - start - 1, f);
    assert(bytes && feof(f));
    fclose(f);
    GLuint prog = glCreateProgram();
    GLuint vs = shader(GL_VERTEX_SHADER, "#version 450\nvoid main(){gl_Position="
                       "vec4(vec2(gl_VertexID & 1,gl_VertexID >> 1)*4.0-1.0,0,1);}");
    GLuint fs = shader(GL_FRAGMENT_SHADER, code);
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glUseProgram(prog);
    glBindTextureUnit(0, src);
    glBindTextureUnit(1, weights);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst, 0);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    O2nUpUniforms u;
    o2n_up_uniforms(&u, (O2nUpRect){offset, offset, crop, crop}, size, size,
                    (O2nUpRect){0, 0, rect, rect}, rect, false, 0);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(u), &u, GL_STREAM_DRAW);
    glViewport(0, 0, rect, rect);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    assert(glGetError() == GL_NO_ERROR);
    glDeleteShader(vs);
    glDeleteShader(fs);
    glDeleteProgram(prog);
}

static void check_scale(const char *name, bool hdr)
{
    printf("%s HDR=%d\n", name, hdr);
    enum { S = O2N_UP_TEST_SRC, N = O2N_UP_TEST_DST, R = O2N_UP_TEST_RECT };
    uint32_t bytes[N * N], first;
    uint16_t halves[N * N * 4];
    GLenum format = hdr ? GL_RGBA16F : GL_RGBA8, type = hdr ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE;
    void *pixels = hdr ? (void *)halves : (void *)bytes;
    o2n_up_test_source(bytes);
    o2n_up_hdr_source(halves);
    GLuint src = texture(S, format, type, pixels);
    for (unsigned i = 0; i < N * N; ++i) {
        bytes[i] = O2N_UP_TEST_MARKER;
        for (unsigned j = 0; j < 4; ++j) {
            halves[4 * i + j] = O2N_UP_HDR_MARKER;
        }
    }
    GLuint dst = texture(N, format, type, pixels);
    draw(name, hdr, src, 0, dst, S, O2N_UP_TEST_CROP_X, O2N_UP_TEST_CROP, R);
    glReadPixels(0, 0, N, N, GL_RGBA, type, pixels);
    assert(!(hdr ? o2n_up_hdr_check(halves, &first) : o2n_up_test_check(bytes, &first)));
    glDeleteTextures(1, &src);
    glDeleteTextures(1, &dst);

    /* A grey step surrounded by bright padding catches both ringing and
       an escaped crop. Float storage exposes SDR overshoot before UNORM. */
    float image[N * N * 4];
    float low = hdr ? 2.0f : 0.25f, high = hdr ? 6.0f : 0.75f;
    for (unsigned i = 0; i < S * S; ++i) {
        unsigned x = i % S, y = i / S;
        bool inside = x >= 2 && x < 10 && y >= 2 && y < 10;
        for (unsigned c = 0; c < 4; ++c) {
            image[4 * i + c] = !inside ? 16 : c == 3 ? 0.375f : x < 6 ? low : high;
        }
    }
    src = texture(S, GL_RGBA32F, GL_FLOAT, image);
    dst = texture(N, GL_RGBA32F, GL_FLOAT, NULL);
    draw(name, hdr, src, 0, dst, S, 2, 8, N);
    glReadPixels(0, 0, N, N, GL_RGBA, GL_FLOAT, image);
    for (unsigned i = 0; i < N * N; ++i) {
        float *v = &image[4 * i];
        assert(v[3] > 0.3749f && v[3] < 0.3751f);
        for (unsigned c = 0; c < 3; ++c) {
            if (!strcmp(name, "catroms")) {
                assert(v[c] >= low - 0.0001f && v[c] <= high + 0.0001f);
            } else {
                /* CAS retains its negative lobe, with a hard upper bound
                   on mapped highlights. Check the dark-side response. */
                assert(v[c] >= 0 && v[c] <= (hdr ? high + 0.0001f : 1.0f));
                if (i % N == 6) {
                    float expected = hdr ? 1.94923f : 0.23428f;
                    assert(v[c] > expected - 0.0001f && v[c] < expected + 0.0001f);
                }
            }
            if (i % N == 0 || i % N == N - 1) {
                assert(i % N ? v[c] > high - 0.0001f : v[c] < low + 0.0001f);
            }
        }
    }
    glDeleteTextures(1, &src);
    glDeleteTextures(1, &dst);

    if (!hdr && !strcmp(name, "catroms")) {
        /* At phase (1/4, 1/4) on this moderate edge, mid is 0.32485714
           and plain Catmull-Rom is 0.32432512. The full 0.20 gain must
           survive the clamp. This also catches a missing variant define. */
        for (unsigned i = 0; i < S * S * 4; ++i) {
            image[i] = i / 4 % S < 6 ? 0.30f : 0.42f;
        }
        src = texture(S, GL_RGBA32F, GL_FLOAT, image);
        dst = texture(N, GL_RGBA32F, GL_FLOAT, NULL);
        draw(name, false, src, 0, dst, S, 2, 8, N);
        glReadPixels(7, 7, 1, 1, GL_RGBA, GL_FLOAT, image);
        assert(image[0] > 0.32421f && image[0] < 0.32423f);
        glDeleteTextures(1, &src);
        glDeleteTextures(1, &dst);
    }
}

static void check_aa(const char *name, bool hdr)
{
    enum { N = O2N_UP_FXAA_N };
    uint32_t bytes[N * N], first, blended;
    uint16_t halves[N * N * 4];
    o2n_up_fxaa_source(bytes);
    o2n_up_fxaa_hdr_source(halves);
    void *pixels = hdr ? (void *)halves : (void *)bytes;
    GLenum format = hdr ? GL_RGBA16F : GL_RGBA8, type = hdr ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE;
    GLuint src = texture(N, format, type, pixels), dst = texture(N, format, type, NULL);
    GLuint edges = texture(N, GL_RG8, GL_UNSIGNED_BYTE, NULL);
    GLuint weights = texture(N, GL_RGBA8, GL_UNSIGNED_BYTE, NULL);
    if (!strncmp(name, "smaa", 4)) {
        draw("smaae", hdr, src, 0, edges, N, 0, N, N);
        draw(name, hdr, edges, 0, weights, N, 0, N, N);
        draw("smaab", hdr, src, weights, dst, N, 0, N, N);
    } else {
        draw(name, hdr, src, 0, dst, N, 0, N, N);
    }
    glReadPixels(0, 0, N, N, GL_RGBA, type, pixels);
    uint32_t bad = hdr ? o2n_up_fxaa_hdr_check(halves, &blended, &first)
                       : o2n_up_fxaa_check(bytes, &blended, &first);
    printf("%s HDR=%d bad=%u blended=%u\n", name, hdr, bad, blended);
    assert(!bad && blended >= O2N_UP_FXAA_BLEND);
    if (!strcmp(name, "smaawfast")) {
        assert(blended == 19); /* two-step walk on the boot diagonal */
    }
    glDeleteTextures(4, (GLuint[]){src, dst, edges, weights});
}

int main(void)
{
    EGLDisplay display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, NULL, NULL);
    assert(eglInitialize(display, NULL, NULL) && eglBindAPI(EGL_OPENGL_API));
    EGLContext context = eglCreateContext(display, NULL, EGL_NO_CONTEXT, NULL);
    assert(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context));
    GLuint vao, buffer, fb;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glGenBuffers(1, &buffer);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, buffer);
    for (int hdr = 0; hdr <= 1; ++hdr) {
        check_scale("catroms", hdr);
        check_scale("cas", hdr);
        check_aa("smaawfast", hdr);
        check_aa("smaaw", hdr);
        check_aa("fxaa", hdr);
        check_aa("fxaac", hdr);
    }
    eglTerminate(display);
    puts("Software upscale shader checks passed");
    return 0;
}
