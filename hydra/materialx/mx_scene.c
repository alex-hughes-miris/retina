// mx_scene <shader folder> <out.f32> <w> <h> <samples> <tracer> <program> <r> <g> <b> <roughness> <metallic> <ior>
// The scene of example.c in exact mode; the cube takes the material given, with a MaterialX program or without (0).
// Prints the mean light over the cube's pixels and over the frame; writes the light plane.
// Usage: example <shader folder> <out.ppm> [width height samples [tracer]]
// It doubles as the smoke test of the C API: it exits non-zero on any failure.
// retina.h has no comments: what each call does, and its limits, is in src/motor/c_api.blood.
#define _CRT_SECURE_NO_WARNINGS // fopen, for MSVC's headers
#include "retina.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t engine;

static double now(void) {
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return (double)t.tv_sec + t.tv_nsec * 1e-9;
}

static void check(int32_t rc, const char *what) {
    if (rc == RETINA_OK) return;
    char text[512] = {0};
    retina_error(engine, (uint8_t *)text, sizeof text - 1);
    const char *trap = rc == 0 ? blood_last_trap_msg() : NULL;
    fprintf(stderr, "%s: code %d, vulkan %d: %s%s\n", what, rc, retina_gpu_code(engine), text, trap ? trap : "");
    exit(1);
}

static float g_ior = 1.5f, g_program = 0;
static uint32_t material(float r, float g, float b, float roughness, float metallic, float er, float eg, float eb) {
    float m[RETINA_MATERIAL_FLOATS] = {0};
    const float base[3] = {r, g, b}, emission[3] = {er, eg, eb}, radius[3] = {0.01f, 0.005f, 0.003f};
    memcpy(&m[RETINA_MATERIAL_BASE_COLOR], base, sizeof base);
    memcpy(&m[RETINA_MATERIAL_EMISSION], emission, sizeof emission);
    memcpy(&m[RETINA_MATERIAL_SUBSURFACE_RADIUS], radius, sizeof radius);  // unused at weight 0
    m[RETINA_MATERIAL_ROUGHNESS] = roughness;
    m[RETINA_MATERIAL_METALLIC] = metallic;
    m[RETINA_MATERIAL_IOR] = g_ior; m[RETINA_MATERIAL_PROGRAM] = g_program;
    m[RETINA_MATERIAL_OPACITY] = 1.0f;
    m[RETINA_MATERIAL_ALPHA_CUTOFF] = 0.5f;
    m[RETINA_MATERIAL_COAT_ROUGHNESS] = 0.05f;
    m[RETINA_MATERIAL_SHEEN_ROUGHNESS] = 0.5f;
    uint32_t id = 0;
    check(retina_add_material(engine, m, RETINA_MATERIAL_FLOATS, &id), "add_material");
    return id;
}

// A box from six quads with flat normals.
static uint64_t box(float hx, float hy, float hz) {
    static const float n[6][3] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
    static const float u[6][3] = {{0,0,-1},{0,0,1},{1,0,0},{1,0,0},{1,0,0},{-1,0,0}};
    static const float v[6][3] = {{0,1,0},{0,1,0},{0,0,-1},{0,0,1},{0,1,0},{0,1,0}};
    float p[72], nn[72], uv[48];
    uint32_t idx[36];
    for (int f = 0; f < 6; f++) {
        for (int c = 0; c < 4; c++) {
            float su = (c == 1 || c == 2) ? 1.f : -1.f, sv = c >= 2 ? 1.f : -1.f;
            float q[3];
            for (int k = 0; k < 3; k++) q[k] = n[f][k] + su * u[f][k] + sv * v[f][k];
            p[(f * 4 + c) * 3 + 0] = q[0] * hx;
            p[(f * 4 + c) * 3 + 1] = q[1] * hy;
            p[(f * 4 + c) * 3 + 2] = q[2] * hz;
            memcpy(&nn[(f * 4 + c) * 3], n[f], sizeof n[f]);
            uv[(f * 4 + c) * 2 + 0] = su * .5f + .5f;
            uv[(f * 4 + c) * 2 + 1] = .5f - sv * .5f;
        }
        const uint32_t t[6] = {0, 1, 2, 0, 2, 3};
        for (int k = 0; k < 6; k++) idx[f * 6 + k] = (uint32_t)(f * 4) + t[k];
    }
    uint64_t id = 0;
    check(retina_add_mesh(engine, p, 72, nn, 72, uv, 48, idx, 36, NULL, 0, &id), "add_mesh");
    return id;
}

static void place(uint64_t mesh, uint32_t mat, float x, float y, float z) {
    const float t[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, x, y, z};
    uint64_t id = 0;
    check(retina_add_object(engine, mesh, mat, t, 12, &id), "add_object");
}

int main(int argc, char **argv) {
    if (argc < 14) { fprintf(stderr, "usage\n"); return 2; }
    uint32_t w = (uint32_t)atoi(argv[3]), h = (uint32_t)atoi(argv[4]), samples = (uint32_t)atoi(argv[5]);
    blood_thread_enter();
    check(retina_new(&engine), "new");
    uint32_t grey = material(.6f, .6f, .6f, .7f, 0, 0, 0, 0);
    g_ior = (float)atof(argv[13]); g_program = (float)atof(argv[7]);
    uint32_t test = material((float)atof(argv[8]), (float)atof(argv[9]), (float)atof(argv[10]), (float)atof(argv[11]), (float)atof(argv[12]), 0, 0, 0);
    if (getenv("MX_INPUTS")) {   // the values of the program's inputs, as the generator wrote them (inputs_<program>.f32)
        static float values[65536]; size_t n = 0;
        FILE *f = fopen(getenv("MX_INPUTS"), "rb");
        if (f) { n = fread(values, sizeof(float), 65536, f); fclose(f); }
        check(retina_set_material_inputs(engine, test, values, n, NULL, 0), "set_material_inputs");
    }
    g_ior = 1.5f; g_program = 0;
    uint32_t lamp = material(0, 0, 0, .5f, 0, 20, 16, 10);
    place(box(6, .05f, 6), grey, 0, -.05f, 0);
    place(box(.5f, .5f, .5f), test, 0, .5f, 0);
    place(box(.4f, .02f, .4f), lamp, -1.2f, 2.2f, .4f);
    const float eye[3] = {2.6f, 1.8f, 3.6f}, target[3] = {0, .45f, 0};
    check(retina_set_camera(engine, eye, 3, target, 3, 0, 35, 0, 0), "set_camera");
    const float zenith[3] = {.2f, .35f, .7f}, horizon[3] = {.7f, .8f, .9f}, ground[3] = {.2f, .18f, .16f};
    check(retina_set_sky(engine, zenith, 3, horizon, 3, ground, 3), "set_sky");
    const float to_sun[3] = {.5f, .8f, .3f}, sunlight[3] = {3, 2.8f, 2.5f};
    check(retina_set_sun(engine, to_sun, 3, sunlight, 3, .5f), "set_sun");
    check(retina_configure(engine, w, h, 1, samples, 4, 0), "configure");
    check(retina_set_tracer(engine, (uint32_t)atoi(argv[6])), "set_tracer");
    check(retina_set_exact(engine, 1), "set_exact");
    check(retina_open(engine, (const uint8_t *)argv[1], strlen(argv[1])), "open");
    check(retina_render(engine, 0), "render");
    double t0 = now();
    check(retina_render(engine, 0), "render");
    double t1 = now();
    size_t n = (size_t)w * h;
    float *light = malloc(n * 3 * sizeof(float)), *depth = malloc(n * sizeof(float));
    uint32_t *object = malloc(n * sizeof(uint32_t)), *triangle = malloc(n * sizeof(uint32_t));
    check(retina_read_plane(engine, RETINA_PLANE_LIGHT, light, n * 3), "read_plane");
    check(retina_read_first_hit(engine, depth, n, object, n, triangle, n), "read_first_hit");
    double cube[3] = {0}, all[3] = {0}; size_t k = 0;
    for (size_t i = 0; i < n; i++) for (int c = 0; c < 3; c++) { all[c] += light[i * 3 + c]; if (depth[i] >= 0 && object[i] == 1) { cube[c] += light[i * 3 + c]; if (!c) k++; } }
    printf("cube %.5f %.5f %.5f  frame %.5f %.5f %.5f  cube pixels %zu  render %.3f s\n", cube[0] / k, cube[1] / k, cube[2] / k, all[0] / n, all[1] / n, all[2] / n, k, t1 - t0);
    FILE *f = fopen(argv[2], "wb");
    if (!f || fwrite(light, sizeof *light, n * 3, f) != n * 3) { perror(argv[2]); return 1; }
    fclose(f);
    check(retina_free(engine), "free");
    return 0;
}
