#ifndef HDRETINA_RENDER_PASS_H
#define HDRETINA_RENDER_PASS_H

#include "pxr/pxr.h"
#include "pxr/base/gf/matrix4d.h"
#include "pxr/imaging/hd/renderPass.h"

#include <cstdint>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

class HdRetinaRenderDelegate;
class HdRetinaRenderParam;
class HdRetinaRenderBuffer;

/// Owns the engine. Each Execute traces one more pass and averages it into the colour buffer,
/// so the picture refines until the configured number of passes is reached.
class HdRetinaRenderPass final : public HdRenderPass {
public:
    HdRetinaRenderPass(HdRenderIndex *index, HdRprimCollection const &collection, HdRetinaRenderDelegate *delegate,
                       HdRetinaRenderParam *param);
    ~HdRetinaRenderPass() override;

    bool IsConverged() const override { return _converged; }

protected:
    void _Execute(HdRenderPassStateSharedPtr const &renderPassState, TfTokenVector const &renderTags) override;
    void _MarkCollectionDirty() override {}

private:
    bool _Build(unsigned int width, unsigned int height);
    void _Close();
    bool _Check(int32_t code, const char *what);
    void _WriteFirstHit(HdRetinaRenderBuffer *depth, HdRetinaRenderBuffer *primId, HdRetinaRenderBuffer *instanceId,
                        HdRetinaRenderBuffer *elementId);

    HdRetinaRenderDelegate *_delegate;
    HdRetinaRenderParam *_param;
    uint64_t _engine = 0;
    bool _open = false;
    /// The scene failed to open: wait for it to change before trying again.
    bool _broken = false;
    int _sceneVersion = -1;
    int _settingsVersion = -1;
    unsigned int _width = 0;
    unsigned int _height = 0;
    GfMatrix4d _view{0.0};
    GfMatrix4d _projection{0.0};
    /// Passes traced so far, and how many engine renders that took. A render traces several passes at once
    /// (see _Execute), so the picture is read back from the GPU a few times, not once per pass.
    int _passes = 0;
    int _renders = 0;
    int _targetPasses = 16;
    int _samples = 4;
    /// Seconds spent tracing, reading the picture back and averaging it, for HDRETINA_TIMING.
    double _spent[3] = {0.0, 0.0, 0.0};
    int _bounces = 6;
    bool _converged = false;
    std::vector<double> _sum;
    std::vector<float> _plane;
    std::vector<float> _average;
    std::vector<float> _normal;
    /// Stage space to the engine's metres with +Y up.
    GfMatrix4d _toEngine{1.0};
    double _metres = 1.0;
    /// Hydra's prim id and the triangle-to-face table of each engine object, in the engine's order.
    std::vector<int32_t> _objectPrimIds;
    std::vector<const std::vector<int> *> _objectFaces;
    bool _firstHitRead = false;
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif
