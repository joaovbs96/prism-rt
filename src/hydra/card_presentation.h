#pragma once

// prism:hydra:gpuPresentation: a moving viewport's previews are copied into its textures on the
// graphics card (device/card_picture.h) where the viewport's task and the render thread both can.
// Off, or where they cannot, the previews go through host memory.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace prism::hydra {

// Whether a host that keeps its own Hydra tasks reads so many of the previews' colours that they had
// better go through host memory: a read costs a wait for the card. A preview that was read counts 2,
// one that was not takes 1 off. Up to one read among three previews the score stays low.
class CardReadScore final {
public:
    static constexpr int kToHost = 6, kMost = 8;
    // The newest preview was read, however often.
    void Read() { _read = true; }
    // A preview follows the newest one.
    void Next()
    {
        _score = std::clamp(_score + (std::exchange(_read, false) ? 2 : -1), 0, kMost);
        if (_score >= kToHost) _host = true;
        else if (_score == 0) _host = false;
    }
    bool Host() const { return _host; }

private:
    int _score = 0;
    bool _read = false, _host = false;
};

// Shared by the tasks and render buffers that show previews, the render thread and the statistics.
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
        std::lock_guard lock(_mutex);
        _score = {};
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
    // Why the render device never keeps a picture on the card, which is named before any other reason;
    // empty when it can.
    void SetDeviceReason(std::string reason)
    {
        std::lock_guard lock(_mutex);
        _device = std::move(reason);
    }
    // The tasks that drew last: the host's own (StockCardOutput), or PrismRT's.
    void SetStock(bool stock) { _stock.store(stock); }
    bool Stock() const { return _stock.load(); }
    // A host maps the previews: reading them back from the card each time costs more than
    // publishing them in host memory, as the next ones are.
    void HostRead()
    {
        if (!_stock.load()) return _hostReads.store(kMappedPreviews);
        std::lock_guard lock(_mutex);
        _score.Read();
    }
    // Whether the next preview may stay on the card. Render thread.
    bool NextPreview()
    {
        if (!Usable() || _viewports.load() == 0) return false;
        if (_stock.load()) {
            std::lock_guard lock(_mutex);
            return !_score.Host();
        }
        int left = _hostReads.load();
        if (left > 0) _hostReads.compare_exchange_strong(left, left - 1);
        return left <= 0;
    }
    // Why the last preview went through host memory; empty when it did not.
    std::string Fallback() const
    {
        if (!_enabled.load()) return {};
        std::lock_guard lock(_mutex);
        if (!_device.empty() && !_onCard.load()) return _device;
        if (_failed.load()) return _reason;
        if (_wrong.load()) return "the graphics driver does not copy previews as they are";
        if (_viewports.load() == 0) return _notNow.empty() ? "no viewport that takes them has drawn" : _notNow;
        if (_stock.load() ? _score.Host() : _hostReads.load() > 0) return "the host reads the previews";
        if (_onCard.load()) return {};
        return _refusal.empty() ? "the render device or an output needs host memory" : _refusal;
    }
    // Where the preview published last lies, and why the render device refused to keep it.
    void NotePreview(bool onCard, std::string refusal = {})
    {
        {
            std::lock_guard lock(_mutex);
            _refusal = std::move(refusal);
            if (_stock.load()) _score.Next();
        }
        _renderThread.store(std::this_thread::get_id());
        _onCard.store(onCard);
        if (onCard) published.fetch_add(1, std::memory_order_relaxed);
    }
    const char *Path() const { return _onCard.load() ? "gpu" : "host"; }
    bool OnRenderThread() const { return _renderThread.load() == std::this_thread::get_id(); }
    uint64_t NextSerial() { return _serial.fetch_add(1) + 1; }

    // The answers to a host that asks a render buffer for its texture (HdRenderBuffer::GetResource).
    void StockAnswered()
    {
        std::lock_guard lock(_mutex);
        ++_stockAnswers;
        _notNow.clear();
    }
    // The host maps and uploads instead. `notNow`: this viewport takes no previews for the time being.
    void StockEmpty(std::string const &reason, bool notNow)
    {
        std::lock_guard lock(_mutex);
        ++_stockEmpty[_device.empty() || !_enabled.load() ? reason : _device];
        _notNow = notNow ? reason : std::string();
    }
    uint64_t StockAnswers() const
    {
        std::lock_guard lock(_mutex);
        return _stockAnswers;
    }
    std::map<std::string, uint64_t> StockEmptyAnswers() const
    {
        std::lock_guard lock(_mutex);
        return _stockEmpty;
    }

    std::atomic<uint64_t> published{0}; // previews that stayed on the card
    std::atomic<uint64_t> drawn{0};     // copied into a viewport's textures there
    std::atomic<uint64_t> read{0};      // outputs that waited for a copy to host memory
    std::atomic<uint64_t> stockDraws{0}; // working copies drawn for a host's own tasks

private:
    static constexpr int kMappedPreviews = 120;
    std::atomic<bool> _enabled{Default()};
    std::atomic<bool> _failed{false};
    static inline std::atomic<bool> _wrong{false};
    std::atomic<bool> _onCard{false};
    std::atomic<int> _viewports{0};
    std::atomic<int> _hostReads{0};
    std::atomic<bool> _stock{false};
    std::atomic<uint64_t> _serial{0};
    std::atomic<std::thread::id> _renderThread{};
    mutable std::mutex _mutex;
    CardReadScore _score;
    std::string _reason, _refusal, _notNow, _device;
    uint64_t _stockAnswers = 0;
    std::map<std::string, uint64_t> _stockEmpty;
};

} // namespace prism::hydra
