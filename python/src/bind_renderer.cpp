// prismrt._prism: renderer options and information, the cache functions and
// Renderer.
#include "bindings.h"
#include "selftest/self_test.h"

#include <nanobind/stl/pair.h>

#include <iostream>

#include "renderer/shader_pack_status.h"

namespace prism::python {

void BindRendererOptions(nb::module_& m)
{
    // ── Renderer options
    Struct<ColorOptions>(m, "ColorOptions")
        .rw("config", &ColorOptions::config)
        .rw("working_space", &ColorOptions::workingSpace)
        .rw("display", &ColorOptions::display)
        .rw("view", &ColorOptions::view)
        .rw("rendering_color_space", &ColorOptions::renderingColorSpace)
        .rw("output_space", &ColorOptions::outputSpace)
        .finish();
    Struct<MaterialOptions>(m, "MaterialOptions")
        .rw("materialx_libraries", &MaterialOptions::materialxLibraries)
        .rw("materialx_mdl_path", &MaterialOptions::materialxMdlPath)
        .rw("sss_fallback", &MaterialOptions::sssFallback)
        .rw("materialx_repairs", &MaterialOptions::materialxRepairs)
        .rw("untagged_colors", &MaterialOptions::untaggedColors)
        .rw("media_units", &MaterialOptions::mediaUnits)
        .en("compile_mode", &MaterialOptions::compileMode)
        .rw("prewarm", &MaterialOptions::prewarm)
        .rw("parallel_texture_preparation", &MaterialOptions::parallelTexturePreparation)
        .rw("generation_cache", &MaterialOptions::generationCache)
        .rw("mdl_resource_mode", &MaterialOptions::mdlResourceMode)
        .finish();
    Struct<Limits>(m, "Limits")
        .rw("threads", &Limits::threads)
        .rw("material_threads", &Limits::materialThreads)
        .rw("texture_threads", &Limits::textureThreads)
        .rw("material_cache_mib", &Limits::materialCacheMiB)
        .rw("preparation_mib", &Limits::preparationMiB)
        .rw("texture_prepare_mib", &Limits::texturePrepareMiB)
        // The cache policy's settings, named as the Renderer keywords
        // (cache::kPolicySettings).
        .rw("cache_budget_gb", &Limits::diskCacheGiB)
        .rw("shader_cache_budget_gb", &Limits::shaderCacheGiB)
        .rw("session_cache_gb", &Limits::sessionCacheGiB)
        .rw("cache_max_age_days", &Limits::cacheMaxAgeDays)
        .rw("shader_cache_max_age_days", &Limits::shaderCacheMaxAgeDays)
        .rw("cache_recent_use_hours", &Limits::cacheRecentUseHours)
        .rw("cache_min_free_gb", &Limits::cacheMinFreeGiB)
        .rw("texture_cache_mib", &Limits::textureCacheMiB)
        .rw("texture_open_files", &Limits::textureOpenFiles)
        .rw("texture_writer_threads", &Limits::textureWriterThreads)
        .finish();
    Struct<TextureOptions>(m, "TextureOptions")
        .rw("compression", &TextureOptions::compression)
        .rw("background_writes", &TextureOptions::backgroundWrites)
        .rw("native_sampler", &TextureOptions::nativeSampler)
        .finish();
    Struct<DeviceOptions>(m, "DeviceOptions")
        .rw("disable_vulkan", &DeviceOptions::disableVulkan)
        .rw("disable_metal", &DeviceOptions::disableMetal)
        .rw("initial_texture_budget_mib", &DeviceOptions::initialTextureBudgetMiB)
        .rw("initial_texture_precision", &DeviceOptions::initialTexturePrecision)
        .finish();
    {
        Struct<RendererOptions> options(m, "RendererOptions",
                                        "Options of a renderer; from_environment() reads OCIO and PRISM_*.");
        options.rw("color", &RendererOptions::color)
            .rw("materials", &RendererOptions::materials)
            .rw("limits", &RendererOptions::limits)
            .rw("textures", &RendererOptions::textures)
            .rw("devices", &RendererOptions::devices)
            .en("log_level", &RendererOptions::logLevel)
            .rw("debug_categories", &RendererOptions::debugCategories)
            .rw("cache_directory", &RendererOptions::cacheDirectory)
            .rw("cache_enabled", &RendererOptions::cacheEnabled,
                "False: nothing is read from or written to the persistent caches (PRISM_CACHE=off); "
                "process-wide, on only while every renderer asks for it")
            .finish();
        options.cls.def_static("from_environment", &RendererOptions::FromEnvironment,
                               nb::call_guard<nb::gil_scoped_release>());
    }
    m.def("default_cache_directory", &DefaultCacheDirectory);
    m.def(
        "_self_test",
        [](std::filesystem::path const& report) {
            const selftest::Result result = selftest::RunSelfTest(report, std::cout);
            return std::make_pair(result.exitCode, result.report);
        },
        "report"_a = std::filesystem::path(), nb::call_guard<nb::gil_scoped_release>());
    m.def("_finish_device_teardowns", &finishDeviceTeardowns, nb::call_guard<nb::gil_scoped_release>(),
          "Before exit: GPU device destructions still running end first.");
    Struct<CacheClearResult>(m, "CacheClearResult", "What clear_cache removed.")
        .ro("refused", &CacheClearResult::refused)
        .ro("reason", &CacheClearResult::reason)
        .ro("files_removed", &CacheClearResult::filesRemoved)
        .ro("bytes_removed", &CacheClearResult::bytesRemoved)
        .ro("skipped_in_use", &CacheClearResult::skippedInUse)
        .ro("skipped_locked", &CacheClearResult::skippedLocked)
        .ro("locking_processes", &CacheClearResult::lockingProcesses)
        .finish();
    m.def(
        "_clear_cache",
        [](std::string const& kind, std::filesystem::path const& directory) { return ClearCache(kind, directory); },
        "kind"_a = "", "cache_directory"_a = std::filesystem::path(), nb::call_guard<nb::gil_scoped_release>());
    Struct<CacheTrimResult>(m, "CacheTrimResult", "What trim_cache removed.")
        .ro("files_removed", &CacheTrimResult::filesRemoved)
        .ro("bytes_removed", &CacheTrimResult::bytesRemoved)
        .ro("bytes_before", &CacheTrimResult::bytesBefore)
        .ro("bytes_after", &CacheTrimResult::bytesAfter)
        .ro("locked_bytes", &CacheTrimResult::lockedBytes)
        .ro("skipped", &CacheTrimResult::skipped)
        .finish();
    m.def(
        "_trim_cache", [](std::filesystem::path const& directory) { return TrimCache(directory); },
        "cache_directory"_a = std::filesystem::path(), nb::call_guard<nb::gil_scoped_release>());
    m.def("release_cache", &ReleaseCache, nb::call_guard<nb::gil_scoped_release>(),
          "Ends this process's use of the persistent caches: its files become removable by any PrismRT process and "
          "a short trim runs. Called at exit by the package; later cache use takes new locks.");
    Struct<CachePoolInfo>(m, "CachePoolInfo", "One pool of the persistent caches.")
        .ro("name", &CachePoolInfo::name)
        .ro("bytes", &CachePoolInfo::bytes)
        .ro("files", &CachePoolInfo::files)
        .ro("locked_bytes", &CachePoolInfo::lockedBytes)
        .ro("budget_bytes", &CachePoolInfo::budgetBytes)
        .ro("max_age_days", &CachePoolInfo::maxAgeDays)
        .ro("oldest_use_seconds", &CachePoolInfo::oldestUseSeconds)
        .finish();
    Struct<CacheSessionInfo>(m, "CacheSessionInfo", "A running PrismRT process that uses the caches.")
        .ro("process_id", &CacheSessionInfo::processId)
        .ro("started_seconds", &CacheSessionInfo::startedSeconds)
        .ro("store", &CacheSessionInfo::store)
        .finish();
    Struct<CacheInfo>(m, "CacheInfo", "The state of the persistent caches.")
        .ro("cache_root", &CacheInfo::cacheRoot)
        .ro("shader_root", &CacheInfo::shaderRoot)
        .ro("pools", &CacheInfo::pools)
        .ro("sessions", &CacheInfo::sessions)
        .ro("free_bytes", &CacheInfo::freeBytes)
        .ro("min_free_bytes", &CacheInfo::minFreeBytes)
        .ro("legacy_bytes", &CacheInfo::legacyBytes)
        .finish();
    m.def(
        "_cache_info", [](std::filesystem::path const& directory) { return GetCacheInfo(directory); },
        "cache_directory"_a = std::filesystem::path(), nb::call_guard<nb::gil_scoped_release>());
    m.def("version", &Version, "The version of PrismRT (PEP 440), the one of the library this module loaded.");
    m.def(
        "build_info",
        [] {
            BuildDescription const info = BuildInfo();
            nb::dict out;
            out["version"] = info.version;
            out["git_hash"] = info.gitHash;
            out["git_dirty"] = info.gitDirty;
            out["commit_date"] = info.commitDate;
            out["build_time"] = info.buildTime;
            out["build_type"] = info.buildType;
            out["compiler"] = info.compiler;
            out["platform"] = info.platform;
            out["architecture"] = info.architecture;
            out["devices"] = info.devices;
            nb::dict dependencies;
            for (auto const& dependency : info.dependencies) dependencies[dependency.name.c_str()] = dependency.version;
            out["dependencies"] = dependencies;
            return out;
        },
        "How the library was built: version, git commit (hash, dirty flag, date), build time (UTC), "
        "configuration, compiler, platform, compiled-in devices and the dependency versions.");
    m.def("_shader_pack_status", &ShaderPackStatus);
    m.def("check_install_path_length", &CheckInstallPathLength, "include_all"_a = false,
          "An empty string, or the message saying that the install path is too long for Windows' 260-character limit.");

    // ── Renderer information
    Struct<DeviceInfo>(m, "DeviceInfo")
        .ro("kind", &DeviceInfo::kind)
        .ro("name", &DeviceInfo::name)
        .ro("hardware_ray_tracing", &DeviceInfo::hardwareRayTracing)
        .ro("motion_blur", &DeviceInfo::motionBlur)
        .ro("volumes", &DeviceInfo::volumes)
        .finish(false);
    Struct<ColorInfo>(m, "ColorInfo")
        .ro("config", &ColorInfo::config)
        .ro("config_name", &ColorInfo::configName)
        .ro("working_space", &ColorInfo::workingSpace)
        .ro("output_space", &ColorInfo::outputSpace)
        .ro("display", &ColorInfo::display)
        .ro("view", &ColorInfo::view)
        .finish(false);
    Struct<Capabilities>(m, "Capabilities")
        .ro("denoising", &Capabilities::denoising)
        .ro("denoising_note", &Capabilities::denoisingNote)
        .ro("motion_blur", &Capabilities::motionBlur)
        .ro("volumes", &Capabilities::volumes)
        .finish(false);
    Struct<RendererStats>(m, "RendererStats")
        .ro("texture_prepare_calls", &RendererStats::texturePrepareCalls)
        .ro("texture_memory_cache_hits", &RendererStats::textureMemoryCacheHits)
        .ro("texture_disk_cache_hits", &RendererStats::textureDiskCacheHits)
        .ro("texture_source_bytes_hashed", &RendererStats::textureSourceBytesHashed)
        .ro("texture_preparation_nanoseconds", &RendererStats::texturePreparationNanoseconds)
        .ro("texture_tile_bytes_read", &RendererStats::textureTileBytesRead)
        .ro("texture_native_tile_bytes_read", &RendererStats::textureNativeTileBytesRead)
        .finish(false);

}

void BindRenderer(nb::module_& m)
{
    // ── Renderer, Scene, Session
    nb::class_<PyRenderer>(m, "Renderer",
                           "A renderer context: colour management, materials, textures, Embree, logging. "
                           "Several renderers per process are allowed.")
        .def(
            "__init__",
            [](PyRenderer* self, std::optional<RendererOptions> options, nb::object log) {
                RendererOptions o = options ? *options : RendererOptions();
                if (!options) {
                    nb::gil_scoped_release release;
                    o = RendererOptions::FromEnvironment();
                }
                SharedObject sink;
                if (!log.is_none()) {
                    sink = Share(log);
                    // On any thread; through the GIL, never while finalizing.
                    o.log = [sink](LogLevel level, std::string_view category, std::string_view message) {
                        if (!PythonAlive()) return;
                        nb::gil_scoped_acquire gil;
                        try {
                            (*sink)(level, nb::str(category.data(), category.size()),
                                    nb::str(Utf8Text(message).c_str()));
                        } catch (nb::python_error& e) {
                            e.discard_as_unraisable("prismrt log callback");
                        }
                    };
                }
                new (self) PyRenderer();
                self->log = sink;
                nb::gil_scoped_release release;
                self->renderer.emplace(o);
            },
            "options"_a = nb::none(), "log"_a = nb::none(),
            "A renderer with `options` (default: RendererOptions.from_environment()); `log(level, category, "
            "message)` receives its diagnostics on any thread.")
        .def_prop_ro("options", [](PyRenderer& r) { return r.get().options(); })
        .def("color", [](PyRenderer& r) { return r.get().color(); }, nb::call_guard<nb::gil_scoped_release>())
        .def("devices", [](PyRenderer& r) { return r.get().devices(); }, nb::call_guard<nb::gil_scoped_release>())
        .def("capabilities", [](PyRenderer& r) { return r.get().capabilities(); },
             nb::call_guard<nb::gil_scoped_release>())
        .def("stats", [](PyRenderer& r) { return r.get().stats(); }, nb::call_guard<nb::gil_scoped_release>())
        .def(
            "create_scene",
            [](PyRenderer& r, SceneOptions const& options) {
                auto scene = std::make_unique<PyScene>();
                nb::gil_scoped_release release;
                scene->scene.emplace(r.get().createScene(options));
                return scene.release();
            },
            "options"_a = SceneOptions(), nb::rv_policy::take_ownership)
        .def("prepare_device",
             [](PyRenderer& r, DevicePreference device, RenderSettings const& settings) {
                 r.get().prepareDevice(device, settings);
             },
             "device"_a, "settings"_a = RenderSettings(), nb::call_guard<nb::gil_scoped_release>())
        .def(
            "create_session",
            [](PyRenderer& r, PyScene& scene, SessionOptions const& options) {
                auto session = std::make_unique<PySession>();
                nb::gil_scoped_release release;
                session->session.emplace(r.get().createSession(scene.get(), options));
                return session.release();
            },
            "scene"_a, "options"_a = SessionOptions(), nb::rv_policy::take_ownership);

}

} // namespace prism::python
