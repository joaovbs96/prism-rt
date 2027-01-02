// prismrt._prism: nanobind bindings of the public C++ API (include/prism/*.h)
// over the shared prism.dll, with the glTF, OBJ and image-writing modules
// (docs/python.md). A thin layer: one class per
// C++ class or struct, snake_case names; the Pythonic API (keyword
// arguments, names, params, from_dict) is the pure-Python package around it.
//
// GIL: released in every call that can take long or wait for a
// render thread; callbacks take it on the C++ threads they run on. Blocking
// calls (commit, render, wait) wait in 100 ms slices and turn Ctrl-C into a
// cancel.

#include "bindings.h"

#ifdef __linux__
#include <tbb/global_control.h>
// Classic TBB gives its version here, oneTBB only in version.h. That header is
// not read for classic TBB: it could be the one of a oneTBB in the system.
#if !defined(TBB_INTERFACE_VERSION) && __has_include(<tbb/version.h>)
#include <tbb/version.h>
#endif
// tbb::attach came with oneTBB 2021.6. Older versions, classic TBB among them,
// do not open libtcm (oneTBB 2021.11 and later do) and need no handle.
#if defined(TBB_INTERFACE_VERSION) && TBB_INTERFACE_VERSION >= 12060
#define PRISM_KEEP_TBB_UNTIL_PROCESS_END
#endif
#endif

namespace prism::python {

namespace {

// ── Errors: prismrt.Error and its subclasses live in prismrt/errors.py,
// which hands them over at import (_set_error_classes).
nb::object& ErrorClasses()
{
    static nb::object* classes = new nb::object();  // leaked: outlives finalization
    return *classes;
}

const char* ErrorCodeName(ErrorCode code)
{
    switch (code) {
    case ErrorCode::InvalidArgument: return "InvalidArgument";
    case ErrorCode::InvalidHandle: return "InvalidHandle";
    case ErrorCode::NotFound: return "NotFound";
    case ErrorCode::Unsupported: return "Unsupported";
    case ErrorCode::DeviceLost: return "DeviceLost";
    case ErrorCode::OutOfMemory: return "OutOfMemory";
    case ErrorCode::Cancelled: return "Cancelled";
    case ErrorCode::Internal: return "Internal";
    }
    return "Internal";
}

void RaiseError(ErrorCode code, const char* message)
{
    nb::object& classes = ErrorClasses();
    if (classes.is_valid()) {
        PyObject* cls = PyDict_GetItemString(classes.ptr(), ErrorCodeName(code));
        if (cls) {
            PyErr_SetString(cls, message);
            return;
        }
    }
    PyErr_SetString(PyExc_RuntimeError, message);
}

} // namespace

[[noreturn]] void Throw(ErrorCode code, std::string const& message) { throw prism::Error(code, message); }

void SetField(nb::handle object, nb::handle name, nb::handle value)
{
    if (PyObject_SetAttr(object.ptr(), name.ptr(), value.ptr()) == 0) return;
    nb::python_error error;
    if (!error.matches(PyExc_TypeError)) throw error;
    const std::string text = nb::cast<std::string>(nb::str(error.value()));
    std::string message = nb::cast<std::string>(object.type().attr("__name__")) + "." +
                          nb::cast<std::string>(nb::str(name)) + ": ";
    // The setter's signature in nanobind's message: "(self, arg: float, /) -> None".
    constexpr std::string_view begin = "(self, arg: ", end = ", /)";
    const size_t first = text.find(begin);
    const size_t last = first == std::string::npos ? first : text.find(end, first);
    message += last == std::string::npos
        ? text
        : "expected " + text.substr(first + begin.size(), last - first - begin.size()) + ", got " +
              nb::cast<std::string>(value.type().attr("__name__"));
    throw nb::type_error(message.c_str());
}

std::string Normalized(std::string_view name)
{
    std::string out;
    for (char c : name)
        if (c != '_' && c != '-' && c != ' ') out += char(std::tolower((unsigned char)c));
    return out;
}

void BindModule(nb::module_& m)
{
    m.doc() = "PrismRT's public C++ API (include/prism/*.h); use the prismrt package.";

    nb::register_exception_translator([](std::exception_ptr const& p, void*) {
        try {
            std::rethrow_exception(p);
        } catch (prism::Error const& error) {
            RaiseError(error.code(), Utf8Text(error.what()).c_str());
        } catch (std::system_error const& error) {
            PyErr_SetString(PyExc_RuntimeError, Utf8Text(error.what()).c_str());
        }
    });
    m.def("_set_field", &SetField, "object"_a, "name"_a, "value"_a.none(),
          "object.name = value; a TypeError names the field (the package's keywords).");
    m.def("_set_error_classes", [](nb::dict classes) { ErrorClasses() = classes; },
          "Hands over the exception classes by code name (prismrt/errors.py).");

    // The built-in defaults every front end starts from (include/prism/defaults.h).
    m.def(
        "_defaults",
        [] {
            nb::dict d;
            d["samples"] = defaults::kSamplesPerPixel;
            d["adaptive_threshold"] = defaults::kAdaptiveThreshold;
            d["adaptive_min_samples"] = defaults::kAdaptiveMinSamples;
            d["time_limit_seconds"] = defaults::kTimeLimitSeconds;
            d["max_depth"] = defaults::kMaxDepth;
            d["roulette_depth"] = defaults::kRouletteDepth;
            d["max_volume_depth"] = defaults::kMaxVolumeDepth;
            d["seed"] = defaults::kSeed;
            d["indirect_clamp"] = defaults::kIndirectClamp;
            d["direct_clamp"] = defaults::kDirectClamp;
            d["sample_clamp"] = defaults::kSampleClamp;
            d["exposure"] = defaults::kExposure;
            d["pixel_centers"] = defaults::kPixelCenters;
            d["pixel_filter"] = defaults::kPixelFilter;
            d["width"] = defaults::kWidth;
            d["height"] = defaults::kHeight;
            d["working_space"] = defaults::kWorkingSpace;
            d["untagged_colors"] = defaults::kUntaggedColors;
            d["media_units"] = defaults::kMediaUnits;
            d["default_dome"] = defaults::kDefaultDome;
            d["motion_blur"] = defaults::kMotionBlur;
            d["subdivision_level"] = defaults::kSubdivisionLevel;
            d["subdivision_max_faces"] = defaults::kSubdivisionMaxFaces;
            d["subdivision_budget_faces"] = defaults::kSubdivisionBudgetFaces;
            d["displacement_level"] = defaults::kDisplacementLevel;
            d["displacement_max_faces"] = defaults::kDisplacementMaxFaces;
            d["default_curve_width"] = defaults::kDefaultCurveWidth;
            d["curve_acceleration"] = defaults::kCurveAcceleration;
            d["texture_size_limit"] = defaults::kTextureSizeLimit;
            d["gpu_texture_budget_mib"] = defaults::kGpuTextureBudgetMiB;
            d["gpu_texture_precision"] = defaults::kGpuTexturePrecision;
            d["gpu_texture_filter"] = defaults::kGpuTextureFilter;
            d["texture_streaming"] = defaults::kTextureStreaming;
            d["sss_fallback"] = defaults::kSssFallback;
            d["materialx_repairs"] = defaults::kMaterialxRepairs;
            d["compile_mode"] = defaults::kCompileMode;
            d["bvh_quality"] = defaults::kBvhQuality;
            d["df_table_sdk_filter"] = defaults::kDfTableSdkFilter;
            d["emissive_sphere_nee"] = defaults::kEmissiveSphereNee;
            d["separate_dome"] = defaults::kSeparateDome;
            d["viewport_denoise"] = defaults::kViewportDenoise;
            d["final_denoise"] = defaults::kFinalDenoise;
            d["denoise_memory_budget_mib"] = defaults::kDenoiseMemoryBudgetMiB;
            return d;
        },
        "The built-in defaults of every front end (include/prism/defaults.h), by snake_case name.");

    // The defaults the PRISM_* environment variables give (EnvironmentDefaults()).
    m.def(
        "_environment_defaults",
        [] {
            EnvironmentDefaultValues const& e = EnvironmentDefaults();
            nb::dict d;
            d["subdivision_level"] = e.subdivisionLevel;
            d["subdivision_max_faces"] = e.subdivisionMaxFaces;
            d["subdivision_budget_faces"] = e.subdivisionBudgetFaces;
            d["displacement_level"] = e.displacementLevel;
            d["displacement_max_faces"] = e.displacementMaxFaces;
            d["default_curve_width"] = e.defaultCurveWidth;
            d["curve_acceleration"] = nb::cast(e.curveAcceleration);
            d["shared_tangents"] = nb::cast(e.sharedTangents);
            d["bvh_quality"] = nb::cast(e.bvhQuality);
            d["mnee"] = nb::cast(e.mnee);
            d["caustic_pass"] = nb::cast(e.causticPass);
            d["pixel_centers"] = e.pixelCenters;
            d["pixel_filter"] = nb::cast(e.pixelFilter);
            d["texture_size_limit"] = e.textureSizeLimit;
            d["gpu_texture_budget_mib"] = e.gpuTextureBudgetMiB;
            d["gpu_texture_precision"] = e.gpuTexturePrecision;
            d["gpu_texture_filter"] = nb::cast(e.gpuTextureFilter);
            d["device"] = nb::cast(e.device);
            d["texture_streaming"] = e.textureStreaming;
            d["cpu_worker_priority"] = nb::cast(e.cpuWorkerPriority);
            d["cpu_reserved_threads"] = e.cpuReservedThreads;
            d["keep_pass_scratch"] = e.keepPassScratch;
            d["denoise_memory_budget_mib"] = e.denoiseMemoryBudgetMiB;
            return d;
        },
        "The defaults the PRISM_* environment variables give (EnvironmentDefaults()), by snake_case name.");

    BindTypes(m);
    BindDescriptions(m);
    BindSessionSettings(m);
    BindRendererOptions(m);
    BindImages(m);
    BindSessionResults(m);
    BindRenderer(m);
    BindScene(m);
    BindSession(m);
    BindLoaders(m);
}

} // namespace prism::python

#ifdef PRISM_KEEP_TBB_UNTIL_PROCESS_END
namespace {

// Keeps oneTBB's scheduler, and with it the libraries oneTBB opened, until the
// process is gone. oneTBB opens libtcm.so.1 where the system has one. exit()
// first drops the main thread's reference to the scheduler and then runs
// libtcm's own exit handler, while the last worker thread to end closes libtcm:
// the main thread then runs code that is no longer mapped and the process ends
// with SIGSEGV, after a complete render. Programs that show USD stages through
// Hydra, usdview and usdrecord among them, never close libtcm, and the command
// line ends well.
//
// Taken at the interpreter's exit and not at import: a handle held earlier
// would fix the scheduler's stack size, make tbb::finalize fail for other
// users of oneTBB in the process, and be inherited by forked children.
void KeepTbbUntilProcessEnd()
{
    nb::module_::import_("atexit").attr("register")(nb::cpp_function([] {
        static auto* handle = new tbb::task_scheduler_handle(tbb::attach{});  // leaked on purpose
        (void)handle;
    }));
}

} // namespace
#endif

NB_MODULE(_prism, m)
{
    // Objects the interpreter still holds at exit are released by the process.
    nb::set_leak_warnings(false);
    prism::python::WatchPythonExit();
#ifdef PRISM_KEEP_TBB_UNTIL_PROCESS_END
    KeepTbbUntilProcessEnd();
#endif
    prism::python::BindModule(m);
}
