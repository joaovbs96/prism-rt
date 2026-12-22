// The standalone CLI: the options (cli_options.h), UsdRender settings and
// products in front of the public API: a Renderer, a Scene the loaders fill,
// a Session that renders each view, and prism_io (through the products'
// writer) for the files.
#include "standalone_cli.h"
#include "cli_options.h"
#include "progress_printer.h"
#include "startup_banner.h"
#include "cache_commands.h"
#include <prism/backdrop.h>
#include <prism/gltf.h>
#include <prism/io.h>
#include <prism/obj.h>
#include <prism/renderer.h>
#include <prism/version.h>
#include <prism/session.h>
#include <prism/usd.h>
#include "renderer/render_defaults.h"
#include "renderer/render_setting_table.h"
#include "motion/motion.h"
#include "cache/cache.h"
#include "cache/trim_engine.h"
// Internal: option parsing helpers (device and denoise names), the loading
// progress model and the GPU program report (diagnostic hooks).
#include "scene/scene_internal.h"
#include "color/color_management.h"
#include "renderer/renderer_context.h"
#include "renderer/install_paths.h"
#include "usd/plugin_scene_files.h"
#include "usd/render_products.h"
#include "usd/usd_load_deferred.h"
#include "session/session_internal.h"
#include "core/load_profile.h"
#include "material/program/program_events.h"
#include "usd/material_service/material_service.h"
#include "material/material_environment.h"
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdRender/settings.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/sdf/fileFormat.h>
#include <pxr/base/plug/plugin.h>
#include <pxr/base/plug/registry.h>
#include <pxr/base/gf/camera.h>
#include <tbb/global_control.h>
#include <charconv>
#include <filesystem>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <array>
#include <cmath>
#include <sstream>
#include <chrono>
#include <set>
#include <tuple>
#include <type_traits>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>
#include "core/progress.h"
#include "core/render_profile.h"
PXR_NAMESPACE_USING_DIRECTIVE

using namespace cli;

namespace {

const char* DeviceName(prism::DeviceKind kind)
{
    switch (kind) {
    case prism::DeviceKind::Cpu: return "cpu";
    case prism::DeviceKind::Vulkan: return "vulkan";
    case prism::DeviceKind::Metal: return "metal";
    }
    return "unknown";
}

// Whether a .gltf, .glb or .obj scene opens through OpenUSD's file format plugin
// for it (true) or the built-in loader: the plugin when there is one, or what
// PRISM_SCENE_LOADER names.
bool UsesSceneFilePlugin(std::string const& extension)
{
    const char* value = std::getenv("PRISM_SCENE_LOADER");
    const std::string_view loader = value ? value : "";
    if (!loader.empty() && loader != "native" && loader != "usd")
        throw std::runtime_error("PRISM_SCENE_LOADER must be native or usd");
    if (loader == "native") return false;
    if (SdfFileFormat::FindByExtension(extension.substr(1))) return true;
    if (loader == "usd")
        throw std::runtime_error("PRISM_SCENE_LOADER is usd, but OpenUSD has no file format plugin for " + extension);
    std::cerr << "PrismRT: OpenUSD has no file format plugin for " << extension << "; using the built-in loader\n";
    return false;
}

// A glTF scene's --camera on the plugin's stage: a prim path, else the name of
// a camera or of its node, else its index in the file.
SdfPath FindGltfStageCamera(UsdStageRefPtr const& stage, std::string const& name)
{
    const std::vector<prism::usd::GltfStageCamera> cameras = prism::usd::GltfStageCameras(stage);
    for (auto const& camera : cameras)
        if (camera.path.GetString() == name) return camera.path;
    std::vector<prism::gltf::CameraInfo> infos;
    for (auto const& camera : cameras) infos.push_back(camera.info);
    for (auto const& camera : cameras)
        if (camera.info.name == name) return camera.path;
    for (auto const& camera : cameras)
        if (camera.node == name) return camera.path;
    return cameras[size_t(&prism::gltf::FindCamera(infos, name) - infos.data())].path;
}

}

int runStandaloneCli(int argc, char** argv) {
    try {
        if (argc == 1 || (argc == 2 && (std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h"))) {
            help();
            return 0;
        }
        for (int i = 1; i < argc; ++i) {
            if (std::string(argv[i]) == "--version") {
                std::cout << prism::FormatBuildInfo();
                const auto printFormats = [](const char* label, std::vector<std::string> const& formats) {
                    std::cout << label << ':';
                    for (auto const& format : formats) std::cout << ' ' << format;
                    std::cout << '\n';
                };
                printFormats("3d inputs", prism::cli::SceneFormats());
                printFormats("image inputs", prism::cli::ImageInputFormats());
                printFormats("image outputs", prism::cli::ImageOutputFormats());
                const prism::MdlSdkDescription sdk = prism::MdlSdk();
                if (!sdk.found) {
                    std::cout << "mdl sdk: not loaded (" << sdk.error << ")\n";
                } else {
                    std::cout << "mdl sdk: " << std::filesystem::path(sdk.path).filename().string() << '\n'
                              << "  version: " << (sdk.version.empty() ? "unknown" : sdk.version) << '\n'
                              << "  fixes: ";
                    if (!sdk.fixesKnown) std::cout << "n/a (no SDK install around the library)";
                    for (size_t f = 0; f < sdk.fixes.size(); ++f) std::cout << (f ? ", " : "") << sdk.fixes[f];
                    if (sdk.fixesKnown && sdk.fixes.empty()) std::cout << "none";
                    std::cout << '\n';
                }
                for (auto const& warning : sdk.warnings) std::cerr << "Warning: " << warning << '\n';
                return 0;
            }
        }
        // An install path past Windows' 260-character limit: one clear message
        // instead of material loading failures (docs/deployment.md).
        if (std::string problem = prism::CheckInstallPathLength(); !problem.empty())
            throw std::runtime_error(problem);
        // The renderer's options: the environment's (OCIO, PRISM_*), which
        // flags and render settings override below.
        prism::RendererOptions rendererOptions = prism::RendererOptions::FromEnvironment();
        // --cache-info, --cache-trim and --clear-cache run alone.
        if (auto const command = cli::parseCacheCommand(argc, argv); command.action != cli::CacheCommand::Action::None)
            return cli::runCacheCommand(command, rendererOptions);
        if (argc == 2 && std::string(argv[1]) == "--list-devices") {
            for (auto const& info : prism::Renderer(rendererOptions).devices())
                std::cout << DeviceName(info.kind) << ": " << info.name
                          << (info.hardwareRayTracing ? " (hardware ray tracing)" : "") << '\n';
            return 0;
        }
        Options o = parse(argc, argv);
        // On stderr: stdout may carry data.
        if (o.banner) prism::cli::WriteBanner(prism::cli::BannerBuildBlock());
        // Shown without the banner too: the materials compile with another SDK
        // than the build expects.
        for (auto const& warning : prism::MdlSdk().warnings) std::cerr << "Warning: " << warning << '\n';
        // --threads > PRISM_THREADS: held from here, before any worker starts
        // (the pre-warm below), until the process ends. Leaked on purpose:
        // destroying the last limit raises TBB's worker count and, with no
        // arena left, can release its scheduler, whose workers then shut down
        // asynchronously. Done just before exit, that raced the process exit
        // and sometimes ended it with a fail-fast (0xc0000409).
        // --cache-dir and the cache policy flags > PRISM_*; a scene's
        // RenderSettings never set them.
        o.cacheFlags.applyTo(rendererOptions);
        // At the end of the run, after the renderer and the pre-warm: the
        // background trims end and this process releases its cache locks (an
        // explicit exit point, never a static destructor).
        struct ReleaseCaches {
            ~ReleaseCaches()
            {
                try {
                    prism::cache::StopBackgroundTrims();
                    prism::ReleaseCache();
                } catch (...) {
                }
            }
        } releaseCaches;
        if (o.threads) rendererOptions.limits.threads = unsigned(*o.threads);
        if (rendererOptions.limits.threads)
            new tbb::global_control(tbb::global_control::max_allowed_parallelism, rendererOptions.limits.threads);
        ProgressPrinter progress(o.progress);
        auto start = std::chrono::steady_clock::now();
        auto seconds =[&] { return std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count(); };
        // --material: the built-in preview scene (prism::usd::LoadMaterialPreview).
        const bool preview = !o.material.empty();
        const auto extension = std::filesystem::path(o.scene).extension().string();
        const bool isGltf = extension == ".gltf" || extension == ".glb";
        const bool isObj = extension == ".obj";
        // Their plugins write USD: such a scene then loads as a USD one.
        const bool pluginFile = !preview && (isGltf || isObj) && UsesSceneFilePlugin(extension);
        const bool nativeGltf = isGltf && !pluginFile;
        // Every other extension goes to the USD loader when OpenUSD has a file format registered for it
        // (built in or from a plugin on PXR_PLUGINPATH_NAME).
        const bool isUsd = pluginFile || (!isGltf && !isObj && !extension.empty()
            && (extension == ".usd" || extension == ".usda" || extension == ".usdc" || extension == ".usdz"
                || static_cast<bool>(PXR_NS::SdfFileFormat::FindByExtension(extension.substr(1)))));
        // The MDL context and the material pre-warm start now, overlapping the stage open (not with the caches
        // off: its resource path is the persistent cache's); the loader's pre-warm joins this one. Both are
        // waited for on leaving, after the renderer: on macOS and Linux exit() tears the SDK down under them.
        struct JoinOnExit {
            std::thread thread;
            ~JoinOnExit()
            {
                if (thread.joinable()) thread.join();
                prism::materials::WaitForPrewarms();
            }
        } earlyPrewarm{(isUsd || preview) && rendererOptions.cacheEnabled && o.cacheEnabled.value_or(true)
            ? prism::materials::StartEarlyPrewarm(rendererOptions) : std::thread()};
        UsdStageRefPtr stage;
        std::optional<prism::output::RenderJob> job;
        if (isUsd) {
            if (pluginFile) {
                // The options and errors of the built-in loaders (prism/gltf.h, prism/obj.h).
                if (!o.renderSettings.empty()) throw std::runtime_error("--render-settings requires a USD scene");
                if (isObj && !o.camera.empty())
                    throw std::runtime_error("--camera prim paths require a USD scene");
                if (!std::filesystem::exists(o.scene))
                    throw std::runtime_error((isGltf ? "glTF file not found: " : "OBJ file not found: ") + o.scene);
                prism::usd::PluginSceneStage opened =
                    prism::usd::OpenPluginScene(o.scene, isGltf ? o.gltfVariant : std::string());
                stage = opened.stage;
                if (!stage)
                    throw std::runtime_error(isGltf ? "Failed to parse glTF file: " + o.scene
                                                    : "Scene contains no renderable geometry");
                if (const size_t count = opened.problems.size(); o.strict && count) {
                    std::string message = "strict mode: " + std::to_string(count) + " problem" +
                        (count == 1 ? "" : "s") + " in the file";
                    for (auto const& problem : opened.problems) message += "\n  " + problem;
                    throw std::runtime_error(message);
                }
                if (!prism::usd::HasGeometry(stage))
                    throw std::runtime_error("Scene contains no renderable geometry");
                if (isGltf && !o.camera.empty()) o.camera = FindGltfStageCamera(stage, o.camera).GetString();
            } else {
                stage = UsdStage::Open(o.scene);
                if (!stage) throw std::runtime_error("Cannot open USD scene: " + o.scene);
            }
            prism::usd::ScaleGltfLights(stage, o.gltfLightScale);
            // RenderSettings, products and vars, as prism_hydra_render
            // resolves them (src/usd/render_products.h), and the prism:*
            // settings through the SDK's resolver
            // (prism::usd::ResolveRenderSettings), less those the given flags set.
            prism::usd::ResolveRenderSettingsOptions resolveOptions;
            resolveOptions.settingsPrim = o.renderSettings;
            resolveOptions.outputDirectory = o.outputDirectory;
            resolveOptions.strict = o.strict;
            prism::usd::detail::Resolution resolution =
                prism::usd::detail::Resolve(stage, resolveOptions, flagOverrides(o));
            for (auto const& warning : resolution.settings.warnings) std::cerr << "PrismRT: " << warning << '\n';
            job = std::move(resolution.job);
            if (job) {
                applyResolvedSettings(resolution.settings, o);
                // The working space when neither --working-space nor
                // prism:color:workingSpace names one.
                o.color.renderingColorSpace = job->renderingColorSpace;
                if (!o.widthSet && job->base.width > 0) o.width = job->base.width;
                if (!o.heightSet && job->base.height > 0) o.height = job->base.height;
            }
        } else if (!o.renderSettings.empty()) {
            throw std::runtime_error("--render-settings requires a USD scene");
        }
        validate(o);
        const bool explicitCamera = o.cameraPosition.has_value() && o.cameraTarget.has_value();
        // --backdrop without a camera option: its framing camera, set once the scene is loaded.
        const bool backdrop = o.backdrop != prism::BackdropStyle::None;
        if (backdrop && preview) throw std::runtime_error("--backdrop does not apply to --material");
        const bool backdropCamera = backdrop && o.camera.empty() && !explicitCamera;
        if (backdropCamera && job && (!job->base.camera.IsEmpty() || !job->products.empty()))
            std::cerr << "PrismRT: --backdrop frames the subject with its own camera: the render settings' camera "
                         "and products are not used (--camera renders a camera of the scene)\n";
        // Without --output or a camera option, the render settings' products
        // are the outputs; otherwise one colour image as before.
        const bool productMode = job && !job->products.empty() && !o.given.count("--output") &&
            o.camera.empty() && !explicitCamera && !backdropCamera;
        std::vector<prism::output::RenderProductRequest> views;
        if (productMode) {
            views = job->products;
            if (o.widthSet || o.heightSet)
                std::cerr << "PrismRT: --width/--height do not apply to render products; ignored\n";
            if (o.denoise == "aov")
                std::cerr << "PrismRT: --denoise aov does not apply to render products (add a 'denoised' "
                             "RenderVar); ignored\n";
        } else {
            prism::output::RenderProductRequest view;
            if (job) view = job->base;
            if (!preview && !backdropCamera && o.camera.empty() && !explicitCamera) o.camera = view.camera.GetString();
            if (!preview && !backdropCamera && o.camera.empty() && !explicitCamera)
                throw std::runtime_error("--scene and an explicit camera source are required (see --help)");
            // A glTF scene's --camera names one of its cameras (picked after it loads).
            view.camera = o.camera.empty() || nativeGltf ? SdfPath() : SdfPath(o.camera);
            // The authored data window applies to the requested size.
            view.width = o.width;
            view.height = o.height;
            if (!job) view.dataWindowNDC = GfRange2f(GfVec2f(0.0f), GfVec2f(1.0f));
            prism::output::DataWindowPixels(view.dataWindowNDC, view.width, view.height,
                &view.dataX, &view.dataY, &view.dataWidth, &view.dataHeight);
            if (view.dataWidth <= 0 || view.dataHeight <= 0)
                throw std::runtime_error("The render settings' data window is empty");
            view.output = o.output;
            prism::output::RenderVarRequest color;
            color.name = "color";
            color.kind = prism::output::AovKind::Color;
            color.components = 3;
            view.vars.push_back(color);
            if (o.denoise == "aov") {
                if (!prism::output::IsMultiChannelFormat(view.output))
                    std::cerr << "PrismRT: --denoise aov adds a layer only EXR holds; " << view.output
                              << " gets the raw colour (--denoise replace writes the denoised one)\n";
                prism::output::RenderVarRequest denoised = color;
                denoised.name = "denoised";
                denoised.kind = prism::output::AovKind::Denoised;
                view.vars.push_back(denoised);
            }
            views.push_back(std::move(view));
        }
        // --output-oiio-attrib over each product's prism:output:oiioAttributes.
        for (auto& view : views) prism::output::MergeOiioAttributes(view.oiioAttributes, o.oiioAttributes);
        // --data-window replaces every view's window (flag > RenderSettings).
        if (o.dataWindow)
            for (auto& view : views) {
                view.dataWindowNDC = *o.dataWindow;
                prism::output::DataWindowPixels(view.dataWindowNDC, view.width, view.height,
                    &view.dataX, &view.dataY, &view.dataWidth, &view.dataHeight);
                if (view.dataWidth <= 0 || view.dataHeight <= 0)
                    throw std::runtime_error("--data-window contains no pixel centre");
            }
        // A data window reaching outside the image (overscan) renders the
        // part inside, with a warning.
        for (auto& view : views) {
            const std::string clipped = prism::output::ClipDataWindowToImage(view);
            if (!clipped.empty()) std::cerr << "PrismRT: " << clipped << '\n';
        }
        const UsdTimeCode time = o.time ? UsdTimeCode(*o.time) : UsdTimeCode::Default();
        // Colour options from the flags and render settings; the config
        // defaults to the renderer's ($OCIO).
        if (o.color.config.empty()) o.color.config = rendererOptions.color.config;
        // PRISM_WORKING_SPACE: below --working-space and prism:color:workingSpace.
        if (o.color.workingSpace.empty()) o.color.workingSpace = rendererOptions.color.workingSpace;
        rendererOptions.color = o.color;
        // Every loader takes its MDL modules from the MaterialX libraries'
        // mdl directory.
        rendererOptions.materials.materialxMdlPath = rendererOptions.materials.materialxLibraries + "/mdl";
        // --sss-fallback and prism:materials:sssFallback (default PRISM_SSS_FALLBACK).
        rendererOptions.materials.sssFallback = o.sssFallback;
        // --materialx-repairs and prism:materials:materialxRepairs (default PRISM_MATERIALX_REPAIRS).
        rendererOptions.materials.materialxRepairs = o.materialxRepairs;
        // --compile-mode and prism:materials:compileMode (default PRISM_MDL_COMPILE_MODE).
        rendererOptions.materials.compileMode = o.compileMode;
        // --untagged-colors and prism:materials:untaggedColors (default PRISM_UNTAGGED_COLORS).
        rendererOptions.materials.untaggedColors = std::string(prism::color::UntaggedColorPolicyName(o.untaggedColors));
        // --media-units and prism:materials:mediaUnits (default PRISM_MEDIA_UNITS).
        rendererOptions.materials.mediaUnits = std::string(prism::materials::MediaUnitsName(o.mediaUnits));
        // --no-cache > prism:device:cacheEnabled > PRISM_CACHE.
        if (o.cacheEnabled) rendererOptions.cacheEnabled = *o.cacheEnabled;
        // Removes this run's temporary cache folder (if the caches are off)
        // once the renderer is gone.
        struct TemporaryCacheCleanup {
            ~TemporaryCacheCleanup() { prism::cache::RemoveTemporaryRoot(); }
        } temporaryCacheCleanup;
        // The renderer: colour, materials, textures, Embree, logging and
        // progress.
        const prism::Renderer renderer(rendererOptions);
        // The denoiser is needed for --denoise replace and for denoised vars.
        bool anyDenoised = o.denoise == "replace";
        for (auto const& view : views)
            for (auto const& var : view.vars) anyDenoised |= var.kind == prism::output::AovKind::Denoised;
        if (anyDenoised) {
            const prism::Capabilities capabilities = renderer.capabilities();
            if (!capabilities.denoising)
                throw std::runtime_error("denoising was asked for (--denoise, prism:denoise:enabled or a 'denoised' "
                                         "render var) but " + capabilities.denoisingNote);
        }
        // Loading phases (materials, textures) report to the renderer's model,
        // and its diagnostics go to standard error, also from this thread.
        prism::RendererContext& context = *renderer.context();
        for (auto const& name : o.ignoredCacheSettings)
            context.logger().debug("cache", name + " in the scene's render settings sets the machine-wide cache "
                                   "policy, which a scene cannot set; ignored\n");
        progress.SetModel(&context.progress());
        // The printer outlives the renderer: it stops reading the model first.
        struct ModelRelease {
            ProgressPrinter& printer;
            ~ModelRelease() { printer.SetModel(nullptr); }
        } modelRelease{progress};
        prism::progress::Bind progressBinding(&context.progress());
        prism::logging::Bind logBinding(&context.logger());
        // Before anything loads: materials, lights and textures convert into
        // the working space as they are read.
        const prism::ColorInfo color = renderer.color();
        if (o.banner) prism::cli::WriteBanner(prism::cli::BannerColorBlock(color));
        const double stageSeconds = seconds();
        for (auto const& view : views) {
            if (view.width <= 0 || view.height <= 0 ||
                static_cast<uint64_t>(view.dataWidth) * view.dataHeight > std::numeric_limits<unsigned>::max() / 4)
                throw std::runtime_error("Authored render resolution is invalid or too large");
            if (view.camera.IsEmpty() && !explicitCamera && !preview && !backdropCamera &&
                !(nativeGltf && !o.camera.empty()))
                throw std::runtime_error("Render product <" + view.path.GetString() + "> has no camera");
        }
        // The cameras, checked before the scene loads: USD cameras with their
        // exposure (UsdGeomCamera exposure, exposure:iso, :time, :fStop and
        // :responsivity, which scales the colour as the Hydra delegate's
        // exposure compensation does), or the explicit look-at camera.
        auto stageCamera = [&](prism::output::RenderProductRequest const& view, prism::Shutter const& motion) {
            prism::CameraDesc desc = prism::usd::LoadCamera(stage, view.camera, time, motion);
            // The file's vertical field of view (or magnification) with the image's aspect ratio.
            if (isGltf) desc.horizontalAperture = desc.verticalAperture * float(view.width) / float(view.height);
            return desc;
        };
        auto cameraFor = [&](prism::output::RenderProductRequest const& view) {
            // A glTF camera or the backdrop's, set after the scene loads.
            if ((nativeGltf && !o.camera.empty()) || backdropCamera) return prism::CameraDesc{};
            if (!view.camera.IsEmpty()) {
                if (!stage) throw std::runtime_error("--camera prim paths require a USD scene");
                return stageCamera(view, {});
            }
            GfCamera camera;
            auto asGf = [](Float3 v) { return GfVec3d(v.x(),v.y(),v.z()); };
            GfMatrix4d viewMatrix(1); viewMatrix.SetLookAt(asGf(*o.cameraPosition), asGf(*o.cameraTarget), asGf(o.cameraUp));
            camera.SetTransform(viewMatrix.GetInverse());
            camera.SetPerspectiveFromAspectRatioAndFieldOfView(double(view.width)/view.height, o.verticalFov, GfCamera::FOVVertical);
            camera.SetFocusDistance(o.focusDistance);
            const float radius = o.focusDistance * std::tan(deg2rad(o.defocusAngle/2));
            camera.SetFStop(radius > 0 ? camera.GetFocalLength()*0.1f/(2*radius) : 0);
            camera.SetClippingRange(GfRange1f(0.001f, 1e30f));
            return prism::usd::CameraFromGf(camera);
        };
        // The preview's camera comes with its scene, below.
        std::vector<prism::CameraDesc> cameras;
        if (!preview)
            for (auto const& view : views) cameras.push_back(cameraFor(view));
        // Motion blur: each view's shutter (--shutter, else its camera's);
        // the loader samples motion over all of them. Off (one instant, the
        // image as without motion blur) with --motion-blur false, the render
        // settings' disableMotionBlur, a closed shutter or no --time.
        std::vector<prism::Shutter> shutters(cameras.size());
        prism::Shutter loadShutter;
        for (size_t i = 0; i < cameras.size(); ++i) {
            prism::Shutter shutter = o.shutter ? *o.shutter : cameras[i].shutter.value_or(prism::Shutter{});
            if (!o.motionBlur || views[i].disableMotionBlur) shutter = prism::Shutter{};
            if (prism::motion::Open(shutter) && !time.IsNumeric()) {
                std::cerr << "PrismRT: motion blur needs a frame time (--time); rendering one instant\n";
                shutter = prism::Shutter{};
            }
            shutters[i] = shutter;
            if (!prism::motion::Open(shutter)) continue;
            if (!prism::motion::Open(loadShutter)) loadShutter = shutter;
            loadShutter.open = std::min(loadShutter.open, shutter.open);
            loadShutter.close = std::max(loadShutter.close, shutter.close);
        }
        for (size_t i = 0; i < cameras.size(); ++i) {
            if (prism::motion::Open(shutters[i]) && !views[i].camera.IsEmpty())
                cameras[i] = stageCamera(views[i], shutters[i]);
            cameras[i].shutter = shutters[i];
        }
        // A GPU device is created while the scene loads: it then translates and compiles material shaders as the
        // materials compile, and its raygen shader, instead of after the load.
        // The session takes it below; its fallback (the CPU device and the
        // note why) and errors are those createSession has. --device cpu, the
        // GPU program report and PRISM_CLI_EARLY_DEVICE=0 create none here.
        struct EarlyDevice {
            std::unique_ptr<prism::device::RenderDevice> device;
            std::string note;
        };
        struct EarlyDeviceJob {
            std::future<EarlyDevice> job;
            // Not taken (the load failed): its background compiles stop before it goes.
            ~EarlyDeviceJob()
            {
                if (!job.valid()) return;
                try {
                    if (EarlyDevice created = job.get(); created.device) created.device->CancelPreparation();
                } catch (...) {
                }
            }
        } earlyDevice;
        // Before the scene loads its textures (GPU texture copies).
        prism::device::RequestTextureCopiesFor(o.device);
        // The render settings that select GPU kernel features, known before
        // the scene loads: a GPU device compiles the matching raygen shader
        // while the materials still compile.
        if (auto const& signal = context.varyingEmitters())
            signal->NoteSettings({o.honorDoubleSided, o.textureStreaming});
        const char* programReport = std::getenv("PRISM_GPU_PROGRAM_REPORT");
        const char* earlySetting = std::getenv("PRISM_CLI_EARLY_DEVICE");
        if (o.device != prism::device::DevicePreference::Cpu && !(programReport && *programReport == '1') &&
            !(earlySetting && std::string_view(earlySetting) == "0")) {
            // Classes the materials compile while the device is created are
            // translated early and kept for it (ProgramEvents::Hold): the
            // device subscribes only at the end of its creation.
            auto programHold = prism::material::ProgramEvents::Hold(renderer.context()->programEvents());
            earlyDevice.job = std::async(std::launch::async, [preference = o.device, context = renderer.context(),
                                                              programHold = std::move(programHold)]() mutable {
                prism::logging::Bind logBinding(&context->logger());
                prism::progress::Bind progressBinding(&context->progress());
                prism::load_profile::Scope profile("device.create");
                EarlyDevice created;
                created.device = prism::device::CreateDevice(preference, context->deviceOptions(), &created.note);
                programHold.reset();
                return created;
            });
        }
        progress.Stage("Loading scene");
        // The scene, through the public API: the loaders add to it and its
        // commit converts meshes, compiles materials and builds the
        // acceleration structure.
        prism::SceneOptions sceneOptions;
        // Subdivision surfaces and load-time displacement (USD meshes; OBJ
        // faces their MTL disp displaces).
        sceneOptions.subdivisionLevel = prism::defaults::ClampSubdivisionLevel(o.subdivisionLevel);
        sceneOptions.subdivisionMaxFaces = uint64_t(prism::defaults::ClampFaces(o.subdivisionMaxFaces));
        sceneOptions.subdivisionBudgetFaces = uint64_t(prism::defaults::ClampFaces(o.subdivisionBudgetFaces));
        sceneOptions.displacementLevel = prism::defaults::ClampSubdivisionLevel(o.displacementLevel);
        sceneOptions.displacementMaxFaces = uint64_t(prism::defaults::ClampFaces(o.displacementMaxFaces));
        sceneOptions.defaultCurveWidth = o.defaultCurveWidth;
        sceneOptions.sharedTangents = o.sharedTangents;
        sceneOptions.bvhQuality = o.bvhQuality;
        // Auto media units convert with the scene's metres per unit (the USD
        // stage's; glTF and OBJ 1) unless set.
        sceneOptions.metersPerUnit = double(o.metersPerUnit);
        sceneOptions.strict = o.strict;
        sceneOptions.materialOutputs = o.materialAovs;
        // A scene with no lights, emissive geometry or environment would render
        // black: usdview's default dome. The Hydra delegate applies the host's
        // dome whenever the stage has no lights (scene_bridge.cpp
        // _ApplyDefaultDome), since the host asked for it.
        // Its texture is USD's default dome texture (prism::DefaultDomeTexture).
        sceneOptions.defaultDome = o.defaultDome;
        prism::Scene scene = renderer.createScene(sceneOptions);
        std::string previewNote;
        if (preview) {
            prism::MaterialDesc material;
            material.kind = prism::MaterialDesc::Kind::MaterialXFile;
            material.path = o.material;
            material.materialName = o.materialName;
            prism::usd::MaterialPreviewOptions previewOptions;
            previewOptions.time = time;
            // A .mtl file: one of its materials, converted to MaterialX.
            std::optional<prism::obj::MtlMaterial> mtl;
            if (prism::obj::IsMtlFile(o.material)) {
                prism::obj::MtlMaterialOptions mtlOptions;
                mtlOptions.name = o.materialName;
                mtlOptions.exportFile = o.exportMtlx;
                mtl = prism::obj::LoadMtlMaterial(scene, o.material, mtlOptions);
                material = mtl->desc;
            } else if (!o.exportMtlx.empty()) {
                throw std::runtime_error("--export-mtlx: only the material of a .mtl file can be exported");
            }
            prism::usd::MaterialPreview loaded = prism::usd::LoadMaterialPreview(scene, material, previewOptions);
            if (mtl) {
                loaded.materialName = mtl->name;
                loaded.documentMaterials = mtl->names;
            }
            cameras.assign(views.size(), loaded.camera);
            previewNote = "Material: " + loaded.materialName + " of " + o.material;
            if (o.materialName.empty() && loaded.documentMaterials.size() > 1) {
                previewNote += " (the first of " + std::to_string(loaded.documentMaterials.size()) + ":";
                for (auto const& name : loaded.documentMaterials) previewNote += " " + name;
                previewNote += "; --material-name picks another)";
            }
            if (!o.exportMtlx.empty()) previewNote += "\nWrote " + o.exportMtlx;
        } else if (isUsd) {
            prism::usd::LoadOptions load;
            if (job) {
                load.bindingPurposes.assign(job->materialBindingPurposes.begin(), job->materialBindingPurposes.end());
                // includedPurposes: default geometry always renders; without
                // render settings, render-purpose geometry does too.
                load.includedPurposes.assign(job->includedPurposes.begin(), job->includedPurposes.end());
                if (load.includedPurposes.empty()) load.includedPurposes.push_back(UsdGeomTokens->default_);
            }
            load.time = time;
            load.shutter = loadShutter;
            // The views' shutters above already are the cameras' (or none).
            load.cameraShutters = false;
            load.cameras = false;
            // --env and --env-color replace the scene's domes.
            load.domes = !o.environmentColor && o.environment.empty();
            // The materials compile while the scene is built and its geometry converts.
            if (prism::usd::LoadDeferringMaterials(scene, stage, load).renderablePlacements() == 0)
                throw std::runtime_error("Scene contains no renderable geometry");
        }
        else if (isGltf) {
            prism::gltf::LoadOptions gltfOptions;
            gltfOptions.lightScale = o.gltfLightScale;
            gltfOptions.variant = o.gltfVariant;
            const prism::gltf::LoadResult loaded = prism::gltf::Load(scene, o.scene, gltfOptions);
            if (!o.camera.empty()) {
                // By name (the camera's, else its node's), else by index in the file.
                prism::gltf::CameraInfo const& chosen = prism::gltf::FindCamera(loaded.cameras, o.camera);
                for (size_t i = 0; i < cameras.size(); ++i) {
                    // The file's vertical field of view (or magnification) with the image's aspect ratio.
                    const auto shutter = cameras[i].shutter;
                    cameras[i] = prism::gltf::CameraForImage(chosen, unsigned(views[i].width),
                                                             unsigned(views[i].height));
                    cameras[i].shutter = shutter;
                }
            }
        }
        else if (isObj)
            prism::obj::Load(scene, o.scene);
        else throw std::runtime_error("Unsupported scene format: '" + extension + "'. Supported: .gltf, .glb, .obj, "
            "and every format OpenUSD can read (.usd, .usda, .usdc, .usdz, plus formats from OpenUSD file-format "
            "plugins found through PXR_PLUGINPATH_NAME).");
        if (backdrop) {
            // The studio backdrop (prism/backdrop.h) under the loaded geometry: it lights the scene
            // in place of its lights and domes; --env and --env-color replace its dome.
            prism::BackdropOptions backdropOptions;
            backdropOptions.style = o.backdrop;
            backdropOptions.shape = o.backdropShape;
            backdropOptions.upAxis = o.backdropUpAxis.value_or(
                stage && UsdGeomGetStageUpAxis(stage) == UsdGeomTokens->z ? prism::UpAxis::Z : prism::UpAxis::Y);
            backdropOptions.azimuth = o.backdropAzimuth;
            backdropOptions.bounds = o.backdropBounds;
            backdropOptions.aspectRatio = double(views.front().width) / double(views.front().height);
            backdropOptions.dome = !o.environmentColor && o.environment.empty();
            if (!backdropCamera && !cameras.empty() && !cameras.front().cameraToWorld.empty()) {
                // The scene's or the command line's camera: the open side turns to face it, so
                // that the wall stays behind the subject (at the frame time's sample).
                auto const& samples = cameras.front().cameraToWorld;
                size_t nearest = 0;
                for (size_t i = 1; i < samples.size(); ++i)
                    if (std::abs(samples[i].time) < std::abs(samples[nearest].time)) nearest = i;
                prism::Matrix4d const& toWorld = samples[nearest].value;
                backdropOptions.facing = std::array<double, 3>{toWorld[3][0], toWorld[3][1], toWorld[3][2]};
            }
            const prism::Backdrop added = prism::AddBackdrop(scene, backdropOptions);
            if (backdropCamera)
                for (size_t i = 0; i < cameras.size(); ++i) {
                    const auto shutter = cameras[i].shutter;
                    cameras[i] = prism::BackdropCamera(added.bounds, added.upAxis,
                                                       double(views[i].width) / double(views[i].height),
                                                       added.azimuth);
                    cameras[i].shutter = shutter;
                }
            previewNote = std::string("Backdrop: ") + prism::BackdropStyleName(added.style) +
                (added.shape == prism::BackdropShape::Wall ? ", wall" : "") + ", up axis " +
                prism::UpAxisName(added.upAxis);
            if (added.azimuth != 0.0) {
                std::ostringstream azimuth;
                azimuth << added.azimuth;
                previewNote += ", azimuth " + azimuth.str();
            }
        }
        if (o.environmentColor) {
            // A constant dome of that radiance (linear Rec.709), times 2^--env-exposure.
            scene.addEnvironment(prism::ConstantEnvironment(*o.environmentColor, o.exposure));
        } else if (!o.environment.empty()) {
            // As an untransformed USD dome of the file at intensity 1: the
            // texels times 2^--env-exposure.
            scene.addEnvironment(prism::EnvironmentFromFile(o.environment, o.exposure));
        }
        progress.Stage("Building the scene");
        const prism::CommitResult committed = scene.commit();
        // The scene has listed its cache entries: the start trim may run.
        prism::cache::ScheduleStartTrim();
        // Materials that failed to load render magenta; the run still writes its
        // image, then exits 1. A texture that is missing or unreadable is only
        // reported (docs/hydra_settings.md, "Strict mode").
        std::vector<std::string> materialErrors;
        size_t failedMaterials = 0;
        for (auto const& diagnostic : scene.diagnostics())
            if (diagnostic.level == prism::DiagnosticLevel::Error && diagnostic.category == "material") {
                materialErrors.push_back(diagnostic.message);
                if (diagnostic.materialLoadFailed) ++failedMaterials;
            }
        progress.Stage("");
        if (prism::load_profile::Enabled())
            prism::load_profile::Mark("cli.committed", "meshes=" + std::to_string(committed.meshes) + " vertices=" +
                std::to_string(committed.vertices) + " triangles=" + std::to_string(committed.triangles));
        if (!previewNote.empty()) std::cout << previewNote << '\n';
        if (const char* report = std::getenv("PRISM_GPU_PROGRAM_REPORT"); report && *report == '1') {
            // Diagnostics without a GPU device (an internal hook).
            if (!prism::device::ReportGpuPrograms(prism::detail::SceneAccess::committed(scene), std::cout,
                                                  context.varyingEmitters().get()))
                std::cerr << "PrismRT: this build has no Vulkan device\n";
            return 0;
        }

        // The session: the device, the render settings and the camera of
        // each view.
        prism::SessionOptions sessionOptions;
        sessionOptions.device = o.device;
        sessionOptions.progressive.cpuWorkerPriority = o.cpuWorkerPriority;
        sessionOptions.progressive.cpuReservedThreads = o.cpuReservedThreads;
        prism::RenderSettings& settings = sessionOptions.settings;
        settings.samples = o.samples;
        settings.adaptiveThreshold = o.adaptiveThreshold;
        settings.adaptiveMinSamples = o.adaptiveMinSamples;
        settings.maxDepth = o.depth;
        settings.rouletteDepth = o.roulette;
        settings.seed = o.seed;
        settings.sampleClamp = o.clamp;
        settings.exposure = o.renderExposure;
        settings.indirectClamp = o.indirectClamp;
        settings.directClamp = o.directClamp;
        settings.environmentMis = o.environmentSampling == "mis";
        settings.textureFiltering = o.textureFiltering == "bilinear" ? prism::TextureFiltering::Bilinear
                                                                    : prism::TextureFiltering::Filtered;
        settings.honorDoubleSided = o.honorDoubleSided;
        settings.domeCameraVisibility = o.domeCameraVisibility;
        settings.pixelSampling = o.pixelCenters ? prism::PixelSampling::Center : prism::PixelSampling::Random;
        settings.nee = o.nee;
        settings.textureStreaming = o.textureStreaming;
        settings.gpuTextureBudgetMiB = o.gpuTextureBudgetMiB;
        settings.gpuTexturePrecision = o.gpuTexturePrecision;
        prism::defaults::ParseGpuTextureFilter(o.gpuTextureFilter, &settings.gpuTextureFilter);
        settings.debugContributions = o.contributions;
        sessionOptions.cameraDesc = cameras.front();
        std::vector<std::string> materialAovNames;
        for (auto const& output : o.materialAovs) materialAovNames.push_back(output.name);
        sessionOptions.materialAovs = materialAovNames;
        progress.Stage("Creating the render device");
        prism::Session session = earlyDevice.job.valid()
            ? prism::detail::SessionAccess::createWithDevice(renderer.context(), scene, sessionOptions,
                  [&](std::string* note) {
                      EarlyDevice created = earlyDevice.job.get();
                      *note = std::move(created.note);
                      return std::move(created.device);
                  })
            : renderer.createSession(scene, sessionOptions);
        progress.Stage("");
        const prism::DeviceInfo deviceInfo = session.device();
        std::cout << "Rendering on " << DeviceName(deviceInfo.kind) << " device: " << deviceInfo.name << '\n';
        const double loadSeconds = seconds();
        using prism::output::AovKind;
        double renderSeconds = 0, meanSamples = o.samples, fractionAtMaxSamples = 1.0;
        double denoiseMilliseconds = 0;
        std::string denoiserName; // the last denoise's (for the profile)
        bool timeLimitReached = false;
        prism::RenderResult result;
        for (size_t index = 0; index < views.size(); ++index) {
            auto const& view = views[index];
            // Products that differ only in their vars share one render: the
            // first renders what all of them ask for.
            const bool newView = index == 0 || !view.SameView(views[index - 1]);
            std::vector<prism::Aov> aovs;
            bool denoise = o.denoise == "replace";
            bool traced = false;
            if (newView) {
                for (size_t other = index; other < views.size() && views[other].SameView(view); ++other)
                    for (auto const& var : views[other].vars) {
                        auto const* info = prism::output::FindAov(var.kind);
                        const auto aov = prism::output::PublicAov(var.kind);
                        if (!info || !aov) continue;
                        if (!info->standalone) {
                            std::cerr << "PrismRT: render var <" << var.path << "> ('" << var.sourceName
                                      << "') is only available in the Hydra delegate; skipped\n";
                            continue;
                        }
                        denoise |= var.kind == AovKind::Denoised;
                        traced |= prism::output::ColorAov(var.kind) || prism::output::LightAov(var.kind);
                        if (std::find(aovs.begin(), aovs.end(), *aov) == aovs.end()) aovs.push_back(*aov);
                    }
                result = prism::RenderResult{};
            }
            if (newView && !aovs.empty()) {
                session.setAovs(aovs);
                if (denoise) session.setDenoise(o.denoiseSettings, o.denoise == "replace");
                else session.setDenoise(std::nullopt);
                session.setCamera(cameras[index]);
                std::optional<prism::Window> window;
                if (!view.FullDataWindow())
                    window = prism::Window{unsigned(view.dataX), unsigned(view.dataY), unsigned(view.dataWidth),
                                           unsigned(view.dataHeight)};
                session.resize(unsigned(view.width), unsigned(view.height), window, view.pixelAspectRatio,
                               prism::output::PublicConformPolicy(view.aspectRatioConformPolicy));
                // The limit covers all of the views together.
                prism::RenderSettings viewSettings = settings;
                viewSettings.timeLimitSeconds = o.timeLimit > 0 ? std::max(1e-6, o.timeLimit - renderSeconds) : 0.0;
                session.setSettings(viewSettings);
                if (traced)
                    progress.BeginRender(o.adaptiveThreshold > 0,
                        views.size() > 1 ? "view " + std::to_string(index + 1) + "/" + std::to_string(views.size()) : "",
                        viewSettings.timeLimitSeconds);
                result = session.render([&](prism::ProgressInfo const& info) {
                    progress.Update(info);
                    return true;
                });
                if (traced) progress.EndRender();
                renderSeconds += result.renderSeconds;
                if (result.traced) {
                    meanSamples = result.meanSamples;
                    fractionAtMaxSamples = result.fractionAtMaxSamples;
                    timeLimitReached |= result.timeLimitReached;
                }
                if (!result.denoiser.empty()) {
                    denoiserName = result.denoiser;
                    denoiseMilliseconds += result.denoiseMilliseconds;
                    std::cout << "Denoised " << view.dataWidth << "x" << view.dataHeight << " in "
                              << result.denoiseMilliseconds << " ms with " << denoiserName << " ("
                              << prism::device::ToString(o.denoiseSettings.quality) << " quality"
                              << (o.denoiseSettings.prefilter ? ", prefiltered guides" : "") << ")\n";
                }
            }
            // EXR: every layer, linear working space, tagged. Other formats:
            // the colour display-encoded through the view, exactly once.
            std::vector<std::string> warnings;
            // The SDK's product writer, on the product as ResolveRenderSettings describes it.
            prism::usd::WriteProductOptions writeOptions;
            writeOptions.materialAovs = materialAovNames;
            if (!prism::usd::WriteProduct(prism::usd::detail::PublicProduct(view), result, renderer, writeOptions,
                                          &warnings)) {
                for (auto const& warning : warnings) std::cerr << "PrismRT: " << warning << '\n';
                std::cerr << "PrismRT: nothing to write to " << view.output << '\n';
                continue;
            }
            for (auto const& warning : warnings) std::cerr << "PrismRT: " << warning << '\n';
            std::cout << "Rendered " << view.dataWidth << "x" << view.dataHeight;
            if (!view.FullDataWindow())
                std::cout << " (data window of " << view.width << "x" << view.height << ")";
            std::cout << " at " << o.samples << " spp";
            if (o.adaptiveThreshold > 0 || timeLimitReached)
                std::cout << " (" << (o.adaptiveThreshold > 0 ? "adaptive, " : "") << "mean " << meanSamples
                          << ", " << 100.0 * fractionAtMaxSamples << "% of pixels at the maximum"
                          << (timeLimitReached ? ", stopped by the time limit" : "") << ")";
            std::cout << " to " << view.output << '\n';
        }
        const double outputSeconds = seconds() - loadSeconds - renderSeconds;
        const prism::RendererStats stats = renderer.stats();
        const char* profileEnv = std::getenv("PRISM_PROFILE");
        if (o.profile || (profileEnv && *profileEnv == '1')) {
        std::cout << "[PrismProfile] {\"stageSeconds\":" << stageSeconds
                  << ",\"loadSeconds\":" << loadSeconds
                  << ",\"renderSeconds\":" << renderSeconds
                  << ",\"meanSamples\":" << meanSamples
                  << ",\"fractionAtMaxSamples\":" << fractionAtMaxSamples
                  << ",\"timeLimitReached\":" << (timeLimitReached ? "true" : "false")
                  << ",\"outputSeconds\":" << outputSeconds
                  << ",\"denoiseMilliseconds\":" << denoiseMilliseconds
                  << ",\"denoiser\":\"" << denoiserName << "\""
                  << ",\"textureFiltering\":\"" << o.textureFiltering << "\""
                  << ",\"texturePrepareCalls\":" << stats.texturePrepareCalls
                  << ",\"textureMemoryCacheHits\":" << stats.textureMemoryCacheHits
                  << ",\"textureDiskCacheHits\":" << stats.textureDiskCacheHits
                  << ",\"textureSourceBytesHashed\":" << stats.textureSourceBytesHashed
                  << ",\"texturePreparationWorkerSeconds\":" << stats.texturePreparationNanoseconds / 1e9
                  << ",\"textureTileBytesRead\":" << stats.textureTileBytesRead
                  << ",\"textureNativeTileBytesRead\":" << stats.textureNativeTileBytesRead
                  << "}\n";
        }
        // PRISM_RENDER_PROFILE: where the render's time went.
        if (const std::string report = prism::profiling::Report(renderSeconds); !report.empty())
            std::cout << report;
        // Some problems were printed while loading, some only recorded.
        for (auto const& message : materialErrors) std::cerr << "PrismRT: " << message << '\n';
        // Without the MaterialX libraries or the MDL SDK no material compiles,
        // and the scene's materials share one error material: a count of
        // failed materials would understate it.
        if (failedMaterials > 0 && prism::materials::MaterialEnvironmentFailed()) {
            std::cerr << "PrismRT: exit code is 1 because materials could not be compiled (see the error above): "
                      << "every material renders with the magenta error material; the image was written\n";
            return 1;
        }
        if (failedMaterials > 0) {
            std::cerr << "PrismRT: exit code is 1 because " << failedMaterials << " material"
                      << (failedMaterials == 1 ? "" : "s") << " failed to load (rendered with the magenta error "
                      << "material); the image was written (see the errors above)\n";
            return 1;
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "PrismRT: " << error.what() << '\n';
        return 1;
    }
}
