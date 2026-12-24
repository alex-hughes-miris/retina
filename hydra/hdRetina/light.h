#ifndef HDRETINA_LIGHT_H
#define HDRETINA_LIGHT_H

#include "pxr/pxr.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/imaging/hd/light.h"

PXR_NAMESPACE_OPEN_SCOPE

/// A distant light becomes the engine's sun; a dome light, a sky of one colour.
class HdRetinaLight final : public HdLight {
public:
    HdRetinaLight(SdfPath const &id, TfToken const &type);
    ~HdRetinaLight() override = default;

    HdDirtyBits GetInitialDirtyBitsMask() const override;
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam, HdDirtyBits *dirtyBits) override;

    TfToken type;
    /// Linear RGB. A dome light: its radiance. A distant light: the irradiance on a surface facing it.
    GfVec3f light{0.0f};
    /// Unit vector from the scene towards a distant light.
    GfVec3f towards{0.0f, 1.0f, 0.0f};
    /// Apparent radius of a distant light in degrees.
    float radius = 0.265f;
    bool visible = true;
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif
