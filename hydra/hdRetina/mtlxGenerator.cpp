#include "mtlxGenerator.h"

#include <MaterialXCore/Unit.h>
#include <MaterialXFormat/Util.h>
#include <MaterialXFormat/XmlIo.h>
#include <MaterialXGenGlsl/VkShaderGenerator.h>
#include <MaterialXGenShader/DefaultColorManagementSystem.h>
#include <MaterialXGenShader/GenContext.h>
#include <MaterialXGenShader/Shader.h>
#include <MaterialXGenShader/ShaderStage.h>
#include <MaterialXGenShader/UnitSystem.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>

namespace mx = MaterialX;

namespace hdRetinaMtlx {

namespace {

// Vertex data of MaterialX's generated shader -> expression over Retina's Golpe `g`.
const std::vector<std::pair<std::string, std::string>> GEOMETRY = {
    {"positionObject", "g.pr"},
    {"positionWorld", "g.p"},
    {"normalWorld", "g.ns"},
    {"normalObject", "normalize(g.ns * g.o2w)"},
    {"tangentWorld", "mx_retina_tangent(g, false)"},
    {"bitangentWorld", "mx_retina_tangent(g, true)"},
    {"tangentObject", "normalize(inverse(g.o2w) * mx_retina_tangent(g, false))"},
    {"bitangentObject", "normalize(inverse(g.o2w) * mx_retina_tangent(g, true))"},
    {"texcoord_0", "g.tex"},
};
const std::map<std::string, std::string> GLSL_TYPE = {
    {"float", "float"}, {"integer", "int"}, {"boolean", "bool"}, {"color3", "vec3"}, {"color4", "vec4"}, {"vector2", "vec2"},
    {"vector3", "vec3"}, {"vector4", "vec4"}, {"matrix33", "mat3"}, {"matrix44", "mat4"}, {"string", "int"}};
// Unconnected closure inputs.
const std::map<std::string, std::string> CLOSURE_ZERO = {
    {"EDF", "EDF(0.0)"}, {"BSDF", "BSDF(vec3(0.0), vec3(1.0))"}, {"VDF", "BSDF(vec3(0.0), vec3(1.0))"}};
const std::set<std::string> SUPPLIED = {"u_viewPosition", "u_numActiveLightSources", "u_lightData", "u_refractionTwoSided",
                                        "u_worldMatrix", "u_worldInverseMatrix", "u_worldTransposeMatrix",
                                        "u_worldInverseTransposeMatrix"};
// Retina: 0 repeats, 2 mirrors, others clamp.
const std::map<std::string, int> ADDRESS = {{"periodic", 0}, {"mirror", 2}, {"clamp", 1}, {"constant", 1}};
// The one slot whose texels Retina keeps as stored; with baked inputs a material carries no more.
const std::vector<std::string> MAP_SLOTS = {"metal_rugosidad"};
const std::map<std::string, size_t> COUNT = {{"float", 1}, {"int", 1}, {"bool", 1}, {"vec2", 2},
                                             {"vec3", 3},  {"vec4", 4}, {"mat3", 9}, {"mat4", 16}};
const std::set<std::string> PLAIN = {"float", "int", "bool", "vec2", "vec3", "vec4", "mat3", "mat4"};

/// A graph Retina cannot run yet. The message says what it needs.
struct Unsupported : std::runtime_error {
    using std::runtime_error::runtime_error;
};
/// A MaterialX type with no GLSL type here.
struct UnknownType : std::runtime_error {
    explicit UnknownType(std::string const &type) : std::runtime_error("'" + type + "'") {}
};

bool IsWord(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

bool IsSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

std::string Strip(std::string const &s)
{
    size_t a = 0, b = s.size();
    while (a < b && IsSpace(s[a])) {
        ++a;
    }
    while (b > a && IsSpace(s[b - 1])) {
        --b;
    }
    return s.substr(a, b - a);
}

std::string StripNewlines(std::string const &s)
{
    size_t a = 0, b = s.size();
    while (a < b && s[a] == '\n') {
        ++a;
    }
    while (b > a && s[b - 1] == '\n') {
        --b;
    }
    return s.substr(a, b - a);
}

bool StartsWith(std::string const &s, std::string const &prefix, size_t at = 0)
{
    return s.compare(at, prefix.size(), prefix) == 0;
}

std::string ReplaceAll(std::string s, std::string const &from, std::string const &to)
{
    for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) {
        s.replace(at, from.size(), to);
    }
    return s;
}

std::string Join(std::vector<std::string> const &parts, std::string const &between)
{
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        out += (i ? between : "") + parts[i];
    }
    return out;
}

std::vector<std::string> SplitChar(std::string const &s, char c)
{
    std::vector<std::string> parts;
    size_t start = 0;
    for (size_t i = 0; i <= s.size(); ++i) {
        if (i == s.size() || s[i] == c) {
            parts.push_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    return parts;
}

std::vector<std::string> SplitSpace(std::string const &s)
{
    std::vector<std::string> parts;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && IsSpace(s[i])) {
            ++i;
        }
        size_t start = i;
        while (i < s.size() && !IsSpace(s[i])) {
            ++i;
        }
        if (i > start) {
            parts.push_back(s.substr(start, i - start));
        }
    }
    return parts;
}

/// The text without its comments, and without blanks at either end.
std::string Bare(std::string const &item)
{
    std::string out;
    size_t i = 0;
    while (i < item.size()) {
        if (StartsWith(item, "//", i)) {
            size_t end = item.find('\n', i);
            i = end == std::string::npos ? item.size() : end;
        } else if (StartsWith(item, "/*", i) && item.find("*/", i + 2) != std::string::npos) {
            i = item.find("*/", i + 2) + 2;
        } else {
            out += item[i++];
        }
    }
    return Strip(out);
}

/// Top-level declarations of a GLSL source, in order. Comments stay attached to what follows them.
std::vector<std::string> SplitItems(std::string const &src)
{
    std::vector<std::string> items;
    const size_t n = src.size();
    size_t i = 0, start = 0;
    int depth = 0;
    auto emit = [&](size_t end) {
        const std::string t = StripNewlines(src.substr(start, end - start));
        if (!Strip(t).empty()) {
            items.push_back(t);
        }
        start = end;
    };
    auto firstOnLine = [&](size_t at) {
        size_t j = at;
        while (j > 0 && (src[j - 1] == ' ' || src[j - 1] == '\t')) {
            --j;
        }
        return j > 0 && src[j - 1] == '\n';
    };
    while (i < n) {
        const char c = src[i];
        if (StartsWith(src, "//", i)) {
            size_t end = src.find('\n', i);
            i = end == std::string::npos ? n : end;
            continue;
        }
        if (StartsWith(src, "/*", i)) {
            size_t end = src.find("*/", i);
            i = end == std::string::npos ? n : end + 2;
            continue;
        }
        if (c == '#' && depth == 0 && (Strip(src.substr(start, i - start)).empty() || firstOnLine(i))) {
            size_t j = i, e = 0;
            while (true) {
                e = src.find('\n', j);
                e = e == std::string::npos ? n : e;
                if (e == 0 || src[e - 1] != '\\' || e >= n) {
                    break;
                }
                j = e + 1;
            }
            const std::string before = src.substr(start, i - start);
            // Comments before a directive stay with it; anything else before it is its own item.
            if (!Strip(before).empty() && !Bare(before).empty()) {
                emit(i);
            }
            i = e;
            emit(i);
            continue;
        }
        if (c == '{' || c == '(') {
            ++depth;
        } else if (c == '}' || c == ')') {
            --depth;
            if (c == '}' && depth == 0) {
                size_t j = i + 1;
                while (j < n && (src[j] == ' ' || src[j] == '\t' || src[j] == '\r' || src[j] == '\n')) {
                    ++j;
                }
                if (j >= n || src[j] != ';') {
                    ++i;
                    emit(i);
                    continue;
                }
            }
        } else if (c == ';' && depth == 0) {
            ++i;
            emit(i);
            continue;
        }
        ++i;
    }
    emit(n);
    return items;
}

/// A reader over a string, for the few shapes this looks for in generated code.
struct Cursor {
    std::string const &s;
    size_t i = 0;

    bool Lit(const char *text)
    {
        const size_t n = std::strlen(text);
        if (s.compare(i, n, text) != 0) {
            return false;
        }
        i += n;
        return true;
    }
    /// Any blanks; true if there was at least `least`.
    bool Space(size_t least = 0)
    {
        size_t start = i;
        while (i < s.size() && IsSpace(s[i])) {
            ++i;
        }
        return i - start >= least;
    }
    void Blanks()
    {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) {
            ++i;
        }
    }
    bool Word(std::string *out = nullptr)
    {
        size_t start = i;
        while (i < s.size() && IsWord(s[i])) {
            ++i;
        }
        if (out) {
            *out = s.substr(start, i - start);
        }
        return i > start;
    }
    bool End() const { return i >= s.size(); }
};

/// Calls of the named functions become calls of `prefix` + name, and each whole word in `words` its replacement.
std::string Rehost(std::string const &text, std::set<std::string> const &calls, std::string const &prefix,
                   std::map<std::string, std::string> const &words = {})
{
    std::string out;
    out.reserve(text.size() + text.size() / 16);
    size_t i = 0;
    while (i < text.size()) {
        if (!IsWord(text[i]) || (i > 0 && IsWord(text[i - 1]))) {
            out += text[i++];
            continue;
        }
        size_t end = i;
        while (end < text.size() && IsWord(text[end])) {
            ++end;
        }
        const std::string word = text.substr(i, end - i);
        auto swap = words.find(word);
        if (swap != words.end()) {
            out += swap->second;
            i = end;
            continue;
        }
        if (calls.count(word)) {
            size_t after = end;
            while (after < text.size() && IsSpace(text[after])) {
                ++after;
            }
            if (after < text.size() && text[after] == '(') {
                out += prefix + word + "(";
                i = after + 1;
                continue;
            }
        }
        out += word;
        i = end;
    }
    return out;
}

/// True if a call of one of the named functions is in the text.
bool Calls(std::string const &text, std::set<std::string> const &names)
{
    return Rehost(text, names, "\x01") != text;
}

/// How many times the name stands in the text as a whole word.
size_t CountWord(std::string const &text, std::string const &name)
{
    size_t count = 0;
    for (size_t at = 0; (at = text.find(name, at)) != std::string::npos; at += name.size()) {
        const bool left = at == 0 || !IsWord(text[at - 1]);
        const bool right = at + name.size() >= text.size() || !IsWord(text[at + name.size()]);
        count += left && right;
    }
    return count;
}

std::string CollapseSpace(std::string const &s)
{
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (IsSpace(s[i])) {
            out += ' ';
            while (i + 1 < s.size() && IsSpace(s[i + 1])) {
                ++i;
            }
        } else {
            out += s[i];
        }
    }
    return out;
}

/// The shortest decimal that reads back as the number.
std::string Repr(double v)
{
    if (std::isnan(v)) {
        return "nan";
    }
    if (std::isinf(v)) {
        return v > 0 ? "inf" : "-inf";
    }
    if (v == 0.0) {
        return std::signbit(v) ? "-0.0" : "0.0";
    }
    char buffer[64];
    const auto end = std::to_chars(buffer, buffer + sizeof buffer, v, std::chars_format::scientific).ptr;
    std::string text(buffer, end);
    const bool negative = text[0] == '-';
    if (negative) {
        text.erase(0, 1);
    }
    const size_t e = text.find('e');
    std::string digits = text.substr(0, e);
    digits.erase(std::remove(digits.begin(), digits.end(), '.'), digits.end());
    const int exponent = std::atoi(text.c_str() + e + 1);
    std::string out;
    if (exponent < -4 || exponent >= 16) {
        out = digits.substr(0, 1) + (digits.size() > 1 ? "." + digits.substr(1) : "");
        char tail[16];
        std::snprintf(tail, sizeof tail, "e%c%02d", exponent < 0 ? '-' : '+', std::abs(exponent));
        out += tail;
    } else if (exponent < 0) {
        out = "0." + std::string(size_t(-exponent - 1), '0') + digits;
    } else if (size_t(exponent) + 1 >= digits.size()) {
        out = digits + std::string(size_t(exponent) + 1 - digits.size(), '0') + ".0";
    } else {
        out = digits.substr(0, size_t(exponent) + 1) + "." + digits.substr(size_t(exponent) + 1);
    }
    return (negative ? "-" : "") + out;
}

bool ParseFloat(std::string const &text, double *out)
{
    const std::string t = Strip(text);
    if (t.empty()) {
        return false;
    }
    char *end = nullptr;
    *out = std::strtod(t.c_str(), &end);
    return end == t.c_str() + t.size();
}

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

/// The value as a GLSL constant.
std::string Literal(std::string const &glsl, mx::ValuePtr const &value)
{
    if (!value) {
        return glsl + "(0)";
    }
    const std::string v = value->getValueString();
    if (glsl == "bool") {
        return Lower(v) == "true" ? "true" : "false";
    }
    if (glsl == "int") {
        // A string input (a space, a property name): MaterialX reads it when it generates, the code does not.
        const std::string t = Strip(v);
        char *end = nullptr;
        const long n = std::strtol(t.c_str(), &end, 10);
        return !t.empty() && end == t.c_str() + t.size() ? std::to_string(n) : "0";
    }
    std::vector<std::string> parts;
    for (std::string const &p : SplitChar(v, ',')) {
        double number = 0.0;
        if (!ParseFloat(p, &number)) {
            throw std::runtime_error("could not convert string to float: '" + p + "'");
        }
        parts.push_back(Repr(number));
    }
    return glsl + "(" + Join(parts, ", ") + ")";
}

/// The floats that carry a value in a material's block; false for one that cannot change there.
bool Numbers(std::string const &glsl, mx::ValuePtr const &value, std::vector<double> *out)
{
    const size_t count = COUNT.at(glsl);
    out->clear();
    if (!value) {
        out->assign(count, 0.0);
        return true;
    }
    const std::string v = value->getValueString();
    if (glsl == "bool") {
        out->push_back(Lower(v) == "true" ? 1.0 : 0.0);
        return true;
    }
    for (std::string const &p : SplitChar(v, ',')) {
        double number = 0.0;
        if (!ParseFloat(p, &number)) {
            return false;
        }
        out->push_back(number);
    }
    return out->size() == count;
}

/// The expression that reads a value of that type from the block of the material, from float `at` on.
std::string Read(std::string const &glsl, size_t at)
{
    std::vector<std::string> f;
    for (size_t j = 0; j < COUNT.at(glsl); ++j) {
        f.push_back("mx_f(" + std::to_string(at + j) + "u)");
    }
    if (glsl == "float") {
        return f[0];
    }
    if (glsl == "int") {
        return "int(" + f[0] + ")";
    }
    if (glsl == "bool") {
        return "(" + f[0] + " != 0.)";
    }
    return glsl + "(" + Join(f, ", ") + ")";
}

/// Turns the mx_f(<k>u) and mx_img(<j>u) of a program into parts of words read four at a time, and returns the line that
/// reads them. One load of four words costs the GPU far less than four loads of one: with 23 separate reads per hit a scene
/// of plain surfaces took 12.5 s, and 8.3 s with six packed ones.
std::string PackReads(std::vector<std::string> *lines)
{
    std::set<size_t> used;
    auto word = [&](size_t k) {
        used.insert(k / 4);
        return "mxq" + std::to_string(k / 4) + "." + std::string(1, "xyzw"[k % 4]);
    };
    // The words are loaded as they are: an image's address is two of them, and a number is the float with those bits.
    for (std::string &line : *lines) {
        std::string out;
        size_t i = 0;
        while (i < line.size()) {
            const bool number = StartsWith(line, "mx_f(", i), image = StartsWith(line, "mx_img(", i);
            if (number || image) {
                const size_t from = i + (number ? 5 : 7);
                size_t j = from;
                while (j < line.size() && line[j] >= '0' && line[j] <= '9') {
                    ++j;
                }
                if (j > from && StartsWith(line, "u)", j)) {
                    const size_t k = std::stoull(line.substr(from, j - from));
                    out += number ? "uintBitsToFloat(" + word(k) + ")" : "mx_dir(" + word(2 * k) + ", " + word(2 * k + 1) + ")";
                    i = j + 2;
                    continue;
                }
            }
            out += line[i++];
        }
        line = out;
    }
    if (used.empty()) {
        return "";
    }
    std::vector<std::string> reads;
    for (size_t j : used) {
        reads.push_back("mxq" + std::to_string(j) + " = mx_f4(" + std::to_string(j) + "u)");
    }
    return "  uvec4 " + Join(reads, ", ") + ";";
}

/// Moves every mx_f(<k>u) in the line `by` floats on: in a material's block the images come first.
std::string ShiftReads(std::string const &line, size_t by)
{
    std::string out;
    size_t i = 0;
    while (i < line.size()) {
        if (StartsWith(line, "mx_f(", i)) {
            size_t j = i + 5;
            while (j < line.size() && line[j] >= '0' && line[j] <= '9') {
                ++j;
            }
            if (j > i + 5 && StartsWith(line, "u)", j)) {
                out += "mx_f(" + std::to_string(std::stoull(line.substr(i + 5, j - i - 5)) + by) + "u)";
                i = j + 2;
                continue;
            }
        }
        out += line[i++];
    }
    return out;
}

std::string Basename(std::string const &path)
{
    const size_t cut = path.find_last_of("/\\");
    return cut == std::string::npos ? path : path.substr(cut + 1);
}

/// Removes the blocks of a generated surface that gather environment light and environment refraction. Retina traces
/// those rays itself, and the blocks would only add zero (the environment functions return zero here) at a large
/// compile cost.
struct Stripper {
    bool transmission = true, indirect = true;
    size_t nTransmission = 0, nIndirect = 0;

    std::string operator()(std::string text)
    {
        if (transmission) {
            // This one is not a scope of its own: it runs from its comment to the line that adds its response.
            const std::string marker = "// Calculate the BSDF transmission for viewing direction\n";
            size_t from = 0;
            while (true) {
                const size_t at = text.find(marker, from);
                if (at == std::string::npos) {
                    break;
                }
                size_t start = at;
                while (start > from && (text[start - 1] == ' ' || text[start - 1] == '\t')) {
                    --start;
                }
                size_t end = std::string::npos;
                for (size_t p = at + marker.size(); (p = text.find(".color += ", p)) != std::string::npos; ++p) {
                    Cursor c{text, p + 10};
                    if (p > 0 && IsWord(text[p - 1]) && c.Word() && c.Lit(".response;\n")) {
                        end = c.i;
                        break;
                    }
                }
                if (end == std::string::npos) {
                    from = at + marker.size();
                    continue;
                }
                text.erase(start, end - start);
                ++nTransmission;
                from = start;
            }
        }
        if (!indirect) {
            return text;
        }
        const std::string open = "ClosureData closureData = ClosureData(CLOSURE_TYPE_INDIRECT";
        size_t at = 0;
        while (true) {
            size_t found = text.find(open, at);
            if (found == std::string::npos) {
                return text;
            }
            size_t brace = found;
            while (brace > at && IsSpace(text[brace - 1])) {
                --brace;
            }
            const bool whole = found + open.size() >= text.size() || !IsWord(text[found + open.size()]);
            if (!whole || brace == 0 || brace <= at || text[brace - 1] != '{') {
                if (whole && brace > 0 && brace == at && text[brace - 1] == '{') {
                    // The brace is the first character searched: fall through to take it.
                } else {
                    at = found + open.size();
                    continue;
                }
            }
            const size_t start = brace - 1;
            int depth = 0;
            size_t i = start;
            for (; i < text.size(); ++i) {
                if (text[i] == '{') {
                    ++depth;
                } else if (text[i] == '}' && --depth == 0) {
                    break;
                }
            }
            ++nIndirect;
            text.erase(start, i + 1 - start);
            at = start;
        }
    }
};

/// The image nodes get their address modes and default colour as arguments, which the renderer of MaterialX's own
/// GLSL applies as sampler state. Here the lookup itself applies them.
std::string ImageNodes(std::string const &text)
{
    std::string out;
    size_t i = 0;
    const std::string head = "void mx_image_";
    while (true) {
        const size_t at = text.find(head, i);
        if (at == std::string::npos) {
            return out + text.substr(i);
        }
        Cursor c{text, at + head.size()};
        size_t end = std::string::npos;
        if (c.Word() && c.Lit("(")) {
            const size_t close = text.find(')', c.i);
            if (close != std::string::npos) {
                c.i = close + 1;
                c.Space();
                if (c.Lit("{")) {
                    const size_t brace = text.find('}', c.i);
                    end = brace == std::string::npos ? brace : brace + 1;
                }
            }
        }
        if (end == std::string::npos) {
            out += text.substr(i, at + head.size() - i);
            i = at + head.size();
            continue;
        }
        std::string node = text.substr(at, end - at), kind;
        for (size_t p = 0; p < node.size() && kind.empty(); ++p) {
            if (!IsWord(node[p]) || (p > 0 && IsWord(node[p - 1]))) {
                continue;
            }
            Cursor w{node, p};
            std::string word;
            w.Word(&word);
            if ((word == "float" || word == "vec2" || word == "vec3" || word == "vec4") && w.Space(1) && w.Lit("defaultval") &&
                (w.End() || !IsWord(node[w.i]))) {
                kind = word;
            }
        }
        if (kind.empty()) {
            throw std::runtime_error("an image node without a default value: " + node.substr(0, 60));
        }
        const std::string d = kind == "float" ? "vec4(defaultval)" : kind == "vec2" ? "vec4(defaultval, 0., 1.)"
                            : kind == "vec3" ? "vec4(defaultval, 1.)" : "defaultval";
        out += text.substr(i, at - i) + ReplaceAll(node, "mx_retina_texture(tex_sampler, uv)",
                                                   "mx_retina_image(tex_sampler, uv, uaddressmode, vaddressmode, " + d + ")");
        i = end;
    }
}

/// Splits at the commas that are not inside brackets.
std::vector<std::string> Arguments(std::string const &s)
{
    std::vector<std::string> parts;
    int depth = 0;
    size_t start = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '(') {
            ++depth;
        } else if (s[i] == ')') {
            --depth;
        } else if (s[i] == ',' && depth == 0) {
            parts.push_back(Strip(s.substr(start, i - start)));
            start = i + 1;
        }
    }
    parts.push_back(Strip(s.substr(start)));
    return parts;
}

/// A surface program that ends in one call of a surface node, then the copy of its colour to the output and the
/// return: where that call starts, the node function and its arguments but the last.
bool SurfaceTail(std::string const &body, size_t *start, std::string *function, std::string *arguments)
{
    std::vector<size_t> lines;      // where each of the last four lines starts
    size_t end = body.size();
    for (int k = 0; k < 4; ++k) {
        if (end == 0) {
            return false;
        }
        const size_t nl = body.rfind('\n', end - 1);
        if (nl == std::string::npos) {
            return false;
        }
        lines.push_back(nl + 1);
        end = nl;
    }
    auto line = [&](int k) { return body.substr(lines[k], (k == 0 ? body.size() : lines[k - 1] - 1) - lines[k]); };
    if (line(0) != "}") {
        return false;
    }
    {
        const std::string l = line(1);
        Cursor c{l};
        c.Blanks();
        if (!(c.Lit("return vec4(") && c.Word() && c.Lit(");") && c.End())) {
            return false;
        }
    }
    std::string var;
    {
        const std::string l = line(2);
        Cursor c{l};
        c.Blanks();
        if (!(c.Word() && c.Lit(" = vec4(") && c.Word(&var) && c.Lit(".color, 1.0);") && c.End())) {
            return false;
        }
    }
    const std::string l = line(3);
    Cursor c{l};
    c.Blanks();
    if (!(c.Word(function) && c.Lit("("))) {
        return false;
    }
    const std::string tail = ", " + var + ");";
    if (l.size() < c.i + tail.size() || l.compare(l.size() - tail.size(), tail.size(), tail) != 0) {
        return false;
    }
    *arguments = l.substr(c.i, l.size() - tail.size() - c.i);
    *start = lines[3] - 1;
    return true;
}

/// True for a constant: numbers, true, false and constructors of them.
bool IsLiteral(std::string const &expression)
{
    for (size_t i = 0; i < expression.size();) {
        if (!IsWord(expression[i])) {
            ++i;
            continue;
        }
        size_t end = i;
        while (end < expression.size() && (IsWord(expression[end]) || expression[end] == '.')) {
            ++end;
        }
        const std::string word = expression.substr(i, end - i);
        const bool number = (word[0] >= '0' && word[0] <= '9') || word[0] == '.';
        if (!number && word != "vec2" && word != "vec3" && word != "vec4" && word != "true" && word != "false") {
            return false;
        }
        i = end;
    }
    return true;
}

/// MaterialX's reflection lobes for one light, written for a path tracer. Its own functions work out, in every lobe, the
/// microfacet term and the albedo of the roughness, and carry the cases for refraction and the environment. Here lobes
/// with the same normal, tangent and roughness share those terms. The formulas are MaterialX's and so are the numbers.
const char *const LEAN_LOBES = R"(struct MxrGgx { float dg; vec2 ab; float e; };
// D G / (4 N.V) of GGX and the pair that gives the albedo of its roughness: F0 * ab.x + F90 * ab.y.
MxrGgx mxr_ggx_rest(float D, float avg, float nv, float nl) {
  MxrGgx g; g.dg = D * mx_ggx_smith_G2(nl, nv, avg) / (4.0 * nv);
  g.ab = mx_ggx_dir_albedo(nv, avg, vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0)).xy;
  float ess = g.ab.x + g.ab.y; g.e = (1.0 - ess) / ess; return g;
}
MxrGgx mxr_ggx_iso(vec3 N, vec2 roughness, vec3 h, float nv, float nl) {
  float a = clamp(roughness.x, 1e-3, 1.0), nh = dot(N, h), a2 = a * a; vec3 c = h - N * nh;
  // On a mirror-like gloss, written as the engine writes the one it picks directions by (D_ggx in reflejo.glsl), so that
  // the two round alike and their ratio is smooth: the form below, which is more exact, leaves rings on such a surface.
  float d = a < 0.02 ? nh * nh * (a2 - 1.0) + 1.0 : dot(c, c) + a2 * nh * nh;
  return mxr_ggx_rest(a2 / (M_PI * d * d), a, nv, nl);
}
MxrGgx mxr_ggx(vec3 N, vec3 X, vec2 roughness, vec3 h, float nv, float nl) {
  vec2 a = clamp(roughness, 1e-3, 1.0);
  X = normalize(X - dot(X, N) * N);
  return mxr_ggx_rest(mx_ggx_NDF(vec3(dot(h, X), dot(h, cross(N, X)), dot(h, N)), a), mx_average_alpha(a), nv, nl);
}
// `F` is the Fresnel term of each lobe for this light: the caller works it out, with a thin film only where there is one.
void mxr_schlick(MxrGgx g, vec3 F, float weight, vec3 color0, vec3 color90, inout BSDF bsdf) {
  vec3 comp = 1.0 + F * g.e;
  bsdf.throughput = vec3(1.0 - dot((max(color0, 0.0) * g.ab.x + max(color90, 0.0) * g.ab.y) * comp, vec3(1.0 / 3.0)) * weight);
  bsdf.response = g.dg * F * comp * weight;
}
void mxr_dielectric(MxrGgx g, vec3 F, float weight, vec3 tint, float ior, inout BSDF bsdf) {
  vec3 comp = 1.0 + F * g.e;
  bsdf.throughput = 1.0 - (mx_ior_to_f0(ior) * g.ab.x + g.ab.y) * comp * weight;
  bsdf.response = g.dg * F * comp * max(tint, 0.0) * weight;
}
void mxr_conductor(MxrGgx g, vec3 F, float weight, inout BSDF bsdf) {
  bsdf.response = g.dg * F * (1.0 + F * g.e) * weight;
}
// For the surface the engine samples with: the reflectance at normal incidence of a metal, and the index of refraction
// that gives a reflectance.
vec3 mxh_f0(vec3 n, vec3 k) { return ((n - 1.0) * (n - 1.0) + k * k) / ((n + 1.0) * (n + 1.0) + k * k); }
float mxh_ior(vec3 f0) { float r = sqrt(clamp(dot(f0, vec3(1.0 / 3.0)), 0.0, 0.98)); return (1.0 + r) / (1.0 - r); }
float mxh_rug(vec2 roughness) { return sqrt(mx_average_alpha(clamp(roughness, 1e-3, 1.0))); }
void mxr_oren_nayar(float nv, float nl, float lv, float weight, vec3 color, float roughness, bool energy_compensation, inout BSDF bsdf) {
  vec3 diffuse = energy_compensation ? mx_oren_nayar_compensated_diffuse(nv, nl, lv, roughness, color) : mx_oren_nayar_diffuse(nv, nl, lv, roughness) * color;
  bsdf.response = diffuse * weight * nl * M_PI_INV;
}

)";

/// A surface node as MaterialX writes it multiplies its colour by its opacity, which suits a rasterizer that blends. A
/// path tracer decides at each surface it crosses whether the ray stops there, before it shades anything. This takes the
/// opacity out of the function `name`, found in `code`: `float <name>_opacidad(<the same parameters>)` is added to `split`
/// with only the lines the opacity is made from, and the function itself is left with an opacity of one. `needs` gets the
/// parameters the opacity depends on. False, and nothing changed, when the function has no opacity or it is the constant one.
bool CutOpacity(std::string &code, std::string const &name, std::string &split, std::set<std::string> &needs)
{
    const size_t at = code.find("\nvoid " + name + "(");
    if (at == std::string::npos) {
        return false;
    }
    const size_t open = code.find('(', at), close = code.find(')', open), first = code.find('{', close);
    if (close == std::string::npos || first == std::string::npos) {
        return false;
    }
    const std::string mark = "float surfaceOpacity = ";
    size_t stop = first;
    for (int depth = 0; stop < code.size(); ++stop) {
        if (code[stop] == '{') {
            ++depth;
        } else if (code[stop] == '}' && --depth == 0) {
            break;
        }
    }
    const size_t made = code.find(mark, first);
    if (made == std::string::npos || stop >= code.size() || made > stop) {
        return false;
    }
    const size_t semi = code.find(';', made);
    const std::string value = code.substr(made + mark.size(), semi - made - mark.size());
    if (IsLiteral(value)) {
        return false;
    }
    auto words = [](std::string const &text) {
        std::set<std::string> found;
        for (size_t i = 0; i < text.size();) {
            if (IsWord(text[i]) && !std::isdigit(static_cast<unsigned char>(text[i])) && (i == 0 || (!IsWord(text[i - 1]) && text[i - 1] != '.'))) {
                size_t j = i;
                while (j < text.size() && IsWord(text[j])) {
                    ++j;
                }
                found.insert(text.substr(i, j - i));
                i = j;
            } else {
                ++i;
            }
        }
        return found;
    };
    // Back from the opacity: a line of the function's own block that gives a value to something already needed is kept,
    // and what it reads is needed in turn. A call counts as giving a value to each of its arguments.
    const std::vector<std::string> lines = SplitChar(code.substr(first + 1, made - first - 1), '\n');
    std::set<std::string> needed = words(value);
    std::vector<std::string> kept;
    int depth = 0;
    std::vector<int> depths;
    for (std::string const &line : lines) {
        depths.push_back(depth);
        for (char c : line) {
            depth += c == '{' ? 1 : c == '}' ? -1 : 0;
        }
    }
    for (size_t i = lines.size(); i-- > 0;) {
        const std::string line = Strip(lines[i]);
        if (depths[i] != 0 || line.empty() || line.back() != ';' || StartsWith(line, "//")) {
            continue;
        }
        const size_t equals = line.find(" = "), paren = line.find('(');
        std::set<std::string> gives;
        if (equals != std::string::npos && (paren == std::string::npos || equals < paren)) {
            const std::vector<std::string> left = SplitSpace(line.substr(0, equals));
            if (!left.empty()) {
                gives.insert(left.back().substr(0, left.back().find('[')));
            }
        } else if (paren != std::string::npos) {
            gives = words(line.substr(paren));
        } else {
            const std::vector<std::string> left = SplitSpace(line.substr(0, line.size() - 1));     // a declaration
            if (!left.empty()) {
                gives.insert(left.back());
            }
        }
        if (std::any_of(gives.begin(), gives.end(), [&](std::string const &w) { return needed.count(w) != 0; })) {
            kept.push_back(lines[i]);
            const std::set<std::string> more = words(line);
            needed.insert(more.begin(), more.end());
        }
    }
    std::vector<std::string> taken;      // what the function is given, without what it gives back
    for (std::string const &parameter : Arguments(code.substr(open + 1, close - open - 1))) {
        const std::vector<std::string> pair = SplitSpace(parameter);
        if (pair.size() != 2) {
            continue;
        }
        taken.push_back(parameter);
        if (needed.count(pair.back())) {
            needs.insert(pair.back());
        }
    }
    const std::string parameters = Join(taken, ", ");
    if (needs.empty()) {
        return false;       // made of constants alone
    }
    std::vector<std::string> text = {"// " + name + ": how much of a ray stops at the surface", "float " + name + "_opacidad(" + parameters + ")", "{"};
    text.insert(text.end(), kept.rbegin(), kept.rend());
    text.push_back("    return clamp(" + value + ", 0.0, 1.0);");
    text.push_back("}");
    split += Join(text, "\n") + "\n\n";
    code.replace(made + mark.size(), semi - made - mark.size(), "1.0");
    return true;
}

/// A surface node as MaterialX writes it runs its whole graph for every light: the nodes that prepare its inputs, then every
/// BSDF in it, then the emission. A path tracer asks for one light at a time, at several places for each hit, and most of
/// that work is the same each time. This cuts the function `name`, found in `code`, in two:
///   <name>_prepara(...)   once per hit: the inputs, the emission and the opacity, which BSDFs count (one behind a mix of
///                         zero, or with no weight, does not), the frame of the hit (g_mtlx_B), made on the normal of
///                         the BSDFs when they all have the same one (`ownFrame`), and the few values the BSDFs read,
///                         with every direction in that frame;
///   <name>_responde(o, i) for one light, in that frame: the BSDFs that count, combined as the graph says. The four kinds
///                         standard surfaces are made of have a version here (LEAN_LOBES); the rest are MaterialX's own.
/// The result is the same number as before. False, with `code` as it was, for a function that is not laid out that way.
/// `called` says that some program calls the function itself, so it has to stay. `zeros` names the parameters that are
/// zero in every material there is: they become constants, and a BSDF they turn off is left out, with what it reads. A comment ahead of the two says which kinds of BSDF the function has, for the checks.
bool SplitAtLights(std::string &code, std::string const &name, std::map<std::string, std::vector<std::string>> const &signatures, bool called,
                   std::set<std::string> const &zeros, std::string &split, bool &ownFrame, bool &coated, bool walk, bool &walked)
{
    const size_t at = code.find("\nvoid " + name + "(");
    if (at == std::string::npos) {
        return false;
    }
    const size_t open = code.find('(', at), close = code.find(')', open), first = code.find('{', close);
    if (close == std::string::npos || first == std::string::npos) {
        return false;
    }
    size_t last = first;
    for (int depth = 0; last < code.size(); ++last) {
        if (code[last] == '{') {
            ++depth;
        } else if (code[last] == '}' && --depth == 0) {
            break;
        }
    }
    if (last >= code.size()) {
        return false;
    }
    const std::string parameters = code.substr(open + 1, close - open - 1);
    const std::vector<std::string> lines = SplitChar(code.substr(first + 1, last - first - 1), '\n');
    auto find = [&](size_t from, size_t to, std::string const &start) {
        for (size_t i = from; i < to && i < lines.size(); ++i) {
            if (StartsWith(Strip(lines[i]), start)) {
                return i;
            }
        }
        return lines.size();
    };
    const size_t loop = find(0, lines.size(), "// Light loop"), head = find(loop, lines.size(), "for (");
    if (head + 1 >= lines.size() || Strip(lines[head + 1]) != "{") {
        return false;
    }
    size_t end = head + 1;
    for (int depth = 0; end < lines.size(); ++end) {
        for (char c : lines[end]) {
            depth += c == '{' ? 1 : c == '}' ? -1 : 0;
        }
        if (depth == 0) {
            break;
        }
    }
    const size_t closure = find(head, end, "ClosureData closureData = ClosureData("), sum = find(closure, end, "// Accumulate");
    if (end >= lines.size() || closure >= end || sum + 1 >= end) {
        return false;
    }
    auto inside = [](std::string const &line) {
        const size_t a = line.find('('), b = line.rfind(')');
        return a == std::string::npos || b == std::string::npos || b < a ? std::string() : line.substr(a + 1, b - a - 1);
    };
    // ClosureData(kind, L, V, N, P, occlusion), with an occlusion that is 1 and stays 1.
    const std::vector<std::string> made = Arguments(inside(lines[closure].substr(lines[closure].find('=') + 1)));
    if (made.size() != 6 || made[0] != "CLOSURE_TYPE_REFLECTION" || made[1] != "L" || made[2] != "V" || made[5] != "occlusion") {
        return false;
    }
    // Known to be zero, or false, whatever the hit.
    auto zero = [&](std::string const &e) {
        if (e.empty() || e == "true" || e.find('(') != std::string::npos) {
            return false;
        }
        return zeros.count(e) != 0 || (IsLiteral(e) && (e == "false" || std::atof(e.c_str()) == 0.0));
    };
    std::set<std::string> isotropic;        // roughness pairs made with no anisotropy
    {
        bool one = false;
        for (size_t i = 0; i < closure; ++i) {
            const std::string line = Strip(lines[i]);
            if (line == "float occlusion = 1.0;") {
                one = true;
            } else if (StartsWith(line, "occlusion ") || StartsWith(line, "occlusion=")) {
                return false;
            } else if (i < loop && StartsWith(line, "mx_roughness_anisotropy(")) {
                const std::vector<std::string> a = Arguments(inside(line));
                if (a.size() == 3 && zero(a[1])) {
                    isotropic.insert(a[2]);
                }
            }
        }
        if (!one) {
            return false;
        }
    }
    std::string result;
    {
        const std::string line = Strip(lines[sum + 1]);     // <surface>.color += lightShader.intensity * <bsdf>.response;
        const size_t times = line.find(" * "), tail = line.rfind(".response;");
        if (line.find(".color += lightShader.intensity * ") == std::string::npos || tail == std::string::npos || tail != line.size() - 10) {
            return false;
        }
        result = line.substr(times + 3, tail - times - 3);
    }
    const std::string g = "g_" + name + "_";
    std::vector<std::string> globals = {"float " + g + "op, " + g + "tr, " + g + "trs; uint " + g + "act;"}, keep;
    std::map<std::string, std::string> kept;      // type and expression -> the global that keeps it
    auto capture = [&](std::string const &type, std::string const &expression) {
        if (IsLiteral(expression)) {
            return expression;
        }
        const std::string key = type + " " + expression;
        auto found = kept.find(key);
        if (found != kept.end()) {
            return found->second;
        }
        const std::string global = g + std::to_string(kept.size());
        globals.push_back(type + " " + global + ";");
        keep.push_back("    " + global + " = " + expression + ";");
        kept[key] = global;
        return global;
    };
    // What can reach the result whatever the hit: a mix whose amount is known to be zero, or one, has one side only, and a
    // BSDF whose weight is known to be zero, or that only refracts, gives nothing.
    std::set<std::string> live = {result};
    std::string mainNormal, coat;
    // The BSDF that refracts, if there is one: its weight and colour, the lobe that reflects at the same interface, and how
    // much of that lobe's response is the glass's (see the end of _responde).
    std::string glass, glassWeight, glassTint, glassFace, glassShare;
    // Light that goes in and comes out elsewhere is the engine's too (`walk`): its random walk takes the BSDF's share,
    // colour and radius, and the BSDF answers nothing here.
    std::string deep, deepWeight, deepColor, deepRadius;
    std::set<std::string> tops;
    std::map<std::string, std::string> faceOf;     // a BSDF -> what is layered on it, or on the mix it is in
    {
        struct Call {
            std::string function, out;
            std::vector<std::string> arguments, inputs;
            std::map<std::string, std::string> named;
        };
        std::vector<Call> calls;
        std::set<std::string> all;
        for (size_t i = closure + 1; i < sum; ++i) {
            const std::string line = Strip(lines[i]);
            if (StartsWith(line, "BSDF ") && line.find(" = BSDF(") != std::string::npos) {
                all.insert(line.substr(5, line.find(" = ") - 5));
                continue;
            }
            const size_t paren = line.find('(');
            Call call;
            call.function = line.substr(0, std::min(paren, line.size()));
            call.arguments = Arguments(inside(line));
            auto signature = signatures.find(call.function);
            if (paren == std::string::npos || signature == signatures.end() || signature->second.size() != call.arguments.size() ||
                call.arguments.size() < 2) {
                continue;
            }
            call.out = call.arguments.back();
            for (size_t j = 1; j + 1 < call.arguments.size(); ++j) {
                if (all.count(call.arguments[j])) {
                    call.inputs.push_back(call.arguments[j]);
                } else {
                    const std::vector<std::string> parameter = SplitSpace(signature->second[j]);
                    call.named[parameter.empty() ? std::string() : parameter.back()] = call.arguments[j];
                }
            }
            calls.push_back(call);
        }
        // A coat: the result is a layer with one glossy lobe on top, or that under a layer of something else (fuzz).
        // What is on top of any layer has something under it to let light into (`tops`), which a metal has not.
        for (Call const &call : calls) {
            if (call.function == "mx_layer_bsdf" && call.inputs.size() == 2) {
                tops.insert(call.arguments[1]);
            }
        }
        // Up from each BSDF, through mixes and through layers it is on top of (a volume under it, say), to the first
        // layer it is under.
        for (Call const &leaf : calls) {
            std::string below = leaf.out;
            for (int depth = 0; depth < 6 && !faceOf.count(leaf.out); ++depth) {
                const Call *parent = nullptr;
                for (Call const &call : calls) {
                    if (std::find(call.inputs.begin(), call.inputs.end(), below) != call.inputs.end()) {
                        parent = &call;
                    }
                }
                if (!parent) {
                    break;
                }
                if (parent->function == "mx_layer_bsdf" && parent->arguments.size() > 2 && parent->arguments[2] == below) {
                    faceOf[leaf.out] = parent->arguments[1];
                }
                below = parent->out;
            }
        }
        std::string under = result;
        for (int depth = 0; depth < 4 && coat.empty(); ++depth) {
            std::string next;
            for (Call const &call : calls) {
                if (call.out == under && call.function == "mx_layer_bsdf" && call.inputs.size() == 2) {
                    next = call.arguments[2];
                    for (Call const &top : calls) {
                        if (top.out == call.arguments[1] && (top.function == "mx_dielectric_bsdf" || top.function == "mx_generalized_schlick_bsdf")) {
                            coat = top.out;
                        } else if (top.out == call.arguments[1] && !top.inputs.empty()) {
                            next.clear();
                        }
                    }
                }
            }
            if (next.empty()) {
                break;
            }
            under = next;
        }
        std::map<std::string, int> uses;
        for (auto call = calls.rbegin(); call != calls.rend(); ++call) {
            if (!live.count(call->out)) {
                continue;
            }
            if (call->inputs.empty()) {
                const bool refracts = (call->function == "mx_generalized_schlick_bsdf" || call->function == "mx_dielectric_bsdf") &&
                                      call->named.count("scatter_mode") && call->named["scatter_mode"] == "1";
                if (call->named.count("N") && !refracts && !(call->named.count("weight") && zero(call->named["weight"]))) {
                    ++uses[call->named["N"]];
                }
            } else if (call->function == "mx_mix_bsdf" && call->arguments.size() == 5 && call->inputs.size() == 2) {     // (closure, fg, bg, mix, out)
                const std::string &amount = call->arguments[3];
                const bool one = IsLiteral(amount) && amount.find('(') == std::string::npos && std::atof(amount.c_str()) == 1.0;
                if (!zero(amount)) {
                    live.insert(call->arguments[1]);
                }
                if (!one) {
                    live.insert(call->arguments[2]);
                }
            } else {
                live.insert(call->inputs.begin(), call->inputs.end());
            }
        }
        // When every BSDF that counts has the same normal, the frame of the hit is made on it, so in that frame it is a
        // constant. With several (a coat over a bumped base) the frame stays the engine's: a light can be under one normal
        // and over another, and the engine only asks about lights over the normal of its frame.
        if (uses.size() == 1 && !IsLiteral(uses.begin()->first)) {
            mainNormal = uses.begin()->first;
        }
    }
    ownFrame = !mainNormal.empty();
    const std::string up = "vec3(0.0, 0.0, 1.0)";
    auto direction = [&](std::string const &expression) {
        return ownFrame && expression == mainNormal ? up : capture("vec3", "(" + expression + ") * g_mtlx_B");
    };
    std::vector<std::string> respond, reach;      // reach: in the order of the graph; it is written out backwards
    // What the engine should sample with: each BSDF's share of the result (`share`, as reach), then what each adds (`hint`).
    std::vector<std::string> share, hint;
    std::vector<std::string> declared, active;    // active: for each leaf, when it counts
    std::vector<std::string> normals;             // the normals of the lean leaves, as kept
    std::vector<std::pair<std::string, unsigned>> groups;   // GGX terms: how to make each, and the leaves that use it
    std::set<std::string> lean, own;
    bool closureNormal = false;
    for (size_t i = closure + 1; i < sum; ++i) {
        const std::string line = Strip(lines[i]);
        if (line.empty() || StartsWith(line, "//")) {
            continue;
        }
        if (StartsWith(line, "BSDF ") && line.find(" = BSDF(") != std::string::npos) {
            declared.push_back(line.substr(5, line.find(" = ") - 5));
            respond.push_back("    " + line);
            continue;
        }
        const size_t paren = line.find('(');
        if (paren == std::string::npos || line.size() < 2 || line.compare(line.size() - 2, 2, ");") != 0) {
            return false;
        }
        const std::string function = line.substr(0, paren);
        const std::vector<std::string> arguments = Arguments(inside(line));
        auto signature = signatures.find(function);
        if (signature == signatures.end() || signature->second.size() != arguments.size() || arguments.size() < 2 ||
            arguments[0] != "closureData" || declared.empty() || arguments.back() != declared.back()) {
            return false;
        }
        const std::string out = arguments.back();
        if (!live.count(out)) {
            continue;       // it keeps the value it was declared with, and nothing reads it
        }
        std::vector<std::string> inputs;       // the BSDFs this one is made of
        std::map<std::string, std::string> named, types;       // the other arguments, by the name of their parameter
        for (size_t j = 1; j + 1 < arguments.size(); ++j) {
            if (std::find(declared.begin(), declared.end(), arguments[j]) != declared.end()) {
                inputs.push_back(arguments[j]);
                continue;
            }
            const std::vector<std::string> parameter = SplitSpace(signature->second[j]);
            if (parameter.size() < 2 || !PLAIN.count(parameter[parameter.size() - 2])) {
                return false;
            }
            named[parameter.back()] = arguments[j];
            types[parameter.back()] = parameter[parameter.size() - 2];
        }
        if (!inputs.empty()) {      // a mix, a layer, a product
            std::vector<std::string> call = {"cd"};
            for (size_t j = 1; j + 1 < arguments.size(); ++j) {
                const bool input = std::find(inputs.begin(), inputs.end(), arguments[j]) != inputs.end();
                const std::vector<std::string> parameter = SplitSpace(signature->second[j]);
                call.push_back(input ? arguments[j] : capture(parameter[parameter.size() - 2], arguments[j]));
            }
            call.push_back(out);
            respond.push_back("    " + function + "(" + Join(call, ", ") + ");");
            if (function == "mx_mix_bsdf" && arguments.size() == 5 && inputs.size() == 2) {     // (closure, fg, bg, mix, out)
                share.push_back("    mxs_" + arguments[1] + " += mxs_" + out + " * (" + arguments[3] + "); mxs_" + arguments[2] + " += mxs_" + out +
                                " * (1.0 - (" + arguments[3] + "));");
                reach.push_back("    if (mxl_" + out + ") { mxl_" + arguments[1] + " = mxl_" + arguments[1] + " || (" + arguments[3] +
                                ") != 0.0; mxl_" + arguments[2] + " = mxl_" + arguments[2] + " || (" + arguments[3] + ") != 1.0; }");
            } else {
                std::string all;
                for (std::string const &input : inputs) {
                    all += " mxl_" + input + " = true;";
                }
                reach.push_back("    if (mxl_" + out + ") {" + all + " }");
                for (std::string const &input : inputs) {
                    share.push_back("    mxs_" + input + " += mxs_" + out + ";");
                }
            }
            continue;
        }
        if (active.size() >= 30) {
            return false;
        }
        const std::string bit = std::to_string(1u << active.size()) + "u", when = "    if ((act & " + bit + ") != 0u) ";
        auto has = [&](std::initializer_list<const char *> names) {
            for (const char *n : names) {
                if (!named.count(n)) {
                    return false;
                }
            }
            return true;
        };
        auto kept_ = [&](const char *n) { return capture(types[n], named[n]); };
        // The normal of a lean leaf, turned to the viewer as MaterialX does, and its cosines.
        auto normal = [&]() {
            const std::string n = direction(named["N"]);
            size_t k = std::find(normals.begin(), normals.end(), n) - normals.begin();
            if (k == normals.size()) {
                normals.push_back(n);
            }
            return std::to_string(k);
        };
        // A roughness made with no anisotropy, or a constant with both numbers the same.
        auto round = [&]() {
            const std::string r = named["roughness"];
            if (isotropic.count(r)) {
                return true;
            }
            const std::vector<std::string> pair = IsLiteral(r) && StartsWith(r, "vec2(") ? Arguments(r.substr(5, r.size() - 6)) : std::vector<std::string>();
            return pair.size() == 1 || (pair.size() == 2 && std::atof(pair[0].c_str()) == std::atof(pair[1].c_str()));
        };
        auto ggx = [&]() {
            const std::string k = normal(), r = kept_("roughness");
            const std::string make = round()
                                         ? "mxr_ggx_iso(n" + k + ", " + r + ", h, nv" + k + ", nl" + k + ")"
                                         : "mxr_ggx(n" + k + ", " + direction(named["X"]) + ", " + r + ", h, nv" + k + ", nl" + k + ")";
            size_t m = 0;
            while (m < groups.size() && groups[m].first != make) {
                ++m;
            }
            if (m == groups.size()) {
                groups.push_back({make, 0u});
            }
            groups[m].second |= 1u << active.size();
            return "gg" + std::to_string(m);
        };
        const bool microfacet = has({"weight", "roughness", "thinfilm_thickness", "thinfilm_ior", "N", "X", "distribution"}) &&
                                types["roughness"] == "vec2" && named["distribution"] == "0";
        std::string counts = "(" + (named.count("weight") ? named["weight"] : std::string("1.0")) + ") >= M_FLOAT_EPS";
        // A lobe that only refracts, or with a weight of zero, gives nothing here whatever the hit: MaterialX returns at once.
        const bool never = (named.count("weight") && (zero(named["weight"]) || (IsLiteral(named["weight"]) && std::atof(named["weight"].c_str()) < 1e-8))) ||
                           ((function == "mx_generalized_schlick_bsdf" || function == "mx_dielectric_bsdf") && named.count("scatter_mode") &&
                            named["scatter_mode"] == "1");
        // The Fresnel term: MaterialX's function for the model, or the one that looks for a thin film when there may be one.
        const bool bare = microfacet && (zero(named["thinfilm_thickness"]) ||
                                         (IsLiteral(named["thinfilm_thickness"]) && std::atof(named["thinfilm_thickness"].c_str()) <= 0.0));
        auto fresnel = [&](std::string const &plain, std::string const &made) {
            if (bare) {
                return plain;
            }
            lean.insert("film");
            return "mx_compute_fresnel(vh, " + made + ", " + kept_("thinfilm_thickness") + ", " + kept_("thinfilm_ior") + "))";
        };
        if (never) {
            const bool opaque = function == "mx_conductor_bsdf" || function == "mx_oren_nayar_diffuse_bsdf" || function == "mx_burley_diffuse_bsdf" ||
                                function == "mx_translucent_bsdf" || function == "mx_subsurface_bsdf";
            if (function != "mx_generalized_schlick_bsdf" && function != "mx_dielectric_bsdf" && function != "mx_sheen_bsdf" && !opaque) {
                return false;       // what it leaves in its result is not known here
            }
            if (opaque) {
                respond.back() = "    BSDF " + out + " = BSDF(vec3(0.0), vec3(0.0));";
            }
            counts = "false";
            lean.insert("never");
            if (glass.empty() && named.count("scatter_mode") && named["scatter_mode"] == "1" &&
                !(named.count("weight") && (zero(named["weight"]) || (IsLiteral(named["weight"]) && std::atof(named["weight"].c_str()) < 1e-8)))) {
                // It only refracts. The engine's own glass does that, and what reflects at that interface is the lobe
                // layered on top of this one, or of the mix this one is in.
                glass = out;
                glassWeight = named.count("weight") ? named["weight"] : std::string("1.0");
                glassTint = named.count("tint") ? named["tint"] : named.count("color0") ? named["color0"] : std::string("vec3(1.0)");
                glassFace = faceOf.count(out) ? faceOf[out] : std::string();
                glassShare = "mxs_" + out + " * (" + glassWeight + ")";
                lean.insert("glass");
            }
        } else if (function == "mx_generalized_schlick_bsdf" && microfacet && has({"color0", "color82", "color90", "exponent", "scatter_mode"})) {
            counts += " && (" + named["scatter_mode"] + ") != 1";
            if (glass.empty() && named["scatter_mode"] == "2") {      // it reflects and refracts: the whole interface
                glass = glassFace = out;
                glassWeight = named["weight"];
                glassTint = named["color0"];
                glassShare = "mxs_" + out;
                lean.insert("glass");
            }
            const std::string made = "mx_init_fresnel_schlick(max(" + kept_("color0") + ", 0.0), max(" + kept_("color82") + ", 0.0), max(" +
                                     kept_("color90") + ", 0.0), " + kept_("exponent");
            respond.push_back(when + "mxr_schlick(" + ggx() + ", " + fresnel("mx_fresnel_hoffman_schlick(vh, " + made + ", 0.0, 1.5))", made) + ", " +
                              kept_("weight") + ", " + kept_("color0") + ", " + kept_("color90") + ", " + out + ");");
            lean.insert(round() ? "schlick" : "schlick-x");
        } else if (function == "mx_dielectric_bsdf" && microfacet && has({"tint", "ior", "scatter_mode"})) {
            counts += " && (" + named["scatter_mode"] + ") != 1";
            if (glass.empty() && named["scatter_mode"] == "2") {
                glass = glassFace = out;
                glassWeight = named["weight"];
                glassTint = named["tint"];
                glassShare = "mxs_" + out;
                lean.insert("glass");
            }
            respond.push_back(when + "mxr_dielectric(" + ggx() + ", " +
                              fresnel("vec3(mx_fresnel_dielectric(vh, " + kept_("ior") + "))", "mx_init_fresnel_dielectric(" + kept_("ior")) + ", " +
                              kept_("weight") + ", " + kept_("tint") + ", " + kept_("ior") + ", " + out + ");");
            lean.insert(round() ? "dielectric" : "dielectric-x");
        } else if (function == "mx_conductor_bsdf" && microfacet && has({"ior_n", "ior_k"})) {
            respond.back() = "    BSDF " + out + " = BSDF(vec3(0.0), vec3(0.0));";      // it lets nothing through, whatever its weight
            const std::string nk = kept_("ior_n") + ", " + kept_("ior_k");
            respond.push_back(when + "mxr_conductor(" + ggx() + ", " +
                              fresnel("mx_fresnel_conductor(vh, " + nk + ")", "mx_init_fresnel_conductor(" + nk) + ", " + kept_("weight") + ", " + out + ");");
            lean.insert(round() ? "conductor" : "conductor-x");
        } else if (function == "mx_oren_nayar_diffuse_bsdf" && has({"weight", "color", "roughness", "N", "energy_compensation"})) {
            const std::string k = normal();
            respond.back() = "    BSDF " + out + " = BSDF(vec3(0.0), vec3(0.0));";
            respond.push_back(when + "mxr_oren_nayar(nv" + k + ", nl" + k + ", lv, " + kept_("weight") + ", " + kept_("color") + ", " +
                              kept_("roughness") + ", " + kept_("energy_compensation") + ", " + out + ");");
            lean.insert("oren_nayar");
        } else if (function == "mx_subsurface_bsdf" && walk && deep.empty() && has({"weight", "color", "radius"}) && types["color"] == "vec3" &&
                   types["radius"] == "vec3") {
            // Nothing, but for mtlx_entra: then it is its weight alone, and what comes of that is what the layers above let in.
            respond.back() = "    BSDF " + out + " = BSDF(vec3(g_mtlx_un * (" + kept_("weight") + ")), vec3(0.0));";
            deep = out;
            deepWeight = named["weight"];
            deepColor = named["color"];
            deepRadius = named["radius"];
            lean.insert("walk");
        } else {        // MaterialX's own function, with its directions in the frame of the hit; it looks at its weight itself
            std::vector<std::string> call = {"cd"};
            for (size_t j = 1; j + 1 < arguments.size(); ++j) {
                const std::vector<std::string> parameter = SplitSpace(signature->second[j]);
                const std::string type = parameter[parameter.size() - 2], n = parameter.back();
                call.push_back(type == "vec3" && (n == "N" || n == "X") ? direction(arguments[j]) : capture(type, arguments[j]));
            }
            call.push_back(out);
            respond.push_back(when + function + "(" + Join(call, ", ") + ");");
            counts = "true";
            closureNormal = true;
            own.insert(function);
        }
        if (!never) {
            const std::string w = "    if (mxl_" + out + " && " + counts + ") { float w = mxs_" + out + " * (" +
                                  (named.count("weight") ? named["weight"] : std::string("1.0")) + "); ";
            if (out == coat && microfacet) {
                coated = true;
                hint.push_back(w + "mxh_b = w; mxh_br = mxh_rug(" + named["roughness"] + "); }");
            } else if (function == "mx_conductor_bsdf" && microfacet && has({"ior_n", "ior_k"})) {
                hint.push_back(w + "mxh_m += w; mxh_mc += w * mxh_f0(" + named["ior_n"] + ", " + named["ior_k"] + "); mxh_r += w * mxh_rug(" +
                               named["roughness"] + "); mxh_rw += w; }");
            } else if (function == "mx_dielectric_bsdf" && microfacet && has({"ior"})) {
                hint.push_back(w + "mxh_i += w * (" + named["ior"] + "); mxh_iw += w; mxh_r += w * mxh_rug(" + named["roughness"] + "); mxh_rw += w; }");
            } else if (function == "mx_generalized_schlick_bsdf" && microfacet && has({"color0"}) && !tops.count(out)) {
                hint.push_back(w + "mxh_m += w; mxh_mc += w * (" + named["color0"] + "); mxh_r += w * mxh_rug(" + named["roughness"] + "); mxh_rw += w; }");
            } else if (function == "mx_generalized_schlick_bsdf" && microfacet && has({"color0"})) {
                hint.push_back(w + "mxh_i += w * mxh_ior(" + named["color0"] + "); mxh_iw += w; mxh_r += w * mxh_rug(" + named["roughness"] +
                               "); mxh_rw += w; }");
            } else if ((function == "mx_oren_nayar_diffuse_bsdf" || function == "mx_burley_diffuse_bsdf" || function == "mx_translucent_bsdf" ||
                        function == "mx_subsurface_bsdf") && has({"color"}) && types["color"] == "vec3") {
                hint.push_back(w + "mxh_d += w * (" + named["color"] + "); mxh_dw += w; }");
            } else {
                hint.push_back(w + "mxh_x += w; }");
            }
        }
        active.push_back(out == deep ? std::string("0u") : "(mxl_" + out + " && " + counts + " ? " + bit + " : 0u)");
    }
    if (active.empty() || std::find(declared.begin(), declared.end(), result) == declared.end()) {
        return false;
    }
    // What the surface does to its colour after the lights: <surface>.color *= <opacity>;
    std::string opacity = "1.0";
    for (size_t i = end + 1; i < lines.size(); ++i) {
        const std::string line = Strip(lines[i]);
        const size_t times = line.find(".color *= ");
        if (times != std::string::npos && line.back() == ';') {
            opacity = line.substr(times + 10, line.size() - times - 11);
        }
    }
    const std::string closureN = closureNormal ? direction(made[3]) : up;
    std::vector<std::string> text = {"// " + name + ": lean " + (lean.empty() ? std::string("none") : Join(std::vector<std::string>(lean.begin(), lean.end()), " ")) + "; own " +
                                     (own.empty() ? std::string("none") : Join(std::vector<std::string>(own.begin(), own.end()), " "))};
    text.insert(text.end(), globals.begin(), globals.end());
    std::vector<std::string> given = Arguments(parameters), constants;
    for (std::string &parameter : given) {
        const std::vector<std::string> words = SplitSpace(parameter);
        if (words.size() == 2 && zeros.count(words[1])) {
            constants.push_back("    const " + words[0] + " " + words[1] + " = " + (words[0] == "bool" ? "false" : words[0] == "int" ? "0" : "0.0") + ";");
            parameter += "_given";
        }
    }
    text.push_back("void " + name + "_prepara(" + Join(given, ", ") + ")");
    text.push_back("{");
    text.insert(text.end(), constants.begin(), constants.end());
    text.insert(text.end(), lines.begin(), lines.begin() + std::min(loop, lines.size()));
    // A normal of no length (an input left at zero) leaves the engine's frame as it is.
    if (ownFrame) {
        text.push_back("    if (dot(" + mainNormal + ", " + mainNormal + ") > 0.0) g_mtlx_B = mx_retina_frame(mx_forward_facing_normal(normalize(" +
                       mainNormal + "), V));");
    }
    text.insert(text.end(), keep.begin(), keep.end());
    text.push_back("    " + g + "op = " + opacity + ";");
    for (std::string const &name : declared) {
        text.push_back("    bool mxl_" + name + " = " + (name == result ? "true" : "false") + ";");
    }
    text.insert(text.end(), reach.rbegin(), reach.rend());
    text.push_back("    " + g + "act = " + Join(active, " | ") + ";");
    // The engine picks its directions with its own layers. They are told what this surface is like, as far as they can
    // be: the colour and share of what scatters and of the metal, how rough and how refractive the gloss is, the coat.
    for (std::string const &name : declared) {
        text.push_back("    float mxs_" + name + " = " + (name == result ? "1.0" : "0.0") + ";");
    }
    text.insert(text.end(), share.rbegin(), share.rend());
    text.push_back("    vec3 mxh_d = vec3(0.0), mxh_mc = vec3(0.0); float mxh_dw = 0.0, mxh_x = 0.0, mxh_m = 0.0, mxh_r = 0.0, mxh_rw = 0.0, mxh_i = 0.0, mxh_iw = 0.0, mxh_b = 0.0, mxh_br = 0.0;");
    text.insert(text.end(), hint.begin(), hint.end());
    // A surface with neither (sheen alone, say, or sheen on a gloss) scatters wide all the same: grey.
    // Refraction is the engine's: it takes the path through its own glass this often (Sup.trans), reflection at that
    // interface included, with the BSDF's colour. _responde answers for the rest of the times.
    if (glass.empty()) {
        text.push_back("    " + g + "tr = 0.0; " + g + "trs = 0.0; g_mtlx_pista.trans = 0.0;");
    } else {
        text.push_back("    " + g + "tr = mxl_" + glass + " && (" + glassWeight + ") >= M_FLOAT_EPS ? clamp(mxs_" + glass + " * (" + glassWeight +
                       "), 0.0, 1.0) : 0.0; " + g + "trs = " + g + "tr > 0.0 ? clamp(" + glassShare + ", 0.0, 1.0) : 0.0;");
        text.push_back("    g_mtlx_pista.trans = " + g + "tr; g_mtlx_pista.tinte = clamp(" + glassTint + ", 0.0, 1.0);");
    }
    if (deep.empty()) {
        text.push_back("    g_mtlx_pista.dentro = 0.0;");
    } else {
        walked = true;
        text.push_back("    g_mtlx_pista.dentro = mxl_" + deep + " && (" + deepWeight + ") >= M_FLOAT_EPS ? clamp(mxs_" + deep + " * (" + deepWeight +
                       "), 0.0, 1.0) : 0.0; g_mtlx_pista.piel = clamp(" + deepColor + ", 0.0, 1.0); g_mtlx_pista.radio = max(" + deepRadius + ", vec3(0.0));");
    }
    text.push_back("    float mxh_w = mxh_dw + mxh_m;");
    text.push_back("    g_mtlx_pista.hay = true; g_mtlx_pista.base = mxh_w > 0.0 ? clamp((mxh_d + mxh_mc) / mxh_w, 0.0, 1.0) : vec3(0.5 * min(mxh_x, 1.0)); "
                   "g_mtlx_pista.metal = mxh_w > 0.0 ? mxh_m / mxh_w : 0.0; g_mtlx_pista.rug = mxh_rw > 0.0 ? clamp(mxh_r / mxh_rw, 0.0, 1.0) : 1.0; "
                   "g_mtlx_pista.ior = mxh_iw > 0.0 ? max(mxh_i / mxh_iw, 1.0) : 1.0; g_mtlx_pista.barniz = clamp(mxh_b, 0.0, 1.0); g_mtlx_pista.barniz_rug = mxh_br;");
    text.insert(text.end(), lines.begin() + end + 1, lines.end());
    text.push_back("}");
    text.push_back("vec3 " + name + "_responde(vec3 o, vec3 i)");
    text.push_back("{");
    text.push_back("    vec3 h = normalize(o + i); float vh = clamp(dot(o, h), M_FLOAT_EPS, 1.0), lv = clamp(dot(i, o), M_FLOAT_EPS, 1.0);");
    text.push_back("    uint act = " + g + "act;");
    text.push_back("    ClosureData cd = ClosureData(CLOSURE_TYPE_REFLECTION, i, o, " + closureN + ", vec3(0.0), 1.0);");
    for (size_t k = 0; k < normals.size(); ++k) {
        const std::string n = std::to_string(k);
        // mtlx_evalua has seen that the view is above the main normal; another normal is turned to it as MaterialX does.
        text.push_back((normals[k] == up ? "    const vec3 n" + n + " = " + up + ";" : "    vec3 n" + n + " = mx_forward_facing_normal(" + normals[k] + ", o);") +
                       " float nv" + n + " = clamp(dot(n" + n + ", o), M_FLOAT_EPS, 1.0), nl" + n + " = clamp(dot(n" + n + ", i), M_FLOAT_EPS, 1.0);");
    }
    for (size_t m = 0; m < groups.size(); ++m) {
        const std::string n = std::to_string(m);
        text.push_back("    MxrGgx gg" + n + "; if ((act & " + std::to_string(groups[m].second) + "u) != 0u) gg" + n + " = " + groups[m].first + ";");
    }
    text.insert(text.end(), respond.begin(), respond.end());
    if (glass.empty()) {
        text.push_back("    return " + result + ".response * " + g + "op;");
    } else {
        // The engine goes through its glass `tr` of the times and comes here the rest. What it reflects there is taken
        // out of this answer, and the answer is raised so that the two together are the surface.
        text.push_back("    vec3 r = " + result + ".response * " + g + "op; float t = " + g + "tr;");
        text.push_back(std::string("    if (t > 0.0) r = t < 1.0 ? max(r") + (glassFace.empty() ? "" : " - " + g + "trs * " + glassFace + ".response") +
                       ", vec3(0.0)) / (1.0 - t) : vec3(0.0);");
        text.push_back("    return r;");
    }
    text.push_back("}");
    if (!called) {      // a program that has the node inside a larger graph still calls it whole
        code = code.substr(0, at + 1) + code.substr(last + 1);
    }
    split += Join(text, "\n") + "\n\n";
    return true;
}

std::string JsonString(std::string const &s)
{
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char buffer[8];
            std::snprintf(buffer, sizeof buffer, "\\u%04x", c);
            out += buffer;
        } else {
            out += c;
        }
    }
    return out + "\"";
}

std::string FirstLine(std::string const &s)
{
    return s.substr(0, std::min(s.find('\n'), size_t(200))).substr(0, 200);
}

} // namespace

Result Generate(std::vector<Spec> const &specs, Options const &options)
{
    Result result;
    mx::DocumentPtr stdlib = mx::createDocument();
    if (options.libraries) {
        stdlib->copyContentFrom(options.libraries);
    } else {
        mx::loadLibraries({"libraries"}, options.search, stdlib);
    }
    mx::ShaderGeneratorPtr gen = mx::VkShaderGenerator::create();
    mx::DefaultColorManagementSystemPtr cms = mx::DefaultColorManagementSystem::create(gen->getTarget());
    cms->loadLibrary(stdlib);
    gen->setColorManagementSystem(cms);
    // Values that carry a unit are converted to the scene's.
    mx::UnitSystemPtr units = mx::UnitSystem::create(gen->getTarget());
    mx::UnitConverterRegistryPtr registry = mx::UnitConverterRegistry::create();
    for (const char *kind : {"distance", "angle"}) {
        mx::UnitTypeDefPtr unitType = stdlib->getUnitTypeDef(kind);
        registry->addUnitConverter(unitType, mx::LinearUnitConverter::create(unitType));
    }
    units->loadLibrary(stdlib);
    units->setUnitConverterRegistry(registry);
    gen->setUnitSystem(units);
    mx::GenContext context(gen), surfaceContext(gen);
    for (mx::GenContext *c : {&context, &surfaceContext}) {
        c->registerSourceCodeSearchPath(options.search);
        c->getOptions().targetColorSpaceOverride = "lin_rec709";
        c->getOptions().targetDistanceUnit = options.distanceUnit;
    }
    // Surface shaders: one light whose direction Retina sets, no environment. The generated code is then
    // f(V, L) cos + emission.
    surfaceContext.getOptions().hwSpecularEnvironmentMethod = mx::SPECULAR_ENVIRONMENT_NONE;
    surfaceContext.getOptions().hwMaxActiveLightSources = 1;

    Stripper strip;
    strip.transmission = std::find(options.keep.begin(), options.keep.end(), "TRANSMISSION") == options.keep.end();
    strip.indirect = std::find(options.keep.begin(), options.keep.end(), "INDIRECT") == options.keep.end();
    const std::set<std::string> derivatives = {"dFdx", "dFdy", "fwidth"};
    const std::set<std::string> lookups = {"texture", "textureLod", "textureSize"};

    std::vector<std::string> shared, macros, bodies, kinds;
    std::set<std::string> seen;
    std::vector<std::pair<std::string, std::string>> geomprops;     // name in the vertex data, GLSL type; in order of first use
    std::vector<Program> &programs = result.programs;
    for (size_t k = 0; k < specs.size(); ++k) {
        Spec const &spec = specs[k];
        const std::string label = spec.path + "::" + spec.element;
        Program program;
        program.program = unsigned(k + 1);
        program.file = spec.path;
        program.element = spec.element;
        try {
            mx::DocumentPtr doc = mx::createDocument();
            if (spec.document) {
                doc->copyContentFrom(spec.document);
            } else {
                mx::readFromXmlFile(doc, spec.path, options.search);
            }
            doc->importLibrary(stdlib);
            mx::ElementPtr elem = doc->getDescendant(spec.element);
            if (!elem) {
                throw Unsupported(label + ": no such element");
            }
            mx::TypedElementPtr typed = elem->asA<mx::TypedElement>();
            if (!typed) {
                throw std::runtime_error(label + ": an element without a type");
            }
            const std::string type = typed->getType();
            const bool surface = type == "surfaceshader" || type == "material";
            if (!surface && !GLSL_TYPE.count(type)) {
                throw Unsupported(label + ": output of type " + type + "; only patterns and surface shaders so far");
            }
            mx::ShaderPtr shader = gen->generate("p" + std::to_string(k), elem, surface ? surfaceContext : context);
            const std::string src = ReplaceAll(shader->getSourceCode(mx::Stage::PIXEL), "\r\n", "\n");
            const mx::ShaderStage &stage = shader->getStage(mx::Stage::PIXEL);
            if (Calls(src, derivatives)) {
                program.needs.push_back("derivatives");
            }
            std::vector<std::string> consts, privates;
            for (auto const &block : stage.getUniformBlocks()) {
                const mx::VariableBlock &b = *block.second;
                for (size_t j = 0; j < b.size(); ++j) {
                    const mx::ShaderPort *u = b[j];
                    const std::string t = u->getType().getName();
                    if (t == "filename") {
                        Image image;
                        image.name = u->getVariable();
                        image.file = u->getValue() ? u->getValue()->getValueString() : std::string();
                        image.path = u->getPath();
                        program.images.push_back(image);
                        continue;
                    }
                    if (block.first != "PublicUniforms") {
                        privates.push_back(u->getVariable());
                        continue;
                    }
                    auto closure = CLOSURE_ZERO.find(t);
                    if (closure != CLOSURE_ZERO.end()) {
                        consts.push_back("  const " + t + " " + u->getVariable() + " = " + closure->second + ";");
                        continue;
                    }
                    auto known = GLSL_TYPE.find(t);
                    if (known == GLSL_TYPE.end()) {
                        throw UnknownType(t);
                    }
                    const std::string glsl = known->second;
                    std::vector<double> values;
                    {
                        // Is it the value its node has when the document gives none?
                        const std::string path = u->getPath();
                        const size_t slash = path.rfind('/');
                        mx::ElementPtr owner = slash == std::string::npos ? nullptr : doc->getDescendant(path.substr(0, slash));
                        mx::NodePtr node = owner ? owner->asA<mx::Node>() : nullptr;
                        mx::NodeDefPtr def = node ? node->getNodeDef() : nullptr;
                        mx::InputPtr standard = def ? def->getActiveInput(path.substr(slash + 1)) : nullptr;
                        std::vector<double> mine, theirs;
                        // One the document does not mention has no path.
                        if (path.empty() || (standard && Numbers(glsl, u->getValue(), &mine) && Numbers(glsl, standard->getValue(), &theirs) && mine == theirs)) {
                            program.standard.insert(u->getVariable());
                        }
                    }
                    if (options.bake || !Numbers(glsl, u->getValue(), &values)) {
                        // Baked in, or a string that only MaterialX's generator reads.
                        consts.push_back("  const " + glsl + " " + u->getVariable() + " = " + Literal(glsl, u->getValue()) + ";");
                        continue;
                    }
                    program.inputs.push_back({u->getVariable(), u->getPath(), t, program.defaults.size(), values.size()});
                    consts.push_back("  " + glsl + " " + u->getVariable() + " = " + Read(glsl, program.defaults.size()) + ";");
                    program.defaults.insert(program.defaults.end(), values.begin(), values.end());
                }
            }
            std::vector<std::string> geometry;
            const mx::VariableBlock &vd = stage.getInputBlock("VertexData");
            for (size_t j = 0; j < vd.size(); ++j) {
                const std::string name = vd[j]->getVariable(), typeName = vd[j]->getType().getName();
                auto known = GLSL_TYPE.find(typeName);
                if (known == GLSL_TYPE.end()) {
                    throw UnknownType(typeName);
                }
                const std::string glsl = known->second;
                if (StartsWith(name, "i_geomprop_")) {
                    // A named value of the geometry. Retina carries one set of texture coordinates, under the names in
                    // uvNames; any other name is a value the geometry does not have, and the node then gives its default.
                    const std::string prop = name.substr(11);
                    auto had = std::find_if(geomprops.begin(), geomprops.end(), [&](auto const &g) { return g.first == name; });
                    if (had == geomprops.end()) {
                        geomprops.emplace_back(name, glsl);
                    } else if (had->second != glsl) {
                        throw Unsupported(label + ": geometry value " + prop + " is read as two types");
                    }
                    std::string value;
                    if (glsl == "vec2" && std::find(options.uvNames.begin(), options.uvNames.end(), prop) != options.uvNames.end()) {
                        value = "g.tex";
                    } else {
                        mx::InputPtr given;
                        for (mx::ElementPtr e : doc->traverseTree()) {
                            if (e->getCategory() != "geompropvalue") {
                                continue;
                            }
                            mx::InterfaceElementPtr node = e->asA<mx::InterfaceElement>();
                            mx::ValuePtr named = node ? node->getInputValue("geomprop") : nullptr;
                            if (named && named->getValueString() == prop) {
                                given = node->getInput("default");
                                break;
                            }
                        }
                        value = Literal(glsl, given ? given->getValue() : nullptr);
                    }
                    geometry.push_back("  vd." + name + " = " + value + ";");
                    program.geomprops.push_back({prop, typeName, value == "g.tex"});
                    continue;
                }
                auto supplied = std::find_if(GEOMETRY.begin(), GEOMETRY.end(), [&](auto const &g) { return g.first == name; });
                if (supplied == GEOMETRY.end()) {
                    throw Unsupported(label + ": needs geometry input " + name + ", which Retina does not supply yet");
                }
                if ((name == "texcoord_0" ? "vec2" : "vec3") != glsl) {
                    throw Unsupported(label + ": " + name + " is " + glsl + " here");
                }
            }
            std::string body, resultType, resultName;
            bool hasBody = false;
            std::vector<std::pair<std::string, std::string>> mine;
            std::vector<std::string> myMacros;
            for (std::string const &item : SplitItems(src)) {
                const std::string b = Bare(item);
                if (StartsWith(b, "#version") || StartsWith(b, "#pragma")) {
                    continue;
                }
                {
                    Cursor c{b};
                    if (c.Lit("layout") && c.Space() && c.Lit("(")) {
                        for (size_t p = 0; p < b.size(); ++p) {
                            if (!StartsWith(b, "out", p) || (p > 0 && IsWord(b[p - 1]))) {
                                continue;
                            }
                            Cursor o{b, p + 3};
                            std::string t, n;
                            if (o.Space(1) && o.Word(&t) && o.Space(1) && o.Word(&n) && o.Space() && o.Lit(";")) {
                                resultType = t;
                                resultName = n;
                                break;
                            }
                        }
                        continue;
                    }
                }
                {
                    Cursor c{b};
                    if (c.Lit("void") && c.Space(1) && c.Lit("main") && c.Space() && c.Lit("(") && c.Space() && c.Lit(")")) {
                        body = b.substr(b.find('{') + 1, b.rfind('}') - b.find('{') - 1);
                        hasBody = true;
                        continue;
                    }
                }
                {
                    // Retina's own, below.
                    Cursor a{b}, l{b};
                    if ((a.Lit("int") && a.Space(1) && a.Lit("numActiveLightSources") && a.Space() && a.Lit("(")) ||
                        (l.Lit("void") && l.Space(1) && l.Lit("sampleLightSource") && l.Space() && l.Lit("("))) {
                        continue;
                    }
                }
                const std::string key = CollapseSpace(b);
                if (seen.count(key)) {
                    continue;
                }
                Cursor c{b};
                std::string macro;
                if (c.Lit("#define") && c.Space(1) && c.Word(&macro)) {
                    myMacros.push_back(macro);
                }
                mine.emplace_back(key, item);
            }
            if (!hasBody || resultType.empty()) {
                throw Unsupported(label + ": generated shader has no main or no output");
            }
            if (options.bake && program.images.size() > MAP_SLOTS.size()) {
                throw Unsupported(label + ": " + std::to_string(program.images.size()) + " images; with baked inputs a material carries " +
                                  std::to_string(MAP_SLOTS.size()));
            }
            std::vector<std::string> tex;
            for (size_t j = 0; j < program.images.size(); ++j) {
                Image &s = program.images[j];
                mx::ElementPtr node = s.path.empty() ? nullptr : doc->getDescendant(s.path.substr(0, s.path.rfind('/')));
                mx::InterfaceElementPtr reads = node ? node->asA<mx::InterfaceElement>() : nullptr;
                auto mode = [&](const char *input) {
                    mx::ValuePtr v = reads ? reads->getInputValue(input) : nullptr;
                    const std::string name = v && !v->getValueString().empty() ? v->getValueString() : "periodic";
                    auto known = ADDRESS.find(name);
                    return known == ADDRESS.end() ? 0 : known->second;
                };
                s.bordes = mode("uaddressmode") | (mode("vaddressmode") << 2);
                if (options.bake) {
                    s.slot = MAP_SLOTS[j];
                    tex.push_back("  MxTex " + s.name + " = MxTex(mapas_de(g.mat)." + s.slot + ", " + std::to_string(s.bordes) + "u);");
                } else {
                    s.index = int(j);
                    tex.push_back("  MxTex " + s.name + " = MxTex(mx_img(" + std::to_string(j) + "u), " + std::to_string(s.bordes) + "u);");
                }
            }
            if (!options.bake) {
                // In a material's block the images come first, two words each.
                for (std::string &c : consts) {
                    c = ShiftReads(c, 2 * program.images.size());
                }
            }
            std::vector<std::string> reading = consts;
            reading.insert(reading.end(), tex.begin(), tex.end());
            const std::string packed = PackReads(&reading);
            consts.assign(reading.begin(), reading.begin() + consts.size());
            tex.assign(reading.begin() + consts.size(), reading.end());
            program.reads = !packed.empty();
            for (std::string const &name : privates) {
                if (!SUPPLIED.count(name) && CountWord(src, name) > 1) {
                    throw Unsupported(label + ": needs " + name + ", which Retina does not supply yet");
                }
            }
            for (auto const &entry : mine) {      // only a program that is accepted adds its declarations
                if (seen.insert(entry.first).second) {
                    shared.push_back(entry.second);
                }
            }
            macros.insert(macros.end(), myMacros.begin(), myMacros.end());
            std::vector<std::string> fn = {"// Program " + std::to_string(k) + ": " + Basename(spec.path) + " " + spec.element,
                                           "vec4 mtlx_p" + std::to_string(k) + "(Golpe g) {"};
            fn.insert(fn.end(), geometry.begin(), geometry.end());
            if (!packed.empty()) {
                fn.push_back(packed);
            }
            fn.insert(fn.end(), consts.begin(), consts.end());
            fn.insert(fn.end(), tex.begin(), tex.end());
            fn.push_back("  " + resultType + " " + resultName + ";");
            fn.push_back(StripNewlines(body));
            fn.push_back(resultType == "vec4" ? "  return vec4(" + resultName + ");" : "  return " + resultName + ";");
            fn.push_back("}");
            bodies.push_back(Join(fn, "\n"));
            program.kind = surface ? "surface" : "pattern";
            program.type = type;
            kinds.push_back(program.kind);
            programs.push_back(program);
        } catch (std::exception const &e) {
            Program skipped;
            skipped.program = unsigned(k + 1);
            skipped.file = spec.path;
            skipped.element = spec.element;
            skipped.skipped = FirstLine(e.what());
            skipped.error = dynamic_cast<const Unsupported *>(&e) ? "Unsupported" : dynamic_cast<const UnknownType *>(&e) ? "KeyError" : "Exception";
            bodies.push_back("// Program " + std::to_string(k) + ": " + Basename(spec.path) + " " + spec.element + ": not generated (" +
                             skipped.skipped + ")\nvec4 mtlx_p" + std::to_string(k) + "(Golpe g) { return vec4(1., 0., 1., 1.); }");
            kinds.push_back("none");
            programs.push_back(skipped);
        }
    }

    std::string vertexData = "struct MxVd {";
    for (auto const &g : GEOMETRY) {
        vertexData += std::string(" ") + (g.first == "texcoord_0" ? "vec2" : "vec3") + " " + g.first + ";";
    }
    for (auto const &g : geomprops) {
        vertexData += " " + g.second + " " + g.first + ";";
    }
    vertexData += " };";
    std::vector<std::string> text = {
        "// Generated by hdRetina's MaterialX generator from MaterialX " + mx::getVersionString() + ". Do not edit.",
        "struct MxTex { uint64_t dir; uint bordes; };",
        "// The inputs of the program of the material that was hit: its images (two words each), then its numbers.",
        "// A program reads them four words at a time (the engine fills each material's up to a multiple of four), and only",
        "// after mtlx_superficie has seen that the material has them.",
        "layout(buffer_reference, scalar, buffer_reference_align = 4) readonly buffer MxDatos { uint d[]; };",
        "layout(buffer_reference, scalar, buffer_reference_align = 4) readonly buffer MxCuatro { uvec4 d[]; };",
        "uint64_t g_mx_dat = 0ul;",
        "uvec4 mx_f4(uint j) { return MxCuatro(g_mx_dat).d[j]; }",
        "uint64_t mx_dir(uint lo, uint hi) { return (uint64_t(hi) << 32) | uint64_t(lo); }",
        "// Tangent along u (or v) from the triangle edges and their UV steps, made perpendicular to the shading normal.",
        "vec3 mx_retina_tangent(Golpe g, bool v) {",
        "  float det = g.dt1.x * g.dt2.y - g.dt2.x * g.dt1.y;",
        "  vec3 t = v ? g.e2 * g.dt1.x - g.e1 * g.dt2.x : g.e1 * g.dt2.y - g.e2 * g.dt1.y;",
        "  t = (det < 0. ? -t : t); t -= g.ns * dot(t, g.ns);",
        "  return dot(t, t) > 0. ? normalize(t) : vec3(0.);",
        "}",
        "// What MaterialX calls the vertex data, filled from the hit before a program runs. Its node graphs read it as a global.",
        "// What a MaterialX surface shader reads from its renderer: where the eye is and how many lights there are.",
        "vec3 u_viewPosition; int u_numActiveLightSources = 0; const bool u_refractionTwoSided = false;",
        "// Object to world of the instance that was hit, for the nodes that change space.",
        "mat4 u_worldMatrix, u_worldInverseMatrix, u_worldTransposeMatrix, u_worldInverseTransposeMatrix;",
        "vec3 g_mtlx_L; mat3 g_mtlx_B; vec3 g_mtlx_emision; uint g_mtlx_prog = 0u; Golpe g_mtlx_g; vec3 g_mtlx_P;",
        "// What a surface cut at its lights tells the engine to sample with: colour, metal, roughness, index, coat and its roughness.",
        "struct MxPista { vec3 base; float metal, rug, ior, barniz, barniz_rug; bool hay; float trans; vec3 tinte; float dentro; vec3 piel, radio; }; MxPista g_mtlx_pista;",
        "// 1 while mtlx_entra asks what reaches the BSDF under the surface; 0 the rest of the time.",
        "float g_mtlx_un = 0.;",
        "// The engine's frame on a normal, under a name no input of a surface can hide (standard_surface has one called base).",
        "mat3 mx_retina_frame(vec3 n) { return base(n); }",
        vertexData,
        "MxVd vd;",
        "// Texels as stored, filtered at the base level; the colour transform is MaterialX code that runs after, as in the reference.",
        "vec4 mx_retina_texture(MxTex t, vec2 uv) { return t.dir == 0ul ? vec4(0.) : vec4(muestra(t.dir, t.bordes, uv, vec2(0.), false), 1.); }",
        "vec4 mx_retina_textureLod(MxTex t, vec2 uv, float lod) { return mx_retina_texture(t, uv); }",
        "ivec2 mx_retina_size(MxTex t) { return CON_IMAGENES_VK ? ivec2(uint(t.dir >> 48), uint(t.dir >> 32) & 65535u) : ivec2(Uints(t.dir).d[0], Uints(t.dir).d[1]); }",
        "// An image node: address modes are MaterialX's (0 constant, 1 clamp, 2 periodic, 3 mirror). Outside a constant edge, or with no image, the default.",
        "// The coordinate is folded here so that a repeating lookup reads the right texels, whichever way Retina holds its images.",
        "float mx_retina_eje(float t, int m, int n) {",
        "  if (m == 2) return t;",
        "  if (m == 3) t = 1. - abs(2. * fract(.5 * t) - 1.);",
        "  float h = .5 / float(n); return clamp(t, h, 1. - h);",
        "}",
        "vec4 mx_retina_image(MxTex t, vec2 uv, int ua, int va, vec4 d) {",
        "  if (t.dir == 0ul || (ua == 0 && (uv.x < 0. || uv.x > 1.)) || (va == 0 && (uv.y < 0. || uv.y > 1.))) return d;",
        "  ivec2 n = mx_retina_size(t); uv = vec2(mx_retina_eje(uv.x, ua, n.x), mx_retina_eje(uv.y, va, n.y));",
        "  return CON_IMAGENES_VK ? nativa(t.dir, uv, 0.) : vec4(muestra(t.dir, 0u, uv, vec2(0.), false), 1.);",
        "}",
        "ivec2 mx_retina_textureSize(MxTex t, int lod) { return t.dir == 0ul ? ivec2(1) : max(mx_retina_size(t) >> lod, ivec2(1)); }",
        "// A path tracer has no screen-space derivatives. These stand in until the hit record carries the footprint of each input.",
        "float mx_retina_dFdx(float x) { return 0.; } vec2 mx_retina_dFdx(vec2 x) { return vec2(0.); } vec3 mx_retina_dFdx(vec3 x) { return vec3(0.); }",
        "float mx_retina_dFdy(float x) { return 0.; } vec2 mx_retina_dFdy(vec2 x) { return vec2(0.); } vec3 mx_retina_dFdy(vec3 x) { return vec3(0.); }",
        "// The specification defines round as floor(in + 0.5). GLSL leaves the direction at one half to the driver.",
        "float mx_retina_round(float x) { return floor(x + .5); } vec2 mx_retina_round(vec2 x) { return floor(x + .5); } vec3 mx_retina_round(vec3 x) { return floor(x + .5); } vec4 mx_retina_round(vec4 x) { return floor(x + .5); }",
        "float mx_retina_fwidth(float x) { return 0.; } vec2 mx_retina_fwidth(vec2 x) { return vec2(0.); } vec3 mx_retina_fwidth(vec3 x) { return vec3(0.); }",
        ""};
    const std::string lights = "// The one light of a surface shader is the direction Retina asks about, with radiance 1.\n"
                               "LightData u_lightData[1];\n"
                               "int numActiveLightSources() { return u_numActiveLightSources; }\n"
                               "void sampleLightSource(LightData light, vec3 position, out lightshader result) { result.intensity = vec3(1.); result.direction = g_mtlx_L; }";
    for (std::string &item : shared) {      // right after the type they need, before any node graph that loops over lights
        if (StartsWith(Bare(item), "struct LightData")) {
            item += "\n\n" + lights;
            break;
        }
    }
    auto rehost = [&](std::string const &code, bool withLookups) {
        std::set<std::string> calls = derivatives;
        calls.insert("round");
        if (withLookups) {
            calls.insert(lookups.begin(), lookups.end());
        }
        return Rehost(code, calls, "mx_retina_", withLookups ? std::map<std::string, std::string>{{"sampler2D", "MxTex"}}
                                                              : std::map<std::string, std::string>{});
    };
    std::string common = ImageNodes(rehost(strip(Join(shared, "\n\n")), true));
    const size_t commonAt = text.size();
    text.push_back("");
    text.push_back("");

    // A surface program that ends in one call of a surface node (standard_surface and the like) is split there: the
    // program only fills that call's arguments, once per hit, and the call itself is shared by every program that uses
    // the node. The driver compiles a copy of the response code at each place the tracer asks for it, so this keeps that
    // cost per node type and not per material. Other surface programs (their own closure graphs) are evaluated whole.
    std::map<std::string, std::vector<std::string>> signatures;
    for (std::string const &item : shared) {
        const std::string b = Bare(item);
        Cursor c{b};
        std::string name;
        if (c.Lit("void") && c.Space(1) && c.Word(&name) && c.Space() && c.Lit("(")) {
            const size_t close = b.find(')', c.i);
            if (close != std::string::npos) {
                std::vector<std::string> parameters;
                for (std::string const &q : SplitChar(b.substr(c.i, close - c.i), ',')) {
                    parameters.push_back(Strip(q));
                }
                signatures[name] = parameters;
            }
        }
    }
    struct Kind {
        bool node;
        std::string function;
        size_t program;
        bool lights = false;       // its function was cut in two at the light loop
        bool frame = false;        // and it makes the frame of the hit on its own normal
    };
    std::vector<Kind> types;
    std::map<std::string, std::set<std::string>> zeros;      // per surface node: its parameters that are zero in every material
    std::map<size_t, size_t> typeOf, same;
    std::map<size_t, std::vector<std::string>> givenOf;     // program -> what it passes to its surface node
    std::vector<std::string> nodeOrder;
    std::map<std::string, std::vector<std::vector<std::string>>> nodes;
    // Materials whose graphs differ only in the values of their inputs get the same code, and are compiled once.
    std::map<std::string, size_t> canon;
    for (size_t k = 0; k < bodies.size(); ++k) {
        if (kinds[k] == "none") {
            continue;
        }
        std::string body = bodies[k];
        if (StartsWith(body, "// Program")) {
            body.erase(0, body.find('\n') + 1);
        }
        same[k] = canon.emplace(ReplaceAll(body, "mtlx_p" + std::to_string(k) + "(", "mtlx_pX("), k).first->second;
    }
    for (size_t k = 0; k < bodies.size(); ++k) {
        auto twin = same.find(k);
        if (twin != same.end() && twin->second != k) {
            if (kinds[k] == "surface") {
                typeOf[k] = typeOf[twin->second];
            }
            bodies[k] = "// Program " + std::to_string(k) + ": the code of program " + std::to_string(twin->second);
            programs[k].sameAs = unsigned(twin->second + 1);
            continue;
        }
        std::string body = strip(rehost(bodies[k], false));
        if (kinds[k] == "surface") {
            size_t start = 0;
            std::string function, arguments;
            bool split = false;
            if (SurfaceTail(body, &start, &function, &arguments)) {
                auto sig = signatures.find(function);
                if (sig != signatures.end() && !sig->second.empty()) {
                    std::vector<std::vector<std::string>> parameters;
                    for (size_t q = 0; q + 1 < sig->second.size(); ++q) {
                        parameters.push_back(SplitSpace(sig->second[q]));
                    }
                    const std::vector<std::string> last = SplitSpace(sig->second.back());
                    split = last.size() >= 2 && last[0] == "out" && last[1] == "surfaceshader" &&
                            std::all_of(parameters.begin(), parameters.end(), [](auto const &q) { return q.size() == 2 && PLAIN.count(q[0]); }) &&
                            Arguments(arguments).size() == parameters.size();
                    if (split) {
                        if (!nodes.count(function)) {
                            nodes[function] = parameters;
                            nodeOrder.push_back(function);
                            types.push_back({true, function, 0});
                        }
                        for (size_t t = 0; t < types.size(); ++t) {
                            if (types[t].node && types[t].function == function) {
                                typeOf[k] = t;
                            }
                        }
                        givenOf[k] = Arguments(arguments);
                        if (options.fold) {
                            // The arguments that are an input left at zero in every material with this code.
                            const std::vector<std::string> given = Arguments(arguments);
                            std::set<std::string> zero;
                            for (size_t q = 0; q < parameters.size(); ++q) {
                                if (parameters[q][0] != "float" && parameters[q][0] != "int" && parameters[q][0] != "bool") {
                                    continue;
                                }
                                bool every = true;
                                for (size_t t = 0; t < programs.size() && every; ++t) {
                                    auto twin = same.find(t);
                                    if (t != k && (twin == same.end() || twin->second != k)) {
                                        continue;
                                    }
                                    every = false;
                                    for (Input const &input : programs[t].inputs) {
                                        if (input.name == given[q]) {
                                            every = true;
                                            for (size_t d = 0; d < input.size; ++d) {
                                                every = every && programs[t].defaults[input.offset + d] == 0.0;
                                            }
                                        }
                                    }
                                }
                                if (every) {
                                    zero.insert(parameters[q][1]);
                                }
                            }
                            auto found = zeros.find(function);
                            if (found == zeros.end()) {
                                zeros[function] = zero;
                            } else {
                                std::set<std::string> both;
                                std::set_intersection(found->second.begin(), found->second.end(), zero.begin(), zero.end(), std::inserter(both, both.begin()));
                                found->second = both;
                            }
                        }
                        body = body.substr(0, start) + "\n  g_mxa_" + function + " = MxA_" + function + "(" + arguments + ");\n}";
                        const std::string was = "vec4 mtlx_p" + std::to_string(k) + "(Golpe g)";
                        const size_t at = body.find(was);
                        if (at != std::string::npos) {
                            body.replace(at, 4, "void");
                        }
                        programs[k].node = function;
                    }
                }
            }
            if (!split) {
                types.push_back({false, std::string(), k});
                typeOf[k] = types.size() - 1;
            }
        }
        bodies[k] = body;
    }
    std::string split;
    std::map<std::string, std::set<std::string>> opacityOf;      // surface node -> the parameters its opacity is made from
    {
        for (Kind &kind : types) {
            if (!kind.node) {
                continue;
            }
            // How often the function's own name is written: once where it is defined, and once more for each call.
            const std::string call = kind.function + "(";
            auto uses = [&](std::string const &text) {
                size_t n = 0;
                for (size_t i = text.find(call); i != std::string::npos; i = text.find(call, i + 1)) {
                    n += i == 0 || !IsWord(text[i - 1]);
                }
                return n;
            };
            size_t n = uses(common);
            for (std::string const &body : bodies) {
                n += uses(body);
            }
            std::set<std::string> opacityNeeds;
            if (n == 1 && CutOpacity(common, kind.function, split, opacityNeeds)) {
                opacityOf[kind.function] = opacityNeeds;
            }
            if (!options.lobes) {
                continue;
            }
            bool coated = false, walked = false;
            kind.lights = SplitAtLights(common, kind.function, signatures, n > 1, zeros[kind.function], split, kind.frame, coated, options.hints, walked);
            for (Program &program : programs) {
                program.coat = program.coat || (kind.lights && coated && options.hints && program.node == kind.function);
                program.subsurface = program.subsurface || (kind.lights && walked && program.node == kind.function);
            }
            kind.frame = kind.frame && kind.lights;
        }
    }
    // A material that runs another's code has what that one's surface has.
    for (auto const &twin : same) {
        if (twin.first != twin.second && twin.first < programs.size() && twin.second < programs.size()) {
            programs[twin.first].coat = programs[twin.first].coat || programs[twin.second].coat;
            programs[twin.first].subsurface = programs[twin.first].subsurface || programs[twin.second].subsurface;
        }
    }
    // A material has an opacity for the engine to ask about unless everything its node makes it from was left alone.
    for (size_t t = 0; t < programs.size(); ++t) {
        auto twin = same.find(t);
        const size_t owner = twin == same.end() ? t : twin->second;
        auto needs = opacityOf.find(programs[owner].node);
        auto given = givenOf.find(owner);
        if (needs == opacityOf.end() || given == givenOf.end() || !programs[t].skipped.empty()) {
            continue;
        }
        auto const &parameters = nodes[programs[owner].node];
        for (size_t q = 0; q < parameters.size() && q < given->second.size(); ++q) {
            programs[t].opacity = programs[t].opacity || (needs->second.count(parameters[q][1]) && !programs[t].standard.count(given->second[q]));
        }
    }
    const bool lean = std::any_of(types.begin(), types.end(), [](Kind const &kind) { return kind.lights; });
    const bool exact = std::any_of(types.begin(), types.end(), [](Kind const &kind) { return !kind.lights; });
    common += "\n\n" + (lean ? LEAN_LOBES + split : split);
    text[commonAt] = common;
    for (std::string const &f : nodeOrder) {
        std::string fields;
        for (auto const &q : nodes[f]) {
            fields += (fields.empty() ? "" : " ") + q[0] + " " + q[1] + ";";
        }
        text.push_back("struct MxA_" + f + " { " + fields + " };\nMxA_" + f + " g_mxa_" + f + ";");
    }
    text.insert(text.end(), bodies.begin(), bodies.end());
    text.push_back("");
    text.push_back("// The response of the surface at this hit, for the view and light set in the globals. `t` is the kind of surface.");
    text.push_back("vec3 mtlx_surface(uint t) {");
    text.push_back("  switch (t) {");
    auto arguments = [&](Kind const &kind) {
        std::vector<std::string> fields;
        for (auto const &q : nodes[kind.function]) {
            fields.push_back("g_mxa_" + kind.function + "." + q[1]);
        }
        return Join(fields, ", ");
    };
    for (size_t j = 0; j < types.size(); ++j) {
        if (types[j].lights) {
            continue;
        }
        if (types[j].node) {
            text.push_back("    case " + std::to_string(j) + "u: { surfaceshader r = surfaceshader(vec3(0.0), vec3(0.0)); " + types[j].function + "(" +
                           arguments(types[j]) + ", r); return r.color; }");
        } else {
            text.push_back("    case " + std::to_string(j) + "u: return mtlx_p" + std::to_string(types[j].program) + "(g_mtlx_g).rgb;");
        }
    }
    text.insert(text.end(), {"  }", "  return vec3(0.);", "}"});
    text.push_back("// Once per hit: what the surface emits. A surface cut at its lights also keeps what its response will need.");
    text.push_back("vec3 mtlx_prepara(uint t) {");
    text.push_back("  switch (t) {");
    for (size_t j = 0; j < types.size(); ++j) {
        if (types[j].lights) {
            text.push_back("    case " + std::to_string(j) + "u: { surfaceshader r = surfaceshader(vec3(0.0), vec3(0.0)); " + types[j].function + "_prepara(" +
                           arguments(types[j]) + ", r); return r.color; }");
        }
    }
    text.insert(text.end(), {"  }", "  u_numActiveLightSources = 0; return mtlx_surface(t);", "}"});
    text.push_back("// The response to one light of radiance 1, with its cosine, for a view `o` and a light `i` in the frame of the hit.");
    text.push_back("vec3 mtlx_responde(uint t, vec3 o, vec3 i) {");
    text.push_back("  switch (t) {");
    for (size_t j = 0; j < types.size(); ++j) {
        if (types[j].lights) {
            text.push_back("    case " + std::to_string(j) + "u: return " + types[j].function + "_responde(o, i);");
        }
    }
    text.push_back("  }");
    if (exact) {        // a surface that was not cut: the whole of it, with one light, less what it emits
        text.insert(text.end(), {"  g_mtlx_L = g_mtlx_B * i; u_viewPosition = g_mtlx_P + g_mtlx_B * o; u_numActiveLightSources = 1;",
                                 "  return mtlx_surface(t) - g_mtlx_emision;", "}"});
    } else {
        text.insert(text.end(), {"  return vec3(0.);", "}"});
    }
    text.push_back("// What the programs read of a hit: its geometry, its transform, where the ray came from and the words of its material.");
    text.push_back("void mtlx_golpe(Golpe g, vec3 d) {");
    {
        std::vector<std::string> fields;
        for (auto const &g : GEOMETRY) {
            fields.push_back(g.second);
        }
        for (auto const &g : geomprops) {
            fields.push_back(g.second + "(0)");
        }
        text.push_back("  vd = MxVd(" + Join(fields, ", ") + ");");
    }
    text.push_back("  u_worldMatrix = mat4(g.o2w); u_worldMatrix[3] = vec4(g.p - g.o2w * g.pr, 1.); u_worldInverseMatrix = inverse(u_worldMatrix);");
    text.push_back("  u_worldTransposeMatrix = transpose(u_worldMatrix); u_worldInverseTransposeMatrix = transpose(u_worldInverseMatrix);");
    text.push_back("  u_viewPosition = g.p - d;   // where the ray came from: a pattern that asks for the view direction gets the ray's");
    text.push_back("  uint mx_donde = floatBitsToUint(T_._fin.x); g_mx_dat = 0ul;");
    text.push_back("  if (mx_donde != 0u) { uint64_t tabla = T_.mats + uint64_t(mx_donde); uint sitio = MxDatos(tabla).d[g.mat]; if (sitio != 0u) g_mx_dat = tabla + 4ul * uint64_t(sitio); }");
    text.push_back("}");
    // The tracer asks this of a surface a ray may cross, also a shadow ray's, between the preparation of the hit being
    // shaded and its lights. So what it changes on the way is put back.
    text.push_back("// How much of a ray stops at this point of a surface, for a program whose programs.json says \"opacity\".");
    text.push_back("float mtlx_opacidad(Golpe g, vec3 d, uint k) {");
    {
        std::vector<std::string> cases, keep = {"MxVd vd0 = vd; mat4 w0 = u_worldMatrix, w1 = u_worldInverseMatrix, w2 = u_worldTransposeMatrix, w3 = u_worldInverseTransposeMatrix;",
                                                "vec3 v0 = u_viewPosition; uint64_t d0 = g_mx_dat;"},
                                 back = {"vd = vd0; u_worldMatrix = w0; u_worldInverseMatrix = w1; u_worldTransposeMatrix = w2; u_worldInverseTransposeMatrix = w3;",
                                         "u_viewPosition = v0; g_mx_dat = d0;"};
        std::set<std::string> saved;
        for (size_t k = 0; k < kinds.size(); ++k) {
            auto twin = same.find(k);
            const size_t owner = twin == same.end() ? k : twin->second;
            if (!programs[k].opacity) {
                continue;
            }
            const std::string f = programs[owner].node;
            if (saved.insert(f).second) {
                keep.push_back("MxA_" + f + " a_" + f + " = g_mxa_" + f + ";");
                back.push_back("g_mxa_" + f + " = a_" + f + ";");
            }
            std::vector<std::string> fields;
            for (auto const &q : nodes[f]) {
                fields.push_back("g_mxa_" + f + "." + q[1]);
            }
            cases.push_back("    case " + std::to_string(k) + "u: if (!(" + (programs[k].reads ? "g_mx_dat == 0ul" : "false") + ")) { mtlx_p" + std::to_string(owner) +
                            "(g); a = " + f + "_opacidad(" + Join(fields, ", ") + "); } break;");
        }
        if (cases.empty()) {
            text.push_back("  return 1.;");
        } else {
            for (std::string const &line : keep) {
                text.push_back("  " + line);
            }
            text.push_back("  mtlx_golpe(g, d); float a = 1.;");
            text.push_back("  switch (k) {");
            text.insert(text.end(), cases.begin(), cases.end());
            text.push_back("  }");
            for (std::string const &line : back) {
                text.push_back("  " + line);
            }
            text.push_back("  return a;");
        }
    }
    text.push_back("}");
    text.push_back("// A pattern program gives the base colour. A surface program gives the emission here and its response in mtlx_evalua.");
    text.push_back("void mtlx_superficie(inout Sup s, Golpe g, vec3 d, uint k) {");
    text.push_back("  mtlx_golpe(g, d);");
    text.push_back("  uint t = 0u;");
    text.push_back("  switch (k) {");
    for (size_t k = 0; k < kinds.size(); ++k) {
        auto twin = same.find(k);
        const std::string c = std::to_string(twin == same.end() ? k : twin->second), n = std::to_string(k);
        // A program that reads its material's words must not run for a material that was given none.
        const std::string guard = programs[k].reads ? "if (g_mx_dat == 0ul) { s.base = vec3(1., 0., 1.); return; } " : "";
        if (kinds[k] != "surface") {
            text.push_back("    case " + n + "u: " + guard + "s.base = mtlx_p" + c + "(g).rgb; return;");
        } else if (types[typeOf[k]].node) {
            text.push_back("    case " + n + "u: " + guard + "mtlx_p" + c + "(g); t = " + std::to_string(typeOf[k]) + "u; break;");
        } else {
            text.push_back("    case " + n + "u: " + guard + "t = " + std::to_string(typeOf[k]) + "u; break;");
        }
    }
    std::string framed;        // the kinds that made the frame on their own normal: the engine shades on it
    for (size_t j = 0; j < types.size(); ++j) {
        if (types[j].frame) {
            framed += (framed.empty() ? "t == " : " || t == ") + std::to_string(j) + "u";
        }
    }
    text.insert(text.end(), {"    default: s.base = vec3(1., 0., 1.); return;",
                             "  }",
                             "  g_mtlx_g = g; g_mtlx_P = g.p; g_mtlx_B = base(s.n); u_viewPosition = g.p - d;",
                             "  g_mtlx_pista.hay = false; g_mtlx_pista.trans = 0.; g_mtlx_pista.dentro = 0.; g_mtlx_emision = mtlx_prepara(t); s.emision = g_mtlx_emision; g_mtlx_prog = t + 1u;",
                             std::string(options.hints ? "  if (g_mtlx_pista.hay) { s.base = g_mtlx_pista.base; s.metal = g_mtlx_pista.metal; s.rug = g_mtlx_pista.rug; s.ior = g_mtlx_pista.ior;"
                             " s.barniz = g_mtlx_pista.barniz; s.barniz_rug = g_mtlx_pista.barniz_rug;"
                             " s.sss = clamp(g_mtlx_pista.dentro / max((1. - g_mtlx_pista.trans) * (1. - s.metal), 1e-6), 0., 1.); if (s.sss > 0.) s.radio = g_mtlx_pista.radio; }" : ""),
                             "  s.trans = g_mtlx_pista.trans;",
                             framed.empty() ? "" : "  if (" + framed + ") s.n = g_mtlx_B[2];",
                             "}",
                             "// Response times cosine for a view `o` and a light `i` in the frame of the shading normal (z).",
                             "vec3 mtlx_evalua(vec3 o, vec3 i) {",
                             "  if (i.z <= 0. || o.z <= 0.) return vec3(0.);",
                             "  return max(mtlx_responde(g_mtlx_prog - 1u, o, i), vec3(0.));",
                             "}",
                             "// How much of the light seen from `o` is light that went into the surface: what the layers over that BSDF let",
                             "// through, its share and its weight. The engine's walk under the surface carries that much.",
                             "vec3 mtlx_entra(vec3 o) {",
                             "  const vec3 i = vec3(0., 0., 1.); if (o.z <= 0.) return vec3(0.);",
                             "  g_mtlx_un = 1.; vec3 con = mtlx_responde(g_mtlx_prog - 1u, o, i); g_mtlx_un = 0.;",
                             "  return max(con - mtlx_responde(g_mtlx_prog - 1u, o, i), vec3(0.));",
                             "}",
                             ""});
    {
        std::set<std::string> undone;
        for (std::string const &m : macros) {
            if (undone.insert(m).second) {
                text.push_back("#undef " + m);
            }
        }
    }
    result.glsl = Join(text, "\n") + "\n";
    // MaterialX lets a gloss be as narrow as 1e-8, a mirror in all but name, which no path finds: a surface of roughness 0
    // would be black between fireflies. The engine's own gloss stops at 1e-3 (capas() in reflejo.glsl), and so do these.
    const std::string narrow = "vec2 safeAlpha = clamp(roughness, M_FLOAT_EPS, 1.0);";
    for (size_t at = result.glsl.find(narrow); at != std::string::npos; at = result.glsl.find(narrow, at)) {
        result.glsl.replace(at, narrow.size(), "vec2 safeAlpha = clamp(roughness, 1e-3, 1.0);");
    }

    size_t bad = 0, characters = 0;
    for (Program const &p : programs) {
        bad += !p.skipped.empty();
    }
    for (std::string const &t : text) {
        characters += t.size();
    }
    std::vector<std::string> named;
    for (size_t j = 0; j < types.size() && j < 8; ++j) {
        named.push_back(types[j].node ? types[j].function : "program " + std::to_string(types[j].program));
    }
    result.summary = std::to_string(bad) + " not generated\n" + "stripped {'INDIRECT': " + std::to_string(strip.nIndirect) +
                     ", 'TRANSMISSION': " + std::to_string(strip.nTransmission) + "}\n" + std::to_string(types.size()) +
                     " kinds of surface: " + Join(named, ", ") + "\n" + std::to_string(programs.size()) + " programs, " +
                     std::to_string(shared.size()) + " shared declarations, " + std::to_string(characters) + " characters\n";
    return result;
}

std::string ProgramsJson(std::vector<Program> const &programs)
{
    auto number = [](double v) {
        char buffer[40];
        std::snprintf(buffer, sizeof buffer, "%.17g", v);
        return std::string(buffer);
    };
    std::string out = "[\n";
    for (size_t k = 0; k < programs.size(); ++k) {
        Program const &p = programs[k];
        out += " {\n";
        if (!p.skipped.empty()) {
            out += "  \"program\": " + std::to_string(p.program) + ",\n  \"file\": " + JsonString(p.file) + ",\n  \"element\": " +
                   JsonString(p.element) + ",\n  \"skipped\": " + JsonString(p.skipped) + ",\n  \"error\": " + JsonString(p.error) + "\n";
        } else {
            out += "  \"kind\": " + JsonString(p.kind) + ",\n  \"program\": " + std::to_string(p.program) + ",\n  \"file\": " +
                   JsonString(p.file) + ",\n  \"element\": " + JsonString(p.element) + ",\n  \"type\": " + JsonString(p.type) + ",\n";
            out += "  \"images\": [";
            for (size_t j = 0; j < p.images.size(); ++j) {
                Image const &s = p.images[j];
                out += std::string(j ? ", " : "") + "{\"name\": " + JsonString(s.name) + ", \"file\": " + JsonString(s.file) +
                       ", \"path\": " + JsonString(s.path) + ", \"bordes\": " + std::to_string(s.bordes) +
                       (s.slot.empty() ? ", \"index\": " + std::to_string(s.index) : ", \"slot\": " + JsonString(s.slot)) + "}";
            }
            out += "],\n  \"needs\": [";
            for (size_t j = 0; j < p.needs.size(); ++j) {
                out += (j ? ", " : "") + JsonString(p.needs[j]);
            }
            out += "],\n  \"inputs\": [";
            for (size_t j = 0; j < p.inputs.size(); ++j) {
                Input const &i = p.inputs[j];
                out += std::string(j ? ", " : "") + "{\"name\": " + JsonString(i.name) + ", \"path\": " + JsonString(i.path) +
                       ", \"type\": " + JsonString(i.type) + ", \"offset\": " + std::to_string(i.offset) + ", \"size\": " +
                       std::to_string(i.size) + "}";
            }
            out += "],\n  \"defaults\": [";
            for (size_t j = 0; j < p.defaults.size(); ++j) {
                out += (j ? ", " : "") + number(p.defaults[j]);
            }
            out += "],\n  \"geomprops\": [";
            for (size_t j = 0; j < p.geomprops.size(); ++j) {
                Geomprop const &g = p.geomprops[j];
                out += std::string(j ? ", " : "") + "{\"name\": " + JsonString(g.name) + ", \"type\": " + JsonString(g.type) +
                       ", \"supplied\": " + (g.supplied ? "true" : "false") + "}";
            }
            out += "]";
            if (p.sameAs) {
                out += ",\n  \"same_as\": " + std::to_string(p.sameAs);
            }
            if (!p.node.empty()) {
                out += ",\n  \"node\": " + JsonString(p.node);
            }
            if (p.coat) {
                out += ",\n  \"coat\": true";
            }
            if (p.opacity) {
                out += ",\n  \"opacity\": true";
            }
            if (p.subsurface) {
                out += ",\n  \"subsurface\": true";
            }
            out += "\n";
        }
        out += k + 1 < programs.size() ? " },\n" : " }\n";
    }
    return out + "]";
}

bool Write(Result const &result, std::string const &folder)
{
    auto write = [&](std::string const &name, const char *data, size_t size) {
        std::ofstream out(folder + "/" + name, std::ios::binary);
        out.write(data, std::streamsize(size));
        return bool(out);
    };
    const std::string json = ProgramsJson(result.programs);
    bool ok = write("mtlx_gen.glsl", result.glsl.data(), result.glsl.size()) && write("programs.json", json.data(), json.size());
    for (Program const &p : result.programs) {      // what a host passes to retina_set_material_inputs for the document's values
        if (p.defaults.empty()) {
            continue;
        }
        std::vector<float> values(p.defaults.begin(), p.defaults.end());
        ok = write("inputs_" + std::to_string(p.program) + ".f32", reinterpret_cast<const char *>(values.data()), values.size() * sizeof(float)) && ok;
    }
    return ok;
}

} // namespace hdRetinaMtlx
