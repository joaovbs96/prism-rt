// The studio backdrop (include/prism/backdrop.h): scene bounds, the
// backdrop's prims and lighting at commit, removal, misuse, and the framing
// camera (the bounds inside the image, every border ray on the backdrop), and
// the light the subject bounces to it.
//   prism_backdrop_test
#include <prism/backdrop.h>
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>

#include "camera/camera_rays.h"
#include "scene/backdrop_geometry.h"
#include "scene/environment.h"
#include "scene/scene_internal.h"
#include "scene/scene_manager.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

bool throws(prism::ErrorCode code, std::function<void()> const& f)
{
    try {
        f();
    } catch (prism::Error const& error) {
        return error.code() == code;
    } catch (...) {
        return false;
    }
    return false;
}

bool near(double a, double b, double tolerance = 1e-6) { return std::abs(a - b) <= tolerance; }

prism::Matrix4d translate(double x, double y, double z)
{
    prism::Matrix4d m;
    m[3][0] = x; m[3][1] = y; m[3][2] = z;
    return m;
}

// A unit cube [0,1]^3 as a triangle list.
prism::MeshDesc cube(bool instanced)
{
    static const std::vector<float> points{0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0,
                                           0, 0, 1, 1, 0, 1, 1, 1, 1, 0, 1, 1};
    static const std::vector<int32_t> indices{0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 1, 5, 0, 5, 4,
                                              1, 2, 6, 1, 6, 5, 2, 3, 7, 2, 7, 6, 3, 0, 4, 3, 4, 7};
    prism::MeshDesc mesh;
    mesh.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
    mesh.faceVertexIndices = prism::BufferView::Of(indices, 1, prism::DataType::Int32);
    mesh.instanced = instanced;
    return mesh;
}

prism::RendererOptions options()
{
    prism::RendererOptions result = prism::RendererOptions::FromEnvironment();
    result.color = {};
    result.color.workingSpace = "lin_rec709";
    return result;
}

RayHit cast(SceneManager& scene, Float3 origin, Float3 direction)
{
    return scene.cast_ray(initialize_ray(origin, direction));
}

// The subject: a cube at (2,0,0) and an instanced cube at (-1,0,0) scaled 2x
// (bounds x -1..3, y 0..2, z 0..2), a sphere light and a constant
// environment of its own.
struct Subject {
    prism::LightId light;
    prism::EnvironmentId environment;
};
Subject build(prism::Scene& scene)
{
    const prism::MeshId plain = scene.addMesh(cube(false));
    const prism::MeshId instanced = scene.addMesh(cube(true));
    prism::InstanceDesc a;
    a.prototype = plain;
    a.transform = prism::Constant(translate(2, 0, 0));
    scene.addInstance(a);
    prism::InstanceDesc b;
    b.prototype = instanced;
    prism::Matrix4d scaled = translate(-1, 0, 0);
    scaled[0][0] = scaled[1][1] = scaled[2][2] = 2;
    b.transform = prism::Constant(scaled);
    scene.addInstance(b);
    prism::InstanceDesc hidden;
    hidden.prototype = plain;
    hidden.transform = prism::Constant(translate(100, 0, 0));
    hidden.visible = false;
    scene.addInstance(hidden);
    prism::LightDesc light;
    light.shape = prism::LightDesc::Shape::Sphere;
    light.transform = prism::Constant(translate(0, 5, 5));
    light.intensity = 10;
    prism::EnvironmentDesc environment;
    environment.kind = prism::EnvironmentDesc::Kind::Constant;
    environment.color = Color3(0.25f, 0.5f, 0.75f);
    return {scene.addLight(light), scene.addEnvironment(environment)};
}

void bounds(prism::Renderer const& renderer)
{
    prism::Scene scene = renderer.createScene();
    check(prism::SceneBounds(scene).empty(), "an empty scene has empty bounds");
    build(scene);
    const prism::Bounds b = prism::SceneBounds(scene);
    check(near(b.min[0], -1) && near(b.min[1], 0) && near(b.min[2], 0) && near(b.max[0], 3) &&
              near(b.max[1], 2) && near(b.max[2], 2),
          "the bounds hold the visible cubes, the instanced one scaled");
}

// Two lines of curves, placed twice as large at x = 1: the bounds hold their
// control points with the widest valid radius, or the default curve width's.
void curveBounds(prism::Renderer const& renderer)
{
    static const std::vector<float> points{0, 0, 0, 2, 0, 0, 0, 1, 0, 2, 1, 0};
    static const std::vector<int32_t> counts{2, 2};
    static const std::vector<float> widths[] = {
        {}, {0.25f, 0.5f}, {-3.0f, 0.5f}, {std::numeric_limits<float>::infinity(), 0.5f}};
    for (std::vector<float> const& authored : widths) {
        prism::SceneOptions sceneOptions;
        sceneOptions.defaultCurveWidth = 2.0;
        prism::Scene scene = renderer.createScene(sceneOptions);
        prism::CurvesDesc curves;
        curves.type = prism::CurvesDesc::Type::Linear;
        curves.points = prism::Constant(prism::BufferView::Of(points, 3, prism::DataType::Float32));
        curves.curveVertexCounts = prism::BufferView::Of(counts, 1, prism::DataType::Int32);
        if (!authored.empty()) {
            curves.widths = prism::BufferView::Of(authored, 1, prism::DataType::Float32);
            curves.widthsInterpolation = prism::Interpolation::Uniform;
        }
        prism::InstanceDesc instance;
        instance.prototype = scene.addCurves(curves);
        prism::Matrix4d placement = translate(1, 0, 0);
        placement[0][0] = placement[1][1] = placement[2][2] = 2;
        instance.transform = prism::Constant(placement);
        scene.addInstance(instance);
        const double r = authored.empty() ? 2.0 : 0.5;  // in world space
        const prism::Bounds b = prism::SceneBounds(scene);
        check(near(b.min[0], 1 - r) && near(b.min[1], -r) && near(b.min[2], -r) && near(b.max[0], 5 + r) &&
                  near(b.max[1], 2 + r) && near(b.max[2], r),
              "the bounds hold curves with " +
                  (authored.empty() ? "the default width" : "widths from " + std::to_string(authored[0])));
    }
}

void lighting(prism::Renderer const& renderer, prism::UpAxis axis)
{
    prism::Scene scene = renderer.createScene();
    build(scene);
    prism::BackdropOptions options;
    options.style = prism::BackdropStyle::Dark;
    options.upAxis = axis;
    const prism::Backdrop backdrop = prism::AddBackdrop(scene, options);
    check(backdrop.style == prism::BackdropStyle::Dark && backdrop.upAxis == axis, "the backdrop keeps its style");
    check(backdrop.mesh && backdrop.instance && backdrop.material && backdrop.lights.size() == 1 &&
              backdrop.environment,
          "the backdrop has its mesh, instance, material, key light and dome");
    check(near(backdrop.bounds.max[0], 3), "the backdrop's bounds are the scene's");
    check(throws(prism::ErrorCode::InvalidArgument, [&] { prism::AddBackdrop(scene, options); }),
          "a second backdrop is refused");
    check(near(prism::SceneBounds(scene).max[0], 3), "the backdrop is not in the scene bounds");

    prism::CommitResult result = scene.commit();
    SceneManager& manager = prism::detail::SceneAccess::committed(scene);
    check(result.lights == 1 && manager.lights.size() == 1, "only the backdrop's key light renders");
    const Color3 sky = manager.environment->radiance(Float3(0, 1, 0));
    check(std::abs(sky.x() - 0.25f) > 0.05f || std::abs(sky.z() - 0.75f) > 0.05f,
          "the backdrop's dome replaces the scene's environment");
    // The floor, just below the bounds, beside the subject.
    // In front of the subject: +Z for Y up, -Y for Z up.
    const int up = axis == prism::UpAxis::Y ? 1 : 2;
    const Float3 origin = axis == prism::UpAxis::Y ? Float3(-4, 5, 4) : Float3(-4, -4, 5);
    const Float3 down = axis == prism::UpAxis::Y ? Float3(0, -1, 0) : Float3(0, 0, -1);
    const RayHit floor = cast(manager, origin, down);
    check(floor.geomid != int(RTC_INVALID_GEOMETRY_ID) && floor.p[up] < 0.0f && floor.p[up] > -0.01f,
          "a ray down beside the subject hits the floor just below it");

    prism::RemoveBackdrop(scene, backdrop);
    result = scene.commit();
    SceneManager& restored = prism::detail::SceneAccess::committed(scene);
    check(result.lights == 1 && restored.lights.size() == 1, "removed, the scene's light renders again");
    const Color3 own = restored.environment->radiance(Float3(0, 1, 0));
    check(std::abs(own.x() - 0.25f) < 1e-3f && std::abs(own.z() - 0.75f) < 1e-3f,
          "removed, the scene's environment renders again");
    check(cast(restored, origin, down).geomid == int(RTC_INVALID_GEOMETRY_ID), "removed, the floor is gone");
    check(prism::SceneBounds(scene).max[0] > 2.9, "the scene keeps its geometry");

    // dome = false keeps the scene's environment.
    options.dome = false;
    const prism::Backdrop own_dome = prism::AddBackdrop(scene, options);
    check(!own_dome.environment, "without its dome the backdrop adds no environment");
    scene.commit();
    const Color3 kept = prism::detail::SceneAccess::committed(scene).environment->radiance(Float3(0, 1, 0));
    check(std::abs(kept.x() - 0.25f) < 1e-3f, "without its dome the scene's environment renders");
}

void misuse(prism::Renderer const& renderer)
{
    prism::Scene scene = renderer.createScene();
    check(throws(prism::ErrorCode::InvalidArgument, [&] { prism::AddBackdrop(scene); }),
          "a scene without geometry has no backdrop");
    build(scene);
    prism::BackdropOptions none;
    none.style = prism::BackdropStyle::None;
    check(throws(prism::ErrorCode::InvalidArgument, [&] { prism::AddBackdrop(scene, none); }),
          "the None style is refused");
    prism::BackdropOptions infinite;
    infinite.bounds = prism::Bounds{{0, 0, 0}, {INFINITY, 1, 1}};
    check(throws(prism::ErrorCode::InvalidArgument, [&] { prism::AddBackdrop(scene, infinite); }),
          "infinite bounds are refused");
    prism::BackdropStyle style;
    check(prism::ParseBackdropStyle("Dark", &style) && style == prism::BackdropStyle::Dark &&
              !prism::ParseBackdropStyle("grey", &style),
          "styles parse without case");
    prism::UpAxis axis;
    check(prism::ParseUpAxis("Z", &axis) && axis == prism::UpAxis::Z && !prism::ParseUpAxis("x", &axis),
          "up axes parse without case");
}

// World point and direction of a camera-space point and direction (row
// vectors, as Gf).
Float3 point(prism::Matrix4d const& m, double x, double y, double z)
{
    return Float3(float(x * m[0][0] + y * m[1][0] + z * m[2][0] + m[3][0]),
                  float(x * m[0][1] + y * m[1][1] + z * m[2][1] + m[3][1]),
                  float(x * m[0][2] + y * m[1][2] + z * m[2][2] + m[3][2]));
}
Float3 vector(prism::Matrix4d const& m, double x, double y, double z)
{
    return Float3(float(x * m[0][0] + y * m[1][0] + z * m[2][0]), float(x * m[0][1] + y * m[1][1] + z * m[2][1]),
                  float(x * m[0][2] + y * m[1][2] + z * m[2][2]));
}

// Every border ray of the framing camera hits the backdrop, and the corners
// of the bounds project inside the image.
void framing(prism::Renderer const& renderer, prism::UpAxis axis, prism::Bounds const& subject, std::string const& name,
             double azimuth = 0.0)
{
    for (double aspect : {0.5, 0.75, 1.0, 1.5, 1.78, 2.4}) {
        prism::Scene scene = renderer.createScene();
        prism::BackdropOptions options;
        options.upAxis = axis;
        options.bounds = subject;
        options.aspectRatio = aspect;
        options.azimuth = azimuth;
        options.dome = false;  // escaping rays then see nothing
        const prism::Backdrop backdrop = prism::AddBackdrop(scene, options);
        scene.commit();
        SceneManager& manager = prism::detail::SceneAccess::committed(scene);
        prism::CameraDesc const& camera = backdrop.camera;
        const prism::Matrix4d m = camera.cameraToWorld.front().value;
        const double halfW = 0.5 * camera.horizontalAperture / camera.focalLength;
        const double halfH = 0.5 * camera.verticalAperture / camera.focalLength;
        check(near(camera.horizontalAperture / camera.verticalAperture, aspect, 1e-4),
              name + ": the camera has the image's aspect ratio");
        const Float3 eye = point(m, 0, 0, 0);
        int missed = 0;
        const int steps = 32;
        for (int i = 0; i <= steps; ++i) {
            const double t = -1.0 + 2.0 * i / steps;
            for (auto [u, v] : {std::array<double, 2>{t, -1}, {t, 1}, {-1, t}, {1, t}}) {
                const Float3 direction = vector(m, u * halfW, v * halfH, -1).normalize();
                if (cast(manager, eye, direction).geomid == int(RTC_INVALID_GEOMETRY_ID)) ++missed;
            }
        }
        check(missed == 0, name + ": aspect " + std::to_string(aspect) + ": " + std::to_string(missed) +
                               " border rays miss the backdrop");
        // The corners in camera space: inside the frustum, in front.
        prism::Matrix4d inverse = m;  // rigid: the transpose of the rotation
        int outside = 0;
        for (int c = 0; c < 8; ++c) {
            const double p[3] = {c & 1 ? subject.max[0] : subject.min[0], c & 2 ? subject.max[1] : subject.min[1],
                                 c & 4 ? subject.max[2] : subject.min[2]};
            double d[3] = {p[0] - m[3][0], p[1] - m[3][1], p[2] - m[3][2]};
            double local[3];
            for (int k = 0; k < 3; ++k) local[k] = d[0] * inverse[k][0] + d[1] * inverse[k][1] + d[2] * inverse[k][2];
            if (!(local[2] < 0) || std::abs(local[0] / -local[2]) > halfW || std::abs(local[1] / -local[2]) > halfH)
                ++outside;
        }
        check(outside == 0, name + ": aspect " + std::to_string(aspect) + ": " + std::to_string(outside) +
                                " corners of the bounds outside the image");
    }
}

// The world position of `p` turned by +90 degrees about the up axis (the
// direction AddBackdrop's azimuth turns): Y up maps +Z to +X, Z up maps -Y
// to +X.
std::array<double, 3> quarterTurn(prism::UpAxis axis, std::array<double, 3> p)
{
    if (axis == prism::UpAxis::Y) return {p[2], p[1], -p[0]};
    return {-p[1], p[0], p[2]};
}

// Turning the backdrop by 90 degrees about the up axis equals building it at
// 0 for the bounds turned back, then turning the result: the points, the key
// light and the camera; the wall moves to the other side at 180 degrees; the
// floor touches the bounds' bottom at any angle.
void rotation(prism::UpAxis axis)
{
    const std::string name = axis == prism::UpAxis::Y ? "y up" : "z up";
    const int up = axis == prism::UpAxis::Y ? 1 : 2;
    // Wide along X, not centred on the origin.
    const prism::Bounds bounds{{-1, 0, 0}, {3, 1, 1}};
    // The bounds turned back by 90 degrees (the inverse quarter turn, three
    // quarter turns), as an axis-aligned box.
    prism::Bounds back;
    for (int c = 0; c < 8; ++c) {
        std::array<double, 3> p{c & 1 ? bounds.max[0] : bounds.min[0], c & 2 ? bounds.max[1] : bounds.min[1],
                                c & 4 ? bounds.max[2] : bounds.min[2]};
        for (int k = 0; k < 3; ++k) p = quarterTurn(axis, p);
        for (int k = 0; k < 3; ++k) {
            back.min[size_t(k)] = std::min(back.min[size_t(k)], p[size_t(k)]);
            back.max[size_t(k)] = std::max(back.max[size_t(k)], p[size_t(k)]);
        }
    }
    const auto turned = prism::backdrop::Make(bounds, prism::BackdropStyle::Light, axis, 90.0);
    const auto straight = prism::backdrop::Make(back, prism::BackdropStyle::Light, axis, 0.0);
    check(turned.points.size() == straight.points.size() && std::abs(turned.size - straight.size) < 1e-9,
          name + ": the turned backdrop has the same size");
    const double tolerance = 1e-5 * turned.size;
    double worst = 0;
    for (size_t i = 0; i + 2 < std::min(turned.points.size(), straight.points.size()); i += 3) {
        const auto p = quarterTurn(axis, {straight.points[i], straight.points[i + 1], straight.points[i + 2]});
        const auto n = quarterTurn(axis, {straight.normals[i], straight.normals[i + 1], straight.normals[i + 2]});
        for (size_t k = 0; k < 3; ++k) {
            worst = std::max(worst, std::abs(p[k] - turned.points[i + k]));
            worst = std::max(worst, std::abs(n[k] - turned.normals[i + k]) * turned.size);
        }
    }
    check(worst < tolerance, name + ": the points turn with the azimuth (off by " + std::to_string(worst) + ")");
    // Matrices: each row (axes, then position) turns.
    auto sameTurned = [&](prism::Matrix4d const& a, prism::Matrix4d const& b) {
        for (int r = 0; r < 4; ++r) {
            const auto q = quarterTurn(axis, {b[r][0], b[r][1], b[r][2]});
            for (int k = 0; k < 3; ++k)
                if (std::abs(q[size_t(k)] - a[r][k]) > tolerance) return false;
        }
        return true;
    };
    check(sameTurned(turned.key.transform, straight.key.transform), name + ": the key light turns with the azimuth");
    const auto turnedCamera = prism::backdrop::Camera(bounds, axis, 1.5, 90.0);
    const auto straightCamera = prism::backdrop::Camera(back, axis, 1.5, 0.0);
    check(sameTurned(turnedCamera.cameraToWorld.front().value, straightCamera.cameraToWorld.front().value),
          name + ": the camera turns with the azimuth");
    check(prism::BackdropCamera(bounds, axis, 1.5, 90.0).cameraToWorld.front().value[3][0] ==
              turnedCamera.cameraToWorld.front().value[3][0],
          name + ": BackdropCamera takes the azimuth");

    // The wall: behind the bounds at 0 (-Z for Y up, +Y for Z up), in front of
    // them at 180.
    const int depth = axis == prism::UpAxis::Y ? 2 : 1;
    const double sign = axis == prism::UpAxis::Y ? -1.0 : 1.0;  // the wall's side at 0
    auto wallSide = [&](prism::backdrop::Geometry const& g) {
        // The top row of points is the wall's top edge.
        const size_t last = g.points.size() - 3;
        return g.points[last + size_t(depth)];
    };
    const auto at0 = prism::backdrop::Make(bounds, prism::BackdropStyle::Dark, axis, 0.0);
    const auto at180 = prism::backdrop::Make(bounds, prism::BackdropStyle::Dark, axis, 180.0);
    const double centre = 0.5 * (bounds.min[size_t(depth)] + bounds.max[size_t(depth)]);
    check(sign * (wallSide(at0) - centre) > 0.5 && sign * (wallSide(at180) - centre) < -0.5,
          name + ": the wall is on the other side at 180 degrees");
    // The floor 1e-4 S below the bounds' bottom at any angle.
    for (double azimuth : {0.0, 33.0, 45.0, 270.0}) {
        const auto g = prism::backdrop::Make(bounds, prism::BackdropStyle::Light, axis, azimuth);
        double lowest = 1e300;
        for (size_t i = size_t(up); i < g.points.size(); i += 3) lowest = std::min(lowest, double(g.points[i]));
        check(std::abs(lowest - (bounds.min[size_t(up)] - prism::backdrop::kFloorOffset * g.size)) < 1e-6,
              name + ": the floor touches the bounds at azimuth " + std::to_string(azimuth));
    }
    check(throws(prism::ErrorCode::InvalidArgument,
                 [&] { prism::backdrop::Make(bounds, prism::BackdropStyle::Light, axis, NAN); }),
          name + ": a non-finite azimuth is refused");
}

// A facing point (the render camera) on any side of the subject: the
// backdrop takes the quarter turn whose open side faces it, so that the ray
// from it to the subject's centre reaches the subject instead of the wall;
// the azimuth turns on top. Without a facing point a camera behind the
// subject looks at the back of the wall.
void facing(prism::Renderer const& renderer, prism::UpAxis axis)
{
    const std::string name = axis == prism::UpAxis::Y ? "y up" : "z up";
    // front at turn 0 and right (front at 90).
    const std::array<double, 3> front = axis == prism::UpAxis::Y ? std::array<double, 3>{0, 0, 1}
                                                                 : std::array<double, 3>{0, -1, 0};
    const std::array<double, 3> right{1, 0, 0};
    const std::array<double, 3> centre{1, 1, 1};  // of build()'s bounds
    auto at = [&](std::array<double, 3> const& direction, double distance) {
        return std::array<double, 3>{centre[0] + direction[0] * distance, centre[1] + direction[1] * distance,
                                     centre[2] + direction[2] * distance};
    };
    auto neg = [](std::array<double, 3> v) { return std::array<double, 3>{-v[0], -v[1], -v[2]}; };
    const std::array<double, 3> sides[4] = {front, right, neg(front), neg(right)};
    prism::Scene scene = renderer.createScene();
    build(scene);
    const prism::Bounds subject = prism::SceneBounds(scene);
    // Does the ray from `eye` to the centre stop on the subject (inside its bounds)?
    auto reachesSubject = [&](std::array<double, 3> const& eye) {
        SceneManager& manager = prism::detail::SceneAccess::committed(scene);
        const Float3 origin = Float3(float(eye[0]), float(eye[1]), float(eye[2]));
        const Float3 direction =
            Float3(float(centre[0] - eye[0]), float(centre[1] - eye[1]), float(centre[2] - eye[2])).normalize();
        const RayHit hit = cast(manager, origin, direction);
        if (hit.geomid == int(RTC_INVALID_GEOMETRY_ID)) return false;
        for (int k = 0; k < 3; ++k)
            if (hit.p[k] < subject.min[size_t(k)] - 1e-3 || hit.p[k] > subject.max[size_t(k)] + 1e-3) return false;
        return true;
    };
    for (int side = 0; side < 4; ++side) {
        // A little off the axis, as cameras are, and above the subject.
        std::array<double, 3> eye = at(sides[side], 20.0);
        const std::array<double, 3> across = sides[(side + 1) % 4];
        for (int k = 0; k < 3; ++k) eye[size_t(k)] += 3.0 * across[size_t(k)];
        eye[axis == prism::UpAxis::Y ? 1 : 2] += 4.0;
        check(prism::backdrop::FacingTurn(subject, axis, eye) == 90.0 * side,
              name + ": a viewpoint on side " + std::to_string(side) + " gives that quarter turn");
        for (double azimuth : {0.0, 30.0}) {
            prism::BackdropOptions options;
            options.upAxis = axis;
            options.facing = eye;
            options.azimuth = azimuth;
            const prism::Backdrop backdrop = prism::AddBackdrop(scene, options);
            check(backdrop.azimuth == 90.0 * side + azimuth,
                  name + ": the turn is the facing quarter turn plus the azimuth (side " + std::to_string(side) +
                      ", got " + std::to_string(backdrop.azimuth) + ")");
            scene.commit();
            check(reachesSubject(eye), name + ": from side " + std::to_string(side) + " at azimuth " +
                                           std::to_string(azimuth) + " the wall does not hide the subject");
            prism::RemoveBackdrop(scene, backdrop);
        }
    }
    // Without a facing point a camera behind the subject sees the back of the wall.
    {
        prism::BackdropOptions options;
        options.upAxis = axis;
        const prism::Backdrop backdrop = prism::AddBackdrop(scene, options);
        scene.commit();
        check(!reachesSubject(at(neg(front), 20.0)), name + ": without facing, the wall hides the subject from behind");
        prism::RemoveBackdrop(scene, backdrop);
    }
    check(prism::backdrop::FacingTurn(subject, axis, at({0, 0, 0}, 0.0)) == 0.0 &&
              prism::backdrop::FacingTurn(subject, axis, at(axis == prism::UpAxis::Y ? std::array<double, 3>{0, 1, 0}
                                                                                    : std::array<double, 3>{0, 0, 1},
                                                            30.0)) == 0.0,
          name + ": a viewpoint at the centre or straight above keeps turn 0");
    prism::BackdropOptions bad;
    bad.upAxis = axis;
    bad.facing = std::array<double, 3>{NAN, 0, 0};
    check(throws(prism::ErrorCode::InvalidArgument, [&] { prism::AddBackdrop(scene, bad); }),
          name + ": a non-finite facing point is refused");
}

// The wall shape: the cyclorama's floor, then a flat wall in a sharp corner
// standing where the cyclorama's curve starts; nothing behind it; every
// triangle and normal faces the subject; the corner repeats a point with two
// normals; the default is the cyclorama.
void wallShape(prism::Renderer const& renderer, prism::UpAxis axis)
{
    const std::string name = axis == prism::UpAxis::Y ? "y up" : "z up";
    const prism::Bounds subject = axis == prism::UpAxis::Y ? prism::Bounds{{-1, 0, -1}, {1, 2, 1}}
                                                           : prism::Bounds{{-1, -1, 0}, {1, 1, 2}};
    const size_t up = axis == prism::UpAxis::Y ? 1 : 2;
    const size_t depth = axis == prism::UpAxis::Y ? 2 : 1;
    const double sign = axis == prism::UpAxis::Y ? -1.0 : 1.0;  // the wall's side
    const auto cyclorama = prism::backdrop::Make(subject, prism::BackdropStyle::Light, axis, 0.0);
    const auto same = prism::backdrop::Make(subject, prism::BackdropStyle::Light, axis, 0.0,
                                            prism::BackdropShape::Cyclorama);
    check(cyclorama.points == same.points && cyclorama.normals == same.normals && cyclorama.indices == same.indices,
          name + ": the cyclorama is the default shape");
    const auto wall = prism::backdrop::Make(subject, prism::BackdropStyle::Light, axis, 0.0,
                                            prism::BackdropShape::Wall);
    const double s = wall.size;
    check(near(s, 2.0) && near(cyclorama.size, s), name + ": the wall is sized from the same bounds");

    // The wall's plane: where the cyclorama's curve starts, kBackMargin - kFillet S behind the bounds.
    const double gap = (prism::backdrop::kBackMargin - prism::backdrop::kFillet) * s;
    const double planeAt = sign < 0 ? subject.min[depth] - gap : subject.max[depth] + gap;
    const double floorAt = subject.min[up] - prism::backdrop::kFloorOffset * s;
    const double topAt = subject.max[up] + prism::backdrop::kWallHeight * s;
    double behind = 1e300, topSeen = -1e300, floorSeen = 1e300;
    size_t onPlane = 0;
    for (size_t i = 0; i < wall.points.size(); i += 3) {
        const double d = sign * (wall.points[i + depth] - planeAt);  // beyond the plane (the wall's side) > 0
        behind = std::min(behind, -d);
        if (std::abs(d) < 1e-5) ++onPlane;
        topSeen = std::max(topSeen, double(wall.points[i + up]));
        floorSeen = std::min(floorSeen, double(wall.points[i + up]));
    }
    check(behind > -1e-5, name + ": nothing stands behind the wall plane");
    check(onPlane == 6, name + ": the corner and the top edge lie on the wall plane");
    check(near(topSeen, topAt, 1e-4) && near(floorSeen, floorAt, 1e-5), name + ": the wall's height and the floor");
    // The floor still reaches the same front and sides as the cyclorama.
    double frontWall = -1e300, frontCyclorama = -1e300;
    for (size_t i = depth; i < wall.points.size(); i += 3) frontWall = std::max(frontWall, -sign * wall.points[i]);
    for (size_t i = depth; i < cyclorama.points.size(); i += 3)
        frontCyclorama = std::max(frontCyclorama, -sign * cyclorama.points[i]);
    check(near(frontWall, frontCyclorama, 1e-5), name + ": the floor reaches the same front");
    // The cyclorama's wall stands farther back than the wall: the wall is closer.
    double backCyclorama = 1e300;
    for (size_t i = depth; i < cyclorama.points.size(); i += 3)
        backCyclorama = std::min(backCyclorama, -sign * cyclorama.points[i]);
    check(-sign * planeAt > backCyclorama + 1e-5, name + ": the wall stands in front of the cyclorama's");

    // Normals face the subject: the floor up, the wall towards the front.
    size_t floorNormals = 0, wallNormals = 0, corners = 0;
    for (size_t v = 0; v < wall.points.size() / 3; ++v) {
        const double nu = wall.normals[3 * v + up], nd = wall.normals[3 * v + depth];
        if (near(nu, 1.0, 1e-6) && near(nd, 0.0, 1e-6)) ++floorNormals;
        else if (near(nu, 0.0, 1e-6) && near(-sign * nd, 1.0, 1e-6)) ++wallNormals;
        // A point on the floor line of the wall plane carries both normals: a sharp corner.
        if (near(sign * (wall.points[3 * v + depth] - planeAt), 0.0, 1e-5) &&
            near(wall.points[3 * v + up], floorAt, 1e-5))
            ++corners;
    }
    check(floorNormals == 4 && wallNormals == 4 && corners == 4,
          name + ": the corner is sharp (floor and wall normals meet at a repeated point)");
    // Every triangle winds towards the subject.
    check(wall.indices.size() == 12, name + ": a floor and a wall quad");
    for (size_t t = 0; t + 2 < wall.indices.size(); t += 3) {
        double p[3][3];
        for (size_t k = 0; k < 3; ++k)
            for (size_t c = 0; c < 3; ++c) p[k][c] = wall.points[3 * size_t(wall.indices[t + k]) + c];
        const double e1[3] = {p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2]};
        const double e2[3] = {p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2]};
        const double n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                             e1[0] * e2[1] - e1[1] * e2[0]};
        const size_t first = 3 * size_t(wall.indices[t]);
        const double along = n[0] * wall.normals[first] + n[1] * wall.normals[first + 1] + n[2] * wall.normals[first + 2];
        check(along > 0, name + ": triangle " + std::to_string(t / 3) + " faces the subject");
    }

    // Through the scene API.
    prism::Scene scene = renderer.createScene();
    build(scene);
    prism::BackdropOptions options;
    options.shape = prism::BackdropShape::Wall;
    options.upAxis = axis;
    options.bounds = subject;
    const prism::Backdrop added = prism::AddBackdrop(scene, options);
    check(added.shape == prism::BackdropShape::Wall, name + ": the backdrop keeps its shape");
    check(prism::BackdropCamera(subject, axis, 1.5).cameraToWorld.front().value[3][0] ==
              added.camera.cameraToWorld.front().value[3][0],
          name + ": the shape does not move the camera");
    prism::BackdropShape shape;
    check(prism::ParseBackdropShape("Wall", &shape) && shape == prism::BackdropShape::Wall &&
              prism::ParseBackdropShape("CYCLORAMA", &shape) && shape == prism::BackdropShape::Cyclorama &&
              !prism::ParseBackdropShape("curved", &shape) && std::string(prism::BackdropShapeName(shape)) == "cyclorama",
          name + ": shapes parse without case");
}

struct Pixels {
    std::vector<Color3> color, diffuse, specular, emission;
    std::vector<bool> subject;
};

// A cube of `material` on the backdrop, rendered on the CPU at pixel centres.
Pixels renderBounce(prism::Renderer const& renderer, prism::MaterialDesc const& material, prism::BackdropStyle style,
                    prism::BackdropLightBounce bounce, prism::CausticPassMode causticPass = prism::CausticPassMode::Off)
{
    constexpr int kSubjectId = 7;
    prism::Scene scene = renderer.createScene();
    prism::InstanceDesc instance;
    instance.prototype = scene.addMesh(cube(false));
    instance.materials = {scene.addMaterial(material)};
    instance.primId = kSubjectId;
    scene.addInstance(instance);
    prism::BackdropOptions backdrop;
    backdrop.style = style;
    backdrop.lightBounce = bounce;
    const prism::Backdrop added = prism::AddBackdrop(scene, backdrop);
    check(added.lightBounce == bounce, "the backdrop keeps its light bounce");
    scene.commit();
    prism::SessionOptions options;
    options.device = prism::DevicePreference::Cpu;
    options.width = 72;
    options.height = 48;
    options.cameraDesc = added.camera;
    options.aovs = {prism::Aov::Color, prism::Aov::Diffuse, prism::Aov::Specular, prism::Aov::Emission,
                    prism::Aov::PrimId};
    options.settings.samples = 64;
    options.settings.adaptiveThreshold = 0.0f;
    options.settings.pixelSampling = prism::PixelSampling::Center;
    options.settings.nee.causticPass = causticPass;
    prism::Session session = renderer.createSession(scene, options);
    const prism::RenderResult result = session.render();
    const auto read = [&](prism::Aov aov) {
        prism::Image const& image = result.aov(aov);
        std::vector<Color3> values(image.pixelCount());
        for (size_t i = 0; i < values.size(); ++i) {
            const float* p = image.floats() + i * image.channels();
            values[i] = Color3(p[0], p[1], p[2]);
        }
        return values;
    };
    Pixels pixels{read(prism::Aov::Color), read(prism::Aov::Diffuse), read(prism::Aov::Specular),
                  read(prism::Aov::Emission), {}};
    prism::Image const& ids = result.aov(prism::Aov::PrimId);
    for (size_t i = 0; i < ids.pixelCount(); ++i) pixels.subject.push_back(ids.ints()[i] == kSubjectId);
    return pixels;
}

// The range of red and blue over green on the backdrop.
struct Hues {
    float min[2]{1e30f, 1e30f}, max[2]{};
    explicit Hues(Pixels const& pixels)
    {
        for (size_t i = 0; i < pixels.color.size(); ++i) {
            if (pixels.subject[i]) continue;
            Color3 const& c = pixels.color[i];
            const float ratios[2] = {c.x() / c.y(), c.z() / c.y()};
            for (int k = 0; k < 2; ++k) {
                min[k] = std::min(min[k], ratios[k]);
                max[k] = std::max(max[k], ratios[k]);
            }
        }
    }
    bool within(Hues const& other, float tolerance) const
    {
        for (int k = 0; k < 2; ++k)
            if (min[k] < other.min[k] * (1 - tolerance) || max[k] > other.max[k] * (1 + tolerance)) return false;
        return true;
    }
};

// Neutral light bounce: the backdrop is as bright as with the subject's
// colour and has the hues it has around a grey subject; the subject is
// unchanged, and light it emits keeps its colour.
void lightBounce(prism::Renderer const& renderer, prism::BackdropStyle style)
{
    using enum prism::BackdropLightBounce;
    const std::string name = prism::BackdropStyleName(style);
    prism::MaterialDesc red, grey, lamp;
    red.color = Color3(0.9f, 0.05f, 0.02f);
    grey.color = Color3(0.4f);
    lamp.kind = prism::MaterialDesc::Kind::Emissive;
    lamp.color = Color3(1.0f, 0.1f, 0.05f);
    const Pixels color = renderBounce(renderer, red, style, Color);
    const Pixels neutral = renderBounce(renderer, red, style, Neutral);
    const auto luminance = [](Color3 const& c) { return 0.2126f * c.x() + 0.7152f * c.y() + 0.0722f * c.z(); };
    size_t subject = 0;
    bool sameSubject = true, sameLuminance = true, sums = true;
    for (size_t i = 0; i < color.color.size(); ++i) {
        Color3 const &a = color.color[i], &b = neutral.color[i];
        if (color.subject[i]) {
            ++subject;
            sameSubject = sameSubject && a.x() == b.x() && a.y() == b.y() && a.z() == b.z();
        } else {
            sameLuminance = sameLuminance && near(luminance(b), luminance(a), 1e-4 * luminance(a));
        }
        const Color3 sum = neutral.diffuse[i] + neutral.specular[i] + neutral.emission[i];
        for (int k = 0; k < 3; ++k) sums = sums && near(sum[k], b[k], 1e-4 * (1.0 + b[k]));
    }
    check(subject > 100 && subject < color.color.size() / 2, name + ": the cube covers part of the image");
    check(sameSubject, name + ": a neutral bounce leaves the subject unchanged");
    check(sameLuminance, name + ": a neutral bounce is as bright as a coloured one");
    check(sums, name + ": the diffuse, specular and emission shares add up to the neutral colour");
    const Hues reference(renderBounce(renderer, grey, style, Color));
    check(!Hues(color).within(reference, 0.05f), name + ": the red cube colours the backdrop");
    check(Hues(neutral).within(reference, 0.01f), name + ": the backdrop takes no colour with a neutral bounce");
    check(!Hues(renderBounce(renderer, lamp, style, Neutral)).within(reference, 0.05f),
          name + ": light the subject emits keeps its colour");
}

// Light through the subject: red glass, whose caustics come from the camera's
// paths, MNEE and the caustic pass, and a red cube that is half cut out.
void lightBounceThrough(prism::Renderer const& renderer)
{
    using enum prism::BackdropLightBounce;
    const auto material = [](std::string const& name, std::string const& inputs) {
        prism::MaterialDesc desc;
        desc.kind = prism::MaterialDesc::Kind::MaterialXString;
        desc.name = name;
        desc.document = R"(<?xml version="1.0"?>
<materialx version="1.39" colorspace="lin_rec709">
  <open_pbr_surface name="surface" type="surfaceshader">
)" + inputs + R"(
  </open_pbr_surface>
  <surfacematerial name=")" + name + R"(" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="surface" />
  </surfacematerial>
</materialx>)";
        return desc;
    };
    const auto glass = material("Glass", R"(    <input name="transmission_weight" type="float" value="1" />
    <input name="transmission_color" type="color3" value="0.9, 0.1, 0.05" />
    <input name="specular_roughness" type="float" value="0" />)");
    const auto cutout = material("Cutout", R"(    <input name="base_color" type="color3" value="0.9, 0.05, 0.02" />
    <input name="geometry_opacity" type="float" value="0.5" />)");
    prism::MaterialDesc grey;
    grey.color = Color3(0.4f);
    const Hues reference(renderBounce(renderer, grey, prism::BackdropStyle::Light, Color));
    const auto luminance = [](Color3 const& c) { return 0.2126f * c.x() + 0.7152f * c.y() + 0.0722f * c.z(); };
    const auto compare = [&](std::string const& name, prism::MaterialDesc const& subject, bool unchanged,
                             prism::CausticPassMode causticPass) {
        const Pixels color = renderBounce(renderer, subject, prism::BackdropStyle::Light, Color, causticPass);
        const Pixels neutral = renderBounce(renderer, subject, prism::BackdropStyle::Light, Neutral, causticPass);
        bool sameSubject = true, sameLuminance = true;
        for (size_t i = 0; i < color.color.size(); ++i) {
            Color3 const &a = color.color[i], &b = neutral.color[i];
            sameLuminance = sameLuminance && near(luminance(b), luminance(a), 1e-4 * luminance(a));
            if (color.subject[i]) sameSubject = sameSubject && a.x() == b.x() && a.y() == b.y() && a.z() == b.z();
        }
        check(sameLuminance, name + ": as bright with a neutral bounce, in every pixel");
        check(sameSubject == unchanged, name + ": the subject's pixels");
        check(!Hues(color).within(reference, 0.05f), name + ": its light colours the backdrop");
        check(Hues(neutral).within(reference, 0.01f), name + ": the backdrop takes no colour with a neutral bounce");
    };
    compare("red glass", glass, true, prism::CausticPassMode::Off);
    compare("red glass, caustic pass", glass, true, prism::CausticPassMode::On);
    // Half of each of its pixels is the backdrop behind it.
    compare("half cut-out", cutout, false, prism::CausticPassMode::Off);
}

void lightBounceNames()
{
    prism::BackdropLightBounce bounce;
    check(prism::BackdropOptions{}.lightBounce == prism::BackdropLightBounce::Color, "the light bounce is coloured by default");
    check(prism::ParseBackdropLightBounce("Neutral", &bounce) && bounce == prism::BackdropLightBounce::Neutral &&
              prism::ParseBackdropLightBounce("COLOR", &bounce) && bounce == prism::BackdropLightBounce::Color &&
              !prism::ParseBackdropLightBounce("grey", &bounce) &&
              std::string(prism::BackdropLightBounceName(bounce)) == "color",
          "light bounces parse without case");
}

} // namespace

int main()
{
    try {
        prism::Renderer renderer(options());
        bounds(renderer);
        curveBounds(renderer);
        lighting(renderer, prism::UpAxis::Y);
        lighting(renderer, prism::UpAxis::Z);
        misuse(renderer);
        framing(renderer, prism::UpAxis::Y, prism::Bounds{{-1, 0, -1}, {1, 2, 1}}, "y-up box");
        framing(renderer, prism::UpAxis::Z, prism::Bounds{{-1, -1, 0}, {1, 1, 2}}, "z-up box");
        framing(renderer, prism::UpAxis::Y, prism::Bounds{{-5, 0, -0.5}, {5, 1, 0.5}}, "wide");
        framing(renderer, prism::UpAxis::Y, prism::Bounds{{-0.2, 0, -0.2}, {0.2, 6, 0.2}}, "tall");
        framing(renderer, prism::UpAxis::Z, prism::Bounds{{10, 20, -3}, {10.5, 30, -2}}, "deep, off the origin");
        for (double azimuth : {30.0, 45.0, 90.0, -135.0, 200.0}) {
            const std::string turned = ", azimuth " + std::to_string(azimuth);
            framing(renderer, prism::UpAxis::Y, prism::Bounds{{-5, 0, -0.5}, {5, 1, 0.5}}, "wide" + turned, azimuth);
            framing(renderer, prism::UpAxis::Z, prism::Bounds{{10, 20, -3}, {10.5, 30, -2}}, "deep" + turned, azimuth);
        }
        rotation(prism::UpAxis::Y);
        rotation(prism::UpAxis::Z);
        facing(renderer, prism::UpAxis::Y);
        facing(renderer, prism::UpAxis::Z);
        wallShape(renderer, prism::UpAxis::Y);
        wallShape(renderer, prism::UpAxis::Z);
        lightBounceNames();
        lightBounce(renderer, prism::BackdropStyle::Light);
        lightBounce(renderer, prism::BackdropStyle::Dark);
        lightBounceThrough(renderer);
    } catch (std::exception const& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "backdrop: all checks passed\n";
    return 0;
}
