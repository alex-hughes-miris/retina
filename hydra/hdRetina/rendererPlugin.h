#ifndef HDRETINA_RENDERER_PLUGIN_H
#define HDRETINA_RENDERER_PLUGIN_H

#include "pxr/pxr.h"
#include "pxr/imaging/hd/rendererPlugin.h"

PXR_NAMESPACE_OPEN_SCOPE

class HdRetinaRendererPlugin final : public HdRendererPlugin {
public:
    HdRetinaRendererPlugin() = default;
    ~HdRetinaRendererPlugin() override = default;

    HdRenderDelegate *CreateRenderDelegate() override;
    HdRenderDelegate *CreateRenderDelegate(HdRenderSettingsMap const &settingsMap) override;
    void DeleteRenderDelegate(HdRenderDelegate *renderDelegate) override;
    bool IsSupported(HdRendererCreateArgs const &rendererCreateArgs, std::string *reasonWhyNot = nullptr) const override;

private:
    HdRetinaRendererPlugin(const HdRetinaRendererPlugin &) = delete;
    HdRetinaRendererPlugin &operator=(const HdRetinaRendererPlugin &) = delete;
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif
