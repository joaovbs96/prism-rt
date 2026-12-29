// Shared by the sources of prismrt._prism (module.cpp and bind_*.cpp): the
// type casters, the helpers more than one of them uses, and a Bind function
// per group of bindings, which BindModule calls in order.
#pragma once

#include "common.h"

#include <nanobind/ndarray.h>
#include <nanobind/stl/array.h>
#include <nanobind/stl/filesystem.h>
#include <nanobind/stl/map.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/string_view.h>
#include <nanobind/stl/variant.h>
#include <nanobind/stl/vector.h>

#include <prism/gltf.h>
#include <prism/io.h>
#include <prism/obj.h>
#include <prism/renderer.h>
#include <prism/version.h>

#include <cctype>
#include <cstring>
#include <sstream>

namespace nb = nanobind;
using namespace nb::literals;

// ── Casters: Float3 (Color3) as a 3-tuple, Matrix4d as a NumPy 4x4 array.
// Both accept any sequence (lists, tuples, NumPy arrays); a number is a
// Float3 of three equal components.
namespace nanobind::detail {

inline bool ReadDouble(PyObject* o, double& out)
{
    out = PyFloat_AsDouble(o);
    if (out == -1.0 && PyErr_Occurred()) {
        PyErr_Clear();
        return false;
    }
    return true;
}

// `count` numbers from a sequence.
inline bool ReadNumbers(PyObject* o, Py_ssize_t count, double* out)
{
    if (PyUnicode_Check(o) || PyBytes_Check(o) || !PySequence_Check(o)) return false;
    // A tuple copy: the PySequence_Fast macros are not in the limited API.
    PyObject* seq = PySequence_Tuple(o);
    if (!seq) {
        PyErr_Clear();
        return false;
    }
    bool ok = PyTuple_Size(seq) == count;
    for (Py_ssize_t i = 0; ok && i < count; ++i) ok = ReadDouble(PyTuple_GetItem(seq, i), out[i]);
    Py_DECREF(seq);
    return ok;
}

template <>
struct type_caster<prism::Float3> {
    NB_TYPE_CASTER(prism::Float3, const_name("tuple[float, float, float]"))
    bool from_python(handle src, uint8_t, cleanup_list*) noexcept
    {
        double v[3];
        if (ReadNumbers(src.ptr(), 3, v)) {
            value = prism::Float3(float(v[0]), float(v[1]), float(v[2]));
            return true;
        }
        if (PyNumber_Check(src.ptr()) && !PySequence_Check(src.ptr()) && ReadDouble(src.ptr(), v[0])) {
            value = prism::Float3(float(v[0]));
            return true;
        }
        return false;
    }
    static handle from_cpp(prism::Float3 const& v, rv_policy, cleanup_list*) noexcept
    {
        return nb::make_tuple(double(v.x()), double(v.y()), double(v.z())).release();
    }
};

template <>
struct type_caster<prism::Float2> {
    NB_TYPE_CASTER(prism::Float2, const_name("tuple[float, float]"))
    bool from_python(handle src, uint8_t, cleanup_list*) noexcept
    {
        double v[2];
        if (!ReadNumbers(src.ptr(), 2, v)) return false;
        value = prism::Float2(float(v[0]), float(v[1]));
        return true;
    }
    static handle from_cpp(prism::Float2 const& v, rv_policy, cleanup_list*) noexcept
    {
        return nb::make_tuple(double(v.u()), double(v.v())).release();
    }
};

template <>
struct type_caster<prism::Matrix4d> {
    NB_TYPE_CASTER(prism::Matrix4d, const_name("numpy.typing.ArrayLike"))
    bool from_python(handle src, uint8_t, cleanup_list*) noexcept
    {
        PyObject* o = src.ptr();
        if (PyUnicode_Check(o) || !PySequence_Check(o)) return false;
        PyObject* rows = PySequence_Tuple(o);
        if (!rows) {
            PyErr_Clear();
            return false;
        }
        bool ok = PyTuple_Size(rows) == 4;
        for (Py_ssize_t r = 0; ok && r < 4; ++r) ok = ReadNumbers(PyTuple_GetItem(rows, r), 4, value.m[r]);
        Py_DECREF(rows);
        return ok;
    }
    static handle from_cpp(prism::Matrix4d const& m, rv_policy, cleanup_list*) noexcept
    {
        try {
            auto* data = new double[16];
            std::memcpy(data, &m.m[0][0], sizeof(double) * 16);
            capsule owner(data, [](void* p) noexcept { delete[] static_cast<double*>(p); });
            ndarray<numpy, double, nb::shape<4, 4>> array(data, {4, 4}, owner);
            return nb::cast(array, rv_policy::reference).release();
        } catch (...) {
            return handle();
        }
    }
};

// InstanceDesc::prototype: the handle of its kind (MeshId, SpheresId,
// CurvesId or VolumeId), as the id classes themselves; any of them converts.
template <>
struct type_caster<prism::PrototypeId> {
    NB_TYPE_CASTER(prism::PrototypeId, make_caster<prism::MeshId>::Name + const_name(" | ") +
                                           make_caster<prism::SpheresId>::Name + const_name(" | ") +
                                           make_caster<prism::CurvesId>::Name + const_name(" | ") +
                                           make_caster<prism::VolumeId>::Name)
    bool from_python(handle src, uint8_t, cleanup_list*) noexcept
    {
        prism::MeshId mesh;
        prism::SpheresId spheres;
        prism::CurvesId curves;
        prism::VolumeId volume;
        if (nb::try_cast(src, mesh)) value = mesh;
        else if (nb::try_cast(src, spheres)) value = spheres;
        else if (nb::try_cast(src, curves)) value = curves;
        else if (nb::try_cast(src, volume)) value = volume;
        else return false;
        return true;
    }
    static handle from_cpp(prism::PrototypeId const& id, rv_policy, cleanup_list*) noexcept
    {
        try {
            switch (id.kind()) {
            case prism::PrototypeId::Kind::Spheres: return nb::cast(prism::SpheresId{id.value()}).release();
            case prism::PrototypeId::Kind::Curves: return nb::cast(prism::CurvesId{id.value()}).release();
            case prism::PrototypeId::Kind::Volume: return nb::cast(prism::VolumeId{id.value()}).release();
            default: return nb::cast(prism::MeshId{id.value()}).release();
            }
        } catch (...) {
            return handle();
        }
    }
};

} // namespace nanobind::detail

namespace prism::python {

[[noreturn]] void Throw(ErrorCode code, std::string const& message);
std::string Normalized(std::string_view name);

// ── Enums from enum members or strings ("color", "lat_long", "Rect",
// "primvars:st"): case and underscores do not matter.
template <class E>
E EnumFrom(nb::handle value, const char* what)
{
    nb::handle type = nb::type<E>();
    if (nb::isinstance(value, type)) return nb::cast<E>(value);
    if constexpr (std::is_same_v<E, Aov>) {
        if (nb::isinstance<nb::str>(value)) {
            if (auto aov = AovFromName(nb::cast<std::string>(value))) return *aov;
        }
    }
    const bool named = nb::isinstance<nb::str>(value);
    const std::string wanted = named ? Normalized(nb::cast<std::string>(value)) : std::string();
    // __members__ is a mappingproxy (enum.Enum), not a dict.
    nb::object items = type.attr("__members__").attr("items")();
    std::string names;
    for (nb::handle item : items) {
        const std::string text = nb::cast<std::string>(item[0]);
        if (named && Normalized(text) == wanted) return nb::cast<E>(item[1]);
        names += (names.empty() ? "" : ", ") + text;
    }
    if (named)
        Throw(ErrorCode::InvalidArgument, std::string(what) + ": unknown value '" + nb::cast<std::string>(value) +
                                              "' (expected one of " + names + ")");
    Throw(ErrorCode::InvalidArgument, std::string(what) + ": expected a " +
                                          nb::cast<std::string>(type.attr("__name__")) + " or one of its names (" +
                                          names + ")");
}

// ── Time samples: a value, or a list of (time, value) pairs.
template <class T>
Sampled<T> SampledFrom(nb::handle value, const char* what)
{
    T single;
    if (nb::try_cast<T>(value, single)) return Constant(std::move(single));
    Sampled<T> samples;
    if (!nb::isinstance<nb::str>(value) && PySequence_Check(value.ptr())) {
        for (nb::handle item : nb::borrow<nb::sequence>(value)) {
            nb::tuple pair;
            if (!nb::try_cast<nb::tuple>(item, pair) || nb::len(pair) != 2)
                Throw(ErrorCode::InvalidArgument,
                      std::string(what) + ": expected a value or a list of (time, value) pairs");
            TimeSample<T> sample;
            sample.time = nb::cast<double>(pair[0]);
            if (!nb::try_cast<T>(pair[1], sample.value))
                Throw(ErrorCode::InvalidArgument, std::string(what) + ": a time sample's value has the wrong type");
            samples.push_back(std::move(sample));
        }
        if (!samples.empty()) return samples;
    }
    Throw(ErrorCode::InvalidArgument, std::string(what) + ": expected a value or a list of (time, value) pairs");
}

template <class T>
nb::list SampledTo(Sampled<T> const& samples)
{
    nb::list out;
    for (auto const& sample : samples) out.append(nb::make_tuple(sample.time, sample.value));
    return out;
}

// ── Buffers: a BufferView over a NumPy (or any DLPack / buffer-protocol)
// array without a copy; the view holds a reference to the array.
using InputArray = nb::ndarray<nb::ro, nb::c_contig, nb::device::cpu>;

// object.name = value; a value of the wrong type is a TypeError that names the field.
void SetField(nb::handle object, nb::handle name, nb::handle value);

// ── Kwargs constructors and a generic repr for the bound structs.
template <class T>
struct Struct {
    nb::class_<T> cls;
    std::vector<const char*> names;

    Struct(nb::handle scope, const char* name, const char* doc = "") : cls(scope, name, doc) {}

    template <class M>
    Struct& rw(const char* name, M T::*member, const char* doc = "")
    {
        cls.def_rw(name, member, doc);
        names.push_back(name);
        return *this;
    }
    // A field whose assignment also sets the bool `flag`: the description's
    // fields take effect only while the flag is set (LightShaping.active).
    template <class M>
    Struct& rwActivating(const char* name, M T::*member, bool T::*flag, const char* doc = "")
    {
        cls.def_prop_rw(
            name, [member](T const& self) { return self.*member; },
            [member, flag](T& self, M const& value) {
                self.*member = value;
                self.*flag = true;
            },
            doc);
        names.push_back(name);
        return *this;
    }
    template <class M>
    Struct& ro(const char* name, M T::*member, const char* doc = "")
    {
        if constexpr (std::is_same_v<M, std::string>)
            cls.def_prop_ro(name, [member](T const& self) { return Utf8Text(self.*member); }, doc);
        else
            cls.def_ro(name, member, doc);
        names.push_back(name);
        return *this;
    }
    // An enum field that also takes the value's name.
    template <class E>
    Struct& en(const char* name, E T::*member, const char* doc = "")
    {
        cls.def_prop_rw(
            name, [member](T const& self) { return self.*member; },
            [member, name](T& self, nb::handle value) { self.*member = EnumFrom<E>(value, name); }, doc);
        names.push_back(name);
        return *this;
    }
    // An enum field that took numbers before it took names: both.
    template <class E>
    Struct& enOrNumber(const char* name, E T::*member, const char* doc = "")
    {
        cls.def_prop_rw(
            name, [member](T const& self) { return self.*member; },
            [member, name](T& self, nb::handle value) {
                if (PyIndex_Check(value.ptr()) && nb::try_cast<E>(value, self.*member)) return;
                self.*member = EnumFrom<E>(value, name);
            },
            doc);
        names.push_back(name);
        return *this;
    }
    template <class M>
    Struct& transform(const char* name, Sampled<M> T::*member, const char* doc = "")
    {
        cls.def_prop_rw(
            name, [member](T const& self) { return SampledTo(self.*member); },
            [member, name](T& self, nb::handle value) { self.*member = SampledFrom<M>(value, name); }, doc);
        names.push_back(name);
        return *this;
    }

    // T(**fields) and a repr of the fields.
    Struct& finish(bool kwargsInit = true)
    {
        if (kwargsInit)
            cls.def("__init__", [](T* self, nb::kwargs kwargs) {
                nb::object temporary = nb::cast(T(), nb::rv_policy::move);
                for (auto [key, value] : kwargs) {
                    const std::string field = nb::cast<std::string>(key);
                    nb::object fields = nb::type<T>().attr("_fields");
                    if (!PySequence_Contains(fields.ptr(), key.ptr()))
                        throw nb::type_error((nb::cast<std::string>(nb::type<T>().attr("__name__")) +
                                              "() got an unexpected keyword argument '" + field + "'")
                                                 .c_str());
                    // An explicit `active` wins over the activation by the other fields.
                    if (field == "active") continue;
                    SetField(temporary, key, value);
                }
                if (kwargs.contains("active")) SetField(temporary, nb::str("active"), kwargs["active"]);
                new (self) T(nb::cast<T const&>(temporary));
            });
        nb::list fields;
        for (const char* name : names) fields.append(nb::str(name));
        cls.attr("_fields") = nb::tuple(fields);
        cls.def("__repr__", [](nb::handle self) {
            std::string out = nb::cast<std::string>(self.type().attr("__name__")) + "(";
            bool first = true;
            for (nb::handle name : self.type().attr("_fields")) {
                out += (first ? "" : ", ") + nb::cast<std::string>(name) + "=" +
                       nb::cast<std::string>(nb::repr(nb::getattr(self, name)));
                first = false;
            }
            return out + ")";
        });
        cls.def("__copy__", [](T const& self) { return T(self); });
        cls.def("__deepcopy__", [](T const& self, nb::handle) { return T(self); }, "memo"_a);
        return *this;
    }
};

// The groups of bindings, in registration order.
void BindTypes(nb::module_& m);
void BindDescriptions(nb::module_& m);
void BindSessionSettings(nb::module_& m);
void BindRendererOptions(nb::module_& m);
void BindImages(nb::module_& m);
void BindSessionResults(nb::module_& m);
void BindRenderer(nb::module_& m);
void BindScene(nb::module_& m);
void BindSession(nb::module_& m);
void BindLoaders(nb::module_& m);

} // namespace prism::python
