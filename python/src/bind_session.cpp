// prismrt._prism: render settings, session options, Pick, SessionStatus and
// Session.
#include "bindings.h"

namespace prism::python {

namespace {

std::vector<Aov> AovsFrom(nb::handle value)
{
    std::vector<Aov> aovs;
    if (nb::isinstance<nb::str>(value)) {
        aovs.push_back(EnumFrom<Aov>(value, "aovs"));
        return aovs;
    }
    for (nb::handle item : nb::borrow<nb::sequence>(value)) aovs.push_back(EnumFrom<Aov>(item, "aovs"));
    return aovs;
}

} // namespace

void BindSessionSettings(nb::module_& m)
{
    // ── Render settings and session options
    Struct<NeeSettings>(m, "NeeSettings")
        .rw("probability_min", &NeeSettings::probabilityMin)
        .rw("from_depth", &NeeSettings::fromDepth)
        .rw("spatial_lights", &NeeSettings::spatialLights)
        .rw("all_lights", &NeeSettings::allLights)
        .rw("medium_guiding", &NeeSettings::mediumGuiding)
        .rw("emissive_sphere_nee", &NeeSettings::emissiveSphereNee)
        .rw("separate_dome", &NeeSettings::separateDome)
        .rw("roulette_mode", &NeeSettings::rouletteMode)
        .rw("sobol_groups", &NeeSettings::sobolGroups)
        .rw("dome_folding", &NeeSettings::domeFolding)
        .en("mnee", &NeeSettings::mnee)
        .en("caustic_pass", &NeeSettings::causticPass)
        .finish();
    Struct<DenoiseSettings>(m, "DenoiseSettings")
        .en("quality", &DenoiseSettings::quality)
        .rw("hdr", &DenoiseSettings::hdr)
        .rw("prefilter", &DenoiseSettings::prefilter)
        .rw("memory_budget_mib", &DenoiseSettings::memoryBudgetMiB,
            "The denoiser's own working memory in MiB, not the whole process's. 0: no limit; 1 to 511 count as 512.")
        .finish();
    Struct<Shutter>(m, "Shutter").rw("open", &Shutter::open).rw("close", &Shutter::close).finish();
    Struct<RenderSettings> renderSettings(m, "RenderSettings", "Sampling and integrator settings of a session.");
    renderSettings.cls.def_static("from_environment", &RenderSettings::FromEnvironment,
                                  "The defaults with PRISM_PIXEL_CENTERS and PRISM_GPU_TEXTURE_* applied "
                                  "(as RenderSettings()).");
    renderSettings.cls.def_static("built_in", &RenderSettings::BuiltIn,
                                  "The built-in defaults, without the environment variables.");
    renderSettings.rw("samples", &RenderSettings::samples,
        "Samples per pixel; with adaptive sampling the maximum per pixel.")
        .rw("adaptive_threshold", &RenderSettings::adaptiveThreshold,
            "A pixel stops once its error estimate is below this; 0: every pixel gets all samples.")
        .rw("adaptive_min_samples", &RenderSettings::adaptiveMinSamples,
            "Samples before adaptive sampling first checks a pixel.")
        .rw("time_limit_seconds", &RenderSettings::timeLimitSeconds,
            "Limit of the sampling time in seconds, without the preparation; 0: none.")
        .rw("max_depth", &RenderSettings::maxDepth, "Maximum path length: 1 is emission only, 2 adds direct light, 3 the first indirect bounce.")
        .rw("roulette_depth", &RenderSettings::rouletteDepth, "Path length at which Russian roulette starts.")
        .rw("max_volume_depth", &RenderSettings::maxVolumeDepth,
            "Scattering events in volumes per path; 0: volumes only attenuate, 1: single scattering.")
        .rw("seed", &RenderSettings::seed, "Seed of the random numbers.")
        .rw("indirect_clamp", &RenderSettings::indirectClamp,
            "Limit of a light contribution seen through a bounce; 0: off. A clamp loses energy.")
        .rw("direct_clamp", &RenderSettings::directClamp,
            "Limit of a light contribution seen directly or at the first hit; 0: off.")
        .rw("sample_clamp", &RenderSettings::sampleClamp, "Limit of a whole camera sample; 0: off.")
        .en("pixel_sampling", &RenderSettings::pixelSampling,
            "Where camera rays cross the pixel: random, or every sample at its center.")
        .en("pixel_filter", &RenderSettings::pixelFilter, "How random samples are spread around the pixel.")
        .rw("exposure", &RenderSettings::exposure, "Exposure in stops, on top of the camera's.")
        .rw("environment_mis", &RenderSettings::environmentMis,
            "Multiple importance sampling of environments; False: BSDF sampling only.")
        .en("texture_filtering", &RenderSettings::textureFiltering, "Texture lookups: filtered by the ray's footprint, or bilinear at full resolution.")
        .rw("honor_double_sided", &RenderSettings::honorDoubleSided,
            "True: back faces of single-sided meshes are not hit, unless their material transmits.")
        .rw("dome_camera_visibility", &RenderSettings::domeCameraVisibility,
            "False: the camera sees transparent black instead of the domes, which still light the scene.")
        .rw("nee", &RenderSettings::nee, "Settings of the light sampling (NeeSettings).")
        .rw("texture_streaming", &RenderSettings::textureStreaming,
            "GPU devices load only the mip levels that the camera needs of large textures; False: whole textures, or "
            "halved ones where they do not fit.")
        .rw("texture_size_limit", &RenderSettings::textureSizeLimit,
            "The most texels on the larger side of a material's textures, on every device; 0: no limit.")
        .rw("gpu_texture_budget_mib", &RenderSettings::gpuTextureBudgetMiB,
            "GPU texture budget in MiB; 0: 45% of the device memory.")
        .rw("gpu_texture_precision", &RenderSettings::gpuTexturePrecision,
            "Bits per component (8 or 16) of the GPU images of 8-bit textures with mip levels.")
        .en("gpu_texture_filter", &RenderSettings::gpuTextureFilter,
            "The GPU's texture sampler, or the CPU's filter in software (reference; slower).")
        .rw("debug_contributions", &RenderSettings::debugContributions,
            "Light contributions kept: 1 visible, 2 direct, 4 indirect; 7: all.")
        .rw("shutter", &RenderSettings::shutter,
            "The shutter interval of motion blur; closed (the default): none. A camera's own overrides it.")
        .finish();
    Struct<Window>(m, "Window", "A rectangle of pixels, top row first.")
        .rw("x", &Window::x)
        .rw("y", &Window::y)
        .rw("width", &Window::width)
        .rw("height", &Window::height)
        .finish();
    Struct<ProgressiveOptions>(m, "ProgressiveOptions",
                               "How a progressive session (Session.start) previews and refines an image.")
        .rw("adaptive_preview", &ProgressiveOptions::adaptivePreview,
            "Sizes the preview by the time the previous one took (preview_target_ms).")
        .rw("preview_target_ms", &ProgressiveOptions::previewTargetMs,
            "How long a preview should take, in milliseconds.")
        .rw("preview_max_dimension", &ProgressiveOptions::previewMaxDimension,
            "The preview's longest edge in pixels at most; 0: chosen by device.")
        .rw("refinement_delay_ms", &ProgressiveOptions::refinementDelayMs,
            "Wait between the preview and the full-resolution passes, in milliseconds.")
        .rw("denoise_interval", &ProgressiveOptions::denoiseInterval,
            "With denoising: passes between two denoised images.")
        .rw("gpu_preparation_preview", &ProgressiveOptions::gpuPreparationPreview,
            "The CPU renders while a GPU device prepares the scene.")
        .rw("gpu_preparation_preview_max_mib", &ProgressiveOptions::gpuPreparationPreviewMaxMiB,
            "Not for scenes whose geometry takes more MiB than this; 0: any size.")
        .rw("preview_enabled", &ProgressiveOptions::previewEnabled,
            "False: no preview; the first image is the first full-resolution pass.")
        .rw("cpu_reserved_threads", &ProgressiveOptions::cpuReservedThreads,
            "Hardware threads the CPU passes leave free.")
        .en("cpu_worker_priority", &ProgressiveOptions::cpuWorkerPriority, "Priority of the CPU passes' threads: normal, or below normal (Windows only).")
        .rw("keep_pass_scratch", &ProgressiveOptions::keepPassScratch,
            "Keeps the pass storage between accumulations of the same size; images are unchanged.")
        .finish();
    Struct<UvLayout>(m, "UvLayout",
                     "A film of surface points instead of a camera (texture baking): the texel centres of an "
                     "instance's UV layout, or of the UV plane (no instance: a flat surface with `material`).")
        .rw("instance", &UvLayout::instance, "InstanceId whose converted mesh is laid out; empty: the UV plane.")
        .rw("material", &UvLayout::material, "The UV plane's material (empty with an instance).")
        .rw("uv_set", &UvLayout::uvSet, "Empty: the mesh's uvs; otherwise a primvar of two or more components.")
        .rw("uv_min", &UvLayout::uvMin)
        .rw("uv_max", &UvLayout::uvMax, "The UV rectangle the image covers (a UDIM tile: its unit square).")
        .finish();
    {
        Struct<SessionOptions> options(m, "SessionOptions");
        options.cls.def_static("from_environment", &SessionOptions::FromEnvironment,
                               "The defaults with PRISM_DEVICE and RenderSettings.from_environment() applied "
                               "(as SessionOptions()).");
        options.cls.def_static("built_in", &SessionOptions::BuiltIn,
                               "The built-in defaults, without the environment variables.");
        options.en("device", &SessionOptions::device)
            .rw("allow_fallback", &SessionOptions::allowFallback)
            .rw("width", &SessionOptions::width)
            .rw("height", &SessionOptions::height)
            .rw("data_window", &SessionOptions::dataWindow)
            .rw("pixel_aspect_ratio", &SessionOptions::pixelAspectRatio)
            .en("conform_policy", &SessionOptions::conformPolicy)
            .rw("camera", &SessionOptions::camera)
            .rw("camera_desc", &SessionOptions::cameraDesc);
        options.cls.def_prop_rw(
            "aovs", [](SessionOptions const& o) { return o.aovs; },
            [](SessionOptions& o, nb::handle value) { o.aovs = AovsFrom(value); });
        options.names.push_back("aovs");
        options.rw("material_aovs", &SessionOptions::materialAovs,
                   "Material AOVs by MaterialOutputDesc name (render(); start(): once per accumulation).")
            .rw("settings", &SessionOptions::settings)
            .rw("denoise", &SessionOptions::denoise)
            .rw("denoised_color", &SessionOptions::denoisedColor)
            .rw("progressive", &SessionOptions::progressive)
            .rw("uv_layout", &SessionOptions::uvLayout,
                "UvLayout: render() renders its texels (geometric and material AOVs) instead of the camera.")
            .finish();
    }

}

void BindSessionResults(nb::module_& m)
{
    Struct<Pick>(m, "Pick")
        .ro("hit", &Pick::hit)
        .ro("instance", &Pick::instance)
        .ro("prim_id", &Pick::primId)
        .ro("instance_id", &Pick::instanceId)
        .ro("element_id", &Pick::elementId)
        .ro("user_data", &Pick::userData)
        .ro("position", &Pick::position)
        .ro("normal", &Pick::normal)
        .ro("depth", &Pick::depth)
        .finish(false);
    Struct<MaterialPlanStatus>(m, "MaterialPlanStatus")
        .ro("planned", &MaterialPlanStatus::planned)
        .ro("layout", &MaterialPlanStatus::layout)
        .ro("materials", &MaterialPlanStatus::materials)
        .ro("programs", &MaterialPlanStatus::programs)
        .ro("sets", &MaterialPlanStatus::sets)
        .ro("speculation_misses", &MaterialPlanStatus::speculationMisses)
        .finish(false);
    Struct<SessionStatus>(m, "SessionStatus")
        .ro("state", &SessionStatus::state)
        .ro("samples", &SessionStatus::samples)
        .ro("target_samples", &SessionStatus::targetSamples)
        .ro("fraction", &SessionStatus::fraction)
        .ro("active_fraction", &SessionStatus::activeFraction)
        .ro("time_limit_reached", &SessionStatus::timeLimitReached)
        .ro("elapsed_seconds", &SessionStatus::elapsedSeconds)
        .ro("samples_per_second", &SessionStatus::samplesPerSecond)
        .ro("estimated_seconds_remaining", &SessionStatus::estimatedSecondsRemaining)
        .ro("accumulations", &SessionStatus::accumulations)
        .ro("revision", &SessionStatus::revision)
        .ro("material_plan", &SessionStatus::materialPlan)
        .ro("error", &SessionStatus::error)
        .ro("pass_scratch_bytes", &SessionStatus::passScratchBytes)
        .ro("preparing", &SessionStatus::preparing)
        .finish(false);

}

void BindSession(nb::module_& m)
{
    nb::class_<PySession>(m, "Session", "A device, render settings and a camera rendering a scene's revisions.")
        .def_prop_ro("device", [](PySession& s) { return s.get().device(); })
        .def_prop_ro("device_note", [](PySession& s) { return s.get().deviceNote(); })
        .def_prop_ro("options", [](PySession& s) { return s.get().options(); })
        .def("set_settings", [](PySession& s, RenderSettings const& r) { s.get().setSettings(r); }, "settings"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("set_camera", [](PySession& s, CameraId id) { s.get().setCamera(id); }, "camera"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("set_camera", [](PySession& s, CameraDesc const& d) { s.get().setCamera(d); }, "camera"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def(
            "resize",
            [](PySession& s, unsigned width, unsigned height, std::optional<Window> window, float pixelAspectRatio,
               nb::handle policy) {
                const ConformPolicy p = EnumFrom<ConformPolicy>(policy, "conform_policy");
                nb::gil_scoped_release release;
                s.get().resize(width, height, window, pixelAspectRatio, p);
            },
            "width"_a, "height"_a, nb::kw_only(), "data_window"_a = nb::none(), "pixel_aspect_ratio"_a = 1.0f,
            "conform_policy"_a = ConformPolicy::ExpandAperture)
        .def(
            "set_aovs",
            [](PySession& s, nb::handle aovs) {
                std::vector<Aov> list = AovsFrom(aovs);
                nb::gil_scoped_release release;
                s.get().setAovs(list);
            },
            "aovs"_a)
        .def("set_material_aovs",
             [](PySession& s, std::vector<std::string> const& names) { s.get().setMaterialAovs(names); },
             "names"_a, nb::call_guard<nb::gil_scoped_release>())
        .def("set_uv_layout",
             [](PySession& s, std::optional<UvLayout> const& layout) { s.get().setUvLayout(layout); },
             "layout"_a.none(), nb::call_guard<nb::gil_scoped_release>())
        .def("set_denoise",
             [](PySession& s, std::optional<DenoiseSettings> d, bool denoisedColor) {
                 s.get().setDenoise(d, denoisedColor);
             },
             "denoise"_a, "denoised_color"_a = false, nb::call_guard<nb::gil_scoped_release>())
        .def(
            "prepare",
            [](PySession& s) {
                prism::Session session = s.get();
                RunInterruptible<void>([session]() mutable { session.prepare(); }, {});
            },
            "Device setup for the scene's committed revision (optional: render() does it).")
        .def(
            "render",
            [](nb::handle self, nb::object progress) {
                PySession& s = nb::cast<PySession&>(self);
                auto error = std::make_shared<CallbackError>();
                prism::ProgressCallback callback = ProgressFromPython(std::move(progress), error);
                prism::Session session = s.get();
                try {
                    RenderResult result = RunInterruptible<RenderResult>(
                        [session, callback]() mutable { return session.render(callback); },
                        [session]() mutable { session.cancel(); });
                    // A callback that raised after the last check: the render
                    // finished, the exception still reaches the caller.
                    if (auto pending = error->take()) std::rethrow_exception(pending);
                    return nb::cast(std::move(result));
                } catch (prism::Error const& e) {
                    if (e.code() == ErrorCode::Cancelled)
                        if (auto pending = error->take()) std::rethrow_exception(pending);
                    throw;
                }
            },
            "progress"_a = nb::none(),
            "Renders the scene's last committed revision to completion (blocking, without the GIL). "
            "`progress(info)` runs on a C++ thread; False or Ctrl-C cancels (CancelledError / KeyboardInterrupt).")
        .def("cancel", [](PySession& s) { s.get().cancel(); }, nb::call_guard<nb::gil_scoped_release>())
        .def(
            "start",
            [](PySession& s, nb::object progress) {
                s.progressiveError->take();
                prism::ProgressCallback callback = ProgressFromPython(std::move(progress), s.progressiveError);
                nb::gil_scoped_release release;
                s.get().start(callback);
            },
            "progress"_a = nb::none(),
            "Starts progressive rendering on the session's thread; returns at once.")
        .def("pause", [](PySession& s) { s.get().pause(); }, nb::call_guard<nb::gil_scoped_release>())
        .def("resume", [](PySession& s) { s.get().resume(); }, nb::call_guard<nb::gil_scoped_release>())
        .def("restart", [](PySession& s) { s.get().restart(); }, nb::call_guard<nb::gil_scoped_release>())
        .def(
            "wait",
            [](PySession& s, double timeout) {
                // 100 ms slices with signal checks (Ctrl-C raises KeyboardInterrupt;
                // the render keeps running).
                const auto start = std::chrono::steady_clock::now();
                prism::Session session = s.get();
                for (;;) {
                    double slice = 0.1;
                    if (timeout >= 0) {
                        const double left =
                            timeout - std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                        slice = std::max(0.0, std::min(slice, left));
                    }
                    SessionStatus status;
                    {
                        nb::gil_scoped_release release;
                        status = session.wait(slice);
                    }
                    if (PyErr_CheckSignals() != 0) throw nb::python_error();
                    if (status.state != SessionState::Running) return status;
                    if (timeout >= 0 &&
                        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >= timeout)
                        return status;
                }
            },
            "timeout"_a = -1.0,
            "Waits until the progressive render is not running or the timeout (seconds; negative: none) passed; "
            "rethrows a failed render's error.")
        .def("status", [](PySession& s) { return s.get().status(); }, nb::call_guard<nb::gil_scoped_release>())
        .def(
            "aov",
            [](PySession& s, nb::handle aov) {
                const Aov which = EnumFrom<Aov>(aov, "aov");
                nb::gil_scoped_release release;
                return s.get().aov(which);
            },
            "aov"_a = "color", "The progressive render's last published pass of an AOV (a snapshot).")
        .def("material_aov", [](PySession& s, std::string const& name) { return s.get().materialAov(name); },
             "name"_a, nb::call_guard<nb::gil_scoped_release>(),
             "The progressive render's material AOV (evaluated once per accumulation); empty before.")
        .def("pick", [](PySession& s, unsigned x, unsigned y) { return s.get().pick(x, y); }, "x"_a, "y"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def(
            "_take_callback_error",
            [](PySession& s) {
                if (auto error = s.progressiveError->take()) std::rethrow_exception(error);
            },
            "Raises the exception a progressive callback raised (which cancelled the render), once.");

}

} // namespace prism::python
