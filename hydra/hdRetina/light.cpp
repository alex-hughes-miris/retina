#include "light.h"
#include "scene.h"

#include "pxr/base/gf/matrix4d.h"
#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/usd/sdf/assetPath.h"

#include <algorithm>
#include <cmath>

PXR_NAMESPACE_OPEN_SCOPE

namespace {

/// The colour of a glowing body at a temperature in kelvin, linear Rec. 709, with the brightness of white.
/// The chromaticity comes from Kim's fit to the Planckian locus (1667 K to 25000 K).
GfVec3f Blackbody(float kelvin)
{
    const double t = std::clamp(double(kelvin), 1667.0, 25000.0);
    double x;
    if (t < 4000.0) {
        x = -0.2661239e9 / (t * t * t) - 0.2343589e6 / (t * t) + 0.8776956e3 / t + 0.179910;
    } else {
        x = -3.0258469e9 / (t * t * t) + 2.1070379e6 / (t * t) + 0.2226347e3 / t + 0.240390;
    }
    double y;
    if (t < 2222.0) {
        y = -1.1063814 * x * x * x - 1.34811020 * x * x + 2.18555832 * x - 0.20219683;
    } else if (t < 4000.0) {
        y = -0.9549476 * x * x * x - 1.37418593 * x * x + 2.09137015 * x - 0.16748867;
    } else {
        y = 3.0817580 * x * x * x - 5.87338670 * x * x + 3.75112997 * x - 0.37001483;
    }
    const double X = x / y, Z = (1.0 - x - y) / y;
    GfVec3f rgb(float(3.2404542 * X - 1.5371385 - 0.4985314 * Z), float(-0.9692660 * X + 1.8760108 + 0.0415560 * Z),
                float(0.0556434 * X - 0.2040259 + 1.0572252 * Z));
    for (int i = 0; i < 3; ++i) {
        rgb[i] = std::max(rgb[i], 0.0f);
    }
    const float luminance = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
    return luminance > 0.0f ? rgb / luminance : GfVec3f(1.0f);
}

} // namespace

bool HdRetinaLight::IsLamp() const
{
    return type == HdPrimTypeTokens->rectLight || type == HdPrimTypeTokens->diskLight || type == HdPrimTypeTokens->sphereLight ||
           type == HdPrimTypeTokens->cylinderLight;
}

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
        GfVec3f color = sceneDelegate->GetLightParamValue(id, HdLightTokens->color).GetWithDefault(GfVec3f(1.0f));
        if (sceneDelegate->GetLightParamValue(id, HdLightTokens->enableColorTemperature).GetWithDefault(false)) {
            color = GfCompMult(color, Blackbody(sceneDelegate->GetLightParamValue(id, HdLightTokens->colorTemperature).GetWithDefault(6500.0f)));
        }
        const float intensity = sceneDelegate->GetLightParamValue(id, HdLightTokens->intensity).GetWithDefault(1.0f);
        const float exposure = sceneDelegate->GetLightParamValue(id, HdLightTokens->exposure).GetWithDefault(0.0f);
        const float angle = sceneDelegate->GetLightParamValue(id, HdLightTokens->angle).GetWithDefault(0.53f);
        normalize = sceneDelegate->GetLightParamValue(id, HdLightTokens->normalize).GetWithDefault(false);
        width = sceneDelegate->GetLightParamValue(id, HdLightTokens->width).GetWithDefault(1.0f);
        height = sceneDelegate->GetLightParamValue(id, HdLightTokens->height).GetWithDefault(1.0f);
        size = sceneDelegate->GetLightParamValue(id, HdLightTokens->radius).GetWithDefault(0.5f);
        length = sceneDelegate->GetLightParamValue(id, HdLightTokens->length).GetWithDefault(1.0f);
        const float cone = sceneDelegate->GetLightParamValue(id, HdLightTokens->shapingConeAngle).GetWithDefault(90.0f);
        const float focus = sceneDelegate->GetLightParamValue(id, HdLightTokens->shapingFocus).GetWithDefault(0.0f);
        const VtValue ies = sceneDelegate->GetLightParamValue(id, HdLightTokens->shapingIesFile);
        shaped = cone < 90.0f || focus > 0.0f ||
                 (ies.IsHolding<SdfAssetPath>() && !ies.UncheckedGet<SdfAssetPath>().GetAssetPath().empty());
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
