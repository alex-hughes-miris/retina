#ifndef HDRETINA_RENDER_DELEGATE_H
#define HDRETINA_RENDER_DELEGATE_H

#include "pxr/pxr.h"
#include "pxr/imaging/hd/renderDelegate.h"
#include "pxr/base/tf/staticTokens.h"

#include <memory>

PXR_NAMESPACE_OPEN_SCOPE

class HdRetinaRenderParam;

#define HDRETINA_RENDER_SETTINGS_TOKENS        \
    ((samplesPerPass, "retina:samplesPerPass")) \
    ((passes, "retina:passes"))                 \
    ((bounces, "retina:bounces"))               \
    ((upAxis, "retina:upAxis"))                 \
    ((metersPerUnit, "retina:metersPerUnit"))   \
    ((maxTextureSize, "retina:maxTextureSize"))   \
    ((domePole, "retina:domePole"))               \
    ((tracer, "retina:tracer"))                   \
    ((exact, "retina:exact"))                     \

TF_DECLARE_PUBLIC_TOKENS(HdRetinaRenderSettingsTokens, , HDRETINA_RENDER_SETTINGS_TOKENS);

/// Hydra front of the Retina path tracer. Prims only record what the scene delegate says;
/// the render pass hands it all to the engine (libretina) when it executes.
class HdRetinaRenderDelegate final : public HdRenderDelegate {
public:
    HdRetinaRenderDelegate();
    explicit HdRetinaRenderDelegate(HdRenderSettingsMap const &settingsMap);
    ~HdRetinaRenderDelegate() override;

    HdRenderParam *GetRenderParam() const override;
    const TfTokenVector &GetSupportedRprimTypes() const override;
    const TfTokenVector &GetSupportedSprimTypes() const override;
    const TfTokenVector &GetSupportedBprimTypes() const override;
    HdResourceRegistrySharedPtr GetResourceRegistry() const override;
    HdRenderSettingDescriptorList GetRenderSettingDescriptors() const override;
    void SetRenderSetting(TfToken const &key, VtValue const &value) override;

    HdRenderPassSharedPtr CreateRenderPass(HdRenderIndex *index, HdRprimCollection const &collection) override;
    HdInstancer *CreateInstancer(HdSceneDelegate *delegate, SdfPath const &id) override;
    void DestroyInstancer(HdInstancer *instancer) override;
    HdRprim *CreateRprim(TfToken const &typeId, SdfPath const &rprimId) override;
    void DestroyRprim(HdRprim *rPrim) override;
    HdSprim *CreateSprim(TfToken const &typeId, SdfPath const &sprimId) override;
    HdSprim *CreateFallbackSprim(TfToken const &typeId) override;
    void DestroySprim(HdSprim *sPrim) override;
    HdBprim *CreateBprim(TfToken const &typeId, SdfPath const &bprimId) override;
    HdBprim *CreateFallbackBprim(TfToken const &typeId) override;
    void DestroyBprim(HdBprim *bPrim) override;
    void CommitResources(HdChangeTracker *tracker) override;
    TfToken GetMaterialBindingPurpose() const override { return HdTokens->full; }
    TfTokenVector GetMaterialRenderContexts() const override;
    HdAovDescriptor GetDefaultAovDescriptor(TfToken const &name) const override;

private:
    void _Initialize();

    std::unique_ptr<HdRetinaRenderParam> _param;
    HdResourceRegistrySharedPtr _resourceRegistry;
    HdRenderSettingDescriptorList _settingDescriptors;
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif
