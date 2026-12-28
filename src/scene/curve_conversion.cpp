// Curves as rounded cones and Bezier segments (curve_conversion.h).
#include "scene/curve_conversion.h"
#include "motion/motion.h"
#include "scene/cubic_curves.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace prism::curves {

namespace {

using Basis = CurvesDesc::Basis;
using Type = CurvesDesc::Type;
using Wrap = CurvesDesc::Wrap;

[[noreturn]] void Invalid(std::string const& message) { throw Error(ErrorCode::InvalidArgument, message); }

// Component c of element i of a view, as a double.
double Element(BufferView const& view, size_t i, uint32_t c)
{
    const size_t stride = view.strideBytes ? view.strideBytes : view.elementBytes();
    auto const* bytes = static_cast<unsigned char const*>(view.data) + i * stride;
    switch (view.type) {
    case DataType::Float64: { double v; std::memcpy(&v, bytes + 8 * c, 8); return v; }
    case DataType::Int32: { int32_t v; std::memcpy(&v, bytes + 4 * c, 4); return double(v); }
    case DataType::UInt32: { uint32_t v; std::memcpy(&v, bytes + 4 * c, 4); return double(v); }
    case DataType::UInt8: return double(bytes[c]);
    default: { float v; std::memcpy(&v, bytes + 4 * c, 4); return double(v); }
    }
}

int64_t Integer(BufferView const& view, size_t i) { return int64_t(Element(view, i, 0)); }

// The point counts LayoutCurve takes, for messages.
std::string ValidCounts(Type type, Basis basis, Wrap wrap)
{
    const bool periodic = wrap == Wrap::Periodic;
    const std::string kind = periodic ? "periodic " : "";
    if (type == Type::Linear) return kind + "linear curves need at least " + (periodic ? "3" : "2");
    if (basis == Basis::Bezier) return kind + "cubic Bezier curves need " + (periodic ? "3, 6, 9, ..." : "4, 7, 10, ...");
    return (wrap == Wrap::Pinned ? "pinned " : kind) + "cubic " +
           (basis == Basis::Bspline ? "B-spline" : "Catmull-Rom") + " curves need at least " +
           (periodic ? "3" : wrap == Wrap::Pinned ? "2" : "4");
}

struct Vec {
    double x = 0, y = 0, z = 0;
    Vec operator+(Vec const& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec operator-(Vec const& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec operator*(double s) const { return {x * s, y * s, z * s}; }
};
double Dot(Vec const& a, Vec const& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec Cross(Vec const& a, Vec const& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double Length(Vec const& v) { return std::sqrt(Dot(v, v)); }
Vec Normalized(Vec const& v, Vec const& fallback)
{
    const double length = Length(v);
    return length > 1e-30 && std::isfinite(length) ? v * (1.0 / length) : fallback;
}
// A unit vector normal to the unit vector t.
Vec AnyNormal(Vec const& t)
{
    const Vec axis = std::abs(t.x) < 0.6 ? Vec{1, 0, 0} : std::abs(t.y) < 0.6 ? Vec{0, 1, 0} : Vec{0, 0, 1};
    return Normalized(Cross(t, axis), Vec{0, 0, 1});
}
// A frame vector carried along `step`, from the unit tangent `from` to `to`
// (double reflection).
Vec NextFrame(Vec const& frame, Vec const& step, Vec const& from, Vec const& to)
{
    const double c1 = Dot(step, step);
    if (!(c1 > 0.0)) return Normalized(frame - to * Dot(frame, to), AnyNormal(to));
    Vec reflected = frame - step * (2.0 / c1 * Dot(step, frame));
    const Vec second = to - (from - step * (2.0 / c1 * Dot(step, from)));
    const double c2 = Dot(second, second);
    if (c2 > 0.0) reflected = reflected - second * (2.0 / c2 * Dot(second, reflected));
    return Normalized(reflected - to * Dot(reflected, to), AnyNormal(to));
}

// One control point of a curve: its position, radius and vertex primvars.
struct ControlPoint {
    Vec p;
    double r = 0;
    std::vector<double> primvars;
};

// The data one interpolation of a primvar carries per element.
struct Source {
    std::string name;
    Interpolation interpolation = Interpolation::Vertex;
    BufferView const* view = nullptr;
    int components = 0;
    int offset = 0;  // in the vertex values
};

// The equal parts a linear segment is traced in.
uint32_t LinearParts(double length, double radius)
{
    // The hits' error grows with the square of a piece's length. Embree's is up to 0.003
    // radii at 100 radii and 0.2 at 800, and its rays miss pieces above about 2000.
    constexpr double kMostRadii = 100.0;
    // Bounds the memory of long and very thin segments.
    constexpr double kMost = 16.0;
    return radius > 0.0 ? uint32_t(std::clamp(std::ceil(length / (kMostRadii * radius)), 1.0, kMost)) : 1u;
}

} // namespace

void CubicWeights(Basis basis, double t, double w[4], double d[4])
{
    const double t2 = t * t, t3 = t2 * t, s = 1.0 - t;
    switch (basis) {
    case Basis::Bezier:
        w[0] = s * s * s; w[1] = 3.0 * t * s * s; w[2] = 3.0 * t2 * s; w[3] = t3;
        d[0] = -3.0 * s * s; d[1] = 3.0 * s * s - 6.0 * t * s; d[2] = 6.0 * t * s - 3.0 * t2; d[3] = 3.0 * t2;
        break;
    case Basis::Bspline:
        w[0] = s * s * s / 6.0; w[1] = (3.0 * t3 - 6.0 * t2 + 4.0) / 6.0;
        w[2] = (-3.0 * t3 + 3.0 * t2 + 3.0 * t + 1.0) / 6.0; w[3] = t3 / 6.0;
        d[0] = -s * s / 2.0; d[1] = (9.0 * t2 - 12.0 * t) / 6.0; d[2] = (-9.0 * t2 + 6.0 * t + 3.0) / 6.0;
        d[3] = t2 / 2.0;
        break;
    case Basis::CatmullRom:
        w[0] = 0.5 * (-t3 + 2.0 * t2 - t); w[1] = 0.5 * (3.0 * t3 - 5.0 * t2 + 2.0);
        w[2] = 0.5 * (-3.0 * t3 + 4.0 * t2 + t); w[3] = 0.5 * (t3 - t2);
        d[0] = 0.5 * (-3.0 * t2 + 4.0 * t - 1.0); d[1] = 0.5 * (9.0 * t2 - 10.0 * t);
        d[2] = 0.5 * (-9.0 * t2 + 8.0 * t + 1.0); d[3] = 0.5 * (3.0 * t2 - 2.0 * t);
        break;
    }
}

bool LayoutCurve(Type type, Basis basis, Wrap wrap, uint32_t count, CurveLayout* layout)
{
    *layout = CurveLayout{};
    if (type == Type::Linear) {
        layout->pointsPerSegment = 2;
        if (wrap == Wrap::Periodic) {
            if (count < 3) return false;
            layout->segments = count;
            for (uint32_t i = 0; i <= count; ++i) layout->points.push_back(i % count);
            layout->varyingCount = count;
        } else {
            if (count < 2) return false;
            layout->segments = count - 1;
            for (uint32_t i = 0; i < count; ++i) layout->points.push_back(i);
            layout->varyingCount = count;
        }
        return true;
    }
    const bool bezier = basis == Basis::Bezier;
    layout->step = bezier ? 3 : 1;
    if (wrap == Wrap::Periodic) {
        if (count < 3 || count % layout->step != 0) return false;
        layout->segments = count / layout->step;
        for (uint32_t i = 0; i < layout->segments * layout->step + 3; ++i) layout->points.push_back(i % count);
        layout->varyingCount = layout->segments;
        return true;
    }
    if (wrap == Wrap::Pinned && !bezier) {
        if (count < 2) return false;
        layout->points.push_back(CurveLayout::kPhantomFirst);
        for (uint32_t i = 0; i < count; ++i) layout->points.push_back(i);
        layout->points.push_back(CurveLayout::kPhantomLast);
        layout->segments = count - 1;
        layout->varyingCount = layout->segments + 1;
        return true;
    }
    if (count < 4 || (count - 4) % layout->step != 0) return false;
    layout->segments = (count - 4) / layout->step + 1;
    for (uint32_t i = 0; i < count; ++i) layout->points.push_back(i);
    layout->varyingCount = layout->segments + 1;
    return true;
}

ConvertedCurves Convert(CurvesDesc const& desc, double defaultWidth, bool checkOnly, CurveAcceleration acceleration)
{
    ConvertedCurves out;
    if (desc.points.empty()) Invalid("curves need points");
    BufferView const& points = desc.points[motion::NearestIndex(desc.points)].value;
    if (!points.empty() && (points.components != 3 || (points.type != DataType::Float32 &&
                                                         points.type != DataType::Float64)))
        Invalid("curve points need 3 Float32 or Float64 components");
    BufferView const& counts = desc.curveVertexCounts;
    BufferView const& indices = desc.curveIndices;
    const size_t curveCount = counts.count;
    size_t total = 0;
    for (size_t c = 0; c < curveCount; ++c) {
        const int64_t count = Integer(counts, c);
        if (count < 0) Invalid("curveVertexCounts must not be negative");
        total += size_t(count);
    }
    const bool indexed = !indices.empty();
    if (indexed ? indices.count != total : points.count != total)
        Invalid("curveVertexCounts add up to " + std::to_string(total) + " but the curves have " +
                std::to_string(indexed ? indices.count : points.count) + (indexed ? " indices" : " points"));

    // Layouts first: the varying counts locate the varying values.
    std::vector<CurveLayout> layouts(curveCount);
    std::vector<bool> valid(curveCount, false);
    size_t varyingTotal = 0;
    for (size_t c = 0; c < curveCount; ++c) {
        valid[c] = LayoutCurve(desc.type, desc.basis, desc.wrap, uint32_t(Integer(counts, c)), &layouts[c]);
        // An invalid curve's varying values: as many as its points.
        varyingTotal += valid[c] ? layouts[c].varyingCount : size_t(Integer(counts, c));
    }
    auto expected = [&](Interpolation interpolation) -> size_t {
        switch (interpolation) {
        case Interpolation::Constant: return 1;
        case Interpolation::Uniform: return curveCount;
        case Interpolation::Varying: return varyingTotal;
        case Interpolation::Vertex: return points.count;
        default: return 0;
        }
    };

    // Widths: diameters.
    BufferView const& widths = desc.widths;
    Interpolation widthsInterpolation = desc.widthsInterpolation;
    const bool hasWidths = !widths.empty();
    if (hasWidths) {
        if (widths.components != 1) Invalid("curve widths need one component");
        if (widthsInterpolation == Interpolation::FaceVarying || widthsInterpolation == Interpolation::Instance ||
            widths.count != expected(widthsInterpolation))
            Invalid("curve widths have " + std::to_string(widths.count) + " values; their interpolation needs " +
                    std::to_string(expected(widthsInterpolation)));
    }
    out.defaultWidths = !hasWidths;
    out.normalsIgnored = !desc.normals.empty();
    const double defaultRadius = 0.5 * defaultWidth;
    // The radius of width i: negative and non-finite widths count as 0.
    auto radius = [&](size_t i) {
        const double r = 0.5 * Element(widths, i, 0);
        return std::isfinite(r) && r > 0.0 ? r : 0.0;
    };
    for (size_t i = 0; i < widths.count && !checkOnly; ++i)
        if (const double width = Element(widths, i, 0); !std::isfinite(width) || width < 0.0) {
            out.warnings.push_back("negative or non-finite widths count as 0");
            break;
        }

    // Primvars of a supported interpolation and size, by name.
    std::vector<Source> sources;
    for (Primvar const& primvar : desc.primvars) {
        if (checkOnly) break;
        BufferView const& view = primvar.data;
        if (view.empty() || view.components < 1 || view.components > 4) continue;
        const size_t need = expected(primvar.interpolation);
        if (!need || view.count != need) {
            out.warnings.push_back("primvar '" + primvar.name + "' has " + std::to_string(view.count) +
                                   " values, not the " + std::to_string(need) + " its interpolation needs; skipped");
            continue;
        }
        if (std::any_of(sources.begin(), sources.end(), [&](Source const& s) { return s.name == primvar.name; }))
            continue;
        Source source;
        source.name = primvar.name;
        source.interpolation = primvar.interpolation;
        source.view = &view;
        source.components = int(view.components);
        sources.push_back(source);
    }
    std::sort(sources.begin(), sources.end(), [](Source const& a, Source const& b) { return a.name < b.name; });
    int stride = 0;
    for (Source& source : sources) {
        source.offset = stride;
        stride += source.components;
        out.primvars.push_back({source.name, source.components, source.offset});
    }
    out.primvarStride = stride;
    const bool linear = desc.type == Type::Linear;
    std::shared_ptr<CubicCurves> cubic;
    if (!linear) {
        cubic = std::make_shared<CubicCurves>();
        cubic->boxes = acceleration == CurveAcceleration::Compact ? 4 : acceleration == CurveAcceleration::Fast ? 16 : 8;
        if (std::any_of(sources.begin(), sources.end(),
                        [](Source const& s) { return s.interpolation == Interpolation::Vertex; }))
            cubic->halves = 2;
        out.cubic = cubic;
    }

    size_t pointBase = 0, varyingBase = 0;
    for (size_t c = 0; c < curveCount; ++c) {
        const size_t count = size_t(Integer(counts, c));
        const size_t first = pointBase, varyingFirst = varyingBase;
        pointBase += count;
        varyingBase += valid[c] ? layouts[c].varyingCount : count;
        auto drop = [&](std::string const& why) {
            ++out.droppedCurves;
            if (out.warnings.size() < 16) out.warnings.push_back("curve " + std::to_string(c) + " " + why + "; skipped");
        };
        if (!valid[c]) {
            drop("has an invalid vertex count (" + std::to_string(count) + "): " +
                 ValidCounts(desc.type, desc.basis, desc.wrap));
            continue;
        }
        CurveLayout const& layout = layouts[c];

        // The curve's authored control points.
        std::vector<ControlPoint> control(count);
        bool ok = true;
        for (size_t j = 0; j < count && ok; ++j) {
            int64_t point = int64_t(first + j);
            if (indexed) point = Integer(indices, first + j);
            if (point < 0 || size_t(point) >= points.count) {
                ok = false;
                break;
            }
            ControlPoint& cp = control[j];
            cp.p = {Element(points, size_t(point), 0), Element(points, size_t(point), 1),
                    Element(points, size_t(point), 2)};
            if (!std::isfinite(cp.p.x) || !std::isfinite(cp.p.y) || !std::isfinite(cp.p.z)) ok = false;
            if (!hasWidths) cp.r = defaultRadius;
            else if (widthsInterpolation == Interpolation::Vertex) cp.r = radius(size_t(point));
            cp.primvars.assign(size_t(stride), 0.0);
            for (Source const& source : sources)
                if (source.interpolation == Interpolation::Vertex)
                    for (int k = 0; k < source.components; ++k)
                        cp.primvars[size_t(source.offset + k)] = Element(*source.view, size_t(point), uint32_t(k));
        }
        if (!ok) {
            drop("has an invalid point or index");
            continue;
        }
        // Per curve: constant and uniform values; varying ones per segment end.
        double curveRadius = defaultRadius;
        if (hasWidths && widthsInterpolation == Interpolation::Constant) curveRadius = radius(0);
        if (hasWidths && widthsInterpolation == Interpolation::Uniform) curveRadius = radius(c);
        const bool varyingWidths = hasWidths && widthsInterpolation == Interpolation::Varying;
        if (hasWidths && (widthsInterpolation == Interpolation::Constant || widthsInterpolation == Interpolation::Uniform))
            for (ControlPoint& cp : control) cp.r = curveRadius;
        bool wide = std::any_of(control.begin(), control.end(), [](ControlPoint const& cp) { return cp.r > 0.0; });
        for (uint32_t k = 0; varyingWidths && k < layout.varyingCount; ++k) wide = wide || radius(varyingFirst + k) > 0.0;
        if (!wide) {
            drop("has no width above 0");
            continue;
        }
        if (checkOnly) {
            // Points that all coincide leave nothing to trace, whatever the basis and wrap. Cubic
            // curves are compared in single precision, as HasLength does.
            const Vec p = control.front().p;
            if (std::none_of(control.begin(), control.end(), [&](ControlPoint const& cp) {
                    return linear ? Length(cp.p - p) > 0.0
                                  : float(cp.p.x) != float(p.x) || float(cp.p.y) != float(p.y) ||
                                        float(cp.p.z) != float(p.z);
                })) {
                drop("has no length");
                continue;
            }
            ++out.curves;
            return out;
        }

        // The wrapped control points (phantoms reflect the end points: 2 P[0] - P[1]).
        auto controlAt = [&](int64_t index) -> ControlPoint {
            if (index >= 0) return control[size_t(index)];
            ControlPoint const& end = index == CurveLayout::kPhantomFirst ? control.front() : control.back();
            ControlPoint const& next = index == CurveLayout::kPhantomFirst ? control[std::min<size_t>(1, count - 1)]
                                                                          : control[count >= 2 ? count - 2 : 0];
            ControlPoint phantom;
            phantom.p = end.p * 2.0 - next.p;
            phantom.r = 2.0 * end.r - next.r;
            phantom.primvars.resize(end.primvars.size());
            for (size_t k = 0; k < end.primvars.size(); ++k)
                phantom.primvars[k] = 2.0 * end.primvars[k] - next.primvars[k];
            return phantom;
        };
        std::vector<ControlPoint> wrapped;
        wrapped.reserve(layout.points.size());
        for (int64_t index : layout.points) wrapped.push_back(controlAt(index));

        // Evaluation of segment s at t: position, radius, vertex primvars.
        struct Sample {
            Vec p;
            double r = 0;
            std::vector<double> primvars;
        };
        auto evaluate = [&](uint32_t s, double t) {
            Sample sample;
            sample.primvars.assign(size_t(stride), 0.0);
            ControlPoint const* cps = &wrapped[size_t(s) * layout.step];
            if (linear) {
                sample.p = cps[0].p * (1.0 - t) + cps[1].p * t;
                sample.r = cps[0].r * (1.0 - t) + cps[1].r * t;
                for (size_t k = 0; k < size_t(stride); ++k)
                    sample.primvars[k] = cps[0].primvars[k] * (1.0 - t) + cps[1].primvars[k] * t;
            } else {
                double w[4], unused[4];
                CubicWeights(desc.basis, t, w, unused);
                for (int j = 0; j < 4; ++j) {
                    sample.p = sample.p + cps[j].p * w[j];
                    sample.r += cps[j].r * w[j];
                    for (size_t k = 0; k < size_t(stride); ++k) sample.primvars[k] += cps[j].primvars[k] * w[j];
                }
            }
            // Varying values: linear over the segment.
            const size_t v0 = varyingFirst + s;
            const size_t v1 = varyingFirst + (desc.wrap == Wrap::Periodic ? (s + 1) % layout.varyingCount : s + 1);
            if (varyingWidths) sample.r = radius(v0) * (1.0 - t) + radius(v1) * t;
            for (Source const& source : sources) {
                if (source.interpolation == Interpolation::Vertex) continue;
                for (int k = 0; k < source.components; ++k) {
                    double value = 0;
                    switch (source.interpolation) {
                    case Interpolation::Constant: value = Element(*source.view, 0, uint32_t(k)); break;
                    case Interpolation::Uniform: value = Element(*source.view, c, uint32_t(k)); break;
                    default:
                        value = Element(*source.view, v0, uint32_t(k)) * (1.0 - t) +
                                Element(*source.view, v1, uint32_t(k)) * t;
                    }
                    sample.primvars[size_t(source.offset + k)] = value;
                }
            }
            sample.r = std::max(0.0, sample.r);
            return sample;
        };

        if (cubic) {
            // The segments as they are, in the parts they are traced in.
            struct Part {
                CubicControls controls;
                uint32_t segment;
                double begin, end;  // in the segment
            };
            std::vector<Part> parts;
            double length = 0.0;
            for (uint32_t s = 0; s < layout.segments; ++s) {
                CubicControls points;
                for (size_t j = 0; j < 4; ++j) {
                    ControlPoint const& cp = wrapped[size_t(s) * layout.step + j];
                    points[j] = {cp.p.x, cp.p.y, cp.p.z, cp.r};
                }
                points = ToBezier(desc.basis, points);
                for (size_t j = 0; j < 4 && varyingWidths; ++j) points[j][3] = evaluate(s, double(j) / 3.0).r;
                const uint32_t count = CubicParts(points);
                for (uint32_t k = 0; k < count; ++k) {
                    // Repeated points make a part without length: only a ball inside the tube.
                    const CubicControls part = CubicPart(points, k, count);
                    if (HasLength(part)) parts.push_back({part, s, double(k) / count, double(k + 1) / count});
                }
            }
            if (parts.empty()) {
                drop("has no length");
                continue;
            }
            constexpr int kSteps = 8;  // per part, for its length and frames
            auto at = [&](Part const& part, int step, Vec* d) {
                const double u = double(step) / kSteps;
                const auto p = CubicPoint(part.controls, u), v = CubicDerivative(part.controls, u);
                *d = {v[0], v[1], v[2]};
                return Vec{p[0], p[1], p[2]};
            };
            Vec d;
            Vec point = at(parts.front(), 0, &d);
            for (Part const& part : parts)
                for (int k = 1; k <= kSteps; ++k) {
                    const Vec next = at(part, k, &d);
                    length += Length(next - point);
                    point = next;
                }
            Vec tangent, frame;
            auto end = [&](double u) {
                cubic->ends.insert(cubic->ends.end(), {float(frame.x), float(frame.y), float(frame.z), float(u)});
            };
            auto values = [&](std::vector<double> const& v) {
                for (double value : v) out.primvarValues.push_back(float(value));
            };
            for (size_t n = 0; n < parts.size(); ++n) {
                Part const& part = parts[n];
                cubic->add(part.controls, n == 0);
                Vec from = at(part, 0, &d);
                for (int k = 0; k <= kSteps; ++k) {
                    const Vec to = at(part, k, &d), step = to - from;
                    const Vec next = Normalized(d, Normalized(step, n + k > 0 ? tangent : Vec{0, 0, 1}));
                    if (n + k == 0) {
                        frame = AnyNormal(next);
                        end(0.0);
                    } else {
                        frame = NextFrame(frame, step, tangent, next);
                    }
                    tangent = next;
                    from = to;
                }
                end((part.segment + part.end) / layout.segments);
                if (!stride) continue;
                auto value = [&](double u) {
                    return evaluate(part.segment, part.begin + (part.end - part.begin) * u).primvars;
                };
                for (uint32_t h = 0; h < cubic->halves; ++h) {
                    // A part starts with the values the last one ends with, as `ends` does.
                    const std::vector<double> begin = h > 0 ? value(0.5)
                        : n > 0 ? evaluate(parts[n - 1].segment, parts[n - 1].end).primvars : evaluate(0, 0.0).primvars;
                    values(begin);
                    if (cubic->halves == 1) continue;
                    // The quadratic through the half's ends and middle.
                    std::vector<double> middle = value(0.5 * h + 0.25);
                    const std::vector<double> last = value(0.5 * h + 0.5);
                    for (size_t k = 0; k < middle.size(); ++k) middle[k] = 2.0 * middle[k] - 0.5 * (begin[k] + last[k]);
                    values(middle);
                }
                if (n + 1 == parts.size()) values(value(1.0));
            }
            out.curveLengths.push_back(float(length));
            ++out.curves;
            continue;
        }

        // The curve's vertices: its segments' ends, and those of their parts.
        std::vector<Sample> samples;
        std::vector<double> params;
        for (uint32_t s = 0; s < layout.segments; ++s) {
            const Sample end = evaluate(s, 1.0);
            samples.push_back(evaluate(s, 0.0));
            params.push_back(double(s) / layout.segments);
            const uint32_t parts = LinearParts(Length(end.p - samples.back().p), std::max(samples.back().r, end.r));
            for (uint32_t k = 1; k < parts; ++k) {
                samples.push_back(evaluate(s, double(k) / parts));
                params.push_back((s + double(k) / parts) / layout.segments);
            }
        }
        samples.push_back(evaluate(layout.segments - 1, 1.0));
        params.push_back(1.0);
        if (desc.wrap == Wrap::Periodic) samples.back().p = samples.front().p;

        // Coincident consecutive vertices make no piece.
        std::vector<size_t> kept;
        for (size_t i = 0; i < samples.size(); ++i)
            if (kept.empty() || Length(samples[i].p - samples[kept.back()].p) > 0.0) kept.push_back(i);
        if (kept.size() < 2) {
            drop("has no length");
            continue;
        }

        // Tangents and a rotation-minimising frame (double reflection).
        const uint32_t base = uint32_t(out.vertices.size() / 4);
        const uint32_t curve = uint32_t(out.curves);
        Vec frame;
        Vec previousTangent;
        double length = 0.0;
        for (size_t n = 0; n < kept.size(); ++n) {
            Sample const& sample = samples[kept[n]];
            const Vec chord = n + 1 < kept.size() ? samples[kept[n + 1]].p - sample.p
                                                  : sample.p - samples[kept[n - 1]].p;
            const Vec tangent = Normalized(chord, Vec{0, 0, 1});
            if (n == 0) {
                frame = AnyNormal(tangent);
            } else {
                const Vec step = sample.p - samples[kept[n - 1]].p;
                length += Length(step);
                frame = NextFrame(frame, step, previousTangent, tangent);
            }
            previousTangent = tangent;
            out.vertices.insert(out.vertices.end(),
                                {float(sample.p.x), float(sample.p.y), float(sample.p.z), float(sample.r)});
            out.tangents.insert(out.tangents.end(), {float(tangent.x), float(tangent.y), float(tangent.z)});
            out.frames.insert(out.frames.end(), {float(frame.x), float(frame.y), float(frame.z)});
            out.curveU.push_back(float(params[kept[n]]));
            for (double value : sample.primvars) out.primvarValues.push_back(float(value));
            if (n + 1 < kept.size()) {
                out.pieces.push_back(base + uint32_t(n));
                out.pieceCurve.push_back(curve);
            }
        }
        out.curveLengths.push_back(float(length));
        ++out.curves;
    }
    if (out.droppedCurves > 16)
        out.warnings.push_back(std::to_string(out.droppedCurves - 16) + " more curves skipped");
    return out;
}

std::string RefusalReason(CurvesDesc const& desc)
{
    try {
        const ConvertedCurves checked = Convert(desc, 1.0, true);
        if (checked.curves > 0) return {};
        return checked.warnings.empty() ? "there is no curve" : "no curve can be drawn (" + checked.warnings.front() + ")";
    } catch (Error const& error) {
        return error.what();
    }
}

} // namespace prism::curves
