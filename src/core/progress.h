#pragma once

// Progress and status model for work that happens before (and between)
// rendered frames: scene conversion, material compilation, texture
// preparation, GPU kernel compilation and upload. Hosts poll it from their UI
// thread about ten times a second, so reads and updates never touch the
// renderer's own locks: phase state is atomic, and the few strings (detail
// text, device name, error) sit behind this object's private mutex, which is
// only held to copy a short string.
//
// Several phases can be active at once (textures prepare while materials
// compile; a kernel compile nests inside the GPU upload). Read() reports them
// all and names the primary one, the latest stage of the pipeline that is
// still running. Updates are atomic increments. Each renderer owns its model
// (RendererContext::progress) and hands it to its services and devices;
// instrumented code without one at hand uses the free functions in
// prism::progress, which report to the model bound to the calling thread
// (progress::Bind) and do nothing without one.

#include "internal_export.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

namespace prism {

enum class Phase : uint8_t {
    Device,     // creating the render device
    Loading,    // capturing and converting the scene (meshes)
    Materials,  // converting and compiling materials (MaterialX -> MDL -> native)
    Textures,   // preparing textures
    Kernel,     // compiling the GPU kernel
    Upload,     // uploading buffers, images and acceleration structures
    Rendering,  // the device is ready and traces samples
    Count
};

inline const char* PhaseName(Phase phase)
{
    switch (phase) {
    case Phase::Device: return "device";
    case Phase::Loading: return "loading";
    case Phase::Materials: return "materials";
    case Phase::Textures: return "textures";
    case Phase::Kernel: return "kernel";
    case Phase::Upload: return "upload";
    case Phase::Rendering: return "rendering";
    case Phase::Count: break;
    }
    return "idle";
}

class Progress {
public:
    static constexpr size_t kPhases = size_t(Phase::Count);

    struct PhaseState {
        bool active = false;
        uint64_t done = 0;
        uint64_t total = 0;
        double seconds = 0.0;   // since the phase began (while active)
        std::string detail;
    };
    struct Snapshot {
        // The reported phase: "idle", a PhaseName(), or "error".
        std::string phase = "idle";
        double phaseSeconds = 0.0;
        std::string detail;      // detail of the primary phase
        std::string device;
        std::string error;
        // GPU shader or pipeline failures (NoteGpuShaderFailure): how many,
        // and the latest one's message.
        uint64_t gpuShaderFailures = 0;
        std::string gpuShaderFailure;
        std::array<PhaseState, kPhases> phases;
    };

    Progress() = default;
    Progress(const Progress&) = delete;
    Progress& operator=(const Progress&) = delete;

    // The model bound to the calling thread (progress::Bind), or null. The
    // binding is one thread-local in the core library (src/core/module_state.cpp),
    // shared by every module of the process.
    PRISM_INTERNAL_API static Progress* Current();
    // Binds `model` to the calling thread and returns the previous binding.
    PRISM_INTERNAL_API static Progress* Exchange(Progress* model);

    // Starts a phase with fresh counters. Beginning an active phase keeps it.
    void Begin(Phase phase)
    {
        Slot& slot = m_slots[size_t(phase)];
        if (slot.active.load(std::memory_order_acquire)) return;
        slot.done.store(0, std::memory_order_relaxed);
        slot.total.store(0, std::memory_order_relaxed);
        slot.startNs.store(NowNs(), std::memory_order_relaxed);
        { std::lock_guard lock(m_mutex); slot.detail.clear(); }
        slot.active.store(true, std::memory_order_release);
    }
    // Ends a phase; its counters stay readable.
    void End(Phase phase) { m_slots[size_t(phase)].active.store(false, std::memory_order_release); }
    // Counted activity for work that overlaps (background GPU compiles and
    // uploads during the material phase, then the scene's own): the phase
    // begins with the first holder and ends with the last.
    void Hold(Phase phase)
    {
        if (m_slots[size_t(phase)].holders.fetch_add(1, std::memory_order_acq_rel) == 0) Begin(phase);
    }
    void Release(Phase phase)
    {
        if (m_slots[size_t(phase)].holders.fetch_sub(1, std::memory_order_acq_rel) == 1) End(phase);
    }
    void SetActive(Phase phase, bool active) { active ? Begin(phase) : End(phase); }
    bool IsActive(Phase phase) const { return m_slots[size_t(phase)].active.load(std::memory_order_acquire); }

    // Sets the total and restarts the count of the phase's current stage.
    void SetTotal(Phase phase, uint64_t total)
    {
        Slot& slot = m_slots[size_t(phase)];
        slot.done.store(0, std::memory_order_relaxed);
        slot.total.store(total, std::memory_order_relaxed);
    }
    void AddTotal(Phase phase, uint64_t n) { m_slots[size_t(phase)].total.fetch_add(n, std::memory_order_relaxed); }
    void Add(Phase phase, uint64_t n = 1) { m_slots[size_t(phase)].done.fetch_add(n, std::memory_order_relaxed); }

    void SetDetail(Phase phase, std::string_view text)
    {
        std::lock_guard lock(m_mutex);
        m_slots[size_t(phase)].detail.assign(text);
    }
    // The active render device, for example "vulkan: <GPU name>",
    // "cpu" or "cpu (Vulkan fallback: kernel too large)".
    void SetDevice(std::string_view text)
    {
        std::lock_guard lock(m_mutex);
        if (m_device != text) m_device.assign(text);
    }
    // A failure the host should show instead of a phase; empty clears it.
    void SetError(std::string_view text)
    {
        std::lock_guard lock(m_mutex);
        m_error.assign(text);
    }
    // A GPU shader or pipeline that failed to compile or be created
    // (device/gpu/shader_failure.h): counted, the latest message kept for
    // hosts to show. It stays until the renderer goes.
    void NoteGpuShaderFailure(std::string_view text)
    {
        std::lock_guard lock(m_mutex);
        ++m_gpuShaderFailures;
        m_gpuShaderFailure.assign(text);
    }

    Snapshot Read() const
    {
        Snapshot out;
        const int64_t now = NowNs();
        {
            std::lock_guard lock(m_mutex);
            out.device = m_device;
            out.error = m_error;
            out.gpuShaderFailures = m_gpuShaderFailures;
            out.gpuShaderFailure = m_gpuShaderFailure;
            for (size_t i = 0; i < kPhases; ++i) out.phases[i].detail = m_slots[i].detail;
        }
        // What the scene waits on takes precedence: material compilation
        // (and the textures it prepares) while it runs, since GPU kernel
        // compiles and uploads that start meanwhile cannot finish before it;
        // then the later stages of the pipeline (the kernel compile nests
        // inside the upload).
        constexpr Phase order[] = {Phase::Materials, Phase::Textures, Phase::Kernel, Phase::Upload,
                                   Phase::Loading, Phase::Device, Phase::Rendering};
        for (size_t i = 0; i < kPhases; ++i) {
            Slot const& slot = m_slots[i];
            PhaseState& state = out.phases[i];
            state.active = slot.active.load(std::memory_order_acquire);
            state.done = slot.done.load(std::memory_order_relaxed);
            state.total = slot.total.load(std::memory_order_relaxed);
            if (state.active)
                state.seconds = double(now - slot.startNs.load(std::memory_order_relaxed)) * 1e-9;
        }
        for (Phase phase : order) {
            PhaseState const& state = out.phases[size_t(phase)];
            if (!state.active) continue;
            out.phase = PhaseName(phase);
            out.phaseSeconds = state.seconds;
            out.detail = state.detail;
            break;
        }
        if (!out.error.empty()) out.phase = "error";
        return out;
    }

private:
    struct Slot {
        std::atomic<bool> active{false};
        std::atomic<uint64_t> done{0};
        std::atomic<uint64_t> total{0};
        std::atomic<int64_t> startNs{0};
        std::atomic<int> holders{0};
        std::string detail; // guarded by m_mutex
    };
    static int64_t NowNs()
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    std::array<Slot, kPhases> m_slots;
    mutable std::mutex m_mutex;
    std::string m_device;
    std::string m_error;
    uint64_t m_gpuShaderFailures = 0;
    std::string m_gpuShaderFailure;
};

// Binds a model to the calling thread for a scope (progress::Bind).
class ProgressBinding {
public:
    explicit ProgressBinding(Progress* model) : m_previous(Progress::Exchange(model)) {}
    ~ProgressBinding() { Progress::Exchange(m_previous); }
    ProgressBinding(const ProgressBinding&) = delete;
    ProgressBinding& operator=(const ProgressBinding&) = delete;
private:
    Progress* m_previous;
};

// One-line hooks for instrumented code. They do nothing without a model bound
// to the calling thread and never allocate, except for detail text.
namespace progress {

using Bind = ProgressBinding;

inline void Begin(Phase p) { if (auto* m = Progress::Current()) m->Begin(p); }
inline void End(Phase p) { if (auto* m = Progress::Current()) m->End(p); }
inline void SetTotal(Phase p, uint64_t n) { if (auto* m = Progress::Current()) m->SetTotal(p, n); }
inline void AddTotal(Phase p, uint64_t n) { if (auto* m = Progress::Current()) m->AddTotal(p, n); }
inline void Add(Phase p, uint64_t n = 1) { if (auto* m = Progress::Current()) m->Add(p, n); }
inline void Detail(Phase p, std::string_view text) { if (auto* m = Progress::Current()) m->SetDetail(p, text); }
inline void Device(std::string_view text) { if (auto* m = Progress::Current()) m->SetDevice(text); }

// Keeps a phase active for a scope (counted: overlapping scopes of one phase
// end it with the last), of `model` or of the model bound to the thread.
class Scope {
public:
    explicit Scope(Phase p) : Scope(Progress::Current(), p) {}
    Scope(Progress* model, Phase p) : m_phase(p), m_model(model) { if (m_model) m_model->Hold(p); }
    ~Scope() { if (m_model) m_model->Release(m_phase); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
private:
    Phase m_phase;
    Progress* m_model;
};

} // namespace progress
} // namespace prism
