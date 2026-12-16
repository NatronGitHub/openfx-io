# openfx-io's OCIO plug-ins and OpenColorIO's own OFX plug-ins

## TL;DR

OpenColorIO 2.6.0 ships two example OFX plug-ins in its sources, `OpenColorIO.OCIOColorSpace` and
`OpenColorIO.OCIODisplayView`, which apply a colorspace or display-view transform on the CPU to half or float images.
openfx-io ships six OCIO plug-ins (`fr.inria.openfx.OCIOColorSpace`, `OCIODisplay`, `OCIOCDLTransform`,
`OCIOFileTransform`, `OCIOLogConvert`, `OCIOLookTransform`) that share one render path with (un)premultiplication, a
mask, a mix, a processor cache and an optional OpenGL render. For a float image without premultiplication, mask or mix,
the two colorspace plug-ins should give the same pixels; nothing in OpenColorIO's plug-ins is worth borrowing as code.
Black-box runs of the reference host's seven OCIO nodes give the same colours as ours in 31 of 35 shared cases, and
show one bug of ours (the default colorspace fails with OCIO's own ACES configs), whose fix changes saved projects, and a
list of features ours lack.

## Summary

The two sets of plug-ins call the same OpenColorIO API in the same way where they overlap. Both build an
`OCIO::ColorSpaceTransform` (or a display-view transform), get a processor from the config with the plug-in's context,
and apply `getOptimizedCPUProcessor(…, OPTIMIZATION_DEFAULT)` to packed pixels. Their scope differs: OpenColorIO's set
has two plug-ins, takes its config only from the `$OCIO` environment variable, and is a CPU-only example with no
pre-built binaries. openfx-io's set has six plug-ins, a config-file parameter on the colorspace-based ones, menus with
families, roles and named transforms, a GPU path, and the extensions that Natron uses.

The render paths differ more than the transforms. openfx-io's plug-ins copy the render window to a float buffer,
unpremultiply it if asked, apply the processor, then premultiply, mask and mix into the output. OpenColorIO's plug-ins
apply the processor directly from the source to the output image, and they compute the start of the render window as
if every image started at pixel (0, 0). The OFX spec allows images that start elsewhere, and by default tells the
host that a plug-in supports tiles. A host that passes such images gets wrong pixels from OpenColorIO's plug-ins.

The same pixels are expected from `OCIOColorSpace` on both sides for a float RGBA image, with premultiplication, mask
and mix off, the same config, context and OpenColorIO build. They can't be the same for half images (openfx-io accepts
only float), for premultiplied input (openfx-io unpremultiplies by default when the input is premultiplied), for the
inverse of a display-view transform (openfx-io's `OCIODisplay` has no Inverse parameter, although OCIO can invert its
pipeline), or on the GPU. Projects saved by Natron name
the `fr.inria.openfx.*` identifiers, which official releases shipped, so the plug-ins can't be replaced by
OpenColorIO's. One question stays open: the CDL that openfx-io's `OCIOCDLTransform` applies depends on the version of the `$OCIO`
config, and setting a CDL style alone would not change that.

The reference host, a commercial compositor with its own OCIO nodes, was compared by black-box runs and its public
documentation. Its nodes and ours render the same colours in 31 of 35 shared cases, although it bundles OCIO 2.4.2 and
ours used 2.6.0. The four other cases differ at the pixels with an alpha of 2, $+\infty$ or NaN when ours unpremultiply
or mix, by a clamp that the reference node adds to its display output, and at three pixels of the alpha channel view.
The runs found one bug of ours. With a config that has no `reference` role as `$OCIO`, such as OCIO's built-in ACES
configs, the colorspaces default to the name `reference`, and `OCIODisplay` and `OCIOLookTransform` fail at their
defaults. Natron doesn't save parameters left at their default, so a fix changes saved projects: it can go into the
unreleased version 2 of `OCIOColorSpace` and `OCIOLookTransform`, but `OCIODisplay` needs a new major version. The runs also list features ours lack,
such as keeping the source alpha, an inverse and a saturation in `OCIODisplay`, a working space for the CDL and file
transforms, and a named-transform node.

## Introduction

[OpenColorIO](https://opencolorio.readthedocs.io/en/latest/) (OCIO) is the colour-management library that VFX
applications share: a config file names colorspaces, displays, views and looks, and the library builds a *processor*
that converts pixels between them. [OpenFX](https://github.com/AcademySoftwareFoundation/openfx) (OFX) is the plug-in
API that Natron and other compositors host. Since OCIO 2.1, OCIO's sources include OFX plug-ins
([`docs/releases/ocio_2_1.rst`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/docs/releases/ocio_2_1.rst#L56-L69)),
so a maintainer may ask whether openfx-io still needs its own, whether they compute the same thing, and whether either
side does something the other should copy.

This article answers those questions for OCIO 2.6.0's
[`vendor/openfx`](https://github.com/AcademySoftwareFoundation/OpenColorIO/tree/v2.6.0/vendor/openfx) ("theirs" below)
and openfx-io's [`OCIO/`](.) plug-ins with the shared code in [`IOSupport/`](../IOSupport) ("ours"). Every claim cites
the code: ours by relative links, theirs at tag `v2.6.0` ([OCIO 2.6.0](#ref-ocio)). Where the code doesn't tell, the
article says so. Section 9
adds the reference host, whose claims come only from its public documentation and from black-box runs, described
there.

Section 1 lists what each side provides. Sections 2 and 3 follow the order in which a render needs things: the config,
then the transform of each plug-in. Section 4 covers what happens to the pixels around the transform, and Section 5
the user interface. Section 6 covers the OFX features each side uses. Section 7 explains why the identifiers can't
change, and Section 8 when the two sides give the same pixels. Section 9 compares both with the reference
host's nodes. Section 10 lists what could be borrowed, and Section 11 the open question about the CDL
style.

## 1. What each side provides

OCIO's plug-ins ([OCIO 2.6.0](#ref-ocio)) are built only when `OCIO_BUILD_OPENFX` is on (it is off by default,
[`CMakeLists.txt`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/CMakeLists.txt#L141)), into
one bundle, `OpenColorIO.ofx.bundle`
([`vendor/openfx/CMakeLists.txt`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/CMakeLists.txt#L42-L101)).
OCIO 2.1's release notes are still in the 2.6.0 sources. They say: "There are currently no pre-built executables
available, so you will need to compile these yourself"
([`ocio_2_1.rst`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/docs/releases/ocio_2_1.rst#L66-L67)),
and the install guide recommends a static OCIO build for them
([`installation.rst`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/docs/quick_start/installation.rst#L526-L539)).
They build against OFX 1.4 at least, 1.5 recommended
([`FindExtPackages.cmake`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/share/cmake/modules/FindExtPackages.cmake#L140-L147)),
with a copy of the OFX C++ Support library modified to build without warnings
([`Support/README.md`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/Support/README.md#L28-L35)).

Ours are part of the `IO.ofx` bundle, need OCIO 2.5 or later
([`GenericOCIO.h`](../IOSupport/GenericOCIO.h#L54-L56)), and are shipped in Natron's packages ([Natron](#ref-natron)), which build openfx-io
with CMake
([Natron's `build-plugins.sh`](https://github.com/NatronGitHub/Natron/blob/42cb73f5de8ad5708196f35101ca24cef5c1876b/tools/jenkins/build-plugins.sh#L15)),
and in the testing bundles of openfx-io's
[`natron_testing`](https://github.com/NatronGitHub/openfx-io/releases/tag/natron_testing) release
([`README.md`](../README.md#natrons-testing-bundles)).

| | ours | theirs |
|---|---|---|
| plug-ins | `OCIOColorSpace`, `OCIODisplay`, `OCIOCDLTransform`, `OCIOFileTransform`, `OCIOLogConvert`, `OCIOLookTransform` | `OCIOColorSpace`, `OCIODisplayView` |
| identifiers | `fr.inria.openfx.<name>` | `OpenColorIO.<name>` ([`OCIOMain.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOMain.cpp#L7-L16)) |
| versions | 2.0, with 1.x kept as obsolete, except `OCIODisplay` 1.3 (e.g. [`OCIOColorSpace.cpp`](OCIOColorSpace.cpp#L51-L57), [`OCIODisplay.cpp`](OCIODisplay.cpp#L54-L56)) | 1.0 |
| grouping | `Color/OCIO` | `OpenColorIO` ([`OCIOUtils.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOUtils.cpp#L75-L92)) |
| contexts | general, filter, paint ([`OCIOColorSpace.cpp`](OCIOColorSpace.cpp#L192-L194)) | filter, general |
| pixel depths | float ([`OCIOColorSpace.cpp`](OCIOColorSpace.cpp#L197)) | half, float |
| components | RGBA, RGB; an Alpha mask ([`OCIOColorSpace.cpp`](OCIOColorSpace.cpp#L214-L235)) | RGBA, RGB ([`OCIOUtils.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOUtils.cpp#L94-L109)) |
| tiles, multi-resolution | declared on ([`OCIOColorSpace.cpp`](OCIOColorSpace.cpp#L199-L200)) | not declared: the OFX defaults, both on ([`ofxImageEffect.h`](https://github.com/AcademySoftwareFoundation/openfx/blob/OFX_Release_1.5.1/include/ofxImageEffect.h#L829-L857)) |
| render thread safety | fully safe | not declared: instance safe by default ([`ofxImageEffect.h`](https://github.com/AcademySoftwareFoundation/openfx/blob/OFX_Release_1.5.1/include/ofxImageEffect.h#L619-L628)) |
| GPU | OpenGL, opt-in | none |
| pre-built binaries | Natron packages, `natron_testing` | none |
| licence | GPL 2 or later | BSD-3-Clause |

The bundle folders that OCIO's CMake picks are worth a note for anyone building theirs. It installs every 64-bit
Apple build into `MacOS-x86-64`, every 64-bit Unix build into `Linux-x86-64` and every 64-bit Windows build into
`Win64`
([`vendor/openfx/CMakeLists.txt`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/CMakeLists.txt#L66-L85)).
OFX 1.5.1 ([OpenFX](#ref-ofx)) deprecates `MacOS-x86-64` in favour of `MacOS`
([`ofxPackaging.rst`](https://github.com/AcademySoftwareFoundation/openfx/blob/OFX_Release_1.5.1/Documentation/sources/Reference/ofxPackaging.rst#L77-L92)).
For Linux on arm64 it suggests `Linux-aarch64`, in a section that it calls "not yet normative, but informational"
([`ofxPackaging.rst`](https://github.com/AcademySoftwareFoundation/openfx/blob/OFX_Release_1.5.1/Documentation/sources/Reference/ofxPackaging.rst#L110-L124)).
OpenFX's `main` branch, after 1.5.1, adds a normative `Win-arm64ec` folder for Windows on Arm
([`ofxPackaging.rst`](https://github.com/AcademySoftwareFoundation/openfx/blob/c3471dfbc4a7bf4875076960499330321f9cf09f/Documentation/sources/Reference/ofxPackaging.rst#L111-L143)).
An arm64 build of theirs thus lands in a folder named for x86-64 on macOS and Linux, and in `Win64` on Windows.

## 2. Configuration

A transform needs a config first, and the two sides find it differently. Theirs use OCIO's process-wide current
config ([OCIO 2.6.0](#ref-ocio)), `OCIO::GetCurrentConfig()`, set once from the environment
([`OCIOUtils.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOUtils.cpp#L111-L121)).
OCIO reads `$OCIO` there, which may be a config path, an `.ocioz` archive or a built-in config URI such as
`ocio://default`; with `$OCIO` unset, it logs "Color management disabled" and returns a raw config whose only
colorspace is `raw`
([`Config.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/Config.cpp#L1252-L1277),
[`Config.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/Config.cpp#L75-L81)).
The config is shared with anything else in the process that uses the same OCIO library, and theirs never reload it.
An invalid `$OCIO` makes `CreateFromEnv()` throw while the menus are described. Theirs don't catch it there, so the
entry point of their Support library catches it, and the action returns `kOfxStatFailed`
([`ofxsImageEffect.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/Support/Library/ofxsImageEffect.cpp#L2827-L2841)).

Ours give `OCIOColorSpace`, `OCIODisplay` and `OCIOLookTransform` an "OCIO Config File" parameter, whose default is
`$OCIO`, or a warning text when `$OCIO` is unset or invalid
([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L1753-L1801)). Each instance loads it with
`OCIO::Config::CreateFromFile()` into its own shared config, which renders copy under a lock so that a reload on the
main thread can't change a running render ([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L512-L562),
[`OCIOProcessorCache.h`](../IOSupport/OCIOProcessorCache.h#L118-L159)). `CreateFromFile()` also accepts an `ocio://`
URI ([`Config.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/Config.cpp#L1279-L1292)),
so a built-in config can be typed in. The parameter is a file path that must exist (`setFilePathExists(true)`).
Natron 2.6 ([Natron](#ref-natron)) passes a value of the form `scheme://…` to the plug-in unchanged, where it turns other
relative paths into paths in the project's folder
([`Project.cpp`](https://github.com/NatronGitHub/Natron/blob/42cb73f5de8ad5708196f35101ca24cef5c1876b/Engine/Project.cpp#L4136-L4178)); Natron 2.5.0 has no such case
([`Project.cpp`](https://github.com/NatronGitHub/Natron/blob/v2.5.0/Engine/Project.cpp#L2525-L2551)). `OCIOLogConvert` has the same parameter and falls
back to the current config when the file can't be loaded ([`OCIOLogConvert.cpp`](OCIOLogConvert.cpp#L149-L176)).
`OCIOCDLTransform` and `OCIOFileTransform` have no config parameter and use the current config, that is `$OCIO`
([`OCIOCDLTransform.cpp`](OCIOCDLTransform.cpp#L426-L434), [`OCIOFileTransform.cpp`](OCIOFileTransform.cpp#L231-L234)).

*Context variables* are the `$NAME` variables that a config's file paths and looks may use, for example a shot name.
Theirs define one string parameter per variable that the config's `environment` section declares, with the config's
default in its hint, and set the non-empty ones on a copy of the current context
([`OCIOUtils.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOUtils.cpp#L359-L393),
[`OCIOUtils.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOUtils.cpp#L475-L495)).
Ours have four free key and value pairs in an "OCIO Context" group, set the same way on a copy of the config's context
([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L1912-L2002), [`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L582-L612)).
Neither side has a working-space parameter. The colorspace menus default to the `reference` role on our side
([`OCIOColorSpace.cpp`](OCIOColorSpace.cpp#L242-L243); Section 9.6 shows what that does with a config that lacks the
role), and to `scene_linear`, else `default`, else the first
colorspace on theirs
([`OCIOUtils.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOUtils.cpp#L207-L217)).

## 3. The transforms

With a config and a context, each plug-in builds an OCIO transform and asks the config for a processor. The table
lists the call, the direction, the looks and the processor that each plug-in uses; the paragraphs after it explain the
differences.

| plug-in | OCIO call | direction, inverse | looks |
|---|---|---|---|
| ours `OCIOColorSpace` | `config->getProcessor(context, in, out)`, a `ColorSpaceTransform` ([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L1020-L1044)) | Inverse swaps the names ([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L1599-L1616)) | none |
| theirs `OCIOColorSpace` | `ColorSpaceTransform` with `TRANSFORM_DIR_INVERSE` for Inverse ([`OCIOColorSpace.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOColorSpace.cpp#L40-L69)) | forward or inverse | none |
| ours `OCIODisplay` | `LegacyViewingPipeline` around a `DisplayViewTransform`, with Gain, Gamma and Channel View ([`OCIODisplay.cpp`](OCIODisplay.cpp#L452-L564)) | forward only, although the pipeline can be inverted | the view's |
| theirs `OCIODisplayView` | `DisplayViewTransform` ([`OCIODisplayView.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIODisplayView.cpp#L42-L73)) | forward or inverse | the view's |
| ours `OCIOLookTransform` | `LookTransform`, single look or a look combination ([`OCIOLookTransform.cpp`](OCIOLookTransform.cpp#L253-L309)) | Inverse also swaps the colorspaces | yes |
| ours `OCIOCDLTransform` | `CDLTransform` from parameters or a `.cc`/`.ccc` file, in the current config ([`OCIOCDLTransform.cpp`](OCIOCDLTransform.cpp#L204-L214)) | forward or inverse | none |
| ours `OCIOFileTransform` | `FileTransform` with an interpolation, in an editable copy of the current config ([`OCIOFileTransform.cpp`](OCIOFileTransform.cpp#L192-L254)) | forward or inverse | none |
| ours `OCIOLogConvert` | `scene_linear` to `compositing_log` roles or back ([`OCIOLogConvert.cpp`](OCIOLogConvert.cpp#L179-L210)) | by the Operation menu | none |

The two colorspace plug-ins compute the same transform in both directions. Our Inverse swaps the input and output
names; theirs passes `TRANSFORM_DIR_INVERSE`, and OCIO's `BuildColorSpaceOps()` ([OCIO 2.6.0](#ref-ocio)) then swaps the source and destination
names itself
([`ColorSpaceTransform.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/transforms/ColorSpaceTransform.cpp#L171-L177)).
Ours also list the config's named transforms after the colorspaces
([`OCIOColorSpace.cpp`](OCIOColorSpace.cpp#L60-L62)), which `ColorSpaceTransform` applies forward as a source and
inverted as a destination
([`ColorSpaceTransform.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/transforms/ColorSpaceTransform.cpp#L202-L207));
theirs list colorspaces only.

The display plug-ins differ in what surrounds the display-view transform. Ours wrap it in OCIO's
`LegacyViewingPipeline`, which can add an exposure gain before it, a gamma after it and a channel swizzle. Theirs have an
Inverse checkbox; ours have none, although the pipeline takes its direction from the display-view transform and
inverts all of its steps
([`LegacyViewingPipeline.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/apphelpers/LegacyViewingPipeline.cpp#L185-L186),
[`LegacyViewingPipeline.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/apphelpers/LegacyViewingPipeline.cpp#L393)), as OCIO's own tests do
([`LegacyViewingPipeline_tests.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/tests/cpu/apphelpers/LegacyViewingPipeline_tests.cpp#L288-L301)).
With Gain 1, Gamma 1 and Channel View RGB, ours set none of the three
([`OCIODisplay.cpp`](OCIODisplay.cpp#L490-L558)). The pipeline then applies the view's looks as a `LookTransform`,
followed by the display-view transform with its looks bypassed, which are the steps of the display-view transform
alone ([`LegacyViewingPipeline.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/apphelpers/LegacyViewingPipeline.cpp#L270-L393)). It differs in one more way: it needs a
colorspace as input and throws for a named transform, which a bare `DisplayViewTransform` accepts
([`LegacyViewingPipeline.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/apphelpers/LegacyViewingPipeline.cpp#L190-L205)); the input menu of our `OCIODisplay` lists colorspaces only.
A Gain other than 1 converts to the `scene_linear` role first, so that the gain acts in scene-linear
([`LegacyViewingPipeline.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/apphelpers/LegacyViewingPipeline.cpp#L283-L301)). Ours filter the View menu with the config's viewing rules for the input colorspace
([`OCIODisplay.cpp`](OCIODisplay.cpp#L177-L200)); theirs list every view of the display
([`OCIOUtils.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOUtils.cpp#L615-L655)).

Both sides apply `getOptimizedCPUProcessor(…, OCIO::OPTIMIZATION_DEFAULT)` on the CPU, with the image's depth as input
and output depth: always `BIT_DEPTH_F32` on our side
([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L967-L1014)), `F16` or `F32` on theirs
([`OCIOProcessor.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOProcessor.cpp#L33-L60)).
They differ in caching. Theirs ask the config for a processor at every render. OCIO's config has its own processor
cache, so the second request for the same transform is a lookup, but the plug-in keeps nothing. Ours keep the last
processor of each instance in an `OCIOProcessorCache`, whose key holds the config, the context's cache ID and every
parameter the processor depends on, and which render threads share under a lock
([`OCIOProcessorCache.h`](../IOSupport/OCIOProcessorCache.h#L42-L111)). Ours read the LUT files again when the host
purges its caches, or on the Reload button of `OCIOCDLTransform` and `OCIOFileTransform`, through
`OCIO::ClearAllCaches()` and a fresh copy of the config ([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L1712-L1733),
[`OCIOFileTransform.cpp`](OCIOFileTransform.cpp#L288-L309)); theirs have no reload.

On the GPU, ours use `getOptimizedGPUProcessor(OCIO::OPTIMIZATION_VERY_GOOD)`, extract a GLSL 1.2 shader with its LUT
textures, and keep it in the OpenGL context data until the processor's cache ID changes
([`GenericOCIOOpenGL.cpp`](../IOSupport/GenericOCIOOpenGL.cpp#L79-L165)). `OPTIMIZATION_VERY_GOOD` is the value of
`OPTIMIZATION_DEFAULT` in OCIO 2.6
([`OpenColorTypes.h`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/include/OpenColorIO/OpenColorTypes.h#L712-L723)),
so the CPU and GPU processors start from the same optimization flags. Theirs have no GPU path.

## 4. Pixel handling

The transform is the same call on both sides, so the pixels differ by what happens around it. Our render path is
shared by all six plug-ins and lives in `OCIOPluginBase`. The diagram shows it; each plug-in only supplies
`getProcessor()`.

```mermaid
flowchart TD
    R["OCIOPluginBase::render()"] --> G{"OpenGL render<br/>enabled by the host?"}
    G -- yes --> GPU["renderGPU(): load textures,<br/>refuse premult, mask, mix"]
    GPU --> GP["getProcessor(time)<br/>(identity: a matrix processor)"]
    GP --> AGL["GenericOCIO::applyGL()<br/>GPU processor, GLSL shader"]
    G -- no --> F["fetch source and output images,<br/>check float, same depth and components"]
    F --> T["copy the render window to a float buffer,<br/>unpremultiplied if (Un)premult is on"]
    T --> P["getProcessor(time):<br/>OCIOProcessorCache, else config->getProcessor()"]
    P -- "null: identity" --> C
    P --> A["OCIOProcessor: getOptimizedCPUProcessor(F32, F32)<br/>applied in place, multithreaded"]
    A --> C["copy to the output: premultiply,<br/>then mask and mix with the source"]
```

The CPU branch runs in [`OCIOPluginBase::render()`](OCIOPluginBase.cpp#L647-L719). It copies the render window into a
buffer the size of the window, unpremultiplied if the "(Un)premult" checkbox is on; applies the processor in place
there with [`OCIOPluginBase::apply()`](OCIOPluginBase.cpp#L480-L506); then copies back, premultiplied, and masked and
mixed with the source when the plug-in has a mask and a mix ([`OCIOPluginBase.cpp`](OCIOPluginBase.cpp#L428-L477)).
Let $c$ be a colour component of a source pixel, $\alpha$ its alpha, $s$ the same component in the source image, $T$
the OCIO transform, $m$ the mask value and $\mathrm{mix}$ the Mix parameter. With "(Un)premult" on, the output is

```math
o = s + w\,\bigl(\alpha'\,T(c/\alpha) - s\bigr), \qquad w = \mathrm{mix}\cdot m, \qquad
\alpha' = \min\bigl(\max(0, T_\alpha), F\bigr),
```

where $T_\alpha$ is the alpha that comes out of $T$, which is also the output alpha, and $F$ is `FLT_MAX`, the largest
float. The division by $\alpha$ is done only where $\alpha$ exceeds `FLT_EPSILON`, with an infinite $\alpha$ divided
as $F$; elsewhere $T$ gets $c$ itself. A pixel whose $\alpha'$ is 0, which includes an alpha that $T$ turns into NaN,
gets a colour of 0, and a mixed value that is NaN becomes 0
([SupportExt](#ref-supportext), [`ofxsMaskMix.h`](https://github.com/NatronGitHub/openfx-supportext/blob/bfe71675ca07a4883adc065a87d47e40aaa93b09/ofxsMaskMix.h#L427-L513),
[`ofxsMaskMix.h`](https://github.com/NatronGitHub/openfx-supportext/blob/bfe71675ca07a4883adc065a87d47e40aaa93b09/ofxsMaskMix.h#L518-L589),
[`ofxsMaskMix.h`](https://github.com/NatronGitHub/openfx-supportext/blob/bfe71675ca07a4883adc065a87d47e40aaa93b09/ofxsMaskMix.h#L623-L671)).
Major version 2 of our plug-ins clamps $w$ to $[0, 1]$ and version 1 doesn't
([`ofxsMaskMix.h`](https://github.com/NatronGitHub/openfx-supportext/blob/bfe71675ca07a4883adc065a87d47e40aaa93b09/ofxsMaskMix.h#L229-L249)).
The checkbox follows the input's premultiplication until the user sets it: on for a premultiplied RGBA input, off
otherwise ([`OCIOPluginBase.cpp`](OCIOPluginBase.cpp#L293-L313)). `OCIODisplay` has no mask and no mix
([`OCIODisplay.cpp`](OCIODisplay.cpp#L288)).

The GPU branch, [`renderGPU()`](OCIOPluginBase.cpp#L572-L642), applies the processor alone. Ours therefore report
OpenGL support only while "(Un)premult" is off, Mix is 1 and no mask is applied, and turn tiles off while OpenGL is
supported ([`OCIOPluginBase.cpp`](OCIOPluginBase.cpp#L281-L290)).

Theirs have none of this: no premultiplication, mask or mix, and all channels of the source go to OCIO as they are.
The processor runs in `OCIOProcessor::multiThreadProcessImages()`, on each thread's slice of the render window, from
the source image straight to the output image
([`OCIOProcessor.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOProcessor.cpp#L62-L102)).
That function computes the start of the slice as $y_1 \cdot \mathrm{rowBytes} + x_1 \cdot \mathrm{pixelBytes}$ from the
image's data pointer, where $(x_1, y_1)$ is the slice's corner in pixel coordinates, and uses the same offset and row
bytes for both images. The OFX data pointer ([OpenFX](#ref-ofx)) is "the lower left hand corner of an image", that is of its bounds
([`ofxImageEffect.h`](https://github.com/AcademySoftwareFoundation/openfx/blob/OFX_Release_1.5.1/include/ofxImageEffect.h#L1293-L1304)),
and with tiles and multiple resolutions on, as theirs leave them, "input and output images can be offset from the
origin"
([`ofxImageEffect.h`](https://github.com/AcademySoftwareFoundation/openfx/blob/OFX_Release_1.5.1/include/ofxImageEffect.h#L829-L857)).
The offset is thus right only when both images' bounds start at $(0, 0)$ and their rows have the same length. Ours
subtract the bounds' corner and take a signed row length
([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L996-L998)).

Neither side reads the render scale: a colour transform is the same at every scale. Ours check that the images match
the render scale (`checkBadRenderScaleOrField`, [`OCIOPluginBase.cpp`](OCIOPluginBase.cpp#L669-L680)); theirs don't.
Both multithread the CPU render with the OFX multithread suite through their Support libraries (`PixelProcessor` on
our side, `ImageProcessor` on theirs). Ours also check depth, components and the render window, and fail the render
with `kOfxStatFailed` and a persistent message ([`OCIOPluginBase.cpp`](OCIOPluginBase.cpp#L97-L138)); theirs log
the OCIO error and return `kOfxStatErrFatal`
([`OCIOProcessor.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOProcessor.cpp#L55-L59)).

## 5. UI and help

The user meets the two sides first through their parameters. Our colorspace menus show each colorspace under its
family (as a cascading menu where the host supports one), with its description and its roles as the option's label,
then the named transforms ([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L380-L506)). The colorspace is stored in a
string parameter, which is saved and rendered; the menu is not saved and only edits the string
([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L1806-L1843)). In Natron, the menus are rebuilt when another config
is loaded ([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L545-L556)). Each plug-in has a description, a hint on each
parameter, Inverse and Swap Colorspaces where they apply
([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L1680-L1707)), and an "OCIO config help..." button that prints the
OCIO version, the config's description and its colorspaces, looks or displays and views
([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L1201-L1363)).

Theirs list the colorspace names flat, with a TODO to use `ColorSpaceMenuHelper` for categories
([`OCIOUtils.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOUtils.cpp#L186-L228)).
A menu's index is saved, and each menu has a secret `_store` string parameter with the name. When a project is opened
with a config that lacks the name, theirs append it to the menu as "(missing)", select it and warn
([`OCIOUtils.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOUtils.cpp#L544-L613)).
Their `OCIOColorSpace` has a Swap button, and warns when the two colorspaces have different reference spaces and the
config has several view transforms, because OCIO then converts through the config's default view transform
([`OCIOColorSpace.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOColorSpace.cpp#L89-L140),
[`ColorSpaceTransform.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/transforms/ColorSpaceTransform.cpp#L348-L375)).
Theirs set no plug-in description and have no help button.

## 6. OFX features

Beyond the transform, the two sides use different parts of OFX. Ours support the OFX OpenGL render
(`kOfxImageEffectPropOpenGLRenderSupported`) with an "Enable GPU Render" checkbox, off by default. It is disabled on
hosts that don't advertise OpenGL, on DaVinci Resolve (which advertises OpenGL but never renders with it), and on
hosts older than OFX 1.4, where a plug-in can't switch the OpenGL render
([`OCIOPluginBase.cpp`](OCIOPluginBase.cpp#L142-L164)). The OpenGL context data comes from Natron's
`kNatronOfxImageEffectPropOpenGLContextData` when the host provides it, and from the instance otherwise
([`OCIOPluginBase.cpp`](OCIOPluginBase.cpp#L521-L569), [`OCIOPluginBase.cpp`](OCIOPluginBase.cpp#L598-L621)). Ours define an "Apply Mask" checkbox only on hosts that report mask clips as always connected, and work without it
elsewhere ([SupportExt](#ref-supportext), [`ofxsMaskMix.h`](https://github.com/NatronGitHub/openfx-supportext/blob/bfe71675ca07a4883adc065a87d47e40aaa93b09/ofxsMaskMix.h#L176-L189),
[`OCIOPluginBase.cpp`](OCIOPluginBase.cpp#L81)). The Natron-specific parts are the menus rebuilt after describe,
cascading menus, and the View menu filtered by viewing rules, each used only when the host is Natron or advertises the
feature ([`OCIODisplay.cpp`](OCIODisplay.cpp#L714-L776)).

Theirs use plain OFX and edit the options of choice parameters of instances (to add "(missing)" entries and to rebuild
the View menu), which ours do only in Natron because, as our code notes, other hosts don't support it
([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L547-L551)). Which hosts honour those edits of theirs is
unknown; their own comment notes that "some hosts don't honor option labels"
([`OCIOUtils.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/vendor/openfx/OCIOUtils.cpp#L583-L586)).

## 7. Compatibility

These differences would matter only if one set could replace the other, and the identifiers rule that out. A project
names each node's plug-in identifier and major version. Natron 2.5.0 ([Natron](#ref-natron)), an official release, shipped all six of ours as
`fr.inria.openfx.*` version 1 ([`released-versions.txt`](../tests/released-versions.txt#L1-L12)), and projects saved by
official releases must keep loading, with the same parameters
([Maintainer Guide, Code (Natron)](https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#code-natron)).
Theirs use other identifiers (`OpenColorIO.*`) and other parameter names (`src_cs`, `dst_cs`, `display`, `view`,
`context_*`), and lack four of the six plug-ins. Replacing ours would break every saved project that uses them; both
bundles can be installed side by side, since the identifiers don't collide.

## 8. Same results

The comparison so far gives the conditions under which the two colorspace plug-ins should produce the same pixels:
a float RGBA or RGB image, "(Un)premult" off (or an opaque input), Mix 1 and no mask on our side, the same config
(ours loaded from the file that `$OCIO` names), the same context variables, the same colorspace pair, and the same
OpenColorIO build on the same CPU. Both then build the same `ColorSpaceTransform` processor, ask for the same
optimized F32 CPU processor and apply it to packed pixels; our copies to and from the buffer do no arithmetic. The
same holds for the display plug-ins with Gain 1, Gamma 1, Channel View RGB and theirs' Inverse off, where our
`LegacyViewingPipeline` adds nothing (Section 3). `OCIO_OPTIMIZATION_FLAGS` ([OCIO 2.6.0](#ref-ocio)), which forces an
optimization level
([`OpenColorTypes.h`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/include/OpenColorIO/OpenColorTypes.h#L835-L840)),
acts on both sides alike in one process.

They can't give the same pixels in these cases:

- **Half images:** theirs process them with an F16 processor; ours accept only float, so the host converts first.
  Whether OCIO's F16 CPU processor gives the F32 result rounded to half is unknown: no run compared them.
- **Premultiplied input:** ours unpremultiply by default (Section 4); theirs transform premultiplied values.
- **Mask and Mix:** theirs have neither.
- **Inverse display-view:** only theirs have an Inverse parameter.
- **Images whose bounds don't start at $(0, 0)$:** theirs read and write the wrong pixels (Section 4).
- **Different OpenColorIO builds:** a statically linked OCIO in theirs and the OCIO that ours load may be different
  versions, which may give different results.
- **The GPU:** our OpenGL render evaluates a shader with LUT textures, which in general differs from the CPU result
  by more than rounding; theirs have no GPU path. How far apart the two are is unknown: no run measured it.

## 9. The reference host

The comparison so far is between two sets of OFX plug-ins. The reference host is the commercial compositor whose
documentation the links below point to; this article uses the Maintainer Guide's name for it, the host that the
plug-ins are compared with
([Maintainer Guide, Reference host](https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#reference-host-its-features-not-its-bugs)).
It has its own OCIO nodes with the same six names as ours plus an `OCIONamedTransform`, and its documentation describes them
([OCIOColorSpace](https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociocolorspace.html), [OCIODisplay](https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociodisplay.html),
[OCIOCDLTransform](https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociocdltransform.html), [OCIOFileTransform](https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociofiletransform.html),
[OCIOLogConvert](https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociologconvert.html), [OCIOLookTransform](https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociolooktransform.html),
[OCIONamedTransform](https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ocionamedtransform.html)). This section compares them with ours and theirs. It uses only that
documentation ([reference host](#ref-refhost)) and black-box runs of version 17.1v3, which bundles OCIO 2.4.2: its
read-only library-version parameter says so, and so does the PyOpenColorIO module it ships
([its OCIO and configs](#ref-refhost-ocio)).

### 9.1 Method

Several kinds of runs were made. A script listed every parameter of each node through the host's public Python API,
with its name, type, default and flags. A second set of scripts set up one node per case, rendered a 24-pixel RGBA
image, and saved the values. The image holds a grey ramp from −1 to 16, colour patches, alphas of 0.5, 0.25, 0 and 2,
a large colour (100, 50, 10), a negative colour, and $+\infty$ and NaN in red. Of the 41 reference cases, 35 were also
run on our side; the other six use features that ours lack (a working space in the CDL and file nodes, an inverse, a
saturation and a matte overlay in the display node, and a named transform). Ours rendered those 35 cases through
openfx-io's in-process test host ([`ofx_test_host.h`](../tests/ofx_test_host.h)), with the plug-in sources of commit
`b9ed28b0` of openfx-io's `master` compiled without optimization, as the test programs are, and OCIO 2.6.0. The two
outputs were compared value by value. A value $o$ of ours differs from the reference value $r$ when

```math
|r - o| \gt 10^{-5} \max(1, |r|) ,
```

where NaN equals NaN, and an infinity equals the infinity of the same sign. The cases use two configs that ship with
the reference host: an ACES 2.0 CG config for OCIO 2.4 and its `nuke-default` config. A third set of runs used a small
test config, with context variables, looks and two displays, to check menus, context variables and looks. The same
transforms were also run through the host's bundled PyOpenColorIO, which separates what the library does from what the
node does. Last, the defaults of our `OCIOColorSpace`, `OCIODisplay` and `OCIOLookTransform` were rendered with no
parameter set, with `$OCIO` naming the reference host's ACES config, OCIO's built-in
`cg-config-v5.0.0_aces-v2.1_ocio-v2.6`, or `nuke-default`, and once more after a user edit of the "OCIO Config File"
parameter that loads a config without a `reference` role. The render program and the scripts are not published.

### 9.2 Render agreement

In 31 of the 35 shared cases, no colour value differs: the colorspace conversions, the inverse, roles typed as names,
the CDL forward, inverse and from `.cc` and `.ccc` files, the 1D and 3D LUT files with every interpolation and their
inverses, the log conversions, the looks, and the ACES 2.0 SDR display with gain, gamma, luminance and red channel
views. On those display cases, the largest absolute difference is below $3.4\times10^{-6}$, despite the different OCIO
versions. With the version-2 ACES config, neither side clamps a CDL; with a version-1 config such as `nuke-default`,
ours clamp at 0 before the power (Section 11), and the reference node was not run there.

Alpha explains most of the four other cases. Ours pass all four channels to OCIO, whose CPU processor changes an alpha
of 2 to 2.0000227 in some transforms, and the alpha of the $+\infty$ and NaN pixels to NaN; PyOpenColorIO does the
same, so it is OCIO's doing. The reference node processes only its `channels`, RGB by default, and copies alpha from
the source. The four cases are these:

- **"(Un)premult" on:** ours divide the alpha-2 pixel by 2 and the reference node doesn't. Ours premultiply the
  $+\infty$ and NaN pixels by an $\alpha'$ of 0 (Section 4) and output $(0, \pm 0, \pm 0, 0)$, where the reference
  node keeps the colours that OCIO computes, infinite or NaN values among them, with alpha 1.
- **Mix 0.5:** the $+\infty$ pixel keeps its infinite colours on both sides, but its alpha, which OCIO made NaN, mixes
  to 0 on our side and stays 1 on the reference's. The NaN pixel becomes $(0, 0, 0, 0)$ on ours, since our mix turns
  NaN into 0, and keeps NaN colours with alpha 1 on the reference's.
- **The un-tone-mapped Display P3 view** gives 18 differing values: the reference node outputs $\max(0, x)$, and 0 for
  NaN, while ours keep negative values and NaN, as the host's own PyOpenColorIO does, so the clamp is the node's, not
  the library's.
- **The alpha channel view** differs at three pixels. At the $+\infty$ and NaN pixels, ours show the NaN alpha that OCIO
  made and the reference shows 0, as its display clamp does. At the grey −1, the reference shows 0 and ours 1; the runs
  don't explain that one.

In four more cases, the colours agree and only the alpha of OCIO differs, so 27 of the 35 cases agree in all four
channels.

### 9.3 ColorSpace

The colorspace node is where the three sides overlap the most. The table adds the reference host's column to Sections
1 to 5; its entries come from the parameter listing and the renders, unless they cite the documentation.

| | ours `OCIOColorSpace` | theirs `OCIOColorSpace` | reference host `OCIOColorSpace` |
|---|---|---|---|
| inputs | Source, Mask | Source | input, mask |
| depths | float | half, float | float |
| colorspace parameters | string, shown by a menu with families | menu, plus a secret `_store` string that restores a missing name | menu: the config's roles first, as "role (colorspace)", then the colorspaces by family |
| default colorspace | `reference` role, or the name `reference` where the config lacks it (9.6) | `scene_linear`, else `default`, else the first | `scene_linear` |
| inverse | Inverse, saved | Inverse | a reverse parameter that projects don't save and the documentation doesn't list |
| swap | Swap Colorspaces | Swap | a swap button ([docs](https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociocolorspace.html)) |
| context variables | four key and value pairs | one per variable of the config | four key and value pairs |
| config | per node, default `$OCIO` | `$OCIO` | the project's |
| premultiplication, mask, mix | yes | no | yes, with an unpremultiply channel and mask options |
| alpha | processed by OCIO | processed by OCIO | copied from the source (channels RGB) |
| unknown colorspace | the render fails with OCIO's message | an OCIO error | an error, the name kept in the menu, black output |
| warning for scene/display conversions | no | yes | no |
| same colours as ours | (ours) | expected (Section 8) | yes, except at the alpha-2, $+\infty$ and NaN pixels with "(Un)premult" or Mix (9.2) |

### 9.4 Display and DisplayView

The display nodes differ more, because each side wraps the display-view transform differently.

| | ours `OCIODisplay` | theirs `OCIODisplayView` | reference host `OCIODisplay` |
|---|---|---|---|
| inputs | Source | Source | input, mask |
| input colorspace default | `reference` role | `scene_linear` | `scene_linear` |
| display and view | strings shown by menus | menus | menus |
| view after a display change | kept if the new display has it, else its default | the same | the same |
| inverse | no | yes | yes ([docs](https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociodisplay.html)) |
| gain, gamma | yes | no | yes |
| saturation | no | no | yes, in scene-linear before the view |
| channel view | RGB, R, G, B, A, luminance | no | the same, plus a matte overlay |
| layer | no | no | yes |
| mask, mix, premultiplication | premultiplication only | none | a mask, no mix or unpremultiply |
| context variables | four pairs | one per variable | four pairs |
| output clamp | none | none | negatives and NaN to 0 |
| identity | never | when the source is data | unknown |
| same colours as ours | (ours) | expected (Section 8) | yes, except the un-tone-mapped view and the alpha channel view (9.2) |

Gain and gamma act on alpha on both our side and the reference's: with Gain 2 and Gamma 2.2, an alpha of 1 becomes
$2^{1/2.2} \approx 1.37$ on both.

### 9.5 The other four nodes

The other nodes have no counterpart in theirs, so they compare with the reference host alone. `OCIOCDLTransform` has
the same grade parameters. The reference node's parameter listing shows an invert checkbox where ours have a Direction menu (its `direction`
parameter is marked obsolete), a working space, `scene_linear` by default, in which it applies the grade, and a dialog
to pick a CCC id where ours have a menu. Its documentation still describes a Direction menu and a working space whose
default is `linear`
([docs](https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociocdltransform.html)).
`OCIOFileTransform` has the same file, CCC id, reload and interpolation parameters with the same default, linear, plus
the same working space and an invert checkbox, which its documentation lists as well
([docs](https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociofiletransform.html)). `OCIOLogConvert` has the same two operations, log to lin by default on both sides;
ours add a config file and a help button. `OCIOLookTransform` takes one look string on the reference side, with the
same syntax as our Look Combination, and the same inverse semantics, which keep the input and output colorspaces; it
adds an option to ignore a look whose file is missing and only convert between the colorspaces
([docs](https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociolooktransform.html)). With the test config, the looks, the look combinations, the fallback syntax and
the inverse gave the same pixels on both sides. The reference host's `OCIONamedTransform` applies a named transform
chosen in a menu ([docs](https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ocionamedtransform.html)); ours have no such node, and list the named transforms in
`OCIOColorSpace`'s menus instead.

### 9.6 Differences

The differences fall into three groups: a bug of ours, features ours lack, and reference behaviours that ours don't
copy, because plug-ins take a host's features, not its defects
([Maintainer Guide, Reference host](https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html#reference-host-its-features-not-its-bugs)).

**A bug of ours.** `OCIOColorSpace`, `OCIODisplay` and `OCIOLookTransform` default their colorspaces to the
`reference` role ([`OCIOColorSpace.cpp`](OCIOColorSpace.cpp#L242-L243), [`OCIODisplay.cpp`](OCIODisplay.cpp#L719),
[`OCIOLookTransform.cpp`](OCIOLookTransform.cpp#L470)). The default is computed when the plug-ins are described, from
the config that `$OCIO` names ([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L1760-L1777)). A config without that
role keeps the name `reference`, which is then neither a colorspace nor a role
([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L113-L232)). OCIO's own built-in CG configs have no `reference` role
([`cg-config-v5.0.0_aces-v2.1_ocio-v2.6.ocio`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/builtinconfigs/configs/cg-config-v5.0.0_aces-v2.1_ocio-v2.6.ocio#L15-L24)),
nor does the reference host's ACES config. With either of them as `$OCIO`, the runs of Section 9.1 give:

- `OCIOColorSpace`: an identity, since both of its names are `reference`
  ([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L617-L644));
- `OCIOLookTransform`: a failed render, with "The specified lookTransform specifies a src colorspace, 'reference',
  which is not defined.";
- `OCIODisplay`: a failed render, with "LegacyViewingPipeline error: Cannot find inputColorSpace, named 'reference'."

With `nuke-default`, whose `reference` role is `linear`, all three render. When the config file changes instead, through
the "OCIO Config File" parameter, ours reset each colorspace whose name the new config doesn't know, such as
`reference` from a `$OCIO` without that role, to the new config's `default` role, or else to its first colorspace, and
keep the names that it knows
([`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L1125-L1157),
[`GenericOCIO.cpp`](../IOSupport/GenericOCIO.cpp#L1175-L1192)). `OCIOColorSpace` and `OCIOLookTransform` then render.
`OCIODisplay` also needs a display of the new config: in Natron, it takes the config's default display when the new
config lacks the old one, but in other hosts it keeps the old display name, and the render fails when the new config
has no display of that name ("Display 'default' not found" in the test host,
[`OCIODisplay.cpp`](OCIODisplay.cpp#L585-L604)). Theirs and the reference host
default to `scene_linear`.

Fixing the default changes saved projects. Natron doesn't save a parameter left at its default value
([Natron](#ref-natron), [`NodeSerialization.cpp`](https://github.com/NatronGitHub/Natron/blob/42cb73f5de8ad5708196f35101ca24cef5c1876b/Engine/NodeSerialization.cpp#L139),
[`Knob.cpp`](https://github.com/NatronGitHub/Natron/blob/42cb73f5de8ad5708196f35101ca24cef5c1876b/Engine/Knob.cpp#L5267-L5287), [`KnobImpl.h`](https://github.com/NatronGitHub/Natron/blob/42cb73f5de8ad5708196f35101ca24cef5c1876b/Engine/KnobImpl.h#L3217-L3256)),
and Natron 2.5.0 didn't either ([`NodeSerialization.cpp`](https://github.com/NatronGitHub/Natron/blob/v2.5.0/Engine/NodeSerialization.cpp#L111)). A
project whose colorspaces stayed at the default thus gets, when it is loaded, the default of the session that loads
it, which already depends on that session's `$OCIO`. A `scene_linear` default would change the renders of those
projects wherever the config's `reference` and `scene_linear` roles name different colorspaces. Of the configs that
Natron 2.6 bundles ([OpenColorIO-Configs](#ref-ocio-configs)), it changes nothing with `blender`, Natron's default, or
`nuke-default`, where both roles are the same colorspace
([`blender`](https://github.com/NatronGitHub/OpenColorIO-Configs/blob/Natron-v2.6/blender/config.ocio#L23-L26), [`nuke-default`](https://github.com/NatronGitHub/OpenColorIO-Configs/blob/Natron-v2.6/nuke-default/config.ocio#L14-L15)),
and it changes the renders with `natron` and `blender-cycles`, where `reference` is `Utility - Linear Color` and
`scene_linear` is `Linear sRGB / REC.709 D65`
([`natron`](https://github.com/NatronGitHub/OpenColorIO-Configs/blob/Natron-v2.6/natron/config.ocio#L10-L11), [`blender-cycles`](https://github.com/NatronGitHub/OpenColorIO-Configs/blob/Natron-v2.6/blender-cycles/config.ocio#L10-L11)).
With a config that has no `reference` role, it only turns today's failures and identities into renders. Projects
saved by an official release must keep their renders (Section 7), and Natron 2.5.0 shipped all six plug-ins as
version 1 ([`released-versions.txt`](../tests/released-versions.txt#L7-L12)). Version 2 of `OCIOColorSpace` and
`OCIOLookTransform` is unreleased, with version 1 kept as obsolete
([`OCIOColorSpace.cpp`](OCIOColorSpace.cpp#L51-L57)), so the fix can go into version 2 while version 1 keeps today's
default. `OCIODisplay` is still at version 1.3 ([`OCIODisplay.cpp`](OCIODisplay.cpp#L54-L56)), so it needs a new
major version 2. Whether to make these changes is the maintainer's decision.

**Features ours lack.** Most would be new parameters or plug-ins at neutral defaults, which leave saved projects as they
render today. The first is the exception:

- keeping the source alpha in the colorspace, CDL, file, look and log nodes, as the reference node's default channels
  do, instead of passing it through OCIO; this changes the NaN and infinite pixels, and finite alphas by about
  $10^{-5}$. A parameter for it with the reference's default, RGB, would change saved projects, which take the new
  default, so it belongs in the unreleased version 2 of those five plug-ins, with version 1 kept as it is;
- an inverse, a saturation, a matte-overlay channel view and a mask in `OCIODisplay`;
- a working space in `OCIOCDLTransform` and `OCIOFileTransform`;
- an option in `OCIOLookTransform` to ignore a look whose file is missing;
- the config's roles at the top of the colorspace menus (a role typed as a name already works on our side);
- an `OCIONamedTransform` plug-in.

**Reference behaviours ours don't copy.** The clamp of the display output to non-negative values, with NaN as 0, is a
property of the reference node, not of OCIO, and theirs don't clamp either; adopting it would change renders and needs
a decision. The reference node skips the unpremultiply where alpha exceeds 1, while ours divide, as SupportExt's shared
unpremultiply does for every plug-in; copying it would also need a decision. The mask extras (inject, fringe, a choice
of the mask channel), the unpremultiply by any channel, the project-wide config and the CCC-id dialog are host
features, which OFX or Natron provide in their own way, or which our menu already covers. The invert checkbox of the
reference nodes, where ours have a Direction menu, is not worth a rename, which would break saved projects
(Section 7). On an unknown colorspace, the reference node renders black and ours fail the render with OCIO's message,
which tells the user what is wrong.

## 10. Borrowings

Nothing in theirs is worth borrowing as code: their render path is a subset of ours, and the one place where it
differs, the start of the render window, is wrong for offset images. What is worth borrowing comes from the behaviours
of the two other sides, starting with the fix of the bug of Section 9.6:

- **The default colorspace:** default to the `scene_linear` role, as theirs and the reference host do, so that
  `OCIODisplay` and `OCIOLookTransform` work at their defaults with OCIO's built-in configs. It changes saved projects
  (Section 9.6), so it goes into the unreleased version 2 of `OCIOColorSpace` and `OCIOLookTransform`, and into a new
  version 2 of `OCIODisplay`, each keeping version 1 as it is. The non-Natron `OCIODisplay` should also take the new
  config's default display when a change of config leaves its display unknown, as it does in Natron.
- **An inverse for `OCIODisplay`:** theirs and the reference host invert a display-view transform, for example to bring
  a display-referred image back to scene-linear. Ours only need to set the direction of the pipeline's display-view
  transform to inverse, which inverts the whole pipeline, Gain, Gamma and Channel View included (Section 3). The Channel
  View swizzle has no inverse, so the parameter needs a rule for it, for example that the inverse requires Channel View
  RGB. A saturation would fit in the pipeline's linear colour correction, where Gain already is.
- **The source alpha:** copy it instead of letting OCIO change it, in every node but `OCIODisplay`, where the reference
  host also processes alpha. It changes saved projects too, so it goes into the unreleased version 2 of those plug-ins, with version 1 kept
  as it is.
- **The other features of Section 9.6:** a working space for `OCIOCDLTransform` and `OCIOFileTransform`, a missing-look
  fallback for `OCIOLookTransform`, roles in the colorspace menus, and an `OCIONamedTransform` plug-in.
- **The reference-space warning of theirs:** `OCIOColorSpace` could warn when a conversion between a scene-referred and
  a display-referred colorspace goes through the config's default view transform, which a user may not expect.

The `_store` parameters of theirs, which keep a missing colorspace, are not needed on our side, where the saved value
is already the name. Their context parameters generated from the config's `environment` section would change our
parameter layout, which the reference host shares, for a small gain over our four free key and value pairs.

## 11. Open question: the CDL style

Our `OCIOCDLTransform` builds an `OCIO::CDLTransform` and sets its slope, offset, power, saturation and direction, but
no style ([`OCIOCDLTransform.cpp`](OCIOCDLTransform.cpp#L204-L214)), so the transform keeps OCIO's default,
`CDL_NO_CLAMP`
([`OpenColorTypes.h`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/include/OpenColorIO/OpenColorTypes.h#L535-L547)).
It gets its processor from the current config, that is `$OCIO` ([`OCIOCDLTransform.cpp`](OCIOCDLTransform.cpp#L426-L434)),
and OCIO 2.6.0's `BuildCDLOp()` ([OCIO 2.6.0](#ref-ocio)) renders a CDL differently by the config's major version
([`CDLOp.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/ops/cdl/CDLOp.cpp#L199-L265)).
With a version-1 config, it applies the version-1 rule: slope and offset, then the power with a clamp at 0, then the
saturation, unclamped. With a version-2 config, it applies the CDL of the Common LUT Format with the transform's
style, here `CDL_NO_CLAMP`. Without `$OCIO`, the current config is OCIO's raw config, a version-2 config
([`Config.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/Config.cpp#L75-L81)).

The same grade can thus render differently depending on the `$OCIO` config, which the node doesn't show. The two
rules differ where $\mathrm{slope}\cdot c + \mathrm{offset}$ is negative and the power isn't 1: the version-1 rule
gives 0 there, and `CDL_NO_CLAMP` passes the value through the power unchanged
([`CDLOpCPU.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/ops/cdl/CDLOpCPU.cpp#L135-L155)). With a power of 1, the version-1
exponent is a no-op, which the optimizer removes, so it doesn't clamp
([`ExponentOp.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/ops/exponent/ExponentOp.cpp#L62-L70)). Natron's default config is
`blender` ([`Settings.cpp`](https://github.com/NatronGitHub/Natron/blob/42cb73f5de8ad5708196f35101ca24cef5c1876b/Engine/Settings.cpp#L74)), which Natron 2.6 bundles from the `Natron-v2.6`
tag of its OpenColorIO-Configs ([`build-natron.sh`](https://github.com/NatronGitHub/Natron/blob/42cb73f5de8ad5708196f35101ca24cef5c1876b/tools/jenkins/build-natron.sh#L56-L60)), and that
config is a version-1 config ([OpenColorIO-Configs](#ref-ocio-configs),
[`config.ocio`](https://github.com/NatronGitHub/OpenColorIO-Configs/blob/Natron-v2.6/blender/config.ocio#L12)). Natron
users therefore get the version-1 rule by default. The plug-in's description also states clamped saturation formulas
([`OCIOCDLTransform.cpp`](OCIOCDLTransform.cpp#L66-L74)), which neither path applies.

Setting a style alone wouldn't make the result independent of the config, because the version-1 path ignores the
style ([`CDLOp.cpp`](https://github.com/AcademySoftwareFoundation/OpenColorIO/blob/v2.6.0/src/OpenColorIO/ops/cdl/CDLOp.cpp#L205-L252)). The open questions are whether
`OCIOCDLTransform` should build its processor in a version-2 config, for example an editable copy of the current
config with `setMajorVersion(2)`, with an explicit style, and offer the ASC v1.2 clamping style, `CDL_ASC`, as a
choice; and how its description should then read. Since this changes the renders of saved projects on version-1
configs, it belongs in the unreleased version 2 of `OCIOCDLTransform`
([`OCIOCDLTransform.cpp`](OCIOCDLTransform.cpp#L78-L84)), with version 1 kept as it is.

## References

- <a id="ref-ocio"></a>OpenColorIO 2.6.0, Academy Software Foundation,
  [github.com/AcademySoftwareFoundation/OpenColorIO, tag `v2.6.0`](https://github.com/AcademySoftwareFoundation/OpenColorIO/tree/v2.6.0):
  `vendor/openfx/`, `src/OpenColorIO/`, `include/OpenColorIO/`, `tests/`, `docs/`, `share/cmake/`. ↩
  [§1](#1-what-each-side-provides), [§2](#2-configuration), [§3](#3-the-transforms), [§4](#4-pixel-handling),
  [§8](#8-same-results), [§9.6](#96-differences), [§11](#11-open-question-the-cdl-style)
- <a id="ref-ofx"></a>OpenFX 1.5.1, Academy Software Foundation,
  [github.com/AcademySoftwareFoundation/openfx, tag `OFX_Release_1.5.1`](https://github.com/AcademySoftwareFoundation/openfx/tree/OFX_Release_1.5.1):
  `include/ofxImageEffect.h`, `Documentation/sources/Reference/ofxPackaging.rst`; and its `main` branch at
  [`c3471dfb`](https://github.com/AcademySoftwareFoundation/openfx/tree/c3471dfbc4a7bf4875076960499330321f9cf09f):
  `ofxPackaging.rst`. ↩ [§1](#1-what-each-side-provides), [§4](#4-pixel-handling)
- <a id="ref-supportext"></a>openfx-supportext at
  [`bfe71675`](https://github.com/NatronGitHub/openfx-supportext/tree/bfe71675ca07a4883adc065a87d47e40aaa93b09), the
  `SupportExt` submodule of openfx-io: `ofxsMaskMix.h`. ↩ [§4](#4-pixel-handling), [§6](#6-ofx-features)
- <a id="ref-natron"></a>Natron, `RB-2.6` at
  [`42cb73f5`](https://github.com/NatronGitHub/Natron/tree/42cb73f5de8ad5708196f35101ca24cef5c1876b):
  `tools/jenkins/build-plugins.sh`, `tools/jenkins/build-natron.sh`, `Engine/Project.cpp`, `Engine/Settings.cpp`,
  `Engine/NodeSerialization.cpp`, `Engine/Knob.cpp`, `Engine/KnobImpl.h`; Natron
  [`v2.5.0`](https://github.com/NatronGitHub/Natron/tree/v2.5.0): `Engine/Project.cpp`, `Engine/NodeSerialization.cpp`;
  and the [Maintainer Guide](https://natron.readthedocs.io/en/rb-2.6/maintainers/guidelines.html). ↩
  [§1](#1-what-each-side-provides), [§2](#2-configuration), [§7](#7-compatibility), [§9.6](#96-differences),
  [§11](#11-open-question-the-cdl-style)
- <a id="ref-ocio-configs"></a>Natron's OpenColorIO-Configs, tag
  [`Natron-v2.6`](https://github.com/NatronGitHub/OpenColorIO-Configs/tree/Natron-v2.6): `blender/config.ocio`,
  `blender-cycles/config.ocio`, `natron/config.ocio`, `nuke-default/config.ocio`. ↩ [§9.6](#96-differences),
  [§11](#11-open-question-the-cdl-style)
- <a id="ref-refhost"></a>The reference host's reference guide, colour nodes,
  starting at [its OCIOColorSpace page](https://learn.foundry.com/nuke/content/reference_guide/color_nodes/ociocolorspace.html),
  and black-box runs of its version 17.1v3, described in §9.1. ↩ [§9](#9-the-reference-host)
- <a id="ref-refhost-ocio"></a>The OCIO that the reference host 17.1v3 ships: its bundled PyOpenColorIO 2.4.2, and its
  two configs, the ACES 2.0 CG config `fn-nuke_cg-config-v3.0.0_aces-v2.0_ocio-v2.4.ocio` (no `reference` or `default`
  role) and `nuke-default` (`reference` and `scene_linear` both `linear`), read as installed. ↩
  [§9](#9-the-reference-host), [§9.6](#96-differences)
