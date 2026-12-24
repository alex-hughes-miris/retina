#include "light.h"
#include "scene.h"

#include "pxr/base/gf/matrix4d.h"
#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/usd/sdf/assetPath.h"

#include <cmath>

PXR_NAMESPACE_OPEN_SCOPE

HdRetinaLight::HdRetinaLight(SdfPath const &id, TfToken const &type_) : HdLight(id), type(type_)
{
}

HdDirtyBits HdRetinaLight::GetInitialDirtyBitsMask() const
{
    return HdLight::AllDirty;
}

void HdRetinaLight::Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam, HdDirtyBits *dirtyBits)
{
    SdfPath const &id = GetId();
    if (*dirtyBits & HdLight::DirtyTransform) {
        // A USD light shines along its −Z axis, so the light itself lies towards +Z.
        const GfMatrix4d m = sceneDelegate->GetTransform(id);
        transform = m;
        GfVec3d z = m.TransformDir(GfVec3d(0.0, 0.0, 1.0));
        if (z.Normalize() > 0.0) {
            towards = GfVec3f(z);
        }
    }
    if (*dirtyBits & HdLight::DirtyParams) {
        const GfVec3f color = sceneDelegate->GetLightParamValue(id, HdLightTokens->color).GetWithDefault(GfVec3f(1.0f));
        const float intensity = sceneDelegate->GetLightParamValue(id, HdLightTokens->intensity).GetWithDefault(1.0f);
        const float exposure = sceneDelegate->GetLightParamValue(id, HdLightTokens->exposure).GetWithDefault(0.0f);
        const float angle = sceneDelegate->GetLightParamValue(id, HdLightTokens->angle).GetWithDefault(0.53f);
        const bool normalize = sceneDelegate->GetLightParamValue(id, HdLightTokens->normalize).GetWithDefault(false);
        light = color * intensity * std::pow(2.0f, exposure);
        radius = angle * 0.5f;
        if (type == HdPrimTypeTokens->distantLight && !normalize && angle > 0.0f) {
            // UsdLux gives the brightness of the disc (hence the default of 50000); the engine wants
            // what reaches a surface facing it: brightness times the solid angle of the disc.
            light *= float(2.0 * M_PI * (1.0 - std::cos(double(radius) * M_PI / 180.0)));
        }
        texture.clear();
        if (type == HdPrimTypeTokens->domeLight) {
            const VtValue file = sceneDelegate->GetLightParamValue(id, HdLightTokens->textureFile);
            if (file.IsHolding<SdfAssetPath>()) {
                SdfAssetPath const &path = file.UncheckedGet<SdfAssetPath>();
                texture = path.GetResolvedPath().empty() ? path.GetAssetPath() : path.GetResolvedPath();
            }
        }
        visible = sceneDelegate->GetVisible(id);
    }
    static_cast<HdRetinaRenderParam *>(renderParam)->Touch();
    *dirtyBits = HdLight::Clean;
}

PXR_NAMESPACE_CLOSE_SCOPE
