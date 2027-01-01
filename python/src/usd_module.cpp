// prismrt._prism_usd: USD stages into a prismrt scene (prism_usd.dll;
// docs/python.md). Imported by prismrt.usd
// on first use. Stages come as files, or as stages of the same USD build in
// this process through UsdUtilsStageCache (load_cached). Built for the
// stable ABI: the pxr code is in usd_stage.cpp.

#include "common.h"

#include <nanobind/stl/array.h>
#include <nanobind/stl/map.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/pair.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/variant.h>
#include <nanobind/stl/vector.h>

#include "usd_stage.h"
#include "cli_program.h"

#include <prism/backdrop.h>
#include <prism/usd_render_settings.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#endif

#include <cstdio>
#include <map>

namespace nb = nanobind;
using namespace nb::literals;

namespace prism::python {
namespace {

using usdstage::LoadArgs;
using usdstage::StageSource;
using UsdLoadResult = usdstage::LoadOutput;
using UsdMaterialPreview = usdstage::MaterialPreviewOutput;

using MaterialOverrides = std::vector<std::pair<std::string, prism::MaterialId>>;

LoadArgs Args(std::optional<double> time, std::vector<std::string> const& bindingPurposes,
              std::vector<std::string> const& includedPurposes, bool domes, bool cameras,
              std::optional<prism::Shutter> shutter, bool cameraShutters, MaterialOverrides const& overrides,
              std::vector<std::string> const& shadowCatchers)
{
    return LoadArgs{time, bindingPurposes, includedPurposes, domes, shutter, cameras, cameraShutters, overrides,
                    shadowCatchers};
}

StageSource File(std::string const& path)
{
    StageSource source;
    source.path = path;
    return source;
}

StageSource Cached(long id)
{
    StageSource source;
    source.kind = StageSource::Kind::Cached;
    source.id = id;
    return source;
}

StageSource Layers(std::string const& root, std::string const& session)
{
    StageSource source;
    source.kind = StageSource::Kind::Layers;
    source.root = root;
    source.session = session;
    return source;
}

// The files of the loaded modules named `name` (Windows; elsewhere empty).
std::vector<std::string> LoadedModules(std::string const& name)
{
    std::vector<std::string> paths;
#if defined(_WIN32)
    HMODULE modules[2048];
    DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) return paths;
    const size_t count = std::min<size_t>(needed / sizeof(HMODULE), 2048);
    for (size_t i = 0; i < count; ++i) {
        wchar_t file[MAX_PATH * 2];
        const DWORD length = GetModuleFileNameW(modules[i], file, DWORD(std::size(file)));
        if (!length) continue;
        std::string path = Utf8(std::wstring(file, length));
        const size_t slash = path.find_last_of("\\/");
        std::string base = slash == std::string::npos ? path : path.substr(slash + 1);
        for (char& c : base) c = char(std::tolower((unsigned char)c));
        if (base == name) paths.push_back(path);
    }
#else
    (void)name;
#endif
    return paths;
}

prism::usd::ResolveRenderSettingsOptions ResolveOptions(std::string const& settingsPrim,
                                                        std::string const& outputDirectory, bool strict)
{
    prism::usd::ResolveRenderSettingsOptions options;
    options.settingsPrim = settingsPrim;
    options.outputDirectory = outputDirectory;
    options.strict = strict;
    return options;
}

// prism::usd::ResolvedRenderSettings and its products (prism/usd_render_settings.h).
void BindRenderSettings(nb::module_& m)
{
    using prism::usd::RenderProductSpec;
    using prism::usd::RenderVarSpec;
    using prism::usd::ResolvedRenderSettings;
    nb::class_<RenderVarSpec>(m, "RenderVarSpec", "A RenderVar of a product that PrismRT renders.")
        .def_ro("path", &RenderVarSpec::path, "The RenderVar prim.")
        .def_ro("name", &RenderVarSpec::name, "The image layer's name: the prim's name.")
        .def_ro("source_name", &RenderVarSpec::sourceName)
        .def_ro("aov", &RenderVarSpec::aov, "The AOV it reads; None for a source only the Hydra delegate renders.")
        .def_ro("components", &RenderVarSpec::components)
        .def("__repr__", [](RenderVarSpec const& v) { return "RenderVarSpec('" + v.path + "')"; });
    nb::class_<RenderProductSpec>(m, "RenderProductSpec",
                                  "One image: a RenderProduct, or the settings prim's own view.")
        .def_ro("path", &RenderProductSpec::path)
        .def_ro("output", &RenderProductSpec::output,
                "The productName against the output directory; empty for the view.")
        .def_ro("camera", &RenderProductSpec::camera, "The camera prim's path; empty: none.")
        .def_ro("width", &RenderProductSpec::width)
        .def_ro("height", &RenderProductSpec::height)
        .def_ro("data_window_ndc", &RenderProductSpec::dataWindowNDC, "dataWindowNDC: (xmin, ymin, xmax, ymax), y up.")
        .def_ro("data_window", &RenderProductSpec::dataWindow,
                "The pixels inside data_window_ndc, cut to the image; None: the whole image.")
        .def_ro("pixel_aspect_ratio", &RenderProductSpec::pixelAspectRatio)
        .def_ro("conform_policy", &RenderProductSpec::conformPolicy)
        .def_ro("disable_motion_blur", &RenderProductSpec::disableMotionBlur)
        .def_ro("vars", &RenderProductSpec::vars)
        .def_ro("multi_part", &RenderProductSpec::multiPart,
                "prism:output:exrMultiPart: an EXR with a part per var.")
        .def_ro("oiio_attributes", &RenderProductSpec::oiioAttributes,
                "prism:output:oiioAttributes by name: OpenImageIO attributes of the file.")
        .def("__repr__", [](RenderProductSpec const& p) {
            return "RenderProductSpec('" + p.path + "', " + std::to_string(p.width) + "x" +
                   std::to_string(p.height) + ")";
        });
    using R = ResolvedRenderSettings;
    nb::class_<R> resolved(m, "ResolvedRenderSettings",
        "A stage's RenderSettings prim as the command line applies it (resolve_render_settings). Optional "
        "fields are None unless the prim authors them; apply_to writes only the authored ones.");
    resolved.def_ro("settings_prim", &R::settingsPrim, "The RenderSettings prim; empty: the stage has none.")
        .def_ro("view", &R::view, "The prim's own camera, resolution and data window (the --output image).")
        .def_ro("products", &R::products, "Its raster RenderProducts.")
        .def_ro("included_purposes", &R::includedPurposes, "usd.load's included_purposes.")
        .def_ro("material_binding_purposes", &R::materialBindingPurposes, "usd.load's binding_purposes.")
        .def_ro("rendering_color_space", &R::renderingColorSpace)
        .def_ro("ignored_settings", &R::ignoredSettings, "Authored cache policy settings, which a scene cannot set.")
        .def_ro("warnings", &R::warnings);
#define PRISM_RESOLVED_FIELD(python, field) resolved.def_ro(python, &R::field)
    PRISM_RESOLVED_FIELD("samples", samples);
    PRISM_RESOLVED_FIELD("seed", seed);
    PRISM_RESOLVED_FIELD("sample_clamp", sampleClamp);
    PRISM_RESOLVED_FIELD("indirect_clamp", indirectClamp);
    PRISM_RESOLVED_FIELD("direct_clamp", directClamp);
    PRISM_RESOLVED_FIELD("adaptive_threshold", adaptiveThreshold);
    PRISM_RESOLVED_FIELD("adaptive_min_samples", adaptiveMinSamples);
    PRISM_RESOLVED_FIELD("time_limit_seconds", timeLimitSeconds);
    PRISM_RESOLVED_FIELD("pixel_centers", pixelCenters);
    PRISM_RESOLVED_FIELD("pixel_filter", pixelFilter);
    PRISM_RESOLVED_FIELD("sobol_groups", sobolGroups);
    PRISM_RESOLVED_FIELD("max_depth", maxDepth);
    PRISM_RESOLVED_FIELD("roulette_depth", rouletteDepth);
    PRISM_RESOLVED_FIELD("max_volume_depth", maxVolumeDepth);
    PRISM_RESOLVED_FIELD("nee_min_probability", neeMinProbability);
    PRISM_RESOLVED_FIELD("nee_from_depth", neeFromDepth);
    PRISM_RESOLVED_FIELD("light_selection", lightSelection);
    PRISM_RESOLVED_FIELD("environment_mis", environmentMis);
    PRISM_RESOLVED_FIELD("medium_guiding", mediumGuiding);
    PRISM_RESOLVED_FIELD("emissive_sphere_nee", emissiveSphereNee);
    PRISM_RESOLVED_FIELD("separate_dome", separateDome);
    PRISM_RESOLVED_FIELD("dome_folding", domeFolding);
    PRISM_RESOLVED_FIELD("mnee", mnee);
    PRISM_RESOLVED_FIELD("caustic_pass", causticPass);
    PRISM_RESOLVED_FIELD("roulette_mode", rouletteMode);
    PRISM_RESOLVED_FIELD("dome_camera_visibility", domeCameraVisibility);
    PRISM_RESOLVED_FIELD("honor_double_sided", honorDoubleSided);
    PRISM_RESOLVED_FIELD("texture_filtering", textureFiltering);
    PRISM_RESOLVED_FIELD("texture_streaming", textureStreaming);
    PRISM_RESOLVED_FIELD("texture_size_limit", textureSizeLimit);
    PRISM_RESOLVED_FIELD("gpu_texture_budget_mib", gpuTextureBudgetMiB);
    PRISM_RESOLVED_FIELD("gpu_texture_precision", gpuTexturePrecision);
    PRISM_RESOLVED_FIELD("gpu_texture_filter", gpuTextureFilter);
    PRISM_RESOLVED_FIELD("device", device);
    PRISM_RESOLVED_FIELD("denoise", denoise);
    PRISM_RESOLVED_FIELD("denoise_quality", denoiseQuality);
    PRISM_RESOLVED_FIELD("denoise_prefilter", denoisePrefilter);
    PRISM_RESOLVED_FIELD("denoise_memory_budget_mib", denoiseMemoryBudgetMiB);
    PRISM_RESOLVED_FIELD("cpu_worker_priority", cpuWorkerPriority);
    PRISM_RESOLVED_FIELD("cpu_reserved_threads", cpuReservedThreads);
    PRISM_RESOLVED_FIELD("subdivision_level", subdivisionLevel);
    PRISM_RESOLVED_FIELD("subdivision_max_faces", subdivisionMaxFaces);
    PRISM_RESOLVED_FIELD("subdivision_budget_faces", subdivisionBudgetFaces);
    PRISM_RESOLVED_FIELD("displacement_level", displacementLevel);
    PRISM_RESOLVED_FIELD("displacement_max_faces", displacementMaxFaces);
    PRISM_RESOLVED_FIELD("default_curve_width", defaultCurveWidth);
    PRISM_RESOLVED_FIELD("curve_acceleration", curveAcceleration);
    PRISM_RESOLVED_FIELD("shared_tangents", sharedTangents);
    PRISM_RESOLVED_FIELD("bvh_quality", bvhQuality);
    PRISM_RESOLVED_FIELD("meters_per_unit", metersPerUnit);
    PRISM_RESOLVED_FIELD("sss_fallback", sssFallback);
    PRISM_RESOLVED_FIELD("materialx_repairs", materialxRepairs);
    PRISM_RESOLVED_FIELD("compile_mode", compileMode);
    PRISM_RESOLVED_FIELD("untagged_colors", untaggedColors);
    PRISM_RESOLVED_FIELD("media_units", mediaUnits);
    PRISM_RESOLVED_FIELD("cache_enabled", cacheEnabled);
    PRISM_RESOLVED_FIELD("color_config", colorConfig);
    PRISM_RESOLVED_FIELD("color_working_space", colorWorkingSpace);
    PRISM_RESOLVED_FIELD("color_display", colorDisplay);
    PRISM_RESOLVED_FIELD("color_view", colorView);
    PRISM_RESOLVED_FIELD("color_output_space", colorOutputSpace);
    PRISM_RESOLVED_FIELD("exposure", exposure);
    PRISM_RESOLVED_FIELD("backdrop_azimuth", backdropAzimuth);
#undef PRISM_RESOLVED_FIELD
    // As add_backdrop takes them: names.
    resolved
        .def_prop_ro("backdrop",
                     [](R const& r) -> std::optional<std::string> {
                         if (!r.backdrop) return std::nullopt;
                         return std::string(prism::BackdropStyleName(*r.backdrop));
                     },
                     "prism:geometry:backdrop: 'none', 'light' or 'dark' (add_backdrop's style).")
        .def_prop_ro("backdrop_shape",
                     [](R const& r) -> std::optional<std::string> {
                         if (!r.backdropShape) return std::nullopt;
                         return std::string(prism::BackdropShapeName(*r.backdropShape));
                     })
        .def_prop_ro("backdrop_light_bounce",
                     [](R const& r) -> std::optional<std::string> {
                         if (!r.backdropLightBounce) return std::nullopt;
                         return std::string(prism::BackdropLightBounceName(*r.backdropLightBounce));
                     })
        .def_prop_ro("backdrop_up_axis",
                     [](R const& r) -> std::optional<std::string> {
                         if (!r.backdropUpAxis) return std::nullopt;
                         return std::string(prism::UpAxisName(*r.backdropUpAxis));
                     })
        .def("apply_to", [](R const& r, prism::RendererOptions& options) { r.ApplyTo(options); }, "options"_a,
             "Writes the authored colour, material and cache settings into the RendererOptions.")
        .def("apply_to", [](R const& r, prism::SceneOptions& options) { r.ApplyTo(options); }, "options"_a,
             "Writes the authored subdivision, displacement, tangent, BVH and metres-per-unit settings.")
        .def("apply_to", [](R const& r, prism::RenderSettings& settings) { r.ApplyTo(settings); }, "settings"_a,
             "Writes the authored sampling, path, texture and NEE settings.")
        .def("apply_to", [](R const& r, prism::SessionOptions& options) { r.ApplyTo(options); }, "options"_a,
             "Writes the device, the RenderSettings, denoising and the view's resolution, data window, pixel "
             "aspect ratio and conform policy (not its camera).")
        .def("__repr__", [](R const& r) {
            return "ResolvedRenderSettings(settings_prim='" + r.settingsPrim + "', products=" +
                   std::to_string(r.products.size()) + ")";
        });
    m.def("data_window_pixels", &prism::usd::DataWindowPixels, "data_window_ndc"_a, "width"_a, "height"_a,
          "The pixels of a width x height image whose centres lie inside dataWindowNDC (xmin, ymin, xmax, "
          "ymax; y up), top row first, cut to the image; None: the whole image.");
    m.def(
        "write_product",
        [](RenderProductSpec const& product, nb::handle result, nb::handle renderer,
           std::vector<std::string> const& materialAovs) {
            prism::RenderResult const* rendered = nullptr;
            if (!nb::try_cast<prism::RenderResult const*>(result, rendered) || !rendered)
                throw prism::Error(prism::ErrorCode::InvalidArgument, "write_product: expected a RenderResult");
            // The renderer given, else the one that rendered the result.
            if (renderer.is_none() && nb::hasattr(result, "_renderer")) renderer = result.attr("_renderer");
            PyRenderer* native = nullptr;
            if (!renderer.is_none()) {
                nb::handle object = nb::hasattr(renderer, "_native") ? nb::handle(renderer.attr("_native")) : renderer;
                nb::try_cast<PyRenderer*>(object, native);
            }
            if (!native)
                throw prism::Error(prism::ErrorCode::InvalidArgument, "write_product: pass the renderer (renderer=...)");
            prism::usd::WriteProductOptions options;
            options.materialAovs = materialAovs;
            std::vector<std::string> warnings;
            bool written = false;
            {
                nb::gil_scoped_release release;
                written = prism::usd::WriteProduct(product, *rendered, native->get(), options, &warnings);
            }
            if (!written) {
                std::string message = "nothing to write to " + product.output;
                for (auto const& warning : warnings) message += "; " + warning;
                throw prism::Error(prism::ErrorCode::InvalidArgument, message);
            }
            return warnings;
        },
        "product"_a, "result"_a, "renderer"_a = nb::none(), nb::kw_only(),
        "material_aovs"_a = std::vector<std::string>(),
        "Writes a product of a render of its view as the command line does: a layer per var (a part per var "
        "with multi_part), the product's OpenImageIO attributes, material_aovs as further layers (EXR). "
        "Returns the warnings; raises InvalidArgumentError when none of its vars was rendered.");
}

} // namespace
} // namespace prism::python

NB_MODULE(_prism_usd, m)
{
    using namespace prism::python;
    nb::set_leak_warnings(false);
    // The scene and camera types are prismrt._prism's.
    nb::module_::import_("prismrt._prism");
    m.doc() = "USD stages into a prismrt scene (prism_usd).";
    // Registered first, so it runs after the wait below (atexit runs hooks
    // in reverse order).
    WatchPythonExit();
    // Before the interpreter and the libraries go (prism::usd::WaitForBackgroundWork).
    nb::module_::import_("atexit").attr("register")(nb::cpp_function([] {
        nb::gil_scoped_release release;
        usdstage::WaitForBackgroundWork();
    }));

    // The `prismrt` command (prismrt._cli): the PrismRT program, run with
    // these arguments (the first is the program name), its exit status returned.
    m.def(
        "_cli_main",
        [](std::vector<std::string> args) {
            std::vector<char*> argv;
            for (std::string& arg : args) argv.push_back(arg.data());
            argv.push_back(nullptr);
            return RunCliProgram(int(args.size()), argv.data());
        },
        "argv"_a, nb::call_guard<nb::gil_scoped_release>(),
        "Runs the PrismRT command line with `argv` (program name first); returns its exit status.");

    nb::class_<UsdLoadResult>(m, "LoadResult")
        .def_prop_ro("mesh_placements", [](UsdLoadResult const& r) { return r.counts.meshPlacements; })
        .def_prop_ro("spheres", [](UsdLoadResult const& r) { return r.counts.spheres; })
        .def_prop_ro("volumes", [](UsdLoadResult const& r) { return r.counts.volumes; })
        .def_prop_ro("lights", [](UsdLoadResult const& r) { return r.counts.lights; })
        .def_prop_ro("domes", [](UsdLoadResult const& r) { return r.counts.domes; })
        .def_prop_ro("materials", [](UsdLoadResult const& r) { return r.counts.materials; })
        .def_prop_ro("renderable_placements", [](UsdLoadResult const& r) { return r.counts.renderablePlacements(); })
        .def_ro("cameras", &UsdLoadResult::cameras, "The stage's cameras (added to the scene) by prim path.")
        .def("__repr__", [](UsdLoadResult const& r) {
            return "LoadResult(placements=" + std::to_string(r.counts.renderablePlacements()) +
                   ", lights=" + std::to_string(r.counts.lights) + ", domes=" + std::to_string(r.counts.domes) +
                   ", materials=" + std::to_string(r.counts.materials) +
                   ", cameras=" + std::to_string(r.cameras.size()) + ")";
        });

    m.def(
        "load",
        [](PyScene& scene, std::string const& path, std::optional<double> time,
           std::vector<std::string> const& bindingPurposes, std::vector<std::string> const& includedPurposes,
           bool domes, bool cameras, std::optional<prism::Shutter> shutter, bool cameraShutters,
           MaterialOverrides const& overrides, std::vector<std::string> const& shadowCatchers) {
            const LoadArgs args = Args(time, bindingPurposes, includedPurposes, domes, cameras, shutter, cameraShutters,
                                       overrides, shadowCatchers);
            nb::gil_scoped_release release;
            return usdstage::Load(scene.get(), File(path), args);
        },
        "scene"_a, "path"_a, "time"_a = nb::none(), "binding_purposes"_a = std::vector<std::string>(),
        "included_purposes"_a = std::vector<std::string>(), "domes"_a = true, "cameras"_a = true,
        "shutter"_a = nb::none(), "camera_shutters"_a = true, "material_overrides"_a = MaterialOverrides(),
        "shadow_catchers"_a = std::vector<std::string>(),
        "Opens a USD file and adds its gprims, materials, lights, domes and cameras to the scene.");
    // prismrt.gltf.load and prismrt.obj.load through OpenUSD's plugins (_scene_files.py).
    m.def("uses_scene_file_plugin", &usdstage::UsesSceneFilePlugin, "extension"_a,
          "Whether .gltf, .glb or .obj files load through OpenUSD's file format plugin for the extension, as the "
          "command line loads them, instead of the built-in loader.");
    m.def(
        "load_gltf",
        [](PyScene& scene, std::string const& path, float lightScale, std::string const& variant, bool merge) {
            return usdstage::LoadSceneFile(scene.get(), path, {lightScale, variant}, merge);
        },
        "scene"_a, "path"_a, "light_scale"_a = 1.0f, "variant"_a = std::string(), "merge"_a = true,
        nb::call_guard<nb::gil_scoped_release>(), "prismrt._prism.load_gltf through OpenUSD's plugin.");
    m.def(
        "load_obj",
        [](PyScene& scene, std::string const& path, bool merge) {
            prism::gltf::LoadResult r = usdstage::LoadSceneFile(scene.get(), path, {}, merge);
            return ObjLoadResult{std::move(r.meshes), std::move(r.instances), r.mesh, r.instance, r.triangles,
                                 r.materials, r.failedMaterials};
        },
        "scene"_a, "path"_a, "merge"_a = true, nb::call_guard<nb::gil_scoped_release>(),
        "prismrt._prism.load_obj through OpenUSD's plugin.");
    BindRenderSettings(m);
    m.def(
        "resolve_render_settings",
        [](std::string const& path, std::string const& settingsPrim, std::string const& outputDirectory,
           bool strict) {
            const auto options = ResolveOptions(settingsPrim, outputDirectory, strict);
            nb::gil_scoped_release release;
            return usdstage::ResolveRenderSettings(File(path), options);
        },
        "path"_a, "settings_prim"_a = std::string(), "output_directory"_a = std::string(), "strict"_a = false,
        "A USD file's RenderSettings prim as the command line applies it.");
    m.def(
        "resolve_render_settings_cached",
        [](long stageId, std::string const& settingsPrim, std::string const& outputDirectory, bool strict) {
            const auto options = ResolveOptions(settingsPrim, outputDirectory, strict);
            nb::gil_scoped_release release;
            return usdstage::ResolveRenderSettings(Cached(stageId), options);
        },
        "stage_id"_a, "settings_prim"_a = std::string(), "output_directory"_a = std::string(), "strict"_a = false);
    m.def(
        "resolve_render_settings_layers",
        [](std::string const& root, std::string const& session, std::string const& settingsPrim,
           std::string const& outputDirectory, bool strict) {
            const auto options = ResolveOptions(settingsPrim, outputDirectory, strict);
            nb::gil_scoped_release release;
            return usdstage::ResolveRenderSettings(Layers(root, session), options);
        },
        "root_layer"_a, "session_layer"_a, "settings_prim"_a = std::string(), "output_directory"_a = std::string(),
        "strict"_a = false);
    m.def(
        "stage_up_axis",
        [](std::string const& path) {
            nb::gil_scoped_release release;
            return usdstage::StageUpAxis(File(path));
        },
        "path"_a, "A USD file's upAxis: 'y' or 'z'.");
    m.def(
        "load_cached",
        [](PyScene& scene, long stageId, std::optional<double> time, std::vector<std::string> const& bindingPurposes,
           std::vector<std::string> const& includedPurposes, bool domes, bool cameras,
           std::optional<prism::Shutter> shutter, bool cameraShutters, MaterialOverrides const& overrides,
           std::vector<std::string> const& shadowCatchers) {
            const LoadArgs args = Args(time, bindingPurposes, includedPurposes, domes, cameras, shutter, cameraShutters,
                                       overrides, shadowCatchers);
            nb::gil_scoped_release release;
            return usdstage::Load(scene.get(), Cached(stageId), args);
        },
        "scene"_a, "stage_id"_a, "time"_a = nb::none(), "binding_purposes"_a = std::vector<std::string>(),
        "included_purposes"_a = std::vector<std::string>(), "domes"_a = true, "cameras"_a = true,
        "shutter"_a = nb::none(), "camera_shutters"_a = true, "material_overrides"_a = MaterialOverrides(),
        "shadow_catchers"_a = std::vector<std::string>(),
        "As load(), for a stage of UsdUtils.StageCache (UsdStageCache.Id.ToLongInt()).");
    m.def(
        "load_layers",
        [](PyScene& scene, std::string const& root, std::string const& session, std::optional<double> time,
           std::vector<std::string> const& bindingPurposes, std::vector<std::string> const& includedPurposes,
           bool domes, bool cameras, std::optional<prism::Shutter> shutter, bool cameraShutters,
           MaterialOverrides const& overrides, std::vector<std::string> const& shadowCatchers) {
            const LoadArgs args = Args(time, bindingPurposes, includedPurposes, domes, cameras, shutter, cameraShutters,
                                       overrides, shadowCatchers);
            nb::gil_scoped_release release;
            return usdstage::Load(scene.get(), Layers(root, session), args);
        },
        "scene"_a, "root_layer"_a, "session_layer"_a, "time"_a = nb::none(),
        "binding_purposes"_a = std::vector<std::string>(), "included_purposes"_a = std::vector<std::string>(),
        "domes"_a = true, "cameras"_a = true, "shutter"_a = nb::none(), "camera_shutters"_a = true,
        "material_overrides"_a = MaterialOverrides(), "shadow_catchers"_a = std::vector<std::string>(),
        "As load(), for a stage over open layers (identifiers; their unsaved edits included).");
    m.def(
        "load_camera_layers",
        [](std::string const& root, std::string const& session, std::string const& camera, std::optional<double> time,
           std::optional<prism::Shutter> shutter) {
            nb::gil_scoped_release release;
            return usdstage::LoadCamera(Layers(root, session), camera, time, shutter);
        },
        "root_layer"_a, "session_layer"_a, "camera"_a, "time"_a = nb::none(), "shutter"_a = nb::none());
    m.def(
        "load_camera",
        [](std::string const& path, std::string const& camera, std::optional<double> time,
           std::optional<prism::Shutter> shutter) {
            nb::gil_scoped_release release;
            return usdstage::LoadCamera(File(path), camera, time, shutter);
        },
        "path"_a, "camera"_a, "time"_a = nb::none(), "shutter"_a = nb::none(),
        "A USD file's camera, with its exposure and shutter (with an open `shutter`, its motion samples).");
    m.def(
        "load_camera_cached",
        [](long stageId, std::string const& camera, std::optional<double> time, std::optional<prism::Shutter> shutter) {
            nb::gil_scoped_release release;
            return usdstage::LoadCamera(Cached(stageId), camera, time, shutter);
        },
        "stage_id"_a, "camera"_a, "time"_a = nb::none(), "shutter"_a = nb::none());
    nb::class_<UsdMaterialPreview>(m, "MaterialPreview")
        .def_ro("material", &UsdMaterialPreview::material, "The previewed material (added to the scene).")
        .def_ro("camera", &UsdMaterialPreview::camera, "The asset's camera (added to the scene).")
        .def_ro("camera_desc", &UsdMaterialPreview::cameraDesc)
        .def_rw("material_name", &UsdMaterialPreview::materialName,
                "The document's material that is previewed (the named one, else the first).")
        .def_rw("document_materials", &UsdMaterialPreview::documentMaterials, "All of the document's materials.")
        .def_prop_ro("renderable_placements", [](UsdMaterialPreview const& r) { return r.counts.renderablePlacements(); })
        .def_prop_ro("lights", [](UsdMaterialPreview const& r) { return r.counts.lights; })
        .def("__repr__", [](UsdMaterialPreview const& r) {
            return "MaterialPreview(material_name='" + r.materialName + "', placements=" +
                   std::to_string(r.counts.renderablePlacements()) + ", lights=" + std::to_string(r.counts.lights) + ")";
        });
    m.def(
        "load_material_preview",
        [](PyScene& scene, prism::MaterialDesc const& material, std::string const& sceneFile,
           std::optional<double> time) {
            nb::gil_scoped_release release;
            return usdstage::LoadMaterialPreview(scene.get(), material, sceneFile, time);
        },
        "scene"_a, "material"_a, "scene_file"_a = std::string(), "time"_a = nb::none(),
        "Adds the built-in material preview (the StandardShaderBall in its lit box) to the scene with the "
        "material bound to the ball's surface, and the asset's camera.");
    m.def("material_preview_scene", &usdstage::MaterialPreviewScene,
          "The shipped material preview stage (PRISM_MATERIAL_PREVIEW_SCENE overrides it).");
    m.def(
        "default_dome_texture",
        [] { return prism::DefaultDomeTexture(); },

        "usdview's default dome texture (hdx's StinsonBeach.hdr), as the CLI uses it for "
        "SceneOptions.default_dome_texture; PrismRT's own when USD's is not found.");
    m.def("pxr_version",
          [] {
              const std::array<int, 3> version = usdstage::PxrVersion();
              return nb::make_tuple(version[0], version[1], version[2]);
          },
          "The USD version prism_usd was built with, as pxr.Usd.GetVersion() reports it.");
    m.def(
        "filter_missing_pxr_warnings",
        [] { usdstage::FilterMissingPxrWarnings(); },
        "Drops OpenUSD's warnings that its Python bindings (pxr) are missing; "
        "every other diagnostic is reported as OpenUSD reports it.");
    m.def("loaded_modules", &LoadedModules, "name"_a,
          "The files of the loaded modules with this (lower-case) file name (Windows).");
}
