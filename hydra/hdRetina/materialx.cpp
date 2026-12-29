#include "materialx.h"

#include "pxr/base/arch/env.h"
#include "pxr/base/arch/fileSystem.h"
#include "pxr/base/arch/hash.h"
#include "pxr/base/js/json.h"
#include "pxr/base/tf/diagnostic.h"
#include "pxr/base/tf/fileUtils.h"
#include "pxr/base/tf/getenv.h"
#include "pxr/base/tf/stringUtils.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

PXR_NAMESPACE_OPEN_SCOPE

namespace {

std::string ReadText(std::string const &path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

bool WriteText(std::string const &path, std::string const &text)
{
    std::ofstream out(path, std::ios::binary);
    out << text;
    return bool(out);
}

} // namespace

HdRetinaMtlxSet HdRetinaBuildMtlxSet(std::map<SdfPath, HdRetinaMtlxDocument> const &documents)
{
    HdRetinaMtlxSet set;
    if (documents.empty()) {
        return set;
    }
    const std::string builder = TfGetenv("HDRETINA_MATERIALX_BUILDER");
    if (builder.empty()) {
        TF_WARN("hdRetina: %zu MaterialX networks and no HDRETINA_MATERIALX_BUILDER to make their shaders; they are drawn plain",
                documents.size());
        return set;
    }
    // Materials with the same document share a program. The order is that of the documents' text, so that the same
    // networks give the same set whatever their materials are called.
    std::map<std::string, size_t> distinct;
    for (auto const &entry : documents) {
        distinct.emplace(entry.second.node + "\n" + entry.second.xml, 0);
    }
    // The generator is told which primvars are the texture coordinates (MX_UV), which is part of what it makes.
    std::set<std::string> uvs = {"st"};
    for (auto const &entry : documents) {
        if (!entry.second.uv.empty()) {
            uvs.insert(entry.second.uv);
        }
    }
    const std::string uv = TfStringJoin(uvs.begin(), uvs.end(), ",");
    ArchSetEnv("MX_UV", uv, true);
    std::string all = builder + "\n" + uv;
    size_t count = 0;
    for (auto &entry : distinct) {
        entry.second = count++;
        all += entry.first;
    }
    const std::string root = TfGetenv("HDRETINA_MATERIALX_CACHE", ArchGetTmpDir() + std::string("/hdRetina-materialx"));
    const std::string folder = TfStringReplace(root, "\\", "/") + TfStringPrintf("/%016llx", (unsigned long long)ArchHash64(all.data(), all.size()));
    if (!TfPathExists(folder + "/specs.txt")) {
        if (!TfMakeDirs(folder, -1, true)) {
            TF_WARN("hdRetina: cannot make the folder %s for MaterialX shaders", folder.c_str());
            return set;
        }
        std::string specs;
        for (auto const &entry : distinct) {
            const std::string file = folder + TfStringPrintf("/d%zu.mtlx", entry.second);
            const size_t cut = entry.first.find('\n');
            if (!WriteText(file, entry.first.substr(cut + 1))) {
                TF_WARN("hdRetina: cannot write %s", file.c_str());
                return set;
            }
            specs += file + "::" + entry.first.substr(0, cut) + "\n";
        }
        WriteText(folder + "/specs.txt", specs);
        std::fprintf(stderr, "hdRetina: making the shaders of %zu MaterialX networks in %s\n", distinct.size(), folder.c_str());
    }
    // The builder is asked every time: only it knows whether what the folder holds was made by the generator and the
    // engine shaders of today. When it was, it returns at once.
    const int code = std::system((builder + " \"" + folder + "\"").c_str());
    if (code != 0 || !TfPathExists(folder + "/gen/programs.json") || !TfPathExists(folder + "/shaders.txt")) {
        TF_WARN("hdRetina: %s failed (%d) for %s; MaterialX networks are drawn plain", builder.c_str(), code, folder.c_str());
        return set;
    }
    JsParseError error;
    const JsValue parsed = JsParseString(ReadText(folder + "/gen/programs.json"), &error);
    if (!parsed.IsArray()) {
        TF_WARN("hdRetina: cannot read %s/gen/programs.json: %s", folder.c_str(), error.reason.c_str());
        return set;
    }
    JsArray const &list = parsed.GetJsArray();
    std::vector<HdRetinaMtlxProgram> made(distinct.size());
    std::vector<std::string> why(distinct.size(), "the builder left it out"), missing(distinct.size());
    for (size_t k = 0; k < list.size() && k < made.size(); ++k) {
        if (!list[k].IsObject()) {
            continue;
        }
        JsObject const &p = list[k].GetJsObject();
        auto skipped = p.find("skipped");
        if (skipped != p.end()) {
            why[k] = skipped->second.IsString() ? skipped->second.GetString() : "not generated";
            continue;
        }
        auto number = p.find("program");
        if (number == p.end() || !number->second.IsInt()) {
            continue;
        }
        made[k].program = uint32_t(number->second.GetInt());
        auto images = p.find("images");
        if (images != p.end() && images->second.IsArray()) {
            for (JsValue const &image : images->second.GetJsArray()) {
                auto file = image.IsObject() ? image.GetJsObject().find("file") : JsObject().end();
                made[k].images.push_back(image.IsObject() && file != image.GetJsObject().end() && file->second.IsString()
                                             ? file->second.GetString() : std::string());
            }
        }
        auto geomprops = p.find("geomprops");
        if (geomprops != p.end() && geomprops->second.IsArray()) {
            for (JsValue const &prop : geomprops->second.GetJsArray()) {
                if (!prop.IsObject()) {
                    continue;
                }
                JsObject const &g = prop.GetJsObject();
                auto supplied = g.find("supplied"), name = g.find("name");
                if (supplied != g.end() && supplied->second.IsBool() && !supplied->second.GetBool() && name != g.end() && name->second.IsString()) {
                    missing[k] += (missing[k].empty() ? "" : ", ") + name->second.GetString();
                }
            }
        }
        const std::string numbers = ReadText(folder + TfStringPrintf("/gen/inputs_%u.f32", made[k].program));
        made[k].values.resize(numbers.size() / sizeof(float));
        if (!made[k].values.empty()) {
            std::memcpy(made[k].values.data(), numbers.data(), made[k].values.size() * sizeof(float));
        }
    }
    for (auto const &entry : documents) {
        const size_t k = distinct.at(entry.second.node + "\n" + entry.second.xml);
        if (made[k].program == 0) {
            TF_WARN("hdRetina: %s: no shader for its MaterialX network (%s); it is drawn plain", entry.first.GetText(), why[k].c_str());
            continue;
        }
        if (!missing[k].empty()) {
            TF_WARN("hdRetina: %s reads the primvars %s, which the engine does not carry; those nodes give their default",
                    entry.first.GetText(), missing[k].c_str());
        }
        set.programs[entry.first] = made[k];
    }
    if (!set.programs.empty()) {
        // The builder says where the compiled shaders are: sets whose code is the same share them.
        set.shaders = TfStringTrim(ReadText(folder + "/shaders.txt"));
        set.pipelines = set.shaders + "/pipelines";
    }
    return set;
}

PXR_NAMESPACE_CLOSE_SCOPE
