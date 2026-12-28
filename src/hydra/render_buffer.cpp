#include "render_buffer.h"
#include "card_presentation.h"
#include "render_drive.h"
#include "index_rprims.h"
#include "scene_bridge.h"
#include "stock_output.h"

#include "device/card_picture.h"
#include "renderer/logger.h"

#include "pxr/base/gf/half.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/base/gf/vec4f.h"
#include "pxr/base/tf/diagnostic.h"
#include "pxr/imaging/hd/types.h"
#include "pxr/imaging/hd/renderThread.h"

#include <algorithm>
#include <cmath>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <cmath>
#include <limits>
#include <string_view>
#include <utility>

PXR_NAMESPACE_OPEN_SCOPE

PrismRenderBuffer::PrismRenderBuffer(SdfPath const &id,
                                     HdRenderThread *renderThread,
                                     std::shared_ptr<prism::hydra::RenderDrive> drive,
                                     std::shared_ptr<prism::hydra::StockOutput> stock)
    : HdRenderBuffer(id), _stock(std::move(stock)), _renderThread(renderThread), _drive(std::move(drive)) {}
PrismRenderBuffer::~PrismRenderBuffer()
{
    prism::hydra::RenderDrive::HostLock drive(_drive.get());
    if (_renderThread) _renderThread->StopRender();
    _Deallocate();
}

bool PrismRenderBuffer::Allocate(GfVec3i const &d, HdFormat format, bool ms)
{
    // The preparation worker must not restart the render thread meanwhile.
    prism::hydra::RenderDrive::HostLock drive(_drive.get());
    if (_renderThread) _renderThread->StopRender();
    std::scoped_lock lock(_magnifyMutex, _mutex);
    if (d[0] < 0 || d[1] < 0 || d[2] != 1 || format == HdFormatInvalid) {
        return false;
    }
    switch (HdGetComponentFormat(format)) {
    case HdFormatFloat32:
    case HdFormatFloat16:
    case HdFormatUNorm8:
    case HdFormatSNorm8:
    case HdFormatInt16:
    case HdFormatUInt16:
    case HdFormatInt32:
        break;
    default:
        TF_WARN("PrismRT render buffer does not support format %d",
                static_cast<int>(format));
        return false;
    }
    _width = static_cast<unsigned int>(d[0]);
    _height = static_cast<unsigned int>(d[1]);
    _format = format;
    _multiSampled = ms;
    _pixels = std::make_shared<std::vector<uint8_t>>(
        static_cast<size_t>(_width) * _height * HdDataSizeOfFormat(_format), 0);
    _deferred.reset();
    _frame.reset();
    _DropCardPublication();
    if (_stock) _stock->shown.Show(nullptr);
    _isPreview.store(false);
    _ownMap = false;
    _ClearRefinement();
    _denoisedPixels.reset(); _denoisedFrame.reset();
    _presentationSource.reset();
    _presentationPixels.reset();
    _workingPixels = *_pixels;
    _accumulation.assign(static_cast<size_t>(_width) * _height *
                             HdGetComponentCount(_format), 0.0f);
    _sampleCounts.assign(static_cast<size_t>(_width) * _height, 0);
    _hasPublished = false;
    _initialCleared = false;
    _converged.store(false);
    _allocationRevision.fetch_add(1);
    _ImageChanged();
    return true;
}

void PrismRenderBuffer::_Deallocate()
{
    prism::hydra::RenderDrive::HostLock drive(_drive.get());
    if (_renderThread) _renderThread->StopRender();
    std::scoped_lock lock(_magnifyMutex, _mutex);
    _width = _height = 0;
    _allocationRevision.fetch_add(1);
    _format = HdFormatInvalid;
    _pixels.reset();
    _deferred.reset();
    _frame.reset();
    _DropCardPublication();
    if (_stock) _stock->shown.Show(nullptr);
    _isPreview.store(false);
    _ownMap = false;
    _ClearRefinement();
    _denoisedPixels.reset(); _denoisedFrame.reset();
    _presentationSource.reset();
    _presentationPixels.reset();
    _materializedStorage.reset();
    _materializedApplied.clear();
    _workingPixels.clear();
    _accumulation.clear();
    _sampleCounts.clear();
    _hasPublished = false;
    _initialCleared = false;
    _converged.store(false);
    _ImageChanged();
}

void PrismRenderBuffer::_ImageChanged()
{
    if (prism::frame_timeline::Enabled()) _labels = prism::frame_timeline::Current();
    if (_drive) _drive->NoteImageChange();
}

std::unique_lock<std::recursive_mutex> PrismRenderBuffer::_LockForMap()
{
    prism::frame_timeline::Scope waitSpan(prism::frame_timeline::Event::Wait);
    const auto start = std::chrono::steady_clock::now();
    std::unique_lock lock(_mutex);
    _mapWaitNanoseconds.fetch_add(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start).count()));
    return lock;
}

void PrismRenderBuffer::_PinPublished(std::unique_lock<std::recursive_mutex> &lock)
{
    if (_mappers.load() == 0) _ResolveDeferred(lock);
    if (_mappers.fetch_add(1) == 0) {
        _mappedPixels = _pixels;
        _mappedFrame = _PixelsFrame();
        _mappedWidth=_width; _mappedHeight=_height; _mappedFormat=_format;
        _mappedLabels=_PixelsLabels();
        _mappedView.reset();
    }
}

void PrismRenderBuffer::_DropCardPublication()
{
    _cardPublication.reset();
    _shownPixels.reset();
    _shownSource.reset();
}

// The ids of a preview from the card cost no read of the card, nor does the depth. What a host reads
// of finished pictures says nothing about its previews.
void PrismRenderBuffer::_NoteHostRead() const
{
    if (!_presentation || _cardRole == CardRole::Id) return;
    const bool read = _presentation->Stock() ? _cardRole == CardRole::Colour && _isPreview.load()
                                             : _deferred && _deferred->card;
    if (read) _presentation->HostRead();
}

std::shared_ptr<const prism::hydra::CardPublication> PrismRenderBuffer::_ShownPreview() const
{
    if (!_cardPublication || _cardRole == CardRole::Colour) return nullptr;
    auto const stock = _colourStock.lock();
    if (!stock || !stock->Enabled() || !_presentation->Stock()) return nullptr;
    auto shown = stock->shown.Get();
    if (!shown || shown == _cardPublication || !shown->geometry || !shown->Of(this)) return nullptr;
    // The outputs of a preview are published one after the other, and the next one may be there already.
    const uint64_t own = _cardPublication->serial;
    if (shown->serial + 1 < own || own + 1 < shown->serial) return nullptr;
    if (shown->serial < own) stock->shown.NoteOldRead();
    return shown;
}

bool PrismRenderBuffer::_PinShown(std::shared_ptr<const prism::hydra::CardPublication> const &shown)
{
    if (!_shownPixels || _shownSource.lock() != shown) {
        auto const geometry = shown->geometry->Read();
        if (!geometry) return false;
        // A new pointer, as _TakeStorage gives: the translated ids are told apart by it.
        auto pixels = _shownPixels.use_count() == 1
            ? std::make_shared<std::vector<uint8_t>>(std::move(*_shownPixels))
            : std::make_shared<std::vector<uint8_t>>();
        pixels->resize(static_cast<size_t>(_width) * _height * HdDataSizeOfFormat(_format));
        tbb::this_task_arena::isolate([&] {
            _EncodeCard(shown->Of(this)->values, *geometry, pixels->data());
        });
        _shownPixels = std::move(pixels);
        _shownSource = shown;
    }
    _mappers.fetch_add(1);
    _mappedPixels = _shownPixels;
    _mappedFrame = shown->frame;
    _mappedWidth=_width; _mappedHeight=_height; _mappedFormat=_format;
    _mappedLabels=_labels;
    _mappedView.reset();
    return true;
}

void PrismRenderBuffer::Pin()
{
    auto lock = _LockForMap();
    _PinPublished(lock);
}

void *PrismRenderBuffer::Map()
{
    auto lock = _LockForMap();
    std::shared_ptr<const prism::hydra::CardPublication> shown;
    if (_mappers.load() == 0 && !std::exchange(_ownMap, false)) {
        _NoteHostRead();
        shown = _ShownPreview();
    }
    if (!shown || !_PinShown(shown)) _PinPublished(lock);
    // Built once per pinned publication, so nested mappers share the pixels.
    // PrismRT's own tasks only pin (Pin), so the viewport does not pay for
    // the tile copy, which it uploads tile by tile instead.
    if (!_mappedView) _mappedView = _MappedView();
    if (prism::frame_timeline::Enabled()) _mapReturned = prism::frame_timeline::Now();
    // Hosts read mapped AOVs; the pixels are never written through this pointer.
    return !_mappedView || _mappedView->empty()
        ? nullptr : const_cast<uint8_t *>(_mappedView->data());
}

std::shared_ptr<const std::vector<uint8_t>> PrismRenderBuffer::_MappedView() const
{
    std::shared_ptr<const std::vector<uint8_t>> published = _mappedPixels;
    if (!published || !_mappedFrame) return published;
    if (_primIds && _mappedFormat == HdFormatInt32) return _TranslatedIds(published);
    // Hydra's colour AOV is the final colour: with the denoiser on, the
    // denoised image of this accumulation, as the viewport shows it.
    // Its pixels are immutable once set, like a publication.
    if (_denoisedPixels && _denoisedFrame == _mappedFrame &&
        _denoisedPixels->size() == published->size()) return _denoisedPixels;
    // Otherwise the colour of the pass in flight as the viewport shows it:
    // the publication with the pass's finished tiles. The tiles are only
    // ever made for this publication (SetPresentationSnapshot), so they never
    // mix two accumulations or camera frames.
    if (_mappedWidth != _width || _mappedHeight != _height || _mappedFormat != _format)
        return published;
    if (_presentationSnapshot && _presentationSnapshot->base.pixels == published &&
        _presentationSnapshot->base.frame == _mappedFrame)
        return _Materialize(_presentationSnapshot);
    // Whole-image display pixels (SetPresentationPixels) stay viewport-only.
    return published;
}

void PrismRenderBuffer::SetPrimIdTranslation(std::shared_ptr<PrismRprimIds> ids)
{
    std::lock_guard lock(_mutex);
    if (ids == _primIds) return;
    _primIds = std::move(ids);
    _translatedPixels.reset();
    _ImageChanged();
}

std::shared_ptr<const std::vector<uint8_t>> PrismRenderBuffer::_TranslatedIds(
    std::shared_ptr<const std::vector<uint8_t>> const &published) const
{
    // A render index without the delegate's rprims has no ids to translate to.
    if (!_mappedFrame->picking || _primIds->Empty()) return published;
    const auto table = _primIds->Translation(_mappedFrame->picking);
    if (!table) return published;
    if (_translatedPixels && _translatedSource.lock() == published &&
        _translatedTable.lock() == table) return _translatedPixels;
    const size_t count = published->size() / sizeof(int32_t);
    auto pixels = std::make_shared<std::vector<uint8_t>>(published->size());
    const auto *source = reinterpret_cast<const int32_t *>(published->data());
    auto *target = reinterpret_cast<int32_t *>(pixels->data());
    tbb::parallel_for(size_t(0), count, [&](size_t i) {
        const int32_t id = source[i];
        target[i] = id >= 0 && size_t(id) < table->size() ? (*table)[id] : -1;
    });
    _translatedSource = published;
    _translatedTable = table;
    _translatedPixels = pixels;
    return pixels;
}

namespace {
// PRISM_HYDRA_INCREMENTAL_PRESENTATION=0: every Map of new tiles copies the
// whole image (for comparisons).
bool IncrementalPresentation()
{
    static const bool incremental = [] {
        const char *value = std::getenv("PRISM_HYDRA_INCREMENTAL_PRESENTATION");
        return !(value && std::string_view(value) == "0");
    }();
    return incremental;
}

// Copies a float RGBA tile into an image `width` pixels wide.
void CopyTile(uint8_t *pixels, unsigned width, PrismRenderBuffer::PresentationTile const &tile)
{
    const size_t rowBytes = size_t(tile.width) * sizeof(float) * 4;
    for (unsigned y = 0; y < tile.height; ++y)
        std::memcpy(pixels + (size_t(tile.y + y) * width + tile.x) * sizeof(float) * 4,
                    tile.rgba.data() + size_t(y) * tile.width * 4, rowBytes);
}
} // namespace

std::shared_ptr<const std::vector<uint8_t>> PrismRenderBuffer::_Materialize(
    std::shared_ptr<const PresentationSnapshot> const &snapshot) const
{
    if (_materializedSnapshot.lock() == snapshot && _materializedPixels) return _materializedPixels;
    auto const &base = snapshot->base;
    if (!IncrementalPresentation()) {
        auto pixels = std::make_shared<std::vector<uint8_t>>(*base.pixels);
        _presentationCopyBytes.fetch_add(pixels->size(), std::memory_order_relaxed);
        // Tiles are float RGBA (SetPresentationSnapshot accepts Float32Vec4 only).
        for (auto const &tile : snapshot->tiles)
            if (tile) CopyTile(pixels->data(), base.width, *tile);
        _materializedPixels = std::move(pixels);
        _materializedSnapshot = snapshot;
        return _materializedPixels;
    }
    // One copy of the image, patched with the tiles that are new since the
    // last Map of the same publication and pass, while no mapper holds it
    // (hosts unmap within their frame). A held copy stays as it is.
    _materializedPixels.reset();
    const size_t tileCount = snapshot->tiles.size();
    const bool reuse = _materializedStorage && _materializedStorage.use_count() == 1 &&
                       _materializedStorage->size() == base.pixels->size();
    bool patch = reuse && _materializedBase.lock() == base.pixels && _materializedPass == snapshot->pass &&
                 _materializedApplied.size() == tileCount;
    for (size_t i = 0; patch && i < tileCount; ++i)
        if (_materializedApplied[i] && !snapshot->tiles[i]) patch = false;
    if (!patch) {
        if (reuse) std::memcpy(_materializedStorage->data(), base.pixels->data(), base.pixels->size());
        else _materializedStorage = std::make_shared<std::vector<uint8_t>>(*base.pixels);
        _presentationCopyBytes.fetch_add(base.pixels->size(), std::memory_order_relaxed);
        _materializedApplied.assign(tileCount, false);
        _materializedBase = base.pixels;
        _materializedPass = snapshot->pass;
    }
    for (size_t i = 0; i < tileCount; ++i) {
        auto const &tile = snapshot->tiles[i];
        if (!tile || _materializedApplied[i]) continue;
        CopyTile(_materializedStorage->data(), base.width, *tile);
        _materializedApplied[i] = true;
    }
    _materializedPixels = _materializedStorage;
    _materializedSnapshot = snapshot;
    return _materializedPixels;
}

void PrismRenderBuffer::Unmap()
{
    std::lock_guard lock(_mutex);
    if (!TF_VERIFY(_mappers.load() > 0)) return;
    _RecordUpload();
    if (_mappers.fetch_sub(1) == 1) {
        _mappedPixels.reset(); _mappedView.reset(); _mappedFrame.reset();
    }
}

// A host that maps an image copies it to its card before the Unmap.
void PrismRenderBuffer::_RecordUpload()
{
    if (!_mapReturned) return;
    const int64_t start = std::exchange(_mapReturned, 0);
    if (!_mappedView || HdGetComponentFormat(_mappedFormat) == HdFormatInt32) return;
    namespace timeline = prism::frame_timeline;
    timeline::Record(timeline::Event::Upload, start, timeline::Now(), _mappedView->size(), _mappedLabels);
    timeline::Mark(timeline::Event::Served, HdGetComponentCount(_mappedFormat), _mappedLabels);
}

std::shared_ptr<const std::vector<uint8_t>> PrismRenderBuffer::EncodeRgba(
    const float *rgba, size_t pixels) const
{
    const size_t stride = HdDataSizeOfFormat(_format);
    auto bytes = std::make_shared<std::vector<uint8_t>>(pixels * stride, 0);
    if (!stride) return bytes;
    tbb::parallel_for(size_t(0), pixels, [&](size_t pixel) {
        _Encode(bytes->data() + pixel * stride, rgba + pixel * 4, 4, false);
    });
    return bytes;
}

PrismRenderBuffer::ReadView PrismRenderBuffer::Capture() const
{
    std::unique_lock lock(_mutex);
    if (!_mappers.load()) _ResolveDeferred(lock);
    return _View();
}

PrismRenderBuffer::ReadView PrismRenderBuffer::_View() const
{
    if(_mappers.load()) return {_mappedPixels,_mappedFrame,_mappedWidth,_mappedHeight,_mappedFormat};
    return {_pixels,_PixelsFrame(),_width,_height,_format};
}

void PrismRenderBuffer::SetPresentationClearColor(VtValue const &value)
{
    std::lock_guard lock(_mutex);
    const bool hasColor = value.IsHolding<GfVec4f>();
    const GfVec4f color = hasColor ? value.UncheckedGet<GfVec4f>() : GfVec4f(0.0f);
    if (hasColor != _hasPresentationClearColor || color != _presentationClearColor) {
        _presentationSource.reset();
        _presentationPixels.reset();
    }
    _hasPresentationClearColor = hasColor;
    _presentationClearColor = color;
}

PrismRenderBuffer::ReadView PrismRenderBuffer::CapturePublished() const
{
    std::unique_lock lock(_mutex);
    _ResolveDeferred(lock);
    return {_pixels,_PixelsFrame(),_width,_height,_format};
}

void PrismRenderBuffer::SetPresentationPixels(
    std::shared_ptr<const std::vector<uint8_t>> pixels, Frame frame)
{
    std::unique_lock lock(_mutex);
    _ResolveDeferred(lock);
    if (_deferred || !pixels || !frame || frame != _frame || !_pixels || pixels->size()!=_pixels->size()) return;
    _ClearRefinement();
    _refinementPixels=std::move(pixels); _refinementFrame=std::move(frame);
}

void PrismRenderBuffer::SetDenoisedPresentation(
    std::shared_ptr<const std::vector<uint8_t>> pixels, Frame frame)
{
    std::unique_lock lock(_mutex);
    _ResolveDeferred(lock);
    if (_deferred || !pixels || !frame || frame != _frame || !_pixels || pixels->size() != _pixels->size()) return;
    _denoisedPixels = std::move(pixels);
    _denoisedFrame = std::move(frame);
    _presentationSource.reset(); _presentationPixels.reset();
    _ImageChanged();
}

bool PrismRenderBuffer::HasDenoisedPresentation(Frame const &frame) const
{
    std::lock_guard lock(_mutex);
    return _denoisedPixels && frame && _denoisedFrame == frame && _frame == frame;
}

void PrismRenderBuffer::_ClearRefinement()
{
    // Map returned the tiles, unless a denoise was on show instead of them.
    const bool tilesShown = _presentationSnapshot && !HasDenoisedPresentation(_frame);
    _refinementPixels.reset(); _refinementFrame.reset();
    _presentationSnapshot.reset();
    _materializedSnapshot.reset(); _materializedPixels.reset();
    _presentationSource.reset(); _presentationPixels.reset();
    if (tilesShown) _ImageChanged();
}

void PrismRenderBuffer::SetPresentationSnapshot(
    std::shared_ptr<const PresentationSnapshot> snapshot)
{
    if (!snapshot) return;
    std::unique_lock lock(_mutex);
    _ResolveDeferred(lock);
    auto const &base = snapshot->base;
    if (_deferred || base.pixels != _pixels || !base.frame || base.frame != _frame ||
        base.width != _width || base.height != _height ||
        base.format != HdFormatFloat32Vec4 || _format != base.format) return;
    for (auto const &tile : snapshot->tiles) {
        if (!tile) continue;
        if (!tile->width || !tile->height || tile->width > 32 || tile->height > 32 ||
            tile->x >= _width || tile->y >= _height ||
            tile->width > _width-tile->x || tile->height > _height-tile->y ||
            tile->rgba.size() != size_t(tile->width)*tile->height*4) return;
    }
    if (_presentationSnapshot && _presentationSnapshot->base.pixels == base.pixels &&
        (snapshot->pass < _presentationSnapshot->pass ||
         (snapshot->pass == _presentationSnapshot->pass &&
          snapshot->revision <= _presentationSnapshot->revision))) return;
    _ClearRefinement();
    _presentationSnapshot = std::move(snapshot);
    if (!HasDenoisedPresentation(_frame)) _ImageChanged();
}

PrismRenderBuffer::PresentationState PrismRenderBuffer::CapturePresentationState() const
{
    std::unique_lock lock(_mutex);
    if (!_mappers.load()) _ResolveDeferred(lock);
    return _PresentationState();
}

PrismRenderBuffer::PresentationState PrismRenderBuffer::_PresentationState() const
{
    PresentationState result;
    result.raw = _View();
    result.labels = _mappers.load() ? _mappedLabels : _PixelsLabels();
    result.background = _presentationClearColor;
    result.hasBackground = _hasPresentationClearColor &&
        result.raw.format == HdFormatFloat32Vec4;
    if (_presentationSnapshot &&
        _presentationSnapshot->base.pixels == result.raw.pixels &&
        _presentationSnapshot->base.frame == result.raw.frame &&
        result.raw.width == _width && result.raw.height == _height &&
        result.raw.format == _format) result.snapshot = _presentationSnapshot;
    if (_refinementPixels && result.raw.frame == _refinementFrame &&
        result.raw.width == _width && result.raw.height == _height &&
        result.raw.format == _format) result.legacyPixels = _refinementPixels;
    // The denoised colour of this accumulation replaces both.
    if (_denoisedPixels && result.raw.frame && result.raw.frame == _denoisedFrame &&
        result.raw.pixels && result.raw.pixels->size() == _denoisedPixels->size()) {
        result.legacyPixels = _denoisedPixels;
        result.snapshot.reset();
    }
    return result;
}

void PrismRenderBuffer::ClearPresentationPixels()
{
    std::lock_guard lock(_mutex);
    _ClearRefinement();
}

PrismRenderBuffer::ReadView PrismRenderBuffer::CapturePresentation() const
{
    ReadView view;
    GfVec4f background;
    {
        std::unique_lock lock(_mutex);
        if (!_mappers.load()) _ResolveDeferred(lock);
        auto const state = _PresentationState();
        view = state.raw;
        // A mapper may still pin an earlier camera/allocation. Never display
        // a progressive color estimate with that older geometric frame.
        if (state.legacyPixels) view.pixels = state.legacyPixels;
        // The snapshot's base is the raw publication (CapturePresentationState).
        if (state.snapshot) view.pixels = _Materialize(state.snapshot);
        if (!_hasPresentationClearColor || view.format != HdFormatFloat32Vec4 || !view.pixels)
            return view;
        background = _presentationClearColor;
        // FrameRecorder's GPU export also reads the AOV texture. Its
        // transparent clear value must keep the original RGBA there too.
        if (background[3] == 0.0f) return view;
        if (_presentationPixels && _cachedPresentationClearColor == background &&
            _presentationSource.lock() == view.pixels) {
            view.pixels = _presentationPixels;
            return view;
        }
    }
    const auto source = view.pixels;
    const float backgroundAlpha = std::clamp(background[3], 0.0f, 1.0f);
    std::shared_ptr<std::vector<uint8_t>> pixels;
    for (size_t offset = 0; offset + sizeof(float) * 4 <= view.pixels->size(); offset += sizeof(float) * 4) {
        float rgba[4];
        std::memcpy(rgba, view.pixels->data() + offset, sizeof(rgba));
        if (rgba[3] == 1.0f) continue;
        if (!pixels) {
            pixels = std::make_shared<std::vector<uint8_t>>(*view.pixels);
            _presentationCopyBytes.fetch_add(pixels->size(), std::memory_order_relaxed);
        }
        const float uncovered = 1.0f - std::clamp(rgba[3], 0.0f, 1.0f);
        for (size_t component = 0; component < 3; ++component)
            rgba[component] += background[component] * backgroundAlpha * uncovered;
        rgba[3] += backgroundAlpha * uncovered;
        std::memcpy(pixels->data() + offset, rgba, sizeof(rgba));
    }
    if (pixels) view.pixels = std::move(pixels);
    {
        std::lock_guard lock(_mutex);
        if (_hasPresentationClearColor && _presentationClearColor == background) {
            _presentationSource = source;
            _presentationPixels = view.pixels;
            _cachedPresentationClearColor = background;
        }
    }
    return view;
}

void PrismRenderBuffer::Resolve()
{
    std::shared_ptr<prism::hydra::StockOutput> colour;
    {
        std::lock_guard lock(_mutex);
        if (_cardRole == CardRole::Depth) colour = _colourStock.lock();
    }
    if (colour) colour->shown.DepthResolved();
}

void PrismRenderBuffer::NoteImageChange() const
{
    if (_drive) _drive->NoteImageChange();
}

VtValue PrismRenderBuffer::GetResource(bool) const
{
    std::shared_ptr<prism::hydra::StockOutput> stock;
    bool depth = false;
    {
        std::lock_guard lock(_mutex);
        // Pinned by PrismRT's own task, which shows it.
        if (_mappers.load()) return {};
        depth = _cardRole == CardRole::Depth;
        stock = depth ? _colourStock.lock() : _format == HdFormatFloat32Vec4 ? _stock : nullptr;
    }
    VtValue resource;
    if (stock) resource = depth ? stock->Depth(*this) : stock->Colour(*this);
    std::lock_guard lock(_mutex);
    _ownMap = resource.IsEmpty();
    return resource;
}

void PrismRenderBuffer::ResetSamples()
{
    std::lock_guard lock(_mutex);
    _ClearRefinement();
    std::fill(_accumulation.begin(), _accumulation.end(), 0.0f);
    std::fill(_sampleCounts.begin(), _sampleCounts.end(), 0);
    _converged.store(false);
}

static void _StoreComponent(HdFormat format, uint8_t *dst, size_t c, float v)
{
    switch (HdGetComponentFormat(format)) {
    case HdFormatFloat32: reinterpret_cast<float *>(dst)[c] = v; break;
    case HdFormatFloat16: reinterpret_cast<uint16_t *>(dst)[c] = GfHalf(v).bits(); break;
    case HdFormatUNorm8:
        reinterpret_cast<uint8_t *>(dst)[c] = static_cast<uint8_t>(
            std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); break;
    case HdFormatSNorm8:
        reinterpret_cast<int8_t *>(dst)[c] = static_cast<int8_t>(
            std::clamp(v, -1.0f, 1.0f) * 127.0f); break;
    case HdFormatInt16: {
        const float bounded = std::isnan(v) ? 0.0f :
            std::clamp(v, static_cast<float>(std::numeric_limits<int16_t>::min()),
                       static_cast<float>(std::numeric_limits<int16_t>::max()));
        reinterpret_cast<int16_t *>(dst)[c] = static_cast<int16_t>(bounded);
        break;
    }
    case HdFormatUInt16: {
        const float bounded = std::isnan(v) ? 0.0f :
            std::clamp(v, 0.0f,
                       static_cast<float>(std::numeric_limits<uint16_t>::max()));
        reinterpret_cast<uint16_t *>(dst)[c] = static_cast<uint16_t>(bounded);
        break;
    }
    case HdFormatInt32: {
        const double bounded = std::isnan(v) ? 0.0 :
            std::clamp(static_cast<double>(v),
                static_cast<double>(std::numeric_limits<int32_t>::min()),
                static_cast<double>(std::numeric_limits<int32_t>::max()));
        reinterpret_cast<int32_t *>(dst)[c] = static_cast<int32_t>(bounded);
        break;
    }
    default: break;
    }
}

static void _StoreIntComponent(HdFormat format, uint8_t *dst, size_t c, int v)
{
    switch (HdGetComponentFormat(format)) {
    case HdFormatInt16:
        reinterpret_cast<int16_t *>(dst)[c] = static_cast<int16_t>(
            std::clamp(v, static_cast<int>(std::numeric_limits<int16_t>::min()),
                       static_cast<int>(std::numeric_limits<int16_t>::max())));
        break;
    case HdFormatUInt16:
        reinterpret_cast<uint16_t *>(dst)[c] = static_cast<uint16_t>(
            std::clamp(v, 0, static_cast<int>(std::numeric_limits<uint16_t>::max())));
        break;
    case HdFormatInt32:
        reinterpret_cast<int32_t *>(dst)[c] = static_cast<int32_t>(v);
        break;
    default:
        _StoreComponent(format, dst, c, static_cast<float>(v));
        break;
    }
}

// Previews fill the working pixels and publish them as a pass does
// (_PublishWorking): the storage the previous publication replaced is
// recycled instead of allocating, zero-filling and faulting in a full-size
// image for every output at every preview, which cost more than the preview's
// tracing in large viewports. Nothing reads the working pixels between
// publications: the next pass overwrites every one (BeginFrame).
void PrismRenderBuffer::PublishPreviewFloat(
    unsigned int previewWidth, unsigned int previewHeight,
    std::vector<float> const &values, size_t components, Frame frame, bool smooth, bool deferred)
{
    if (previewWidth == 0 || previewHeight == 0 || components == 0 ||
        values.size() < static_cast<size_t>(previewWidth) * previewHeight *
                            components) return;
    if (_width == 0 || _height == 0 || _format == HdFormatInvalid) return;
    _isPreview.store(true);
    const size_t stride = HdDataSizeOfFormat(_format);
    if (deferred && !smooth) {
        // Encoded as the block magnification encodes it; magnified at a read.
        const size_t count = static_cast<size_t>(previewWidth) * previewHeight;
        std::vector<uint8_t> encoded(count * stride);
        tbb::parallel_for(size_t(0), count, [&](size_t pixel) {
            _Encode(encoded.data() + pixel * stride, values.data() + pixel * components, components, true);
        });
        _PublishDeferred({std::move(encoded), previewWidth, previewHeight}, std::move(frame));
        return;
    }
    if (_RepublishUnchanged(previewWidth, previewHeight, values.data(),
                            static_cast<size_t>(previewWidth) * previewHeight * components * sizeof(float),
                            components, smooth, frame)) return;
    _workingPixels.resize(static_cast<size_t>(_width) * _height * stride);
    uint8_t *const pixels = _workingPixels.data();
    if (previewWidth == _width && previewHeight == _height) {
        // A full-resolution preview (the direct-light preview): encoded in
        // place, the bytes the magnification paths would write at this size.
        tbb::parallel_for(0u, _height, [&](unsigned int y) {
            const float *src = values.data() + static_cast<size_t>(y) * _width * components;
            uint8_t *dst = pixels + static_cast<size_t>(y) * _width * stride;
            for (unsigned int x = 0; x < _width; ++x, dst += stride, src += components)
                _Encode(dst, src, components, true);
        });
        _PublishWorking(std::move(frame));
        _RememberPreview();
        return;
    }
    if (smooth) {
        _MagnifyInto(pixels, previewWidth, previewHeight, values, components, _magnifiedRows);
        _PublishWorking(std::move(frame));
        _RememberPreview();
        return;
    }
    std::vector<uint8_t> encoded(
        static_cast<size_t>(previewWidth) * previewHeight * stride);
    for (size_t pixel = 0;
         pixel < static_cast<size_t>(previewWidth) * previewHeight; ++pixel) {
        uint8_t *dst = encoded.data() + pixel * stride;
        const float *src = values.data() + pixel * components;
        _Encode(dst, src, components, true);
    }
    _ExpandPreview(previewWidth, previewHeight, encoded);
    _PublishWorking(std::move(frame));
    _RememberPreview();
}

void PrismRenderBuffer::_MagnifyInto(uint8_t *pixels, unsigned int previewWidth, unsigned int previewHeight,
                                     std::vector<float> const &values, size_t components,
                                     std::vector<float> &rows) const
{
    const size_t stride = HdDataSizeOfFormat(_format);
    // Bilinear magnification between preview pixel centers. The source
    // columns and weight of each buffer column are the same on every row.
    std::vector<unsigned int> columns(static_cast<size_t>(_width) * 2);
    std::vector<float> weights(_width);
    for (unsigned int x = 0; x < _width; ++x) {
        const float fx = std::clamp((x + 0.5f) * previewWidth / _width - 0.5f,
                                    0.0f, float(previewWidth - 1));
        const unsigned int x0 = static_cast<unsigned int>(fx);
        columns[2 * x] = x0;
        columns[2 * x + 1] = std::min(x0 + 1, previewWidth - 1);
        weights[x] = fx - float(x0);
    }
    const size_t channels = std::min<size_t>(components, 4);
    // Every preview row interpolated across the buffer's columns once:
    // a buffer row then interpolates two of these rows, with the values
    // interpolating each pixel's four neighbours would give.
    const size_t rowFloats = static_cast<size_t>(_width) * channels;
    rows.resize(static_cast<size_t>(previewHeight) * rowFloats);
    float *const magnified = rows.data();
    tbb::parallel_for(0u, previewHeight, [&](unsigned int py) {
        const float *row = values.data() + static_cast<size_t>(py) * previewWidth * components;
        float *out = magnified + static_cast<size_t>(py) * rowFloats;
        for (unsigned int x = 0; x < _width; ++x, out += channels) {
            const size_t c0 = columns[2 * x] * components, c1 = columns[2 * x + 1] * components;
            const float tx = weights[x];
            for (size_t c = 0; c < channels; ++c) out[c] = std::lerp(row[c0 + c], row[c1 + c], tx);
        }
    });
    // Float RGBA (the colour AOV) and float RGB (the light AOVs): stored
    // directly, as _Encode stores them.
    const bool rgba32 = _format == HdFormatFloat32Vec4 && channels == 4;
    const bool rgb32 = _format == HdFormatFloat32Vec3 && channels == 3;
    tbb::parallel_for(0u, _height, [&](unsigned int y) {
        const float fy = std::clamp((y + 0.5f) * previewHeight / _height - 0.5f,
                                    0.0f, float(previewHeight - 1));
        const unsigned int y0 = static_cast<unsigned int>(fy);
        const unsigned int y1 = std::min(y0 + 1, previewHeight - 1);
        const float ty = fy - float(y0);
        const float *top = magnified + static_cast<size_t>(y0) * rowFloats;
        const float *bottom = magnified + static_cast<size_t>(y1) * rowFloats;
        uint8_t *dst = pixels + static_cast<size_t>(y) * _width * stride;
        if (rgba32) {
            float *out = reinterpret_cast<float *>(dst);
            for (unsigned int x = 0; x < _width; ++x, top += 4, bottom += 4, out += 4) {
                float v[4];
                for (size_t c = 0; c < 4; ++c) v[c] = std::lerp(top[c], bottom[c], ty);
                if (_hasOutputTransform) {
                    auto const &m = _outputTransform;
                    const float r = v[0], g = v[1], b = v[2];
                    v[0] = m[0] * r + m[1] * g + m[2] * b;
                    v[1] = m[3] * r + m[4] * g + m[5] * b;
                    v[2] = m[6] * r + m[7] * g + m[8] * b;
                }
                std::memcpy(out, v, sizeof(v));
            }
            return;
        }
        if (rgb32) {
            float *out = reinterpret_cast<float *>(dst);
            for (unsigned int x = 0; x < _width; ++x, top += 3, bottom += 3, out += 3) {
                float v[3];
                for (size_t c = 0; c < 3; ++c) v[c] = std::lerp(top[c], bottom[c], ty);
                if (_hasOutputTransform) {
                    auto const &m = _outputTransform;
                    const float r = v[0], g = v[1], b = v[2];
                    v[0] = m[0] * r + m[1] * g + m[2] * b;
                    v[1] = m[3] * r + m[4] * g + m[5] * b;
                    v[2] = m[6] * r + m[7] * g + m[8] * b;
                }
                std::memcpy(out, v, sizeof(v));
            }
            return;
        }
        float value[4] = {};
        for (unsigned int x = 0; x < _width; ++x, dst += stride, top += channels, bottom += channels) {
            for (size_t c = 0; c < channels; ++c) value[c] = std::lerp(top[c], bottom[c], ty);
            _Encode(dst, value, channels, true);
        }
    });
}

void PrismRenderBuffer::PublishPreviewInt(
    unsigned int previewWidth, unsigned int previewHeight,
    std::vector<int> const &values, size_t components, Frame frame, bool deferred)
{
    if (previewWidth == 0 || previewHeight == 0 || components == 0 ||
        values.size() < static_cast<size_t>(previewWidth) * previewHeight *
                            components) return;
    if (_width == 0 || _height == 0 || _format == HdFormatInvalid) return;
    const size_t arity = HdGetComponentCount(_format);
    const size_t stride = HdDataSizeOfFormat(_format);
    if (deferred) {
        const size_t count = static_cast<size_t>(previewWidth) * previewHeight;
        std::vector<uint8_t> encoded(count * stride);
        tbb::parallel_for(size_t(0), count, [&](size_t pixel) {
            uint8_t *dst = encoded.data() + pixel * stride;
            const int *src = values.data() + pixel * components;
            for (size_t c = 0; c < arity; ++c) _StoreIntComponent(_format, dst, c, c < components ? src[c] : 0);
        });
        _PublishDeferred({std::move(encoded), previewWidth, previewHeight}, std::move(frame));
        return;
    }
    if (_RepublishUnchanged(previewWidth, previewHeight, values.data(),
                            static_cast<size_t>(previewWidth) * previewHeight * components * sizeof(int),
                            components, false, frame)) return;
    // A full-resolution preview is encoded in place (no expansion).
    const bool full = previewWidth == _width && previewHeight == _height;
    std::vector<uint8_t> encoded;
    if (full) _workingPixels.resize(static_cast<size_t>(_width) * _height * stride);
    else encoded.resize(static_cast<size_t>(previewWidth) * previewHeight * stride);
    uint8_t *const out = full ? _workingPixels.data() : encoded.data();
    for (size_t pixel = 0;
         pixel < static_cast<size_t>(previewWidth) * previewHeight; ++pixel) {
        uint8_t *dst = out + pixel * stride;
        const int *src = values.data() + pixel * components;
        for (size_t c = 0; c < arity; ++c) {
            const int v = c < components ? src[c] : 0;
            _StoreIntComponent(_format, dst, c, v);
        }
    }
    if (!full) _ExpandPreview(previewWidth, previewHeight, encoded);
    _PublishWorking(std::move(frame));
    _RememberPreview();
}

void PrismRenderBuffer::_ExpandPreview(unsigned int previewWidth, unsigned int previewHeight,
                                       std::vector<uint8_t> const &encoded)
{
    _workingPixels.resize(static_cast<size_t>(_width) * _height * HdDataSizeOfFormat(_format));
    _ExpandInto(_workingPixels.data(), previewWidth, previewHeight, encoded);
}

void PrismRenderBuffer::_ExpandInto(uint8_t *pixels, unsigned int previewWidth, unsigned int previewHeight,
                                    std::vector<uint8_t> const &encoded) const
{
    const size_t stride = HdDataSizeOfFormat(_format);
    // Each preview row fills its own block of buffer rows.
    tbb::parallel_for(0u, previewHeight, [&](unsigned int py) {
        const unsigned int y0 = py * _height / previewHeight;
        const unsigned int y1 = (py + 1) * _height / previewHeight;
        if (y0 == y1) return;
        uint8_t *const first = pixels + static_cast<size_t>(y0) * _width * stride;
        for (unsigned int px = 0; px < previewWidth; ++px) {
            const unsigned int x0 = px * _width / previewWidth;
            const unsigned int x1 = (px + 1) * _width / previewWidth;
            const uint8_t *src = encoded.data() +
                (static_cast<size_t>(py) * previewWidth + px) * stride;
            if (stride == sizeof(uint32_t)) {
                // Depth and ids: one 32-bit word per pixel.
                uint32_t word;
                std::memcpy(&word, src, sizeof(word));
                uint32_t *dst = reinterpret_cast<uint32_t *>(first) + x0;
                std::fill(dst, dst + (x1 - x0), word);
                continue;
            }
            for (unsigned int x = x0; x < x1; ++x)
                std::memcpy(first + static_cast<size_t>(x) * stride, src, stride);
        }
        for (unsigned int y = y0 + 1; y < y1; ++y)
            std::memcpy(pixels + static_cast<size_t>(y) * _width * stride, first,
                        static_cast<size_t>(_width) * stride);
    });
}

void PrismRenderBuffer::PublishCard(std::shared_ptr<prism::device::CardPicture> picture,
                                    std::shared_ptr<const prism::hydra::CardPublication> publication)
{
    if (_width == 0 || _height == 0 || _format == HdFormatInvalid) return;
    if (!TF_VERIFY(publication->Of(this))) return;
    _isPreview.store(true);
    Frame frame = publication->frame;
    _PublishDeferred({{}, 0, 0, std::move(picture), std::move(publication)}, std::move(frame));
}

PrismRenderBuffer::CardView PrismRenderBuffer::CaptureCard() const
{
    std::lock_guard lock(_mutex);
    const GfVec4f background = _hasPresentationClearColor ? _presentationClearColor : GfVec4f(0.0f);
    if (_mappers.load()) return {{}, _mappedFrame, _labels, background};
    return {_deferred ? _deferred->card : nullptr, _frame, _labels, background,
            _deferred ? _deferred->publication : nullptr};
}

std::vector<uint8_t> PrismRenderBuffer::ReadCard(CardView const &view) const
{
    auto const read = view.picture && view.publication ? view.picture->Read(nullptr) : nullptr;
    if (!read) return {};
    std::vector<uint8_t> pixels(size_t(_width) * _height * HdDataSizeOfFormat(_format));
    _EncodeCard(view.publication->Of(this)->values, *read, pixels.data());
    return pixels;
}

std::vector<uint8_t> PrismRenderBuffer::ReadGeometry(prism::hydra::CardPublication const &publication) const
{
    auto const *output = publication.Of(this);
    auto const geometry = output && publication.geometry ? publication.geometry->Read() : nullptr;
    if (!geometry) return {};
    std::vector<uint8_t> pixels(size_t(_width) * _height * HdDataSizeOfFormat(_format));
    _EncodeCard(output->values, *geometry, pixels.data());
    return pixels;
}

PrismRenderBuffer::Frame PrismRenderBuffer::_WithoutScene(Frame const &frame)
{
    return frame && frame->withoutScene ? frame->withoutScene : frame;
}

void PrismRenderBuffer::_PublishDeferred(DeferredPreview preview, Frame frame)
{
    // The working pixels are left as they are: the next pass overwrites
    // every one (BeginFrame), as after any publication.
    std::shared_ptr<const PresentationSnapshot> previousPresentation;
    {
        std::lock_guard lock(_mutex);
        if (preview.card) {
            preview.replaced = _WithoutScene(_PixelsFrame());
            preview.replacedLabels = _PixelsLabels();
        }
        if (preview.card) {
            _cardPublication = preview.publication;
            _cardRole = _cardPublication->Of(this)->role;
            _colourStock = _cardPublication->colour;
            _presentation = _cardPublication->presentation;
        } else _DropCardPublication();
        _deferred = std::make_shared<DeferredPreview>(std::move(preview));
        _frame = std::move(frame);
        previousPresentation = std::move(_presentationSnapshot);
        _ClearRefinement();
        _hasPublished = true;
        _ImageChanged();
    }
}

void PrismRenderBuffer::_EncodeCard(CardValues const &values, prism::device::CardPixels const &read,
                                    uint8_t *pixels) const
{
    std::vector<float> floats;
    std::vector<int> ints;
    values(read, &floats, &ints);
    const size_t count = static_cast<size_t>(read.width) * read.height;
    const size_t components = floats.size() / count;
    if (components > 1 && (read.width != _width || read.height != _height)) {
        std::vector<float> rows;
        _MagnifyInto(pixels, read.width, read.height, floats, components, rows);
        return;
    }
    const size_t arity = HdGetComponentCount(_format);
    const size_t stride = HdDataSizeOfFormat(_format);
    std::vector<uint8_t> encoded(count * stride);
    tbb::parallel_for(size_t(0), count, [&](size_t pixel) {
        uint8_t *dst = encoded.data() + pixel * stride;
        if (components) _Encode(dst, floats.data() + pixel * components, components, true);
        else for (size_t c = 0; c < arity; ++c) _StoreIntComponent(_format, dst, c, c ? 0 : ints[pixel]);
    });
    _ExpandInto(pixels, read.width, read.height, encoded);
}

std::shared_ptr<std::vector<uint8_t>> PrismRenderBuffer::_TakeStorage() const
{
    // The pixels get a new pointer all the same: readers tell publications
    // apart by it.
    std::shared_ptr<std::vector<uint8_t>> pixels;
    if (_pixels && _pixels.use_count() == 1)
        pixels = std::make_shared<std::vector<uint8_t>>(std::move(*_pixels));
    else
        pixels = std::make_shared<std::vector<uint8_t>>();
    pixels->resize(static_cast<size_t>(_width) * _height * HdDataSizeOfFormat(_format));
    return pixels;
}

void PrismRenderBuffer::_ResolveDeferred(std::unique_lock<std::recursive_mutex> &lock) const
{
    if (!_deferred) return;
    auto finish = [&](std::shared_ptr<std::vector<uint8_t>> pixels) {
        _pixels = std::move(pixels);
        _deferred.reset();
        _deferredExpansions.fetch_add(1, std::memory_order_relaxed);
    };
    // Isolated: the calling thread holds a mutex and must not pick up other
    // work while it waits for the magnification.
    if (!_deferred->card) {
        auto pixels = _TakeStorage();
        tbb::this_task_arena::isolate([&] {
            _ExpandInto(pixels->data(), _deferred->width, _deferred->height, _deferred->encoded);
        });
        return finish(std::move(pixels));
    }
    lock.unlock();
    const std::lock_guard magnifying(_magnifyMutex);
    lock.lock();
    for (int attempt = 0; _deferred && _deferred->card; ++attempt) {
        // Newer previews keep coming while a camera moves: the last attempt lets none in.
        const bool keep = attempt == 2;
        auto const preview = _deferred;
        const Frame frame = _WithoutScene(_frame);
        const auto labels = _labels;
        if (!keep) lock.unlock();
        std::string error;
        auto const &output = *preview->publication->Of(this);
        // Only the colour has to come from the card.
        auto const &geometry = preview->publication->geometry;
        auto read = output.role == CardRole::Colour || !geometry ? nullptr : geometry->Read();
        if (!read) {
            read = preview->card->Read(&error);
            preview->publication->presentation->read.fetch_add(1, std::memory_order_relaxed);
        }
        if (!keep) lock.lock();
        if (!read) {
            prism::logging::Current().warnOnce("hydra", "card-preview",
                                               "a preview could not be copied from the graphics card: " + error);
            return;
        }
        if (_deferred != preview) continue;
        auto pixels = _TakeStorage();
        if (!keep) lock.unlock();
        tbb::this_task_arena::isolate([&] { _EncodeCard(output.values, *read, pixels->data()); });
        if (!keep) lock.lock();
        if (_deferred == preview) return finish(std::move(pixels));
        if (!_deferred) return;
        // A newer preview: it replaces this one, whose pixels are here now.
        _pixels = std::move(pixels);
        _deferred->replaced = frame;
        _deferred->replacedLabels = labels;
    }
    if (_deferred) _ResolveDeferred(lock);
}

bool PrismRenderBuffer::HasDeferredPreview() const
{
    std::lock_guard lock(_mutex);
    return _deferred != nullptr;
}

bool PrismRenderBuffer::_RepublishUnchanged(unsigned int previewWidth, unsigned int previewHeight,
                                            const void *values, size_t bytes, size_t components,
                                            bool smooth, Frame &frame)
{
    LastPreview &last = _lastPreview;
    const bool same = last.width == previewWidth && last.height == previewHeight &&
        last.components == components && last.smooth == smooth &&
        last.transform == _hasOutputTransform && (!_hasOutputTransform || last.matrix == _outputTransform) &&
        last.values.size() == bytes && std::memcmp(last.values.data(), values, bytes) == 0;
    if (same) {
        std::shared_ptr<const PresentationSnapshot> previousPresentation;
        {
            std::lock_guard lock(_mutex);
            // Only while those pixels are still the publication.
            auto const pixels = last.pixels.lock();
            if (pixels && pixels == _pixels && !_deferred) {
                const bool wasDenoised = HasDenoisedPresentation(_frame);
                auto const previousPicking = _frame ? _frame->picking : nullptr;
                _frame = std::move(frame);
                _DropCardPublication();
                previousPresentation = std::move(_presentationSnapshot);
                _ClearRefinement();
                _unchangedPreviews.fetch_add(1, std::memory_order_relaxed);
                // Map returns other bytes only when tiles or a denoise were or
                // are on show, or the ids translate through another table.
                const bool denoised = HasDenoisedPresentation(_frame);
                if (denoised != wasDenoised || (previousPresentation && !denoised) ||
                    (_primIds && _format == HdFormatInt32 &&
                     previousPicking != (_frame ? _frame->picking : nullptr)))
                    _ImageChanged();
                return true;
            }
        }
    }
    last.width = previewWidth; last.height = previewHeight;
    last.components = components; last.smooth = smooth;
    last.transform = _hasOutputTransform; last.matrix = _outputTransform;
    const auto *begin = static_cast<const uint8_t *>(values);
    last.values.assign(begin, begin + bytes);
    last.pixels.reset();
    return false;
}

void PrismRenderBuffer::_RememberPreview()
{
    std::lock_guard lock(_mutex);
    _lastPreview.pixels = _pixels;
}

void PrismRenderBuffer::SetOutputTransform(OutputTransform const &transform)
{
    std::unique_lock lock(_mutex);
    if (transform.has_value() == _hasOutputTransform && (!transform || *transform == _outputTransform)) return;
    // A preview still on the card is encoded with its own transform.
    if (_deferred && _deferred->card) _ResolveDeferred(lock);
    lock.unlock();
    const std::scoped_lock change(_magnifyMutex, _mutex);
    _hasOutputTransform = transform.has_value();
    _outputTransform = transform.value_or(std::array<float, 9>{});
}

void PrismRenderBuffer::_Encode(uint8_t *dst, const float *value, size_t n, bool convert) const
{
    const size_t arity = std::min<size_t>(HdGetComponentCount(_format), 4);
    float v[4];
    for (size_t c = 0; c < arity; ++c)
        v[c] = c < n ? value[c] : (c == 3 ? 1.0f : 0.0f);
    if (convert && _hasOutputTransform && arity >= 3) {
        // Working space to output space (alpha and other components kept).
        auto const &m = _outputTransform;
        const float r = v[0], g = v[1], b = v[2];
        v[0] = m[0] * r + m[1] * g + m[2] * b;
        v[1] = m[3] * r + m[4] * g + m[5] * b;
        v[2] = m[6] * r + m[7] * g + m[8] * b;
    }
    for (size_t c = 0; c < arity; ++c) _StoreComponent(_format, dst, c, v[c]);
}

void PrismRenderBuffer::_Write(unsigned int x, unsigned int y,
                               const float *value, size_t n, bool accumulate, bool convert)
{
    if (x >= _width || y >= _height || _format == HdFormatInvalid) return;
    const size_t pixel = static_cast<size_t>(y) * _width + x;
    const size_t arity = HdGetComponentCount(_format);
    uint8_t *dst = _workingPixels.data() +
        pixel * HdDataSizeOfFormat(_format);
    if (accumulate) {
        // The accumulation stays in the working space; its mean converts.
        const uint32_t count = ++_sampleCounts[pixel];
        float mean[4];
        for (size_t c = 0; c < arity; ++c) {
            float &sum = _accumulation[pixel * arity + c];
            sum += c < n ? value[c] : (c == 3 ? 1.0f : 0.0f);
            mean[c] = sum / static_cast<float>(count);
        }
        // The shadow a shadow catcher adds to a sample's coverage may leave [0, 1].
        if (arity == 4) mean[3] = std::clamp(mean[3], 0.0f, 1.0f);
        _Encode(dst, mean, arity, convert);
    } else {
        _Encode(dst, value, n, convert);
    }
}

void PrismRenderBuffer::WriteFloat(unsigned int x, unsigned int y,
                                   const float *value, size_t n, bool accumulate)
{
    _Write(x, y, value, n, accumulate);
}

void PrismRenderBuffer::KeepAccumulated(unsigned int x, unsigned int y)
{
    if (x >= _width || y >= _height || _format == HdFormatInvalid) return;
    const size_t pixel = static_cast<size_t>(y) * _width + x;
    const uint32_t count = _sampleCounts[pixel];
    if (count == 0) return;
    const size_t arity = HdGetComponentCount(_format);
    uint8_t *dst = _workingPixels.data() + pixel * HdDataSizeOfFormat(_format);
    // The same value _Write stored when the pixel was last traced.
    float mean[4];
    for (size_t c = 0; c < arity; ++c)
        mean[c] = _accumulation[pixel * arity + c] / static_cast<float>(count);
    if (arity == 4) mean[3] = std::clamp(mean[3], 0.0f, 1.0f);
    _Encode(dst, mean, arity, true);
}

void PrismRenderBuffer::WriteInt(unsigned int x, unsigned int y,
                                 const int *value, size_t n)
{
    if (x >= _width || y >= _height) return;
    const size_t arity = HdGetComponentCount(_format);
    uint8_t *dst = _workingPixels.data() +
        (static_cast<size_t>(y) * _width + x) * HdDataSizeOfFormat(_format);
    for (size_t c = 0; c < arity; ++c) {
        const int v = c < n ? value[c] : 0;
        _StoreIntComponent(_format, dst, c, v);
    }
}

void PrismRenderBuffer::Clear(VtValue const &value)
{
    float f[4] = {0, 0, 0, 0};
    int i[4] = {0, 0, 0, 0};
    size_t n = 1;
    bool ints = false;
    if (value.IsHolding<float>()) f[0] = value.UncheckedGet<float>();
    else if (value.IsHolding<GfVec3f>()) {
        auto const &v = value.UncheckedGet<GfVec3f>(); n = 3;
        std::copy(v.data(), v.data() + 3, f);
    } else if (value.IsHolding<GfVec4f>()) {
        auto const &v = value.UncheckedGet<GfVec4f>(); n = 4;
        std::copy(v.data(), v.data() + 4, f);
    } else if (value.IsHolding<int>()) { i[0] = value.UncheckedGet<int>(); ints = true; }
    std::lock_guard lock(_mutex);
    _ClearRefinement();
    auto clearWorking = [&] {
        std::fill(_accumulation.begin(), _accumulation.end(), 0.0f);
        std::fill(_sampleCounts.begin(), _sampleCounts.end(), 0);
        for (unsigned int y = 0; y < _height; ++y) for (unsigned int x = 0; x < _width; ++x) {
        if (ints) {
            uint8_t *dst = _workingPixels.data() +
                (static_cast<size_t>(y) * _width + x) * HdDataSizeOfFormat(_format);
            for (size_t c = 0; c < HdGetComponentCount(_format); ++c)
                _StoreIntComponent(_format, dst, c, c < n ? i[c] : 0);
        } else _Write(x, y, f, n, false, false);
        }
    };
    clearWorking();
    _deferred.reset();
    _pixels = std::make_shared<std::vector<uint8_t>>(_workingPixels);
    _frame.reset();
    _DropCardPublication();
    _isPreview.store(false);
    _ClearRefinement();
    _denoisedPixels.reset(); _denoisedFrame.reset();
    _hasPublished = true;
    _ImageChanged();
}

void PrismRenderBuffer::_FillWorking(VtValue const &value)
{
    float f[4] = {0, 0, 0, 0};
    int i[4] = {0, 0, 0, 0};
    size_t n = 1;
    bool ints = false;
    if (value.IsHolding<float>()) f[0] = value.UncheckedGet<float>();
    else if (value.IsHolding<GfVec3f>()) {
        auto const &v = value.UncheckedGet<GfVec3f>(); n = 3;
        std::copy(v.data(), v.data() + 3, f);
    } else if (value.IsHolding<GfVec4f>()) {
        auto const &v = value.UncheckedGet<GfVec4f>(); n = 4;
        std::copy(v.data(), v.data() + 4, f);
    } else if (value.IsHolding<int>()) {
        i[0] = value.UncheckedGet<int>(); ints = true;
    }

    const size_t stride = HdDataSizeOfFormat(_format);
    const size_t rowBytes = static_cast<size_t>(_width) * stride;
    if (rowBytes == 0 || _height == 0 || _workingPixels.size() < rowBytes * _height)
        return;
    // Encode a single pixel exactly as _Write would, then replicate it.
    const size_t arity = HdGetComponentCount(_format);
    uint8_t *row = _workingPixels.data();
    for (size_t c = 0; c < arity; ++c) {
        if (ints) {
            const int v = c < n ? i[c] : 0;
            _StoreIntComponent(_format, row, c, v);
        } else {
            _StoreComponent(_format, row, c,
                            c < n ? f[c] : (c == 3 ? 1.0f : 0.0f));
        }
    }
    for (size_t filled = stride; filled < rowBytes;) {
        const size_t count = std::min(filled, rowBytes - filled);
        std::memcpy(row + filled, row, count);
        filled += count;
    }
    for (unsigned int y = 1; y < _height; ++y)
        std::memcpy(row + static_cast<size_t>(y) * rowBytes, row, rowBytes);
}

void PrismRenderBuffer::BeginFrame(VtValue const &value, bool clearWorking)
{
    std::unique_lock lock(_mutex);
    _ClearRefinement();
    // The denoised display belongs to the accumulation that ends here (a
    // texture streaming restart keeps the frame).
    const bool denoised = HasDenoisedPresentation(_frame);
    _denoisedPixels.reset(); _denoisedFrame.reset();
    if (denoised) _ImageChanged();
    // Cleared in parallel: on one thread a full-resolution accumulation
    // delays the first pass.
    tbb::this_task_arena::isolate([&] {
        tbb::parallel_for(tbb::blocked_range<size_t>(0, _accumulation.size(), size_t(1) << 17),
            [&](tbb::blocked_range<size_t> const &range) {
                std::fill(_accumulation.begin() + range.begin(), _accumulation.begin() + range.end(), 0.0f);
            });
        tbb::parallel_for(tbb::blocked_range<size_t>(0, _sampleCounts.size(), size_t(1) << 17),
            [&](tbb::blocked_range<size_t> const &range) {
                std::fill(_sampleCounts.begin() + range.begin(), _sampleCounts.begin() + range.end(), 0);
            });
    });
    // Every supported AOV overwrites every working pixel in the first full
    // pass.  Once a preview/complete frame exists, clearing that hidden image
    // on the UI thread is redundant and expensive at viewport resolutions.
    if (_hasPublished && !clearWorking) return;
    if (clearWorking && value.IsEmpty()) _ResolveDeferred(lock);
    if (clearWorking && value.IsEmpty() && _pixels)
        _workingPixels = *_pixels;
    else
        _FillWorking(value);
    if (!_hasPublished) {
        _pixels = std::make_shared<std::vector<uint8_t>>(_workingPixels);
        _ImageChanged();
    }
}

bool PrismRenderBuffer::NeedsInitialClear() const
{
    std::lock_guard lock(_mutex);
    return !_hasPublished && !_initialCleared && _width && _height;
}

bool PrismRenderBuffer::ApplyInitialClear(VtValue const &value)
{
    std::lock_guard lock(_mutex);
    if (_hasPublished || _initialCleared || !_width || !_height) return false;
    _initialCleared = true;
    // A binding without a clear value asks the delegate not to clear.
    if (value.IsEmpty()) return false;
    _FillWorking(value);
    _pixels = std::make_shared<std::vector<uint8_t>>(_workingPixels);
    _ImageChanged();
    return true;
}

void PrismRenderBuffer::PublishCleared(VtValue const &value)
{
    std::shared_ptr<std::vector<uint8_t>> previous;
    {
        std::lock_guard lock(_mutex);
        if (!_width || !_height || _format == HdFormatInvalid) return;
        _FillWorking(value);
        std::fill(_accumulation.begin(), _accumulation.end(), 0.0f);
        std::fill(_sampleCounts.begin(), _sampleCounts.end(), 0);
        // Mappers keep the pixels they pinned; the next Map sees these.
        previous = std::exchange(_pixels, std::make_shared<std::vector<uint8_t>>(_workingPixels));
        _deferred.reset();
        _frame.reset();
        _DropCardPublication();
        _isPreview.store(false);
        _ClearRefinement();
        _denoisedPixels.reset(); _denoisedFrame.reset();
        _hasPublished = true;
        _ImageChanged();
    }
}

void PrismRenderBuffer::Publish(Frame frame)
{
    const auto start = std::chrono::steady_clock::now();
    _isPreview.store(false);
    _PublishWorking(std::move(frame));
    _publishNanoseconds.fetch_add(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start).count()),
        std::memory_order_relaxed);
}

void PrismRenderBuffer::_PublishWorking(Frame frame)
{
    auto next = std::make_shared<std::vector<uint8_t>>(std::move(_workingPixels));
    const auto size = next->size();
    std::shared_ptr<std::vector<uint8_t>> previous;
    std::shared_ptr<const PresentationSnapshot> previousPresentation;
    {
        std::lock_guard lock(_mutex);
        // Under a denoise of the same accumulation, which stays on show, Map
        // returns the same bytes.
        const bool denoised = HasDenoisedPresentation(frame);
        previous = std::exchange(_pixels, std::move(next));
        // A deferred preview nobody read is replaced unmagnified.
        _deferred.reset();
        _frame = std::move(frame);
        _DropCardPublication();
        // Releasing a pass can free thousands of tile allocations. Retire
        // those outside the publication lock so a host Map never waits for
        // tile destruction while trying to display the completed image.
        previousPresentation = std::move(_presentationSnapshot);
        _ClearRefinement();
        _hasPublished = true;
        if (!denoised) _ImageChanged();
    }
    previousPresentation.reset();
    if (previous && previous.use_count() == 1)
        _workingPixels = std::move(*previous);
    else
        _workingPixels.resize(size);
    _workingPixels.resize(size);
}

PXR_NAMESPACE_CLOSE_SCOPE
