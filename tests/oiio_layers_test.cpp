/*
 * oiio_layers_test — ReadOIIO's mapping of EXR channel names to views and layers
 * (ReadOIIOPlugin::getLayers), on in-memory ImageSpecs: no file and no host needed.
 *
 * Multi-view EXRs: OpenEXR names channels layer.view.channel, with the default (first)
 * view's channels unprefixed; Nuke writes view.layer.channel (issue #75), e.g. for views
 * left (hero) and right: R,G,B,A, depth.Z, right.R,G,B,A, right.depth.Z.
 *
 * And a single-part image whose multiView attribute is not an array of strings (#557): a float[5], which another
 * application or a hand-edited header can write in an EXR file (OpenEXR's floatvector). getLayers() must ignore it,
 * as for a file without views: it read the floats as ustrings, and crashed.
 *
 * And which subimages of a file ReadOIIO reads (getSpecsFromImageInput(), #563), from an ImageInput whose subimages have
 * given names and views: the first, and a later one only if it has an oiio:subimagename or a view (a repeated name too),
 * with each one's index in the file.
 */
#include "../OIIO/ReadOIIO.cpp"

#include <cstdio>

namespace { // ReadOIIOPlugin is in ReadOIIO.cpp's anonymous namespace
struct ReadOIIOTestAccess {
    static void getLayers(const vector<ImageSpec>& subimages, ViewsLayersMap* layersMap)
    {
        ReadOIIOPlugin::getLayers(subimages, layersMap, nullptr);
    }
};
} // anon namespace

static int failures = 0;

static ImageSpec
makeSpec(const vector<string>& channels, const vector<string>& views)
{
    ImageSpec spec(8, 8, (int)channels.size(), TypeDesc::HALF);
    spec.channelnames = channels;
    if (!views.empty()) {
        vector<ustring> v(views.begin(), views.end());
        spec.attribute("multiView", TypeDesc(TypeDesc::STRING, (int)v.size()), v.data());
    }
    return spec;
}

// expected: "view/layer:channelIndexes" sorted per view, layer order as in the file
static string
describe(const ViewsLayersMap& m)
{
    string s;
    for (const auto& v : m) {
        for (const auto& l : v.second) {
            s += v.first + "/" + l.first + ":";
            for (size_t k = 0; k < l.second.channelIndexes.size(); ++k) {
                s += (k ? "," : "") + std::to_string(l.second.channelIndexes[k]);
            }
            s += " ";
        }
    }
    return s;
}

static void
check(const char* name, const vector<string>& channels, const vector<string>& views, const string& expected)
{
    ViewsLayersMap m;
    ReadOIIOTestAccess::getLayers(vector<ImageSpec>(1, makeSpec(channels, views)), &m);
    const string got = describe(m);
    if (got == expected) {
        std::printf("  ok   %s\n", name);
    } else {
        std::printf("  FAIL %s\n    expected: %s\n    got:      %s\n", name, expected.c_str(), got.c_str());
        ++failures;
    }
}

// #557: a single-part image whose multiView is a float[5] (OpenEXR's floatvector, which OpenImageIO's OpenEXR reader
// gives as such): getLayers() ignores it, and the channels are in the default view
static void
checkMultiViewNotStrings()
{
    const char* name = "multiView float[5] (#557)";
    ImageSpec spec(8, 8, 3, TypeDesc::HALF);
    spec.channelnames = { "R", "G", "B" };
    const float values[5] = { 1.f, 2.f, 3.f, 4.f, 5.f };
    spec.attribute("multiView", TypeDesc(TypeDesc::FLOAT, 5), values);
    std::fflush(stdout); // in case it crashes
    ViewsLayersMap m;
    ReadOIIOTestAccess::getLayers(vector<ImageSpec>(1, spec), &m);
    const string got = describe(m);
    const string expected = "Main/Color:0,1,2 ";
    if (got == expected) {
        std::printf("  ok   %s\n", name);
    } else {
        std::printf("  FAIL %s\n    expected: %s\n    got:      %s\n", name, expected.c_str(), got.c_str());
        ++failures;
    }
}

// #563: an ImageInput whose subimages have the given (oiio:subimagename, view) pairs (empty: none), for
// getSpecsFromImageInput()
class FakeSubimagesInput : public ImageInput {
public:
    explicit FakeSubimagesInput(const vector<pair<string, string>>& subimages)
        : _subimages(subimages)
    {
    }
    const char* format_name() const override { return "fake"; }
    bool open(const std::string& /*name*/, ImageSpec& newspec) override
    {
        const bool ok = seek_subimage(0, 0);
        newspec = m_spec;
        return ok;
    }
    bool close() override { return true; }
    int current_subimage() const override { return _current; }
    bool seek_subimage(int subimage, int miplevel) override
    {
        if ((subimage < 0) || (subimage >= (int)_subimages.size()) || (miplevel != 0)) {
            return false;
        }
        _current = subimage;
        m_spec = ImageSpec(8, 8, 3, TypeDesc::HALF);
        if (!_subimages[subimage].first.empty()) {
            m_spec.attribute("oiio:subimagename", _subimages[subimage].first);
        }
        if (!_subimages[subimage].second.empty()) {
            m_spec.attribute("view", _subimages[subimage].second);
        }
        return true;
    }
    bool read_native_scanline(int /*subimage*/, int /*miplevel*/, int /*y*/, int /*z*/, void* /*data*/) override { return false; }

private:
    vector<pair<string, string>> _subimages;
    int _current = 0;
};

// #563: the subimages that ReadOIIO reads from a file whose subimages have the (oiio:subimagename, view) pairs
// subimages, as their indexes in the file (getSpecsFromImageInput(), which decodePlane() uses to read the subimage of a
// layer): the first, and every later one with a name or a view
static void
checkLayerSubimages(const char* name, const vector<pair<string, string>>& subimages, const vector<int>& expected)
{
    FakeSubimagesInput in(subimages);
    vector<ImageSpec> kept;
    vector<int> indexes;
    getSpecsFromImageInput(in, &kept, &indexes);
    if ((indexes == expected) && (kept.size() == expected.size())) {
        std::printf("  ok   %s\n", name);
    } else {
        string got;
        for (int k : indexes) {
            got += (got.empty() ? "" : ",") + std::to_string(k);
        }
        std::printf("  FAIL %s: subimages %s kept (%zu specs), expected %zu\n", name, got.c_str(), kept.size(), expected.size());
        ++failures;
    }
}

int
main()
{
    std::printf("==== ReadOIIO EXR layer/view mapping ====\n");
    // openexr-images MultiView/Balls.exr layout
    check("OpenEXR default view unprefixed, view.channel",
          { "R", "G", "B", "right.R", "right.G", "right.B" }, { "left", "right" },
          "left/Color:0,1,2 right/Color:3,4,5 ");
    // OpenEXR spec: layer.view.channel
    check("OpenEXR layer.view.channel",
          { "R", "G", "B", "A", "depth.Z", "right.R", "right.G", "right.B", "right.A", "depth.right.Z" }, { "left", "right" },
          "left/Color:0,1,2,3 left/depth:4 right/Color:5,6,7,8 right/depth:9 ");
    // Nuke: view.layer.channel (#75)
    check("Nuke view.layer.channel",
          { "R", "G", "B", "A", "depth.Z", "right.R", "right.G", "right.B", "right.A", "right.depth.Z" }, { "left", "right" },
          "left/Color:0,1,2,3 left/depth:4 right/Color:5,6,7,8 right/depth:9 ");
    // Nuke, both views prefixed, nested layer name
    check("Nuke view.layer.sub.channel",
          { "left.R", "left.G", "left.B", "left.diffuse.direct.R", "left.diffuse.direct.G", "left.diffuse.direct.B",
            "right.R", "right.G", "right.B", "right.diffuse.direct.R", "right.diffuse.direct.G", "right.diffuse.direct.B" },
          { "left", "right" },
          "left/Color:0,1,2 left/diffuse.direct:3,4,5 right/Color:6,7,8 right/diffuse.direct:9,10,11 ");
    // view names are matched case-insensitively, and reported as declared in multiView
    check("OpenEXR layer.view.channel, view name case differs",
          { "R", "G", "B", "depth.Z", "Right.R", "Right.G", "Right.B", "depth.Right.Z" }, { "left", "right" },
          "left/Color:0,1,2 left/depth:3 right/Color:4,5,6 right/depth:7 ");
    check("Nuke view.layer.channel, view name case differs",
          { "R", "G", "B", "depth.Z", "RIGHT.R", "RIGHT.G", "RIGHT.B", "RIGHT.depth.Z" }, { "left", "right" },
          "left/Color:0,1,2 left/depth:3 right/Color:4,5,6 right/depth:7 ");
    // ambiguous: both the first and the penultimate components are views: OpenEXR's layer.view.channel wins
    check("ambiguous view.view.channel: OpenEXR reading",
          { "R", "G", "B", "right.left.Z" }, { "left", "right" },
          "left/Color:0,1,2 left/right:3 ");
    // no multiView attribute: everything before the last dot is the layer name
    check("single view, nested layer names",
          { "R", "G", "B", "right.depth.Z" }, {},
          "Main/Color:0,1,2 Main/right.depth:3 ");
    checkMultiViewNotStrings();
    checkLayerSubimages("pages without names (a pyramid or multi-page TIFF, an ICO file)", { { "", "" }, { "", "" }, { "", "" } }, { 0 });
    checkLayerSubimages("named parts (OpenEXR)", { { "rgba", "" }, { "aov", "" }, { "depth", "" } }, { 0, 1, 2 });
    checkLayerSubimages("an unnamed first subimage, then named layers (PSD)", { { "", "" }, { "bg", "" }, { "fg", "" } }, { 0, 1, 2 });
    checkLayerSubimages("views of one part name", { { "rgba", "left" }, { "rgba", "right" } }, { 0, 1 });
    checkLayerSubimages("a repeated name (a layer), and an unnamed page between named ones", { { "a", "" }, { "", "" }, { "b", "" }, { "a", "" }, { "c", "" } }, { 0, 2, 3, 4 });
    std::printf(failures ? "SOME LAYER TESTS FAILED\n" : "ALL LAYER TESTS PASSED\n");
    return failures ? 1 : 0;
}
