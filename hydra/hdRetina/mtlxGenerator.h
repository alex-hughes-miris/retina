#ifndef HDRETINA_MTLX_GENERATOR_H
#define HDRETINA_MTLX_GENERATOR_H

// MaterialX graphs as one GLSL file that Retina's tracer includes when it is compiled with -DMTLX.
// The node code is MaterialX's own (its Vulkan GLSL generator); this rehosts it: uniforms read the material's
// numbers, geometry inputs read Retina's hit record, image samplers read Retina's images.
// It uses MaterialX and the standard library only, so that the command-line tool materialx/gen_retina.cpp
// can be built from it without OpenUSD.

#include <MaterialXCore/Document.h>
#include <MaterialXFormat/File.h>

#include <set>
#include <string>
#include <vector>

namespace hdRetinaMtlx {

/// One graph to make a program of: the element (an output, or a surface shader node) of a document.
struct Spec {
    /// Where the document was read from; names the program in comments and in programs.json.
    std::string path;
    std::string element;
    /// The document, without the standard libraries. When null it is read from `path`.
    MaterialX::DocumentPtr document;
};

struct Options {
    /// Where MaterialX's libraries/ folder is.
    MaterialX::FileSearchPath search;
    /// The standard libraries, when the caller has them loaded already; else they are read from libraries/ in `search`.
    MaterialX::ConstDocumentPtr libraries;
    /// Inputs as constants in the code: fastest to draw, and a new shader for every change of a value.
    bool bake = false;
    /// Cut each surface node at its light loop: a hit prepares it once, on a frame made on the surface's own normal, and
    /// each light runs only the BSDFs that count, those of standard surfaces in a form that shares what they have in
    /// common. The response is the same number. Off, every light runs the surface as MaterialX wrote it.
    bool lobes = true;
    /// With `lobes`: an input of a surface that is zero in every material there is becomes a constant in the code, so a BSDF
    /// it turns off (sheen, coat, subsurface, thin film, anisotropy) costs nothing. The code then depends on which inputs
    /// are zero: only for a caller that generates again when a material's values change, as hdRetina does.
    bool fold = false;
    /// With `lobes`: the engine picks its directions with its own layers, and these are told what the surface is like
    /// (colour, metal, roughness, index of refraction, coat) from the values of the network at the hit. The picture
    /// converges to the same thing without; it takes several times the passes.
    bool hints = true;
    /// Kinds of environment block to leave in a surface (INDIRECT, TRANSMISSION). Retina traces those rays itself.
    std::vector<std::string> keep;
    /// The primvars that are Retina's texture coordinates.
    std::vector<std::string> uvNames = {"st"};
    /// The unit that values which carry a distance unit are converted to.
    std::string distanceUnit = "meter";
};

struct Image {
    std::string name, file, path;
    int bordes = 0;
    int index = 0;
    std::string slot;
};

struct Input {
    std::string name, path, type;
    size_t offset = 0, size = 0;
};

struct Geomprop {
    std::string name, type;
    bool supplied = false;
};

struct Program {
    /// Counted from 1: what RETINA_MATERIAL_PROGRAM holds.
    unsigned program = 0;
    std::string file, element;
    /// Why it was not generated; empty when it was.
    std::string skipped, error;
    std::string kind, type;
    /// The surface node its code was split at, if it was.
    std::string node;
    /// Its surface has a coat the engine is told to sample (Options.hints): the engine only does with a material that has one.
    bool coat = false;
    /// Its surface is not opaque everywhere: the engine must ask mtlx_opacidad at each crossing (an alpha mode on its material).
    bool opacity = false;
    /// Its surface lets light in to come out elsewhere, which the engine walks (Options.hints): only with a material that says so.
    bool subsurface = false;
    /// The inputs that have the value their node gives them when a document is silent. For the generator's own use.
    std::set<std::string> standard;
    /// The program whose code it runs, when its own would be the same; 0 otherwise.
    unsigned sameAs = 0;
    /// It reads words of its material, so the material must have been given them (retina_set_material_inputs).
    bool reads = false;
    std::vector<Image> images;
    std::vector<std::string> needs;
    std::vector<Input> inputs;
    /// The numbers the document gives its inputs, in the order the program reads them.
    std::vector<double> defaults;
    std::vector<Geomprop> geomprops;
};

struct Result {
    std::string glsl;
    std::vector<Program> programs;
    /// A few lines for a person: how many were not generated, what was stripped, how many kinds of surface.
    std::string summary;
};

Result Generate(std::vector<Spec> const &specs, Options const &options);

/// programs.json: what each program is, and the inputs and images a host gives it.
std::string ProgramsJson(std::vector<Program> const &programs);

/// Writes mtlx_gen.glsl, programs.json and inputs_<program>.f32 into the folder. False if a file could not be written.
bool Write(Result const &result, std::string const &folder);

} // namespace hdRetinaMtlx

#endif
