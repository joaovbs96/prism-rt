#pragma once

// The studio backdrop's geometry, lights and framing camera from the
// subject's world bounds (include/prism/backdrop.h). Pure functions: the
// public scene helper (backdrop.cpp) and the Hydra delegate's backdrop scene
// index (src/hydra/backdrop_scene_index.cpp) build the same backdrop from
// the same bounds.

#include "core/internal_export.h"
#include <prism/backdrop.h>

#include <cstdint>
#include <vector>

namespace prism::backdrop {

// One look: colours are linear Rec.709.
struct Look {
    Color3 surface;       // the backdrop's diffuse colour
    Color3 dome;          // the ambient dome's radiance
    Color3 keyColor;
    double keyAzimuth;    // degrees from the front, about the up axis
    double keyElevation;  // degrees above the floor
    double keyIrradiance; // at the aim point, facing the light
};
PRISM_INTERNAL_API Look LookOf(BackdropStyle style);

// A normalized rect light (UsdLux: it emits along its -Z axis).
struct KeyLight {
    Matrix4d transform;   // local to world
    float width = 1, height = 1;
    float intensity = 1;
    Color3 color{1.0f};
};

struct Geometry {
    // A triangle list with per-vertex normals: 3 floats per point and normal.
    std::vector<float> points, normals;
    std::vector<int32_t> indices;
    Color3 surface{0.5f};
    Color3 dome{0.0f};
    KeyLight key;
    double size = 0;  // S: the largest side of the bounds in the backdrop's frame
};

// The backdrop's sizes, as fractions of S (the largest side of the bounds).
inline constexpr double kSideMargin = 8.0;    // floor and wall beyond each side
inline constexpr double kFrontMargin = 10.0;  // floor in front of the bounds
inline constexpr double kBackMargin = 0.75;   // from the back of the bounds to the wall
inline constexpr double kWallHeight = 6.0;    // wall above the top of the bounds
inline constexpr double kFillet = 0.5;        // radius of the curve between floor and wall
inline constexpr int kFilletSegments = 24;
// The floor sits this far below the bounds, so that a ground plane of the
// scene at their bottom does not coincide with it.
inline constexpr double kFloorOffset = 1e-4;

// True when the bounds are not empty, finite and not a single point.
PRISM_INTERNAL_API bool Usable(Bounds const& bounds);
// Throws Error(InvalidArgument) for bounds that are not Usable.
// `azimuth`: degrees the whole backdrop (wall side, key light, camera) turns
// about the up axis, counter-clockwise seen from above; 0 puts the wall at
// -Z (Y up) or +Y (Z up). Non-finite values throw Error(InvalidArgument).
// `shape` Wall: the wall stands at the floor point where the cyclorama's
// curve starts, with a sharp corner (no curve).
PRISM_INTERNAL_API Geometry Make(Bounds const& bounds, BackdropStyle style, UpAxis upAxis, double azimuth = 0.0,
                                 BackdropShape shape = BackdropShape::Cyclorama);
PRISM_INTERNAL_API CameraDesc Camera(Bounds const& bounds, UpAxis upAxis, double aspectRatio,
                                     double azimuth = 0.0);
// The quarter turn (0, 90, 180 or 270 degrees) whose open side faces the
// viewpoint: the one whose front is nearest the direction from the bounds'
// centre to the viewpoint, along the floor. Ties, and a viewpoint straight
// above or below the centre, keep the lower turn (0 first). Throws
// Error(InvalidArgument) for a viewpoint that is not finite.
PRISM_INTERNAL_API double FacingTurn(Bounds const& bounds, UpAxis upAxis, std::array<double, 3> const& viewpoint);
// Adds curves placed by `transform`: a box around each control point (at the
// sample nearest to time 0), as wide as the widest curve or, without widths,
// `defaultWidth`.
PRISM_INTERNAL_API void ExtendByCurves(Bounds& bounds, CurvesDesc const& desc, double defaultWidth,
                                       Matrix4d const& transform);

} // namespace prism::backdrop
