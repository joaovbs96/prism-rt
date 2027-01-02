#pragma once

// Whether a render blurs (docs/motion_blur.md): the session's and the Hydra
// delegate's one rule for CameraMotion::active, the core's one warning per
// scene for a device that renders one instant, and the front ends' warning
// about deforming curves.

#include "camera/camera_rays.h"
#include "renderer/logger.h"
#include "scene/scene_manager.h"

#include <prism/settings.h>

#include <cstdint>
#include <string>

namespace prism::motion {

// Sets rays.motion.active: the shutter is open, motion blur is not disabled,
// and the scene or the camera moves. On a device without motion blur the
// render stays at the frame time's instant and the renderer warns once for
// `sceneKey` (the scene).
inline void ResolveRender(CameraRayParameters& rays, SceneManager const& scene, DeviceInfo const& device,
                          bool enabled, double timeCodesPerSecond, void const* sceneKey)
{
    rays.motion.timeCodesPerSecond = timeCodesPerSecond > 0.0 ? timeCodesPerSecond : 24.0;
    const bool moves = scene.hasMotion() || rays.motion.cameraToWorld.size() > 1;
    const bool wanted = enabled && Open(rays.motion.shutter) && moves;
    rays.motion.active = wanted && device.motionBlur;
    if (wanted && !device.motionBlur)
        logging::Current().warnOnce("motion", "device:" + std::to_string(reinterpret_cast<uintptr_t>(sceneKey)),
                                    "the " + device.name + " device does not render motion blur: the scene renders "
                                    "at the frame time (the CPU device blurs)");
}

// Curves blur by their transforms, not by their deformation: warns once per
// renderer, naming the first such curves (`path`; empty: they have no name),
// and returns the message.
inline std::string WarnDeformingCurves(std::string const& path = {})
{
    std::string message = "the deformation of curves is not motion-blurred: curves with animated points render at the "
                          "frame time";
    if (!path.empty()) message += " (first: " + path + ")";
    logging::Current().warnOnce("motion", "deformingCurves", message);
    return message;
}

} // namespace prism::motion
