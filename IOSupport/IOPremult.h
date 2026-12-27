/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of openfx-io <https://github.com/NatronGitHub/openfx-io>,
 * (C) 2018-2026 The Natron Developers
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

/*
 * IOPremult: the premultiplication and unpremultiplication of GenericReader and GenericWriter around their colour
 * conversion, and the rule that both follow (written once, here).
 */

#ifndef IO_IOPremult_h
#define IO_IOPremult_h

#include <cassert>

#include "ofxsImageEffect.h"
#include "ofxsCopier.h" // PixelCopierPremult, PixelCopierUnPremult

#include "IOUtility.h" // checkPremultImages()

// The rule of premultIOPixelData(), for the hints of the premultiplication params (File Premult, Input Premult)
#define kIOPremultRuleHint                                                                                           \
    "The color is divided and multiplied only where the alpha is between 0 and 1: where the alpha is 1 or more, "   \
    "infinite or NaN, the color is left as it is, and where it is 0 or less, the premultiplied color is black. The " \
    "alpha is not changed.\n"

NAMESPACE_OFX_ENTER
NAMESPACE_OFX_IO_ENTER

// The direction of premultIOPixelData()
enum class PremultDirectionEnum
{
    ePremultiply, // multiply the color by the alpha
    eUnpremultiply, // divide the color by the alpha
};

/**
 * @brief Premultiplies or unpremultiplies (direction) the float RGBA image src into dst over renderWindow, for
 * effect (a reader or a writer); fails the render unless the images are float RGBA, the same for both, and
 * rgbaSupported (checkPremultImages()).
 *
 * The Reference rule (ofxsMaskMix.h, PremultRuleEnum), as the reference host's Read and Write do around their colour
 * conversion (black box, SupportExt#414): the colour is divided by every alpha 0 < a < 1 (no FLT_EPSILON threshold),
 * left as it is where a >= 1, +inf or NaN, and black after the premult where a <= 0; the alpha is kept bit for bit.
 * The premult multiplies by the alpha of its source: after an unpremult and the colour conversion, which leaves alpha
 * as it is, the alpha that the unpremult divided by, so that the colour comes back within rounding. The reference
 * host converts no straight file to premultiplied or back: for the premult alone (a straight file or input) and the
 * unpremult alone (a straight format), the rule is the inverse of the measured unpremult, so that a straight image
 * round-trips at every a > 0, and the premult is openfx-misc's Premult with Clamp Alpha, its default (no multiply at
 * a >= 1).
 **/
inline void
premultIOPixelData(OFX::ImageEffect& effect,
                   PremultDirectionEnum direction,
                   bool rgbaSupported,
                   const OfxRectI& renderWindow,
                   const OfxPointD& renderScale,
                   const void* srcPixelData,
                   const OfxRectI& srcBounds,
                   OFX::PixelComponentEnum srcPixelComponents,
                   int srcPixelComponentCount,
                   OFX::BitDepthEnum srcPixelDepth,
                   int srcRowBytes,
                   void* dstPixelData,
                   const OfxRectI& dstBounds,
                   OFX::PixelComponentEnum dstPixelComponents,
                   int dstPixelComponentCount,
                   OFX::BitDepthEnum dstPixelDepth,
                   int dstRowBytes)
{
    assert(srcPixelData && dstPixelData);
    const bool premult = (direction == PremultDirectionEnum::ePremultiply);
    checkPremultImages(effect, premult ? "Premultiplying" : "Unpremultiplying", rgbaSupported, srcPixelComponents, srcPixelDepth, dstPixelComponents, dstPixelDepth);

    const auto process = [&](OFX::PixelProcessorFilterBase& processor) {
        processor.setDstImg(dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstPixelDepth, dstRowBytes);
        processor.setSrcImg(srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcPixelDepth, srcRowBytes, 0);
        processor.setRenderWindow(renderWindow, renderScale);
        processor.setPremultMaskMix(true, /*premultChannel=*/3, 1., /*premultInvert=*/false, OFX::PremultRuleEnum::ePremultRuleReference);
        processor.process();
    };
    if (premult) {
        OFX::PixelCopierPremult<float, 4, 1, float, 4, 1> premultiplier(effect);
        process(premultiplier);
    } else {
        OFX::PixelCopierUnPremult<float, 4, 1, float, 4, 1> unpremultiplier(effect);
        process(unpremultiplier);
    }
}

NAMESPACE_OFX_IO_EXIT
NAMESPACE_OFX_EXIT

#endif // IO_IOPremult_h
