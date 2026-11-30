/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of openfx-io <https://github.com/NatronGitHub/openfx-io>,
 * (C) 2018-2023 The Natron Developers
 * (C) 2013-2018 INRIA
 *
 * openfx-io is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * openfx-io is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with openfx-io.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

#ifndef IO_OCIOPluginBase_h
#define IO_OCIOPluginBase_h

#include <optional>
#include <stdexcept>
#include <string>

#include "IOUtility.h"
#include "ofxsImageEffect.h"

NAMESPACE_OFX_ENTER
NAMESPACE_OFX_IO_ENTER

class OCIOPluginBase : public ImageEffect {
public:
    // Defines enableGPU param in |desc| and adds it as a child of |page|.
    static void defineEnableGPUParam(ImageEffectDescriptor& desc, PageParamDescriptor* page);

    // Defines the secret premultSet param (was the premult checkbox set by the user?, see changedSrcClip()) in |desc|
    // and adds it as a child of |page|.
    static void definePremultSetParam(ImageEffectDescriptor& desc, PageParamDescriptor* page);

protected:
    OCIOPluginBase(OfxImageEffectHandle handle);
    virtual ~OCIOPluginBase() override;

    bool getPremultValueAtTime(double time) { return _premult->getValueAtTime(time); }
    void getPremultAndPremultChannelAtTime(double time, bool& premult, int& premultChannel);

    // Returns true if |paramName| is the name of a parameter that influences the
    // value of the SupportsOpenGLRender & SupportsTiles properties.
    bool paramEffectsOpenGLAndTileSupport(const std::string& paramName);

    // Sets SupportsOpenGLRender & SupportsTiles properties based on the
    // values of premult and enableGPU parameters.
    void setSupportsOpenGLAndTileInfo();
    void setSupportsOpenGLAndTileInfoAtTime(double time);

    // Sets the premult checkbox from the premultiplication of the input, unless the user set it (#457).
    void changedSrcClip(Clip* srcClip);

    // To call from changedParam(): records that the user set the premult checkbox.
    void changedPremultParam(const InstanceChangedArgs& args, const std::string& paramName);

    // The checks of the images of the plug-ins (#494). Each fails the render with persistentErrorAndThrow():
    // kOfxStatFailed and a message, "something wrong, but no error code appropriate, plugin to post message", the code
    // that the OFX spec lists for render (ofxImageEffect.h, kOfxImageEffectActionRender; the plug-ins returned
    // kOfxStatErrFormat or kOfxStatErrValue, and no message).
    // - checkRenderImages(): render() and renderGPU(): checkCopyImage(), checkSameImages() and checkRenderWindow().
    // - checkCopyImage(): a float RGBA, RGB or Alpha image (copyPixelData()).
    // - checkSameImages(): the source and output images have the same depth and components (setupAndCopy()).
    // - checkRenderWindow(): the render window is in the image (bounds).
    // - checkProcessorComponents(): an RGBA or RGB image, the images that OCIOProcessor takes (apply()).
    void checkRenderImages(BitDepthEnum srcBitDepth,
                           PixelComponentEnum srcComponents,
                           BitDepthEnum dstBitDepth,
                           PixelComponentEnum dstComponents,
                           const OfxRectI& renderWindow,
                           const OfxRectI& dstBounds);
    void checkCopyImage(BitDepthEnum dstBitDepth, PixelComponentEnum dstComponents);
    void checkSameImages(BitDepthEnum srcBitDepth,
                         PixelComponentEnum srcComponents,
                         BitDepthEnum dstBitDepth,
                         PixelComponentEnum dstComponents);
    void checkRenderWindow(const OfxRectI& renderWindow, const OfxRectI& bounds);
    void checkProcessorComponents(PixelComponentEnum components);

    // The processor that makeProcessor() returns, or, if it throws a std::runtime_error (an OCIO::Exception is one;
    // not OFX::Exception::Suite), persistentErrorAndThrow() with its message.
    template <typename F>
    auto processorOrFail(F&& makeProcessor) -> decltype(makeProcessor())
    {
        try {
            return makeProcessor();
        } catch (const std::runtime_error& e) {
            persistentErrorAndThrow(*this, e.what());
        }
    }

private:
    void setSupportsOpenGLAndTileInfo_internal(bool premult, bool enableGPU);

    BooleanParam* _premult;
    BooleanParam* _premultSet;
    ChoiceParam* _premultChannel;

#if defined(OFX_SUPPORTS_OPENGLRENDER)
    BooleanParam* _enableGPU;
#endif
};

NAMESPACE_OFX_IO_EXIT
NAMESPACE_OFX_EXIT

#endif // IO_OCIOPluginBase_h
