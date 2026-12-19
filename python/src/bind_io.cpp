// prismrt._prism: Image, RenderResult and image writing, the glTF and OBJ
// loaders, and the studio backdrop.
#include "bindings.h"

#include <nanobind/stl/array.h>
#include <nanobind/stl/pair.h>
#include <prism/backdrop.h>

namespace prism::python {

namespace {

// ── Images out: a read-only NumPy view (or DLPack tensor) that keeps a
// shared copy of the Image (the pixels are not copied).
template <class Framework>
nb::object ImageArray(Image const& image)
{
    if (image.empty()) Throw(ErrorCode::InvalidArgument, "the image is empty");
    auto* keep = new Image(image);
    nb::capsule owner(keep, [](void* p) noexcept { delete static_cast<Image*>(p); });
    const size_t shape[3] = {image.height(), image.width(), image.channels()};
    const nb::dlpack::dtype dtype = image.type() == DataType::Int32 ? nb::dtype<int32_t>() : nb::dtype<float>();
    nb::ndarray<Framework, nb::ro> array(image.data(), 3, shape, owner, nullptr, dtype);
    return nb::cast(array, nb::rv_policy::reference);
}

Image ImageFromArray(InputArray array)
{
    if (array.ndim() != 2 && array.ndim() != 3)
        Throw(ErrorCode::InvalidArgument, "Image: expected a (height, width) or (height, width, channels) array");
    const auto dtype = array.dtype();
    DataType type;
    if (dtype == nb::dtype<float>()) type = DataType::Float32;
    else if (dtype == nb::dtype<int32_t>()) type = DataType::Int32;
    else Throw(ErrorCode::InvalidArgument, "Image: expected float32 or int32 values (convert with astype)");
    const unsigned channels = array.ndim() == 3 ? unsigned(array.shape(2)) : 1u;
    Image image(unsigned(array.shape(1)), unsigned(array.shape(0)), channels, type);
    std::memcpy(image.data(), array.data(), image.valueCount() * 4);
    return image;
}

nb::dict AovDict(RenderResult const& result, nb::handle renderer)
{
    nb::dict out;
    for (auto const& [aov, image] : result.aovs) {
        nb::object object = nb::cast(image);
        if (renderer.is_valid() && !renderer.is_none()) nb::setattr(object, "_renderer", renderer);
        out[nb::str(std::string(AovName(aov)).c_str())] = object;
    }
    return out;
}

// A dict of OpenImageIO attributes (name -> int, float or str; a bool is an int).
std::map<std::string, io::OiioAttributeValue> OiioAttributes(nb::handle dict)
{
    std::map<std::string, io::OiioAttributeValue> out;
    if (dict.is_none()) return out;
    if (!nb::isinstance<nb::dict>(dict)) Throw(ErrorCode::InvalidArgument, "oiio_attributes: expected a dict");
    for (auto item : nb::borrow<nb::dict>(dict)) {
        if (!nb::isinstance<nb::str>(item.first)) Throw(ErrorCode::InvalidArgument, "oiio_attributes: names are strings");
        const std::string name = nb::cast<std::string>(item.first);
        if (name.empty()) Throw(ErrorCode::InvalidArgument, "oiio_attributes: empty attribute name");
        nb::handle value = item.second;
        if (nb::isinstance<nb::str>(value)) out[name] = nb::cast<std::string>(value);
        else if (nb::isinstance<nb::float_>(value)) out[name] = nb::cast<float>(value);
        else if (nb::isinstance<nb::int_>(value) || PyBool_Check(value.ptr())) out[name] = nb::cast<int>(value);
        else Throw(ErrorCode::InvalidArgument, "oiio_attributes['" + name + "']: expected an int, float or str");
    }
    return out;
}

// prism::io::Write for one image (Image.write).
std::vector<std::string> WriteImage(Image const& image, std::string const& path, PyRenderer& renderer, Aov aov,
                                    std::map<std::string, io::OiioAttributeValue> attributes)
{
    RenderResult result;
    result.aovs[aov] = image;
    result.width = image.width();
    result.height = image.height();
    result.dataWindow = Window{0, 0, image.width(), image.height()};
    result.traced = true;
    std::vector<std::string> warnings;
    io::WriteOptions options;
    options.oiioAttributes = std::move(attributes);
    io::Write(path, result, renderer.get(), options, &warnings);
    return warnings;
}

PyRenderer& RendererOf(nb::handle object, const char* what)
{
    PyRenderer* renderer = nullptr;
    if (!object.is_none()) {
        nb::handle native = nb::hasattr(object, "_native") ? nb::handle(object.attr("_native")) : object;
        nb::try_cast<PyRenderer*>(native, renderer);
    }
    if (!renderer) Throw(ErrorCode::InvalidArgument, std::string(what) + ": pass the renderer (renderer=...)");
    return *renderer;
}

} // namespace

void BindImages(nb::module_& m)
{
    // ── Images and results
    nb::class_<Image>(m, "Image", nb::dynamic_attr(),
                      "Host pixels (height x width x channels, top row first) with shared ownership. "
                      "np.asarray(image) and DLPack consumers see the pixels without a copy (read-only).")
        .def(nb::init<>())
        .def("__init__", [](Image* self, InputArray array) { new (self) Image(ImageFromArray(std::move(array))); },
             "array"_a, "A copy of a float32 or int32 (height, width[, channels]) array.")
        .def_prop_ro("width", &Image::width)
        .def_prop_ro("height", &Image::height)
        .def_prop_ro("channels", &Image::channels)
        .def_prop_ro("type", &Image::type)
        .def_prop_ro("shape",
                     [](Image const& i) { return nb::make_tuple(i.height(), i.width(), i.channels()); })
        .def_prop_ro("dtype", [](Image const& i) { return i.type() == DataType::Int32 ? "int32" : "float32"; })
        .def_prop_ro("address", [](Image const& i) { return uintptr_t(i.data()); })
        .def_prop_ro("empty", &Image::empty)
        .def("numpy", [](Image const& i) { return ImageArray<nb::numpy>(i); },
             "A read-only NumPy view of the pixels (no copy).")
        .def(
            "__array__",
            [](Image const& i, nb::handle dtype, nb::handle copy) {
                nb::object array = ImageArray<nb::numpy>(i);
                if (!dtype.is_none()) array = array.attr("astype")(dtype);
                else if (!copy.is_none() && nb::cast<bool>(copy)) array = array.attr("copy")();
                return array;
            },
            "dtype"_a = nb::none(), "copy"_a = nb::none())
        .def(
            "__dlpack__",
            [](Image const& i, nb::kwargs) {
                // A framework-less ndarray casts to the DLPack capsule itself.
                return ImageArray<nb::no_framework>(i);
            },
            "kwargs"_a)
        .def("__dlpack_device__", [](Image const&) { return nb::make_tuple(1, 0); })  // kDLCPU
        .def(
            "write",
            [](nb::handle self, std::string const& path, nb::handle renderer, nb::handle aov,
               nb::handle oiioAttributes) {
                Image const& image = nb::cast<Image const&>(self);
                auto attributes = OiioAttributes(oiioAttributes);
                if (renderer.is_none() && nb::hasattr(self, "_renderer")) renderer = self.attr("_renderer");
                PyRenderer& r = RendererOf(renderer, "Image.write");
                const Aov which = aov.is_none() ? (image.type() == DataType::Int32 ? Aov::PrimId : Aov::Color)
                                                : EnumFrom<Aov>(aov, "aov");
                nb::gil_scoped_release release;
                return WriteImage(image, path, r, which, std::move(attributes));
            },
            "path"_a, "renderer"_a = nb::none(), nb::kw_only(), "aov"_a = nb::none(), "oiio_attributes"_a = nb::none(),
            "Writes the image through prism_io: EXR linear in the working space, other formats through the "
            "renderer's display and view. oiio_attributes: a dict of OpenImageIO attributes. Returns the warnings.")
        .def(
            "to_display",
            [](nb::handle self, nb::handle renderer) {
                Image const& image = nb::cast<Image const&>(self);
                if (renderer.is_none() && nb::hasattr(self, "_renderer")) renderer = self.attr("_renderer");
                PyRenderer& r = RendererOf(renderer, "Image.to_display");
                nb::gil_scoped_release release;
                return io::ToDisplay(image, r.get());
            },
            "renderer"_a = nb::none(),
            "The colour display-encoded as 8-bit files are (the renderer's display and view, clamped to "
            "[0, 1]; RGBA keeps its alpha): a float32 Image with the same channels.")
        .def("__repr__", [](Image const& i) {
            std::ostringstream out;
            if (i.empty()) return std::string("Image(empty)");
            out << "Image(" << i.width() << "x" << i.height() << ", " << i.channels() << " channel"
                << (i.channels() == 1 ? "" : "s") << ", " << (i.type() == DataType::Int32 ? "int32" : "float32")
                << ")";
            return out.str();
        });

    nb::class_<RenderResult>(m, "RenderResult", nb::dynamic_attr())
        .def_prop_ro("aovs",
                     [](nb::handle self) {
                         nb::handle renderer = nb::hasattr(self, "_renderer") ? nb::handle(self.attr("_renderer"))
                                                                              : nb::handle();
                         return AovDict(nb::cast<RenderResult const&>(self), renderer);
                     },
                     "The rendered AOVs by Hydra token ('color', 'albedo', ...): dataWindow-sized images.")
        .def_prop_ro("material_aovs",
                     [](nb::handle self) {
                         nb::dict out;
                         for (auto const& [name, image] : nb::cast<RenderResult const&>(self).materialAovs)
                             out[nb::str(name.c_str())] = nb::cast(image);
                         return out;
                     },
                     "The material AOVs (SessionOptions.material_aovs) by name: dataWindow-sized float images.")
        .def_ro("material_aov_types", &RenderResult::materialAovTypes)
        .def_ro("width", &RenderResult::width)
        .def_ro("height", &RenderResult::height)
        .def_ro("data_window", &RenderResult::dataWindow)
        .def_ro("traced", &RenderResult::traced)
        .def_ro("mean_samples", &RenderResult::meanSamples)
        .def_ro("fraction_at_max_samples", &RenderResult::fractionAtMaxSamples)
        .def_ro("time_limit_reached", &RenderResult::timeLimitReached)
        .def_ro("render_seconds", &RenderResult::renderSeconds)
        .def_ro("denoise_milliseconds", &RenderResult::denoiseMilliseconds)
        .def_ro("denoiser", &RenderResult::denoiser)
        .def_ro("covered_texels", &RenderResult::coveredTexels)
        .def_ro("overlapped_texels", &RenderResult::overlappedTexels)
        .def("has", [](RenderResult const& r, nb::handle aov) { return r.has(EnumFrom<Aov>(aov, "aov")); }, "aov"_a)
        .def(
            "aov",
            [](nb::handle self, nb::handle aov) {
                nb::object image = nb::cast(nb::cast<RenderResult const&>(self).aov(EnumFrom<Aov>(aov, "aov")));
                if (nb::hasattr(self, "_renderer")) nb::setattr(image, "_renderer", self.attr("_renderer"));
                return image;
            },
            "aov"_a)
        .def(
            "write",
            [](RenderResult const& result, std::string const& path, nb::handle renderer, nb::handle layers,
               bool multiPart, nb::handle oiioAttributes) {
                PyRenderer& r = RendererOf(renderer, "RenderResult.write");
                io::WriteOptions options;
                options.multiPart = multiPart;
                options.oiioAttributes = OiioAttributes(oiioAttributes);
                if (!layers.is_none())
                    for (nb::handle layer : nb::borrow<nb::sequence>(layers)) {
                        io::Layer l;
                        // A material AOV's name, else an AOV.
                        if (nb::isinstance<nb::str>(layer) &&
                            result.hasMaterialAov(nb::cast<std::string>(layer)))
                            l.materialAov = nb::cast<std::string>(layer);
                        else
                            l.aov = EnumFrom<Aov>(layer, "layers");
                        options.layers.push_back(l);
                    }
                std::vector<std::string> warnings;
                nb::gil_scoped_release release;
                io::Write(path, result, r.get(), options, &warnings);
                return warnings;
            },
            "path"_a, "renderer"_a, nb::kw_only(), "layers"_a = nb::none(), "multi_part"_a = false,
            "oiio_attributes"_a = nb::none(),
            "Writes the result through prism_io (EXR: every layer; others: the colour). oiio_attributes: a dict "
            "of OpenImageIO attributes. Returns the warnings.")
        .def(
            "to_display",
            [](nb::handle self, nb::handle renderer) {
                RenderResult const& result = nb::cast<RenderResult const&>(self);
                if (renderer.is_none() && nb::hasattr(self, "_renderer")) renderer = self.attr("_renderer");
                PyRenderer& r = RendererOf(renderer, "RenderResult.to_display");
                nb::gil_scoped_release release;
                return io::ToDisplay(result, r.get());
            },
            "renderer"_a = nb::none(),
            "The colour (color, else denoised) display-encoded as 8-bit files are: a float32 Image.")
        .def("__repr__", [](RenderResult const& r) {
            std::ostringstream out;
            out << "RenderResult(" << r.dataWindow.width << "x" << r.dataWindow.height << ", aovs=[";
            bool first = true;
            for (auto const& [aov, image] : r.aovs) {
                out << (first ? "" : ", ") << "'" << AovName(aov) << "'";
                first = false;
            }
            out << "], mean_samples=" << r.meanSamples << ")";
            return out.str();
        });
    m.def("is_multi_channel_format", &io::IsMultiChannelFormat, "path"_a,
          "True for formats written as linear floats with every layer (EXR).");

}

void BindLoaders(nb::module_& m)
{
    // ── glTF and OBJ
    Struct<gltf::CameraInfo>(m, "GltfCameraInfo")
        .ro("name", &gltf::CameraInfo::name)
        .ro("index", &gltf::CameraInfo::index)
        .ro("desc", &gltf::CameraInfo::desc)
        .finish(false);
    Struct<gltf::LoadResult>(m, "GltfLoadResult")
        .ro("meshes", &gltf::LoadResult::meshes)
        .ro("instances", &gltf::LoadResult::instances)
        .ro("mesh", &gltf::LoadResult::mesh)
        .ro("instance", &gltf::LoadResult::instance)
        .ro("lights", &gltf::LoadResult::lights)
        .ro("cameras", &gltf::LoadResult::cameras)
        .ro("triangles", &gltf::LoadResult::triangles)
        .ro("materials", &gltf::LoadResult::materials)
        .ro("failed_materials", &gltf::LoadResult::failedMaterials)
        .finish(false);
    Struct<obj::LoadResult>(m, "ObjLoadResult")
        .ro("mesh", &obj::LoadResult::mesh)
        .ro("instance", &obj::LoadResult::instance)
        .ro("triangles", &obj::LoadResult::triangles)
        .ro("materials", &obj::LoadResult::materials)
        .ro("failed_materials", &obj::LoadResult::failedMaterials)
        .finish(false);
    m.def(
        "load_gltf",
        [](PyScene& s, std::filesystem::path const& path, float lightScale, std::string const& variant) {
            gltf::LoadOptions options;
            options.lightScale = lightScale;
            options.variant = variant;
            return gltf::Load(s.get(), path, options);
        },
        "scene"_a, "path"_a, "light_scale"_a = 1.0f, "variant"_a = std::string(),
        nb::call_guard<nb::gil_scoped_release>(),
        "Adds a .gltf/.glb file's default scene: its meshes, instances, materials and lights; the result lists "
        "its cameras.");
    m.def("find_gltf_camera",
          [](std::vector<gltf::CameraInfo> const& cameras, std::string const& name) -> gltf::CameraInfo {
              return gltf::FindCamera(cameras, name);
          },
          "cameras"_a, "name"_a,
          "The camera --camera names: by name, else by index; raises NotFoundError listing the cameras.");
    m.def("gltf_camera_for_image", &gltf::CameraForImage, "camera"_a, "width"_a, "height"_a,
          "The camera with the image's aspect ratio, as --camera renders it.");
    // --env and --env-color (prism/scene.h).
    m.def("environment_from_file",
          [](std::filesystem::path const& path, float exposure) { return EnvironmentFromFile(path.string(), exposure); },
          "path"_a, "exposure"_a = 0.0f,
          "--env FILE --env-exposure STOPS: the lat-long image as an untransformed dome at intensity 1.");
    m.def("constant_environment", &ConstantEnvironment, "color"_a, "exposure"_a = 0.0f,
          "--env-color r,g,b: a constant dome of that radiance (linear Rec.709) times 2^exposure.");
    Struct<obj::MtlMaterial>(m, "MtlMaterial")
        .ro("desc", &obj::MtlMaterial::desc)
        .ro("name", &obj::MtlMaterial::name)
        .ro("names", &obj::MtlMaterial::names)
        .finish(false);
    m.def("load_mtl_material",
          [](PyScene& s, std::filesystem::path const& path, std::string const& name,
             std::filesystem::path const& searchPath, std::filesystem::path const& exportFile) {
              return obj::LoadMtlMaterial(s.get(), path, {name, searchPath, exportFile});
          },
          "scene"_a, "path"_a, "name"_a = std::string(), "search_path"_a = std::filesystem::path(),
          "export_mtlx"_a = std::filesystem::path(), nb::call_guard<nb::gil_scoped_release>(),
          "One material of a .mtl file, converted to MaterialX.");
    // ShadingLanguageX (prism/slx.h): compiled to MaterialX with mxslc.
    Struct<slx::SlxMaterial>(m, "SlxMaterial")
        .ro("desc", &slx::SlxMaterial::desc)
        .ro("name", &slx::SlxMaterial::name)
        .ro("names", &slx::SlxMaterial::names)
        .ro("document", &slx::SlxMaterial::document)
        .finish(false);
    m.def("slx_available", &slx::Available, "Whether this build compiles ShadingLanguageX (.mxsl) with mxslc.");
    m.def("slx_compiler_version", &slx::CompilerVersion, "mxslc's version (empty without it).");
    m.def("load_slx_material",
          [](PyScene& s, std::filesystem::path const& path, std::string const& name,
             std::vector<std::filesystem::path> const& includePaths, std::filesystem::path const& searchPath,
             std::filesystem::path const& exportFile) {
              return slx::LoadSlxMaterial(s.get(), path, {name, includePaths, searchPath, exportFile});
          },
          "scene"_a, "path"_a, "name"_a = std::string(), "include_paths"_a = std::vector<std::filesystem::path>(),
          "search_path"_a = std::filesystem::path(), "export_mtlx"_a = std::filesystem::path(),
          nb::call_guard<nb::gil_scoped_release>(), "One material of a ShadingLanguageX file, compiled to MaterialX.");
    m.def("load_slx_source",
          [](PyScene& s, std::string const& source, std::string const& name,
             std::vector<std::filesystem::path> const& includePaths, std::filesystem::path const& searchPath,
             std::filesystem::path const& exportFile) {
              return slx::LoadSlxSource(s.get(), source, {name, includePaths, searchPath, exportFile});
          },
          "scene"_a, "source"_a, "name"_a = std::string(), "include_paths"_a = std::vector<std::filesystem::path>(),
          "search_path"_a = std::filesystem::path(), "export_mtlx"_a = std::filesystem::path(),
          nb::call_guard<nb::gil_scoped_release>(), "One material of ShadingLanguageX source text, compiled to MaterialX.");
    m.def("load_obj", [](PyScene& s, std::filesystem::path const& path) { return obj::Load(s.get(), path); },
          "scene"_a, "path"_a, nb::call_guard<nb::gil_scoped_release>(),
          "Adds an OBJ file: one mesh, one instance and its MTL materials.");

    // ── The studio backdrop (prism/backdrop.h): styles and axes by name,
    // bounds as ((x0, y0, z0), (x1, y1, z1)).
    using BoundsPair = std::pair<std::array<double, 3>, std::array<double, 3>>;
    auto boundsTuple = [](Bounds const& b) {
        return nb::make_tuple(nb::make_tuple(b.min[0], b.min[1], b.min[2]),
                              nb::make_tuple(b.max[0], b.max[1], b.max[2]));
    };
    nb::class_<Backdrop>(m, "Backdrop", "The studio backdrop added to a scene (add_backdrop).")
        .def_prop_ro("style", [](Backdrop const& b) { return std::string(BackdropStyleName(b.style)); })
        .def_prop_ro("shape", [](Backdrop const& b) { return std::string(BackdropShapeName(b.shape)); })
        .def_prop_ro("up_axis", [](Backdrop const& b) { return std::string(UpAxisName(b.upAxis)); })
        .def_ro("azimuth", &Backdrop::azimuth, "Degrees the backdrop turns about the up axis: the quarter turn towards the facing point, if any, plus the azimuth.")
        .def_prop_ro("bounds", [boundsTuple](Backdrop const& b) { return boundsTuple(b.bounds); },
                     "The subject's world bounds the backdrop was built for.")
        .def_ro("mesh", &Backdrop::mesh)
        .def_ro("instance", &Backdrop::instance)
        .def_ro("material", &Backdrop::material)
        .def_ro("lights", &Backdrop::lights)
        .def_ro("environment", &Backdrop::environment)
        .def_ro("camera", &Backdrop::camera, "The framing camera (not added to the scene).")
        .def("__repr__", [](Backdrop const& b) {
            return std::string("Backdrop(style='") + BackdropStyleName(b.style) + "', up_axis='" +
                   UpAxisName(b.upAxis) + "')";
        });
    m.def(
        "scene_bounds",
        [boundsTuple](PyScene& s) -> nb::object {
            const Bounds b = SceneBounds(s.get());
            if (b.empty()) return nb::none();
            return boundsTuple(b);
        },
        "scene"_a, "The world bounds of the scene's visible geometry (None without any).");
    m.def(
        "add_backdrop",
        [](PyScene& s, std::string const& style, std::string const& upAxis, std::optional<BoundsPair> const& bounds,
           double aspectRatio, bool dome, double azimuth, std::optional<std::array<double, 3>> const& facing,
           std::string const& shape) {
            BackdropOptions options;
            if (!ParseBackdropStyle(style, &options.style))
                Throw(ErrorCode::InvalidArgument, "backdrop style must be none, light or dark, not '" + style + "'");
            if (!ParseBackdropShape(shape, &options.shape))
                Throw(ErrorCode::InvalidArgument, "backdrop shape must be cyclorama or wall, not '" + shape + "'");
            if (!ParseUpAxis(upAxis, &options.upAxis))
                Throw(ErrorCode::InvalidArgument, "up axis must be y or z, not '" + upAxis + "'");
            if (bounds) {
                options.bounds.emplace();
                options.bounds->min = bounds->first;
                options.bounds->max = bounds->second;
            }
            options.aspectRatio = aspectRatio;
            options.dome = dome;
            options.azimuth = azimuth;
            options.facing = facing;
            nb::gil_scoped_release release;
            return AddBackdrop(s.get(), options);
        },
        "scene"_a, "style"_a = "light", "up_axis"_a = "y", "bounds"_a = nb::none(), "aspect_ratio"_a = 1.5,
        "dome"_a = true, "azimuth"_a = 0.0, "facing"_a = nb::none(), "shape"_a = "cyclorama", "Adds the studio backdrop under the scene's geometry (prism::AddBackdrop).");
    m.def("remove_backdrop", [](PyScene& s, Backdrop const& b) { RemoveBackdrop(s.get(), b); }, "scene"_a,
          "backdrop"_a, "Removes the backdrop; the scene's own lights render again.");
}

} // namespace prism::python
