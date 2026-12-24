#ifndef HDRETINA_MATERIAL_H
#define HDRETINA_MATERIAL_H

#include "pxr/pxr.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/imaging/hd/material.h"

#include <string>

PXR_NAMESPACE_OPEN_SCOPE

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
    /// Resolved path of the image wired to diffuseColor, or empty.
    std::string diffuseTexture;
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
