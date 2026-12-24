#ifndef HDRETINA_MESH_H
#define HDRETINA_MESH_H

#include "pxr/pxr.h"
#include "pxr/base/gf/matrix4d.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/imaging/hd/mesh.h"

#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

/// A mesh as the engine wants it: triangles with one normal and one uv per vertex.
/// Sync fills it from the scene delegate; the render pass reads it afterwards.
class HdRetinaMesh final : public HdMesh {
public:
    explicit HdRetinaMesh(SdfPath const &id);
    ~HdRetinaMesh() override = default;

    HdDirtyBits GetInitialDirtyBitsMask() const override;
    void Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam, HdDirtyBits *dirtyBits,
              TfToken const &reprToken) override;

    // Three floats per vertex, two per vertex (empty without uvs), three indices per triangle.
    std::vector<float> points;
    std::vector<float> normals;
    std::vector<float> uvs;
    std::vector<uint32_t> indices;
    /// Material of each triangle where geometry subsets bind their own; empty paths use the mesh's.
    std::vector<SdfPath> triangleMaterials;
    /// The face of the authored mesh each triangle came from.
    std::vector<int> triangleFaces;
    GfMatrix4d transform{1.0};
    GfVec3f displayColor{0.8f};
    bool hasDisplayColor = false;
    bool visible = true;

protected:
    HdDirtyBits _PropagateDirtyBits(HdDirtyBits bits) const override;
    void _InitRepr(TfToken const &reprToken, HdDirtyBits *dirtyBits) override;

private:
    void _Rebuild(HdSceneDelegate *sceneDelegate);
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif
