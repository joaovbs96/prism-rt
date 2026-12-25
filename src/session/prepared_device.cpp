#include "prepared_device.h"

#include "core/exit_guard.h"
#include "core/load_profile.h"
#include "device/device_teardown.h"
#include "material/program/program_events.h"

#include <chrono>
#include <utility>

namespace prism::detail {

std::future<CreatedDevice> StartDeviceCreation(std::shared_ptr<RendererContext> context,
                                               device::DevicePreference preference, bool reportPhase)
{
    // Classes compiled while a GPU device is created are translated early
    // and kept for it (ProgramEvents::Hold): it subscribes only at the end.
    std::shared_ptr<void> programHold;
    if (preference != device::DevicePreference::Cpu) programHold = material::ProgramEvents::Hold(context->programEvents());
    return std::async(std::launch::async, [preference, reportPhase, context = std::move(context),
                                           programHold = std::move(programHold),
                                           work = exit_guard::Work(exit_guard::Hosted())]() mutable {
        const exit_guard::Work running = std::move(work);
        logging::Bind logBinding(&context->logger());
        progress::Bind progressBinding(&context->progress());
        load_profile::Scope profile("device.create");
        CreatedDevice created;
        created.device = device::CreateDevice(preference, context->deviceOptions(), &created.note);
        programHold.reset();
        if (reportPhase) context->progress().End(Phase::Device);
        return created;
    });
}

void ReleaseDeviceCreation(std::future<CreatedDevice> creation, bool cancel)
{
    if (!creation.valid()) return;
    auto finish = [cancel](std::future<CreatedDevice>& job) {
        try {
            // Dropping the device destroys it: its own background compiles
            // (raygen prediction, callables) end first when cancelled.
            auto created = job.get();
            if (created.device && cancel) created.device->CancelPreparation();
        } catch (...) {}
    };
    if (creation.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        finish(creation);
        return;
    }
    // A teardown (device_teardown.h): the exit of a front end waits for it,
    // and the device it drops hands its own destruction to another one.
    auto job = std::make_shared<std::future<CreatedDevice>>(std::move(creation));
    // A process that exits meanwhile waits for it before any exit handler
    // runs (exit_guard.h): the creation runs in the Vulkan loader and driver,
    // which use libraries (EGL) whose exit handlers free what they use.
    exit_guard::Arm();
    auto work = std::make_shared<exit_guard::Work>();
    device::RunTeardown([job, finish, work](std::function<void()> const& memoryReleased) mutable {
        // It holds no device memory yet, and the creation itself waits until
        // running teardowns released theirs: never wait for this one.
        memoryReleased();
        finish(*job);
        work.reset();
    }, "device.create.abandoned");
}

PreparedDevice::~PreparedDevice() { ReleaseDeviceCreation(std::move(m_creation), true); }

void PreparedDevice::prepare(std::shared_ptr<RendererContext> const& context, device::DevicePreference preference,
                             RenderSettings const& settings)
{
    // Before the scene loads its textures and compiles its materials.
    device::RequestTextureCopiesFor(preference);
    if (auto const& signal = context->varyingEmitters())
        signal->NoteSettings({settings.honorDoubleSided, settings.textureStreaming, settings.nee.mnee != MneeMode::Off,
                              settings.transparentGlass && !settings.domeCameraVisibility});
    std::lock_guard lock(m_mutex);
    if (m_creation.valid() && m_preference == preference) return;
    ReleaseDeviceCreation(std::move(m_creation), true);
    m_preference = preference;
    if (preference != device::DevicePreference::Cpu) m_creation = StartDeviceCreation(context, preference);
}

std::optional<CreatedDevice> PreparedDevice::take(device::DevicePreference preference)
{
    std::future<CreatedDevice> creation;
    {
        std::lock_guard lock(m_mutex);
        if (!m_creation.valid() || m_preference != preference) return std::nullopt;
        creation = std::move(m_creation);
    }
    return creation.get();
}

} // namespace prism::detail
