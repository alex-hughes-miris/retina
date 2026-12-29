#include "material.h"
#include "scene.h"

#include "pxr/base/tf/diagnostic.h"
#include "pxr/base/tf/staticTokens.h"
#include "pxr/base/tf/stringUtils.h"
#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/usd/sdf/assetPath.h"

#ifdef HDRETINA_MATERIALX
#include "pxr/base/tf/getenv.h"
#include "pxr/imaging/hdMtlx/hdMtlx.h"
#include <MaterialXFormat/XmlIo.h>
#endif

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
    (normal)
    (scale)
    (bias)
    (sourceColorSpace)
    (raw)
    (sRGB)
    (st)
    (UsdTransform2d)
    (varname)
    ((in, "in"))
    (r)
    (g)
    (b)
    (a)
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

/// The texture wired to an input of the surface, if it is a UsdUVTexture with a file.
HdRetinaTexture Wired(HdMaterialNetwork2 const &network, HdMaterialNode2 const &surface, TfToken const &input, SdfPath const &id)
{
    HdRetinaTexture out;
    auto wired = surface.inputConnections.find(input);
    if (wired == surface.inputConnections.end() || wired->second.empty()) {
        return out;
    }
    HdMaterialConnection2 const &connection = wired->second.front();
    auto texture = network.nodes.find(connection.upstreamNode);
    if (texture == network.nodes.end() || texture->second.nodeTypeId != _tokens->UsdUVTexture) {
        TF_WARN("hdRetina: %s.%s is wired to something other than a UsdUVTexture; its constant value is used", id.GetText(),
                input.GetText());
        return out;
    }
    HdMaterialNode2 const &node = texture->second;
    auto file = node.parameters.find(_tokens->file);
    if (file == node.parameters.end() || !file->second.IsHolding<SdfAssetPath>()) {
        return out;
    }
    SdfAssetPath const &path = file->second.UncheckedGet<SdfAssetPath>();
    out.file = path.GetResolvedPath().empty() ? path.GetAssetPath() : path.GetResolvedPath();
    TfToken const &output = connection.upstreamOutputName;
    out.channel = output == _tokens->r ? 0 : output == _tokens->g ? 1 : output == _tokens->b ? 2 : output == _tokens->a ? 3 : -1;
    auto scale = node.parameters.find(_tokens->scale);
    if (scale != node.parameters.end() && scale->second.IsHolding<GfVec4f>()) {
        out.scale = scale->second.UncheckedGet<GfVec4f>();
    }
    auto bias = node.parameters.find(_tokens->bias);
    if (bias != node.parameters.end() && bias->second.IsHolding<GfVec4f>()) {
        out.bias = bias->second.UncheckedGet<GfVec4f>();
    }
    auto space = node.parameters.find(_tokens->sourceColorSpace);
    if (space != node.parameters.end() && space->second.IsHolding<TfToken>()) {
        out.raw = space->second.UncheckedGet<TfToken>() == _tokens->raw;
        out.srgb = space->second.UncheckedGet<TfToken>() == _tokens->sRGB;
    }
    auto st = node.inputConnections.find(_tokens->st);
    if (st != node.inputConnections.end() && !st->second.empty()) {
        auto reader = network.nodes.find(st->second.front().upstreamNode);
        if (reader != network.nodes.end() && reader->second.nodeTypeId == _tokens->UsdTransform2d) {
            TF_WARN("hdRetina: %s moves its texture coordinates with a UsdTransform2d, which is not applied", id.GetText());
            auto in = reader->second.inputConnections.find(_tokens->in);
            reader = in != reader->second.inputConnections.end() && !in->second.empty() ? network.nodes.find(in->second.front().upstreamNode)
                                                                                         : network.nodes.end();
        }
        if (reader != network.nodes.end()) {
            auto name = reader->second.parameters.find(_tokens->varname);
            if (name != reader->second.parameters.end()) {
                if (name->second.IsHolding<TfToken>()) {
                    out.stName = name->second.UncheckedGet<TfToken>().GetString();
                } else if (name->second.IsHolding<std::string>()) {
                    out.stName = name->second.UncheckedGet<std::string>();
                }
            }
        }
    }
    return out;
}

} // namespace

std::string HdRetinaTexture::Key() const
{
    // A six-digit key can merge distinct float biases on a bright texture.
    return TfStringPrintf("%s|%d|%.9g,%.9g,%.9g,%.9g|%.9g,%.9g,%.9g,%.9g|%d", file.c_str(), channel,
                          scale[0], scale[1], scale[2], scale[3], bias[0], bias[1], bias[2], bias[3],
                          int(raw) + 2 * int(srgb));
}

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
                surface.diffuseTexture = Wired(network, s, _tokens->diffuseColor, GetId());
                surface.emissiveTexture = Wired(network, s, _tokens->emissiveColor, GetId());
                surface.roughnessTexture = Wired(network, s, _tokens->roughness, GetId());
                surface.metallicTexture = Wired(network, s, _tokens->metallic, GetId());
                surface.opacityTexture = Wired(network, s, _tokens->opacity, GetId());
                surface.normalTexture = Wired(network, s, _tokens->normal, GetId());
                surface.iorTexture = Wired(network, s, _tokens->ior, GetId());
                for (HdRetinaTexture const *t : {&surface.diffuseTexture, &surface.emissiveTexture, &surface.roughnessTexture,
                                                 &surface.metallicTexture, &surface.opacityTexture, &surface.normalTexture,
                                                 &surface.iorTexture}) {
                    if (surface.stName.empty() && t->Wired()) {
                        surface.stName = t->stName;
                    }
                }
#ifdef HDRETINA_MATERIALX
            } else if (node != network.nodes.end() && HdMtlxGetNodeDef(node->second.nodeTypeId)) {
                try {
                    HdMtlxTexturePrimvarData data;
                    MaterialX::DocumentPtr document = HdMtlxCreateMtlxDocumentFromHdNetwork(
                        network, node->second, terminal->second.upstreamNode, GetId(), HdMtlxStdLibraries(), &data);
                    // Image inputs carry the path as written; whoever reads the document needs the file it resolved to.
                    for (SdfPath const &path : data.hdTextureNodes) {
                        auto texture = network.nodes.find(path);
                        MaterialX::ElementPtr found;
                        for (MaterialX::ElementPtr e : document->traverseTree()) {
                            if (e->isA<MaterialX::Node>() && e->getName() == path.GetName()) {
                                found = e;
                                break;
                            }
                        }
                        if (texture == network.nodes.end() || !found) {
                            continue;
                        }
                        for (auto const &parameter : texture->second.parameters) {
                            MaterialX::InputPtr input = found->asA<MaterialX::Node>()->getInput(parameter.first.GetString());
                            if (input && parameter.second.IsHolding<SdfAssetPath>()) {
                                SdfAssetPath const &asset = parameter.second.UncheckedGet<SdfAssetPath>();
                                input->setValueString(asset.GetResolvedPath().empty() ? asset.GetAssetPath() : asset.GetResolvedPath());
                            }
                        }
                    }
                    // The engine has one set of texture coordinates: the first two-number primvar the network reads is it.
                    for (SdfPath const &path : data.hdPrimvarNodes) {
                        auto reader = network.nodes.find(path);
                        if (reader == network.nodes.end() || !TfStringEndsWith(reader->second.nodeTypeId.GetString(), "_vector2")) {
                            continue;
                        }
                        auto name = reader->second.parameters.find(TfToken("geomprop"));
                        if (name != reader->second.parameters.end() && surface.stName.empty()) {
                            surface.stName = name->second.IsHolding<TfToken>() ? name->second.UncheckedGet<TfToken>().GetString()
                                                                               : name->second.GetWithDefault(std::string());
                        }
                    }
                    // The shader node carries the name hdMtlx gave it, which the material node points at.
                    for (MaterialX::NodePtr material : document->getMaterialNodes()) {
                        if (MaterialX::InputPtr shader = material->getInput("surfaceshader")) {
                            surface.materialxNode = shader->getNodeName();
                        }
                    }
                    // Without the standard libraries, which whoever reads it loads again.
                    MaterialX::XmlWriteOptions options;
                    options.elementPredicate = [](MaterialX::ConstElementPtr e) { return !e->hasSourceUri(); };
                    surface.materialx = MaterialX::writeToXmlString(document, &options);
                    const std::string dump = TfGetenv("HDRETINA_MATERIALX_DUMP");
                    if (!dump.empty()) {
                        MaterialX::writeToXmlFile(document, dump + "/" + HdMtlxCreateNameFromPath(GetId()) + ".mtlx", &options);
                    }
                } catch (std::exception const &e) {
                    TF_WARN("hdRetina: %s: no MaterialX document: %s", GetId().GetText(), e.what());
                }
#endif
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
