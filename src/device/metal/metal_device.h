#pragma once

#include "device/gpu/gpu_device.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

namespace prism::device {

// Metal render device: the shared integrator in HLSL, compiled with DXC to
// SPIR-V and SPIRV-Cross to MSL (or, where the build enables it, to DXIL and
// Metal shader converter), tracing with hardware ray tracing (inline ray
// queries). Geometric outputs (primary AOVs, picking) use the CPU scene.
class MetalDevice final : public gpu::GpuRenderDevice {
public:
    // Null (with a reason) if no Metal GPU with ray tracing is available.
    // `cpu` renders the scenes this device cannot.
    static std::unique_ptr<MetalDevice> Create(std::unique_ptr<RenderDevice> cpu, std::string* reason);
    ~MetalDevice() override;

    DeviceInfo Info() const override;
    void SceneChanged(SceneManager& scene) override;
    std::vector<float> RenderImage(SceneManager& scene, ImageRequest const& request) override;
    void RenderPass(SceneManager& scene, PassRequest const& request) override;
    bool KeepsPreviews() const override;
    bool TrimPreviews(std::chrono::milliseconds unused) override;
    bool RenderPreview(SceneManager& scene, PreviewRequest const& request) override;
    void Prepare(SceneManager& scene) override;
    void PrepareAhead(SceneManager& scene) override;
    bool SettleTextures(SceneManager& scene, PassRequest const& request) override;
    void CancelPreparation() override;
    AccelerationStats Acceleration() const override;
    void RequireDevice() override { m_required = true; }
    std::string CpuFallbackReason() const override
    {
        std::lock_guard lock(m_cpuReasonMutex);
        return m_cpuReason;
    }
    // OIDN's Metal device on this device's queue when OIDN has one
    // (PRISM_HAS_METAL_OIDN, docs/denoising.md), else OIDN's CPU device on
    // host copies.
    std::shared_ptr<Denoiser> CreateDenoiser(std::string* error = nullptr) override;
    // The filtered preview's filter on the GPU (metal_preview_filter.h).
    bool FilterPreview(PreviewFilterRequest const& request) override;
    prism::material::DeviceMaterialCaps const* MaterialCaps() const override;
    // MDL programs.
    static prism::material::DeviceMaterialCaps ExpectedMaterialCaps();

    struct Impl;

protected:
    bool PrepareScene(SceneManager& scene, std::string* error) override;
    bool SetInstant(SceneManager& scene, std::shared_ptr<const prism::motion::Layer> const& layer, double time,
                    std::string* error) override;
    gpu::GpuSceneData const& Data() const override;
    bool SetCausticAim(std::vector<float4> const& targets, std::string* error) override;
    uint32_t MdlTextureCount() const override;
    void* RenderBuffer(int slot, size_t bytes) override;
    uint64_t MaxBufferBytes() const override;
    bool PrepareLightAovs(std::string* error) override;
    bool ExpectLightAovs() override;
    bool Dispatch(GpuFrame const& frame, uint32_t threads, double* gpuSeconds,
                  std::string* error) override;
    const char* LogPrefix() const override { return "PrismRT Metal: "; }
    bool Unusable() const override;
    bool BeginCardPreview(PreviewRequest const& request, std::string* error) override;
    bool FinishCardPreview(PreviewRequest const& request, std::string* error) override;
    bool DenoiseAccumulation(ImageRequest const& request, std::vector<int> const& samples) override;

private:
    MetalDevice(std::unique_ptr<Impl> impl, std::unique_ptr<RenderDevice> cpu);
    // Prepares the scene; on failure reports it (once per reason) and
    // returns true: the scene is then rendered by m_cpu.
    bool RendersOnCpu(SceneManager& scene);
    // After GPU work that lost the device (it was not lost before: `lostBefore`):
    // true when the work is to be done again with m_cpu (the fallback is
    // reported once, by RendersOnCpu); false when the device was asked for
    // (RequireDevice) or the device is not lost, and the GPU work's result stands.
    bool LostDuringWork(SceneManager& scene, bool lostBefore);

    std::unique_ptr<Impl> m_impl;
    std::unique_ptr<RenderDevice> m_cpu;
    std::string m_cpuReason; // the failure last reported
    // Guards m_cpuReason for CpuFallbackReason, which does not wait for a render.
    mutable std::mutex m_cpuReasonMutex;
    // Whether the last scene prepared falls back to m_cpu: read without
    // m_renderMutex (PrepareAhead), unlike m_cpuReason.
    std::atomic<bool> m_onCpu{false};
    bool m_required = false; // RequireDevice: such a failure is an error
};

} // namespace prism::device
