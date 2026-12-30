// gen_retina <output folder> <file.mtlx::element>... | @<file of those>
// Writes mtlx_gen.glsl, programs.json and inputs_<n>.f32 with the generator the delegate uses.
// MATERIALX_ROOT names the folder that holds MaterialX's libraries/ (default: the one MaterialX finds for itself);
// MX_BAKE (any value) writes the documents' values into the code, MX_KEEP lists blocks of a surface to keep
// (environment, transmission), MX_UV names the geometric properties that are texture coordinates,
// MX_DISTANCE_UNIT is the scene's unit and MX_LOBES=0 leaves each surface whole, not cut at its light loop.
// MX_FOLD=1 makes constants of the inputs that are zero in every material given (do not change those inputs after).
// MX_HINTS=0 leaves the engine sampling a MaterialX surface as the plain one its material describes.
#include "../hdRetina/mtlxGenerator.h"

#include <MaterialXFormat/Util.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

static std::string Env(const char *name, const char *otherwise = "")
{
    const char *value = std::getenv(name);
    return value ? value : otherwise;
}

static std::vector<std::string> Split(std::string const &text, char by)
{
    std::vector<std::string> parts;
    std::stringstream in(text);
    for (std::string part; std::getline(in, part, by);) {
        if (!part.empty()) {
            parts.push_back(part);
        }
    }
    return parts;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        std::fprintf(stderr, "usage: gen_retina <output folder> <file.mtlx::element>... | @<list>\n");
        return 2;
    }
    std::vector<std::string> names(argv + 2, argv + argc);
    if (names[0][0] == '@') {
        std::ifstream list(names[0].substr(1));
        if (!list) {
            std::fprintf(stderr, "gen_retina: cannot read %s\n", names[0].c_str() + 1);
            return 2;
        }
        names.clear();
        for (std::string name; list >> name;) {
            names.push_back(name);
        }
    }
    std::vector<hdRetinaMtlx::Spec> specs;
    for (std::string const &name : names) {
        const size_t cut = name.find("::");
        if (cut == std::string::npos) {
            std::fprintf(stderr, "gen_retina: %s is not <file>::<element>\n", name.c_str());
            return 2;
        }
        specs.push_back({name.substr(0, cut), name.substr(cut + 2), nullptr});
    }
    hdRetinaMtlx::Options options;
    const std::string root = Env("MATERIALX_ROOT");
    options.search = !root.empty() && std::filesystem::is_directory(root) ? MaterialX::FileSearchPath(root) : MaterialX::getDefaultDataSearchPath();
    options.bake = !Env("MX_BAKE").empty();
    options.lobes = Env("MX_LOBES", "1") != "0";
    options.fold = Env("MX_FOLD") == "1";
    options.hints = Env("MX_HINTS", "1") != "0";
    options.keep = Split(Env("MX_KEEP"), ',');
    options.uvNames = Split(Env("MX_UV", "st"), ',');
    options.distanceUnit = Env("MX_DISTANCE_UNIT", "meter");
    try {
        std::filesystem::create_directories(argv[1]);
        const hdRetinaMtlx::Result result = hdRetinaMtlx::Generate(specs, options);
        if (!hdRetinaMtlx::Write(result, argv[1])) {
            std::fprintf(stderr, "gen_retina: cannot write into %s\n", argv[1]);
            return 1;
        }
        std::fputs(result.summary.c_str(), stdout);
    } catch (std::exception const &e) {
        std::fprintf(stderr, "gen_retina: %s\n", e.what());
        return 1;
    }
    return 0;
}
