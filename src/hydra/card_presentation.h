#pragma once

// prism:hydra:gpuPresentation: a moving viewport's previews are copied into its textures on the
// graphics card (device/card_picture.h) where the viewport's task and the render thread both can.
// Off, or where they cannot, the previews go through host memory.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <string>
#include <utility>

namespace prism::hydra {

// Shared by PresentationInputTask, the render thread and the statistics.
class CardPresentation final {
public:
    // On, unless PRISM_HYDRA_GPU_PRESENTATION says 0, false, off or no.
    static bool Default()
    {
        const char *text = std::getenv("PRISM_HYDRA_GPU_PRESENTATION");
        std::string value(text ? text : "");
        std::transform(value.begin(), value.end(), value.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return value != "0" && value != "false" && value != "off" && value != "no";
    }
    // Turned on again after a failure, it tries once more.
    void Enable(bool on)
    {
        if (_enabled.exchange(on) || !on) return;
        _failed.store(false);
        _wrong.store(false);
    }
    bool Enabled() const { return _enabled.load(); }
    bool Usable() const { return _enabled.load() && !_failed.load() && !_wrong.load(); }

    // Viewport tasks that can import pictures.
    void AddViewport(int count) { _viewports.fetch_add(count); }
    // A viewport cannot import pictures, or an import failed: host memory from now on.
    void Fail(std::string reason)
    {
        std::lock_guard lock(_mutex);
        _reason = std::move(reason);
        _failed.store(true);
    }
    // The driver does not copy pictures as they are: host memory in every viewport of the program.
    void Reject(std::string reason)
    {
        Fail(std::move(reason));
        _wrong.store(true);
    }
    // A host maps the previews: reading them back from the card each time costs more than
    // publishing them in host memory, as the next ones are.
    void HostRead() { _hostReads.store(kMappedPreviews); }
    // Whether the next preview may stay on the card. Render thread.
    bool NextPreview()
    {
        if (!Usable() || _viewports.load() == 0) return false;
        int left = _hostReads.load();
        if (left > 0) _hostReads.compare_exchange_strong(left, left - 1);
        return left <= 0;
    }
    // Why the last preview went through host memory; empty when it did not.
    std::string Fallback() const
    {
        if (!_enabled.load()) return {};
        std::lock_guard lock(_mutex);
        if (_failed.load()) return _reason;
        if (_wrong.load()) return "the graphics driver does not copy previews as they are";
        if (_viewports.load() == 0) return "no viewport task of PrismRT has drawn";
        if (_hostReads.load() > 0) return "the host reads the previews";
        if (_onCard.load()) return {};
        return _refusal.empty() ? "the render device or an output needs host memory" : _refusal;
    }
    // Where the preview published last lies, and why the render device refused to keep it.
    void NotePreview(bool onCard, std::string refusal = {})
    {
        {
            std::lock_guard lock(_mutex);
            _refusal = std::move(refusal);
        }
        _onCard.store(onCard);
        if (onCard) published.fetch_add(1, std::memory_order_relaxed);
    }
    const char *Path() const { return _onCard.load() ? "gpu" : "host"; }

    std::atomic<uint64_t> published{0}; // previews that stayed on the card
    std::atomic<uint64_t> drawn{0};     // copied into a viewport's textures there

private:
    static constexpr int kMappedPreviews = 120;
    std::atomic<bool> _enabled{Default()};
    std::atomic<bool> _failed{false};
    static inline std::atomic<bool> _wrong{false};
    std::atomic<bool> _onCard{false};
    std::atomic<int> _viewports{0};
    std::atomic<int> _hostReads{0};
    mutable std::mutex _mutex;
    std::string _reason, _refusal;
};

} // namespace prism::hydra
