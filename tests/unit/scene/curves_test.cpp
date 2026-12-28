// Curves: USD's counts per type, basis and wrap, the converted segments against
// the cubic, wraps, widths, primvars, invalid curves, PrototypeId, SDK ray hits, and the
// warning about time-sampled points.
//   prism_curves_test
#include <prism/renderer.h>
#include <prism/scene.h>

#include "scene/cubic_curves.h"
#include "scene/curve_conversion.h"
#include "scene/scene_internal.h"
#include "scene/scene_manager.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <variant>
#include <vector>

namespace {

using prism::CurvesDesc;
using Type = CurvesDesc::Type;
using Basis = CurvesDesc::Basis;
using Wrap = CurvesDesc::Wrap;

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

bool throws(std::function<void()> const& f, std::string* message = nullptr,
            prism::ErrorCode code = prism::ErrorCode::InvalidArgument)
{
    try {
        f();
    } catch (prism::Error const& error) {
        if (message) *message = error.what();
        return error.code() == code;
    } catch (...) {
        return false;
    }
    return false;
}

// Views over vectors the test keeps alive.
template <class T>
prism::BufferView View(std::vector<T> const& values, uint32_t components, prism::DataType type)
{
    return prism::BufferView::Of(values, components, type);
}

struct Curves {
    std::vector<float> points;
    std::vector<int> counts, indices;
    std::vector<float> widths;
    CurvesDesc desc;
    CurvesDesc const& build()
    {
        desc.points = prism::Constant(View(points, 3, prism::DataType::Float32));
        desc.curveVertexCounts = View(counts, 1, prism::DataType::Int32);
        if (!indices.empty()) desc.curveIndices = View(indices, 1, prism::DataType::Int32);
        if (!widths.empty()) desc.widths = View(widths, 1, prism::DataType::Float32);
        return desc;
    }
};

float Distance(float const* a, float const* b)
{
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

// USD's counts (UsdGeomBasisCurves): segments and varying values.
void TestLayouts()
{
    struct Case {
        Type type;
        Basis basis;
        Wrap wrap;
        uint32_t count;
        bool valid;
        uint32_t segments, varying;
    };
    const Case cases[] = {
        {Type::Linear, Basis::Bezier, Wrap::Nonperiodic, 2, true, 1, 2},
        {Type::Linear, Basis::Bezier, Wrap::Nonperiodic, 5, true, 4, 5},
        {Type::Linear, Basis::Bezier, Wrap::Nonperiodic, 1, false, 0, 0},
        {Type::Linear, Basis::Bezier, Wrap::Periodic, 4, true, 4, 4},
        {Type::Linear, Basis::Bezier, Wrap::Pinned, 3, true, 2, 3},
        {Type::Cubic, Basis::Bezier, Wrap::Nonperiodic, 4, true, 1, 2},
        {Type::Cubic, Basis::Bezier, Wrap::Nonperiodic, 7, true, 2, 3},
        {Type::Cubic, Basis::Bezier, Wrap::Nonperiodic, 5, false, 0, 0},
        {Type::Cubic, Basis::Bezier, Wrap::Periodic, 6, true, 2, 2},
        {Type::Cubic, Basis::Bspline, Wrap::Nonperiodic, 4, true, 1, 2},
        {Type::Cubic, Basis::Bspline, Wrap::Nonperiodic, 6, true, 3, 4},
        {Type::Cubic, Basis::Bspline, Wrap::Periodic, 5, true, 5, 5},
        {Type::Cubic, Basis::Bspline, Wrap::Pinned, 2, true, 1, 2},
        {Type::Cubic, Basis::Bspline, Wrap::Pinned, 5, true, 4, 5},
        {Type::Cubic, Basis::CatmullRom, Wrap::Nonperiodic, 3, false, 0, 0},
        {Type::Cubic, Basis::CatmullRom, Wrap::Nonperiodic, 5, true, 2, 3},
        {Type::Cubic, Basis::CatmullRom, Wrap::Periodic, 4, true, 4, 4},
        {Type::Cubic, Basis::CatmullRom, Wrap::Pinned, 3, true, 2, 3},
    };
    for (Case const& c : cases) {
        prism::curves::CurveLayout layout;
        const bool valid = prism::curves::LayoutCurve(c.type, c.basis, c.wrap, c.count, &layout);
        const std::string name = "layout type " + std::to_string(int(c.type)) + " basis " +
                                 std::to_string(int(c.basis)) + " wrap " + std::to_string(int(c.wrap)) + " count " +
                                 std::to_string(c.count);
        check(valid == c.valid, name + ": validity");
        if (valid && c.valid) {
            check(layout.segments == c.segments, name + ": segments " + std::to_string(layout.segments));
            check(layout.varyingCount == c.varying, name + ": varying " + std::to_string(layout.varyingCount));
        }
    }
    // One point fewer than a curve needs: the warning says how many it takes.
    for (Type type : {Type::Linear, Type::Cubic})
        for (Basis basis : {Basis::Bezier, Basis::Bspline, Basis::CatmullRom})
            for (Wrap wrap : {Wrap::Nonperiodic, Wrap::Periodic, Wrap::Pinned}) {
                prism::curves::CurveLayout layout;
                int least = 1;
                while (!prism::curves::LayoutCurve(type, basis, wrap, uint32_t(least), &layout)) ++least;
                Curves shorter;
                shorter.points.assign(size_t(3 * (least - 1)), 0.0f);
                shorter.counts = {least - 1};
                shorter.desc.type = type;
                shorter.desc.basis = basis;
                shorter.desc.wrap = wrap;
                const auto converted = prism::curves::Convert(shorter.build(), 1.0);
                const std::string warning = converted.warnings.empty() ? "" : converted.warnings[0];
                const size_t number = warning.find_first_of("0123456789", warning.find("need"));
                check(number != std::string::npos && std::stoi(warning.substr(number)) == least,
                      "a curve that needs " + std::to_string(least) + " points: '" + warning + "'");
            }
    // The weights of every basis add up to one.
    for (Basis basis : {Basis::Bezier, Basis::Bspline, Basis::CatmullRom})
        for (double t : {0.0, 0.3, 1.0}) {
            double w[4], d[4];
            prism::curves::CubicWeights(basis, t, w, d);
            check(std::abs(w[0] + w[1] + w[2] + w[3] - 1.0) < 1e-12, "cubic weights are a partition of unity");
            check(std::abs(d[0] + d[1] + d[2] + d[3]) < 1e-12, "derivative weights add up to zero");
        }
}

// The cubic at curve parameter s in [0, segments] (nonperiodic Bezier).
void Bezier(std::vector<float> const& p, double s, double out[3])
{
    const int segment = std::min(int(s), int(p.size() / 3 - 1) / 3 - 1);
    double w[4], d[4];
    prism::curves::CubicWeights(Basis::Bezier, s - segment, w, d);
    for (int k = 0; k < 3; ++k) {
        out[k] = 0;
        for (int j = 0; j < 4; ++j) out[k] += w[j] * p[3 * (3 * segment + j) + k];
    }
}

// The first and last point of a cubic curve's segments, with the radius.
std::array<float, 4> First(prism::curves::ConvertedCurves const& r) { return r.cubic->point(0, 0.0f); }
std::array<float, 4> Last(prism::curves::ConvertedCurves const& r)
{
    return r.cubic->point(r.cubic->segments.size() - 1, 1.0f);
}

void TestConversion()
{
    // A bent Bezier of two segments: the parts it is traced in lie on it, and its
    // ends are its first and last control points.
    Curves bent;
    bent.points = {0, 0, 0, 1, 2, 0, 2, -2, 0, 3, 0, 0, 4, 2, 1, 5, -1, 2, 6, 0, 0};
    bent.counts = {7};
    bent.widths = {0.1f};
    bent.desc.widthsInterpolation = prism::Interpolation::Constant;
    const auto r = prism::curves::Convert(bent.build(), 1.0);
    check(r.curves == 1 && r.droppedCurves == 0 && r.cubic && r.vertices.empty(), "bent: one curve");
    prism::curves::CubicCurves const& curve = *r.cubic;
    check(curve.segments.size() > 2, "bent: sharp turns are split");
    check(Distance(First(r).data(), &bent.points[0]) < 1e-5f, "bent: starts at P0");
    check(Distance(Last(r).data(), &bent.points[18]) < 1e-5f, "bent: ends at P6");
    check(std::abs(First(r)[3] - 0.05f) < 1e-6f, "bent: radius is half the width");
    double worst = 0;
    for (size_t k = 0; k < curve.segments.size(); ++k) {
        float const* end = &curve.ends[4 * curve.end(k)];  // frame, u at the part's start; then its end's
        check(end[3] < end[7], "bent: u increases");
        for (float t : {0.0f, 0.3f, 1.0f}) {
            double c[3];
            Bezier(bent.points, 2.0 * ((1.0 - t) * end[3] + t * end[7]), c);
            const float cf[3] = {float(c[0]), float(c[1]), float(c[2])};
            worst = std::max(worst, double(Distance(curve.point(k, t).data(), cf)));
        }
        // At a joint the frame is the one of the part that ends there.
        const std::array<float, 4> d = curve.derivative(k, 1.0f);
        const float size = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        check(std::abs(d[0] * end[4] + d[1] * end[5] + d[2] * end[6]) < 1e-3f * size, "bent: frame normal to the tangent");
    }
    check(worst < 1e-5, "bent: parts on the cubic (" + std::to_string(worst) + ")");

    // The radius is half the width all along, cubic for vertex widths.
    const std::vector<float> widthCases[] = {
        {0.0f, 0.3f, 0.3f, 0.0f}, {0.3f, 0.3f, 0.3f, 0.0f}, {0.0f, 0.3f, 0.3f, 0.3f}, {0.3f, 0.2f, 0.1f, 0.0f}};
    for (Basis basis : {Basis::Bezier, Basis::Bspline, Basis::CatmullRom})
        for (std::vector<float> const& widths : widthCases) {
            Curves tube;
            tube.points = {0, 0, 0, 0, 0, 1, 0, 0, 2, 0, 0, 3};
            tube.counts = {4};
            tube.widths = widths;
            tube.desc.basis = basis;
            const auto t = prism::curves::Convert(tube.build(), 1.0);
            check(t.curves == 1 && t.cubic->segments.size() == 1, "tube: one segment");
            double error = 0.0;
            for (int i = 0; i <= 100; ++i) {
                double w[4], d[4], exact = 0.0;
                prism::curves::CubicWeights(basis, 0.01 * i, w, d);
                for (int j = 0; j < 4; ++j) exact += 0.5 * w[j] * widths[size_t(j)];
                error = std::max(error, std::abs(std::max(0.0, exact) - t.cubic->point(0, 0.01f * float(i))[3]));
            }
            check(error < 1e-6, "tube, basis " + std::to_string(int(basis)) + ": radius error " + std::to_string(error));
        }

    // A straight linear curve: one piece, exactly.
    Curves line;
    line.points = {0, 0, 0, 0, 0, 3};
    line.counts = {2};
    line.desc.type = Type::Linear;
    const auto straight = prism::curves::Convert(line.build(), 0.5);
    check(straight.pieces.size() == 1 && straight.vertices.size() == 8, "line: one piece");
    check(straight.defaultWidths && std::abs(straight.vertices[3] - 0.25f) < 1e-6f,
          "line: no widths: half the default width");
    check(std::abs(straight.curveLengths[0] - 3.0f) < 1e-5f, "line: length");

    // A long one: equal parts of at most 100 radii, with the values between its ends.
    line.points = {0, 0, 0, 0, 0, 300};
    const auto parts = prism::curves::Convert(line.build(), 2.0);
    check(parts.pieces.size() == 3 && parts.vertices.size() == 16, "long line: three pieces");
    check(parts.vertices.size() == 16 && std::abs(parts.vertices[4 * 1 + 2] - 100.0f) < 1e-4f &&
              std::abs(parts.curveU[2] - 2.0f / 3.0f) < 1e-6f,
          "long line: equal pieces");
    check(std::abs(parts.curveLengths[0] - 300.0f) < 1e-3f, "long line: length");
    // Widths and primvars along it do not change where it is cut, in equal parts of the
    // widest radius; the next segment is short and stays whole.
    Curves taper;
    taper.points = {0, 0, 0, 0, 0, 800, 0, 1, 800};
    taper.counts = {3};
    taper.widths = {4, 1, 1};
    taper.desc.type = Type::Linear;
    const std::vector<float> along{0, 8, 9};
    taper.desc.primvars.push_back({"heat", prism::Interpolation::Vertex, View(along, 1, prism::DataType::Float32)});
    const std::vector<float> varying{4, -4, 0};
    taper.desc.primvars.push_back({"shade", prism::Interpolation::Varying, View(varying, 1, prism::DataType::Float32)});
    const auto cut = prism::curves::Convert(taper.build(), 1.0);
    check(cut.pieces.size() == 5 && cut.curveU.size() == 6 && cut.primvarValues.size() == 12, "taper: four parts and one");
    for (size_t i = 0; i < 5 && cut.curveU.size() == 6 && cut.primvarValues.size() == 12; ++i) {
        const float t = float(i) / 4.0f;
        check(std::abs(cut.vertices[4 * i + 2] - 800.0f * t) < 1e-3f &&
                  std::abs(cut.vertices[4 * i + 3] - (2.0f - 1.5f * t)) < 1e-6f &&
                  std::abs(cut.primvarValues[2 * i] - 8.0f * t) < 1e-5f &&
                  std::abs(cut.primvarValues[2 * i + 1] - (4.0f - 8.0f * t)) < 1e-5f && std::abs(cut.curveU[i] - 0.5f * t) < 1e-6f,
              "taper: values at cut " + std::to_string(i));
    }
    // A very thin line stays at 16 parts.
    line.points = {0, 0, 0, 0, 0, 1000000};
    check(prism::curves::Convert(line.build(), 2.0).pieces.size() == 16, "very long line: sixteen pieces");

    // A periodic linear square closes on itself.
    Curves square;
    square.points = {0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0};
    square.counts = {4};
    square.desc.type = Type::Linear;
    square.desc.wrap = Wrap::Periodic;
    const auto closed = prism::curves::Convert(square.build(), 1.0);
    const size_t sn = closed.vertices.size() / 4;
    check(closed.pieces.size() == 4 && sn == 5, "square: four pieces");
    check(Distance(&closed.vertices[0], &closed.vertices[4 * (sn - 1)]) < 1e-6f, "square: closed");

    // Pinned B-spline and Catmull-Rom reach their end points; a nonperiodic
    // B-spline does not.
    for (Basis basis : {Basis::Bspline, Basis::CatmullRom}) {
        Curves pinned;
        pinned.points = {0, 0, 0, 1, 1, 0, 2, -1, 0, 3, 0, 0};
        pinned.counts = {4};
        pinned.desc.basis = basis;
        pinned.desc.wrap = Wrap::Pinned;
        const auto p = prism::curves::Convert(pinned.build(), 1.0);
        check(Distance(First(p).data(), &pinned.points[0]) < 1e-5f, "pinned: starts at P0");
        check(Distance(Last(p).data(), &pinned.points[9]) < 1e-5f, "pinned: ends at P3");
    }
    Curves open;
    open.points = {0, 0, 0, 1, 1, 0, 2, -1, 0, 3, 0, 0};
    open.counts = {4};
    open.desc.basis = Basis::Bspline;
    check(Distance(First(prism::curves::Convert(open.build(), 1.0)).data(), &open.points[0]) > 0.1f,
          "nonperiodic B-spline: not at P0");
}

void TestData()
{
    // Indices give the same curve as the points in order.
    Curves direct, indexed;
    direct.points = {0, 0, 0, 1, 1, 0, 2, 1, 0, 3, 0, 0};
    direct.counts = {4};
    indexed.points = {3, 0, 0, 2, 1, 0, 1, 1, 0, 0, 0, 0};
    indexed.indices = {3, 2, 1, 0};
    indexed.counts = {4};
    const auto a = prism::curves::Convert(direct.build(), 1.0);
    const auto b = prism::curves::Convert(indexed.build(), 1.0);
    check(a.cubic->controls == b.cubic->controls, "indices: the same curve");

    // Of several time samples, the one nearest to time 0.
    using Times = std::vector<double>;
    for (Times const& times : {Times{-0.5, -0.25, 0.0, 0.25, 0.5}, Times{-1.0, 0.0, 0.5}}) {
        Curves line;
        line.points = {0, 0, 0, 0, 0, 1};
        line.counts = {2};
        line.desc.type = Type::Linear;
        CurvesDesc desc = line.build();
        std::vector<std::vector<float>> positions;
        for (double time : times) positions.push_back({float(time), 0, 0, float(time), 0, 1});
        desc.points.clear();
        for (size_t i = 0; i < times.size(); ++i)
            desc.points.push_back({times[i], View(positions[i], 3, prism::DataType::Float32)});
        const auto nearest = prism::curves::Convert(desc, 1.0);
        check(nearest.vertices.size() == 8 && nearest.vertices[0] == 0.0f,
              std::to_string(times.size()) + " time samples: the one nearest to time 0");
    }

    // Vertex widths and a vertex primvar follow the curve; a constant primvar
    // is everywhere.
    Curves varying;
    varying.points = {0, 0, 0, 0, 0, 1, 0, 0, 2, 0, 0, 3};
    varying.counts = {4};
    varying.widths = {0.2f, 0.2f, 0.4f, 0.4f};
    std::vector<float> heat = {0, 1, 2, 3}, tint = {0.5f, 0.25f, 1.0f};
    varying.desc.primvars.push_back({"heat", prism::Interpolation::Vertex, View(heat, 1, prism::DataType::Float32)});
    varying.desc.primvars.push_back({"tint", prism::Interpolation::Constant, View(tint, 3, prism::DataType::Float32)});
    const auto v = prism::curves::Convert(varying.build(), 1.0);
    const size_t n = v.cubic->value(v.cubic->segments.size() - 1) + 5;  // the values' count: one more than 4 per segment
    check(std::abs(First(v)[3] - 0.1f) < 1e-6f && std::abs(Last(v)[3] - 0.2f) < 1e-6f, "widths: radius from 0.1 to 0.2");
    check(v.primvars.size() == 2 && v.primvars[0].name == "heat" && v.primvarStride == 4, "primvars: by name");
    check(std::abs(v.primvarValues[0]) < 1e-6f &&
              std::abs(v.primvarValues[size_t(v.primvarStride) * (n - 1)] - 3.0f) < 1e-5f,
          "primvars: vertex values at the ends");
    check(std::abs(v.primvarValues[1] - 0.5f) < 1e-6f && std::abs(v.primvarValues[3] - 1.0f) < 1e-6f,
          "primvars: constant tint");

    // A curve with an invalid count is dropped with a warning; the others stay.
    Curves mixed;
    mixed.points = {0, 0, 0, 1, 0, 0, 2, 0, 0, 3, 0, 0, 0, 1, 0, 1, 1, 0, 2, 1, 0, 3, 1, 0, 4, 1, 0};
    mixed.counts = {4, 5};
    const auto m = prism::curves::Convert(mixed.build(), 1.0);
    check(m.curves == 1 && m.droppedCurves == 1 && !m.warnings.empty(), "invalid count: dropped");
    check(prism::curves::RefusalReason(mixed.build()).empty(), "a valid curve beside an invalid one: not refused");
    mixed.counts = {2, 7};
    mixed.desc.basis = Basis::Bezier;
    check(prism::curves::RefusalReason(mixed.build()).empty(), "a valid second curve: not refused");
    Curves refused;
    refused.points = {0, 0, 0, 1, 0, 0, 2, 0, 0};
    refused.counts = {3};
    check(prism::curves::RefusalReason(refused.build()).find("invalid vertex count (3)") != std::string::npos,
          "only invalid counts: refused with the reason");
    refused.counts = {4};
    check(prism::curves::RefusalReason(refused.build()).find("add up to 4") != std::string::npos,
          "counts that do not fit the points: refused with the reason");
    // Points that all coincide: nothing is converted, so the check refuses them, for every kind.
    Curves still;
    for (int i = 0; i < 8; ++i) still.points.insert(still.points.end(), {0.1f, -2.3f, 7.7f});
    still.counts = {4, 4};
    for (auto type : {prism::CurvesDesc::Type::Linear, prism::CurvesDesc::Type::Cubic})
        for (auto basis : {Basis::Bezier, Basis::Bspline, Basis::CatmullRom})
            for (auto wrap : {prism::CurvesDesc::Wrap::Nonperiodic, prism::CurvesDesc::Wrap::Pinned}) {
                still.desc.type = type;
                still.desc.basis = basis;
                still.desc.wrap = wrap;
                check(prism::curves::Convert(still.build(), 1.0).curves == 0, "coincident points: no curve");
                check(prism::curves::RefusalReason(still.build()).find("curve 0 has no length") != std::string::npos,
                      "coincident points: refused with the reason");
                Curves moved = still;
                moved.points.back() += 1.0f;
                check(prism::curves::Convert(moved.build(), 1.0).curves == 1 &&
                          prism::curves::RefusalReason(moved.build()).empty(),
                      "one point apart in the second curve: not refused");
            }

    // Negative and non-finite widths count as 0, with one warning. A curve
    // without any width above 0 is dropped; a tip of 0 is silent.
    using prism::Interpolation;
    const float nan = std::numeric_limits<float>::quiet_NaN(), infinite = std::numeric_limits<float>::infinity();
    struct WidthCase {
        const char* name;
        Interpolation interpolation;
        std::vector<float> widths;
        size_t invalidWarnings, dropped;
    };
    const WidthCase widthCases[] = {
        {"constant, negative", Interpolation::Constant, {-0.1f}, 1, 2},
        {"constant, NaN", Interpolation::Constant, {nan}, 1, 2},
        {"constant, infinite", Interpolation::Constant, {infinite}, 1, 2},
        {"constant, 0", Interpolation::Constant, {0.0f}, 0, 2},
        {"uniform, 0", Interpolation::Uniform, {0.0f, 0.1f}, 0, 1},
        {"uniform, negative", Interpolation::Uniform, {0.1f, -0.1f}, 1, 1},
        {"varying, 0", Interpolation::Varying, {0.0f, 0.0f, 0.1f, 0.0f}, 0, 1},
        {"vertex, tips of 0", Interpolation::Vertex, {0.1f, 0.0f, 0.1f, 0.0f}, 0, 0},
        {"vertex, two invalid", Interpolation::Vertex, {0.1f, nan, -0.1f, 0.1f}, 1, 0},
    };
    for (WidthCase const& c : widthCases) {
        Curves two;
        two.points = {0, 0, 0, 0, 0, 1, 1, 0, 0, 1, 0, 1};
        two.counts = {2, 2};
        two.desc.type = Type::Linear;
        two.widths = c.widths;
        two.desc.widthsInterpolation = c.interpolation;
        const auto r = prism::curves::Convert(two.build(), 1.0);
        size_t invalid = 0, dropped = 0;
        for (std::string const& warning : r.warnings) {
            invalid += warning.find("widths count as 0") != std::string::npos ? 1 : 0;
            dropped += warning.find("has no width above 0") != std::string::npos ? 1 : 0;
        }
        bool sized = true;
        for (size_t i = 3; i < r.vertices.size(); i += 4)
            sized = sized && std::isfinite(r.vertices[i]) && r.vertices[i] >= 0.0f;
        check(invalid == c.invalidWarnings && dropped == c.dropped && r.warnings.size() == invalid + dropped,
              std::string("widths: warnings (") + c.name + ")");
        check(r.droppedCurves == c.dropped && r.curves == 2 - c.dropped && sized,
              std::string("widths: curves (") + c.name + ")");
    }

    // Inconsistent descriptions throw.
    Curves wrong;
    wrong.points = {0, 0, 0, 1, 0, 0, 2, 0, 0};
    wrong.counts = {4};
    std::string message;
    check(throws([&] { prism::curves::Convert(wrong.build(), 1.0); }, &message) &&
              message.find("curveVertexCounts") != std::string::npos,
          "counts and points of different sizes throw");
    Curves widths;
    widths.points = {0, 0, 0, 1, 0, 0, 2, 0, 0, 3, 0, 0};
    widths.counts = {4};
    widths.widths = {1, 2, 3};
    check(throws([&] { prism::curves::Convert(widths.build(), 1.0); }), "widths of the wrong size throw");
}

void TestPrototypeId()
{
    // The layout of 1.0's std::variant<MeshId, SpheresId>: a binary built
    // against it reads the kind as the variant's index.
    using Old = std::variant<prism::MeshId, prism::SpheresId>;
    static_assert(sizeof(Old) == sizeof(prism::PrototypeId) && alignof(Old) == alignof(prism::PrototypeId));
    const prism::PrototypeId spheres = prism::SpheresId{7};
    const Old asOld = std::bit_cast<Old>(spheres);
    check(asOld.index() == 1 && std::get<1>(asOld).v == 7, "PrototypeId reads as 1.0's variant (spheres)");
    const prism::PrototypeId mesh = prism::MeshId{9};
    const Old meshOld = std::bit_cast<Old>(mesh);
    check(meshOld.index() == 0 && std::get<0>(meshOld).v == 9, "PrototypeId reads as 1.0's variant (mesh)");
    const prism::PrototypeId back = std::bit_cast<prism::PrototypeId>(Old(prism::SpheresId{3}));
    check(back.kind() == prism::PrototypeId::Kind::Spheres && back.value() == 3, "1.0's variant reads back");

    check(prism::PrototypeId() == prism::PrototypeId(prism::MeshId{}), "default: no mesh");
    check(!(prism::PrototypeId(prism::MeshId{1}) == prism::PrototypeId(prism::CurvesId{1})), "kinds differ");
    std::string message;
    check(throws([&] { (void)prism::PrototypeId(prism::CurvesId{2}).mesh(); }, &message) &&
              message.find("curves") != std::string::npos && message.find("mesh") != std::string::npos,
          "kind check names both kinds");
    check(prism::PrototypeId(prism::CurvesId{2}).curves().v == 2, "curves() of curves");
}

void TestScene()
{
    prism::RendererOptions options = prism::RendererOptions::FromEnvironment();
    options.color = {};
    options.color.workingSpace = "lin_rec709";
    prism::Renderer renderer(options);
    prism::SceneOptions sceneOptions;
    sceneOptions.defaultDome = false;
    sceneOptions.defaultCurveWidth = 0.5;
    prism::Scene scene = renderer.createScene(sceneOptions);

    // A straight tube along z, radius 0.25 (the default width), placed twice.
    Curves line;
    line.points = {0, 0, -1, 0, 0, 1};
    line.counts = {2};
    line.desc.type = Type::Linear;
    const prism::CurvesId curves = scene.addCurves(line.build());
    prism::InstanceDesc instance;
    instance.prototype = curves;
    scene.addInstance(instance);
    prism::Matrix4d moved;
    moved[3][0] = 3.0;
    instance.transform = prism::Constant(moved);
    scene.addInstance(instance);
    // Rotated (z to -y) and scaled unevenly (x 2, along 1.5) at x -4: radius
    // 0.5 along x, 0.25 along z.
    prism::Matrix4d turned;
    turned[0][0] = 2.0;
    turned[1][1] = 0.0;
    turned[1][2] = 1.0;
    turned[2][1] = -1.5;
    turned[2][2] = 0.0;
    turned[3][0] = -4.0;
    instance.transform = prism::Constant(turned);
    scene.addInstance(instance);
    scene.commit();
    bool reported = false;
    for (prism::Diagnostic const& diagnostic : scene.diagnostics())
        reported |= diagnostic.message.find("without widths") != std::string::npos;
    check(reported, "default widths: a diagnostic");
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    for (double x : {0.0, 3.0}) {
        const RayHit hit = manager.cast_ray(initialize_ray(Float3(float(x), -5.0f, 0.0f), Float3(0, 1, 0)));
        check(hit.geomid != int(RTC_INVALID_GEOMETRY_ID), "a ray hits the tube at x " + std::to_string(x));
        if (hit.geomid != int(RTC_INVALID_GEOMETRY_ID))
            check(std::abs(hit.t - 4.75f) < 1e-3f, "the hit is at the tube's radius (" + std::to_string(hit.t) + ")");
    }
    const RayHit miss = manager.cast_ray(initialize_ray(Float3(0.5f, -5.0f, 0.0f), Float3(0, 1, 0)));
    check(miss.geomid == int(RTC_INVALID_GEOMETRY_ID), "a ray beside the tube misses");
    // Curves are thin: a ray starting inside a tube leaves it without a hit
    // (CurveGeometry's filter), traced or tested for occlusion.
    for (double x : {0.0, 3.0}) {
        for (Float3 d : {Float3(0, 1, 0), Float3(0, 0.3f, 1).normalize(), Float3(1, 0, 0)}) {
            const RayHit inside = manager.cast_ray(initialize_ray(Float3(float(x), 0.1f, 0.0f), d));
            check(inside.geomid == int(RTC_INVALID_GEOMETRY_ID) || x == 0.0 && d.x() > 0.0f,
                  "a ray from inside the tube at x " + std::to_string(x) + " leaves it without a hit");
            RTCRay shadow = initialize_ray(Float3(float(x), 0.1f, 0.0f), d);
            shadow.tfar = 1.0f;
            rtcOccluded1(manager.scene, &shadow);
            check(shadow.tfar >= 0.0f, "a shadow ray from inside the tube at x " + std::to_string(x) + " is not blocked");
        }
    }
    for (Float3 d : {Float3(0, 0, 1), Float3(-1, 0, 0), Float3(-1, 0.5f, -1).normalize()}) {
        const RayHit inside = manager.cast_ray(initialize_ray(Float3(-4.0f, 0.0f, 0.1f), d));
        check(inside.geomid == int(RTC_INVALID_GEOMETRY_ID), "a ray from inside the turned tube leaves it without a hit");
    }
    const RayHit turnedHit = manager.cast_ray(initialize_ray(Float3(-4.0f, 0.0f, -5.0f), Float3(0, 0, 1)));
    check(turnedHit.geomid != int(RTC_INVALID_GEOMETRY_ID) && std::abs(turnedHit.t - 4.75f) < 1e-3f &&
              turnedHit.front_face && turnedHit.curve,
          "a ray hits the turned tube from outside (t " + std::to_string(turnedHit.t) + ")");
    const RayHit turnedSide = manager.cast_ray(initialize_ray(Float3(-9.0f, 0.0f, 0.0f), Float3(1, 0, 0)));
    check(turnedSide.geomid != int(RTC_INVALID_GEOMETRY_ID) && std::abs(turnedSide.t - 4.5f) < 1e-3f,
          "the turned tube's radius along x is 0.5 (t " + std::to_string(turnedSide.t) + ")");
    // From inside the first tube towards the second: the second still blocks
    // (at x 3 - sqrt(0.25^2 - 0.1^2)).
    const RayHit across = manager.cast_ray(initialize_ray(Float3(0.0f, 0.1f, 0.0f), Float3(1, 0, 0)));
    check(across.geomid != int(RTC_INVALID_GEOMETRY_ID) && std::abs(across.t - 2.770871f) < 1e-3f &&
              across.front_face,
          "a ray leaving one tube hits the next from outside (t " + std::to_string(across.t) + ")");

    // Kind checks: an instance of removed curves and a kind mismatch throw.
    check(throws([&] {
              prism::InstanceDesc bad;
              bad.prototype = prism::CurvesId{12345};
              scene.addInstance(bad);
          }, nullptr, prism::ErrorCode::InvalidHandle),
          "an instance of unknown curves throws");
    check(throws([&] {
              Curves wrong;
              wrong.points = {0, 0, 0};
              wrong.counts = {4};
              scene.addCurves(wrong.build());
          }),
          "inconsistent curves throw when added");

    // Curves without a valid width render nothing; diagnostics say why.
    line.widths = {-0.1f};
    line.desc.widthsInterpolation = prism::Interpolation::Constant;
    instance.prototype = scene.addCurves(line.build());
    scene.addInstance(instance);
    scene.commit();
    int reasons = 0;
    for (prism::Diagnostic const& diagnostic : scene.diagnostics())
        reasons += diagnostic.message.find("widths count as 0") != std::string::npos ||
                           diagnostic.message.find("has no width above 0") != std::string::npos ? 1 : 0;
    check(reasons == 2, "curves of a negative width: " + std::to_string(reasons) + " diagnostics");
}

// Time-sampled points render the sample nearest to time 0: a diagnostic once
// the curves show, and one warning in the renderer's log. Time-sampled
// transforms and hidden curves give neither.
void TestDeformingCurves()
{
    int logged = 0;
    prism::RendererOptions options = prism::RendererOptions::FromEnvironment();
    options.log = [&](prism::LogLevel, std::string_view category, std::string_view) {
        logged += category == "motion" ? 1 : 0;
    };
    prism::Renderer renderer(options);
    prism::Scene scene = renderer.createScene();
    const auto reported = [&] {
        int count = 0;
        for (prism::Diagnostic const& diagnostic : scene.diagnostics())
            count += diagnostic.message.find("deformation of curves") != std::string::npos ? 1 : 0;
        return count;
    };
    Curves line;
    line.points = {0, 0, -1, 0, 0, 1};
    line.counts = {2};
    line.desc.type = Type::Linear;
    prism::InstanceDesc instance;
    instance.prototype = scene.addCurves(line.build());
    prism::Matrix4d moved;
    moved[3][0] = 1.0;
    instance.transform = {{0.0, prism::Matrix4d()}, {1.0, moved}};
    scene.addInstance(instance);
    scene.commit();
    check(reported() == 0 && logged == 0, "moving curves: no warning");

    static const std::vector<float> later{0, 1, -1, 0, 1, 1};
    for (int i = 1; i <= 2; ++i) {
        prism::CurvesDesc desc = line.build();
        desc.points.push_back({double(i), prism::BufferView::Of(later, 3, prism::DataType::Float32)});
        instance.prototype = scene.addCurves(desc);
        instance.visible = false;
        const prism::InstanceId id = scene.addInstance(instance);
        scene.commit();
        check(reported() == 0 && logged == i - 1, "hidden time-sampled points: no warning");
        scene.setVisible(id, true);
        scene.commit();
        check(reported() == 1, "time-sampled points: a diagnostic (" + std::to_string(reported()) + ")");
        check(logged == 1, "time-sampled points: one warning (" + std::to_string(logged) + ")");
        scene.setTransform(id, prism::Constant(moved));
        scene.commit();
        check(reported() == 0, "time-sampled points: one diagnostic");
    }
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    const RayHit hit = manager.cast_ray(initialize_ray(Float3(1.0f, -5.0f, 0.0f), Float3(0, 1, 0)));
    check(hit.geomid != int(RTC_INVALID_GEOMETRY_ID) && std::abs(hit.t - 4.5f) < 1e-3f,
          "the points nearest to time 0 render (t " + std::to_string(hit.t) + ")");
}

} // namespace

int main()
{
    TestLayouts();
    TestConversion();
    TestData();
    TestPrototypeId();
    TestScene();
    TestDeformingCurves();
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "curves: all checks passed\n";
    return 0;
}
