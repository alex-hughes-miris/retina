#ifndef HDRETINA_MATERIALX_H
#define HDRETINA_MATERIALX_H

#include "pxr/pxr.h"
#include "pxr/usd/sdf/path.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

/// A MaterialX network as a material carries it: the document and the shader node its surface ends in.
struct HdRetinaMtlxDocument {
    std::string xml;
    std::string node;
    /// The primvar the mesh gives the engine as texture coordinates for this material; empty for the usual st.
    std::string uv;
};

/// What the engine is given for a material that runs a generated program.
struct HdRetinaMtlxProgram {
    /// Number of the program in the set of shaders, counted from 1.
    uint32_t program = 0;
    /// Its numbers, in the order the program reads them.
    std::vector<float> values;
    /// Its image files, in the order the program reads them; empty for one the document leaves unset.
    std::vector<std::string> images;
};

/// The shaders made for the MaterialX networks of one scene.
struct HdRetinaMtlxSet {
    /// Folder for retina_open. Empty when the scene has no such network, or none could be built.
    std::string shaders;
    /// Folder for the engine's pipeline cache of this set, so that changing set does not throw the last one away.
    std::string pipelines;
    std::map<SdfPath, HdRetinaMtlxProgram> programs;
};

/// Makes, or finds already made, the shaders that run these networks. The engine's shaders are compiled with the code
/// MaterialX generates for them, which takes from seconds to minutes, so each distinct set of documents is kept in a folder
/// under HDRETINA_MATERIALX_CACHE. HDRETINA_MATERIALX_BUILDER names the command that fills that folder: it reads specs.txt
/// there (a document and its shader node on each line) and writes gen/programs.json, gen/inputs_<program>.f32 and
/// shaders.txt, the folder of the compiled shaders.
/// A network that cannot be made is left out, with a warning; the caller draws it as a plain surface.
HdRetinaMtlxSet HdRetinaBuildMtlxSet(std::map<SdfPath, HdRetinaMtlxDocument> const &documents);

PXR_NAMESPACE_CLOSE_SCOPE

#endif
