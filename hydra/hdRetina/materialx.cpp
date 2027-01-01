#include "materialx.h"

#include "mtlxGenerator.h"

#include "pxr/base/arch/env.h"
#include "pxr/base/arch/fileSystem.h"
#include "pxr/base/arch/hash.h"
#include "pxr/base/js/json.h"
#include "pxr/base/plug/plugin.h"
#include "pxr/base/plug/thisPlugin.h"
#include "pxr/base/tf/diagnostic.h"
#include "pxr/base/tf/fileUtils.h"
#include "pxr/base/tf/getenv.h"
#include "pxr/base/tf/stringUtils.h"
#include "pxr/imaging/hdMtlx/hdMtlx.h"

#include <MaterialXFormat/XmlIo.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <thread>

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

std::string Hex(uint64_t hash)
{
    return TfStringPrintf("%016llx", (unsigned long long)hash);
}

/// The files under a folder with one of these endings, in an order that does not depend on the file system.
std::vector<std::string> Files(std::string const &folder, std::initializer_list<const char *> endings)
{
    std::vector<std::string> files;
    std::error_code error;
    for (std::filesystem::recursive_directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        const std::string ending = it->path().extension().string();
        if (it->is_regular_file(error) && std::find_if(endings.begin(), endings.end(), [&](const char *e) { return ending == e; }) != endings.end()) {
            files.push_back(it->path().generic_string());
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

uint64_t HashFiles(std::vector<std::string> const &files, uint64_t seed)
{
    for (std::string const &file : files) {
        const std::string text = ReadText(file);
        seed = ArchHash64(text.data(), text.size(), seed);
    }
    return seed;
}

/// Runs a command with its output added to a file. The words are quoted here.
int Run(std::vector<std::string> const &words, std::string const &log)
{
    std::string command;
    for (std::string const &word : words) {
        command += (command.empty() ? "" : " ") + ("\"" + word + "\"");
    }
    command += " >> \"" + log + "\" 2>&1";
#ifdef _WIN32
    command = "\"" + command + "\"";    // cmd takes the outer pair off a line that starts with a quote
#endif
    return std::system(command.c_str());
}

/// The engine's shaders with the tracers compiled around the generated code, into `folder`. Empty on success, else what failed.
std::string Compile(std::string const &folder, std::string const &gen, std::string const &sources, std::string const &stock)
{
    std::error_code error;
    for (std::string const &file : Files(stock, {".spv"})) {
        std::filesystem::copy_file(file, folder + "/" + std::filesystem::path(file).filename().string(),
                                   std::filesystem::copy_options::overwrite_existing, error);
        if (error) {
            return "cannot copy " + file;
        }
    }
    const std::string glslang = TfGetenv("HDRETINA_GLSLANG", "glslang");
    // The shaders that run a material: the three tracers and the photon pass, as the engine's own build compiles them,
    // plus MTLX. The tracers are left as glslang wrote them: spirv-opt runs out of ids on them.
    struct Shader {
        const char *out, *source;
        std::vector<std::string> extra;
        int code = 0;
    };
    std::vector<Shader> shaders = {{"trazador", "trazador", {}},
                                   {"trazador_rayos", "trazador", {"-S", "rgen", "-DRAYOS"}},
                                   {"trazador_ser", "trazador", {"-S", "rgen", "-DRAYOS", "-DSER"}},
                                   {"fotones", "fotones", {}}};
    std::vector<std::thread> threads;
    for (Shader &shader : shaders) {
        threads.emplace_back([&, shader = &shader] {
            const std::string target = folder + "/" + shader->out + ".spv", log = folder + "/" + shader->out + ".log";
            std::vector<std::string> words = {glslang, "--quiet", "-V", "-g0", "--target-env", "vulkan1.3", "-DMTLX", "-I" + sources, "-I" + gen};
            words.insert(words.end(), shader->extra.begin(), shader->extra.end());
            words.insert(words.end(), {"-o", target, sources + "/" + shader->source + ".comp"});
            shader->code = Run(words, log);
            if (shader->code == 0 && std::string(shader->source) != "trazador") {
                Run({"spirv-opt", "-O", target, "-o", target}, log);    // when it cannot, the shader stays as it was
            }
        });
    }
    for (std::thread &thread : threads) {
        thread.join();
    }
    for (Shader const &shader : shaders) {
        if (shader.code != 0) {
            return TfStringPrintf("%s did not compile %s (%d); see %s/%s.log", glslang.c_str(), shader.out, shader.code, folder.c_str(), shader.out);
        }
    }
    return std::string();
}

} // namespace

HdRetinaMtlxSet HdRetinaBuildMtlxSet(std::map<SdfPath, HdRetinaMtlxDocument> const &documents, std::string const &stock)
{
    HdRetinaMtlxSet set;
    if (documents.empty()) {
        return set;
    }
    const std::string sources = TfGetenv("HDRETINA_SHADER_SOURCES", PlugFindPluginResource(PLUG_THIS_PLUGIN, "glsl", false));
    if (!TfPathExists(sources + "/trazador.comp")) {
        TF_WARN("hdRetina: %zu MaterialX networks, and the engine's shader sources are not in '%s' (HDRETINA_SHADER_SOURCES); "
                "they are drawn plain", documents.size(), sources.c_str());
        return set;
    }
    // Materials with the same document share a program. The order is that of the documents' text, so that the same
    // networks give the same set whatever their materials are called.
    std::map<std::string, size_t> distinct;
    for (auto const &entry : documents) {
        distinct.emplace(entry.second.node + "\n" + entry.second.xml, 0);
    }
    // Which primvars are the texture coordinates is part of what the generator makes.
    std::set<std::string> uvs = {"st"};
    for (auto const &entry : documents) {
        if (!entry.second.uv.empty()) {
            uvs.insert(entry.second.uv);
        }
    }
    // What is kept stays good while this library and the engine's shaders are the ones it was made with.
    std::vector<std::string> engine = Files(sources, {".glsl", ".comp"}), compiled = Files(stock, {".spv"});
    engine.insert(engine.end(), compiled.begin(), compiled.end());
    const uint64_t stamp = HashFiles(engine, HashFiles({PLUG_THIS_PLUGIN->GetPath()}, 0));
    const bool lobes = TfGetenv("HDRETINA_MATERIALX_LOBES", "1") != "0";
    const bool fold = lobes && TfGetenv("HDRETINA_MATERIALX_FOLD", "1") != "0";
    const bool hints = lobes && TfGetenv("HDRETINA_MATERIALX_HINTS", "1") != "0";
    std::string all = Hex(stamp) + TfStringJoin(uvs.begin(), uvs.end(), ",") + (lobes ? "" : " whole") + (fold ? " fold" : "") + (hints ? "" : " plain");
    size_t count = 0;
    for (auto &entry : distinct) {
        entry.second = count++;
        all += entry.first;
    }
    const std::string root = TfStringReplace(TfGetenv("HDRETINA_MATERIALX_CACHE", ArchGetTmpDir() + std::string("/hdRetina-materialx")), "\\", "/");
    const std::string folder = root + "/" + Hex(ArchHash64(all.data(), all.size()));
    std::string code = TfStringTrim(ReadText(folder + "/made.txt"));
    if (code.empty() || !TfPathExists(code + "/done")) {
        std::fprintf(stderr, "hdRetina: making the shaders of %zu MaterialX networks in %s\n", distinct.size(), folder.c_str());
        if (!TfMakeDirs(folder + "/gen", -1, true)) {
            TF_WARN("hdRetina: cannot make the folder %s for MaterialX shaders", folder.c_str());
            return set;
        }
        hdRetinaMtlx::Options options;
        // OpenUSD's paths name the libraries folders themselves; the code MaterialX generates includes files by
        // "libraries/...", so their parents are searched too.
        options.search = HdMtlxSearchPaths();
        for (MaterialX::FilePath const &path : HdMtlxSearchPaths()) {
            if (path.getBaseName() == "libraries") {
                options.search.append(path.getParentPath());
            }
        }
        options.libraries = HdMtlxStdLibraries();
        options.uvNames.assign(uvs.begin(), uvs.end());
        options.lobes = lobes;
        options.fold = fold;
        options.hints = hints;
        std::vector<hdRetinaMtlx::Spec> specs;
        hdRetinaMtlx::Result result;
        try {
            for (auto const &entry : distinct) {
                const size_t cut = entry.first.find('\n');
                MaterialX::DocumentPtr document = MaterialX::createDocument();
                MaterialX::readFromXmlString(document, entry.first.substr(cut + 1));
                specs.push_back({TfStringPrintf("d%zu.mtlx", entry.second), entry.first.substr(0, cut), document});
            }
            result = hdRetinaMtlx::Generate(specs, options);
        } catch (std::exception const &e) {
            TF_WARN("hdRetina: MaterialX could not generate the shaders (%s); its networks are drawn plain", e.what());
            return set;
        }
        if (!hdRetinaMtlx::Write(result, folder + "/gen")) {
            TF_WARN("hdRetina: cannot write into %s/gen", folder.c_str());
            return set;
        }
        // The compiled shaders depend on the generated code and on the engine's own shaders, and on nothing else: networks
        // that differ only in their numbers generate the same code, so they share them and the pipelines made from them.
        code = root + "/code-" + Hex(HashFiles(engine, ArchHash64(result.glsl.data(), result.glsl.size())));
        if (!TfPathExists(code + "/done")) {
            if (!TfMakeDirs(code, -1, true)) {
                TF_WARN("hdRetina: cannot make the folder %s for MaterialX shaders", code.c_str());
                return set;
            }
            const std::string failed = Compile(code, folder + "/gen", sources, stock);
            if (!failed.empty()) {
                TF_WARN("hdRetina: %s; MaterialX networks are drawn plain", failed.c_str());
                return set;
            }
            WriteText(code + "/done", "");
        }
        // A set with a network that was not generated is tried again next time: the reason may be outside the documents.
        if (std::none_of(result.programs.begin(), result.programs.end(), [](hdRetinaMtlx::Program const &p) { return !p.skipped.empty(); })) {
            WriteText(folder + "/made.txt", code);
        }
    }
    JsParseError error;
    const JsValue parsed = JsParseString(ReadText(folder + "/gen/programs.json"), &error);
    if (!parsed.IsArray()) {
        TF_WARN("hdRetina: cannot read %s/gen/programs.json: %s", folder.c_str(), error.reason.c_str());
        return set;
    }
    JsArray const &list = parsed.GetJsArray();
    std::vector<HdRetinaMtlxProgram> made(distinct.size());
    std::vector<std::string> why(distinct.size(), "it was left out"), missing(distinct.size());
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
        auto coat = p.find("coat");
        made[k].coat = coat != p.end() && coat->second.IsBool() && coat->second.GetBool();
        auto opacity = p.find("opacity");
        made[k].opacity = opacity != p.end() && opacity->second.IsBool() && opacity->second.GetBool();
        auto subsurface = p.find("subsurface");
        made[k].subsurface = subsurface != p.end() && subsurface->second.IsBool() && subsurface->second.GetBool();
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
        set.shaders = code;
        set.pipelines = code + "/pipelines";
    }
    return set;
}

PXR_NAMESPACE_CLOSE_SCOPE
