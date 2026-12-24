#include "material.h"
#include "scene.h"

#include "pxr/base/tf/staticTokens.h"
#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/usd/sdf/assetPath.h"

PXR_NAMESPACE_OPEN_SCOPE

TF_DEFINE_PRIVATE_TOKENS(
    _tokens,
    (UsdPreviewSurface)
    (UsdUVTexture)
    (diffuseColor)
    (emissiveColor)
    (roughness)
    (metallic)
    (opacity)
    (opacityThreshold)
    (ior)
    (clearcoat)
    (clearcoatRoughness)
    (file)
);

HdRetinaMaterial::HdRetinaMaterial(SdfPath const &id) : HdMaterial(id)
{
}

HdDirtyBits HdRetinaMaterial::GetInitialDirtyBitsMask() const
{
    return HdMaterial::AllDirty;
}

namespace {

void Read(HdMaterialNode2 const &node, TfToken const &name, float *out)
{
    auto it = node.parameters.find(name);
    if (it == node.parameters.end()) {
        return;
    }
    if (it->second.IsHolding<float>()) {
        *out = it->second.UncheckedGet<float>();
    } else if (it->second.IsHolding<double>()) {
        *out = float(it->second.UncheckedGet<double>());
    }
}

void Read(HdMaterialNode2 const &node, TfToken const &name, GfVec3f *out)
{
    auto it = node.parameters.find(name);
    if (it != node.parameters.end() && it->second.IsHolding<GfVec3f>()) {
        *out = it->second.UncheckedGet<GfVec3f>();
    }
}

} // namespace

void HdRetinaMaterial::Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam, HdDirtyBits *dirtyBits)
{
    if (*dirtyBits & (HdMaterial::DirtyResource | HdMaterial::DirtyParams)) {
        surface = HdRetinaSurface();
        const VtValue resource = sceneDelegate->GetMaterialResource(GetId());
        if (resource.IsHolding<HdMaterialNetworkMap>()) {
            const HdMaterialNetwork2 network = HdConvertToHdMaterialNetwork2(resource.UncheckedGet<HdMaterialNetworkMap>());
            auto terminal = network.terminals.find(HdMaterialTerminalTokens->surface);
            auto node = terminal == network.terminals.end() ? network.nodes.end() : network.nodes.find(terminal->second.upstreamNode);
            if (node != network.nodes.end() && node->second.nodeTypeId == _tokens->UsdPreviewSurface) {
                HdMaterialNode2 const &s = node->second;
                Read(s, _tokens->diffuseColor, &surface.diffuseColor);
                Read(s, _tokens->emissiveColor, &surface.emissiveColor);
                Read(s, _tokens->roughness, &surface.roughness);
                Read(s, _tokens->metallic, &surface.metallic);
                Read(s, _tokens->opacity, &surface.opacity);
                Read(s, _tokens->opacityThreshold, &surface.opacityThreshold);
                Read(s, _tokens->ior, &surface.ior);
                Read(s, _tokens->clearcoat, &surface.clearcoat);
                Read(s, _tokens->clearcoatRoughness, &surface.clearcoatRoughness);
                auto wired = s.inputConnections.find(_tokens->diffuseColor);
                if (wired != s.inputConnections.end() && !wired->second.empty()) {
                    auto texture = network.nodes.find(wired->second.front().upstreamNode);
                    if (texture != network.nodes.end() && texture->second.nodeTypeId == _tokens->UsdUVTexture) {
                        auto file = texture->second.parameters.find(_tokens->file);
                        if (file != texture->second.parameters.end() && file->second.IsHolding<SdfAssetPath>()) {
                            SdfAssetPath const &path = file->second.UncheckedGet<SdfAssetPath>();
                            surface.diffuseTexture = path.GetResolvedPath().empty() ? path.GetAssetPath() : path.GetResolvedPath();
                            // The image carries the colour; the engine multiplies it by the base.
                            surface.diffuseColor = GfVec3f(1.0f);
                        }
                    }
                }
            } else if (node != network.nodes.end()) {
                TF_WARN("hdRetina: %s uses %s; only UsdPreviewSurface is understood", GetId().GetText(),
                        node->second.nodeTypeId.GetText());
            }
        }
        static_cast<HdRetinaRenderParam *>(renderParam)->Touch();
    }
    *dirtyBits = HdMaterial::Clean;
}

PXR_NAMESPACE_CLOSE_SCOPE
