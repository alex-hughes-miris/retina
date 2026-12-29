#include "renderDelegate.h"

#include "light.h"
#include "material.h"
#include "mesh.h"
#include "renderBuffer.h"
#include "renderPass.h"
#include "scene.h"

#include "pxr/base/tf/getenv.h"
#include "pxr/imaging/hd/camera.h"
#include "pxr/imaging/hd/extComputation.h"
#include "pxr/imaging/hd/instancer.h"
#include "pxr/imaging/hd/resourceRegistry.h"
#include "pxr/imaging/hd/tokens.h"

PXR_NAMESPACE_OPEN_SCOPE

TF_DEFINE_PUBLIC_TOKENS(HdRetinaRenderSettingsTokens, HDRETINA_RENDER_SETTINGS_TOKENS);

HdRetinaRenderDelegate::HdRetinaRenderDelegate() : HdRenderDelegate()
{
    _Initialize();
}

HdRetinaRenderDelegate::HdRetinaRenderDelegate(HdRenderSettingsMap const &settingsMap) : HdRenderDelegate(settingsMap)
{
    _Initialize();
}

HdRetinaRenderDelegate::~HdRetinaRenderDelegate() = default;

void HdRetinaRenderDelegate::_Initialize()
{
    _param = std::make_unique<HdRetinaRenderParam>();
    _resourceRegistry = std::make_shared<HdResourceRegistry>();
    _settingDescriptors = {
        {"Samples per pass", HdRetinaRenderSettingsTokens->samplesPerPass, VtValue(4)},
        {"Passes until converged", HdRetinaRenderSettingsTokens->passes, VtValue(16)},
        {"Bounces", HdRetinaRenderSettingsTokens->bounces, VtValue(6)},
        {"Stage up axis (Y or Z)", HdRetinaRenderSettingsTokens->upAxis, VtValue(std::string("Y"))},
        {"Stage metres per unit", HdRetinaRenderSettingsTokens->metersPerUnit, VtValue(1.0f)},
        {"Longest side of a texture, in pixels", HdRetinaRenderSettingsTokens->maxTextureSize, VtValue(2048)},
        {"Axis of a dome light's poles in its own space (Y or Z)", HdRetinaRenderSettingsTokens->domePole, VtValue(std::string("Y"))},
        {"Tracer (auto, compute, rays or ser)", HdRetinaRenderSettingsTokens->tracer, VtValue(std::string("auto"))},
        {"Every shortcut of the tracer off, to compare with another renderer", HdRetinaRenderSettingsTokens->exact, VtValue(false)},
    };
    _PopulateDefaultSettings(_settingDescriptors);
}

HdRenderParam *HdRetinaRenderDelegate::GetRenderParam() const
{
    return _param.get();
}

const TfTokenVector &HdRetinaRenderDelegate::GetSupportedRprimTypes() const
{
    static const TfTokenVector types = {HdPrimTypeTokens->mesh};
    return types;
}

const TfTokenVector &HdRetinaRenderDelegate::GetSupportedSprimTypes() const
{
    static const TfTokenVector types = {
        HdPrimTypeTokens->camera, HdPrimTypeTokens->material, HdPrimTypeTokens->distantLight, HdPrimTypeTokens->domeLight,
        HdPrimTypeTokens->rectLight, HdPrimTypeTokens->diskLight, HdPrimTypeTokens->sphereLight, HdPrimTypeTokens->cylinderLight,
        // Skinned meshes get their points from a computation.
        HdPrimTypeTokens->extComputation,
    };
    return types;
}

const TfTokenVector &HdRetinaRenderDelegate::GetSupportedBprimTypes() const
{
    static const TfTokenVector types = {HdPrimTypeTokens->renderBuffer};
    return types;
}

HdResourceRegistrySharedPtr HdRetinaRenderDelegate::GetResourceRegistry() const
{
    return _resourceRegistry;
}

HdRenderSettingDescriptorList HdRetinaRenderDelegate::GetRenderSettingDescriptors() const
{
    return _settingDescriptors;
}

void HdRetinaRenderDelegate::SetRenderSetting(TfToken const &key, VtValue const &value)
{
    if (GetRenderSetting(key) == value) {
        return;
    }
    HdRenderDelegate::SetRenderSetting(key, value);
    ++_param->settingsVersion;
}

HdRenderPassSharedPtr HdRetinaRenderDelegate::CreateRenderPass(HdRenderIndex *index, HdRprimCollection const &collection)
{
    return std::make_shared<HdRetinaRenderPass>(index, collection, this, _param.get());
}

HdInstancer *HdRetinaRenderDelegate::CreateInstancer(HdSceneDelegate *, SdfPath const &id)
{
    TF_WARN("hdRetina does not draw instancers yet: %s", id.GetText());
    return nullptr;
}

void HdRetinaRenderDelegate::DestroyInstancer(HdInstancer *instancer)
{
    delete instancer;
}

HdRprim *HdRetinaRenderDelegate::CreateRprim(TfToken const &typeId, SdfPath const &rprimId)
{
    if (typeId != HdPrimTypeTokens->mesh) {
        TF_CODING_ERROR("Unknown Rprim type %s", typeId.GetText());
        return nullptr;
    }
    auto *mesh = new HdRetinaMesh(rprimId);
    _param->meshes.insert(mesh);
    _param->Touch();
    return mesh;
}

void HdRetinaRenderDelegate::DestroyRprim(HdRprim *rPrim)
{
    _param->meshes.erase(static_cast<HdRetinaMesh *>(rPrim));
    _param->Touch();
    delete rPrim;
}

HdSprim *HdRetinaRenderDelegate::CreateSprim(TfToken const &typeId, SdfPath const &sprimId)
{
    if (typeId == HdPrimTypeTokens->camera) {
        return new HdCamera(sprimId);
    }
    if (typeId == HdPrimTypeTokens->material) {
        auto *material = new HdRetinaMaterial(sprimId);
        _param->materials[sprimId] = material;
        _param->Touch();
        return material;
    }
    if (typeId == HdPrimTypeTokens->distantLight || typeId == HdPrimTypeTokens->domeLight || typeId == HdPrimTypeTokens->rectLight ||
        typeId == HdPrimTypeTokens->diskLight || typeId == HdPrimTypeTokens->sphereLight || typeId == HdPrimTypeTokens->cylinderLight) {
        auto *light = new HdRetinaLight(sprimId, typeId);
        _param->lights.insert(light);
        _param->Touch();
        return light;
    }
    if (typeId == HdPrimTypeTokens->extComputation) {
        return new HdExtComputation(sprimId);
    }
    TF_CODING_ERROR("Unknown Sprim type %s", typeId.GetText());
    return nullptr;
}

HdSprim *HdRetinaRenderDelegate::CreateFallbackSprim(TfToken const &typeId)
{
    if (typeId == HdPrimTypeTokens->extComputation) {
        return new HdExtComputation(SdfPath::EmptyPath());
    }
    if (typeId == HdPrimTypeTokens->camera) {
        return new HdCamera(SdfPath::EmptyPath());
    }
    if (typeId == HdPrimTypeTokens->material) {
        return new HdRetinaMaterial(SdfPath::EmptyPath());
    }
    if (typeId == HdPrimTypeTokens->distantLight || typeId == HdPrimTypeTokens->domeLight || typeId == HdPrimTypeTokens->rectLight ||
        typeId == HdPrimTypeTokens->diskLight || typeId == HdPrimTypeTokens->sphereLight || typeId == HdPrimTypeTokens->cylinderLight) {
        return new HdRetinaLight(SdfPath::EmptyPath(), typeId);
    }
    TF_CODING_ERROR("Unknown Sprim type %s", typeId.GetText());
    return nullptr;
}

void HdRetinaRenderDelegate::DestroySprim(HdSprim *sPrim)
{
    if (!sPrim) {
        return;
    }
    // Fallback prims were never registered, so erasing by pointer is the safe test.
    for (auto it = _param->materials.begin(); it != _param->materials.end(); ++it) {
        if (static_cast<HdSprim *>(it->second) == sPrim) {
            _param->materials.erase(it);
            break;
        }
    }
    for (auto it = _param->lights.begin(); it != _param->lights.end(); ++it) {
        if (static_cast<HdSprim *>(*it) == sPrim) {
            _param->lights.erase(it);
            break;
        }
    }
    _param->Touch();
    delete sPrim;
}

HdBprim *HdRetinaRenderDelegate::CreateBprim(TfToken const &typeId, SdfPath const &bprimId)
{
    if (typeId == HdPrimTypeTokens->renderBuffer) {
        return new HdRetinaRenderBuffer(bprimId);
    }
    TF_CODING_ERROR("Unknown Bprim type %s", typeId.GetText());
    return nullptr;
}

HdBprim *HdRetinaRenderDelegate::CreateFallbackBprim(TfToken const &typeId)
{
    if (typeId == HdPrimTypeTokens->renderBuffer) {
        return new HdRetinaRenderBuffer(SdfPath::EmptyPath());
    }
    TF_CODING_ERROR("Unknown Bprim type %s", typeId.GetText());
    return nullptr;
}

void HdRetinaRenderDelegate::DestroyBprim(HdBprim *bPrim)
{
    delete bPrim;
}

void HdRetinaRenderDelegate::CommitResources(HdChangeTracker *)
{
}

TfTokenVector HdRetinaRenderDelegate::GetMaterialRenderContexts() const
{
#ifdef HDRETINA_MATERIALX
    // Asked for: a stage that carries both networks would otherwise change look, and each new network costs a shader build.
    if (TfGetenvBool("HDRETINA_MATERIALX", false)) {
        return {TfToken("mtlx")};
    }
#endif
    return {};
}

HdAovDescriptor HdRetinaRenderDelegate::GetDefaultAovDescriptor(TfToken const &name) const
{
    if (name == HdAovTokens->color) {
        return HdAovDescriptor(HdFormatFloat32Vec4, false, VtValue(GfVec4f(0.0f)));
    }
    if (name == HdAovTokens->normal) {
        return HdAovDescriptor(HdFormatFloat32Vec3, false, VtValue(GfVec3f(0.0f)));
    }
    if (name == HdAovTokens->depth) {
        return HdAovDescriptor(HdFormatFloat32, false, VtValue(1.0f));
    }
    if (name == HdAovTokens->primId || name == HdAovTokens->instanceId || name == HdAovTokens->elementId) {
        return HdAovDescriptor(HdFormatInt32, false, VtValue(-1));
    }
    return HdAovDescriptor();
}

PXR_NAMESPACE_CLOSE_SCOPE
