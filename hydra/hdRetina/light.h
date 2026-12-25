#ifndef HDRETINA_LIGHT_H
#define HDRETINA_LIGHT_H

#include "pxr/pxr.h"
#include "pxr/base/gf/matrix4d.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/imaging/hd/light.h"

#include <string>

PXR_NAMESPACE_OPEN_SCOPE

/// A distant light becomes the engine's sun; a dome light, the sky. Rect, disk, sphere and cylinder lights become
/// lamps: meshes that give light and show in reflections, which the camera does not see and which cast no shadow.
class HdRetinaLight final : public HdLight {
public:
    HdRetinaLight(SdfPath const &id, TfToken const &type);
    ~HdRetinaLight() override = default;

    HdDirtyBits GetInitialDirtyBitsMask() const override;
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam, HdDirtyBits *dirtyBits) override;

    TfToken type;
    /// True for the lights that are drawn as a mesh.
    bool IsLamp() const;

    /// Linear RGB. A dome light or a lamp: its radiance. A distant light: the irradiance on a surface facing it.
    GfVec3f light{0.0f};
    /// Unit vector from the scene towards a distant light.
    GfVec3f towards{0.0f, 1.0f, 0.0f};
    /// Apparent radius of a distant light in degrees.
    float radius = 0.265f;
    bool visible = true;
    /// A lamp's size in its own space: a rect is width by height, a disk and a sphere have a radius,
    /// a cylinder a radius and a length along X.
    float width = 1.0f;
    float height = 1.0f;
    float size = 0.5f;
    float length = 1.0f;
    /// Brightness is for the whole lamp and not for each unit of its surface.
    bool normalize = false;
    /// The light has a cone, a focus or an IES profile, which are not drawn.
    bool shaped = false;
    /// A dome light's picture of the sky (latitude and longitude), or empty; and how the dome sits in the stage.
    std::string texture;
    GfMatrix4d transform{1.0};
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif
