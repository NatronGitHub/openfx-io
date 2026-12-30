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
 * And the layers of a multi-part file: the colour channels without a layer name are the Color layer, whatever the name
 * of their part (OpenImageIO names the parts of a multi-part EXR that WriteOIIO writes subimage00, subimage01...), and
 * Color comes first in the Output Layer menu.
 *
 * And which subimages of a file ReadOIIO reads (getSpecsFromImageInput(), #563), from an ImageInput whose subimages have
 * given names and views: the first, and a later one only if it has an oiio:subimagename or a view (a repeated name too),
 * with each one's index in the file.
 *
 * And which MIP levels ReadOIIO reads at render scales below 1 (mipLevelWindow(), #73), on synthetic specs: decoded
 * levels rounded up, a JPEG 2000 image offset on and off the level grid, stored levels exact only, odd heights.
 */
#include "../OIIO/ReadOIIO.cpp"

#include <cstdio>

namespace { // ReadOIIOPlugin is in ReadOIIO.cpp's anonymous namespace
struct ReadOIIOTestAccess {
    static void getLayers(const vector<ImageSpec>& subimages, ViewsLayersMap* layersMap, LayersUnionVect* layersUnion = nullptr)
    {
        ReadOIIOPlugin::getLayers(subimages, layersMap, layersUnion);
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

// A part of a multi-part file: its name (oiio:subimagename, OpenEXR's name attribute), its view ("" for none) and its
// channels
struct TestPart {
    string name;
    string view;
    vector<string> channels;
};

// The layers of a multi-part file, "view/layer:part.channelIndexes" per view, in the order of the file, then the
// layers of the union (the Output Layer menu), "| layer layer..."
static void
checkParts(const char* name, const vector<TestPart>& parts, const string& expected)
{
    vector<ImageSpec> specs;
    for (const TestPart& p : parts) {
        ImageSpec spec(8, 8, (int)p.channels.size(), TypeDesc::HALF);
        spec.channelnames = p.channels;
        if (!p.name.empty()) {
            spec.attribute("oiio:subimagename", p.name);
        }
        if (!p.view.empty()) {
            spec.attribute("view", p.view);
        }
        specs.push_back(spec);
    }
    ViewsLayersMap m;
    LayersUnionVect u;
    ReadOIIOTestAccess::getLayers(specs, &m, &u);
    string got;
    for (const auto& v : m) {
        for (const auto& l : v.second) {
            got += v.first + "/" + l.first + ":" + std::to_string(l.second.subImageIdx) + ".";
            for (size_t k = 0; k < l.second.channelIndexes.size(); ++k) {
                got += (k ? "," : "") + std::to_string(l.second.channelIndexes[k]);
            }
            got += " ";
        }
    }
    got += "|";
    for (const auto& l : u) {
        got += " " + l.first;
    }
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

// #73: which MIP levels ReadOIIO reads at render scales below 1 (mipLevelWindow()), on synthetic specs, so that the rule
// runs with any OpenImageIO (only one with Natron's patches decodes reduced resolutions, and none writes a JPEG 2000
// image offset). A level is read if its pixels are GenericReader's boxes: the data window's left and top edges (OFX,
// y up) on the 2^m grid; decoded levels (oiio:ReducedResolutions on level 0) rounded up, with their origin times 2^m
// level 0's; stored levels exactly halved, whatever their origin.
struct MipCase {
    const char* name;
    int x, y, w, h; // level 0's data window (OpenImageIO, y down)
    int fx, fy, fw, fh; // its display window
    bool decoded; // level 0 has oiio:ReducedResolutions
    unsigned int level;
    int lx, ly, lw, lh; // the level's data window
    bool expected; // whether the level is read
};

static void
checkMipLevelWindows()
{
    const MipCase cases[] = {
        // JPEG 2000 (OpenJPEG) with an image offset: (3, 8) is off the grid (the samples are one pixel off the
        // boxes), (4, 8) is on it at levels 1 and 2, not 3
        { "JPEG 2000 offset (3,8), level 1", 3, 8, 64, 48, 3, 8, 67, 56, true, 1, 2, 4, 32, 24, false },
        { "JPEG 2000 offset (4,8), level 1", 4, 8, 64, 48, 4, 8, 68, 56, true, 1, 2, 4, 32, 24, true },
        { "JPEG 2000 offset (4,8), level 2", 4, 8, 64, 48, 4, 8, 68, 56, true, 2, 1, 2, 16, 12, true },
        { "JPEG 2000 offset (4,8), level 3", 4, 8, 64, 48, 4, 8, 68, 56, true, 3, 1, 1, 8, 6, false },
        // 61x44: decoded levels rounded up, levels 1 and 2 (44 is not a multiple of 8)
        { "61x44 decoded, level 1 31x22", 0, 0, 61, 44, 0, 0, 61, 44, true, 1, 0, 0, 31, 22, true },
        { "61x44 decoded, level 2 16x11", 0, 0, 61, 44, 0, 0, 61, 44, true, 2, 0, 0, 16, 11, true },
        { "61x44 decoded, level 3 8x6", 0, 0, 61, 44, 0, 0, 61, 44, true, 3, 0, 0, 8, 6, false },
        { "61x44 decoded, level 1 rounded down 30x22", 0, 0, 61, 44, 0, 0, 61, 44, true, 1, 0, 0, 30, 22, false },
        // stored levels: exact only (rounded up, as OpenEXR's ROUND_UP, or down)
        { "61x44 stored, level 1 rounded up 31x22", 0, 0, 61, 44, 0, 0, 61, 44, false, 1, 0, 0, 31, 22, false },
        { "61x44 stored, level 1 rounded down 30x22", 0, 0, 61, 44, 0, 0, 61, 44, false, 1, 0, 0, 30, 22, false },
        { "64x48 stored, level 1 exact", 0, 0, 64, 48, 0, 0, 64, 48, false, 1, 0, 0, 32, 24, true },
        { "64x48 decoded, level 1 exact", 0, 0, 64, 48, 0, 0, 64, 48, true, 1, 0, 0, 32, 24, true },
        // an odd height: without an offset the top edge (y = 45) is off the grid; in a 64x48 display window, the top
        // edge is at y = 48 and the bottom box is cut
        { "64x45 decoded, level 1", 0, 0, 64, 45, 0, 0, 64, 45, true, 1, 0, 0, 32, 23, false },
        { "64x45 at the top of 64x48, decoded, level 1 32x23", 0, 0, 64, 45, 0, 0, 64, 48, true, 1, 0, 0, 32, 23, true },
        { "64x45 at the top of 64x48, stored, level 1 32x23", 0, 0, 64, 45, 0, 0, 64, 48, false, 1, 0, 0, 32, 23, false },
        // a data window at (8, 8) in 64x64: stored levels keep level 0's origin (OpenEXR), decoded ones are scaled
        { "48x40 at (8,8) stored, level origin (8,8)", 8, 8, 48, 40, 0, 0, 64, 64, false, 1, 8, 8, 24, 20, true },
        { "48x40 at (8,8) decoded, level origin (8,8)", 8, 8, 48, 40, 0, 0, 64, 64, true, 1, 8, 8, 24, 20, false },
        { "48x40 at (8,8) decoded, level origin (4,4)", 8, 8, 48, 40, 0, 0, 64, 64, true, 1, 4, 4, 24, 20, true },
    };
    for (const MipCase& c : cases) {
        ImageSpec spec0(c.w, c.h, 3, TypeDesc::UINT8);
        spec0.x = c.x;
        spec0.y = c.y;
        spec0.full_x = c.fx;
        spec0.full_y = c.fy;
        spec0.full_width = c.fw;
        spec0.full_height = c.fh;
        if (c.decoded) {
            spec0.attribute("oiio:ReducedResolutions", 1);
        }
        ImageSpec levelSpec(c.lw, c.lh, 3, TypeDesc::UINT8);
        levelSpec.x = c.lx;
        levelSpec.y = c.ly;
        OfxRectI level0, format;
        int dataOffset;
        specWindowsInt(spec0, false, &level0, &format, &dataOffset);
        const bool got = mipLevelWindow(spec0, level0, levelSpec, c.level).has_value();
        if (got == c.expected) {
            std::printf("  ok   mipLevelWindow: %s: %s\n", c.name, got ? "read" : "not read");
        } else {
            std::printf("  FAIL mipLevelWindow: %s: %s, expected %s\n", c.name, got ? "read" : "not read", c.expected ? "read" : "not read");
            ++failures;
        }
    }
}

int
main()
{
    std::printf("==== ReadOIIO EXR layer/view mapping ====\n");
    // getLayers() must read both multi-view layouts (66f93fff): OpenEXR's layer.view.channel, with the default view's
    // channels unprefixed, and Nuke's view.layer.channel (#75), which ReadOIIO read as a layer of the default view.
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
    // view names are matched case-insensitively, and reported as declared in multiView (6257f271: the name as
    // written in the channel was kept, and getLayers(), which compares view names exactly, put depth.Right.Z in the
    // default view)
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
    // Multi-part files: the layer of a channel comes from its name, not from the name of its part (OpenEXR
    // MultiViewOpenEXR.rst, Part Naming). The R, G, B, A of the first part of a view that has them are the Color layer,
    // whatever the part's name, and Color is the first layer of the menu, wherever its part is in the file. The part
    // name is the layer of the other channels without a layer, and of the colour channels of a later part.
    // WriteOIIO's Split Views,Layers with the colour plane after the other one: unnamed parts, which OpenImageIO names
    // subimage00, subimage01 (Color was subimage01, after Extra in the menu)
    checkParts("multi-part, the colour part second, parts named by OpenImageIO",
               { { "subimage00", "", { "Extra.A", "Extra.U", "Extra.V" } }, { "subimage01", "", { "R", "G", "B", "A" } } },
               "Main/Extra:0.0,1,2 Main/Color:1.0,1,2,3 | Color Extra");
    // the parts as the reference host names them, rgba and depth (Color was rgba)
    checkParts("multi-part, parts named rgba and depth",
               { { "rgba", "", { "R", "G", "B", "A" } }, { "depth", "", { "depth.Z" } } },
               "Main/Color:0.0,1,2,3 Main/depth:1.0 | Color depth");
    // two parts with R, G, B: the second keeps its name
    checkParts("multi-part, colour channels in two parts",
               { { "beauty", "", { "R", "G", "B", "A" } }, { "diffuse", "", { "R", "G", "B" } } },
               "Main/Color:0.0,1,2,3 Main/diffuse:1.0,1,2 | Color diffuse");
    // channels without a layer that are not colour channels: the part name is their layer, as before
    checkParts("multi-part, unnamed X, Y, Z and U, V in named parts",
               { { "rgba", "", { "R", "G", "B", "A" } }, { "P", "", { "X", "Y", "Z" } }, { "motion", "", { "U", "V" } } },
               "Main/Color:0.0,1,2,3 Main/P:1.0,1,2 Main/motion:2.0,1 | Color P motion");
    // a named single part (OpenEXR's name attribute, which a file written with the multi-part API has): its R, G, B, A
    // are Color, and U is the layer beauty (it was beauty, R, G, B, A, then beauty.2, U)
    checkParts("single part named beauty, R, G, B, A and U",
               { { "beauty", "", { "R", "G", "B", "A", "U" } } },
               "Main/Color:0.0,1,2,3 Main/beauty:0.4 | Color beauty");
    // a PSD-like file: an unnamed composite, then named layers of R, G, B, A: the composite is Color, the others keep
    // their names
    checkParts("unnamed composite, then named layers (PSD)",
               { { "", "", { "R", "G", "B", "A" } }, { "bg", "", { "R", "G", "B", "A" } }, { "fg", "", { "R", "G", "B", "A" } } },
               "Main/Color:0.0,1,2,3 Main/bg:1.0,1,2,3 Main/fg:2.0,1,2,3 | Color bg fg");
    // a layer whose channels are in two parts: a layer per part (they were one layer, whose channels were all read from
    // the last part)
    checkParts("multi-part, a layer in two parts",
               { { "a", "", { "R", "G", "B", "diffuse.R", "diffuse.G" } }, { "b", "", { "other.U", "diffuse.B" } } },
               "Main/Color:0.0,1,2 Main/diffuse:0.3,4 Main/other:1.0 Main/Part1.diffuse:1.1 | Color diffuse other Part1.diffuse");
    // a part per view (OpenEXR MultiViewOpenEXR.rst's "Simple stereo EXR"), the colour after another layer
    checkParts("multi-part, two views",
               { { "depthleft", "left", { "depth.Z" } }, { "rgbleft", "left", { "R", "G", "B" } }, { "rgbright", "right", { "R", "G", "B" } },
                 { "depthright", "right", { "depth.Z" } } },
               "left/depth:0.0 left/Color:1.0,1,2 right/Color:2.0,1,2 right/depth:3.0 | Color depth");
    checkLayerSubimages("pages without names (a pyramid or multi-page TIFF, an ICO file)", { { "", "" }, { "", "" }, { "", "" } }, { 0 });
    checkLayerSubimages("named parts (OpenEXR)", { { "rgba", "" }, { "aov", "" }, { "depth", "" } }, { 0, 1, 2 });
    checkLayerSubimages("an unnamed first subimage, then named layers (PSD)", { { "", "" }, { "bg", "" }, { "fg", "" } }, { 0, 1, 2 });
    checkLayerSubimages("views of one part name", { { "rgba", "left" }, { "rgba", "right" } }, { 0, 1 });
    checkLayerSubimages("a repeated name (a layer), and an unnamed page between named ones", { { "a", "" }, { "", "" }, { "b", "" }, { "a", "" }, { "c", "" } }, { 0, 2, 3, 4 });
    checkMipLevelWindows();
    std::printf(failures ? "SOME LAYER TESTS FAILED\n" : "ALL LAYER TESTS PASSED\n");
    return failures ? 1 : 0;
}
