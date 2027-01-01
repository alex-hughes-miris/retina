#include "renderPass.h"

#include "light.h"
#include "material.h"
#include "materialx.h"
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
#include "pxr/base/tf/stringUtils.h"
#include "pxr/base/work/loops.h"
#include "pxr/imaging/hd/renderPassState.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/hio/image.h"
#include "pxr/usd/ar/asset.h"
#include "pxr/usd/ar/resolver.h"
#include "pxr/usd/ar/resolvedPath.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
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
    GfVec3f baseGain{1.0f}, emissionGain{1.0f};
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
    // The engine multiplies the decoded sRGB picture by these linear values.
    const GfVec3f base = images.base ? images.baseGain : s.diffuseColor;
    const GfVec3f emission = images.emission ? images.emissionGain : s.emissiveColor;
    const bool roughMap = images.metalRoughness != 0 && s.roughnessTexture.Wired();
    const bool metalMap = images.metalRoughness != 0 && (s.metallicTexture.Wired() || images.shine);
    const float opacity = images.alpha ? 1.0f : s.opacity;
    const bool seeThrough = images.alpha || opacity < 1.0f;
    for (int c = 0; c < 3; ++c) {
        m[RETINA_MATERIAL_BASE_COLOR + c] = base[c];
        m[RETINA_MATERIAL_EMISSION + c] = emission[c];
    }
    m[RETINA_MATERIAL_ROUGHNESS] = roughMap ? 1.0f : s.roughness;
    m[RETINA_MATERIAL_METALLIC] = metalMap ? 1.0f : s.metallic;
    m[RETINA_MATERIAL_IOR] = s.ior;
    m[RETINA_MATERIAL_OPACITY] = opacity;
    m[RETINA_MATERIAL_ALPHA_MODE] = seeThrough ? (s.opacityThreshold > 0.0f ? float(RETINA_ALPHA_CUTOUT) : float(RETINA_ALPHA_BLEND)) : float(RETINA_ALPHA_OPAQUE);
    m[RETINA_MATERIAL_ALPHA_CUTOFF] = s.opacityThreshold > 0.0f ? s.opacityThreshold : 0.5f;
    m[RETINA_MATERIAL_COAT] = s.clearcoat;
    m[RETINA_MATERIAL_COAT_ROUGHNESS] = s.clearcoatRoughness;
    m[RETINA_MATERIAL_SHEEN_ROUGHNESS] = 0.5f;
    m[RETINA_MATERIAL_BASE_MAP] = float(images.base);
    m[RETINA_MATERIAL_EMISSION_MAP] = float(images.emission);
    m[RETINA_MATERIAL_METAL_ROUGHNESS_MAP] = float(images.metalRoughness);
    m[RETINA_MATERIAL_NORMAL_MAP] = float(images.normal);
}

/// Pixels in file order, first row on top. Keep wide samples until after scale and bias:
/// packing an EXR spanning -1 to 500 into a byte early turns black into a light source.
struct Loaded {
    int width = 0, height = 0, channels = 0;
    bool srgb = false;
    std::vector<uint8_t> rgba;
    std::vector<float> fp;
    GfVec4f low{0.0f}, peak{1.0f};

    bool Empty() const { return rgba.empty() && fp.empty(); }
    float Sample(size_t pixel, int c) const
    {
        if (c == 3 && (channels == 1 || channels == 3)) {
            return 1.0f;
        }
        // One and two channels are grey and grey with alpha.
        const int from = channels >= 3 ? c : (c == 3 ? 1 : 0);
        return fp[pixel * channels + from];
    }

    /// The texel of a picture of another size that covers the same place.
    size_t At(int x, int y, int ofWidth, int ofHeight) const
    {
        const int sx = int(((2LL * x + 1) * width) / (2LL * ofWidth));
        const int sy = int(((2LL * y + 1) * height) / (2LL * ofHeight));
        return size_t(sy) * width + sx;
    }

    // Base and opacity must share a map. An output texel can straddle two mask
    // texels on either axis. Weight their opacity by the area covered.
    template <class Channel>
    uint8_t Opacity(int x, int y, int w, int h, const Channel &table) const
    {
        if (width == w && height == h) {
            return table[size_t(y) * width + x];
        }
        const int sx = x * width / w, sy = y * height / h;
        const int right = std::max(0, (x + 1) * width - (sx + 1) * w);
        const int bottom = std::max(0, (y + 1) * height - (sy + 1) * h);
        auto row = [&](int r) {
            const size_t i = size_t(r) * width + sx;
            return (width - right) * table[i] + (right ? right * table[i + 1] : 0);
        };
        const int64_t total = int64_t(height - bottom) * row(sy) + (bottom ? int64_t(bottom) * row(sy + 1) : 0);
        return uint8_t((total + width * height / 2) / (width * height));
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

// Explicit sRGB floats may exceed one. Clamp only when writing a byte.
float ToSrgb(float v)
{
    return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

/// A halving step covers two samples per axis, or three for an odd size.
/// For example 5 -> 2 uses weights (2,2,1)/5 and (1,2,2)/5.
struct Footprint {
    int weight[3], count, total;
    Footprint(int size, int i)
    {
        if (size == 1) {
            weight[0] = total = count = 1;
        } else if (size % 2 == 0) {
            weight[0] = weight[1] = 1;
            total = count = 2;
        } else {
            weight[0] = size / 2 - i;
            weight[1] = size / 2;
            weight[2] = i + 1;
            count = 3;
            total = size;
        }
    }
};

/// Read the first level straight from Hio. Each later level overwrites only samples already read.
template <class T, class Read, class Decode, class Encode>
std::vector<T> Shrink(int &width, int &height, int channels, int limit, Read read, Decode decode, Encode encode)
{
    std::vector<T> pixels;
    while (std::max(width, height) > limit) {
        const int w = std::max(1, width / 2), h = std::max(1, height / 2);
        const bool first = pixels.empty();
        if (first) {
            pixels.resize(size_t(w) * h * channels);
        }
        auto at = [&](size_t i) { return first ? read(i) : pixels[i]; };
        size_t to = 0;
        for (int y = 0; y < h; ++y) {
            const Footprint rows(height, y);
            for (int x = 0; x < w; ++x) {
                const Footprint cols(width, x);
                const size_t from = (size_t(2 * y) * width + 2 * x) * channels;
                for (int c = 0; c < channels; ++c) {
                    double sum = 0.0;
                    for (int j = 0; j < rows.count; ++j) {
                        for (int k = 0; k < cols.count; ++k) {
                            const size_t i = from + (size_t(j) * width + k) * channels + c;
                            sum += double(decode(c, at(i))) * rows.weight[j] * cols.weight[k];
                        }
                    }
                    pixels[to++] = encode(c, sum / (double(rows.total) * cols.total));
                }
            }
        }
        width = w;
        height = h;
    }
    return pixels;
}

// Some Hio readers deliver even a 16-bit PNG as bytes. UsdUVTexture's auto rule
// needs the source bit depth. Read the PNG signature and IHDR through the same asset resolver.
bool Is16BitPng(std::string const &path)
{
    auto &resolver = ArGetResolver();
    if (TfStringToLower(resolver.GetExtension(path)) != "png") {
        return false;
    }
    const auto asset = resolver.OpenAsset(ArResolvedPath(path));
    uint8_t header[25];
    return asset && asset->Read(header, sizeof(header), 0) == sizeof(header)
           && std::memcmp(header, "\x89PNG\r\n\x1a\n", 8) == 0
           && std::memcmp(header + 12, "IHDR", 4) == 0 && header[24] == 16;
}

/// Filter in linear light. Both raw and sRGB copies can share the input buffer.
Loaded MakeImage(std::vector<uint8_t> &file, HioImage::StorageSpec const &spec, int limit,
                 bool autoSrgb, bool filterSrgb)
{
    Loaded out;
    out.width = spec.width;
    out.height = spec.height;
    out.srgb = autoSrgb;
    const int channels = out.channels = int(HioGetComponentCount(spec.format));
    const HioType type = HioGetHioType(spec.format);
    const size_t bytes = HioGetDataSizeOfType(type);
    // At full size every colour space shares the original bytes.
    if (type == HioTypeUnsignedByte && channels == 4 && std::max(out.width, out.height) <= limit) {
        out.rgba.swap(file);
        return out;
    }
    const int colours = filterSrgb ? (channels < 3 ? 1 : 3) : 0;
    if (type != HioTypeUnsignedByte) {
        auto readFloat = [&](size_t i) {
            const uint8_t *at = &file[i * bytes];
            float v;
            if (type == HioTypeUnsignedShort) {
                uint16_t n;
                std::memcpy(&n, at, 2);
                return float(n) / 65535.0f;
            }
            if (type == HioTypeHalfFloat) {
                GfHalf half;
                std::memcpy(static_cast<void *>(&half), at, 2);
                v = float(half);
            } else {
                std::memcpy(&v, at, 4);
            }
            return std::isfinite(v) ? v : 0.0f;
        };
        out.fp = Shrink<float>(out.width, out.height, channels, limit, readFloat,
            [colours](int c, float v) { return c < colours ? ToLinear(v) : v; },
            [colours](int c, double v) { return c < colours ? ToSrgb(float(v)) : float(v); });
        const size_t count = size_t(out.width) * out.height;
        if (out.fp.empty()) {
            out.fp.resize(count * channels);
            for (size_t i = 0; i < out.fp.size(); ++i) {
                out.fp[i] = readFloat(i);
            }
        } else if (out.fp.size() > count * channels) {
            out.fp.resize(count * channels);
            out.fp.shrink_to_fit();
        }
        for (int c = 0; c < 4; ++c) {
            out.low[c] = out.peak[c] = out.Sample(0, c);
        }
        for (size_t i = 1; i < count; ++i) {
            for (int c = 0; c < 4; ++c) {
                const float v = out.Sample(i, c);
                out.low[c] = std::min(out.low[c], v);
                out.peak[c] = std::max(out.peak[c], v);
            }
        }
        return out;
    }
    static const auto linear = [] {
        std::array<float, 256> table;
        for (size_t i = 0; i < table.size(); ++i) {
            table[i] = ToLinear(float(i) / 255.0f);
        }
        return table;
    }();
    auto bytes8 = Shrink<uint8_t>(out.width, out.height, channels, limit, [&](size_t i) { return file[i]; },
        [colours](int c, uint8_t v) { return c < colours ? linear[v] : float(v); },
        [colours](int c, double v) { return c < colours ? ToByte(ToSrgb(float(v))) : uint8_t(v + 0.5); });
    const size_t count = size_t(out.width) * out.height;
    if (channels == 4 && bytes8.size() == count * 4) {
        out.rgba.swap(bytes8);
        return out;
    }
    auto const &pixels = bytes8.empty() ? file : bytes8;
    auto value = [&](size_t i, int c) { return pixels[i * channels + c]; };
    out.rgba.resize(count * 4);
    for (size_t i = 0; i < count; ++i) {
        uint8_t *to = &out.rgba[i * 4];
        // One and two channels are grey and grey with alpha.
        to[0] = value(i, 0);
        to[1] = channels >= 3 ? value(i, 1) : to[0];
        to[2] = channels >= 3 ? value(i, 2) : to[0];
        to[3] = channels == 4 ? value(i, 3) : (channels == 2 ? value(i, 1) : 255);
    }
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

/// UsdUVTexture never decodes alpha. Auto selects sRGB only for 8-bit RGB(A).
bool DecodeSrgb(HdRetinaTexture const &t, Loaded const &file, int c)
{
    return c < 3 && !t.raw && (t.srgb || file.srgb);
}

/// Read each path once. Only a reduced image used in both spaces needs two sets of pixels.
struct ImageFile {
    bool raw = false, srgb = false, automatic = false;
    Loaded image, colour;

    void Request(HdRetinaTexture const &t, bool normal)
    {
        if (!normal && t.channel == 3) {
            return; // Either reduction can supply alpha.
        }
        if (normal || t.raw) {
            raw = true;
        } else if (t.srgb) {
            srgb = true;
        } else {
            automatic = true;
        }
    }

    void Read(std::string const &path, int limit)
    {
        HioImageSharedPtr reader = HioImage::OpenForReading(path);
        if (!reader) {
            return;
        }
        // The reader hands pixels over only in the file's own format.
        HioImage::StorageSpec spec;
        spec.width = reader->GetWidth();
        spec.height = reader->GetHeight();
        spec.depth = 1;
        spec.format = reader->GetFormat();
        spec.flipped = false;
        const int channels = int(HioGetComponentCount(spec.format));
        const HioType type = HioGetHioType(spec.format);
        if (spec.width <= 0 || spec.height <= 0 || channels < 1 || channels > 4
            || (type != HioTypeUnsignedByte && type != HioTypeUnsignedShort && type != HioTypeHalfFloat && type != HioTypeFloat)) {
            return;
        }
        std::vector<uint8_t> file(size_t(spec.width) * spec.height * channels * HioGetDataSizeOfType(type));
        spec.data = file.data();
        if (!reader->Read(spec)) {
            return;
        }
        const bool autoSrgb = type == HioTypeUnsignedByte && channels >= 3 && !Is16BitPng(path);
        const bool needRaw = raw || (automatic && !autoSrgb);
        const bool needSrgb = srgb || (automatic && autoSrgb);
        image = MakeImage(file, spec, limit, autoSrgb, needSrgb && !needRaw);
        if (needRaw && needSrgb && std::max(spec.width, spec.height) > limit) {
            colour = MakeImage(file, spec, limit, autoSrgb, true);
        }
    }
};

/// Image files read once per build, and the pictures made from them for the engine.
struct ImageShelf {
    int limit = 4096;
    std::map<std::string, ImageFile> files;
    struct Picture {
        uint32_t id;
        GfVec3f gain;
        bool alpha;
    };
    std::map<std::string, Picture> made;

    Loaded const &File(HdRetinaTexture const &t, bool normal = false) const
    {
        ImageFile const &file = files.at(t.file);
        return !normal && !file.colour.Empty() && DecodeSrgb(t, file.image, t.channel) ? file.colour : file.image;
    }

    Loaded const *Texture(HdRetinaTexture const &t) const
    {
        if (!t.Wired()) {
            return nullptr;
        }
        Loaded const &file = File(t);
        return file.Empty() ? nullptr : &file;
    }
};

/// Decode colour before applying the UsdUVTexture scale and bias. Alpha is always linear.
float TextureValue(HdRetinaTexture const &t, Loaded const &file, int c, float stored)
{
    const float linear = DecodeSrgb(t, file, c) ? ToLinear(stored) : stored;
    return linear * t.scale[c] + t.bias[c];
}

/// Byte images need just a lookup table. For higher precision, transform each
/// sample once, before resampling the channel into a shared engine texture.
template <class T>
struct Channel {
    const Loaded *file = nullptr;
    int channel = 0;
    std::array<T, 256> table{};
    std::vector<T> values;

    T operator[](size_t i) const
    {
        return values.empty() ? table[file->rgba[i * 4 + channel]] : values[i];
    }
};

template <class T, class Transform>
Channel<T> Values(HdRetinaTexture const &t, Loaded const &file, Transform transform)
{
    Channel<T> out;
    out.file = &file;
    const int c = out.channel = std::max(0, t.channel);
    if (file.fp.empty()) {
        for (size_t i = 0; i < out.table.size(); ++i) {
            out.table[i] = transform(TextureValue(t, file, c, float(i) / 255.0f));
        }
    } else {
        out.values.resize(size_t(file.width) * file.height);
        for (size_t i = 0; i < out.values.size(); ++i) {
            out.values[i] = transform(TextureValue(t, file, c, file.Sample(i, c)));
        }
    }
    return out;
}

Channel<uint8_t> NumberTable(HdRetinaTexture const &t, Loaded const &file)
{
    return Values<uint8_t>(t, file, ToByte);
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

/// How much of a mirror each texel of an ior texture makes the surface, 0 to 1, beyond what `base` (the
/// material's constant ior) already reflects. The engine has one ior for a material, so a textured one is
/// folded into the metal and base colour pictures. An ior below 1 reflects all light past its critical
/// angle: 1 - ior^2 of what falls on the surface, which is how exporters that write a specular map into
/// ior get their white trims.
Channel<float> ShineTable(HdRetinaTexture const &t, Loaded const &file, float base)
{
    auto facing = [](float ior) {
        const float r = (ior - 1.0f) / (ior + 1.0f);
        return r * r;
    };
    const float floor = facing(std::max(base, 1.0f));
    return Values<float>(t, file, [=](float value) {
        const float ior = std::max(0.0f, value);
        const float mirror = ior >= 1.0f ? facing(ior) : 1.0f - ior * ior * (1.0f - facing(ior));
        return std::clamp((mirror - floor) / (1.0f - floor), 0.0f, 1.0f);
    });
}

/// The engine reads sRGB bytes and multiplies them by a linear colour.
std::vector<uint8_t> ColourPicture(HdRetinaTexture const &t, Loaded const &file, int w, int h,
                                   bool emission, GfVec3f *gain)
{
    const bool plain = DecodeSrgb(t, file, 0) && file.fp.empty() && t.channel < 0 &&
                       t.scale[0] >= 0.0f && t.scale[1] >= 0.0f && t.scale[2] >= 0.0f &&
                       t.bias[0] == 0.0f && t.bias[1] == 0.0f && t.bias[2] == 0.0f;
    const bool sameSize = w == file.width && h == file.height;
    *gain = plain ? GfVec3f(t.scale[0], t.scale[1], t.scale[2]) : GfVec3f(1.0f);
    if (plain && sameSize) {
        return file.rgba;
    }
    std::vector<uint8_t> out(size_t(w) * h * 4);
    std::array<std::array<uint8_t, 256>, 3> table;
    int from[3];
    for (int c = 0; c < 3; ++c) {
        const int src = t.channel < 0 ? c : t.channel;
        from[c] = src;
        if (emission && !plain) {
            // Either endpoint can be the brightest when the scale is negative.
            (*gain)[c] = std::max({1.0f, TextureValue(t, file, src, file.low[src]),
                                   TextureValue(t, file, src, file.peak[src])});
        }
        if (file.fp.empty()) {
            for (int v = 0; v < 256; ++v) {
                table[c][v] = plain ? uint8_t(v)
                    : ToByte(ToSrgb(TextureValue(t, file, src, float(v) / 255.0f) / (*gain)[c]));
            }
        }
    }
    EachRow(h, [&](int y) {
        uint8_t *to = &out[size_t(y) * w * 4];
        for (int x = 0; x < w; ++x, to += 4) {
            const size_t i = sameSize ? size_t(y) * w + x : file.At(x, y, w, h);
            for (int c = 0; c < 3; ++c) {
                const int src = from[c];
                to[c] = file.fp.empty() ? table[c][file.rgba[i * 4 + src]]
                    : ToByte(ToSrgb(TextureValue(t, file, src, file.Sample(i, src)) / (*gain)[c]));
            }
            to[3] = 255; // Opacity is supplied separately.
        }
    });
    return out;
}

// VkTransformMatrixKHR needs three independent axes. Test the actual floats sent
// to Retina, relative to their lengths so even a very small model can be drawn.
int InstanceTransform(const GfMatrix4d &matrix, float (&t)[12], const char *name)
{
    for (int row = 0; row < 4; ++row) {
        for (int c = 0; c < 3; ++c) {
            t[row * 3 + c] = float(matrix[row][c]);
        }
    }
    const GfVec3d x(t[0], t[1], t[2]), y(t[3], t[4], t[5]), z(t[6], t[7], t[8]);
    const double determinant = GfDot(GfCross(x, y), z);
    const double scale = x.GetLength() * y.GetLength() * z.GetLength();
    if (!std::isfinite(determinant) || std::abs(determinant) <= std::numeric_limits<float>::epsilon() * scale) {
        TF_WARN("hdRetina: skipping %s with a singular transform", name);
        return 0;
    }
    return determinant < 0.0 ? -1 : 1;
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
        // Gives the GPU memory back.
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
    if (retina_api_version() != RETINA_API_VERSION) {
        TF_RUNTIME_ERROR("hdRetina: built for version %u of the Retina library and found version %u; build both from the same sources",
                         unsigned(RETINA_API_VERSION), unsigned(retina_api_version()));
        return false;
    }
    if (!_Check(retina_new(&_engine), "retina_new")) {
        return false;
    }

    const std::string up = _delegate->GetRenderSetting<std::string>(HdRetinaRenderSettingsTokens->upAxis, "Y");
    // usdview exposes float controls. Hosts passing the stage metadata directly use a double.
    const VtValue units = _delegate->GetRenderSetting(HdRetinaRenderSettingsTokens->metersPerUnit);
    const double metres = units.IsHolding<double>() ? units.UncheckedGet<double>() : units.GetWithDefault(1.0f);
    _toEngine = GfMatrix4d(1.0);
    if (up == "Z" || up == "z") {
        _toEngine.SetRotate(GfRotation(GfVec3d(1.0, 0.0, 0.0), -90.0));
    }
    _metres = std::isfinite(metres) && metres > 0.0 ? metres : 1.0;
    _toEngine = _toEngine * GfMatrix4d().SetScale(_metres);
    _objects.clear();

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
    auto give = [&](std::string const &key, int w, int h, std::vector<uint8_t> const &pixels, uint32_t *id,
                    GfVec3f gain = GfVec3f(1.0f), bool alpha = false) {
        if (!_Check(retina_add_image(_engine, uint32_t(w), uint32_t(h), pixels.data(), pixels.size(), id), "retina_add_image")) {
            return false;
        }
        shelf.made.emplace(key, ImageShelf::Picture{*id, gain, alpha});
        return true;
    };
    // MaterialX networks become programs inside the engine's shaders, so those are made before anything else.
    std::map<SdfPath, HdRetinaMtlxDocument> documents;
    for (auto const &entry : _param->materials) {
        if (!entry.second->surface.materialx.empty()) {
            documents[entry.first] = {entry.second->surface.materialx, entry.second->surface.materialxNode, entry.second->surface.stName};
        }
    }
#ifdef HDRETINA_MATERIALX
    const HdRetinaMtlxSet mtlx = HdRetinaBuildMtlxSet(documents, ShaderFolder());
#else
    const HdRetinaMtlxSet mtlx;
#endif
    if (!documents.empty()) {
        lap("MaterialX shaders");
    }
    // Reading and shrinking the files is most of the wait on a textured stage: do them all at once.
    {
        for (auto const &entry : mtlx.programs) {
            for (std::string const &file : entry.second.images) {
                if (!file.empty()) {
                    HdRetinaTexture asStored;
                    asStored.file = file;
                    shelf.files[file].Request(asStored, true);
                }
            }
        }
        for (auto const &entry : _param->materials) {
            HdRetinaSurface const &s = entry.second->surface;
            for (HdRetinaTexture const *t : {&s.diffuseTexture, &s.emissiveTexture, &s.roughnessTexture, &s.metallicTexture,
                                             &s.opacityTexture, &s.normalTexture, &s.iorTexture}) {
                if (t->Wired()) {
                    shelf.files[t->file].Request(*t, t == &s.normalTexture);
                }
            }
        }
        std::vector<decltype(shelf.files)::value_type *> wanted;
        for (auto &file : shelf.files) {
            wanted.push_back(&file);
        }
        WorkParallelForN(wanted.size(), [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                auto &file = *wanted[i];
                file.second.Read(file.first, shelf.limit);
            }
        }, 1);
        for (auto const &file : shelf.files) {
            if (file.second.image.Empty()) {
                TF_WARN("hdRetina: cannot read the image %s", file.first.c_str());
            }
        }
    }
    lap("reading image files");
    std::map<SdfPath, uint32_t> materials;
    for (auto const &entry : _param->materials) {
        HdRetinaSurface const &s = entry.second->surface;
        SurfaceImages images;

        Loaded const *colour = shelf.Texture(s.diffuseTexture);
        Loaded const *alpha = shelf.Texture(s.opacityTexture);
        Loaded const *metal = shelf.Texture(s.metallicTexture);
        // A fully metallic surface already reflects its own colour.
        Loaded const *shine = (metal || s.metallic != 1.0f) ? shelf.Texture(s.iorTexture) : nullptr;
        // Base colour, opacity and the white part of a textured ior share one picture.
        if (colour || alpha || shine) {
            std::string key = "base|" + s.diffuseTexture.Key() + "|" + s.opacityTexture.Key();
            if (shine) {
                key += TfStringPrintf("|ior|%s|%s|%.9g,%.9g", s.iorTexture.Key().c_str(), s.metallicTexture.Key().c_str(), s.metallic, s.ior);
                if (!colour) {
                    key += TfStringPrintf("|rgb|%.9g,%.9g,%.9g", s.diffuseColor[0], s.diffuseColor[1], s.diffuseColor[2]);
                }
            }
            auto known = shelf.made.find(key);
            if (known != shelf.made.end()) {
                images.base = known->second.id;
                images.baseGain = known->second.gain;
                images.alpha = known->second.alpha;
            } else {
                int w = 1, h = 1;
                for (Loaded const *file : {colour, alpha, shine, shine ? metal : nullptr}) {
                    if (file) {
                        w = std::max(w, file->width);
                        h = std::max(h, file->height);
                    }
                }
                std::vector<uint8_t> pixels;
                if (colour) {
                    pixels = ColourPicture(s.diffuseTexture, *colour, w, h, false, &images.baseGain);
                } else {
                    pixels.assign(size_t(w) * h * 4, 255);
                }
                if (shine) {
                    // Apply the tint before whitening so the mirror stays white.
                    const GfVec3f tint = colour ? images.baseGain : s.diffuseColor;
                    const bool tinted = tint != GfVec3f(1.0f);
                    const auto mirror = ShineTable(s.iorTexture, *shine, s.ior);
                    const auto metallic = metal ? NumberTable(s.metallicTexture, *metal) : Channel<uint8_t>();
                    EachRow(h, [&](int y) {
                        for (int x = 0; x < w; ++x) {
                            const float m = metal ? float(metallic[metal->At(x, y, w, h)]) / 255.0f : s.metallic;
                            const float white = mirror[shine->At(x, y, w, h)] * (1.0f - m);
                            if (white > 0.0f || tinted) {
                                uint8_t *to = &pixels[(size_t(y) * w + x) * 4];
                                for (int c = 0; c < 3; ++c) {
                                    const float light = tint[c] * ToLinear(float(to[c]) / 255.0f);
                                    to[c] = ToByte(ToSrgb(light + (1.0f - light) * white));
                                }
                            }
                        }
                    });
                    images.baseGain = GfVec3f(1.0f);
                }
                std::atomic<bool> seeThrough(false);
                const auto opacity = alpha ? NumberTable(s.opacityTexture, *alpha) : Channel<uint8_t>();
                EachRow(h, [&](int y) {
                    bool any = false;
                    for (int x = 0; x < w; ++x) {
                        uint8_t &a = pixels[(size_t(y) * w + x) * 4 + 3];
                        a = alpha ? alpha->Opacity(x, y, w, h, opacity) : 255;
                        any = any || a < 255;
                    }
                    if (any) {
                        seeThrough = true;
                    }
                });
                // Exporters often wire the alpha of a picture that has none: that surface stays opaque.
                images.alpha = seeThrough;
                if (!give(key, w, h, pixels, &images.base, images.baseGain, images.alpha)) {
                    return false;
                }
            }
            if (!colour && !shine) {
                // A white opacity mask can be shared by materials of different colours.
                images.baseGain = s.diffuseColor;
            }
        }
        if (s.emissiveTexture.Wired()) {
            const std::string key = "emission|" + s.emissiveTexture.Key();
            Loaded const &file = shelf.File(s.emissiveTexture);
            if (!file.Empty()) {
                auto known = shelf.made.find(key);
                if (known != shelf.made.end()) {
                    images.emission = known->second.id;
                    images.emissionGain = known->second.gain;
                } else {
                    const auto pixels = ColourPicture(s.emissiveTexture, file, file.width, file.height, true, &images.emissionGain);
                    if (!give(key, file.width, file.height, pixels, &images.emission, images.emissionGain)) {
                        return false;
                    }
                }
            }
        }
        // Roughness in green and metal in blue, as the engine reads them; an input without a texture stays 1 there.
        if (s.roughnessTexture.Wired() || s.metallicTexture.Wired() || s.iorTexture.Wired()) {
            const std::string key = "mr|" + s.roughnessTexture.Key() + "|" + s.metallicTexture.Key() +
                (shine ? TfStringPrintf("|ior|%s|%.9g,%.9g", s.iorTexture.Key().c_str(), s.metallic, s.ior) : std::string());
            Loaded const *rough = shelf.Texture(s.roughnessTexture);
            auto known = shelf.made.find(key);
            images.shine = shine != nullptr;
            if (known != shelf.made.end()) {
                images.metalRoughness = known->second.id;
            } else if (rough || metal || shine) {
                const int w = std::max({rough ? rough->width : 0, metal ? metal->width : 0, shine ? shine->width : 0});
                const int h = std::max({rough ? rough->height : 0, metal ? metal->height : 0, shine ? shine->height : 0});
                const auto mirror = shine ? ShineTable(s.iorTexture, *shine, s.ior) : Channel<float>();
                std::vector<uint8_t> pixels(size_t(w) * h * 4, 255);
                const auto roughness = rough ? NumberTable(s.roughnessTexture, *rough) : Channel<uint8_t>();
                const auto metallic = metal ? NumberTable(s.metallicTexture, *metal) : Channel<uint8_t>();
                EachRow(h, [&](int y) {
                    for (int x = 0; x < w; ++x) {
                        uint8_t *to = &pixels[(size_t(y) * w + x) * 4];
                        if (rough) {
                            to[1] = roughness[rough->At(x, y, w, h)];
                        }
                        if (metal) {
                            to[2] = metallic[metal->At(x, y, w, h)];
                        }
                        if (shine) {
                            // The picture then holds all of the metal: the constant too, when no texture drives it.
                            const float m = metal ? float(to[2]) / 255.0f : s.metallic;
                            to[2] = ToByte(1.0f - (1.0f - m) * (1.0f - mirror[shine->At(x, y, w, h)]));
                        }
                    }
                });
                if (!give(key, w, h, pixels, &images.metalRoughness)) {
                    return false;
                }
            }
        }
        if (s.normalTexture.Wired()) {
            Loaded const &file = shelf.File(s.normalTexture, true);
            const std::string key = "normal|" + s.normalTexture.file;
            auto known = shelf.made.find(key);
            if (known != shelf.made.end()) {
                images.normal = known->second.id;
            } else if (!file.Empty()) {
                // A normal map is raw, even if the file contains HDR values.
                std::vector<uint8_t> raw;
                if (!file.fp.empty()) {
                    raw.resize(size_t(file.width) * file.height * 4, 255);
                    for (size_t i = 0; i < raw.size() / 4; ++i) {
                        for (int c = 0; c < 3; ++c) {
                            raw[i * 4 + c] = ToByte(file.Sample(i, c));
                        }
                    }
                }
                if (!give(key, file.width, file.height, raw.empty() ? file.rgba : raw, &images.normal)) {
                    return false;
                }
            }
        }
        // A file that could not be read leaves its input at the constant value.
        HdRetinaSurface used = s;
        if (images.metalRoughness != 0) {
            if (s.roughnessTexture.Wired() && shelf.File(s.roughnessTexture).Empty()) {
                used.roughnessTexture = HdRetinaTexture();
            }
            if (s.metallicTexture.Wired() && shelf.File(s.metallicTexture).Empty()) {
                used.metallicTexture = HdRetinaTexture();
            }
        }
        if (s.diffuseTexture.Wired() && shelf.File(s.diffuseTexture).Empty()) {
            used.diffuseTexture = HdRetinaTexture();
        }
        float m[RETINA_MATERIAL_FLOATS];
        SurfaceToFloats(used, images, m);
        auto program = mtlx.programs.find(entry.first);
        if (program != mtlx.programs.end()) {
            m[RETINA_MATERIAL_PROGRAM] = float(program->second.program);
            // The program decides how opaque each point is; the engine only has to ask it.
            m[RETINA_MATERIAL_OPACITY] = 1.0f;
            m[RETINA_MATERIAL_ALPHA_MODE] = float(program->second.opacity ? RETINA_ALPHA_BLEND : RETINA_ALPHA_OPAQUE);
            if (program->second.coat) {
                // The program says how much coat each hit has. This only makes the engine keep its coat layer to sample with.
                m[RETINA_MATERIAL_COAT] = 1.0f;
            }
            if (program->second.subsurface) {
                // The same for light that goes into the surface: how much, what colour and how far is the program's to say.
                m[RETINA_MATERIAL_SUBSURFACE] = 1.0f;
            }
        }
        uint32_t id = 0;
        if (!_Check(retina_add_material(_engine, m, RETINA_MATERIAL_FLOATS, &id), "retina_add_material")) {
            return false;
        }
        if (program != mtlx.programs.end()) {
            // The program reads its images as they are stored and does its own colour transform. One that cannot be
            // read stays 0, and the program draws that node's default.
            std::vector<uint32_t> pictures;
            for (std::string const &path : program->second.images) {
                uint32_t picture = 0;
                auto file = path.empty() ? shelf.files.end() : shelf.files.find(path);
                const std::string key = "program|" + path;
                auto known = shelf.made.find(key);
                if (known != shelf.made.end()) {
                    picture = known->second.id;
                } else if (file != shelf.files.end() && !file->second.image.Empty()) {
                    Loaded const &image = file->second.image;
                    std::vector<uint8_t> raw;
                    if (!image.fp.empty()) {
                        raw.resize(size_t(image.width) * image.height * 4, 255);
                        for (size_t i = 0; i < raw.size() / 4; ++i) {
                            for (int c = 0; c < 4; ++c) {
                                raw[i * 4 + c] = ToByte(image.Sample(i, c));
                            }
                        }
                    }
                    if (!give(key, image.width, image.height, raw.empty() ? image.rgba : raw, &picture)) {
                        return false;
                    }
                }
                pictures.push_back(picture);
            }
            if (!_Check(retina_set_material_inputs(_engine, id, program->second.values.data(), program->second.values.size(),
                                                   pictures.data(), pictures.size()), "retina_set_material_inputs")) {
                return false;
            }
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

    const HdRprimCollection &collection = GetRprimCollection();
    size_t objects = 0;
    for (HdRetinaMesh *mesh : _param->meshes) {
        if (!mesh->visible || mesh->indices.empty()) {
            continue;
        }
        // The delegate holds meshes from all render passes, including ones synced for other tags.
        auto under = [&](SdfPathVector const &paths) {
            return std::any_of(paths.begin(), paths.end(), [&](SdfPath const &path) { return mesh->GetId().HasPrefix(path); });
        };
        if (!under(collection.GetRootPaths()) || under(collection.GetExcludePaths()) ||
            (!_renderTags.empty() && std::find(_renderTags.begin(), _renderTags.end(), mesh->GetRenderTag()) == _renderTags.end())) {
            continue;
        }
        float t[12];
        const int orientation = InstanceTransform(mesh->transform * _toEngine, t, mesh->GetId().GetText());
        if (!orientation) {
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
        uint64_t objectId = 0;
        if (!_Check(retina_add_object(_engine, meshId, material, t, 12, &objectId), "retina_add_object")) {
            return false;
        }
        _objects.push_back({mesh->GetPrimId(), mesh, double(orientation)});
        ++objects;
    }
    // Lamps. Rect, disk and sphere lights are the engine's own lamps: the camera does not see them, mirrors do.
    // A cylinder light has no such lamp and goes in as a glowing tube that the camera does not see either.
    auto bright = [](const HdRetinaLight *l) { return 0.2126f * l->light[0] + 0.7152f * l->light[1] + 0.0722f * l->light[2]; };
    auto addLamp = [&](uint32_t kind, GfVec3d const &at, GfVec3d const &along, GfVec3f const &power, double radius, GfVec3d const &u,
                       GfVec3d const &v, double edge, double transition, const char *name) {
        float n[RETINA_LAMP_FLOATS] = {};
        for (int c = 0; c < 3; ++c) {
            n[RETINA_LAMP_POSITION + c] = float(at[c]);
            n[RETINA_LAMP_DIRECTION + c] = float(along[c]);
            n[RETINA_LAMP_LIGHT + c] = power[c];
            n[RETINA_LAMP_SIDE_U + c] = float(u[c]);
            n[RETINA_LAMP_SIDE_V + c] = float(v[c]);
        }
        n[RETINA_LAMP_RADIUS] = float(radius);
        n[RETINA_LAMP_CONE_EDGE] = float(edge);
        n[RETINA_LAMP_CONE_TRANSITION] = float(transition);
        n[RETINA_LAMP_SMOOTH] = 1.0f;
        uint32_t id = 0;
        return _Check(retina_add_lamp(_engine, kind, n, RETINA_LAMP_FLOATS, &id), name);
    };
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
        const bool sphere = light->type == HdPrimTypeTokens->sphereLight;
        if (light->shaped || (!sphere && light->cone < 90.0f)) {
            TF_WARN("hdRetina: the %s of %s are not drawn; it shines evenly", sphere ? "focus and IES profile" : "cone, focus and IES profile",
                    light->GetId().GetText());
        }
        const GfMatrix4d placed = light->transform;
        const GfMatrix4d m = placed * _toEngine;
        const char *name = light->GetId().GetText();
        if (light->type == HdPrimTypeTokens->cylinderLight) {
            float t[12];
            if (!InstanceTransform(m, t, name)) {
                continue;
            }
            const LampMesh lamp = MakeLamp(*light);
            GfVec3f glow = light->light;
            if (light->normalize) {
                // The brightness is for the whole lamp, whatever its size: one unit of area gives `light`.
                const double area = LampArea(lamp, placed);
                if (area <= 0.0) {
                    continue;
                }
                glow /= float(area);
            }
            float values[RETINA_MATERIAL_FLOATS] = {};
            values[RETINA_MATERIAL_ROUGHNESS] = 1.0f;
            for (int c = 0; c < 3; ++c) {
                values[RETINA_MATERIAL_EMISSION + c] = glow[c];
            }
            values[RETINA_MATERIAL_IOR] = 1.5f;
            values[RETINA_MATERIAL_OPACITY] = 1.0f;
            uint32_t material = 0;
            uint64_t meshId = 0, objectId = 0;
            // The tube still stops shadow rays: with them off it gave twice the light it should.
            if (!_Check(retina_add_material(_engine, values, RETINA_MATERIAL_FLOATS, &material), "retina_add_material") ||
                !_Check(retina_add_mesh(_engine, lamp.points.data(), lamp.points.size(), lamp.normals.data(), lamp.normals.size(), nullptr, 0,
                                        lamp.indices.data(), lamp.indices.size(), nullptr, 0, &meshId),
                        name) ||
                !_Check(retina_add_object(_engine, meshId, material, t, 12, &objectId), "retina_add_object") ||
                !_Check(retina_set_object_rays(_engine, objectId, 0, 1), "retina_set_object_rays")) {
                return false;
            }
            _objects.push_back({-1, nullptr, 1.0});
            continue;
        }
        // `light` is what each unit of the lamp's surface gives in each direction. The engine takes a rectangle's
        // or an ellipse's whole output, pi times that times the area, and for a ball what it gives along one
        // direction, pi times that times the square of the radius. Normalized lights are for the whole lamp:
        // divided by its area, as the stage measures it.
        const GfVec3d at = m.Transform(GfVec3d(0.0));
        if (sphere) {
            const double scale = (m.TransformDir(GfVec3d(1, 0, 0)).GetLength() + m.TransformDir(GfVec3d(0, 1, 0)).GetLength() +
                                  m.TransformDir(GfVec3d(0, 0, 1)).GetLength()) / 3.0;
            const double stage = scale / _metres;
            const double radius = double(light->size) * scale, own = double(light->size) * stage;
            if (!(float(own * own) > 0.0f)) {
                // An animated light may shrink all the way to zero. Do not divide by its vanished area.
                continue;
            }
            GfVec3f power = light->light * float(M_PI * radius * radius);
            if (light->normalize) {
                power /= float(4.0 * M_PI * own * own);
            }
            GfVec3d along = m.TransformDir(GfVec3d(0.0, 0.0, -1.0));
            along.Normalize();
            const bool cone = light->cone < 90.0f;
            const double edge = std::cos(double(light->cone) * M_PI / 180.0);
            // The fade takes the softness as a share of the cosines from the edge to the axis, as Cycles does.
            if (!addLamp(cone ? RETINA_LAMP_SPOT : RETINA_LAMP_POINT, at, along, power, radius, GfVec3d(0.0), GfVec3d(0.0), cone ? edge : 0.0,
                         cone ? (1.0 - edge) * double(light->softness) : 0.0, name)) {
                return false;
            }
            continue;
        }
        const bool disk = light->type == HdPrimTypeTokens->diskLight;
        const double w = disk ? 2.0 * double(light->size) : double(light->width), h = disk ? 2.0 * double(light->size) : double(light->height);
        const GfVec3d u = m.TransformDir(GfVec3d(w, 0.0, 0.0)), v = m.TransformDir(GfVec3d(0.0, h, 0.0));
        const double shape = disk ? M_PI / 4.0 : 1.0;
        const double area = GfCross(u, v).GetLength() * shape;
        const double own = GfCross(placed.TransformDir(GfVec3d(w, 0.0, 0.0)), placed.TransformDir(GfVec3d(0.0, h, 0.0))).GetLength() * shape;
        if (area <= 0.0 || own <= 0.0) {
            continue;
        }
        GfVec3f power = light->light * float(M_PI * area);
        if (light->normalize) {
            power /= float(own);
        }
        // A mirrored transform reverses the winding of the panel. Keep its emitting side on local -Z.
        GfVec3d along = -GfCross(u, v);
        if (GfDot(along, m.TransformDir(GfVec3d(0, 0, -1))) < 0.0) {
            along = -along;
        }
        along.Normalize();
        if (!addLamp(disk ? RETINA_LAMP_ELLIPSE : RETINA_LAMP_RECTANGLE, at, along, power, 0.0, u, v, 0.0, 0.0, name)) {
            return false;
        }
    }
    if (objects == 0) {
        // _Execute clears the bound outputs when no mesh matches the pass.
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
    // The brightest distant light is the engine's sun, which the sky also shows; the others are lamps.
    for (HdRetinaLight *light : _param->lights) {
        if (light->visible && light->type == HdPrimTypeTokens->distantLight && light != sun && bright(light) > 0.0f) {
            GfVec3d along = -_toEngine.TransformDir(GfVec3d(light->towards));
            along.Normalize();
            if (!addLamp(RETINA_LAMP_SUN, GfVec3d(0.0), along, light->light, double(light->radius) * M_PI / 180.0, GfVec3d(0.0), GfVec3d(0.0), 0.0,
                         0.0, light->GetId().GetText())) {
                return false;
            }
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
    if (!_Check(retina_set_tracer(_engine, tracerCode), "retina_set_tracer") ||
        !_Check(retina_set_exact(_engine, _delegate->GetRenderSetting<bool>(HdRetinaRenderSettingsTokens->exact, false) ? 1 : 0), "retina_set_exact")) {
        return false;
    }
    const std::string shaders = mtlx.shaders.empty() ? ShaderFolder() : mtlx.shaders;
    {
        // Each set of shaders keeps its own compiled pipelines, unless the user chose where those go.
        static std::string ours;
        const bool free = !ArchHasEnv("RETINA_CACHE_TUBERIAS") || (!ours.empty() && ArchGetEnv("RETINA_CACHE_TUBERIAS") == ours);
        if (free && !mtlx.pipelines.empty()) {
            ours = mtlx.pipelines;
            ArchSetEnv("RETINA_CACHE_TUBERIAS", ours, true);
        } else if (free && !ours.empty()) {
            ours.clear();
            ArchRemoveEnv("RETINA_CACHE_TUBERIAS");
        }
    }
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

bool HdRetinaRenderPass::_WriteFirstHit(HdRetinaRenderBuffer *depth, HdRetinaRenderBuffer *primId,
                                        HdRetinaRenderBuffer *instanceId, HdRetinaRenderBuffer *elementId,
                                        HdRetinaRenderBuffer *normal)
{
    if (!depth && !primId && !instanceId && !elementId && !normal) {
        return true;
    }
    const size_t count = size_t(_width) * _height;
    std::vector<float> metres(count);
    std::vector<uint32_t> objects(count), triangles(count);
    if (!_Check(retina_read_first_hit(_engine, metres.data(), count, objects.data(), count, triangles.data(), count),
                "retina_read_first_hit")) {
        return false;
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
    auto hit = [&](size_t i) -> const HdRetinaMesh * {
        return objects[i] < _objects.size() ? _objects[objects[i]].mesh : nullptr;
    };
    if (primId) {
        for (size_t i = 0; i < count; ++i) {
            ids[i] = hit(i) ? _objects[objects[i]].primId : -1;
        }
        primId->WriteInt(ids.data(), _width, _height);
    }
    if (instanceId) {
        for (size_t i = 0; i < count; ++i) {
            ids[i] = hit(i) ? 0 : -1;
        }
        instanceId->WriteInt(ids.data(), _width, _height);
    }
    if (elementId) {
        for (size_t i = 0; i < count; ++i) {
            ids[i] = -1;
            if (const auto *mesh = hit(i)) {
                const auto &faces = mesh->triangleFaces;
                ids[i] = triangles[i] < faces.size() ? faces[triangles[i]] : int32_t(triangles[i]);
            }
        }
        elementId->WriteInt(ids.data(), _width, _height);
    }
    if (normal) {
        // The denoiser may follow a reflection. For picking we need the first triangle, even on mirrors.
        std::vector<float> normals(count * 3);
        EachRow(int(_height), [&](int y) {
            const size_t end = size_t(y + 1) * _width;
            for (size_t i = end - _width; i < end; ++i) {
                const auto *mesh = hit(i);
                if (!mesh || triangles[i] >= mesh->indices.size() / 3) {
                    continue;
                }
                auto vertex = [&](size_t k) {
                    const size_t v = mesh->indices[3 * size_t(triangles[i]) + k];
                    return GfVec3d(GfVec3f(&mesh->points[3 * v]));
                };
                const GfVec3d p = vertex(0);
                const GfVec3d a = mesh->transform.TransformDir(vertex(1) - p);
                const GfVec3d b = mesh->transform.TransformDir(vertex(2) - p);
                // Match the tracer's inverse-transpose normal even on a reflected instance.
                const GfVec3d n = GfCross(a, b).GetNormalized() * _objects[objects[i]].orientation;
                for (int c = 0; c < 3; ++c) {
                    normals[3 * i + c] = float(n[c]);
                }
            }
        });
        normal->Write(normals.data(), _width, _height, 3, 1.0f);
    }
    return true;
}

void HdRetinaRenderPass::_Execute(HdRenderPassStateSharedPtr const &renderPassState, TfTokenVector const &renderTags)
{
    EnterThread();
    static const std::array<TfToken, SlotCount> names = {
        HdAovTokens->color, HdAovTokens->normal, HdAovTokens->depth,
        HdAovTokens->primId, HdAovTokens->instanceId, HdAovTokens->elementId};
    std::array<HdRetinaRenderBuffer *, SlotCount> bound{};
    std::array<VtValue const *, SlotCount> clears{};
    HdRetinaRenderBuffer *any = nullptr;
    auto const &bindings = renderPassState->GetAovBindings();
    for (HdRenderPassAovBinding const &binding : bindings) {
        const auto it = std::find(names.begin(), names.end(), binding.aovName);
        if (it == names.end()) {
            continue;
        }
        auto *buffer = static_cast<HdRetinaRenderBuffer *>(binding.renderBuffer);
        if (!buffer && !binding.renderBufferId.IsEmpty()) {
            buffer = static_cast<HdRetinaRenderBuffer *>(GetRenderIndex()->GetBprim(HdPrimTypeTokens->renderBuffer, binding.renderBufferId));
        }
        if (!buffer || !buffer->GetWidth() || !buffer->GetHeight()) {
            continue;
        }
        const size_t slot = it - names.begin();
        bound[slot] = buffer;
        clears[slot] = &binding.clearValue;
        any = any ? any : buffer;
    }
    if (!any) {
        _writes.fill(0);
        _converged = true;
        return;
    }
    const unsigned int width = any->GetWidth();
    const unsigned int height = any->GetHeight();

    auto clear = [&](size_t slot) {
        if (bound[slot]) {
            const VtValue fallback = _delegate->GetDefaultAovDescriptor(names[slot]).clearValue;
            const VtValue &value = *clears[slot];
            bound[slot]->Clear(!value.IsEmpty() && value.GetTypeid() == fallback.GetTypeid() ? value : fallback);
        }
    };
    auto clearAndStop = [&]() {
        _Close();
        _broken = true;
        for (size_t i = 0; i < SlotCount; ++i) {
            if (bound[i]) {
                clear(i);
                bound[i]->SetConverged(true);
            }
        }
        _converged = true;
    };

    // A non-square pixel changes the horizontal field of view. Returning a
    // narrower picture here would also pick the wrong object under the cursor.
    const auto &framing = renderPassState->GetFraming();
    if (framing.IsValid() && framing.pixelAspectRatio != 1.0f) {
        TF_RUNTIME_ERROR("hdRetina requires square pixels (pixel aspect ratio 1)");
        clearAndStop();
        _sceneVersion = -1;
        return;
    }
    for (size_t i = 0; i < SlotCount; ++i) {
        const auto *b = bound[i];
        if (b && (b->GetWidth() != width || b->GetHeight() != height ||
                  (b->GetFormat() == HdFormatInt32) != (i >= PrimId))) {
            TF_RUNTIME_ERROR("hdRetina: incompatible size or format for %s", names[i].GetText());
            clearAndStop();
            _sceneVersion = -1;
            return;
        }
    }

    const int sceneVersion = _param->version.load();
    const int settingsVersion = _param->settingsVersion.load();
    // A prim moving out of the selected tags can be skipped by Sync, so its mesh need not have called Touch.
    const unsigned int tagVersion = GetRenderIndex()->GetChangeTracker().GetRenderTagVersion();
    const bool tagsChanged = !std::is_permutation(renderTags.begin(), renderTags.end(), _renderTags.begin(), _renderTags.end());
    bool restart = false;
    if (sceneVersion != _sceneVersion || settingsVersion != _settingsVersion || width != _width || height != _height ||
        tagVersion != _renderTagVersion || tagsChanged) {
        // The engine holds a fixed scene, so any change means opening a new one.
        _sceneVersion = sceneVersion;
        _settingsVersion = settingsVersion;
        _renderTagVersion = tagVersion;
        _renderTags = renderTags;
        _width = width;
        _height = height;
        _broken = !_Build(width, height);
        restart = true;
    }
    if (_broken || !_open) {
        clearAndStop();
        return;
    }

    const GfMatrix4d view = renderPassState->GetWorldToViewMatrix();
    const GfMatrix4d projection = renderPassState->GetProjectionMatrix();
    if (restart || view != _view || projection != _projection) {
        _view = view;
        _projection = projection;
        const GfMatrix4d toWorld = view.GetInverse() * _toEngine;
        const GfVec3d eye = toWorld.ExtractTranslation();
        const GfVec3d direction = toWorld.TransformDir(GfVec3d(0.0, 0.0, -1.0)).GetNormalized();
        // A unit step can disappear far from the origin. Compute roll from the same
        // float direction as Retina so near-vertical views choose the same reference axis.
        const GfVec3f e(eye), t(eye + direction * std::max(1.0, eye.GetLength()));
        const GfVec3d front((t - e).GetNormalized());
        const GfVec3d upDir = toWorld.TransformDir(GfVec3d(0.0, 1.0, 0.0)).GetNormalized();
        // The engine builds its camera from the world's +Y and then rolls it by `giro`.
        GfVec3d side0 = GfCross(front, GfVec3d(0.0, 1.0, 0.0));
        if (GfDot(side0, side0) <= 1e-12) {
            // Match lado_camara in escena.blood when looking straight up or down.
            side0 = GfCross(front, GfVec3d(0.0, 0.0, 1.0));
        }
        side0.Normalize();
        const GfVec3d up0 = GfCross(side0, front);
        const double roll = std::atan2(-GfDot(upDir, side0), GfDot(upDir, up0));
        if (projection[3][3] != 0.0) {
            TF_WARN("hdRetina: orthographic cameras are not supported; drawing in perspective");
        }
        const double fov = projection[1][1] > 0.0 ? 2.0 * std::atan(1.0 / projection[1][1]) * 180.0 / M_PI : 40.0;
        // The near plane cuts, as it does in a rasterizer: cameras are often placed behind a wall with it.
        // The engine takes it in metres and up to a thousand kilometres.
        const double nearPlane = projection[3][3] == 0.0 && projection[2][2] != 1.0 ? projection[3][2] / (projection[2][2] - 1.0) : 0.0;
        const double nearMetres = std::isfinite(nearPlane) ? std::clamp(nearPlane * _metres, 0.0, 1e6) : 0.0;
        // An off-centre frustum (the aperture offsets of a UsdGeomCamera) is a lens shift, in tangents.
        const double limit = 1000.0;
        double shift[2];
        for (int c = 0; c < 2; ++c) {
            const double s = projection[c][c] != 0.0 ? projection[2][c] / projection[c][c] : 0.0;
            shift[c] = std::isfinite(s) ? std::clamp(s, -limit, limit) : 0.0;
            if (shift[c] != s) {
                TF_WARN("hdRetina: aperture offset out of range; drawing with a lens shift of %g", shift[c]);
            }
        }
        if (!_Check(retina_set_camera(_engine, e.data(), 3, t.data(), 3, float(roll), float(fov), 0.0f, 0.0f), "retina_set_camera") ||
            !_Check(retina_set_near(_engine, float(nearMetres)), "retina_set_near") ||
            !_Check(retina_set_lens_shift(_engine, float(shift[0]), float(shift[1])), "retina_set_lens_shift")) {
            clearAndStop();
            _sceneVersion = -1; // A corrected camera alone must be able to recover.
            return;
        }
        restart = true;
    }
    if (restart) {
        _passes = 0;
        _renders = 0;
        _spent[0] = _spent[1] = _spent[2] = 0.0;
        _converged = false;
        _writes.fill(0);
        _sum.assign(size_t(width) * height * 3, 0.0);
    }

    // Changing an output does not invalidate the traced image. Refill only stale destinations.
    auto pending = [&](size_t slot) -> HdRetinaRenderBuffer * {
        auto *buffer = bound[slot];
        return buffer && (!_writes[slot] || _writes[slot] != buffer->GetWriteId()) ? buffer : nullptr;
    };
    const size_t count = _sum.size();
    auto writeColor = [&]() {
        _average.resize(count);
        const double scale = 1.0 / _passes;
        for (size_t i = 0; i < count; ++i) {
            _average[i] = float(_sum[i] * scale);
        }
        bound[Color]->Write(_average.data(), width, height, 3, 1.0f);
    };

    if (_passes < _targetPasses) {
        _plane.resize(count);
        // Reading the picture back costs more than tracing a pass, so each render traces as many passes as
        // all the renders before it together: 1, 1, 2, 4, 8... The first pictures still come at once, and a
        // long render reads back a handful of times. The engine averages the passes of one render itself.
        const int batch = std::min(std::max(1, _passes), _targetPasses - _passes);
        const auto t0 = std::chrono::steady_clock::now();
        if (!_Check(retina_configure(_engine, width, height, uint32_t(batch), uint32_t(_samples), uint32_t(_bounces), 0),
                    "retina_configure")
            || !_Check(retina_render(_engine, uint32_t(_renders)), "retina_render")) {
            clearAndStop();
            return;
        }
        const auto t1 = std::chrono::steady_clock::now();
        if (!_Check(retina_read_plane(_engine, RETINA_PLANE_LIGHT, _plane.data(), count), "retina_read_plane")) {
            clearAndStop();
            return;
        }
        const auto t2 = std::chrono::steady_clock::now();
        for (size_t i = 0; i < count; ++i) {
            _sum[i] += double(_plane[i]) * batch;
        }
        _passes += batch;
        ++_renders;
        if (bound[Color]) {
            writeColor();
        }
        const auto t3 = std::chrono::steady_clock::now();
        _spent[0] += std::chrono::duration<double>(t1 - t0).count();
        _spent[1] += std::chrono::duration<double>(t2 - t1).count();
        _spent[2] += std::chrono::duration<double>(t3 - t2).count();
        if (_passes >= _targetPasses && !TfGetenv("HDRETINA_TIMING").empty()) {
            std::fprintf(stderr, "hdRetina passes: %d in %d renders, tracing %.2f s, reading back %.2f s, averaging %.2f s\n",
                         _passes, _renders, _spent[0], _spent[1], _spent[2]);
        }
    } else if (pending(Color)) {
        writeColor();
    }

    if (!_WriteFirstHit(pending(Depth), pending(PrimId), pending(InstanceId), pending(ElementId), pending(Normal))) {
        for (size_t i = Normal; i < SlotCount; ++i) {
            if (pending(i)) {
                clear(i);
            }
        }
    }
    _converged = _passes >= _targetPasses;
    for (size_t i = 0; i < SlotCount; ++i) {
        _writes[i] = bound[i] ? bound[i]->GetWriteId() : 0;
        if (bound[i]) {
            bound[i]->SetConverged(_converged);
        }
    }
}

PXR_NAMESPACE_CLOSE_SCOPE
