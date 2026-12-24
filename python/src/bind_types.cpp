// prismrt._prism: the enums, the object handles and BufferView.
#include "bindings.h"

namespace prism::python {

namespace {

DataType DataTypeOf(nb::dlpack::dtype dtype, std::string const& what)
{
    using nb::dlpack::dtype_code;
    if (dtype.lanes == 1) {
        if (dtype.code == uint8_t(dtype_code::Float) && dtype.bits == 32) return DataType::Float32;
        if (dtype.code == uint8_t(dtype_code::Float) && dtype.bits == 64) return DataType::Float64;
        if (dtype.code == uint8_t(dtype_code::Int) && dtype.bits == 32) return DataType::Int32;
        if (dtype.code == uint8_t(dtype_code::UInt) && dtype.bits == 32) return DataType::UInt32;
        if (dtype.code == uint8_t(dtype_code::UInt) && dtype.bits == 8) return DataType::UInt8;
    }
    Throw(ErrorCode::InvalidArgument,
          what + ": unsupported dtype (expected float32, float64, int32, uint32 or uint8)");
}

// The keep-alive of a view: a copy of the ndarray (a reference to the
// caller's array), released with the GIL.
std::shared_ptr<const void> KeepAlive(InputArray const& array)
{
    auto* held = new InputArray(array);
    return std::shared_ptr<const void>(array.data(), [held](const void*) {
        if (!PythonAlive()) return;  // leak during finalization
        nb::gil_scoped_acquire gil;
        delete held;
    });
}

BufferView MakeBuffer(InputArray array, uint32_t components, std::string const& what)
{
    BufferView view;
    view.type = DataTypeOf(array.dtype(), what);
    size_t values = array.size();
    if (components == 0) components = array.ndim() >= 2 ? uint32_t(values / std::max<size_t>(array.shape(0), 1)) : 1;
    if (array.ndim() == 0) values = 1;
    if (components == 0 || values % components != 0)
        Throw(ErrorCode::InvalidArgument, what + ": " + std::to_string(values) + " values do not make elements of " +
                                              std::to_string(components) + " components");
    view.components = components;
    view.count = values / components;
    view.data = array.data();
    if (view.count) view.owner = KeepAlive(array);
    return view;
}

const char* DataTypeName(DataType type)
{
    switch (type) {
    case DataType::Float32: return "float32";
    case DataType::Float64: return "float64";
    case DataType::Int32: return "int32";
    case DataType::UInt32: return "uint32";
    case DataType::UInt8: return "uint8";
    }
    return "?";
}

template <class Tag>
void BindHandle(nb::module_& m, const char* name)
{
    using H = Handle<Tag>;
    nb::class_<H>(m, name, "A handle of a scene object (0: none).")
        .def(nb::init<>())
        .def("__init__", [](H* self, uint64_t value) { new (self) H{value}; }, "value"_a)
        .def_ro("value", &H::v)
        .def("__bool__", [](H const& h) { return bool(h); })
        .def("__eq__", [](H const& a, nb::handle b) {
            H other;
            return nb::try_cast<H>(b, other) && a == other;
        })
        .def("__hash__", [](H const& h) { return std::hash<uint64_t>()(h.v); })
        .def("__repr__", [name](H const& h) { return std::string(name) + "(" + std::to_string(h.v) + ")"; });
}

} // namespace

void BindTypes(nb::module_& m)
{
    // ── Enums (the C++ names; anywhere one is taken, its name as a string is too).
    nb::enum_<ErrorCode>(m, "ErrorCode")
        .value("InvalidArgument", ErrorCode::InvalidArgument)
        .value("InvalidHandle", ErrorCode::InvalidHandle)
        .value("NotFound", ErrorCode::NotFound)
        .value("Unsupported", ErrorCode::Unsupported)
        .value("DeviceLost", ErrorCode::DeviceLost)
        .value("OutOfMemory", ErrorCode::OutOfMemory)
        .value("Cancelled", ErrorCode::Cancelled)
        .value("Internal", ErrorCode::Internal);
    nb::enum_<DataType>(m, "DataType")
        .value("Float32", DataType::Float32)
        .value("Float64", DataType::Float64)
        .value("Int32", DataType::Int32)
        .value("UInt32", DataType::UInt32)
        .value("UInt8", DataType::UInt8);
    nb::enum_<Interpolation>(m, "Interpolation")
        .value("Constant", Interpolation::Constant)
        .value("Uniform", Interpolation::Uniform)
        .value("Varying", Interpolation::Varying)
        .value("Vertex", Interpolation::Vertex)
        .value("FaceVarying", Interpolation::FaceVarying)
        .value("Instance", Interpolation::Instance);
    nb::enum_<DeviceKind>(m, "DeviceKind")
        .value("Cpu", DeviceKind::Cpu)
        .value("Vulkan", DeviceKind::Vulkan)
        .value("Metal", DeviceKind::Metal);
    nb::enum_<DevicePreference>(m, "DevicePreference")
        .value("Auto", DevicePreference::Auto)
        .value("Cpu", DevicePreference::Cpu)
        .value("Vulkan", DevicePreference::Vulkan)
        .value("Metal", DevicePreference::Metal);
    nb::enum_<ConformPolicy>(m, "ConformPolicy")
        .value("ExpandAperture", ConformPolicy::ExpandAperture)
        .value("CropAperture", ConformPolicy::CropAperture)
        .value("AdjustApertureWidth", ConformPolicy::AdjustApertureWidth)
        .value("AdjustApertureHeight", ConformPolicy::AdjustApertureHeight)
        .value("AdjustPixelAspectRatio", ConformPolicy::AdjustPixelAspectRatio);
    nb::enum_<SharedTangents>(m, "SharedTangents")
        .value("Off", SharedTangents::Off)
        .value("Auto", SharedTangents::Auto)
        .value("On", SharedTangents::On);
    nb::enum_<MneeMode>(m, "MneeMode")
        .value("Auto", MneeMode::Auto)
        .value("On", MneeMode::On)
        .value("Off", MneeMode::Off);
    nb::enum_<CausticPassMode>(m, "CausticPassMode")
        .value("Auto", CausticPassMode::Auto)
        .value("On", CausticPassMode::On)
        .value("Off", CausticPassMode::Off);
    nb::enum_<CpuWorkerPriority>(m, "CpuWorkerPriority")
        .value("Normal", CpuWorkerPriority::Normal)
        .value("Below", CpuWorkerPriority::Below);
    nb::enum_<CurveAcceleration>(m, "CurveAcceleration")
        .value("Compact", CurveAcceleration::Compact)
        .value("Balanced", CurveAcceleration::Balanced)
        .value("Fast", CurveAcceleration::Fast);
    nb::enum_<BvhQuality>(m, "BvhQuality")
        .value("Auto", BvhQuality::Auto)
        .value("Low", BvhQuality::Low)
        .value("Medium", BvhQuality::Medium)
        .value("High", BvhQuality::High);
    nb::enum_<PixelSampling>(m, "PixelSampling")
        .value("Random", PixelSampling::Random)
        .value("Center", PixelSampling::Center);
    nb::enum_<PixelFilter>(m, "PixelFilter")
        .value("BlackmanHarris", PixelFilter::BlackmanHarris)
        .value("Box", PixelFilter::Box);
    nb::enum_<TextureFiltering>(m, "TextureFiltering")
        .value("Filtered", TextureFiltering::Filtered)
        .value("Bilinear", TextureFiltering::Bilinear);
    nb::enum_<GpuTextureFilter>(m, "GpuTextureFilter")
        .value("Hardware", GpuTextureFilter::Hardware)
        .value("Reference", GpuTextureFilter::Reference);
    nb::enum_<DenoiseQuality>(m, "DenoiseQuality")
        .value("Fast", DenoiseQuality::Fast)
        .value("Balanced", DenoiseQuality::Balanced)
        .value("High", DenoiseQuality::High);
    nb::enum_<Aov>(m, "Aov",
                   "A render output (AOV). Hydra tokens (\"color\", \"cameraDepth\", \"primId\", ...) are accepted "
                   "wherever an Aov is. Depth is normalised device depth, about 1.0 everywhere in typical scenes: it "
                   "is not a distance. For the distance along the view axis use CameraDepth (\"cameraDepth\").")
        .value("Color", Aov::Color)
        .value("Depth", Aov::Depth,
                "Normalised device depth (token \"depth\"), about 1.0 for typical scenes: not a distance; see CameraDepth.")
        .value("CameraDepth", Aov::CameraDepth,
                "Distance along the view axis, in scene units (token \"cameraDepth\").")
        .value("Normal", Aov::Normal)
        .value("Neye", Aov::Neye)
        .value("Peye", Aov::Peye)
        .value("Pworld", Aov::Pworld)
        .value("St", Aov::St)
        .value("PrimId", Aov::PrimId)
        .value("ElementId", Aov::ElementId)
        .value("InstanceId", Aov::InstanceId)
        .value("Albedo", Aov::Albedo)
        .value("Diffuse", Aov::Diffuse)
        .value("Specular", Aov::Specular)
        .value("Emission", Aov::Emission)
        .value("Denoised", Aov::Denoised);
    nb::enum_<SessionState>(m, "SessionState")
        .value("Idle", SessionState::Idle)
        .value("Running", SessionState::Running)
        .value("Paused", SessionState::Paused)
        .value("Converged", SessionState::Converged)
        .value("Cancelled", SessionState::Cancelled)
        .value("Failed", SessionState::Failed);
    nb::enum_<DiagnosticLevel>(m, "DiagnosticLevel")
        .value("Info", DiagnosticLevel::Info)
        .value("Warning", DiagnosticLevel::Warning)
        .value("Error", DiagnosticLevel::Error);
    nb::enum_<LogLevel>(m, "LogLevel")
        .value("Debug", LogLevel::Debug)
        .value("Info", LogLevel::Info)
        .value("Warning", LogLevel::Warning)
        .value("Error", LogLevel::Error);
    nb::enum_<DirtyKind>(m, "DirtyKind", nb::is_flag(), nb::is_arithmetic())
        .value("Placement", DirtyKind::Placement)
        .value("Prototype", DirtyKind::Prototype)
        .value("Material", DirtyKind::Material)
        .value("Light", DirtyKind::Light)
        .value("Environment", DirtyKind::Environment)
        .value("Volume", DirtyKind::Volume)
        .value("Structure", DirtyKind::Structure);
    nb::enum_<LightDesc::Shape>(m, "LightShape")
        .value("Sphere", LightDesc::Shape::Sphere)
        .value("Rect", LightDesc::Shape::Rect)
        .value("Disk", LightDesc::Shape::Disk)
        .value("Cylinder", LightDesc::Shape::Cylinder)
        .value("Distant", LightDesc::Shape::Distant)
        .value("Point", LightDesc::Shape::Point);
    nb::enum_<EnvironmentDesc::Kind>(m, "EnvironmentKind")
        .value("Dome", EnvironmentDesc::Kind::Dome)
        .value("LatLong", EnvironmentDesc::Kind::LatLong)
        .value("Constant", EnvironmentDesc::Kind::Constant);
    nb::enum_<MaterialDesc::Kind>(m, "MaterialKind")
        .value("MaterialXFile", MaterialDesc::Kind::MaterialXFile)
        .value("MaterialXString", MaterialDesc::Kind::MaterialXString)
        .value("Diffuse", MaterialDesc::Kind::Diffuse)
        .value("Emissive", MaterialDesc::Kind::Emissive);
    nb::enum_<CameraDesc::Projection>(m, "Projection")
        .value("Perspective", CameraDesc::Projection::Perspective)
        .value("Orthographic", CameraDesc::Projection::Orthographic);
    nb::enum_<SubdivisionDesc::Scheme>(m, "SubdivisionScheme")
        .value("None_", SubdivisionDesc::Scheme::None)
        .value("CatmullClark", SubdivisionDesc::Scheme::CatmullClark)
        .value("Loop", SubdivisionDesc::Scheme::Loop)
        .value("Bilinear", SubdivisionDesc::Scheme::Bilinear);
    nb::enum_<CurvesDesc::Type>(m, "CurveType")
        .value("Linear", CurvesDesc::Type::Linear)
        .value("Cubic", CurvesDesc::Type::Cubic);
    nb::enum_<CurvesDesc::Basis>(m, "CurveBasis")
        .value("Bezier", CurvesDesc::Basis::Bezier)
        .value("Bspline", CurvesDesc::Basis::Bspline)
        .value("CatmullRom", CurvesDesc::Basis::CatmullRom);
    nb::enum_<CurvesDesc::Wrap>(m, "CurveWrap")
        .value("Nonperiodic", CurvesDesc::Wrap::Nonperiodic)
        .value("Periodic", CurvesDesc::Wrap::Periodic)
        .value("Pinned", CurvesDesc::Wrap::Pinned);
    nb::enum_<MaterialOptions::CompileMode>(m, "CompileMode")
        .value("Auto", MaterialOptions::CompileMode::Auto)
        .value("Class", MaterialOptions::CompileMode::Class)
        .value("Shared", MaterialOptions::CompileMode::Shared);

    m.def("aov_name", [](nb::handle aov) { return std::string(AovName(EnumFrom<Aov>(aov, "aov"))); }, "aov"_a,
          "The Hydra AOV token of an AOV ('color', 'primvars:st', ...).");
    m.def("aov_from_name", [](std::string const& name) { return AovFromName(name); }, "name"_a,
          "The AOV of a Hydra AOV token, or None.");

    BindHandle<MeshTag>(m, "MeshId");
    BindHandle<SpheresTag>(m, "SpheresId");
    BindHandle<CurvesTag>(m, "CurvesId");
    BindHandle<InstanceTag>(m, "InstanceId");
    BindHandle<MaterialTag>(m, "MaterialId");
    BindHandle<LightTag>(m, "LightId");
    BindHandle<EnvironmentTag>(m, "EnvironmentId");
    BindHandle<VolumeTag>(m, "VolumeId");
    BindHandle<CameraTag>(m, "CameraId");

    // ── BufferView
    nb::class_<BufferView>(m, "BufferView",
                           "A typed view of an array: `count` elements of `components` scalars. Made from a "
                           "C-contiguous CPU array without a copy; the view keeps the array alive.")
        .def(nb::init<>())
        .def("__init__",
             [](BufferView* self, InputArray array, uint32_t components, std::string const& name) {
                 new (self) BufferView(MakeBuffer(std::move(array), components, name.empty() ? "array" : name));
             },
             "array"_a, "components"_a = 0, "name"_a = "")
        .def_ro("count", &BufferView::count)
        .def_ro("components", &BufferView::components)
        .def_ro("type", &BufferView::type)
        .def_ro("stride_bytes", &BufferView::strideBytes)
        .def_prop_ro("address", [](BufferView const& v) { return uintptr_t(v.data); },
                     "The address of the first element (the array's own memory for a zero-copy view).")
        .def_prop_ro("nbytes", [](BufferView const& v) { return v.count * v.elementBytes(); })
        .def_prop_ro("owned", [](BufferView const& v) { return bool(v.owner); },
                     "The view keeps its memory alive.")
        .def("__len__", [](BufferView const& v) { return v.count; })
        .def("__repr__", [](BufferView const& v) {
            std::ostringstream out;
            out << "BufferView(count=" << v.count << ", components=" << v.components << ", type="
                << DataTypeName(v.type) << ")";
            return out.str();
        });

}

} // namespace prism::python
