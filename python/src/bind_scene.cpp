// prismrt._prism: the scene descriptions and Scene.
#include "bindings.h"

namespace prism::python {

void BindDescriptions(nb::module_& m)
{
    // ── Descriptions
    Struct<Primvar>(m, "Primvar", "Named data for MDL scene-data lookups (MaterialX geompropvalue).")
        .rw("name", &Primvar::name)
        .en("interpolation", &Primvar::interpolation)
        .rw("data", &Primvar::data)
        .finish();
    Struct<SubdivisionDesc>(m, "SubdivisionDesc")
        .en("scheme", &SubdivisionDesc::scheme)
        .rw("level", &SubdivisionDesc::level)
        .rw("crease_indices", &SubdivisionDesc::creaseIndices)
        .rw("crease_lengths", &SubdivisionDesc::creaseLengths)
        .rw("crease_sharpness", &SubdivisionDesc::creaseSharpness)
        .rw("corner_indices", &SubdivisionDesc::cornerIndices)
        .rw("corner_sharpness", &SubdivisionDesc::cornerSharpness)
        .rw("hole_indices", &SubdivisionDesc::holeIndices)
        .rw("interpolate_boundary", &SubdivisionDesc::interpolateBoundary)
        .rw("face_varying_linear_interpolation", &SubdivisionDesc::faceVaryingLinearInterpolation)
        .rw("triangle_subdivision_rule", &SubdivisionDesc::triangleSubdivisionRule)
        .finish();
    Struct<MeshDesc>(m, "MeshDesc", "A mesh in its own space: a triangle list or a polygon mesh (prism/scene.h).")
        .transform("points", &MeshDesc::points)
        .rw("face_vertex_counts", &MeshDesc::faceVertexCounts)
        .rw("face_vertex_indices", &MeshDesc::faceVertexIndices)
        .rw("normals", &MeshDesc::normals)
        .en("normals_interpolation", &MeshDesc::normalsInterpolation)
        .transform("normal_samples", &MeshDesc::normalSamples)
        .rw("uvs", &MeshDesc::uvs)
        .en("uvs_interpolation", &MeshDesc::uvsInterpolation)
        .rw("tangents", &MeshDesc::tangents)
        .rw("primvars", &MeshDesc::primvars)
        .rw("velocities", &MeshDesc::velocities)
        .rw("accelerations", &MeshDesc::accelerations)
        .rw("subdivision", &MeshDesc::subdivision)
        .rw("left_handed", &MeshDesc::leftHanded)
        .rw("face_material_slots", &MeshDesc::faceMaterialSlots)
        .rw("double_sided", &MeshDesc::doubleSided)
        .rw("single_sided_faces", &MeshDesc::singleSidedFaces)
        .rw("instanced", &MeshDesc::instanced)
        .rw("name", &MeshDesc::name, "Names the mesh in diagnostics (add_mesh sets it).")
        .finish();
    Struct<SpheresDesc>(m, "SpheresDesc", "Analytic spheres in their own space.")
        .transform("centers", &SpheresDesc::centers)
        .rw("radii", &SpheresDesc::radii)
        .finish();
    Struct<CurvesDesc>(m, "CurvesDesc", "BasisCurves in their own space, rendered as round tubes.")
        .en("type", &CurvesDesc::type, "Cubic (the default) or linear.")
        .en("basis", &CurvesDesc::basis, "Of cubic curves: Bezier (the default), Bspline or CatmullRom.")
        .en("wrap", &CurvesDesc::wrap, "Nonperiodic (the default), periodic or pinned.")
        .rw("curve_vertex_counts", &CurvesDesc::curveVertexCounts, "Int32 per curve: its number of vertices.")
        .rw("curve_indices", &CurvesDesc::curveIndices,
            "Int32 or UInt32 into the points; empty: the points in order.")
        .transform("points", &CurvesDesc::points,
            "3 Float32 or Float64 per point; of several time samples the one nearest to time 0 renders.")
        .rw("widths", &CurvesDesc::widths, "Float32 diameters; empty: SceneOptions.default_curve_width.")
        .en("widths_interpolation", &CurvesDesc::widthsInterpolation,
            "How the widths map to the curves (the default: one per vertex).")
        .rw("normals", &CurvesDesc::normals,
            "Ribbon orientation; not supported yet: the curves render as tubes, with a warning.")
        .rw("primvars", &CurvesDesc::primvars,
            "Constant, uniform (per curve), varying (per segment end) or vertex values.")
        .finish();
    Struct<InstanceDesc>(m, "InstanceDesc", "A placement of a mesh, spheres, curves or a volume.")
        .rw("prototype", &InstanceDesc::prototype)
        .transform("transform", &InstanceDesc::transform, "Local to world (row vectors, translation in row 3).")
        .rw("materials", &InstanceDesc::materials)
        .rw("primvars", &InstanceDesc::primvars)
        .rw("visible", &InstanceDesc::visible)
        .rw("shadow_catcher", &InstanceDesc::shadowCatcher,
            "Invisible to the camera but for the shadow on it (docs/shadow_catcher.md).")
        .rw("light_link_categories", &InstanceDesc::lightLinkCategories)
        .rw("shadow_link_categories", &InstanceDesc::shadowLinkCategories)
        .rw("prim_id", &InstanceDesc::primId)
        .rw("instance_id", &InstanceDesc::instanceId)
        .rw("user_data", &InstanceDesc::userData)
        .finish();
    Struct<LightDesc::Shaping>(m, "LightShaping", "UsdLuxShapingAPI. Setting any field other than `active` also sets `active`; set `active = False` afterwards to turn shaping off.")
        .rw("active", &LightDesc::Shaping::active)
        .rwActivating("focus", &LightDesc::Shaping::focus, &LightDesc::Shaping::active)
        .rwActivating("focus_tint", &LightDesc::Shaping::focusTint, &LightDesc::Shaping::active)
        .rwActivating("focus_tint_color_space", &LightDesc::Shaping::focusTintColorSpace, &LightDesc::Shaping::active)
        .rwActivating("cone_angle", &LightDesc::Shaping::coneAngle, &LightDesc::Shaping::active)
        .rwActivating("cone_softness", &LightDesc::Shaping::coneSoftness, &LightDesc::Shaping::active)
        .rwActivating("ies_file", &LightDesc::Shaping::iesFile, &LightDesc::Shaping::active)
        .rwActivating("ies_angle_scale", &LightDesc::Shaping::iesAngleScale, &LightDesc::Shaping::active)
        .rwActivating("ies_normalize", &LightDesc::Shaping::iesNormalize, &LightDesc::Shaping::active)
        .finish();
    Struct<LightDesc>(m, "LightDesc", "A UsdLux analytic light; `color` is in `color_space` (linear Rec.709 by default).")
        .en("shape", &LightDesc::shape)
        .transform("transform", &LightDesc::transform)
        .rw("color", &LightDesc::color)
        .rw("color_space", &LightDesc::colorSpace)
        .rw("intensity", &LightDesc::intensity)
        .rw("exposure", &LightDesc::exposure)
        .rw("diffuse", &LightDesc::diffuse)
        .rw("specular", &LightDesc::specular)
        .rw("normalize", &LightDesc::normalize)
        .rw("camera_visible", &LightDesc::cameraVisible)
        .rw("radius", &LightDesc::radius)
        .rw("width", &LightDesc::width)
        .rw("height", &LightDesc::height)
        .rw("length", &LightDesc::length)
        .rw("angle", &LightDesc::angle)
        .rw("treat_as_point", &LightDesc::treatAsPoint)
        .rw("shaping", &LightDesc::shaping)
        .rw("texture", &LightDesc::texture)
        .rw("texture_color_space", &LightDesc::textureColorSpace)
        .rw("light_link_category", &LightDesc::lightLinkCategory)
        .rw("shadow_link_category", &LightDesc::shadowLinkCategory)
        .finish();
    Struct<VolumeFieldDesc>(m, "VolumeFieldDesc",
                            "A volume's field: a grid of an OpenVDB file (`file`, `grid_name`, else `grid_index`) or a "
                            "dense Float32 grid (`dims`, `values`, `index_to_object`).")
        .rw("name", &VolumeFieldDesc::name, "The field's name; the default volume reads 'density'.")
        .rw("file", &VolumeFieldDesc::file, "An OpenVDB file (.vdb); empty: the dense grid of dims and values.")
        .rw("grid_name", &VolumeFieldDesc::gridName, "The grid of the file; empty: grid_index.")
        .rw("grid_index", &VolumeFieldDesc::gridIndex,
            "The grid's number in the file; -1: its first float, double or half grid.")
        .rw("dims", &VolumeFieldDesc::dims, "The dense grid's voxels along x, y and z.")
        .rw("values", &VolumeFieldDesc::values, "The dense grid's Float32 values, x fastest.")
        .rw("index_to_object", &VolumeFieldDesc::indexToObject,
            "Maps voxel (i, j, k) at the point (i, j, k) into the volume's own space.")
        .finish();
    Struct<VolumeDesc>(m, "VolumeDesc",
                       "A heterogeneous volume in its own space (add_instance places it, with a MaterialX "
                       "volumematerial or without one), else rendered as the default volume of its density field: extinction "
                       "= density * `extinction` per scene unit, single-scattering `albedo`, Henyey-Greenstein "
                       "`anisotropy`. Rendered by every device.")
        .rw("fields", &VolumeDesc::fields)
        .rw("extinction", &VolumeDesc::extinction)
        .rw("albedo", &VolumeDesc::albedo)
        .rw("anisotropy", &VolumeDesc::anisotropy)
        .finish();
    Struct<EnvironmentDesc>(m, "EnvironmentDesc", "A dome, a lat-long image or a constant radiance.")
        .en("kind", &EnvironmentDesc::kind)
        .rw("texture", &EnvironmentDesc::texture)
        .rw("texture_color_space", &EnvironmentDesc::textureColorSpace)
        .rw("color", &EnvironmentDesc::color)
        .rw("color_space", &EnvironmentDesc::colorSpace)
        .rw("intensity", &EnvironmentDesc::intensity)
        .rw("exposure", &EnvironmentDesc::exposure)
        .rw("diffuse", &EnvironmentDesc::diffuse)
        .rw("specular", &EnvironmentDesc::specular)
        .transform("transform", &EnvironmentDesc::transform)
        .finish();
    Struct<CameraDesc>(m, "CameraDesc", "A USD-style camera (lens values in tenths of the scene unit).")
        .transform("camera_to_world", &CameraDesc::cameraToWorld)
        .en("projection", &CameraDesc::projection)
        .rw("focal_length", &CameraDesc::focalLength)
        .rw("horizontal_aperture", &CameraDesc::horizontalAperture)
        .rw("vertical_aperture", &CameraDesc::verticalAperture)
        .rw("horizontal_aperture_offset", &CameraDesc::horizontalApertureOffset)
        .rw("vertical_aperture_offset", &CameraDesc::verticalApertureOffset)
        .rw("near_clip", &CameraDesc::nearClip)
        .rw("far_clip", &CameraDesc::farClip)
        .rw("f_stop", &CameraDesc::fStop)
        .rw("focus_distance", &CameraDesc::focusDistance)
        .rw("exposure_scale", &CameraDesc::exposureScale)
        .rw("shutter", &CameraDesc::shutter,
            "The camera's shutter (a Shutter, or None: RenderSettings.shutter applies).")
        .finish();
    Struct<MaterialOutputDesc>(m, "MaterialOutputDesc",
                               "A value of a MaterialX material written as a material AOV: `name`, and `source` "
                               "(a surface shader input or a MaterialX element path; empty: the name).")
        .rw("name", &MaterialOutputDesc::name)
        .rw("source", &MaterialOutputDesc::source)
        .finish();
    Struct<MaterialOutputInfo>(m, "MaterialOutputInfo", "A declared output of a committed material.")
        .ro("name", &MaterialOutputInfo::name)
        .ro("source", &MaterialOutputInfo::source)
        .ro("type", &MaterialOutputInfo::type)
        .ro("channels", &MaterialOutputInfo::channels)
        .ro("valid", &MaterialOutputInfo::valid)
        .ro("constant", &MaterialOutputInfo::constant)
        .finish(false);
    Struct<MaterialDesc>(m, "MaterialDesc", "A MaterialX document (file or string), a Diffuse or an Emissive.")
        .en("kind", &MaterialDesc::kind)
        .rw("path", &MaterialDesc::path)
        .rw("document", &MaterialDesc::document)
        .rw("material_name", &MaterialDesc::materialName)
        .rw("search_path", &MaterialDesc::searchPath)
        .rw("color", &MaterialDesc::color)
        .rw("opacity", &MaterialDesc::opacity)
        .rw("intensity", &MaterialDesc::intensity)
        .rw("display_color_primvar", &MaterialDesc::displayColorPrimvar)
        .rw("display_opacity_primvar", &MaterialDesc::displayOpacityPrimvar)
        .rw("name", &MaterialDesc::name)
        .rw("outputs", &MaterialDesc::outputs, "MaterialOutputDesc list: material AOVs (compiled at commit).")
        .finish();
    Struct<SceneOptions> sceneOptions(m, "SceneOptions");
    sceneOptions.cls.def_static("from_environment", &SceneOptions::FromEnvironment,
                                "The defaults with PRISM_SUBDIVISION_*, PRISM_DISPLACEMENT_* and "
                                "PRISM_SHARED_TANGENTS and PRISM_BVH_QUALITY applied (as SceneOptions()).");
    sceneOptions.cls.def_static("built_in", &SceneOptions::BuiltIn,
                                "The built-in defaults, without the environment variables.");
    sceneOptions.rw("subdivision_level", &SceneOptions::subdivisionLevel)
        .rw("subdivision_max_faces", &SceneOptions::subdivisionMaxFaces)
        .rw("subdivision_budget_faces", &SceneOptions::subdivisionBudgetFaces)
        .rw("displacement_level", &SceneOptions::displacementLevel)
        .rw("displacement_max_faces", &SceneOptions::displacementMaxFaces)
        .rw("default_curve_width", &SceneOptions::defaultCurveWidth)
        .enOrNumber("curve_acceleration", &SceneOptions::curveAcceleration)
        .enOrNumber("shared_tangents", &SceneOptions::sharedTangents)
        .enOrNumber("bvh_quality", &SceneOptions::bvhQuality)
        .rw("default_dome", &SceneOptions::defaultDome)
        .rw("default_dome_texture", &SceneOptions::defaultDomeTexture)
        .rw("strict", &SceneOptions::strict)
        .rw("material_outputs", &SceneOptions::materialOutputs,
            "MaterialOutputDesc list: material AOVs of every material that has the source (USD, glTF and OBJ "
            "materials too).")
        .rw("time_codes_per_second", &SceneOptions::timeCodesPerSecond)
        .rw("meters_per_unit", &SceneOptions::metersPerUnit,
            "Metres per scene unit, used with media_units 'auto' only (docs/site/media_units.md). 0: the scene file's "
            "(the USD stage's metersPerUnit, 0.01 when unauthored; glTF and OBJ 1).")
        .finish();
    Struct<Diagnostic>(m, "Diagnostic")
        .ro("level", &Diagnostic::level)
        .ro("category", &Diagnostic::category)
        .ro("message", &Diagnostic::message)
        .finish(false);
    Struct<CommitResult>(m, "CommitResult")
        .ro("revision", &CommitResult::revision)
        .ro("meshes", &CommitResult::meshes)
        .ro("instances", &CommitResult::instances)
        .ro("triangles", &CommitResult::triangles)
        .ro("materials", &CommitResult::materials)
        .ro("lights", &CommitResult::lights)
        .ro("seconds", &CommitResult::seconds)
        .ro("dirty", &CommitResult::dirty)
        .ro("materials_compiled", &CommitResult::materialsCompiled)
        .ro("meshes_converted", &CommitResult::meshesConverted)
        .ro("meshes_reused", &CommitResult::meshesReused)
        .ro("placements_attached", &CommitResult::placementsAttached)
        .ro("placements_updated", &CommitResult::placementsUpdated)
        .ro("acceleration_shared", &CommitResult::accelerationShared)
        .ro("revision_reused", &CommitResult::revisionReused)
        .ro("lighting_rebuilt", &CommitResult::lightingRebuilt)
        .finish(false);
    Struct<ProgressInfo>(m, "ProgressInfo", "Progress of a commit or a render (passed to progress callbacks).")
        .ro("phase", &ProgressInfo::phase)
        .ro("detail", &ProgressInfo::detail)
        .ro("fraction", &ProgressInfo::fraction)
        .ro("done", &ProgressInfo::done)
        .ro("total", &ProgressInfo::total)
        .ro("samples", &ProgressInfo::samples)
        .ro("target_samples", &ProgressInfo::targetSamples)
        .ro("active_fraction", &ProgressInfo::activeFraction)
        .ro("elapsed_seconds", &ProgressInfo::elapsedSeconds)
        .ro("samples_per_second", &ProgressInfo::samplesPerSecond)
        .ro("estimated_seconds_remaining", &ProgressInfo::estimatedSecondsRemaining)
        .finish(false);

}

void BindScene(nb::module_& m)
{
    nb::class_<PyScene>(m, "Scene",
                        "A scene of a renderer: edits are recorded and published by commit(). One writer at a time.")
        .def("add_mesh", [](PyScene& s, MeshDesc const& d) { return s.get().addMesh(d); }, "desc"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("update_mesh", [](PyScene& s, MeshId id, MeshDesc const& d) { s.get().updateMesh(id, d); }, "id"_a,
             "desc"_a, nb::call_guard<nb::gil_scoped_release>())
        .def(
            "update_mesh_points",
            [](PyScene& s, MeshId id, nb::handle points) {
                Sampled<BufferView> samples = SampledFrom<BufferView>(points, "points");
                nb::gil_scoped_release release;
                s.get().updateMeshPoints(id, samples);
            },
            "id"_a, "points"_a)
        .def("add_spheres", [](PyScene& s, SpheresDesc const& d) { return s.get().addSpheres(d); }, "desc"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("update_spheres", [](PyScene& s, SpheresId id, SpheresDesc const& d) { s.get().updateSpheres(id, d); },
             "id"_a, "desc"_a, nb::call_guard<nb::gil_scoped_release>())
        .def("add_curves", [](PyScene& s, CurvesDesc const& d) { return s.get().addCurves(d); }, "desc"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("update_curves", [](PyScene& s, CurvesId id, CurvesDesc const& d) { s.get().updateCurves(id, d); },
             "id"_a, "desc"_a, nb::call_guard<nb::gil_scoped_release>())
        .def("add_instance", [](PyScene& s, InstanceDesc const& d) { return s.get().addInstance(d); }, "desc"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("update_instance",
             [](PyScene& s, InstanceId id, InstanceDesc const& d) { s.get().updateInstance(id, d); }, "id"_a,
             "desc"_a, nb::call_guard<nb::gil_scoped_release>())
        .def(
            "set_transform",
            [](PyScene& s, InstanceId id, nb::handle transform) {
                Sampled<Matrix4d> samples = SampledFrom<Matrix4d>(transform, "transform");
                nb::gil_scoped_release release;
                s.get().setTransform(id, samples);
            },
            "id"_a, "transform"_a)
        .def("set_visible", [](PyScene& s, InstanceId id, bool visible) { s.get().setVisible(id, visible); }, "id"_a,
             "visible"_a, nb::call_guard<nb::gil_scoped_release>())
        .def("set_materials",
             [](PyScene& s, InstanceId id, std::vector<MaterialId> const& m) { s.get().setMaterials(id, m); },
             "id"_a, "materials"_a, nb::call_guard<nb::gil_scoped_release>())
        .def("add_material", [](PyScene& s, MaterialDesc const& d) { return s.get().addMaterial(d); }, "desc"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("update_material",
             [](PyScene& s, MaterialId id, MaterialDesc const& d) { s.get().updateMaterial(id, d); }, "id"_a,
             "desc"_a, nb::call_guard<nb::gil_scoped_release>())
        .def(
            "set_image",
            [](PyScene& s, std::string const& name, InputArray array, std::string const& colorSpace,
               bool associatedAlpha) {
                using nb::dlpack::dtype_code;
                const nb::dlpack::dtype dtype = array.dtype();
                ImageDesc desc;
                if (dtype.lanes == 1 && dtype.code == uint8_t(dtype_code::Float) && dtype.bits == 32)
                    desc.format = ImageFormat::Float32;
                else if (dtype.lanes == 1 && dtype.code == uint8_t(dtype_code::Float) && dtype.bits == 16)
                    desc.format = ImageFormat::Float16;
                else if (dtype.lanes == 1 && dtype.code == uint8_t(dtype_code::UInt) && dtype.bits == 8)
                    desc.format = ImageFormat::UInt8;
                else
                    Throw(ErrorCode::InvalidArgument, "set_image: unsupported dtype (expected float32, float16 or uint8)");
                if (array.ndim() != 2 && array.ndim() != 3)
                    Throw(ErrorCode::InvalidArgument, "set_image: expected an array of shape (height, width[, channels])");
                desc.height = uint32_t(array.shape(0));
                desc.width = uint32_t(array.shape(1));
                desc.channels = array.ndim() == 3 ? uint32_t(array.shape(2)) : 1;
                desc.data = array.data();
                desc.colorSpace = colorSpace;
                desc.associatedAlpha = associatedAlpha;
                nb::gil_scoped_release release;
                s.get().setImage(name, desc);  // copies the pixels
            },
            "name"_a, "pixels"_a, "color_space"_a = "", "associated_alpha"_a = false)
        .def("remove_image", [](PyScene& s, std::string const& name) { s.get().removeImage(name); }, "name"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("add_light", [](PyScene& s, LightDesc const& d) { return s.get().addLight(d); }, "desc"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("update_light", [](PyScene& s, LightId id, LightDesc const& d) { s.get().updateLight(id, d); }, "id"_a,
             "desc"_a, nb::call_guard<nb::gil_scoped_release>())
        .def("add_volume", [](PyScene& s, VolumeDesc const& d) { return s.get().addVolume(d); }, "desc"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("update_volume", [](PyScene& s, VolumeId id, VolumeDesc const& d) { s.get().updateVolume(id, d); },
             "id"_a, "desc"_a, nb::call_guard<nb::gil_scoped_release>())
        .def("add_environment", [](PyScene& s, EnvironmentDesc const& d) { return s.get().addEnvironment(d); },
             "desc"_a, nb::call_guard<nb::gil_scoped_release>())
        .def("update_environment",
             [](PyScene& s, EnvironmentId id, EnvironmentDesc const& d) { s.get().updateEnvironment(id, d); },
             "id"_a, "desc"_a, nb::call_guard<nb::gil_scoped_release>())
        .def("add_camera", [](PyScene& s, CameraDesc const& d) { return s.get().addCamera(d); }, "desc"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("update_camera", [](PyScene& s, CameraId id, CameraDesc const& d) { s.get().updateCamera(id, d); },
             "id"_a, "desc"_a, nb::call_guard<nb::gil_scoped_release>())
        .def("camera", [](PyScene& s, CameraId id) { return s.get().camera(id); }, "id"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("remove", [](PyScene& s, MeshId id) { s.get().remove(id); }, "id"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("remove", [](PyScene& s, SpheresId id) { s.get().remove(id); }, "id"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("remove", [](PyScene& s, CurvesId id) { s.get().remove(id); }, "id"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("remove", [](PyScene& s, InstanceId id) { s.get().remove(id); }, "id"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("remove", [](PyScene& s, MaterialId id) { s.get().remove(id); }, "id"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("remove", [](PyScene& s, LightId id) { s.get().remove(id); }, "id"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("remove", [](PyScene& s, EnvironmentId id) { s.get().remove(id); }, "id"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("remove", [](PyScene& s, VolumeId id) { s.get().remove(id); }, "id"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def("remove", [](PyScene& s, CameraId id) { s.get().remove(id); }, "id"_a,
             nb::call_guard<nb::gil_scoped_release>())
        .def(
            "commit",
            [](PyScene& s, nb::object progress) {
                auto error = std::make_shared<CallbackError>();
                auto stop = std::make_shared<std::atomic<bool>>(false);
                prism::ProgressCallback callback = ProgressFromPython(std::move(progress), error, stop);
                prism::Scene scene = s.get();
                try {
                    CommitResult result = RunInterruptible<CommitResult>(
                        [scene, callback]() mutable { return scene.commit(callback); }, [stop] { stop->store(true); });
                    // A callback that raised after the last check: the commit
                    // finished, the exception still reaches the caller.
                    if (auto pending = error->take()) std::rethrow_exception(pending);
                    return result;
                } catch (prism::Error const& e) {
                    if (e.code() == ErrorCode::Cancelled)
                        if (auto pending = error->take()) std::rethrow_exception(pending);
                    throw;
                }
            },
            "progress"_a = nb::none(),
            "Publishes the edits as a new revision (blocking, without the GIL). `progress(info)` returning "
            "False, or Ctrl-C, cancels; the edits then stay pending.")
        .def_prop_ro("revision", [](PyScene& s) { return s.get().revision(); })
        .def_prop_ro("pending_edits", [](PyScene& s) { return s.get().pendingEdits(); },
                     "The DirtyKind bits of the edits since the last commit (0: none).")
        .def("diagnostics", [](PyScene& s) { return s.get().diagnostics(); })
        .def("material_outputs", [](PyScene& s, MaterialId id) { return s.get().materialOutputs(id); }, "id"_a,
             "The declared outputs of a committed material (MaterialOutputInfo list).")
        .def_prop_ro("options", [](PyScene& s) { return s.get().options(); });

}

} // namespace prism::python
