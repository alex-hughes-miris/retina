#include "renderPass.h"

#include "light.h"
#include "material.h"
#include "mesh.h"
#include "renderBuffer.h"
#include "renderDelegate.h"
#include "scene.h"

#include "retina.h"

#include "pxr/base/arch/env.h"
#include "pxr/base/gf/half.h"
#include "pxr/base/gf/rotation.h"
#include "pxr/base/plug/plugin.h"
#include "pxr/base/plug/thisPlugin.h"
#include "pxr/base/tf/getenv.h"
#include "pxr/base/work/loops.h"
#include "pxr/imaging/hd/renderPassState.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/hio/image.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

PXR_NAMESPACE_OPEN_SCOPE

namespace {

/// The Blood runtime wants to know each foreign thread once.
void EnterThread()
{
    struct Guard {
        Guard() { blood_thread_enter(); }
        ~Guard() { blood_thread_leave(); }
    };
    thread_local Guard guard;
}

std::string ShaderFolder()
{
    const std::string fromEnv = TfGetenv("HDRETINA_SHADER_DIR");
    if (!fromEnv.empty()) {
        return fromEnv;
    }
    return PlugFindPluginResource(PLUG_THIS_PLUGIN, "shaders", false);
}

/// What the engine was given for one surface: image ids, and whether the base image carries real transparency.
struct SurfaceImages {
    uint32_t base = 0, emission = 0, metalRoughness = 0, normal = 0;
    /// A textured ior went into the metal of the metal and roughness picture.
    bool shine = false;
    bool baseBaked = false;
    bool emissionBaked = false;
    bool alpha = false;
};

/// The mesh of a lamp in the light's own space, facing the way UsdLux says it shines. Curved lamps are made a
/// little larger than their size, so that the flat faces have the area of the true surface.
struct LampMesh {
    std::vector<float> points, normals;
    std::vector<uint32_t> indices;
    double area = 0.0;

    uint32_t Add(GfVec3d const &p, GfVec3d const &n)
    {
        for (int i = 0; i < 3; ++i) {
            points.push_back(float(p[i]));
            normals.push_back(float(n[i]));
        }
        return uint32_t(points.size() / 3 - 1);
    }
    /// Counter-clockwise seen from the side the normals point to.
    void Triangle(uint32_t a, uint32_t b, uint32_t c)
    {
        GfVec3d p[3];
        const uint32_t at[3] = {a, b, c};
        for (int i = 0; i < 3; ++i) {
            p[i] = GfVec3d(points[at[i] * 3], points[at[i] * 3 + 1], points[at[i] * 3 + 2]);
        }
        const GfVec3d face = GfCross(p[1] - p[0], p[2] - p[0]);
        const GfVec3d n(normals[a * 3], normals[a * 3 + 1], normals[a * 3 + 2]);
        if (face.GetLength() <= 0.0) {
            return;
        }
        const bool flip = GfDot(face, n) < 0.0;
        indices.push_back(a);
        indices.push_back(flip ? c : b);
        indices.push_back(flip ? b : c);
    }
};

/// The area of the lamp as it stands in the stage, to share a normalized light's brightness over it.
double LampArea(LampMesh const &mesh, GfMatrix4d const &m)
{
    double area = 0.0;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        GfVec3d p[3];
        for (int k = 0; k < 3; ++k) {
            const uint32_t at = mesh.indices[i + k] * 3;
            p[k] = m.Transform(GfVec3d(mesh.points[at], mesh.points[at + 1], mesh.points[at + 2]));
        }
        area += 0.5 * GfCross(p[1] - p[0], p[2] - p[0]).GetLength();
    }
    return area;
}

LampMesh MakeLamp(HdRetinaLight const &light)
{
    LampMesh mesh;
    const GfVec3d front(0.0, 0.0, -1.0);
    if (light.type == HdPrimTypeTokens->rectLight) {
        const double w = 0.5 * light.width, h = 0.5 * light.height;
        const uint32_t a = mesh.Add(GfVec3d(-w, -h, 0), front), b = mesh.Add(GfVec3d(w, -h, 0), front);
        const uint32_t c = mesh.Add(GfVec3d(w, h, 0), front), d = mesh.Add(GfVec3d(-w, h, 0), front);
        mesh.Triangle(a, b, c);
        mesh.Triangle(a, c, d);
    } else if (light.type == HdPrimTypeTokens->diskLight) {
        const int sides = 48;
        const double r = light.size * std::sqrt(M_PI / (0.5 * sides * std::sin(2.0 * M_PI / sides)));
        const uint32_t centre = mesh.Add(GfVec3d(0.0), front);
        for (int i = 0; i < sides; ++i) {
            const double a = 2.0 * M_PI * i / sides;
            mesh.Add(GfVec3d(r * std::cos(a), r * std::sin(a), 0), front);
        }
        for (int i = 0; i < sides; ++i) {
            mesh.Triangle(centre, centre + 1 + i, centre + 1 + (i + 1) % sides);
        }
    } else if (light.type == HdPrimTypeTokens->cylinderLight) {
        // A tube along X without caps.
        const int sides = 24;
        const double r = light.size * (M_PI / sides) / std::sin(M_PI / sides), half = 0.5 * light.length;
        for (int i = 0; i < sides; ++i) {
            const double a = 2.0 * M_PI * i / sides;
            const GfVec3d n(0, std::cos(a), std::sin(a));
            mesh.Add(GfVec3d(-half, r * n[1], r * n[2]), n);
            mesh.Add(GfVec3d(half, r * n[1], r * n[2]), n);
        }
        for (int i = 0; i < sides; ++i) {
            const uint32_t a = 2 * i, b = 2 * ((i + 1) % sides);
            mesh.Triangle(a, a + 1, b + 1);
            mesh.Triangle(a, b + 1, b);
        }
    } else {
        const int rings = 16, sides = 32;
        for (int j = 0; j <= rings; ++j) {
            const double v = M_PI * j / rings;
            for (int i = 0; i < sides; ++i) {
                const double a = 2.0 * M_PI * i / sides;
                const GfVec3d n(std::sin(v) * std::cos(a), std::cos(v), std::sin(v) * std::sin(a));
                mesh.Add(n * double(light.size), n);
            }
        }
        for (int j = 0; j < rings; ++j) {
            for (int i = 0; i < sides; ++i) {
                const uint32_t a = j * sides + i, b = j * sides + (i + 1) % sides;
                mesh.Triangle(a, b, b + sides);
                mesh.Triangle(a, b + sides, a + sides);
            }
        }
        const double flat = LampArea(mesh, GfMatrix4d(1.0)), round = 4.0 * M_PI * double(light.size) * double(light.size);
        if (flat > 0.0) {
            const float grow = float(std::sqrt(round / flat));
            for (float &x : mesh.points) {
                x *= grow;
            }
        }
    }
    return mesh;
}

void SurfaceToFloats(HdRetinaSurface const &s, SurfaceImages const &images, float m[RETINA_MATERIAL_FLOATS])
{
    for (size_t i = 0; i < RETINA_MATERIAL_FLOATS; ++i) {
        m[i] = 0.0f;
    }
    // An image multiplies the material's own value, so a textured input leaves 1 there, or the texture's scale.
    GfVec3f base = s.diffuseColor;
    if (images.base != 0 && s.diffuseTexture.Wired()) {
        base = images.baseBaked ? GfVec3f(1.0f) : GfVec3f(s.diffuseTexture.scale[0], s.diffuseTexture.scale[1], s.diffuseTexture.scale[2]);
    }
    GfVec3f emission = s.emissiveColor;
    if (images.emission != 0) {
        emission = images.emissionBaked ? GfVec3f(1.0f)
                                        : GfVec3f(s.emissiveTexture.scale[0], s.emissiveTexture.scale[1], s.emissiveTexture.scale[2]);
    }
    const bool roughMap = images.metalRoughness != 0 && s.roughnessTexture.Wired();
    const bool metalMap = images.metalRoughness != 0 && (s.metallicTexture.Wired() || images.shine);
    const float opacity = images.alpha ? 1.0f : s.opacity;
    const bool seeThrough = images.alpha || opacity < 1.0f;
    m[0] = base[0]; m[1] = base[1]; m[2] = base[2];
    m[3] = roughMap ? 1.0f : s.roughness;
    m[4] = emission[0]; m[5] = emission[1]; m[6] = emission[2];
    m[7] = metalMap ? 1.0f : s.metallic;
    m[13] = s.ior;
    m[14] = opacity;
    m[15] = seeThrough ? (s.opacityThreshold > 0.0f ? float(RETINA_ALPHA_CUTOUT) : float(RETINA_ALPHA_BLEND)) : float(RETINA_ALPHA_OPAQUE);
    m[16] = s.opacityThreshold > 0.0f ? s.opacityThreshold : 0.5f;
    m[17] = s.clearcoat;
    m[18] = s.clearcoatRoughness;
    m[22] = 0.5f;
    m[24] = float(images.base);
    m[25] = float(images.emission);
    m[26] = float(images.metalRoughness);
    m[27] = float(images.normal);
}

/// An image file as RGBA8 with its first row on top. `linear` says a float file's numbers were light, not sRGB.
struct Loaded {
    int width = 0, height = 0;
    bool linear = false;
    /// What sourceColorSpace auto makes of the file: sRGB when it has 8 bits and three or four channels.
    bool srgb = false;
    std::vector<uint8_t> rgba;

    bool Empty() const { return rgba.empty(); }
    /// The texel of a picture of another size that covers the same place.
    const uint8_t *At(int x, int y, int ofWidth, int ofHeight) const
    {
        const int sx = std::min(width - 1, int((int64_t(x) * width) / ofWidth));
        const int sy = std::min(height - 1, int((int64_t(y) * height) / ofHeight));
        return &rgba[(size_t(sy) * width + sx) * 4];
    }
};

uint8_t ToByte(float v)
{
    return uint8_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

float ToLinear(float v)
{
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

float ToSrgb(float v)
{
    v = std::clamp(v, 0.0f, 1.0f);
    return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

/// Halves a picture, averaging each two by two block, until its longer side fits `limit`.
void Shrink(Loaded *image, int limit)
{
    while (std::max(image->width, image->height) > limit && image->width > 1 && image->height > 1) {
        const int w = image->width / 2, h = image->height / 2;
        std::vector<uint8_t> half(size_t(w) * h * 4);
        for (int y = 0; y < h; ++y) {
            const uint8_t *a = &image->rgba[size_t(2 * y) * image->width * 4];
            const uint8_t *b = a + size_t(image->width) * 4;
            uint8_t *to = &half[size_t(y) * w * 4];
            for (int x = 0; x < w; ++x) {
                for (int c = 0; c < 4; ++c) {
                    to[x * 4 + c] = uint8_t((a[x * 8 + c] + a[x * 8 + 4 + c] + b[x * 8 + c] + b[x * 8 + 4 + c] + 2) / 4);
                }
            }
        }
        image->rgba.swap(half);
        image->width = w;
        image->height = h;
    }
}

Loaded LoadImage(std::string const &path)
{
    Loaded out;
    HioImageSharedPtr image = HioImage::OpenForReading(path);
    if (!image) {
        return out;
    }
    // The reader hands pixels over only in the file's own format.
    HioImage::StorageSpec spec;
    spec.width = image->GetWidth();
    spec.height = image->GetHeight();
    spec.depth = 1;
    spec.format = image->GetFormat();
    spec.flipped = false;
    const int channels = int(HioGetComponentCount(spec.format));
    const HioType type = HioGetHioType(spec.format);
    const size_t bytes = HioGetDataSizeOfType(type);
    if (spec.width <= 0 || spec.height <= 0 || channels < 1 || channels > 4
        || (type != HioTypeUnsignedByte && type != HioTypeUnsignedShort && type != HioTypeHalfFloat && type != HioTypeFloat)) {
        return out;
    }
    const size_t count = size_t(spec.width) * spec.height;
    std::vector<uint8_t> file(count * channels * bytes);
    spec.data = file.data();
    if (!image->Read(spec)) {
        return out;
    }
    auto value = [&](size_t i, int c) -> uint8_t {
        const uint8_t *at = &file[(i * channels + c) * bytes];
        switch (type) {
        case HioTypeUnsignedByte:
            return *at;
        case HioTypeUnsignedShort: {
            uint16_t v;
            std::memcpy(&v, at, 2);
            return uint8_t((uint32_t(v) * 255u + 32767u) / 65535u);
        }
        case HioTypeHalfFloat: {
            GfHalf v;
            std::memcpy(static_cast<void *>(&v), at, 2);
            return ToByte(float(v));
        }
        default: {
            float v;
            std::memcpy(&v, at, 4);
            return ToByte(v);
        }
        }
    };
    out.linear = type == HioTypeHalfFloat || type == HioTypeFloat;
    out.srgb = type == HioTypeUnsignedByte && channels >= 3;
    out.rgba.resize(count * 4);
    for (size_t i = 0; i < count; ++i) {
        uint8_t *to = &out.rgba[i * 4];
        // One and two channels are grey and grey with alpha.
        to[0] = value(i, 0);
        to[1] = channels >= 3 ? value(i, 1) : to[0];
        to[2] = channels >= 3 ? value(i, 2) : to[0];
        to[3] = channels == 4 ? value(i, 3) : (channels == 2 ? value(i, 1) : 255);
    }
    out.width = spec.width;
    out.height = spec.height;
    return out;
}

/// A picture of light: linear RGB floats, first row on top. Empty when the file cannot be read.
struct Light {
    int width = 0, height = 0;
    std::vector<float> rgb;
};

Light LoadLight(std::string const &path)
{
    Light out;
    HioImageSharedPtr image = HioImage::OpenForReading(path);
    if (!image) {
        return out;
    }
    HioImage::StorageSpec spec;
    spec.width = image->GetWidth();
    spec.height = image->GetHeight();
    spec.depth = 1;
    spec.format = image->GetFormat();
    spec.flipped = false;
    const int channels = int(HioGetComponentCount(spec.format));
    const HioType type = HioGetHioType(spec.format);
    const size_t bytes = HioGetDataSizeOfType(type);
    if (spec.width <= 0 || spec.height <= 0 || channels < 1 || channels > 4
        || (type != HioTypeUnsignedByte && type != HioTypeUnsignedShort && type != HioTypeHalfFloat && type != HioTypeFloat)) {
        return out;
    }
    const size_t count = size_t(spec.width) * spec.height;
    std::vector<uint8_t> file(count * channels * bytes);
    spec.data = file.data();
    if (!image->Read(spec)) {
        return out;
    }
    out.rgb.resize(count * 3);
    for (size_t i = 0; i < count; ++i) {
        for (int c = 0; c < 3; ++c) {
            const uint8_t *at = &file[(i * channels + (channels >= 3 ? c : 0)) * bytes];
            float v = 0.0f;
            if (type == HioTypeUnsignedByte) {
                v = ToLinear(float(*at) / 255.0f);
            } else if (type == HioTypeUnsignedShort) {
                uint16_t n;
                std::memcpy(&n, at, 2);
                v = ToLinear(float(n) / 65535.0f);
            } else if (type == HioTypeHalfFloat) {
                GfHalf n;
                std::memcpy(static_cast<void *>(&n), at, 2);
                v = float(n);
            } else {
                std::memcpy(&v, at, 4);
            }
            out.rgb[i * 3 + c] = std::isfinite(v) ? std::max(v, 0.0f) : 0.0f;
        }
    }
    out.width = spec.width;
    out.height = spec.height;
    return out;
}

/// Three positive numbers in the engine's sky format: nine bits each and a shared exponent.
uint32_t Rgb9e5(float r, float g, float b)
{
    const float top = std::min(std::max(r, std::max(g, b)), 65000.0f);
    if (!(top > 0.0f)) {
        return 0;
    }
    // value = mantissa * 2^(e - 24), mantissa below 512.
    int e = std::clamp(int(std::floor(std::log2(top))) + 1 + 15, 0, 31);
    float scale = std::ldexp(1.0f, e - 24);
    if (std::lround(top / scale) >= 512 && e < 31) {
        ++e;
        scale *= 2.0f;
    }
    auto part = [&](float v) { return uint32_t(std::clamp(std::lround(std::min(v, 65000.0f) / scale), 0l, 511l)); };
    return part(r) | (part(g) << 9) | (part(b) << 18) | (uint32_t(e) << 27);
}

/// Image files read once per build, and the pictures made from them for the engine.
struct ImageShelf {
    int limit = 4096;
    std::map<std::string, Loaded> files;
    std::map<std::string, uint32_t> made;

    Loaded const &File(std::string const &path)
    {
        auto known = files.find(path);
        if (known == files.end()) {
            known = files.emplace(path, LoadImage(path)).first;
            if (known->second.Empty()) {
                TF_WARN("hdRetina: cannot read the image %s", path.c_str());
            }
            Shrink(&known->second, limit);
        }
        return known->second;
    }
};

/// One number of a texture as the surface reads it: the chosen channel, scaled and biased.
/// One number of a picture for a material input that is not a colour. UsdUVTexture decodes sRGB for these as
/// well when the texture says so, or says nothing and the file is 8 bits of RGB; alpha is never encoded.
float Number(HdRetinaTexture const &t, Loaded const &file, const uint8_t *texel)
{
    const int c = t.channel < 0 ? 0 : t.channel;
    float stored = float(texel[c]) / 255.0f;
    if (c < 3 && !t.raw && (t.srgb || file.srgb)) {
        stored = ToLinear(stored);
    }
    return std::clamp(stored * t.scale[c] + t.bias[c], 0.0f, 1.0f);
}

/// Number() for every byte a texel can hold: a picture has millions of texels and 256 values.
std::array<uint8_t, 256> NumberTable(HdRetinaTexture const &t, Loaded const &file)
{
    std::array<uint8_t, 256> table;
    uint8_t texel[4];
    for (int v = 0; v < 256; ++v) {
        texel[0] = texel[1] = texel[2] = texel[3] = uint8_t(v);
        table[v] = ToByte(Number(t, file, texel));
    }
    return table;
}

/// Runs `row(y)` for every row of a picture, on all cores.
template <class Row>
void EachRow(int height, Row const &row)
{
    WorkParallelForN(size_t(height), [&](size_t begin, size_t end) {
        for (size_t y = begin; y < end; ++y) {
            row(int(y));
        }
    }, 64);
}

/// How much of a mirror each byte of an ior texture makes the surface, 0 to 1, beyond what `base` (the
/// material's constant ior) already reflects. The engine has one ior for a material, so a textured one is
/// folded into the metal and base colour pictures. An ior below 1 reflects all light past its critical
/// angle: 1 - ior^2 of what falls on the surface, which is how exporters that write a specular map into
/// ior get their white trims.
std::array<float, 256> ShineTable(HdRetinaTexture const &t, Loaded const &file, float base)
{
    auto facing = [](float ior) {
        const float r = (ior - 1.0f) / (ior + 1.0f);
        return r * r;
    };
    const int c = t.channel < 0 ? 0 : t.channel;
    const bool decode = c < 3 && !t.raw && (t.srgb || file.srgb);
    const float floor = facing(std::max(base, 1.0f));
    std::array<float, 256> table;
    for (int v = 0; v < 256; ++v) {
        const float stored = float(v) / 255.0f;
        const float ior = std::max(0.0f, (decode ? ToLinear(stored) : stored) * t.scale[c] + t.bias[c]);
        const float mirror = ior >= 1.0f ? facing(ior) : 1.0f - ior * ior * (1.0f - facing(ior));
        table[v] = std::clamp((mirror - floor) / (1.0f - floor), 0.0f, 1.0f);
    }
    return table;
}

/// True when a normal map's scale, bias and colour space are the usual ones: raw numbers, 2 x - 1.
bool PlainNormals(HdRetinaTexture const &t, Loaded const &file)
{
    if (!t.raw && (t.srgb || file.srgb)) {
        return false;
    }
    for (int c = 0; c < 3; ++c) {
        if (t.scale[c] != 2.0f || t.bias[c] != -1.0f) {
            return false;
        }
    }
    return true;
}

/// A normal map as its texture reader spells it out (colour space, then scale and bias), stored again as
/// the 2 x - 1 the engine reads. hdCycles reads them this way; a reader that leaves scale and bias at 1 and 0
/// then tilts every normal.
std::vector<uint8_t> LiteralNormals(HdRetinaTexture const &t, Loaded const &file)
{
    const bool decode = !t.raw && (t.srgb || file.srgb);
    std::array<std::array<float, 256>, 3> table;
    for (int c = 0; c < 3; ++c) {
        for (int v = 0; v < 256; ++v) {
            const float stored = float(v) / 255.0f;
            table[c][v] = (decode ? ToLinear(stored) : stored) * t.scale[c] + t.bias[c];
        }
    }
    std::vector<uint8_t> out(file.rgba.size());
    EachRow(file.height, [&](int y) {
        const uint8_t *from = &file.rgba[size_t(y) * file.width * 4];
        uint8_t *to = &out[size_t(y) * file.width * 4];
        for (int x = 0; x < file.width; ++x, from += 4, to += 4) {
            GfVec3f n(table[0][from[0]], table[1][from[1]], table[2][from[2]]);
            const float length = n.GetLength();
            n = length > 1e-6f ? n / length : GfVec3f(0.0f, 0.0f, 1.0f);
            for (int c = 0; c < 3; ++c) {
                to[c] = ToByte(0.5f * n[c] + 0.5f);
            }
            to[3] = from[3];
        }
    });
    return out;
}

/// Colour picture for the base or the emission: sRGB bytes. Sets `baked` when scale and bias went into the pixels.
std::vector<uint8_t> ColourPicture(HdRetinaTexture const &t, Loaded const &file, bool *baked)
{
    const bool plain = !t.raw && !file.linear && t.channel < 0 && t.bias[0] == 0.0f && t.bias[1] == 0.0f && t.bias[2] == 0.0f;
    *baked = !plain;
    if (plain) {
        return file.rgba;
    }
    std::vector<uint8_t> out(file.rgba.size());
    const bool data = t.raw || file.linear;
    // What each stored byte becomes, for each of the three channels read.
    std::array<std::array<uint8_t, 256>, 3> table;
    int from[3];
    for (int c = 0; c < 3; ++c) {
        from[c] = t.channel < 0 ? c : t.channel;
        for (int v = 0; v < 256; ++v) {
            const float stored = float(v) / 255.0f;
            const float light = (data ? stored : ToLinear(stored)) * t.scale[from[c]] + t.bias[from[c]];
            table[c][v] = ToByte(ToSrgb(light));
        }
    }
    EachRow(file.height, [&](int y) {
        const uint8_t *in = &file.rgba[size_t(y) * file.width * 4];
        uint8_t *to = &out[size_t(y) * file.width * 4];
        for (int x = 0; x < file.width; ++x, in += 4, to += 4) {
            to[0] = table[0][in[from[0]]];
            to[1] = table[1][in[from[1]]];
            to[2] = table[2][in[from[2]]];
            to[3] = in[3];
        }
    });
    return out;
}

} // namespace

HdRetinaRenderPass::HdRetinaRenderPass(HdRenderIndex *index, HdRprimCollection const &collection,
                                       HdRetinaRenderDelegate *delegate, HdRetinaRenderParam *param)
    : HdRenderPass(index, collection), _delegate(delegate), _param(param)
{
}

HdRetinaRenderPass::~HdRetinaRenderPass()
{
    EnterThread();
    _Close();
}

void HdRetinaRenderPass::_Close()
{
    if (_engine != 0) {
        // The engine has no teardown yet: this forgets it, and its GPU memory stays until the process ends.
        retina_free(_engine);
        _engine = 0;
    }
    _open = false;
}

bool HdRetinaRenderPass::_Check(int32_t code, const char *what)
{
    if (code == RETINA_OK) {
        return true;
    }
    char text[512] = {0};
    if (_engine != 0) {
        retina_error(_engine, reinterpret_cast<uint8_t *>(text), sizeof(text) - 1);
    }
    const char *trap = code == 0 ? blood_last_trap_msg() : nullptr;
    TF_RUNTIME_ERROR("hdRetina: %s failed with code %d (vulkan %d): %s%s", what, int(code),
                     _engine != 0 ? int(retina_gpu_code(_engine)) : 0, text, trap ? trap : "");
    return false;
}

bool HdRetinaRenderPass::_Build(unsigned int width, unsigned int height)
{
    _Close();
    if (!_Check(retina_new(&_engine), "retina_new")) {
        return false;
    }

    const std::string up = _delegate->GetRenderSetting<std::string>(HdRetinaRenderSettingsTokens->upAxis, "Y");
    const double metres = _delegate->GetRenderSetting<double>(HdRetinaRenderSettingsTokens->metersPerUnit, 1.0);
    _toEngine = GfMatrix4d(1.0);
    if (up == "Z" || up == "z") {
        _toEngine.SetRotate(GfRotation(GfVec3d(1.0, 0.0, 0.0), -90.0));
    }
    _metres = metres > 0.0 ? metres : 1.0;
    _toEngine = _toEngine * GfMatrix4d().SetScale(_metres);
    _objectPrimIds.clear();
    _objectFaces.clear();

    // HDRETINA_TIMING=1 prints how long each part of the build takes.
    const bool timing = !TfGetenv("HDRETINA_TIMING").empty();
    auto clock = std::chrono::steady_clock::now();
    auto lap = [&](const char *what) {
        const auto now = std::chrono::steady_clock::now();
        if (timing) {
            std::fprintf(stderr, "hdRetina build: %-22s %.2f s\n", what, std::chrono::duration<double>(now - clock).count());
        }
        clock = now;
    };
    // Materials first: meshes name them triangle by triangle.
    ImageShelf shelf;
    // The engine takes pictures up to 4096 on a side; the default keeps big texture sets within memory.
    shelf.limit = std::clamp(_delegate->GetRenderSetting<int>(HdRetinaRenderSettingsTokens->maxTextureSize, 2048), 16, 4096);
    // Off by default: read the places where hdCycles and UsdLux or this delegate part ways as hdCycles does.
    const bool compat = _delegate->GetRenderSetting<bool>(HdRetinaRenderSettingsTokens->hdCyclesCompat, false);
    auto give = [&](std::string const &key, int w, int h, std::vector<uint8_t> const &pixels, uint32_t *id) {
        if (!_Check(retina_add_image(_engine, uint32_t(w), uint32_t(h), pixels.data(), pixels.size(), id), "retina_add_image")) {
            return false;
        }
        shelf.made[key] = *id;
        return true;
    };
    // Reading and shrinking the files is most of the wait on a textured stage: do them all at once.
    {
        std::vector<std::string> wanted;
        for (auto const &entry : _param->materials) {
            HdRetinaSurface const &s = entry.second->surface;
            for (HdRetinaTexture const *t : {&s.diffuseTexture, &s.emissiveTexture, &s.roughnessTexture, &s.metallicTexture,
                                             &s.opacityTexture, &s.normalTexture, &s.iorTexture}) {
                if (t->Wired()) {
                    wanted.push_back(t->file);
                }
            }
        }
        std::sort(wanted.begin(), wanted.end());
        wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());
        std::vector<Loaded> read(wanted.size());
        const int limit = shelf.limit;
        WorkParallelForN(wanted.size(), [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                read[i] = LoadImage(wanted[i]);
                Shrink(&read[i], limit);
            }
        }, 1);
        for (size_t i = 0; i < wanted.size(); ++i) {
            if (read[i].Empty()) {
                TF_WARN("hdRetina: cannot read the image %s", wanted[i].c_str());
            }
            shelf.files.emplace(wanted[i], std::move(read[i]));
        }
    }
    lap("reading image files");
    std::map<SdfPath, uint32_t> materials;
    for (auto const &entry : _param->materials) {
        HdRetinaSurface const &s = entry.second->surface;
        SurfaceImages images;

        // Base colour, with the opacity in its alpha when a texture drives it.
        if (s.diffuseTexture.Wired() || s.opacityTexture.Wired()) {
            Loaded const *colour = s.diffuseTexture.Wired() ? &shelf.File(s.diffuseTexture.file) : nullptr;
            Loaded const *shine = colour && !colour->Empty() && s.iorTexture.Wired() ? &shelf.File(s.iorTexture.file) : nullptr;
            if (shine && shine->Empty()) {
                shine = nullptr;
            }
            const std::string key = "base|" + s.diffuseTexture.Key() + "|" + s.opacityTexture.Key() +
                (shine ? TfStringPrintf("|ior|%s|%s|%g,%g", s.iorTexture.Key().c_str(), s.metallicTexture.Key().c_str(), s.metallic, s.ior) : std::string());
            auto known = shelf.made.find(key);
            Loaded const *alpha = s.opacityTexture.Wired() ? &shelf.File(s.opacityTexture.file) : nullptr;
            if (colour && colour->Empty()) {
                colour = nullptr;
            }
            if (alpha && alpha->Empty()) {
                alpha = nullptr;
            }
            if (colour || alpha) {
                const int w = colour ? colour->width : alpha->width, h = colour ? colour->height : alpha->height;
                std::vector<uint8_t> pixels;
                if (colour) {
                    pixels = ColourPicture(s.diffuseTexture, *colour, &images.baseBaked);
                    if (shine && known == shelf.made.end()) {
                        // Where a textured ior makes a mirror of a surface that is no metal, the mirror is white.
                        Loaded const *metal = s.metallicTexture.Wired() ? &shelf.File(s.metallicTexture.file) : nullptr;
                        if (metal && metal->Empty()) {
                            metal = nullptr;
                        }
                        const std::array<float, 256> mirror = ShineTable(s.iorTexture, *shine, s.ior);
                        const std::array<uint8_t, 256> metallic = metal ? NumberTable(s.metallicTexture, *metal) : std::array<uint8_t, 256>();
                        const int shineChannel = std::max(0, s.iorTexture.channel), metalChannel = std::max(0, s.metallicTexture.channel);
                        EachRow(h, [&](int y) {
                            for (int x = 0; x < w; ++x) {
                                const float m = metal ? float(metallic[metal->At(x, y, w, h)[metalChannel]]) / 255.0f : s.metallic;
                                const float white = mirror[shine->At(x, y, w, h)[shineChannel]] * (1.0f - m);
                                if (white > 0.0f) {
                                    uint8_t *to = &pixels[(size_t(y) * w + x) * 4];
                                    for (int c = 0; c < 3; ++c) {
                                        const float light = ToLinear(float(to[c]) / 255.0f);
                                        to[c] = ToByte(ToSrgb(light + (1.0f - light) * white));
                                    }
                                }
                            }
                        });
                    }
                } else {
                    // Only the opacity is textured: a white picture leaves the constant colour as it is.
                    pixels.assign(size_t(w) * h * 4, 255);
                }
                std::atomic<bool> seeThrough(false);
                const std::array<uint8_t, 256> opacity = alpha ? NumberTable(s.opacityTexture, *alpha) : std::array<uint8_t, 256>();
                const int channel = std::max(0, s.opacityTexture.channel);
                EachRow(h, [&](int y) {
                    bool any = false;
                    for (int x = 0; x < w; ++x) {
                        uint8_t &a = pixels[(size_t(y) * w + x) * 4 + 3];
                        a = alpha ? opacity[alpha->At(x, y, w, h)[channel]] : 255;
                        any = any || a < 254;
                    }
                    if (any) {
                        seeThrough = true;
                    }
                });
                // Exporters often wire the alpha of a picture that has none: that surface stays opaque.
                images.alpha = seeThrough;
                if (known != shelf.made.end()) {
                    images.base = known->second;
                } else if (!give(key, w, h, pixels, &images.base)) {
                    return false;
                }
                if (!colour) {
                    images.baseBaked = false;
                }
            }
        }
        if (s.emissiveTexture.Wired()) {
            const std::string key = "emission|" + s.emissiveTexture.Key();
            Loaded const &file = shelf.File(s.emissiveTexture.file);
            if (!file.Empty()) {
                const std::vector<uint8_t> pixels = ColourPicture(s.emissiveTexture, file, &images.emissionBaked);
                auto known = shelf.made.find(key);
                if (known != shelf.made.end()) {
                    images.emission = known->second;
                } else if (!give(key, file.width, file.height, pixels, &images.emission)) {
                    return false;
                }
            }
        }
        // Roughness in green and metal in blue, as the engine reads them; an input without a texture stays 1 there.
        if (s.roughnessTexture.Wired() || s.metallicTexture.Wired() || s.iorTexture.Wired()) {
            Loaded const *shine = s.iorTexture.Wired() ? &shelf.File(s.iorTexture.file) : nullptr;
            if (shine && shine->Empty()) {
                shine = nullptr;
            }
            const std::string key = "mr|" + s.roughnessTexture.Key() + "|" + s.metallicTexture.Key() +
                (shine ? TfStringPrintf("|ior|%s|%g,%g", s.iorTexture.Key().c_str(), s.metallic, s.ior) : std::string());
            Loaded const *rough = s.roughnessTexture.Wired() ? &shelf.File(s.roughnessTexture.file) : nullptr;
            Loaded const *metal = s.metallicTexture.Wired() ? &shelf.File(s.metallicTexture.file) : nullptr;
            if (rough && rough->Empty()) {
                rough = nullptr;
            }
            if (metal && metal->Empty()) {
                metal = nullptr;
            }
            auto known = shelf.made.find(key);
            images.shine = shine != nullptr;
            if (known != shelf.made.end()) {
                images.metalRoughness = known->second;
            } else if (rough || metal || shine) {
                const int w = std::max({rough ? rough->width : 0, metal ? metal->width : 0, shine ? shine->width : 0});
                const int h = std::max({rough ? rough->height : 0, metal ? metal->height : 0, shine ? shine->height : 0});
                const std::array<float, 256> mirror = shine ? ShineTable(s.iorTexture, *shine, s.ior) : std::array<float, 256>();
                const int shineChannel = std::max(0, s.iorTexture.channel);
                std::vector<uint8_t> pixels(size_t(w) * h * 4, 255);
                const std::array<uint8_t, 256> roughness = rough ? NumberTable(s.roughnessTexture, *rough) : std::array<uint8_t, 256>();
                const std::array<uint8_t, 256> metallic = metal ? NumberTable(s.metallicTexture, *metal) : std::array<uint8_t, 256>();
                const int roughChannel = std::max(0, s.roughnessTexture.channel), metalChannel = std::max(0, s.metallicTexture.channel);
                EachRow(h, [&](int y) {
                    for (int x = 0; x < w; ++x) {
                        uint8_t *to = &pixels[(size_t(y) * w + x) * 4];
                        if (rough) {
                            to[1] = roughness[rough->At(x, y, w, h)[roughChannel]];
                        }
                        if (metal) {
                            to[2] = metallic[metal->At(x, y, w, h)[metalChannel]];
                        }
                        if (shine) {
                            // The picture then holds all of the metal: the constant too, when no texture drives it.
                            const float m = metal ? float(to[2]) / 255.0f : s.metallic;
                            to[2] = ToByte(1.0f - (1.0f - m) * (1.0f - mirror[shine->At(x, y, w, h)[shineChannel]]));
                        }
                    }
                });
                if (!give(key, w, h, pixels, &images.metalRoughness)) {
                    return false;
                }
            }
        }
        if (s.normalTexture.Wired()) {
            Loaded const &file = shelf.File(s.normalTexture.file);
            const bool literal = compat && !file.Empty() && !PlainNormals(s.normalTexture, file);
            const std::string key = "normal|" + (literal ? s.normalTexture.Key() : s.normalTexture.file);
            auto known = shelf.made.find(key);
            if (known != shelf.made.end()) {
                images.normal = known->second;
            } else if (literal) {
                if (!give(key, file.width, file.height, LiteralNormals(s.normalTexture, file), &images.normal)) {
                    return false;
                }
            } else if (!file.Empty() && !give(key, file.width, file.height, file.rgba, &images.normal)) {
                return false;
            }
        }
        // A file that could not be read leaves its input at the constant value.
        HdRetinaSurface used = s;
        if (images.metalRoughness != 0) {
            if (s.roughnessTexture.Wired() && shelf.File(s.roughnessTexture.file).Empty()) {
                used.roughnessTexture = HdRetinaTexture();
            }
            if (s.metallicTexture.Wired() && shelf.File(s.metallicTexture.file).Empty()) {
                used.metallicTexture = HdRetinaTexture();
            }
        }
        if (s.diffuseTexture.Wired() && shelf.File(s.diffuseTexture.file).Empty()) {
            used.diffuseTexture = HdRetinaTexture();
        }
        float m[RETINA_MATERIAL_FLOATS];
        SurfaceToFloats(used, images, m);
        uint32_t id = 0;
        if (!_Check(retina_add_material(_engine, m, RETINA_MATERIAL_FLOATS, &id), "retina_add_material")) {
            return false;
        }
        materials[entry.first] = id;
    }
    lap("materials and images");
    // Meshes without a material take their display colour, or mid grey.
    std::map<std::array<int, 3>, uint32_t> fallbacks;
    auto fallback = [&](GfVec3f const &color, uint32_t *id) {
        const std::array<int, 3> key = {int(color[0] * 1000), int(color[1] * 1000), int(color[2] * 1000)};
        auto known = fallbacks.find(key);
        if (known != fallbacks.end()) {
            *id = known->second;
            return true;
        }
        HdRetinaSurface s;
        s.diffuseColor = color;
        float m[RETINA_MATERIAL_FLOATS];
        SurfaceToFloats(s, SurfaceImages(), m);
        if (!_Check(retina_add_material(_engine, m, RETINA_MATERIAL_FLOATS, id), "retina_add_material")) {
            return false;
        }
        fallbacks[key] = *id;
        return true;
    };

    size_t objects = 0;
    for (HdRetinaMesh *mesh : _param->meshes) {
        if (!mesh->visible || mesh->indices.empty()) {
            continue;
        }
        uint32_t material = 0;
        auto bound = materials.find(mesh->GetMaterialId());
        if (bound != materials.end()) {
            material = bound->second;
        } else if (!fallback(mesh->hasDisplayColor ? mesh->displayColor : GfVec3f(0.8f), &material)) {
            return false;
        }
        std::vector<uint32_t> perTriangle;
        if (!mesh->triangleMaterials.empty()) {
            perTriangle.reserve(mesh->triangleMaterials.size());
            for (SdfPath const &path : mesh->triangleMaterials) {
                auto it = materials.find(path);
                perTriangle.push_back(it != materials.end() ? it->second : material);
            }
        }
        uint64_t meshId = 0;
        if (!_Check(retina_add_mesh(_engine, mesh->points.data(), mesh->points.size(), mesh->normals.data(), mesh->normals.size(),
                                    mesh->uvs.data(), mesh->uvs.size(), mesh->indices.data(), mesh->indices.size(),
                                    perTriangle.data(), perTriangle.size(), &meshId),
                    mesh->GetId().GetText())) {
            return false;
        }
        const GfMatrix4d m = mesh->transform * _toEngine;
        float t[12];
        for (int row = 0; row < 4; ++row) {
            for (int c = 0; c < 3; ++c) {
                t[row * 3 + c] = float(m[row][c]);
            }
        }
        uint64_t objectId = 0;
        if (!_Check(retina_add_object(_engine, meshId, material, t, 12, &objectId), "retina_add_object")) {
            return false;
        }
        _objectPrimIds.push_back(mesh->GetPrimId());
        _objectFaces.push_back(&mesh->triangleFaces);
        ++objects;
    }
    // Lamps: rect, disk, sphere and cylinder lights are meshes that only give light.
    auto bright = [](const HdRetinaLight *l) { return 0.2126f * l->light[0] + 0.7152f * l->light[1] + 0.0722f * l->light[2]; };
    for (HdRetinaLight *light : _param->lights) {
        if (!light->visible || !light->IsLamp() || bright(light) <= 0.0f) {
            continue;
        }
        if ((light->type == HdPrimTypeTokens->rectLight && std::min(light->width, light->height) <= 0.0f) ||
            (light->type != HdPrimTypeTokens->rectLight && light->size <= 0.0f) ||
            (light->type == HdPrimTypeTokens->cylinderLight && light->length <= 0.0f)) {
            TF_WARN("hdRetina: %s has no size and is not drawn", light->GetId().GetText());
            continue;
        }
        if (light->shaped) {
            TF_WARN("hdRetina: the cone, focus and IES profile of %s are not drawn; it shines evenly", light->GetId().GetText());
        }
        LampMesh lamp = MakeLamp(*light);
        GfMatrix4d placed = light->transform;
        if (compat && light->type == HdPrimTypeTokens->sphereLight) {
            // The hdCycles this was measured against keeps a sphere light's radius whatever its scale, and a
            // point inside the sphere is lit by it. So the sphere shines inwards: from outside the far half is
            // seen through the near half, which looks the same, and from inside it lights as hdCycles does.
            placed.Orthonormalize(false);
            for (float &n : lamp.normals) {
                n = -n;
            }
            for (size_t i = 0; i + 2 < lamp.indices.size(); i += 3) {
                std::swap(lamp.indices[i + 1], lamp.indices[i + 2]);
            }
        }
        const GfMatrix4d m = placed * _toEngine;
        GfVec3f glow = light->light;
        if (light->normalize) {
            // The brightness is for the whole lamp, whatever its size: one unit of area gives `light`.
            const double area = LampArea(lamp, placed);
            if (area <= 0.0) {
                continue;
            }
            glow /= float(area);
        }
        float values[RETINA_MATERIAL_FLOATS];
        for (size_t i = 0; i < RETINA_MATERIAL_FLOATS; ++i) {
            values[i] = 0.0f;
        }
        values[3] = 1.0f;
        values[4] = glow[0];
        values[5] = glow[1];
        values[6] = glow[2];
        values[13] = 1.5f;
        values[14] = 1.0f;
        values[28] = 1.0f;
        values[29] = 1.0f;
        uint32_t material = 0;
        uint64_t meshId = 0, objectId = 0;
        float t[12];
        for (int row = 0; row < 4; ++row) {
            for (int c = 0; c < 3; ++c) {
                t[row * 3 + c] = float(m[row][c]);
            }
        }
        if (!_Check(retina_add_material(_engine, values, RETINA_MATERIAL_FLOATS, &material), "retina_add_material") ||
            !_Check(retina_add_mesh(_engine, lamp.points.data(), lamp.points.size(), lamp.normals.data(), lamp.normals.size(), nullptr, 0,
                                    lamp.indices.data(), lamp.indices.size(), nullptr, 0, &meshId),
                    light->GetId().GetText()) ||
            !_Check(retina_add_object(_engine, meshId, material, t, 12, &objectId), "retina_add_object")) {
            return false;
        }
        _objectPrimIds.push_back(-1);
        _objectFaces.push_back(nullptr);
    }
    if (objects == 0) {
        // Nothing to draw: leave the buffers at their clear value.
        _Close();
        return false;
    }

    lap("meshes");
    // Lights. With none at all the engine's own gradient sky lights the scene.
    GfVec3f dome(0.0f);
    bool anyLight = false;
    const HdRetinaLight *sun = nullptr;
    for (HdRetinaLight *light : _param->lights) {
        if (!light->visible) {
            continue;
        }
        anyLight = true;
        if (light->type == HdPrimTypeTokens->domeLight) {
            dome += light->light;
        } else if (light->type == HdPrimTypeTokens->distantLight && (!sun || bright(light) > bright(sun))) {
            sun = light;
        }
    }
    for (HdRetinaLight *light : _param->lights) {
        if (light->visible && light->type == HdPrimTypeTokens->distantLight && light != sun && bright(light) > 0.0f) {
            TF_WARN("hdRetina: only the brightest distant light is drawn; %s is ignored", light->GetId().GetText());
        }
    }
    // A dome with a picture: the engine wants it as it sees the sky, so every pixel of the engine's panorama
    // looks up the dome's own latitude and longitude. Flat domes add their colour to it.
    const HdRetinaLight *pictured = nullptr;
    for (HdRetinaLight *light : _param->lights) {
        if (light->visible && light->type == HdPrimTypeTokens->domeLight && !light->texture.empty()) {
            if (pictured) {
                TF_WARN("hdRetina: only one dome light picture is drawn; %s is ignored", light->GetId().GetText());
            } else {
                pictured = light;
            }
        }
    }
    if (pictured) {
        const Light source = LoadLight(pictured->texture);
        if (source.rgb.empty()) {
            TF_WARN("hdRetina: cannot read the dome light picture %s; the dome is drawn in one colour", pictured->texture.c_str());
        } else {
            const int w = std::clamp(source.width, 64, 2048), h = w / 2;
            const GfMatrix4d toDome = (pictured->transform * _toEngine).GetInverse();
            std::vector<uint32_t> sky(size_t(w) * h);
            const std::string pole = _delegate->GetRenderSetting<std::string>(HdRetinaRenderSettingsTokens->domePole, "Y");
            const bool poleZ = pole == "Z" || pole == "z";
            // With the poles on Z (Blender, Omniverse and hdCycles) the picture also starts a quarter turn on:
            // found by matching hdCycles on a rotated dome.
            const double turn = poleZ ? 0.25 : 0.0;
            // Flat domes were summed with the pictured one's own colour: take that one back out.
            const GfVec3f flat = dome - pictured->light;
            for (int y = 0; y < h; ++y) {
                const double polar = (y + 0.5) / h * M_PI;
                for (int x = 0; x < w; ++x) {
                    const double around = ((x + 0.5) / w - 0.5) * 2.0 * M_PI;
                    const GfVec3d engine(std::sin(polar) * std::sin(around), std::cos(polar), -std::sin(polar) * std::cos(around));
                    GfVec3d d = toDome.TransformDir(engine).GetNormalized();
                    if (poleZ) {
                        d = GfVec3d(d[0], d[2], -d[1]);
                    }
                    // UsdLux: latitude from +Y; longitude 0.5 towards +Z and 0.25 towards +X.
                    double u = (std::atan2(d[2], d[0]) + 0.5 * M_PI) / (2.0 * M_PI) + turn;
                    u -= std::floor(u);
                    const double v = std::acos(std::clamp(d[1], -1.0, 1.0)) / M_PI;
                    // Two by two average of the nearest texels: enough for a picture about the size of its source.
                    const double fx = u * source.width - 0.5, fy = v * source.height - 0.5;
                    const int x0 = int(std::floor(fx)), y0 = int(std::floor(fy));
                    const double ax = fx - x0, ay = fy - y0;
                    GfVec3f c(0.0f);
                    for (int k = 0; k < 4; ++k) {
                        const int sx = ((x0 + (k & 1)) % source.width + source.width) % source.width;
                        const int sy = std::clamp(y0 + (k >> 1), 0, source.height - 1);
                        const float weight = float(((k & 1) ? ax : 1.0 - ax) * ((k >> 1) ? ay : 1.0 - ay));
                        const float *texel = &source.rgb[(size_t(sy) * source.width + sx) * 3];
                        c += GfVec3f(texel[0], texel[1], texel[2]) * weight;
                    }
                    c = GfCompMult(c, pictured->light) + flat;
                    sky[size_t(y) * w + x] = Rgb9e5(c[0], c[1], c[2]);
                }
            }
            if (!_Check(retina_set_panorama(_engine, uint32_t(w), uint32_t(h), sky.data(), sky.size()), "retina_set_panorama")) {
                return false;
            }
        }
    }
    if (anyLight) {
        const float sky[3] = {dome[0], dome[1], dome[2]};
        if (!_Check(retina_set_sky(_engine, sky, 3, sky, 3, sky, 3), "retina_set_sky")) {
            return false;
        }
    }
    if (sun) {
        const GfVec3d d = _toEngine.TransformDir(GfVec3d(sun->towards)).GetNormalized();
        const float towards[3] = {float(d[0]), float(d[1]), float(d[2])};
        const float light[3] = {sun->light[0], sun->light[1], sun->light[2]};
        if (!_Check(retina_set_sun(_engine, towards, 3, light, 3, sun->radius), "retina_set_sun")) {
            return false;
        }
    }

    const int samples = std::max(1, _delegate->GetRenderSetting<int>(HdRetinaRenderSettingsTokens->samplesPerPass, 4));
    const int bounces = std::max(0, _delegate->GetRenderSetting<int>(HdRetinaRenderSettingsTokens->bounces, 6));
    _targetPasses = std::max(1, _delegate->GetRenderSetting<int>(HdRetinaRenderSettingsTokens->passes, 16));
    _samples = samples;
    _bounces = bounces;
    if (!_Check(retina_configure(_engine, width, height, 1, uint32_t(samples), uint32_t(bounces), 0), "retina_configure")) {
        return false;
    }
    const std::string tracer = _delegate->GetRenderSetting<std::string>(HdRetinaRenderSettingsTokens->tracer, "auto");
    const uint32_t tracerCode = tracer == "compute" ? 1 : tracer == "rays" ? 2 : tracer == "ser" ? 3 : 0;
    if (tracerCode == 0 && tracer != "auto") {
        TF_WARN("hdRetina: retina:tracer is \"%s\"; expected auto, compute, rays or ser. Using auto.", tracer.c_str());
    }
    if (!_Check(retina_set_tracer(_engine, tracerCode), "retina_set_tracer")) {
        return false;
    }
    const std::string shaders = ShaderFolder();
    lap("lights and sky");
    if (!_Check(retina_open(_engine, reinterpret_cast<const uint8_t *>(shaders.data()), shaders.size()), "retina_open")) {
        return false;
    }
    lap("retina_open (GPU upload)");
    if (timing) {
        char device[300] = {0};
        retina_device(_engine, reinterpret_cast<uint8_t *>(device), sizeof device - 1);
        std::fprintf(stderr, "hdRetina: running on %s\n", device);
    }
    _open = true;
    _width = width;
    _height = height;
    return true;
}

void HdRetinaRenderPass::_WriteFirstHit(HdRetinaRenderBuffer *depth, HdRetinaRenderBuffer *primId,
                                        HdRetinaRenderBuffer *instanceId, HdRetinaRenderBuffer *elementId)
{
    const size_t count = size_t(_width) * _height;
    std::vector<float> metres(count);
    std::vector<uint32_t> objects(count), triangles(count);
    if (!_Check(retina_read_first_hit(_engine, metres.data(), count, objects.data(), count, triangles.data(), count),
                "retina_read_first_hit")) {
        return;
    }
    if (depth) {
        // Hydra wants the depth a rasterizer would have written: 0 at the near plane, 1 at the far one.
        std::vector<float> ndc(count);
        for (size_t i = 0; i < count; ++i) {
            if (metres[i] < 0.0f) {
                ndc[i] = 1.0f;
                continue;
            }
            const double z = -double(metres[i]) / _metres;
            const double w = z * _projection[2][3] + _projection[3][3];
            const double d = w != 0.0 ? (z * _projection[2][2] + _projection[3][2]) / w : 1.0;
            ndc[i] = float(std::clamp((d + 1.0) * 0.5, 0.0, 1.0));
        }
        depth->Write(ndc.data(), _width, _height, 1, 1.0f);
    }
    std::vector<int32_t> ids(count);
    if (primId) {
        for (size_t i = 0; i < count; ++i) {
            ids[i] = objects[i] < _objectPrimIds.size() ? _objectPrimIds[objects[i]] : -1;
        }
        primId->WriteInt(ids.data(), _width, _height);
    }
    if (instanceId) {
        for (size_t i = 0; i < count; ++i) {
            ids[i] = objects[i] < _objectPrimIds.size() ? 0 : -1;
        }
        instanceId->WriteInt(ids.data(), _width, _height);
    }
    if (elementId) {
        for (size_t i = 0; i < count; ++i) {
            ids[i] = -1;
            if (objects[i] < _objectFaces.size()) {
                if (std::vector<int> const *faces = _objectFaces[objects[i]]) {
                    ids[i] = triangles[i] < faces->size() ? (*faces)[triangles[i]] : int32_t(triangles[i]);
                }
            }
        }
        elementId->WriteInt(ids.data(), _width, _height);
    }
}

void HdRetinaRenderPass::_Execute(HdRenderPassStateSharedPtr const &renderPassState, TfTokenVector const &)
{
    EnterThread();
    HdRetinaRenderBuffer *color = nullptr, *normal = nullptr, *depth = nullptr;
    HdRetinaRenderBuffer *primId = nullptr, *instanceId = nullptr, *elementId = nullptr;
    HdRetinaRenderBuffer *any = nullptr;
    for (HdRenderPassAovBinding const &binding : renderPassState->GetAovBindings()) {
        auto *buffer = static_cast<HdRetinaRenderBuffer *>(binding.renderBuffer);
        if (!buffer) {
            continue;
        }
        if (binding.aovName == HdAovTokens->color) {
            color = buffer;
        } else if (binding.aovName == HdAovTokens->normal) {
            normal = buffer;
        } else if (binding.aovName == HdAovTokens->depth) {
            depth = buffer;
        } else if (binding.aovName == HdAovTokens->primId) {
            primId = buffer;
        } else if (binding.aovName == HdAovTokens->instanceId) {
            instanceId = buffer;
        } else if (binding.aovName == HdAovTokens->elementId) {
            elementId = buffer;
        } else {
            continue;
        }
        any = any ? any : buffer;
    }
    if (!any || any->GetWidth() == 0 || any->GetHeight() == 0) {
        _converged = true;
        return;
    }
    HdRetinaRenderBuffer *const bound[] = {color, normal, depth, primId, instanceId, elementId};
    const unsigned int width = any->GetWidth();
    const unsigned int height = any->GetHeight();

    const int sceneVersion = _param->version.load();
    const int settingsVersion = _param->settingsVersion.load();
    bool restart = false;
    if (sceneVersion != _sceneVersion || settingsVersion != _settingsVersion || width != _width || height != _height) {
        // The engine holds a fixed scene, so any change means opening a new one.
        _sceneVersion = sceneVersion;
        _settingsVersion = settingsVersion;
        _width = width;
        _height = height;
        _broken = !_Build(width, height);
        restart = true;
    }
    if (_broken || !_open) {
        _converged = true;
        for (HdRetinaRenderBuffer *b : bound) {
            if (b) {
                b->SetConverged(true);
            }
        }
        return;
    }

    const GfMatrix4d view = renderPassState->GetWorldToViewMatrix();
    const GfMatrix4d projection = renderPassState->GetProjectionMatrix();
    if (restart || view != _view || projection != _projection) {
        _view = view;
        _projection = projection;
        const GfMatrix4d toWorld = view.GetInverse() * _toEngine;
        const GfVec3d eye = toWorld.ExtractTranslation();
        const GfVec3d front = toWorld.TransformDir(GfVec3d(0.0, 0.0, -1.0)).GetNormalized();
        const GfVec3d upDir = toWorld.TransformDir(GfVec3d(0.0, 1.0, 0.0)).GetNormalized();
        // The engine builds its camera from the world's +Y and then rolls it by `giro`.
        const GfVec3d side0 = GfCross(front, GfVec3d(0.0, 1.0, 0.0)).GetNormalized();
        const GfVec3d up0 = GfCross(side0, front);
        const double roll = std::atan2(-GfDot(upDir, side0), GfDot(upDir, up0));
        if (projection[3][3] != 0.0) {
            TF_WARN("hdRetina: orthographic cameras are not supported; drawing in perspective");
        }
        const double fov = projection[1][1] > 0.0 ? 2.0 * std::atan(1.0 / projection[1][1]) * 180.0 / M_PI : 40.0;
        const GfVec3d target = eye + front;
        const float e[3] = {float(eye[0]), float(eye[1]), float(eye[2])};
        const float t[3] = {float(target[0]), float(target[1]), float(target[2])};
        // The near plane cuts, as it does in a rasterizer: cameras are often placed behind a wall with it.
        const double nearPlane = projection[3][3] == 0.0 && projection[2][2] != 1.0 ? projection[3][2] / (projection[2][2] - 1.0) : 0.0;
        const double metres = std::max(0.0, nearPlane) * _toEngine.TransformDir(GfVec3d(1.0, 0.0, 0.0)).GetLength();
        if (!_Check(retina_set_camera(_engine, e, 3, t, 3, float(roll), float(fov), 0.0f, 0.0f), "retina_set_camera") ||
            !_Check(retina_set_near(_engine, float(metres)), "retina_set_near") ||
            // An off-centre frustum: the aperture offsets of a UsdGeomCamera.
            !_Check(retina_set_lens_shift(_engine, projection[0][0] != 0.0 ? float(projection[2][0] / projection[0][0]) : 0.0f,
                                          projection[1][1] != 0.0 ? float(projection[2][1] / projection[1][1]) : 0.0f),
                    "retina_set_lens_shift")) {
            _broken = true;
            return;
        }
        restart = true;
    }
    if (restart) {
        _passes = 0;
        _renders = 0;
        _spent[0] = _spent[1] = _spent[2] = 0.0;
        _converged = false;
        _firstHitRead = false;
        _sum.assign(size_t(width) * height * 3, 0.0);
    }

    if (_passes < _targetPasses) {
        const size_t count = size_t(width) * height * 3;
        _plane.resize(count);
        // Reading the picture back costs more than tracing a pass, so each render traces as many passes as
        // all the renders before it together: 1, 1, 2, 4, 8... The first pictures still come at once, and a
        // long render reads back a handful of times. The engine averages the passes of one render itself.
        const int batch = std::min(std::max(1, _passes), _targetPasses - _passes);
        const auto t0 = std::chrono::steady_clock::now();
        if (!_Check(retina_configure(_engine, width, height, uint32_t(batch), uint32_t(_samples), uint32_t(_bounces), 0),
                    "retina_configure")
            || !_Check(retina_render(_engine, uint32_t(_renders)), "retina_render")) {
            _broken = true;
            return;
        }
        const auto t1 = std::chrono::steady_clock::now();
        if (!_Check(retina_read_plane(_engine, RETINA_PLANE_LIGHT, _plane.data(), count), "retina_read_plane")) {
            _broken = true;
            return;
        }
        const auto t2 = std::chrono::steady_clock::now();
        for (size_t i = 0; i < count; ++i) {
            _sum[i] += double(_plane[i]) * batch;
        }
        _passes += batch;
        ++_renders;
        if (color) {
            _average.resize(count);
            const double scale = 1.0 / _passes;
            for (size_t i = 0; i < count; ++i) {
                _average[i] = float(_sum[i] * scale);
            }
            color->Write(_average.data(), width, height, 3, 1.0f);
        }
        const auto t3 = std::chrono::steady_clock::now();
        _spent[0] += std::chrono::duration<double>(t1 - t0).count();
        _spent[1] += std::chrono::duration<double>(t2 - t1).count();
        _spent[2] += std::chrono::duration<double>(t3 - t2).count();
        if (_passes >= _targetPasses && !TfGetenv("HDRETINA_TIMING").empty()) {
            std::fprintf(stderr, "hdRetina passes: %d in %d renders, tracing %.2f s, reading back %.2f s, averaging %.2f s\n",
                         _passes, _renders, _spent[0], _spent[1], _spent[2]);
        }
        if (normal && _renders == 1) {
            _normal.resize(count);
            if (_Check(retina_read_plane(_engine, RETINA_PLANE_NORMAL, _normal.data(), count), "retina_read_plane")) {
                normal->Write(_normal.data(), width, height, 3, 1.0f);
            }
        }
    }
    if (!_firstHitRead && _passes > 0 && (depth || primId || instanceId || elementId)) {
        _WriteFirstHit(depth, primId, instanceId, elementId);
        _firstHitRead = true;
    }
    _converged = _passes >= _targetPasses;
    for (HdRetinaRenderBuffer *b : bound) {
        if (b) {
            b->SetConverged(_converged);
        }
    }
}

PXR_NAMESPACE_CLOSE_SCOPE
