// What the prims share with the render pass: who is in the scene and whether it changed.
#ifndef HDRETINA_SCENE_H
#define HDRETINA_SCENE_H

#include "pxr/pxr.h"
#include "pxr/imaging/hd/renderDelegate.h"
#include "pxr/usd/sdf/path.h"

#include <atomic>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

PXR_NAMESPACE_OPEN_SCOPE

class HdRetinaMesh;
class HdRetinaMaterial;
class HdRetinaLight;

/// Prims register here when the delegate creates them (single thread) and bump `version`
/// when a Sync changes what the engine must hold. The render pass reads everything inside
/// Execute, after all Syncs have finished.
class HdRetinaRenderParam final : public HdRenderParam {
public:
    std::unordered_set<HdRetinaMesh *> meshes;
    std::unordered_map<SdfPath, HdRetinaMaterial *, SdfPath::Hash> materials;
    std::unordered_set<HdRetinaLight *> lights;
    std::atomic<int> version{0};
    std::atomic<int> settingsVersion{0};

    void Touch() { ++version; }
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif
