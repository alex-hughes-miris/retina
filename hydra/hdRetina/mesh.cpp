#include "mesh.h"
#include "material.h"
#include "scene.h"

#include "pxr/base/gf/vec2f.h"
#include "pxr/base/gf/vec3i.h"
#include "pxr/imaging/hd/extComputationUtils.h"
#include "pxr/imaging/hd/meshUtil.h"
#include "pxr/imaging/hd/renderIndex.h"
#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/hd/vtBufferSource.h"

PXR_NAMESPACE_OPEN_SCOPE

TF_DEFINE_PRIVATE_TOKENS(_tokens, (st));

HdRetinaMesh::HdRetinaMesh(SdfPath const &id) : HdMesh(id)
{
}

HdDirtyBits HdRetinaMesh::GetInitialDirtyBitsMask() const
{
    return HdChangeTracker::Clean | HdChangeTracker::InitRepr | HdChangeTracker::DirtyPoints | HdChangeTracker::DirtyTopology
        | HdChangeTracker::DirtyTransform | HdChangeTracker::DirtyVisibility | HdChangeTracker::DirtyPrimvar
        | HdChangeTracker::DirtyNormals | HdChangeTracker::DirtyMaterialId | HdChangeTracker::DirtyDoubleSided;
}

HdDirtyBits HdRetinaMesh::_PropagateDirtyBits(HdDirtyBits bits) const
{
    return bits;
}

void HdRetinaMesh::_InitRepr(TfToken const &, HdDirtyBits *)
{
}

void HdRetinaMesh::Sync(HdSceneDelegate *sceneDelegate, HdRenderParam *renderParam, HdDirtyBits *dirtyBits, TfToken const &)
{
    SdfPath const &id = GetId();
    if (*dirtyBits & HdChangeTracker::DirtyVisibility) {
        _UpdateVisibility(sceneDelegate, dirtyBits);
        visible = IsVisible();
    }
    if (*dirtyBits & HdChangeTracker::DirtyMaterialId) {
        SetMaterialId(sceneDelegate->GetMaterialId(id));
    }
    if (*dirtyBits & HdChangeTracker::DirtyTransform) {
        transform = sceneDelegate->GetTransform(id);
    }
    if (*dirtyBits & (HdChangeTracker::DirtyPoints | HdChangeTracker::DirtyTopology | HdChangeTracker::DirtyPrimvar
                      | HdChangeTracker::DirtyNormals)) {
        _Rebuild(sceneDelegate);
    }
    static_cast<HdRetinaRenderParam *>(renderParam)->Touch();
    *dirtyBits &= ~HdChangeTracker::AllSceneDirtyBits;
}

namespace {

struct Primvar {
    VtValue value;
    HdInterpolation interpolation = HdInterpolationConstant;
    bool found = false;
};

const HdInterpolation all[] = {
    HdInterpolationConstant, HdInterpolationUniform, HdInterpolationVarying, HdInterpolationVertex, HdInterpolationFaceVarying,
};

/// A primvar that a computation produces, such as the points of a skinned mesh. Empty when `name` is not one.
VtValue Computed(HdSceneDelegate *sceneDelegate, SdfPath const &id, TfToken const &name)
{
    for (HdInterpolation interpolation : all) {
        HdExtComputationPrimvarDescriptorVector wanted;
        for (HdExtComputationPrimvarDescriptor const &pv : sceneDelegate->GetExtComputationPrimvarDescriptors(id, interpolation)) {
            if (pv.name == name) {
                wanted.push_back(pv);
            }
        }
        if (!wanted.empty()) {
            const HdExtComputationUtils::ValueStore values = HdExtComputationUtils::GetComputedPrimvarValues(wanted, sceneDelegate);
            auto it = values.find(name);
            if (it != values.end()) {
                return it->second;
            }
        }
    }
    return VtValue();
}

/// The first texture coordinate set of the mesh, for materials that do not name one it has.
Primvar AnyUvs(HdSceneDelegate *sceneDelegate, SdfPath const &id)
{
    for (HdInterpolation interpolation : {HdInterpolationFaceVarying, HdInterpolationVertex, HdInterpolationVarying}) {
        for (HdPrimvarDescriptor const &pv : sceneDelegate->GetPrimvarDescriptors(id, interpolation)) {
            if (pv.role == HdPrimvarRoleTokens->textureCoordinate) {
                return Primvar{sceneDelegate->Get(id, pv.name), interpolation, true};
            }
        }
    }
    return Primvar{};
}

Primvar FindPrimvar(HdSceneDelegate *sceneDelegate, SdfPath const &id, TfToken const &name)
{
    for (HdInterpolation interpolation : all) {
        for (HdPrimvarDescriptor const &pv : sceneDelegate->GetPrimvarDescriptors(id, interpolation)) {
            if (pv.name == name) {
                return Primvar{sceneDelegate->Get(id, name), interpolation, true};
            }
        }
    }
    return Primvar{};
}

/// One value per triangle corner out of a face-varying primvar.
template <typename T>
bool TriangulateFaceVarying(HdMeshUtil const &util, VtArray<T> const &values, HdType type, VtArray<T> *out)
{
    VtValue result;
    const HdMeshComputationResult done = util.ComputeTriangulatedFaceVaryingPrimvar(values.cdata(), int(values.size()), type, &result);
    if (done == HdMeshComputationResult::Unchanged) {
        // A mesh of triangles only needs no work: its corners are already the triangles' corners.
        *out = values;
        return true;
    }
    if (done != HdMeshComputationResult::Success || !result.IsHolding<VtArray<T>>()) {
        return false;
    }
    *out = result.UncheckedGet<VtArray<T>>();
    return true;
}

} // namespace

void HdRetinaMesh::_Rebuild(HdSceneDelegate *sceneDelegate)
{
    SdfPath const &id = GetId();
    points.clear();
    normals.clear();
    uvs.clear();
    indices.clear();
    triangleMaterials.clear();
    triangleFaces.clear();

    // A skinned mesh has its points computed; any other holds them.
    VtValue pointsValue = Computed(sceneDelegate, id, HdTokens->points);
    if (pointsValue.IsEmpty()) {
        pointsValue = sceneDelegate->Get(id, HdTokens->points);
    }
    if (!pointsValue.IsHolding<VtVec3fArray>()) {
        return;
    }
    const VtVec3fArray p = pointsValue.UncheckedGet<VtVec3fArray>();
    const HdMeshTopology topology = GetMeshTopology(sceneDelegate);
    const HdMeshUtil util(&topology, id);
    VtVec3iArray triangles;
    VtIntArray primitiveParams;
    util.ComputeTriangleIndices(&triangles, &primitiveParams);
    if (triangles.empty() || p.empty()) {
        return;
    }
    for (GfVec3i const &t : triangles) {
        for (int k = 0; k < 3; ++k) {
            if (t[k] < 0 || size_t(t[k]) >= p.size()) {
                TF_WARN("hdRetina: %s has a face that points past its vertices; the mesh is skipped", id.GetText());
                return;
            }
        }
    }
    const size_t nt = triangles.size();
    const bool flip = topology.GetOrientation() == HdTokens->leftHanded;

    // Normals and uvs: per point, or per triangle corner when they are face-varying.
    VtVec3fArray pointNormals, cornerNormals;
    Primvar n = FindPrimvar(sceneDelegate, id, HdTokens->normals);
    if (n.found && n.value.IsHolding<VtVec3fArray>()) {
        const VtVec3fArray v = n.value.UncheckedGet<VtVec3fArray>();
        if ((n.interpolation == HdInterpolationVertex || n.interpolation == HdInterpolationVarying) && v.size() == p.size()) {
            pointNormals = v;
        } else if (n.interpolation == HdInterpolationFaceVarying) {
            TriangulateFaceVarying(util, v, HdTypeFloatVec3, &cornerNormals);
        }
    }
    VtVec2fArray pointUvs, cornerUvs;
    // Materials say which coordinate set their textures read; the mesh's own material speaks first.
    TfToken stName = _tokens->st;
    {
        HdRenderIndex &index = sceneDelegate->GetRenderIndex();
        SdfPathVector bound = {GetMaterialId()};
        for (HdGeomSubset const &subset : topology.GetGeomSubsets()) {
            bound.push_back(subset.materialId);
        }
        for (SdfPath const &path : bound) {
            const HdSprim *sprim = path.IsEmpty() ? nullptr : index.GetSprim(HdPrimTypeTokens->material, path);
            const HdRetinaMaterial *material = dynamic_cast<const HdRetinaMaterial *>(sprim);
            if (material && !material->surface.stName.empty()) {
                stName = TfToken(material->surface.stName);
                break;
            }
        }
    }
    Primvar st = FindPrimvar(sceneDelegate, id, stName);
    if (!st.found) {
        st = AnyUvs(sceneDelegate, id);
    }
    if (st.found && st.value.IsHolding<VtVec2fArray>()) {
        const VtVec2fArray v = st.value.UncheckedGet<VtVec2fArray>();
        if ((st.interpolation == HdInterpolationVertex || st.interpolation == HdInterpolationVarying) && v.size() == p.size()) {
            pointUvs = v;
        } else if (st.interpolation == HdInterpolationFaceVarying) {
            TriangulateFaceVarying(util, v, HdTypeFloatVec2, &cornerUvs);
        }
    }
    if (cornerNormals.size() != nt * 3) {
        cornerNormals.clear();
    }
    if (cornerUvs.size() != nt * 3) {
        cornerUvs.clear();
    }
    if (pointNormals.empty() && cornerNormals.empty()) {
        // Smooth normals: every triangle adds its area-weighted normal to its three points.
        pointNormals.assign(p.size(), GfVec3f(0.0f));
        for (GfVec3i const &t : triangles) {
            GfVec3f c = GfCross(p[t[1]] - p[t[0]], p[t[2]] - p[t[0]]);
            if (flip) {
                c = -c;
            }
            for (int k = 0; k < 3; ++k) {
                pointNormals[t[k]] += c;
            }
        }
        for (GfVec3f &v : pointNormals) {
            const float l = v.GetLength();
            v = l > 0.0f ? v / l : GfVec3f(0.0f, 1.0f, 0.0f);
        }
    }

    const bool split = !cornerNormals.empty() || !cornerUvs.empty();
    const bool withUvs = !pointUvs.empty() || !cornerUvs.empty();
    auto push = [&](int point, size_t corner) {
        GfVec3f const &q = p[point];
        const GfVec3f nn = !cornerNormals.empty() ? cornerNormals[corner] : pointNormals[point];
        points.insert(points.end(), {q[0], q[1], q[2]});
        normals.insert(normals.end(), {nn[0], nn[1], nn[2]});
        if (withUvs) {
            const GfVec2f uv = !cornerUvs.empty() ? cornerUvs[corner] : pointUvs[point];
            // USD puts v = 0 at the bottom row of an image; the engine, at the top.
            uvs.insert(uvs.end(), {uv[0], 1.0f - uv[1]});
        }
    };
    if (split) {
        for (size_t t = 0; t < nt; ++t) {
            for (int k = 0; k < 3; ++k) {
                push(triangles[t][k], t * 3 + k);
            }
            const uint32_t b = uint32_t(t * 3);
            indices.insert(indices.end(), {b, flip ? b + 2 : b + 1, flip ? b + 1 : b + 2});
        }
    } else {
        for (size_t i = 0; i < p.size(); ++i) {
            push(int(i), 0);
        }
        for (GfVec3i const &t : triangles) {
            indices.insert(indices.end(), {uint32_t(t[0]), uint32_t(flip ? t[2] : t[1]), uint32_t(flip ? t[1] : t[2])});
        }
    }

    if (primitiveParams.size() == nt) {
        triangleFaces.resize(nt);
        for (size_t t = 0; t < nt; ++t) {
            triangleFaces[t] = HdMeshUtil::DecodeFaceIndexFromCoarseFaceParam(primitiveParams[t]);
        }
    }

    // Geometry subsets that bind a material of their own.
    HdGeomSubsets const &subsets = topology.GetGeomSubsets();
    if (!subsets.empty()) {
        std::vector<SdfPath> faceMaterials(topology.GetNumFaces());
        bool any = false;
        for (HdGeomSubset const &subset : subsets) {
            if (subset.type != HdGeomSubset::TypeFaceSet || subset.materialId.IsEmpty()) {
                continue;
            }
            for (int face : subset.indices) {
                if (face >= 0 && size_t(face) < faceMaterials.size()) {
                    faceMaterials[face] = subset.materialId;
                    any = true;
                }
            }
        }
        if (any && primitiveParams.size() == nt) {
            triangleMaterials.resize(nt);
            for (size_t t = 0; t < nt; ++t) {
                const int face = HdMeshUtil::DecodeFaceIndexFromCoarseFaceParam(primitiveParams[t]);
                if (face >= 0 && size_t(face) < faceMaterials.size()) {
                    triangleMaterials[t] = faceMaterials[face];
                }
            }
        }
    }

    hasDisplayColor = false;
    Primvar color = FindPrimvar(sceneDelegate, id, HdTokens->displayColor);
    if (color.found && color.value.IsHolding<VtVec3fArray>() && !color.value.UncheckedGet<VtVec3fArray>().empty()) {
        // One colour per mesh for now: the engine's vertex colours need its patterned materials.
        displayColor = color.value.UncheckedGet<VtVec3fArray>()[0];
        hasDisplayColor = true;
    }
}

PXR_NAMESPACE_CLOSE_SCOPE
