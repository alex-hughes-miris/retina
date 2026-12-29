#ifndef HDRETINA_MATERIAL_H
#define HDRETINA_MATERIAL_H

#include "pxr/pxr.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/base/gf/vec4f.h"
#include "pxr/imaging/hd/material.h"

#include <string>

PXR_NAMESPACE_OPEN_SCOPE

/// One UsdUVTexture wired to an input: the image and how its values are read.
struct HdRetinaTexture {
    /// Resolved path of the image; empty when the input has no texture.
    std::string file;
    /// 0 to 3 for the r, g, b or a output; -1 for rgb.
    int channel = -1;
    GfVec4f scale{1.0f};
    GfVec4f bias{0.0f};
    /// True when the file says its numbers are data, not sRGB colour.
    bool raw = false;
    /// True when it says they are sRGB. With neither, the file decides (sourceColorSpace auto).
    bool srgb = false;
    /// Texture coordinate set its reader names; empty when it names none.
    std::string stName;

    bool Wired() const { return !file.empty(); }
    /// Everything that changes the pixels made from it.
    std::string Key() const;
};

/// The UsdPreviewSurface inputs the engine has a place for.
struct HdRetinaSurface {
    GfVec3f diffuseColor{0.18f};
    GfVec3f emissiveColor{0.0f};
    float roughness = 0.5f;
    float metallic = 0.0f;
    float opacity = 1.0f;
    float opacityThreshold = 0.0f;
    float ior = 1.5f;
    float clearcoat = 0.0f;
    float clearcoatRoughness = 0.01f;
    float normalScale = 1.0f;
    /// Name of the texture coordinate set the textures read, when a reader names one.
    std::string stName;
    HdRetinaTexture diffuseTexture, emissiveTexture, roughnessTexture, metallicTexture, opacityTexture, normalTexture, iorTexture;
    /// The MaterialX document of a network that is not a UsdPreviewSurface; empty for one that is.
    std::string materialx;
    /// The shader node of that document the surface ends in.
    std::string materialxNode;
};

class HdRetinaMaterial final : public HdMaterial {
public:
    explicit HdRetinaMaterial(SdfPath const &id);
    ~HdRetinaMaterial() override = default;

    HdDirtyBits GetInitialDirtyBitsMask() const override;
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam, HdDirtyBits *dirtyBits) override;

    HdRetinaSurface surface;
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif
