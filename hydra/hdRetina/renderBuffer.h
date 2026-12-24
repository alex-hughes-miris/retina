#ifndef HDRETINA_RENDER_BUFFER_H
#define HDRETINA_RENDER_BUFFER_H

#include "pxr/pxr.h"
#include "pxr/imaging/hd/renderBuffer.h"

#include <atomic>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

/// Pixels in ordinary memory. Hydra's first row is the bottom of the image.
class HdRetinaRenderBuffer final : public HdRenderBuffer {
public:
    explicit HdRetinaRenderBuffer(SdfPath const &id);
    ~HdRetinaRenderBuffer() override = default;

    bool Allocate(GfVec3i const &dimensions, HdFormat format, bool multiSampled) override;
    unsigned int GetWidth() const override { return _width; }
    unsigned int GetHeight() const override { return _height; }
    unsigned int GetDepth() const override { return 1; }
    HdFormat GetFormat() const override { return _format; }
    bool IsMultiSampled() const override { return false; }
    void *Map() override;
    void Unmap() override;
    bool IsMapped() const override { return _mappers.load() != 0; }
    void Resolve() override {}
    bool IsConverged() const override { return _converged.load(); }
    void SetConverged(bool converged) { _converged.store(converged); }

    /// Fills the buffer from `channels` floats per pixel whose first row is the top of the image,
    /// scaled by `scale`. A fourth component, where the format has one, is set to 1.
    void Write(const float *topDown, unsigned int width, unsigned int height, int channels, float scale);
    /// The same for a buffer of one 32-bit integer per pixel.
    void WriteInt(const int32_t *topDown, unsigned int width, unsigned int height);

private:
    void _Deallocate() override;

    unsigned int _width = 0;
    unsigned int _height = 0;
    HdFormat _format = HdFormatInvalid;
    std::vector<uint8_t> _data;
    std::atomic<int> _mappers{0};
    std::atomic<bool> _converged{false};
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif
