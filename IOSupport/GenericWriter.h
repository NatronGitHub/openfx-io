/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of openfx-io <https://github.com/NatronGitHub/openfx-io>,
 * (C) 2018-2021 The Natron Developers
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
 * OFX GenericWriter plugin.
 * A base class for all OpenFX-based encoders.
 */

#ifndef Io_GenericWriter_h
#define Io_GenericWriter_h

#include "IOMutex.h"
#include "IOUtility.h"
#include "ofxsCopier.h" // for copyPixels
#include "ofxsMacros.h"
#include "ofxsPixelProcessor.h" // for getImageData
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <ofxsImageEffect.h>
#include <ofxsMultiPlane.h>

namespace OFX {
class PixelProcessorFilterBase;

namespace IO {
#ifdef OFX_IO_USING_OCIO
    class GenericOCIO;
#endif

    enum LayerViewsPartsEnum {
        eLayerViewsSinglePart = 0,
        eLayerViewsSplitViews,
        eLayerViewsSplitViewsLayers
    };

#define kGenericWriterViewDefault -2 // Indicates that we want to render what the host request via the render action (the default)
#define kGenericWriterViewAll -1 // the write will write all views when rendering view 0

// The name of the Clip To RoD param, which a writer may describe further in its describeInContext() (#559)
#define kParamClipToRoD "clipToRoD"

    /**
     * @brief A generic writer plugin, derive this to create a new writer for a specific file format.
     * This class propose to handle the common stuff among writers:
     * - common params
     * - a way to inform the host about the colour-space of the data.
     **/
    class GenericWriterPlugin
        : public OFX::MultiPlane::MultiPlaneEffect {
    public:
        GenericWriterPlugin(OfxImageEffectHandle handle,
                            const std::vector<std::string>& extensions,
                            bool supportsRGBA, bool supportsRGB, bool supportsXY, bool supportsAlpha);

        virtual ~GenericWriterPlugin();

        /**
         * @brief Don't override this function, the GenericWriterPlugin class already does the rendering. The "encoding" of the frame
         * must be done by the pure virtual function encode(...) instead.
         * The render function also copies the image from the input clip to the output clip (only if the effect is connected downstream)
         * in order to be able to branch this effect in the middle of an effect tree.
         **/
        virtual void render(const OFX::RenderArguments& args) OVERRIDE FINAL;

        /* override is identity */
        virtual bool isIdentity(const OFX::IsIdentityArguments& args, OFX::Clip*& identityClip, double& identityTime, int& view, std::string& plane) OVERRIDE;

        /** @brief client begin sequence render function */
        virtual void beginSequenceRender(const OFX::BeginSequenceRenderArguments& args) OVERRIDE;

        /** @brief client end sequence render function */
        virtual void endSequenceRender(const OFX::EndSequenceRenderArguments& args) OVERRIDE;

        /**
         * @brief Don't override this. It returns the projects region of definition.
         **/
        virtual bool getRegionOfDefinition(const OFX::RegionOfDefinitionArguments& args, OfxRectD& rod) OVERRIDE FINAL;

        /**
         * @brief Don't override this. It returns the source region of definition.
         **/
        virtual void getRegionsOfInterest(const OFX::RegionsOfInterestArguments& args, OFX::RegionOfInterestSetter& rois) OVERRIDE FINAL;

        /**
         * @brief Don't override this. It returns the frame range to render.
         **/
        virtual bool getTimeDomain(OfxRangeD& range) OVERRIDE FINAL;

        /**
         * @brief You can override this to take actions in response to a param change.
         * Make sure you call the base-class version of this function at the end: i.e:
         *
         * void MyReader::changedParam(const OFX::InstanceChangedArgs &args, const std::string &paramName) {
         *      if (.....) {
         *
         *      } else if(.....) {
         *
         *      } else {
         *          GenericReaderPlugin::changedParam(args,paramName);
         *      }
         * }
         **/
        virtual void changedParam(const OFX::InstanceChangedArgs& args, const std::string& paramName) OVERRIDE;

        /**
         * @brief Overridden to handle premultiplication parameter given the input clip.
         * Make sure you call the base class implementation if you override it.
         **/
        virtual void changedClip(const OFX::InstanceChangedArgs& args, const std::string& clipName) OVERRIDE;

        /**
         * @brief Overridden to set the clips premultiplication according to the user and plug-ins wishes.
         * It also set the output components from the output components parameter
         **/
        virtual void getClipPreferences(OFX::ClipPreferencesSetter& clipPreferences) OVERRIDE;

        /**
         * @brief Overridden to request the views needed to render.
         **/
        virtual void getFrameViewsNeeded(const OFX::FrameViewsNeededArguments& args, OFX::FrameViewsNeededSetter& frameViews) OVERRIDE FINAL;

        /**
         * @brief Overridden to clear any OCIO cache.
         * This function calls clearAnyCache() if you have any cache to clear.
         **/
        virtual void purgeCaches(void) OVERRIDE FINAL;

        /**
         * @brief Restore any state from the parameters set
         * Called from createInstance() and changedParam() (via outputFileChanged()), must restore the
         * state of the Reader, such as Choice param options, data members and non-persistent param values.
         * We don't do this in the ctor of the plug-in since we can't call virtuals yet.
         * Any derived implementation must call GenericWriterPlugin::restoreStateFromParams() first
         **/
        virtual void restoreStateFromParams();

    protected:
        void setOutputComponentsParam(OFX::PixelComponentEnum components);

        /**
         * @brief Override this function to actually encode the image in the file pointed to by filename.
         * If the file is a video-stream then you should encode the frame at the time given in parameters.
         * You must write the decoded image into dstImg. This function should convert the  pixels from srcImg
         * into the color-space and bitdepths of the newly created images's file.
         * You can inform the host of the bitdepth you support in input in the describe() function.
         * You can always skip the color-space conversion, but for all linear hosts it would produce either
         * false colors or sub-par performances in the case the end-user has to prepend a color-space conversion
         * effect her/himself.
         *
         * @param filename The output file to write to
         * @param time The frame number
         * @param viewName The name of the view to render
         * @param pixelData Pointer to the start of the input image
         * @param bounds The bounds of the pixelData buffer
         * @param renderScale The render scale of the image: bounds are pixel coordinates at that scale (the written
         * image is the output RoD at the render scale, Coords::toPixelEnclosing())
         * @param pixelAspectRatio The PAR of the source image
         * @param pixelDataNComps The number of components per pixel in pixelData
         * @param dstNCompsStartIndex The start index where the first component of dstNComps is to be read (in the range of pixelDataNComps)
         * @param dstNComps The desired number of components in the written file
         * @param rowBytes The number of bytes in a row of pixelData: the rows are packed, bottom-up (rowBytes > 0).
         * The following assert should hold true:
         * assert(((bounds.x2 - bounds.x1) * pixelDataNComps * sizeof(float)) == rowBytes);
         *
         * @pre The filename has been validated against the supported file extensions.
         * You don't need to check this yourself.
         * The source image has been correctly color-converted
         **/
        virtual void encode(const std::string& filename,
                            const OfxTime time,
                            const std::string& viewName,
                            const float* pixelData,
                            const OfxRectI& bounds,
                            const OfxPointD& renderScale,
                            const float pixelAspectRatio,
                            const int pixelDataNComps,
                            const int dstNCompsStartIndex,
                            const int dstNComps,
                            const int rowBytes);
        virtual void beginEncode(const std::string& /*filename*/,
                                 const OfxRectI& /*rodPixel*/,
                                 float /*pixelAspectRatio*/,
                                 const OFX::BeginSequenceRenderArguments& /*args*/) { }

        virtual void endEncode(const OFX::EndSequenceRenderArguments& /*args*/) { }

        friend class EncodePlanesLocalData_RAII;
        /// Used to allocate/free userdata passed to beginEncodePlanes,endEncodePlanes and encodePlane
        virtual void* allocateEncodePlanesUserData() { return (void*)0; }

        virtual void destroyEncodePlanesUserData(void* /*data*/) { }

        /**
         * @brief When writing multiple planes, should allocate data that are shared amongst all planes
         * viewsBounds holds the data window of each view of viewsToRender (pixel coordinates): a part of a view covers
         * the window of its view, and with eLayerViewsSinglePart, every view has the union of the windows (#593).
         * The windows are at renderScale, the render scale of the images (as in encode()).
         **/
        virtual void beginEncodeParts(void* user_data,
                                      const std::string& filename,
                                      OfxTime time,
                                      const OfxPointD& renderScale,
                                      float pixelAspectRatio,
                                      LayerViewsPartsEnum partsSplitting,
                                      const std::map<int, std::string>& viewsToRender,
                                      const std::list<std::string>& planes,
                                      const bool packingRequired,
                                      const std::vector<int>& packingMapping,
                                      const std::map<int, OfxRectI>& viewsBounds);
        virtual void endEncodeParts(void* /*user_data*/) { }

        // Writes part planeIndex of the file begun by beginEncodeParts(); pixelData has the same layout as in encode()
        // (packed bottom-up rows, rowBytes > 0), and covers its bounds.
        virtual void encodePart(void* user_data, const std::string& filename, const float* pixelData, int pixelDataNComps, int planeIndex, int rowBytes);

        /**
         * @brief Should return the view index needed to render.
         * Possible return values:
         * -2 or kGenericWriterViewDefault: Indicates that we want to render what the host request via the render action (the default)
         * -1 or kGenericWriterViewAll: Indicates that we want to render all views in a single file. In this case, rendering view 0 requires all views
         *   and writes them, and rendering another view requires that view only and writes nothing (its output is its input,
         *   as in the Default mode).
         * >= 0: Indicates the view index to render. Rendering that view requires it and writes it, and rendering
         *   another view requires that view too and writes nothing (its output is the selected view's input, and its RoD
         *   the selected view's, as in the reference host).
         **/
        virtual int getViewToRender() const { return -2; }

        /**
         * @brief Override to return true if the file holds a single view, e.g. a movie with a single video stream.
         * Only the view of the sequence render is then encoded: the view that beginSequenceRender gives in
         * kFnOfxImageEffectPropView (Nuke multiview extension, default 0). That is 0 in OFX 1.4 hosts, which have
         * no view in beginSequenceRender, in Vegas (0 is its left or only view), and in Natron (its main view).
         * Rendering another view fills the output image, but does not call encode(), so the file doesn't depend on
         * the order in which the host renders the views.
         * This applies only when a render encodes a single view and a single plane with encode() (the default
         * getViewToRender(), kGenericWriterViewDefault, with one plane), not to the encodePart() path.
         **/
        virtual bool encodesSequenceViewOnly() const { return false; }

        /**
         * @brief Whether the host rendered a frame of the current sequence render of a movie (!isImageFile()), since
         * beginSequenceRender.
         **/
        bool sequenceRenderRan() const { return _sequenceRenderRan; }

        /**
         * @brief Whether a render of the current sequence render of a movie (!isImageFile()) failed or was aborted,
         * since beginSequenceRender: its error, if any, is the persistent message.
         **/
        bool sequenceRenderFailed() const { return _sequenceRenderFailed; }

        /**
         * @brief Post warning as the persistent message at the end of a sequence render (endEncode()), unless a
         * render or the beginSequenceRender failed with a persistent error since GenericWriter last cleared it: that
         * error is kept (#527).
         **/
        void setEndOfSequenceWarning(const std::string& warning);

        virtual LayerViewsPartsEnum getPartsSplittingPreference() const { return eLayerViewsSinglePart; }

        /**
         * @brief Overload to return false if the given file extension is a video file extension or
         * true if this is an image file extension.
         * An image file holds one frame and is written by the render action: if that fails or is aborted, render()
         * removes the file if the render created or modified it, so that a partial file is not taken for a written
         * frame.
         **/
        virtual bool isImageFile(const std::string& fileExtension) const = 0;
        virtual void setOutputFrameRate(double /*fps*/) { }

        /**
         * @brief Must return whether your plug-in expects an input stream to be premultiplied or unpremultiplied to encode
         * properly into the file.
         **/
        virtual OFX::PreMultiplicationEnum getExpectedInputPremultiplication() const = 0;

        /**
         * @brief To implement if you added supportsDisplayWindow = true to GenericWriterDescribe().
         * Basically only EXR file format can handle this.
         **/
        virtual bool displayWindowSupportedByFormat(const std::string& /*filename*/) const { return false; }

        /**
         * @brief Override to show or hide the Output Components param (and to hide the Process checkboxes with it)
         * from the clips or the plane selection. getClipPreferences() calls it after
         * MultiPlaneEffect::getClipPreferences(), which rebuilds the plane menus, and before it reads whether
         * Output Components is shown, so that the clip preferences and the Process checkboxes of the same call follow
         * it. (Showing or hiding a param is not a value change: the host does not call getClipPreferences() again
         * for it, #536.)
         **/
        virtual void refreshOutputComponentsVisibility() { }

        OFX::Clip* _inputClip; //< Mantated input clip
        OFX::Clip* _outputClip; //< Mandated output clip
        OFX::StringParam* _fileParam; //< The output file
        OFX::StringParam* _proxyFileParam; //< The output file at a render scale other than 1 (Natron#2413)
        OFX::DoubleParam* _proxyScaleParam; //< The only render scale other than 1, at which _proxyFileParam is written
        OFX::BooleanParam* _overwrite; //< Do we overwrite existing files?
        OFX::ChoiceParam* _frameRange; //<The frame range type
        OFX::IntParam* _firstFrame; //< the first frame if the frame range type is "Manual"
        OFX::IntParam* _lastFrame; //< the last frame if the frame range type is "Manual"
        OFX::ChoiceParam* _outputFormatType; //< the type of output format
        OFX::ChoiceParam* _outputFormat; //< the output format to render
        OFX::Int2DParam* _outputFormatSize;
        OFX::DoubleParam* _outputFormatPar;
        OFX::ChoiceParam* _premult;
        OFX::BooleanParam* _clipToRoD;

        OFX::StringParam* _sublabel;
        OFX::BooleanParam* _processChannels[4];
        OFX::ChoiceParam* _outputComponents;
        OFX::BooleanParam* _guessedParams; //!< was guessParamsFromFilename already successfully called once on this instance
        OFX::BooleanParam* _inputPremultSet; //!< was _premult set by the user? (then changedClip() keeps it, #457)

#ifdef OFX_IO_USING_OCIO
        OFX::BooleanParam* _outputSpaceSet;
        std::unique_ptr<GenericOCIO> _ocio;
#endif

        const std::vector<std::string>& _extensions;
        bool _supportsRGBA;
        bool _supportsRGB;
        bool _supportsXY;
        bool _supportsAlpha;

        std::vector<OFX::PixelComponentEnum> _outputComponentsTable;

    private:
        // the view of the current sequence render (kFnOfxImageEffectPropView in the beginSequenceRender that
        // started it), see encodesSequenceViewOnly(); atomic, since the host may render on other threads than
        // beginSequenceRender's
        std::atomic<int> _sequenceView { 0 };
        // see sequenceRenderRan() and sequenceRenderFailed(); atomic, for the same reason
        std::atomic<bool> _sequenceRenderRan { false };
        std::atomic<bool> _sequenceRenderFailed { false };
        // whether a sequence render of a movie is active (between beginSequenceRender and endSequenceRender): an
        // overlapping one fails (#470)
        std::atomic<bool> _sequenceRenderActive { false };
        // The arguments of a beginSequenceRender that endSequenceRender gets too, which tell the end of the active movie
        // render from the end of a rejected begin (#507). Not the view: kFnOfxImageEffectPropView is a Nuke extension,
        // 0 when a host does not set it.
        struct SequenceArgs {
            double renderScaleX;
            double renderScaleY;
            bool isInteractive;           // kOfxPropIsInteractive
            bool interactiveRenderStatus; // kOfxImageEffectPropInteractiveRenderStatus
            OfxRangeD frameRange; // (0 to 0 in an end without it)
            double frameStep;     // 0 in an end without the frame range and step (OFX::EndSequenceRenderArguments)
            // Whether this end may be the end of the begin b: the same render scale and interactive flags, and the
            // same frame range and step, unless the host left them out of the end (frameStep 0, not a valid step:
            // the Support library reads them since NatronGitHub/openfx#443, and a host may omit them). (The values
            // are copied from the host's properties, never computed: == is exact.)
            bool mayEnd(const SequenceArgs& b) const
            {
                return (renderScaleX == b.renderScaleX) && (renderScaleY == b.renderScaleY) && (isInteractive == b.isInteractive) &&
                       (interactiveRenderStatus == b.interactiveRenderStatus) &&
                       ((frameStep == 0.) ||
                        ((frameRange.min == b.frameRange.min) && (frameRange.max == b.frameRange.max) && (frameStep == b.frameStep)));
            }
        };
        // #507: the begins that failed without claiming a movie render (rejected). The spec does not say whether a
        // host ends them (the \post of kOfxImageEffectActionBeginSequenceRender describes a successful begin), and
        // Natron 2.6 does not (it calls endSequenceRender only after a begin that succeeded); a host that does must
        // not end the active render with that end. An end that may be the end of the active render (mayEnd()) ends
        // it, even if a rejected begin had the same arguments, so that the active movie always gets its trailer
        // (maintainer decision, 2026-12-02): a host that ends a rejected begin with the active render's arguments
        // then ends the active render early. Any other end that may be the end of a rejected begin removes it and
        // does nothing; an end that may be neither's is the active render's end (e.g. a host that ends at another
        // render scale). _rejected holds the arguments of the rejected begins, at most kMaxRejected (the oldest
        // dropped, for a host that never ends them), not reset when a begin claims: a stale entry may take a later
        // end whose arguments differ from its begin's (as Natron 2.5.0's: its render to disk begins with
        // kOfxImageEffectPropInteractiveRenderStatus 1 and ends with 0 in NatronRenderer, an end that is not mayEnd()
        // of its begin, and that ends the active render as an end that may be neither's).
        // _sequenceArgsMutex guards _activeArgs and _rejected; it is never held across a call to the host or to
        // beginEncode()/endEncode(), and no other lock is taken while it is held.
        static constexpr std::size_t kMaxRejected = 16;
        IOMutex _sequenceArgsMutex;
        // after a failed beginSequenceRender: _errorPending, _rejected (#507)
        void noteFailedBegin(bool claimed, const SequenceArgs& sequenceArgs, OfxStatus status);
        SequenceArgs _activeArgs {};
        std::vector<SequenceArgs> _rejected;
        // #458: the movie of the active sequence render and its stamp before beginEncode(), guarded by
        // _sequenceArgsMutex: its endSequenceRender removes the write permission of all from the movie after
        // endEncode(), which may create it, or rename a temporary file to it (see removeWritePermissionOfAll() in
        // GenericWriter.cpp)
        std::string _movieFile;
        FileStamp _movieStamp {};
        // whether a render or the beginSequenceRender failed with a persistent error since GenericWriter last
        // cleared the persistent message (renderFile(), changedParam(), changedClip()): setEndOfSequenceWarning()
        // then keeps that error (#527). A failure with kOfxStatFailed (persistentErrorAndThrow()) or
        // kOfxStatErrMemory (WritePNG posts an error with it) sets it; a bare one, with no message, sets it too, and
        // the warning is then dropped. It tracks GenericWriter's clears only: a subclass that clears or replaces the
        // persistent message itself (e.g. WriteFFmpeg) must not rely on it. Two image frames that render
        // concurrently may leave it false while the error of the one that failed is shown: a window of two
        // statements, and the next frame that succeeds clears that error anyway, as the persistent message always
        // did.
        std::atomic<bool> _errorPending { false };

        // Fails the render action if the writer does not render at renderScale: a scale other than 1 in another
        // context than the Writer context, or a non-uniform scale (GenericWriter.cpp)
        void checkRenderScale(const OfxPointD& renderScale);

        // The file that a render at renderScale writes at time, if File is filename (its value at time): filename at a
        // render scale of 1, else the value of Proxy File (Natron#2413), if renderScale is Proxy Scale; Proxy File
        // must not be empty, must have the extension of File, and must not be File. Returns an empty string, or the error message if there is no such
        // file (*file is then not set).
        std::string outputFile(const std::string& filename, double time, const OfxPointD& renderScale, std::string* file) const;
        // outputFile(), or fails with its error message (a persistent message)
        std::string outputFileOrFail(const std::string& filename, double time, const OfxPointD& renderScale);

        // Whether "Overwrite" is unchecked and filename exists
        bool existsWithoutOverwrite(const std::string& filename) const;
        // Whether the render leaves filename as it is: an image file that exists, with "Overwrite" unchecked (a movie
        // never: beginSequenceRender fails instead, #470)
        bool keepsExistingFile(const std::string& filename) const;

        class InputImagesHolder {
            std::list<const OFX::Image*> _imgs;
            std::list<OFX::ImageMemory*> _mems;

        public:
            InputImagesHolder();
            void addImage(const OFX::Image* img);
            void addMemory(OFX::ImageMemory* mem);
            ~InputImagesHolder();
        };

        // A buffer of float pixels covering rect, with rowBytes per row (packedRowBytes()), owned by holder; fails the
        // action with kOfxStatErrMemory if it can't be allocated. Not initialized.
        float* allocatePacked(InputImagesHolder* holder, const OfxRectI& rect, int rowBytes);

        /*
         * @brief Fetch the given plane for the given view at the given time and convert into suited color-space
         * using OCIO if needed.
         *
         * If view == renderRequestedView the output image will be fetched on the output clip
         * and written to as well.
         *
         * Post-condition:
         * - srcImgsHolder had the srcImg appended to it so it gets correctly released when it is
         * destroyed.
         * - tmpMemPtr is never NULL and points to either srcImg buffer or a temporary buffer
         * - If a conversion or a packing occurred, tmpMemPtr points to a temporary buffer owned by srcImgsHolder,
         * so it gets correctly released upon destruction.
         *
         * This function MAY throw exceptions aborting the action, that is why we use the InputImagesHolder RAII style class
         * that will properly release resources.
         */
        void fetchPlaneConvertAndCopy(const std::string& plane,
                                      bool failIfNoSrcImg,
                                      int view,
                                      int renderRequestedView,
                                      double time,
                                      const OfxRectI& renderWindow,
                                      const OfxPointD& renderScale,
                                      OFX::FieldEnum fieldToRender,
                                      OFX::PreMultiplicationEnum pluginExpectedPremult,
                                      OFX::PreMultiplicationEnum userPremult,
                                      const bool isOCIOIdentity,
                                      const bool doAnyPacking,
                                      const bool packingContiguous,
                                      const std::vector<int>& packingMapping,
                                      const bool alphaOK,
                                      InputImagesHolder* srcImgsHolder,
                                      OfxRectI* bounds,
                                      const OFX::Image** inputImage,
                                      float** tmpMemPtr,
                                      int* rowBytes,
                                      OFX::PixelComponentEnum* mappedComponents,
                                      int* mappedComponentsCount);

        /**
         * @brief Copies the input image srcImg of plane (nullptr: none) to the output image of view in renderWindow
         * (the writer passes its input through), black where srcImg has no pixel or channel. Does nothing if the
         * output clip is not connected. Returns false if the render was aborted before the output image could be
         * fetched (nothing was written); fails the render if it could not be fetched otherwise, or if srcImg is not
         * 32-bit float.
         **/
        bool copyInputToOutput(const OFX::Image* srcImg,
                               const std::string& plane,
                               int view,
                               double time,
                               const OfxRectI& renderWindow,
                               const OfxPointD& renderScale);

        /**
         * @brief The input view whose image the render of renderView outputs without writing a file (the writer passes
         * it through), or nothing if that render writes the file: with Views "All", renderView itself for a view other
         * than 0 (#742); with one view selected, that view for any other view (#757).
         **/
        std::optional<int> passThroughView(int renderView) const;

        /**
         * @brief Checks if the extension is supported.
         **/
        bool checkExtension(const std::string& filename);

        /**
         * @brief Override if you want to do something when the output image/video file changed.
         * You shouldn't do any strong processing as this is called on the main thread and
         * the getRegionOfDefinition() and  decode() should open the file in a separate thread.
         **/
        virtual void onOutputFileChanged(const std::string& newFile, bool setColorSpace) = 0;

        /**
         * @brief Override to clear any cache you may have.
         **/
        virtual void clearAnyCache() { }

        void getOutputRoD(OfxTime time, int view, OfxRectD* rod, double* par);

        // Shows Clip To RoD in a file format that holds a display window, with any format type
        void refreshClipToRoDVisibility(const std::string& filename);

        /**
         * @brief Does the given filename support alpha channel.
         **/
        virtual bool supportsAlpha(const std::string& filename) const = 0;

    protected:
        // the output format, at time and view (the input's RoD, for the input format, if the host has no
        // kOfxImageClipPropFormat)
        void getSelectedOutputFormat(OfxTime time, int view, OfxRectI* format, double* par);

        // the bounds of the host's time line, or without the (optional) TimeLine suite, the frame range of the input;
        // false (no bounds) without the TimeLine suite and an input
        bool getTimeLineBounds(double* first, double* last);

        void refreshRGBAParamsFromOutputComponents();

        // the components of the Output Components option index, or its default, the last option, for an index that is
        // not one of its options (a project or a script can set any int)
        OFX::PixelComponentEnum outputComponentsOption(int index) const;

        /**
         * @brief Fails the render or beginSequenceRender with an error (checkChoiceValue()) if a Choice param that
         * selects what is written has a value that is not one of its options, as a project or a script can set: no
         * other option is written in its place. The other actions use a default option (ofxsChoiceToEnum()).
         * Each param is read as its use reads it: the render's time is time; beginSequenceRender passes none, and
         * checks the params that are read with getValue() (those of beginEncode(), e.g. WriteFFmpeg's), not at a time
         * (its frame range may be any double, #184). A writer that overrides it checks its own Choice params, then
         * calls this one.
         **/
        virtual void checkChoiceParams(std::optional<double> time);

    private:
        void copyPixelData(const OfxRectI& renderWindow,
                           const OfxPointD& renderScale,
                           const OFX::Image* srcImg,
                           OFX::Image* dstImg)
        {
            const void* srcPixelData;
            OfxRectI srcBounds;

            OFX::PixelComponentEnum srcPixelComponents;
            OFX::BitDepthEnum srcBitDepth;
            int srcRowBytes;
            getImageData(srcImg, &srcPixelData, &srcBounds, &srcPixelComponents, &srcBitDepth, &srcRowBytes);
            int srcPixelComponentCount = srcImg->getPixelComponentCount();
            void* dstPixelData;
            OfxRectI dstBounds;
            OFX::PixelComponentEnum dstPixelComponents;
            OFX::BitDepthEnum dstBitDepth;
            int dstRowBytes;
            getImageData(dstImg, &dstPixelData, &dstBounds, &dstPixelComponents, &dstBitDepth, &dstRowBytes);
            int dstPixelComponentCount = dstImg->getPixelComponentCount();
            copyPixels(*this,
                       renderWindow, renderScale,
                       srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                       dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
        }

        void copyPixelData(const OfxRectI& renderWindow,
                           const OfxPointD& renderScale,
                           const void* srcPixelData,
                           const OfxRectI& srcBounds,
                           OFX::PixelComponentEnum srcPixelComponents,
                           int srcPixelComponentCount,
                           OFX::BitDepthEnum srcBitDepth,
                           int srcRowBytes,
                           OFX::Image* dstImg)
        {
            void* dstPixelData;
            OfxRectI dstBounds;

            OFX::PixelComponentEnum dstPixelComponents;
            OFX::BitDepthEnum dstBitDepth;
            int dstRowBytes;
            getImageData(dstImg, &dstPixelData, &dstBounds, &dstPixelComponents, &dstBitDepth, &dstRowBytes);
            int dstPixelComponentCount = dstImg->getPixelComponentCount();
            copyPixels(*this,
                       renderWindow, renderScale,
                       srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                       dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
        }

        void copyPixelData(const OfxRectI& renderWindow,
                           const OfxPointD& renderScale,
                           const OFX::Image* srcImg,
                           void* dstPixelData,
                           const OfxRectI& dstBounds,
                           OFX::PixelComponentEnum dstPixelComponents,
                           int dstPixelComponentCount,
                           OFX::BitDepthEnum dstBitDepth,
                           int dstRowBytes)
        {
            const void* srcPixelData;
            OfxRectI srcBounds;

            OFX::PixelComponentEnum srcPixelComponents;
            OFX::BitDepthEnum srcBitDepth;
            int srcRowBytes;
            getImageData(srcImg, &srcPixelData, &srcBounds, &srcPixelComponents, &srcBitDepth, &srcRowBytes);
            int srcPixelComponentCount = srcImg->getPixelComponentCount();
            copyPixels(*this,
                       renderWindow, renderScale,
                       srcPixelData, srcBounds, srcPixelComponents, srcPixelComponentCount, srcBitDepth, srcRowBytes,
                       dstPixelData, dstBounds, dstPixelComponents, dstPixelComponentCount, dstBitDepth, dstRowBytes);
        }

        void packPixelBuffer(const OfxRectI& renderWindow,
                             const OfxPointD& renderScale,
                             const void* srcPixelData,
                             const OfxRectI& bounds,
                             OFX::BitDepthEnum bitDepth,
                             int srcRowBytes,
                             OFX::PixelComponentEnum srcPixelComponents,
                             const std::vector<int>& channelsMapping, // maps dst channels to input channels
                             int dstRowBytes,
                             void* dstPixelData);

        void interleavePixelBuffers(const OfxRectI& renderWindow,
                                    const OfxPointD& renderScale,
                                    const void* srcPixelData,
                                    const OfxRectI& bounds,
                                    const OFX::PixelComponentEnum srcPixelComponents,
                                    const int srcPixelComponentCount,
                                    const int srcNCompsStartIndex,
                                    const int desiredSrcNComps,
                                    const OFX::BitDepthEnum bitDepth,
                                    const int srcRowBytes,
                                    const OfxRectI& dstBounds,
                                    const OFX::PixelComponentEnum dstPixelComponents,
                                    const int dstPixelComponentStartIndex,
                                    const int dstPixelComponentCount,
                                    const int dstRowBytes,
                                    void* dstPixelData);

        void unPremultPixelData(const OfxRectI& renderWindow,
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
                                OFX::BitDepthEnum dstBitDepth,
                                int dstRowBytes);

        void premultPixelData(const OfxRectI& renderWindow,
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
                              OFX::BitDepthEnum dstBitDepth,
                              int dstRowBytes);

        void getPackingOptions(bool* allCheckboxHidden, std::vector<int>* packingMapping) const;

        /// The render action of the file filename (the file param at args.time), without the removal of a partial
        /// image file by render() if it fails.
        void renderFile(const OFX::RenderArguments& args, const std::string& filename);

        void outputFileChanged(OFX::InstanceChangeReason reason, bool restoreExistingWriter, bool throwErrors);
    };

    class EncodePlanesLocalData_RAII {
        GenericWriterPlugin* _w;
        void* data;

    public:
        EncodePlanesLocalData_RAII(GenericWriterPlugin* w)
            : _w(w)
            , data(NULL)
        {
            data = w->allocateEncodePlanesUserData();
        }

        ~EncodePlanesLocalData_RAII()
        {
            _w->destroyEncodePlanesUserData(data);
        }

        void* getData() const { return data; }
    };

    void GenericWriterDescribe(OFX::ImageEffectDescriptor& desc,
                               OFX::RenderSafetyEnum safety,
                               const std::vector<std::string>& extensions,
                               int evaluation,
                               bool isMultiPlanar,
                               bool isMultiView);

    // newInputSpace and newOutputSpace: the colorspaces of a new instance, as in GenericReaderDescribeInContextEnd()
    OFX::PageParamDescriptor* GenericWriterDescribeInContextBegin(OFX::ImageEffectDescriptor& desc,
                                                                  OFX::ContextEnum context,
                                                                  bool supportsRGBA,
                                                                  bool supportsRGB,
                                                                  bool supportsXY,
                                                                  bool supportsAlpha,
                                                                  const char* newInputSpace,
                                                                  const char* newOutputSpace,
                                                                  bool supportsDisplayWindow);

    void GenericWriterDescribeInContextEnd(OFX::ImageEffectDescriptor& desc,
                                           OFX::ContextEnum context,
                                           OFX::PageParamDescriptor* defaultPage);

// the load() member has to be provided, and it should fill the _extensions list of valid file extensions
#define mDeclareWriterPluginFactory(CLASS, UNLOADFUNCDEF, ISVIDEOSTREAM)                                 \
    class CLASS                                                                                          \
        : public OFX::PluginFactoryHelper<CLASS> {                                                       \
    public:                                                                                              \
        CLASS(const std::string& id, unsigned int verMaj, unsigned int verMin)                           \
            : OFX::PluginFactoryHelper<CLASS>(id, verMaj, verMin)                                        \
        {                                                                                                \
        }                                                                                                \
        virtual void load();                                                                             \
        virtual void unload() UNLOADFUNCDEF;                                                             \
        virtual OFX::ImageEffect* createInstance(OfxImageEffectHandle handle, OFX::ContextEnum context); \
        bool isVideoStreamPlugin() const { return ISVIDEOSTREAM; }                                       \
        virtual void describe(OFX::ImageEffectDescriptor& desc);                                         \
        virtual void describeInContext(OFX::ImageEffectDescriptor& desc, OFX::ContextEnum context);      \
                                                                                                         \
    private:                                                                                             \
        std::vector<std::string> _extensions;                                                            \
    };
} // namespace IO
} // namespace OFX

#endif // ifndef Io_GenericWriter_h
