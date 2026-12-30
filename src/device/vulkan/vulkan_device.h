#pragma once

#include "core/internal_export.h"
#include "device/cpu/cpu_device.h"
#include "device/gpu/gpu_device.h"
#include "device/gpu/kernel_features.h"
#include "material/program/material_program.h"

#include <atomic>
#include <iosfwd>
#include <memory>
#include <mutex>
#include <string>

namespace prism::device {

// Vulkan render device: the shared integrator in HLSL, compiled to SPIR-V
// with DXC, tracing with VK_KHR_ray_query. Mirrors the Metal device;
// only resource creation and dispatch differ. Geometric outputs (primary
// AOVs, picking) use the CPU scene. A scene the device cannot prepare (its
// kernel fails to compile, its resources do not fit) renders on the CPU
// device until it changes, with the reason printed once.
class VulkanDevice final : public gpu::GpuRenderDevice {
public:
    // Null (with a reason) unless a device supports ray queries.
    // `options`: the initial texture budget and the renderer's texture service.
    static std::unique_ptr<VulkanDevice> Create(DeviceResources const& options, std::string* reason);
    ~VulkanDevice() override;

    DeviceInfo Info() const override;
    void SceneChanged(SceneManager& scene) override;
    std::vector<float> RenderImage(SceneManager& scene, ImageRequest const& request) override;
    void RequireDevice() override { m_required = true; }
    std::string CpuFallbackReason() const override
    {
        std::lock_guard lock(m_cpuReasonMutex);
        return m_cpuReason;
    }
    void RenderPass(SceneManager& scene, PassRequest const& request) override;
    bool RenderPreview(SceneManager& scene, PreviewRequest const& request) override;
    bool KeepsPreviews() const override;
    bool TrimPreviews(std::chrono::milliseconds unused) override;
    void Prepare(SceneManager& scene) override;
    bool AllowInterimLayout(bool allow) override;
    void CancelPreparation() override;
    bool AccumulationOutdated(SceneManager& scene) override;
    bool SettleTextures(SceneManager& scene, PassRequest const& request) override;
    TextureStreamingStats TextureStreaming() const override;
    AccelerationStats Acceleration() const override;
    prism::material::PlanCounts MaterialPlan() const override;
    // vk_oidn on this GPU when it can run there (docs/denoising.md),
    // otherwise OIDN's CPU device on host copies.
    std::shared_ptr<Denoiser> CreateDenoiser(std::string* error = nullptr) override;
    // On this GPU when it has 64-bit integers
    // (shaders/gpu/vulkan/preview_filter.hlsl).
    bool FilterPreview(PreviewFilterRequest const& request) override;
    prism::material::DeviceMaterialCaps const* MaterialCaps() const override;
    // The caps every Vulkan device of this build has.
    static prism::material::DeviceMaterialCaps ExpectedMaterialCaps();

    struct Impl;

protected:
    void BeginWork(uint32_t mode, int sample) override;
    bool StreamsTextures() const override;
    bool SettleResidency() override;
    void FullFeedback(bool full) override;
    void KeepFeedback() override;
    void HoldResidency(int sample) override;
    bool PrepareScene(SceneManager& scene, std::string* error) override;
    bool SetInstant(SceneManager& scene, std::shared_ptr<const prism::motion::Layer> const& layer, double time,
                    std::string* error) override;
    gpu::GpuSceneData const& Data() const override;
    bool SetCausticAim(std::vector<float4> const& targets, std::string* error) override;
    uint32_t MdlTextureCount() const override;
    void* RenderBuffer(int slot, size_t bytes) override;
    bool DownloadRenderBuffer(int slot, std::vector<gpu::ByteRange> const& ranges, std::string* error) override;
    bool UploadRenderBuffer(int slot, std::vector<gpu::ByteRange> const& ranges, std::string* error) override;
    bool ClearRenderBuffer(int slot, size_t bytes, std::string* error) override;
    uint64_t MaxBufferBytes() const override;
    bool BeginCardPreview(PreviewRequest const& request, std::string* error) override;
    bool FinishCardPreview(PreviewRequest const& request, std::string* error) override;
    void EndCardPreview() override;
    bool PrepareLightAovs(std::string* error) override;
    bool ExpectLightAovs() override;
    bool LightAovsPending() const override;
    bool GuidesOnlyAovs() const override;
    void BeginCostProfile(uint32_t pixels) override;
    void EndCostProfile(unsigned width, unsigned height) override;
    bool Dispatch(GpuFrame const& frame, uint32_t threads, double* gpuSeconds,
                  std::string* error) override;
    bool PersistentThreads() const override;
    bool SampleBatches() const override;
    int ChunksInFlight() const override;
    bool BeginChunks(size_t entries, std::string* error) override;
    bool SubmitChunk(GpuFrame const& frame, uint32_t const* list, uint32_t count, size_t offset,
                     std::string* error) override;
    bool WaitChunk(double* gpuSeconds, std::string* error) override;
    const char* LogPrefix() const override { return "PrismRT Vulkan: "; }
    bool Unusable() const override;
    bool DenoiseAccumulation(ImageRequest const& request, std::vector<int> const& samples) override;

private:
    explicit VulkanDevice(std::unique_ptr<Impl> impl);
    // Before a pass: the kernel compiled in the background, if ready, replaces the interim callables.
    void TakeBackgroundKernel();
    // Prepares the scene; on failure reports it (once per reason) and
    // returns true: the scene is then rendered by m_cpu.
    bool RendersOnCpu(SceneManager& scene);
    // After GPU work that lost the device (it was not lost before: `lostBefore`):
    // true when the work is to be done again with m_cpu (the fallback is
    // reported once, by RendersOnCpu); false when the device was asked for
    // (RequireDevice) or the device is not lost, and the GPU work's result stands.
    bool LostDuringWork(SceneManager& scene, bool lostBefore);

    std::unique_ptr<Impl> m_impl;
    CpuDevice m_cpu;
    std::string m_cpuReason; // the failure last reported
    // Guards m_cpuReason for CpuFallbackReason, which does not wait for a render.
    mutable std::mutex m_cpuReasonMutex;
    bool m_required = false; // RequireDevice: such a failure is an error
};

// The compute kernel's HLSL source for the given MDL code (also for the
// build's shader check): with lightAovs the light AOV variant, the kernel
// features compiled in, the cost profile variant, and the code's form.
PRISM_INTERNAL_API bool AssembleVulkanKernel(std::string const& mdlCode, std::string* source, std::string* error,
                                             bool lightAovs = false, uint64_t kernelFeatures = gpu::kAllKernelFeatures,
                                             bool costProfile = false,
                                             prism::material::ProgramForm form =
                                                 prism::material::ProgramForm::HlslSource);

// The Vulkan kernel for the given MDL code, as SPIR-V (exposed for the shader compile test).
// With lightAovs, the variant that also writes the light AOVs (PRISM_LIGHT_AOVS);
// kernelFeatures: the kernel features compiled in (gpu/kernel_features.h).
PRISM_INTERNAL_API bool CompileVulkanKernel(std::string const& mdlCode, std::vector<uint32_t>* spirv, std::string* error,
                         uint32_t programCount = 0, bool lightAovs = false,
                         std::atomic<bool> const* cancel = nullptr, uint64_t kernelFeatures = gpu::kAllKernelFeatures,
                         prism::material::ProgramForm form = prism::material::ProgramForm::HlslSource);

// Diagnostics without a Vulkan device: the GPU programs of the scene's materials and their SPIR-V sizes.
void ReportVulkanPrograms(SceneManager& scene, std::ostream& out,
                          prism::VaryingEmitterSignal const* varyingEmitters = nullptr);

} // namespace prism::device
