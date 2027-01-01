// mx_host <shader folder> <out.f32> <program, from 1> <size> <samples> <tracer> [image.rgba ...]
// One quad that fills the frame, its object-space points on a tilted plane, drawn with a MaterialX program.
// Writes the albedo plane as size*size*3 floats, top row first. With MX_LIT=x,y,z in the environment the quad is lit
// by one distant light of irradiance 1 from that world direction and nothing else (no sky, no bounces, exact mode), and the
// light plane is written: the response of a surface program for that light, plus its emission. image.rgba: two uint32 (width, height) and RGBA bytes.
#define _CRT_SECURE_NO_WARNINGS
#include "retina.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t engine;
static double now(void) { struct timespec t; timespec_get(&t, TIME_UTC); return (double)t.tv_sec + t.tv_nsec * 1e-9; }
static void check(int32_t rc, const char *what) {
    if (rc == RETINA_OK) return;
    char text[512] = {0};
    retina_error(engine, (uint8_t *)text, sizeof text - 1);
    fprintf(stderr, "%s: code %d, vulkan %d: %s\n", what, rc, retina_gpu_code(engine), text);
    exit(1);
}

int main(int argc, char **argv) {
    if (argc < 7) { fprintf(stderr, "usage\n"); return 2; }
    const uint32_t program = (uint32_t)atoi(argv[3]), size = (uint32_t)atoi(argv[4]), samples = (uint32_t)atoi(argv[5]);
    check(retina_new(&engine), "new");
    uint32_t images[64] = {0}; size_t n_images = 0;
    for (int k = 7; k < argc && n_images < 64; k++) {
        if (!strcmp(argv[k], "-")) { images[n_images++] = 0; continue; }   // a slot with no image: the program draws its default
        FILE *f = fopen(argv[k], "rb");
        uint32_t wh[2];
        if (!f || fread(wh, 4, 2, f) != 2) { fprintf(stderr, "cannot read %s\n", argv[k]); return 1; }
        size_t n = (size_t)wh[0] * wh[1] * 4;
        uint8_t *px = malloc(n);
        if (fread(px, 1, n, f) != n) { fprintf(stderr, "short image\n"); return 1; }
        fclose(f);
        check(retina_add_image(engine, wh[0], wh[1], px, n, &images[n_images++]), "add_image");
        free(px);
    }
    // MX_INPUTS: the file of floats the generator wrote for this program (inputs_<program>.f32). With it the program reads
    // its values and images from the material; without it they are constants in its code and the one image goes in a map slot.
    const char *inputs = getenv("MX_INPUTS");
    uint32_t image = inputs ? 0 : images[0];
    float m[RETINA_MATERIAL_FLOATS] = {0};
    m[RETINA_MATERIAL_BASE_COLOR] = m[RETINA_MATERIAL_BASE_COLOR + 1] = m[RETINA_MATERIAL_BASE_COLOR + 2] = 1.f;
    m[RETINA_MATERIAL_SUBSURFACE_RADIUS] = 0.01f; m[RETINA_MATERIAL_SUBSURFACE_RADIUS + 1] = 0.005f; m[RETINA_MATERIAL_SUBSURFACE_RADIUS + 2] = 0.003f;
    m[RETINA_MATERIAL_ROUGHNESS] = 1.f; m[RETINA_MATERIAL_IOR] = 1.5f; m[RETINA_MATERIAL_OPACITY] = 1.f; m[RETINA_MATERIAL_ALPHA_CUTOFF] = .5f;
    m[RETINA_MATERIAL_COAT_ROUGHNESS] = .05f; m[RETINA_MATERIAL_SHEEN_ROUGHNESS] = .5f;
    m[RETINA_MATERIAL_METALLIC] = 1.f;  // the albedo plane of a metal is its base colour and nothing else
    m[RETINA_MATERIAL_METAL_ROUGHNESS_MAP] = (float)image;  // the slot whose texels stay as stored
    m[RETINA_MATERIAL_PROGRAM] = (float)program;
    // MX_OPACITY: programs.json says the program has an opacity ("opacity": true), so the engine has to ask it at each crossing.
    if (getenv("MX_OPACITY")) m[RETINA_MATERIAL_ALPHA_MODE] = (float)RETINA_ALPHA_BLEND;
    // MX_SUBSURFACE: the same for "subsurface": true, so the engine keeps its walk under the surface for the program to feed.
    if (getenv("MX_SUBSURFACE")) m[RETINA_MATERIAL_SUBSURFACE] = 1.f;
    uint32_t mat = 0;
    check(retina_add_material(engine, m, RETINA_MATERIAL_FLOATS, &mat), "add_material");
    // MX_INPUTS_FIRST: other values of the same inputs, given before the engine opens; the real ones then replace them
    // between the two renders. The picture must be that of a run that had the real ones from the start.
    static float values[65536], first[65536]; size_t n_values = 0, n_first = 0;
    if (inputs) {
        FILE *f = fopen(inputs, "rb");
        if (f) { n_values = fread(values, sizeof(float), 65536, f); fclose(f); }   // no file: a program with no numbers
        f = getenv("MX_INPUTS_FIRST") ? fopen(getenv("MX_INPUTS_FIRST"), "rb") : NULL;
        if (f) { n_first = fread(first, sizeof(float), 65536, f); fclose(f); }
        if (n_first) check(retina_set_material_inputs(engine, mat, first, n_first, images, n_images), "set_material_inputs");
        else check(retina_set_material_inputs(engine, mat, values, n_values, images, n_images), "set_material_inputs");
    }

    // Object space: P(u, v) = O + L (u a + v b). World: ((2u - 1), (2v - 1), 0), so the transform is not the identity.
    const float O[3] = {.3f, -.2f, .5f}, a[3] = {.8f, .36f, .48f}, b[3] = {-.6f, .48f, .64f}, c[3] = {0.f, -.8f, .6f}, L = 1.7f, s = 2.f / L;
    float p[12], nn[12], uv[8];
    for (int k = 0; k < 4; k++) {
        float u = (k == 1 || k == 2) ? 1.f : 0.f, v = k >= 2 ? 1.f : 0.f;
        for (int j = 0; j < 3; j++) { p[k * 3 + j] = O[j] + L * (u * a[j] + v * b[j]); nn[k * 3 + j] = c[j]; }
        uv[k * 2] = u; uv[k * 2 + 1] = v;
    }
    const uint32_t idx[6] = {0, 1, 2, 0, 2, 3};
    uint64_t mesh = 0, object = 0;
    check(retina_add_mesh(engine, p, 12, nn, 12, uv, 8, idx, 6, NULL, 0, &mesh), "add_mesh");
    float t[12];
    for (int j = 0; j < 3; j++) { t[j * 3] = s * a[j]; t[j * 3 + 1] = s * b[j]; t[j * 3 + 2] = s * c[j]; }
    for (int r = 0; r < 3; r++) t[9 + r] = (r < 2 ? -1.f : 0.f) - (t[r] * O[0] + t[3 + r] * O[1] + t[6 + r] * O[2]);
    check(retina_add_object(engine, mesh, mat, t, 12, &object), "add_object");

    // MX_VIEW=x,y,z: the direction the quad is seen from. The frame narrows with the slant so that it shows nothing but the quad.
    const float D = 10.f, target[3] = {0, 0, 0}, white[3] = {1, 1, 1};
    float eye[3] = {0, 0, 1}, half = .9f;
    if (getenv("MX_VIEW")) {
        if (sscanf(getenv("MX_VIEW"), "%f,%f,%f", &eye[0], &eye[1], &eye[2]) != 3) { fprintf(stderr, "MX_VIEW=x,y,z\n"); return 2; }
        float len = sqrtf(eye[0] * eye[0] + eye[1] * eye[1] + eye[2] * eye[2]);
        if (!(len > 0.f) || eye[2] <= 0.f) { fprintf(stderr, "MX_VIEW must look at the front of the quad\n"); return 2; }
        for (int j = 0; j < 3; j++) eye[j] /= len;
        if (eye[2] <= .999f) half = .8f * eye[2];
    }
    for (int j = 0; j < 3; j++) eye[j] *= D;
    check(retina_set_camera(engine, eye, 3, target, 3, 0, 2.f * atanf(half / D) * 57.29577951308232f, 0, 0), "set_camera");
    const char *lit = getenv("MX_LIT");
    if (lit) {
        float to[3] = {0, 0, 1}; const float black[3] = {0, 0, 0};
        if (sscanf(lit, "%f,%f,%f", &to[0], &to[1], &to[2]) != 3) { fprintf(stderr, "MX_LIT=x,y,z\n"); return 2; }
        check(retina_set_sky(engine, black, 3, black, 3, black, 3), "set_sky");
        check(retina_set_sun(engine, to, 3, white, 3, 0.f), "set_sun");
        check(retina_set_exact(engine, 1), "set_exact");
        // Light that goes into the surface comes out one bounce later; a flat surface under a black sky gets nothing else from it.
        check(retina_configure(engine, size, size, 1, samples, getenv("MX_SUBSURFACE") ? 1 : 0, 0), "configure");
    } else {
        check(retina_set_sky(engine, white, 3, white, 3, white, 3), "set_sky");
        check(retina_configure(engine, size, size, 1, samples, 2, 0), "configure");
    }
    check(retina_set_tracer(engine, (uint32_t)atoi(argv[6])), "set_tracer");
    double t0 = now();
    check(retina_open(engine, (const uint8_t *)argv[1], strlen(argv[1])), "open");
    double t1 = now();
    check(retina_render(engine, 0), "render");
    double t2 = now();
    if (n_first) check(retina_set_material_inputs(engine, mat, values, n_values, images, n_images), "set_material_inputs again");
    check(retina_render(engine, 0), "render");
    double t3 = now();
    size_t n = (size_t)size * size * 3;
    float *out = malloc(n * sizeof *out);
    check(retina_read_plane(engine, lit ? RETINA_PLANE_LIGHT : RETINA_PLANE_ALBEDO, out, n), "read_plane");
    FILE *f = fopen(argv[2], "wb");
    if (!f || fwrite(out, sizeof *out, n, f) != n) { fprintf(stderr, "cannot write %s\n", argv[2]); return 1; }
    fclose(f);
    printf("open %.3f s, first render %.3f s, second render %.3f s\n", t1 - t0, t2 - t1, t3 - t2);
    check(retina_free(engine), "free");
    return 0;
}
