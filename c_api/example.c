// Smallest host of libretina: a cube on a floor under a sun and one emissive panel.
// Usage: example <shader folder> <out.ppm> [width height samples [tracer]]
// It doubles as the smoke test of the C API: it exits non-zero on any failure.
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

static uint32_t material(float r, float g, float b, float roughness, float metallic, float er, float eg, float eb) {
    float m[RETINA_MATERIAL_FLOATS] = {0};
    m[0] = r; m[1] = g; m[2] = b; m[3] = roughness;
    m[4] = er; m[5] = eg; m[6] = eb; m[7] = metallic;
    m[9] = 0.01f; m[10] = 0.005f; m[11] = 0.003f;  // subsurface radius (unused at weight 0)
    m[13] = 1.5f;   // ior
    m[14] = 1.0f;   // opacity
    m[16] = 0.5f;   // alpha cutoff
    m[18] = 0.05f;  // coat roughness
    m[22] = 0.5f;   // sheen roughness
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
    if (argc < 3) { fprintf(stderr, "usage: %s <shader folder> <out.ppm> [width height samples [tracer]]\n", argv[0]); return 2; }
    uint32_t w = argc > 4 ? (uint32_t)atoi(argv[3]) : 320, h = argc > 4 ? (uint32_t)atoi(argv[4]) : 180;
    uint32_t samples = argc > 5 ? (uint32_t)atoi(argv[5]) : 16;
    blood_thread_enter();
    check(retina_new(&engine), "new");

    uint32_t grey = material(.6f, .6f, .6f, .7f, 0, 0, 0, 0);
    uint32_t red = material(.8f, .1f, .08f, .35f, 0, 0, 0, 0);
    uint32_t lamp = material(0, 0, 0, .5f, 0, 20, 16, 10);
    place(box(6, .05f, 6), grey, 0, -.05f, 0);
    place(box(.5f, .5f, .5f), red, 0, .5f, 0);
    place(box(.4f, .02f, .4f), lamp, -1.2f, 2.2f, .4f);

    const float eye[3] = {2.6f, 1.8f, 3.6f}, target[3] = {0, .45f, 0};
    check(retina_set_camera(engine, eye, 3, target, 3, 0, 35, 0, 0), "set_camera");
    const float zenith[3] = {.2f, .35f, .7f}, horizon[3] = {.7f, .8f, .9f}, ground[3] = {.2f, .18f, .16f};
    check(retina_set_sky(engine, zenith, 3, horizon, 3, ground, 3), "set_sky");
    const float to_sun[3] = {.5f, .8f, .3f}, sunlight[3] = {3, 2.8f, 2.5f};
    check(retina_set_sun(engine, to_sun, 3, sunlight, 3, .5f), "set_sun");
    check(retina_configure(engine, w, h, 1, samples, 4, 0), "configure");
    if (argc > 6) check(retina_set_tracer(engine, (uint32_t)atoi(argv[6])), "set_tracer");
    double t0 = now();
    check(retina_open(engine, (const uint8_t *)argv[1], strlen(argv[1])), "open");
    double t1 = now();
    check(retina_render(engine, 0), "render");
    double t2 = now();
    char device[300] = {0};
    retina_device(engine, (uint8_t *)device, sizeof device - 1);
    printf("%s: open %.3f s, render %.3f s\n", device, t1 - t0, t2 - t1);

    size_t n = (size_t)w * h;
    uint8_t *rgba = malloc(n * 4);
    float *light = malloc(n * 3 * sizeof(float));
    check(retina_read_rgba8(engine, rgba, n * 4), "read_rgba8");
    check(retina_read_plane(engine, RETINA_PLANE_LIGHT, light, n * 3), "read_plane");
    float *depth = malloc(n * sizeof(float));
    uint32_t *object = malloc(n * sizeof(uint32_t)), *triangle = malloc(n * sizeof(uint32_t));
    check(retina_read_first_hit(engine, depth, n, object, n, triangle, n), "read_first_hit");
    // The middle of the picture looks at the red cube (the second object), about 4.5 m away; a top corner, at the sky.
    size_t mid = (size_t)(h / 2) * w + w / 2;
    if (object[mid] != 1 || depth[mid] < 3.5f || depth[mid] > 5.5f || object[0] != 0xFFFFFFFFu || depth[0] >= 0) {
        fprintf(stderr, "first hit is off: centre object %u at %.2f m, corner object %u at %.2f m\n", object[mid], depth[mid], object[0], depth[0]);
        return 1;
    }
    FILE *f = fopen(argv[2], "wb");
    if (!f) { perror(argv[2]); return 1; }
    fprintf(f, "P6\n%u %u\n255\n", w, h);
    for (size_t i = 0; i < n; i++) fwrite(rgba + i * 4, 1, 3, f);
    fclose(f);
    double sum = 0;
    for (size_t i = 0; i < n * 3; i++) sum += light[i];
    printf("%ux%u, %u samples, mean linear light %.4f\n", w, h, samples, sum / (double)(n * 3));

    // Scene edits are refused once the GPU holds the scene.
    uint32_t id = 0;
    float m[RETINA_MATERIAL_FLOATS] = {0};
    if (retina_add_material(engine, m, RETINA_MATERIAL_FLOATS, &id) != RETINA_BAD_STATE) { fprintf(stderr, "add_material after open was not refused\n"); return 1; }
    check(retina_free(engine), "free");
    if (retina_render(engine, 0) != RETINA_BAD_HANDLE) { fprintf(stderr, "render after free was not refused\n"); return 1; }
    blood_thread_leave();
    return sum > 0 ? 0 : 1;
}
