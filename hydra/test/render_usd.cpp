// Renders a USD file through hdRetina without a window or OpenGL, and writes a PPM.
//
//   render_usd <stage> <out.ppm> [width height] [camera prim path]
//
// Without a camera path it uses the first camera of the stage or, if there is none, frames the stage.
// It goes through Hydra the way a host application does: plugin registry, render index, scene
// delegate, task, render pass. It exits non-zero if the image comes out empty, or if a pixel
// listed in <stage>.expect is off. Each line there is "u v r g b tolerance": a point of the image
// (u to the right, v down, both 0 to 1) and the sRGB colour, 0 to 1, that a 5x5 window around it must average.
#include "pxr/base/gf/camera.h"
#include "pxr/base/gf/frustum.h"
#include "pxr/base/gf/range3d.h"
#include "pxr/base/tf/token.h"
#include "pxr/imaging/cameraUtil/framing.h"
#include "pxr/imaging/hd/camera.h"
#include "pxr/imaging/hd/engine.h"
#include "pxr/imaging/hd/renderBuffer.h"
#include "pxr/imaging/hd/renderDelegate.h"
#include "pxr/imaging/hd/renderIndex.h"
#include "pxr/imaging/hd/renderPass.h"
#include "pxr/imaging/hd/renderPassState.h"
#include "pxr/imaging/hd/rendererPlugin.h"
#include "pxr/imaging/hd/rendererPluginRegistry.h"
#include "pxr/imaging/hd/rprimCollection.h"
#include "pxr/imaging/hd/task.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/usd/usd/prim.h"
#include "pxr/usd/usd/primRange.h"
#include "pxr/usd/usd/stage.h"
#include "pxr/usd/usdGeom/bboxCache.h"
#include "pxr/usd/usdGeom/camera.h"
#include "pxr/usd/usdGeom/metrics.h"
#include "pxr/usd/usdGeom/tokens.h"
#include "pxr/usd/usdGeom/xformCommonAPI.h"
#include "pxr/usdImaging/usdImaging/delegate.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <vector>
#include <memory>
#include <string>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

class DrawTask final : public HdTask {
public:
    DrawTask(HdRenderPassSharedPtr const &pass, HdRenderPassStateSharedPtr const &state)
        : HdTask(SdfPath::EmptyPath()), _pass(pass), _state(state)
    {
    }
    void Sync(HdSceneDelegate *, HdTaskContext *, HdDirtyBits *dirtyBits) override
    {
        _pass->Sync();
        *dirtyBits = HdChangeTracker::Clean;
    }
    void Prepare(HdTaskContext *, HdRenderIndex *renderIndex) override { _state->Prepare(renderIndex->GetResourceRegistry()); }
    void Execute(HdTaskContext *) override { _pass->Execute(_state, GetRenderTags()); }
    const TfTokenVector &GetRenderTags() const override
    {
        static const TfTokenVector tags = {HdRenderTagTokens->geometry};
        return tags;
    }

private:
    HdRenderPassSharedPtr _pass;
    HdRenderPassStateSharedPtr _state;
};

/// A camera in the session layer that sees the whole stage from a three-quarter view.
SdfPath FrameStage(UsdStageRefPtr const &stage, double aspect)
{
    const bool zUp = UsdGeomGetStageUpAxis(stage) == UsdGeomTokens->z;
    UsdGeomBBoxCache boxes(UsdTimeCode::Default(), {UsdGeomTokens->default_, UsdGeomTokens->render});
    const GfRange3d box = boxes.ComputeWorldBound(stage->GetPseudoRoot()).ComputeAlignedRange();
    const GfVec3d centre = box.IsEmpty() ? GfVec3d(0.0) : box.GetMidpoint();
    const double radius = box.IsEmpty() ? 1.0 : std::max(box.GetSize().GetLength() * 0.5, 1e-6);
    GfCamera camera;
    camera.SetPerspectiveFromAspectRatioAndFieldOfView(float(aspect), 35.0f, GfCamera::FOVVertical);
    const double distance = radius / std::sin(35.0 * 0.5 * M_PI / 180.0) * 1.1;
    const GfVec3d direction = (zUp ? GfVec3d(0.6, -0.7, 0.4) : GfVec3d(0.6, 0.4, 0.7)).GetNormalized();
    GfMatrix4d view;
    view.SetLookAt(centre + direction * distance, centre, zUp ? GfVec3d(0.0, 0.0, 1.0) : GfVec3d(0.0, 1.0, 0.0));
    camera.SetTransform(view.GetInverse());
    camera.SetClippingRange(GfRange1f(float(distance * 0.01), float(distance * 10.0)));
    stage->SetEditTarget(stage->GetSessionLayer());
    const SdfPath path("/hdRetinaTestCamera");
    UsdGeomCamera::Define(stage, path).SetFromCamera(camera, UsdTimeCode::Default());
    return path;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <stage> <out.ppm> [width height] [camera prim path]\n", argv[0]);
        return 2;
    }
    const int width = argc > 4 ? std::atoi(argv[3]) : 320;
    const int height = argc > 4 ? std::atoi(argv[4]) : 180;
    UsdStageRefPtr stage = UsdStage::Open(argv[1]);
    if (!stage || width <= 0 || height <= 0) {
        std::fprintf(stderr, "cannot open %s\n", argv[1]);
        return 1;
    }
    SdfPath cameraPath = argc > 5 ? SdfPath(argv[5]) : SdfPath();
    if (cameraPath.IsEmpty()) {
        for (UsdPrim const &prim : stage->Traverse()) {
            if (prim.IsA<UsdGeomCamera>()) {
                cameraPath = prim.GetPath();
                break;
            }
        }
    }
    if (cameraPath.IsEmpty()) {
        cameraPath = FrameStage(stage, double(width) / height);
    }

    HdRendererPlugin *plugin = HdRendererPluginRegistry::GetInstance().GetRendererPlugin(TfToken("HdRetinaRendererPlugin"));
    if (!plugin) {
        std::fprintf(stderr, "HdRetinaRendererPlugin is not registered: is PXR_PLUGINPATH_NAME set?\n");
        return 1;
    }
    HdRenderSettingsMap settings;
    settings[TfToken("retina:upAxis")] = VtValue(std::string(UsdGeomGetStageUpAxis(stage) == UsdGeomTokens->z ? "Z" : "Y"));
    settings[TfToken("retina:metersPerUnit")] = VtValue(UsdGeomGetStageMetersPerUnit(stage));
    if (const char *pole = std::getenv("HDRETINA_TEST_DOME_POLE")) {
        settings[TfToken("retina:domePole")] = VtValue(std::string(pole));
    }
    if (const char *tracer = std::getenv("HDRETINA_TEST_TRACER")) {
        settings[TfToken("retina:tracer")] = VtValue(std::string(tracer));
    }
    // A stage can ask for the hdCycles readings itself: customLayerData = { bool "retina:hdCyclesCompat" = 1 }.
    const VtDictionary layerData = stage->GetRootLayer()->GetCustomLayerData();
    const VtValue *asked = layerData.GetValueAtPath("retina:hdCyclesCompat", "\n");
    if (asked && asked->IsHolding<bool>()) {
        settings[TfToken("retina:hdCyclesCompat")] = VtValue(asked->UncheckedGet<bool>());
    }
    if (const char *compat = std::getenv("HDRETINA_TEST_COMPAT")) {
        settings[TfToken("retina:hdCyclesCompat")] = VtValue(std::atoi(compat) != 0);
    }
    if (const char *passes = std::getenv("HDRETINA_TEST_PASSES")) {
        settings[TfToken("retina:passes")] = VtValue(std::atoi(passes));
    }
    HdRenderDelegate *renderDelegate = plugin->CreateRenderDelegate(settings);
    int failed = 1;
    {
        std::unique_ptr<HdRenderIndex> index(HdRenderIndex::New(renderDelegate, HdDriverVector()));
        auto sceneDelegate = std::make_unique<UsdImagingDelegate>(index.get(), SdfPath::AbsoluteRootPath());
        sceneDelegate->Populate(stage->GetPseudoRoot());
        sceneDelegate->SetTime(UsdTimeCode::Default());

        const HdCamera *camera = static_cast<const HdCamera *>(index->GetSprim(HdPrimTypeTokens->camera, cameraPath));
        if (!camera) {
            std::fprintf(stderr, "no camera at %s\n", cameraPath.GetText());
            return 1;
        }
        std::unique_ptr<HdRenderBuffer> color(
            static_cast<HdRenderBuffer *>(renderDelegate->CreateBprim(HdPrimTypeTokens->renderBuffer, SdfPath("/colorBuffer"))));
        color->Allocate(GfVec3i(width, height, 1), HdFormatFloat32Vec4, false);

        HdRenderPassSharedPtr pass =
            renderDelegate->CreateRenderPass(index.get(), HdRprimCollection(HdTokens->geometry, HdReprSelector(HdReprTokens->smoothHull)));
        HdRenderPassStateSharedPtr state = renderDelegate->CreateRenderPassState();
        std::unique_ptr<HdRenderBuffer> depth(
            static_cast<HdRenderBuffer *>(renderDelegate->CreateBprim(HdPrimTypeTokens->renderBuffer, SdfPath("/depthBuffer"))));
        depth->Allocate(GfVec3i(width, height, 1), HdFormatFloat32, false);
        std::unique_ptr<HdRenderBuffer> primId(
            static_cast<HdRenderBuffer *>(renderDelegate->CreateBprim(HdPrimTypeTokens->renderBuffer, SdfPath("/primIdBuffer"))));
        primId->Allocate(GfVec3i(width, height, 1), HdFormatInt32, false);
        HdRenderPassAovBinding binding, depthBinding, primIdBinding;
        binding.aovName = HdAovTokens->color;
        binding.renderBuffer = color.get();
        depthBinding.aovName = HdAovTokens->depth;
        depthBinding.renderBuffer = depth.get();
        primIdBinding.aovName = HdAovTokens->primId;
        primIdBinding.renderBuffer = primId.get();
        state->SetAovBindings({binding, depthBinding, primIdBinding});
        state->SetCamera(camera);
        state->SetFraming(CameraUtilFraming(GfRect2i(GfVec2i(0, 0), width, height)));
        state->SetOverrideWindowPolicy(CameraUtilFit);

        HdEngine engine;
        HdTaskSharedPtrVector tasks = {std::make_shared<DrawTask>(pass, state)};
        int passes = 0;
        // The first pass also syncs the scene and builds the engine, so it is timed apart.
        const auto begun = std::chrono::steady_clock::now();
        auto first = begun;
        do {
            engine.Execute(index.get(), &tasks);
            if (++passes == 1) {
                first = std::chrono::steady_clock::now();
            }
        } while (!pass->IsConverged() && passes < 100000);
        const auto done = std::chrono::steady_clock::now();
        std::printf("timing: first render (sync, build, 1 pass) %.2f s, %d more renders %.2f s\n",
                    std::chrono::duration<double>(first - begun).count(), passes - 1,
                    std::chrono::duration<double>(done - first).count());
        if (const char *linear = std::getenv("HDRETINA_TEST_PFM")) {
            // Linear light, as the colour buffer holds it: PFM rows run bottom-up, like the buffer.
            if (FILE *pfm = std::fopen(linear, "wb")) {
                std::fprintf(pfm, "PF\n%d %d\n-1.0\n", width, height);
                const float *raw = static_cast<const float *>(color->Map());
                for (size_t i = 0; i < size_t(width) * height; ++i) {
                    std::fwrite(raw + i * 4, sizeof(float), 3, pfm);
                }
                color->Unmap();
                std::fclose(pfm);
            }
        }

        const float *pixels = static_cast<const float *>(color->Map());
        FILE *f = std::fopen(argv[2], "wb");
        if (!f) {
            std::perror(argv[2]);
            return 1;
        }
        std::fprintf(f, "P6\n%d %d\n255\n", width, height);
        std::vector<float> srgb(size_t(width) * height * 3);
        double sum = 0.0;
        for (int y = height - 1; y >= 0; --y) {
            for (int x = 0; x < width; ++x) {
                const float *p = pixels + (size_t(y) * width + x) * 4;
                unsigned char rgb[3];
                for (int c = 0; c < 3; ++c) {
                    sum += p[c];
                    // Plain sRGB curve: the buffer is linear light.
                    const float v = std::clamp(p[c], 0.0f, 1.0f);
                    const float s = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
                    rgb[c] = static_cast<unsigned char>(std::lround(s * 255.0f));
                    srgb[(size_t(height - 1 - y) * width + x) * 3 + c] = s;
                }
                std::fwrite(rgb, 1, 3, f);
            }
        }
        std::fclose(f);
        color->Unmap();
        depth->Unmap();
        primId->Unmap();
        const double mean = sum / (double(width) * height * 3);
        std::printf("%dx%d, %d renders, mean linear light %.4f\n", width, height, passes, mean);
        failed = mean > 0.0 ? 0 : 1;

        // Depth and ids: where a prim is seen the depth must lie strictly between the planes, and where
        // nothing is seen it must be the far plane. The prim under the centre is printed for the .expect file.
        const float *z = static_cast<const float *>(depth->Map());
        const int32_t *ids = static_cast<const int32_t *>(primId->Map());
        size_t seen = 0, wrong = 0;
        for (size_t i = 0; i < size_t(width) * height; ++i) {
            const bool hit = ids[i] >= 0;
            seen += hit;
            wrong += hit ? !(z[i] > 0.0f && z[i] < 1.0f) : z[i] != 1.0f;
        }
        auto primAt = [&](double u, double v) {
            const int x = std::clamp(int(u * width), 0, width - 1), y = std::clamp(int(v * height), 0, height - 1);
            const int32_t id = ids[size_t(height - 1 - y) * width + x];
            return id >= 0 ? index->GetRprimPathFromPrimId(id) : SdfPath();
        };
        std::printf("%zu pixels see a prim, %zu with a depth that does not fit; centre: %s\n", seen, wrong,
                    primAt(0.5, 0.5).GetText());
        if (seen == 0 || wrong != 0) {
            failed = 1;
        }

        std::ifstream expect(std::string(argv[1]) + ".expect");
        std::string line;
        int checked = 0;
        while (std::getline(expect, line)) {
            std::istringstream in(line);
            double u, v, want[3], tolerance;
            // "prim u v /path": the prim that must be under that point ("-" for none).
            if (line.rfind("prim ", 0) == 0) {
                std::string word, path;
                if (in >> word >> u >> v >> path) {
                    ++checked;
                    const SdfPath got = primAt(u, v);
                    if (got != (path == "-" ? SdfPath() : SdfPath(path))) {
                        std::fprintf(stderr, "prim at (%.2f, %.2f): wanted %s, got %s\n", u, v, path.c_str(), got.GetText());
                        failed = 1;
                    }
                }
                continue;
            }
            if (line.empty() || line[0] == '#' || !(in >> u >> v >> want[0] >> want[1] >> want[2] >> tolerance)) {
                continue;
            }
            const int cx = std::clamp(int(u * width), 2, width - 3), cy = std::clamp(int(v * height), 2, height - 3);
            double got[3] = {0.0, 0.0, 0.0};
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    for (int c = 0; c < 3; ++c) {
                        got[c] += srgb[(size_t(cy + dy) * width + cx + dx) * 3 + c] / 25.0;
                    }
                }
            }
            ++checked;
            for (int c = 0; c < 3; ++c) {
                if (std::abs(got[c] - want[c]) > tolerance) {
                    std::fprintf(stderr, "pixel (%.2f, %.2f): wanted %.2f %.2f %.2f, got %.2f %.2f %.2f\n", u, v, want[0], want[1],
                                 want[2], got[0], got[1], got[2]);
                    failed = 1;
                    break;
                }
            }
        }
        if (checked > 0) {
            std::printf("%d pixels checked: %s\n", checked, failed ? "FAILED" : "ok");
        }
    }
    plugin->DeleteRenderDelegate(renderDelegate);
    return failed;
}
