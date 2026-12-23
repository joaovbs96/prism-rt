#pragma once

// A studio backdrop for any scene (docs/sdk.md, "Backdrop"): a floor that
// curves up into a back wall (a cyclorama) under the world bounds of the
// scene's geometry, a key light, an ambient dome, and a camera that frames
// the subject. The CLI's --backdrop, the Hydra delegate's
// prism:geometry:backdrop and Python's prismrt.render_backdrop build the
// same backdrop from the same bounds.

#include "scene.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace prism {

// The looks: Light, a light grey backdrop with a bright ambient and a cool
// key light; Dark, a charcoal backdrop with a dim warm ambient and a warm key
// light from the other side. None: no backdrop.
enum class BackdropStyle { None, Light, Dark };
// The scene's up axis: the backdrop's floor is perpendicular to it.
enum class UpAxis { Y, Z };

// "none", "light", "dark"; Parse also takes them in any case and returns
// false for other names.
PRISM_API const char* BackdropStyleName(BackdropStyle style);
PRISM_API bool ParseBackdropStyle(std::string_view name, BackdropStyle* style);
// The backdrop's form: Cyclorama, a floor that curves up into the back wall;
// Wall, the same floor meeting a flat wall in a sharp 90 degree corner, the
// wall standing where the cyclorama's curve starts on the floor.
enum class BackdropShape { Cyclorama, Wall };

// "cyclorama", "wall"; Parse also takes them in any case and returns false
// for other names.
PRISM_API const char* BackdropShapeName(BackdropShape shape);
PRISM_API bool ParseBackdropShape(std::string_view name, BackdropShape* shape);
// Light the subject's surfaces bounce to the backdrop: Color, as bright and
// as coloured as it is (physically correct); Neutral, as bright, in the colour
// the backdrop has without the subject, so that its shadows and contact areas
// take no colour from the subject. Neutral changes the backdrop's own pixels
// alone; light emitted by the subject keeps its colour.
enum class BackdropLightBounce { Color, Neutral };

// "color", "neutral"; Parse also takes them in any case and returns false
// for other names.
PRISM_API const char* BackdropLightBounceName(BackdropLightBounce bounce);
PRISM_API bool ParseBackdropLightBounce(std::string_view name, BackdropLightBounce* bounce);
// "y", "z" (Parse: either case).
PRISM_API const char* UpAxisName(UpAxis axis);
PRISM_API bool ParseUpAxis(std::string_view name, UpAxis* axis);

// An axis-aligned box in world space; empty while min > max on an axis.
struct Bounds {
    std::array<double, 3> min{1e300, 1e300, 1e300};
    std::array<double, 3> max{-1e300, -1e300, -1e300};
    bool empty() const { return !(min[0] <= max[0] && min[1] <= max[1] && min[2] <= max[2]); }
};

// The world bounds of the scene's visible instances (meshes from their
// points, spheres from their centres and radii, curves from their control
// points and widest radius) as last edited, not yet committed: at the sample
// nearest to time 0 of points and transforms, the frame's instant.
// Subdivision and displacement are not applied (with them off, the default,
// the points are the rendered surface). Volumes and the instance of a
// backdrop (AddBackdrop) are left out. Empty for a scene without geometry.
PRISM_API Bounds SceneBounds(Scene const& scene);

struct BackdropOptions {
    BackdropStyle style = BackdropStyle::Light;
    BackdropShape shape = BackdropShape::Cyclorama;
    UpAxis upAxis = UpAxis::Y;
    // Degrees the whole backdrop turns about the up axis, counter-clockwise
    // seen from above: its wall, key light and framing camera together. 0
    // puts the wall at -Z (Y up) or +Y (Z up), the camera on the other side.
    // The subject's bounds are measured in the turned frame.
    double azimuth = 0.0;
    // A world point the open side faces, usually the render camera's
    // position: the backdrop first takes the quarter turn (0, 90, 180 or 270
    // degrees) whose open side faces it, so that its wall stays behind the
    // subject, then turns by azimuth on top. Unset: no quarter turn (the
    // framing camera, Backdrop::camera, faces the open side at any azimuth).
    std::optional<std::array<double, 3>> facing;
    // The subject's world bounds; unset: SceneBounds(scene). Set them to
    // leave out a ground plane or a sky sphere of the scene, or to keep the
    // backdrop of the first frame of an animation.
    std::optional<Bounds> bounds;
    // Width / height of the image the framing camera (Backdrop::camera) is
    // for.
    double aspectRatio = 1.5;
    // The backdrop's ambient dome; false keeps the scene's environments
    // instead (the CLI's --env and --env-color).
    bool dome = true;
    BackdropLightBounce lightBounce = BackdropLightBounce::Color;
};

struct Backdrop {
    BackdropStyle style = BackdropStyle::None;
    BackdropShape shape = BackdropShape::Cyclorama;
    UpAxis upAxis = UpAxis::Y;
    // The turn as used, degrees: the quarter turn towards
    // BackdropOptions::facing plus BackdropOptions::azimuth.
    double azimuth = 0.0;
    Bounds bounds;           // the subject's, as used
    MeshId mesh;
    InstanceId instance;
    MaterialId material;
    std::vector<LightId> lights;
    EnvironmentId environment;  // none with BackdropOptions::dome false
    // Frames the bounds from the front, slightly from the side and above,
    // for BackdropOptions::aspectRatio. Not added to the scene.
    CameraDesc camera;
    BackdropLightBounce lightBounce = BackdropLightBounce::Color;
};

// Adds the backdrop for the scene's geometry: its mesh (a matte Diffuse
// material), its key light and its dome. While it is on, commits light the
// scene with the backdrop's lights only: the scene's own lights, and its
// environments unless BackdropOptions::dome is false, stay in the scene but
// do not render (lights added later neither); emissive surfaces still emit.
// Call it once the scene is complete. Throws Error(InvalidArgument) when the
// style is None, the bounds are empty or not finite, the azimuth or the
// facing point is not finite, or the scene has a backdrop already.
PRISM_API Backdrop AddBackdrop(Scene& scene, BackdropOptions const& options = {});
// Removes the backdrop's mesh, instance, material, lights and dome; the
// scene's own lights and environments render again from the next commit.
PRISM_API void RemoveBackdrop(Scene& scene, Backdrop const& backdrop);

// The framing camera of AddBackdrop for these bounds, axis, aspect ratio and
// azimuth.
// The shape does not move the camera.
PRISM_API CameraDesc BackdropCamera(Bounds const& bounds, UpAxis upAxis, double aspectRatio,
                                    double azimuth = 0.0);

} // namespace prism
