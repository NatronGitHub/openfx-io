/*
 * ocio_parity_render — renders the cases of the OCIO parity tests (tests/nuke/test_ocio_parity.py) with openfx-io's
 * OCIO plug-ins in the tests' in-process host (tests/ofx_test_host.h), linked with the plug-in sources.
 *
 * Usage: ocio_parity_render INPUT CASES OUT
 * - INPUT: the source image, one row of RGBA float pixels, four numbers per pixel ("nan" and "inf" allowed);
 * - CASES: one case per line, tab-separated: its id, the plug-in identifier (its latest major version), then
 *   name=value for each param (parsed by the param's type: a string, comma-separated doubles, else an integer for
 *   integer, boolean and choice params), and @mask=FILE to connect the Mask clip to an Alpha image of the numbers
 *   in FILE, one per pixel;
 * - OUT: a JSON object: for each case, its "status" (the render's, or that of the action that failed before it),
 *   "missing" (the params that the plug-in doesn't have, which aren't rendered), "error" (the plug-in's persistent
 *   error message) and "px" (the output pixels, "%.9g" strings, "unwritten" for a value that the render didn't
 *   write).
 *
 * The OCIO configuration is $OCIO, the default of each plug-in's OCIO Config File param. Each case gets a new
 * instance of a plug-in loaded and described again, in the filter context, with the premult checkbox set by the case
 * only (premultSet). Exit status: 0 when every case could be run (whatever its render status), 1 for an unknown
 * plug-in or a plug-in that can't be loaded or described, 2 for bad arguments, files or param values. OUT is a complete
 * JSON object in every case once it is open: the cases before the one that failed.
 */
#include "ofx_test_host.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

// the bits of an output value that the render doesn't write: a quiet NaN with a payload, so that it is told apart from
// the NaNs that the plug-ins write (OpenColorIO's, and the source's quiet NaN)
constexpr uint32_t kUnwrittenBits = 0x7fd5a5a5u;

std::vector<std::string>
split(const std::string& s,
      char c)
{
    std::vector<std::string> r;
    std::string cur;
    std::istringstream is(s);
    while (std::getline(is, cur, c)) {
        r.push_back(cur);
    }

    return r;
}

// the numbers of a file (strtof: "nan" and "inf" too); false if one isn't a number
bool
readNumbers(const std::string& path,
            std::vector<float>* v)
{
    std::ifstream f(path);
    if (!f) {
        return false;
    }
    std::string w;
    while (f >> w) {
        char* end = nullptr;
        const float x = std::strtof(w.c_str(), &end);
        if (end == w.c_str() || *end) {
            return false;
        }
        v->push_back(x);
    }

    return true;
}

// the number of the whole of s (std::stod, std::stoi); throws std::invalid_argument or std::out_of_range otherwise
double
toDouble(const std::string& s)
{
    size_t end = 0;
    const double x = std::stod(s, &end);
    if (end != s.size()) {
        throw std::invalid_argument("not a number: " + s);
    }

    return x;
}

int
toInt(const std::string& s)
{
    size_t end = 0;
    const int x = std::stoi(s, &end);
    if (end != s.size()) {
        throw std::invalid_argument("not an integer: " + s);
    }

    return x;
}

// sets the host's value of param name to value; false if the plug-in has no such param; throws std::exception (from
// toDouble or toInt) if value isn't one of the param's type
bool
setParam(Effect& ctx,
         const std::string& name,
         const std::string& value)
{
    auto it = ctx.params.find(name);
    if (it == ctx.params.end()) {
        return false;
    }
    ParamRec& r = it->second;
    r.hasOv = true;
    if ((r.type == kOfxParamTypeString) || (r.type == kOfxParamTypeStrChoice)) {
        r.ov.s = { value };
    } else if ((r.type == kOfxParamTypeDouble) || (r.type == kOfxParamTypeDouble2D) || (r.type == kOfxParamTypeDouble3D)
               || (r.type == kOfxParamTypeRGB) || (r.type == kOfxParamTypeRGBA)) {
        r.ov.d.clear();
        for (const std::string& x : split(value, ',')) {
            r.ov.d.push_back(toDouble(x));
        }
    } else {
        r.ov.i = { toInt(value) };
    }

    return true;
}

// a JSON string of s
std::string
quoted(const std::string& s)
{
    std::string r = "\"";
    for (char c : s) {
        if ((c == '"') || (c == '\\')) {
            r += '\\';
            r += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            r += ' ';
        } else {
            r += c;
        }
    }

    return r + "\"";
}

// the value of a case's field "name=value"
std::string
fieldValue(const std::string& field,
           size_t eq)
{
    return (eq == std::string::npos) ? std::string() : field.substr(eq + 1);
}

// writes the JSON value of a case to out, after a comma unless it is the first
void
writeCase(const std::string& id,
          OfxStatus status,
          const std::vector<std::string>& missing,
          const float* d,
          int w,
          bool first,
          std::ostream& out)
{
    out << (first ? "" : ",\n") << quoted(id) << ": {\"status\": " << status << ", \"missing\": [";
    for (size_t k = 0; k < missing.size(); ++k) {
        out << (k ? ", " : "") << quoted(missing[k]);
    }
    out << "], \"error\": " << quoted(persistentError()) << ", \"px\": [";
    for (int i = 0; i < w; ++i) {
        out << (i ? ", " : "") << "[";
        for (int c = 0; c < 4; ++c) {
            char buf[32];
            if (hasBits(&d[4 * i + c], kUnwrittenBits)) {
                std::snprintf(buf, sizeof buf, "\"unwritten\"");
            } else {
                std::snprintf(buf, sizeof buf, "\"%.9g\"", d[4 * i + c]);
            }
            out << (c ? ", " : "") << buf;
        }
        out << "]";
    }
    out << "]}";
}

// renders one case (fields: id, plug-in, params) and writes its JSON value to out (first: the first case); returns the
// exit status: 0, 1 if the plug-in can't be found, loaded or described, 2 for a bad mask file or param value
int
renderCase(const std::vector<std::string>& fields,
           const std::vector<float>& input,
           bool first,
           std::ostream& out)
{
    const int w = static_cast<int>(input.size() / 4);
    std::vector<float> maskValues;
    bool hasMask = false;
    for (size_t k = 2; k < fields.size(); ++k) {
        const size_t eq = fields[k].find('=');
        if (fields[k].substr(0, eq) == "@mask") {
            const std::string path = fieldValue(fields[k], eq);
            maskValues.clear();
            if (!readNumbers(path, &maskValues) || (maskValues.size() != static_cast<size_t>(w))) {
                std::fprintf(stderr, "%s: bad mask file %s\n", fields[0].c_str(), path.c_str());

                return 2;
            }
            hasMask = true;
        }
    }
    OfxPlugin* p = findPlugin(fields[1].c_str());
    if (!p) {
        std::fprintf(stderr, "%s: no plug-in %s\n", fields[0].c_str(), fields[1].c_str());

        return 1;
    }
    // (loadAndDescribe() doesn't tell a failed load, after which the host sends no kOfxActionUnload, from a failed
    // describe)
    p->setHost(&gOfxHost);
    if (!ok(p->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr))) {
        std::fprintf(stderr, "%s: %s can't be loaded\n", fields[0].c_str(), fields[1].c_str());

        return 1;
    }
    Effect describe;
    Effect ctx;
    Effect inst;
    PropSet contextArgs;
    pSetString(PH(&contextArgs), kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
    if (!ok(p->mainEntry(kOfxActionDescribe, EH(describe), nullptr, nullptr))
        || !ok(p->mainEntry(kOfxImageEffectActionDescribeInContext, EH(ctx), PH(&contextArgs), nullptr))) {
        std::fprintf(stderr, "%s: %s can't be described\n", fields[0].c_str(), fields[1].c_str());
        p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

        return 1;
    }
    inst.delegate = &ctx;
    setInstanceProps(inst, w, 1, 1, kOfxImageEffectContextFilter);
    Clip* src = ctx.clips[kOfxImageEffectSimpleSourceClipName];
    Clip* dst = ctx.clips[kOfxImageEffectOutputClipName];
    src->connected = true;
    dst->connected = true;
    setupClipImage(src, w, 1, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    setupClipImage(dst, w, 1, kOfxImageComponentRGBA, kOfxBitDepthFloat, false);
    std::memcpy(src->buffer.data(), input.data(), input.size() * sizeof(float));
    setOverrideInt(&ctx, "premultSet", 1); // (the premult checkbox is the case's, not guessed from the source)
    std::vector<std::string> missing;
    if (hasMask) {
        Clip* mask = ctx.clips.count("Mask") ? ctx.clips["Mask"] : nullptr;
        if (mask) {
            mask->connected = true;
            setupClipImage(mask, w, 1, kOfxImageComponentAlpha, kOfxBitDepthFloat, false);
            std::memcpy(mask->buffer.data(), maskValues.data(), maskValues.size() * sizeof(float));
        } else {
            missing.push_back("Mask clip");
        }
    }
    for (size_t k = 2; k < fields.size(); ++k) {
        const size_t eq = fields[k].find('=');
        const std::string name = fields[k].substr(0, eq);
        if (name == "@mask") {
            continue;
        }
        bool found = false;
        try {
            found = setParam(ctx, name, fieldValue(fields[k], eq));
        } catch (const std::exception& e) {
            std::fprintf(stderr, "%s: bad value of %s: %s\n", fields[0].c_str(), name.c_str(), e.what());
            p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

            return 2;
        }
        if (!found) {
            missing.push_back(name);
        }
    }
    OfxStatus status = kOfxStatFailed;
    float* d = reinterpret_cast<float*>(dst->buffer.data());
    fillUnwritten(d, 4 * w, kUnwrittenBits);
    msgClear(nullptr);
    if (missing.empty()) {
        status = p->mainEntry(kOfxActionCreateInstance, EH(inst), nullptr, nullptr);
        if (ok(status)) {
            PropSet args = makeRenderInArgs(1., w, 1);
            status = p->mainEntry(kOfxImageEffectActionRender, EH(inst), PH(&args), nullptr);
            p->mainEntry(kOfxActionDestroyInstance, EH(inst), nullptr, nullptr);
        }
    }
    writeCase(fields[0], status, missing, d, w, first, out);
    std::printf("%s: status %d%s%s%s\n", fields[0].c_str(), status, missing.empty() ? "" : " (missing params)",
                persistentError().empty() ? "" : ": ", persistentError().c_str());
    msgClear(nullptr);
    p->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);

    return 0;
}

// main(), without its exception handler
int
run(int argc,
    char** argv)
{
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s INPUT CASES OUT\n", argv[0]);

        return 2;
    }
    initHost();
    std::vector<float> input;
    if (!readNumbers(argv[1], &input) || input.empty() || (input.size() % 4)) {
        std::fprintf(stderr, "%s: not RGBA pixels\n", argv[1]);

        return 2;
    }
    std::ifstream cases(argv[2]);
    std::ofstream out(argv[3]);
    if (!cases || !out) {
        std::fprintf(stderr, "can't read %s or write %s\n", argv[2], argv[3]);

        return 2;
    }
    out << "{\n";
    std::string line;
    bool first = true;
    int status = 0;
    while ((status == 0) && std::getline(cases, line)) {
        if (line.empty()) {
            continue;
        }
        const std::vector<std::string> fields = split(line, '\t');
        if (fields.size() < 2) {
            std::fprintf(stderr, "bad case line: %s\n", line.c_str());
            status = 2;
        } else {
            status = renderCase(fields, input, first, out);
            first = false;
        }
    }
    out << "\n}\n";

    return out ? status : 2;
}

} // namespace

int
main(int argc,
     char** argv)
{
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());

        return 2;
    }
}
