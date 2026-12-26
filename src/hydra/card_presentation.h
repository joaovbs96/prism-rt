#pragma once

// prism:hydra:presentation: how a moving viewport's previews reach its textures. "map" copies
// them through host memory; "auto" copies them on the graphics card (device/card_picture.h) when
// the viewport's task and the render thread both can, and falls back to "map".

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <string>
#include <string_view>

namespace prism::hydra {

// Shared by PresentationInputTask, the render thread and the statistics.
class CardPresentation final {
public:
    static const char *DefaultMode()
    {
        const char *value = std::getenv("PRISM_HYDRA_PRESENTATION");
        return value && std::string_view(value) == "auto" ? "auto" : "map";
    }
    void SetMode(std::string_view mode)
    {
        if (mode == "auto" || mode == "map") _automatic.store(mode == "auto");
    }
    const char *Mode() const { return _automatic.load() ? "auto" : "map"; }
    bool Automatic() const { return _automatic.load() && !_failed.load(); }

    // Viewport tasks that can import pictures.
    void AddViewport(int count) { _viewports.fetch_add(count); }
    // A viewport cannot import pictures, or an import failed: "map" from now on.
    void Fail(std::string reason)
    {
        std::lock_guard lock(_mutex);
        _reason = std::move(reason);
        _failed.store(true);
    }
    // A host maps the previews: reading them back from the card each time costs more than
    // publishing them in host memory, as the next ones are.
    void HostRead() { _hostReads.store(kMappedPreviews); }
    // Whether the next preview may stay on the card. Render thread.
    bool NextPreview()
    {
        if (!Automatic() || _viewports.load() == 0) return false;
        int left = _hostReads.load();
        if (left > 0) _hostReads.compare_exchange_strong(left, left - 1);
        return left <= 0;
    }
    // Why the last preview went through host memory; empty when it did not.
    std::string Fallback() const
    {
        if (!_automatic.load()) return {};
        std::lock_guard lock(_mutex);
        if (_failed.load()) return _reason;
        if (_viewports.load() == 0) return "no viewport task of PrismRT has drawn";
        if (_hostReads.load() > 0) return "the host reads the previews";
        return _onCard.load() ? "" : "the render device or an output needs host memory";
    }
    // Where the preview published last lies.
    void NotePreview(bool onCard)
    {
        _onCard.store(onCard);
        if (onCard) published.fetch_add(1, std::memory_order_relaxed);
    }
    const char *Path() const { return _onCard.load() ? "card" : "map"; }

    std::atomic<uint64_t> published{0}; // previews that stayed on the card
    std::atomic<uint64_t> drawn{0};     // copied into a viewport's textures there

private:
    static constexpr int kMappedPreviews = 120;
    std::atomic<bool> _automatic{std::string_view(DefaultMode()) == "auto"};
    std::atomic<bool> _failed{false};
    std::atomic<bool> _onCard{false};
    std::atomic<int> _viewports{0};
    std::atomic<int> _hostReads{0};
    mutable std::mutex _mutex;
    std::string _reason;
};

} // namespace prism::hydra
