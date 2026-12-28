#pragma once

#include "core/frame_timeline.h"

#include "pxr/imaging/hd/renderBuffer.h"
#include "pxr/base/gf/vec4f.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <mutex>
#include <memory>
#include <vector>

namespace prism::hydra {
struct PublishedFrame;
struct CardPublication;
class CardPresentation;
class RenderDrive;
class StockOutput;
}
namespace prism::device { class CardPicture; struct CardPixels; }

PXR_NAMESPACE_OPEN_SCOPE
class HdRenderThread;
class PrismRprimIds;

class PrismRenderBuffer final : public HdRenderBuffer
{
public:
    // drive: the delegate's (render_drive.h), held while the buffer stops the
    // render thread and reallocates, and told of every change of what Map
    // returns; may be null.
    // stock: gives a host's own Hydra tasks this buffer's previews as textures
    // (stock_output.h); may be null.
    PrismRenderBuffer(SdfPath const &id, HdRenderThread *renderThread,
                      std::shared_ptr<prism::hydra::RenderDrive> drive = nullptr,
                      std::shared_ptr<prism::hydra::StockOutput> stock = nullptr);
    ~PrismRenderBuffer() override;

    bool Allocate(GfVec3i const &dimensions, HdFormat format,
                  bool multiSampled) override;
    unsigned int GetWidth() const override { return _width; }
    unsigned int GetHeight() const override { return _height; }
    unsigned int GetDepth() const override { return 1; }
    HdFormat GetFormat() const override { return _format; }
    bool IsMultiSampled() const override { return _multiSampled; }
    // Map pins the published pixels until the last Unmap. For the colour it
    // hands out what the viewport shows of that publication: the denoised
    // colour, else the published pixels with the finished tiles of the pass
    // in flight (a copy, made once per tile publication).
    void *Map() override;
    // Pins the published pixels as Map does, for readers of Capture and
    // CapturePresentationState (PrismRT's own tasks), without building the
    // pixels Map hands out. Released by Unmap.
    void Pin();
    void Unmap() override;
    bool IsMapped() const override { return _mappers.load() != 0; }
    void Resolve() override;
    // A texture (HgiTextureHandle) while the publication is a preview that lies on the graphics
    // card (prism:hydra:gpuPresentation), for a host that asks as HdxAovInputTask does: Resolve of
    // the colour and the depth, then GetResource of the colour and of the depth, on the thread and
    // in the context that draw. The depth's belongs to the same picture. Empty otherwise: the host
    // maps the pixels. The handle holds until the next call.
    VtValue GetResource(bool multiSampled) const override;
    bool IsConverged() const override { return _converged.load(); }

    void Clear(VtValue const &value);
    // Start a new accumulation without exposing a partially written frame.
    // The previous published pixels remain visible until Publish() is called.
    // Once a frame exists, callers must overwrite every working pixel before
    // publishing; avoiding a redundant full-resolution clear keeps camera
    // interaction responsive.
    // clearWorking also stages the clear for outputs that will not be traced.
    void BeginFrame(VtValue const &clearValue, bool clearWorking = false);
    // True until the buffer has shown a frame or received its initial clear
    // since it was last allocated.
    bool NeedsInitialClear() const;
    // Fills a not-yet-shown buffer with its AOV clear value so the host never
    // presents the zero-filled allocation. The caller must have stopped the
    // render worker. Does nothing once a frame exists, and only acts once per
    // allocation, so it never touches a displayed image or a running render.
    bool ApplyInitialClear(VtValue const &clearValue);
    // Publishes `value` in every pixel, with no frame, and drops the
    // accumulation and every presentation copy (refinement tiles, the
    // denoised display): a render that made no image of this buffer must not
    // leave an earlier render's pixels in it. Render thread only, or with the
    // render worker stopped.
    void PublishCleared(VtValue const &value);
    using Frame = std::shared_ptr<const prism::hydra::PublishedFrame>;
    struct ReadView {
        std::shared_ptr<const std::vector<uint8_t>> pixels;
        Frame frame;
        unsigned int width=0,height=0;
        HdFormat format=HdFormatInvalid;
    };
    // Tile rows use render-buffer coordinates (bottom-up). Once published,
    // both tiles and the complete pointer table are immutable.
    struct PresentationTile {
        unsigned int x=0,y=0,width=0,height=0;
        std::vector<float> rgba;
    };
    struct PresentationSnapshot {
        ReadView base;
        uint64_t pass=0, revision=0;
        std::vector<std::shared_ptr<const PresentationTile>> tiles;
    };
    struct PresentationState {
        ReadView raw;
        std::shared_ptr<const PresentationSnapshot> snapshot;
        std::shared_ptr<const std::vector<uint8_t>> legacyPixels;
        // What this presents, while the frame timeline is recorded.
        prism::frame_timeline::Labels labels;
        GfVec4f background{0.0f};
        bool hasBackground=false;
    };
    // Pixels and their picking/camera metadata are one immutable publication.
    // The view stays valid through later publication and buffer allocation.
    ReadView Capture() const;
    ReadView CapturePublished() const;
    void SetPresentationSnapshot(std::shared_ptr<const PresentationSnapshot> snapshot);
    PresentationState CapturePresentationState() const;
    void SetPresentationPixels(std::shared_ptr<const std::vector<uint8_t>> pixels,
                               Frame frame);
    void ClearPresentationPixels();
    // The denoised colour (prism:denoise:enabled, docs/denoising.md): presented
    // instead of the published pixels and their refinement tiles while the
    // buffer publishes `frame` (later passes of the same accumulation
    // included). Map returns it too, as Hydra's colour AOV is the final
    // colour; Capture keeps the raw accumulation, whose frame picking and
    // the presentation tasks read. Ignored unless it matches the published
    // pixels' size.
    void SetDenoisedPresentation(std::shared_ptr<const std::vector<uint8_t>> pixels,
                                 Frame frame);
    bool HasDenoisedPresentation(Frame const &frame) const;
    // `pixels` RGBA floats in render-buffer row order, already in the output
    // space, encoded in this buffer's format (no output transform).
    std::shared_ptr<const std::vector<uint8_t>> EncodeRgba(const float *rgba, size_t pixels) const;
    // Only the viewport upload uses this composited copy. Map/Capture retain
    // the original premultiplied RGBA for rendered-image export.
    void SetPresentationClearColor(VtValue const &value);
    // The primId AOV: Map hands out the render index's prim ids
    // (index_rprims.h) in place of the renderer's own, which Capture keeps
    // for PrismRT's tasks. Null: Map hands out the published ids.
    void SetPrimIdTranslation(std::shared_ptr<PrismRprimIds> ids);
    ReadView CapturePresentation() const;
    void Publish(Frame frame = {});
    // smooth: bilinear magnification (color); otherwise each preview pixel
    // fills its block (geometric outputs keep exact values).
    // deferred (block magnification only): the buffer keeps the encoded
    // preview at its own size and magnifies it at the first read of this
    // publication (Capture, CapturePublished, Pin, Map), into the pixels an
    // immediate publication would hold. For outputs a viewport does not show
    // while the camera moves: an unread preview costs no full-size write.
    void PublishPreviewFloat(unsigned int previewWidth,
                             unsigned int previewHeight,
                             std::vector<float> const &values,
                             size_t components, Frame frame = {},
                             bool smooth = false, bool deferred = false);
    void PublishPreviewInt(unsigned int previewWidth,
                           unsigned int previewHeight,
                           std::vector<int> const &values,
                           size_t components, Frame frame = {},
                           bool deferred = false);
    // This buffer's values of a preview that stays on the card, bottom row first: floats (the
    // colour's RGBA, magnified bilinearly; else one per pixel) or integers.
    using CardValues = std::function<void(prism::device::CardPixels const &, std::vector<float> *,
                                          std::vector<int> *)>;
    enum class CardRole { Colour, Depth, Id };
    // Publishes such a preview deferred: the first reader takes it from the card, into the pixels
    // an immediate publication would hold. `publication` lists this buffer.
    void PublishCard(std::shared_ptr<prism::device::CardPicture> picture,
                     std::shared_ptr<const prism::hydra::CardPublication> publication);
    // Map returns other bytes than before though nothing was published: the viewport shows another
    // preview now.
    void NoteImageChange() const;
    // What answers GetResource; null without a host that could ask.
    std::shared_ptr<prism::hydra::StockOutput> const &GetStockOutput() const { return _stock; }
    // The publication; its picture while it lies on the card and nothing has read or pinned it.
    struct CardView {
        std::shared_ptr<prism::device::CardPicture> picture;
        Frame frame;
        prism::frame_timeline::Labels labels;
        GfVec4f background{0.0f};
        std::shared_ptr<const prism::hydra::CardPublication> publication{};
    };
    CardView CaptureCard() const;
    // What Map would have given for `view`, whatever was published since; empty when the card
    // cannot give it.
    std::vector<uint8_t> ReadCard(CardView const &view) const;
    // This buffer's pixels of an earlier publication, from its geometry (not the colour's).
    std::vector<uint8_t> ReadGeometry(prism::hydra::CardPublication const &publication) const;
    // True while the publication is a deferred preview nothing has read.
    bool HasDeferredPreview() const;
    // Deferred previews magnified at a read since allocation.
    uint64_t GetDeferredExpansions() const { return _deferredExpansions.load(); }
    // An immediate preview whose values, size and encoding match the preview
    // this buffer published last (with nothing published since) republishes
    // the same pixels with the new frame instead of magnifying them again:
    // an edit that leaves an output unchanged (the depth after a material
    // edit) costs no full-size write, and readers keep their copy of it.
    // Previews that republished unchanged pixels since allocation.
    uint64_t GetUnchangedPreviews() const { return _unchangedPreviews.load(); }
    void WriteFloat(unsigned int x, unsigned int y, const float *value,
                    size_t components, bool accumulate);
    void WriteInt(unsigned int x, unsigned int y, const int *value,
                  size_t components);
    // Writes the accumulated mean of a pixel the pass did not trace (adaptive
    // sampling converged it) into the working pixels. Publish recycles an
    // older storage, or starts a zero-filled one while a host maps the
    // published pixels, so an unwritten pixel would not keep its value.
    void KeepAccumulated(unsigned int x, unsigned int y);
    // The output transform (docs/color_management.md, "Output space"): a
    // row-major 3x3 matrix applied to the first three components of every
    // float pixel this buffer encodes (accumulated means, plain writes,
    // previews), so the accumulation itself stays in the working space.
    // Clear values are not converted. Empty: none (the bits as before). Set
    // by the render thread before it writes.
    using OutputTransform = std::optional<std::array<float, 9>>;
    void SetOutputTransform(OutputTransform const &transform);
    void SetConverged(bool value) { _converged.store(value); }
    void ResetSamples();
    uint64_t GetAllocationRevision() const { return _allocationRevision.load(); }
    uint64_t GetWriteNanoseconds() const { return _writeNanoseconds.load(); }
    // Rendering workers measure a complete tile locally and update this
    // counter once per tile.  This keeps profiling out of the per-pixel fast
    // path and avoids making the counter a shared cache-line bottleneck.
    void RecordWriteNanoseconds(uint64_t value)
    {
        _writeNanoseconds.fetch_add(value, std::memory_order_relaxed);
    }
    uint64_t GetPublishNanoseconds() const { return _publishNanoseconds.load(); }
    uint64_t GetMapWaitNanoseconds() const { return _mapWaitNanoseconds.load(); }
    uint64_t GetPresentationCopyBytes() const { return _presentationCopyBytes.load(); }

protected:
    void _Deallocate() override;

private:
    struct DeferredPreview;
    void _Write(unsigned int x, unsigned int y, const float *value,
                size_t components, bool accumulate, bool convert = true);
    // Encodes one pixel of `n` floats into `dst` (missing components: 0,
    // alpha 1), through the output transform when `convert`.
    void _Encode(uint8_t *dst, const float *value, size_t n, bool convert) const;
    // Replicates one encoded clear pixel over the whole working image.
    void _FillWorking(VtValue const &clearValue);
    // Notes in the drive that a Map from now on may return other bytes
    // (RenderDrive::ImageRevision). Called with _mutex held, after the change.
    void _ImageChanged();
    void _ClearRefinement();
    // The pinned Int32 primId publication in the render index's numbering;
    // cached per publication and translation table.
    std::shared_ptr<const std::vector<uint8_t>> _TranslatedIds(
        std::shared_ptr<const std::vector<uint8_t>> const &published) const;
    // Locks _mutex for a mapper and counts the wait (GetMapWaitNanoseconds).
    std::unique_lock<std::recursive_mutex> _LockForMap();
    // The frame timeline's Upload and Served of the pixels the last Map handed out.
    void _RecordUpload();
    // First mapper: pins the publication (Map, Pin). Called with _mutex held
    // by `lock` (_ResolveDeferred).
    void _PinPublished(std::unique_lock<std::recursive_mutex> &lock);
    // The preview that a host's own tasks show, where this buffer's values of it are what the host
    // means: they are the depth or the ids, and the buffer's own publication is a preview of the
    // same move, next to the shown one. Null: the publication itself. Called with _mutex held.
    std::shared_ptr<const prism::hydra::CardPublication> _ShownPreview() const;
    // Pins that preview's pixels for the first mapper; false when they cannot be had. Called with
    // _mutex held.
    bool _PinShown(std::shared_ptr<const prism::hydra::CardPublication> const &shown);
    // Before a first Map: tells the presentation of a host that reads previews. Called with _mutex held.
    void _NoteHostRead() const;
    // Forgets the preview from the card that was published last: another publication took its
    // place. Called with _mutex held.
    void _DropCardPublication();
    // What Map hands out for the pinned publication (see Map).
    std::shared_ptr<const std::vector<uint8_t>> _MappedView() const;
    // The snapshot's base pixels with its tiles copied in; cached per snapshot.
    std::shared_ptr<const std::vector<uint8_t>> _Materialize(
        std::shared_ptr<const PresentationSnapshot> const &snapshot) const;
    // Publishes the working pixels; they then hold recycled storage of the
    // buffer's size, or new zero-filled storage while the replaced
    // publication is still held (a mapper, a presentation).
    void _PublishWorking(Frame frame);
    // Fills the working pixels with each encoded preview pixel's block.
    void _ExpandPreview(unsigned int previewWidth, unsigned int previewHeight,
                        std::vector<uint8_t> const &encoded);
    // Fills `pixels` (the buffer's size) with each encoded preview pixel's block.
    void _ExpandInto(uint8_t *pixels, unsigned int previewWidth, unsigned int previewHeight,
                     std::vector<uint8_t> const &encoded) const;
    // Fills `pixels` with the preview magnified bilinearly between its pixel centres; `rows`
    // is scratch.
    void _MagnifyInto(uint8_t *pixels, unsigned int previewWidth, unsigned int previewHeight,
                      std::vector<float> const &values, size_t components, std::vector<float> &rows) const;
    // Publishes a preview deferred (PublishPreviewFloat, PublishCard).
    void _PublishDeferred(DeferredPreview preview, Frame frame);
    // Fills `pixels` (the buffer's size) with what `preview` left on the card.
    void _EncodeCard(CardValues const &values, prism::device::CardPixels const &read, uint8_t *pixels) const;
    // Magnifies a deferred preview into the published pixels. Every reader
    // of _pixels calls it first, with _mutex held once by `lock`. One on the
    // card is read and magnified with `lock` let go: others may publish or
    // read meanwhile. A preview that the card cannot give stays deferred.
    void _ResolveDeferred(std::unique_lock<std::recursive_mutex> &lock) const;
    // Storage for the magnified pixels: the replaced publication's when
    // nothing else holds it. Called with _mutex held.
    std::shared_ptr<std::vector<uint8_t>> _TakeStorage() const;
    // What CapturePresentationState returns. Called with _mutex held, after
    // _ResolveDeferred.
    PresentationState _PresentationState() const;
    // The pinned publication, else the one in _pixels, with its own frame.
    // Called with _mutex held, after _ResolveDeferred.
    ReadView _View() const;
    Frame const &_PixelsFrame() const { return _deferred ? _deferred->replaced : _frame; }
    static Frame _WithoutScene(Frame const &frame);
    prism::frame_timeline::Labels _PixelsLabels() const { return _deferred ? _deferred->replacedLabels : _labels; }
    // Republishes the last preview's pixels with `frame` when `values` (the
    // preview's raw values) match its own; true if it did. Remembers them
    // otherwise, for _RememberPreview.
    bool _RepublishUnchanged(unsigned int previewWidth, unsigned int previewHeight,
                             const void *values, size_t bytes, size_t components, bool smooth,
                             Frame &frame);
    // After an immediate preview publication: the pixels it made.
    void _RememberPreview();

    unsigned int _width = 0;
    unsigned int _height = 0;
    HdFormat _format = HdFormatInvalid;
    bool _multiSampled = false;
    bool _hasOutputTransform = false;
    std::array<float, 9> _outputTransform{};
    // Mappers pin one published generation until the last Unmap. Publication
    // never modifies that generation or waits for an application to unmap it.
    // Mutable: a read magnifies a deferred preview into it (_ResolveDeferred).
    mutable std::shared_ptr<std::vector<uint8_t>> _pixels;
    // A deferred preview: published (with _frame) but not yet magnified.
    // Until then _pixels holds the publication it replaced, whose storage
    // the magnification reuses when nothing else holds it.
    struct DeferredPreview {
        std::vector<uint8_t> encoded;
        unsigned int width = 0, height = 0;
        // On the card instead, with nothing encoded yet (PublishCard).
        std::shared_ptr<prism::device::CardPicture> card;
        std::shared_ptr<const prism::hydra::CardPublication> publication;
        // The frame (without its scene) and the labels of what _pixels still holds.
        Frame replaced;
        prism::frame_timeline::Labels replacedLabels;
    };
    mutable std::shared_ptr<DeferredPreview> _deferred;
    mutable std::atomic<uint64_t> _deferredExpansions{0};
    // The last immediate preview (render thread): its raw values, how they
    // were magnified and encoded, and the publication they made.
    struct LastPreview {
        std::vector<uint8_t> values;
        unsigned int width = 0, height = 0;
        size_t components = 0;
        bool smooth = false, transform = false;
        std::array<float, 9> matrix{};
        std::weak_ptr<std::vector<uint8_t>> pixels;
    };
    LastPreview _lastPreview;
    std::atomic<uint64_t> _unchangedPreviews{0};
    std::shared_ptr<std::vector<uint8_t>> _mappedPixels;
    // What Map hands out: _mappedPixels, the denoised colour of the same
    // publication, or the publication with the tiles of the pass in flight.
    // Built at the first Map of a pinned publication.
    std::shared_ptr<const std::vector<uint8_t>> _mappedView;
    Frame _frame, _mappedFrame;
    unsigned int _mappedWidth=0,_mappedHeight=0;
    HdFormat _mappedFormat=HdFormatInvalid;
    std::vector<uint8_t> _workingPixels;
    // Smooth preview magnification: the preview's rows interpolated across
    // the buffer's columns (render thread only, kept between previews).
    std::vector<float> _magnifiedRows;
    std::vector<float> _accumulation;
    std::vector<uint32_t> _sampleCounts;
    mutable std::recursive_mutex _mutex;
    // Held while a preview from the card is magnified, and to change the size,
    // the format or the output transform. Locked before _mutex.
    mutable std::mutex _magnifyMutex;
    std::atomic<int> _mappers{0};
    std::atomic<bool> _converged{false};
    std::atomic<uint64_t> _allocationRevision{0};
    std::atomic<uint64_t> _writeNanoseconds{0};
    std::atomic<uint64_t> _publishNanoseconds{0};
    std::atomic<uint64_t> _mapWaitNanoseconds{0};
    // The frame timeline: the picture published last and the pinned one,
    // and when a Map handed out its pixels (0: not since the last Unmap).
    prism::frame_timeline::Labels _labels, _mappedLabels;
    int64_t _mapReturned = 0;
    bool _hasPublished = false;
    bool _initialCleared = false;
    bool _hasPresentationClearColor = false;
    GfVec4f _presentationClearColor{0.0f};
    mutable std::weak_ptr<const std::vector<uint8_t>> _presentationSource;
    mutable std::shared_ptr<const std::vector<uint8_t>> _presentationPixels;
    mutable GfVec4f _cachedPresentationClearColor{0.0f};
    std::shared_ptr<const std::vector<uint8_t>> _refinementPixels;
    Frame _refinementFrame;
    std::shared_ptr<const std::vector<uint8_t>> _denoisedPixels;
    Frame _denoisedFrame;
    std::shared_ptr<const PresentationSnapshot> _presentationSnapshot;
    mutable std::weak_ptr<const PresentationSnapshot> _materializedSnapshot;
    mutable std::shared_ptr<const std::vector<uint8_t>> _materializedPixels;
    // _Materialize's image, kept between snapshots: the publication and pass
    // it was copied from and the tiles patched into it.
    mutable std::shared_ptr<std::vector<uint8_t>> _materializedStorage;
    mutable std::weak_ptr<const std::vector<uint8_t>> _materializedBase;
    mutable uint64_t _materializedPass = 0;
    mutable std::vector<bool> _materializedApplied;
    mutable std::atomic<uint64_t> _presentationCopyBytes{0};
    // The last preview from the card while it, read or not, is the publication; the outputs' colour
    // then says which one its viewport shows. What this buffer was in it stays.
    std::shared_ptr<const prism::hydra::CardPublication> _cardPublication;
    std::weak_ptr<prism::hydra::StockOutput> _colourStock;
    std::shared_ptr<prism::hydra::CardPresentation> _presentation;
    CardRole _cardRole = CardRole::Colour;
    // The publication is a preview, from the card or not.
    std::atomic<bool> _isPreview{false};
    // GetResource gave nothing: the next Map is the asking task's own upload.
    mutable bool _ownMap = false;
    // The pixels of _ShownPreview, and of which publication they are.
    std::shared_ptr<std::vector<uint8_t>> _shownPixels;
    std::weak_ptr<const prism::hydra::CardPublication> _shownSource;
    std::shared_ptr<prism::hydra::StockOutput> _stock;
    std::shared_ptr<PrismRprimIds> _primIds;
    mutable std::weak_ptr<const std::vector<uint8_t>> _translatedSource;
    mutable std::weak_ptr<const std::vector<int>> _translatedTable;
    mutable std::shared_ptr<const std::vector<uint8_t>> _translatedPixels;
    HdRenderThread *_renderThread;
    std::shared_ptr<prism::hydra::RenderDrive> _drive;
};

PXR_NAMESPACE_CLOSE_SCOPE
