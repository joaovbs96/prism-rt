#pragma once

// The clipping range every front end applies to a camera before it traces:
// the Session (command line, SDK, Python) and the Hydra pass camera.

#include <algorithm>
#include <cmath>

namespace prism::camera {

// The far plane that stands for "no far plane": the largest the rays support.
inline constexpr float kUnboundedFarClip = 1.0e30f;

// The near plane of a perspective projection matrix, in front of the camera: at 0 the matrix
// has no inverse, and behind the camera the rays turn round. Their directions do not depend on it.
inline double ProjectionNear(double nearClip, double farClip)
{
    return nearClip > 0.0 ? nearClip : std::min(0.001, 0.5 * farClip);
}

// A far plane that is infinite, NaN or not beyond the near plane gives a
// projection with NaN or inverted depth entries. A host that derives its
// camera from a view and projection matrix (usdview's free camera) hands
// over a far of -inf when the matrix came from a huge far clip such as
// 1e30, whose depth terms do not determine the far plane. The far plane is
// then infinite for our purposes: it becomes kUnboundedFarClip. Returns true
// when the range or the matrix was repaired.
//
// `projection` (optional, indexed [row][column], as GfMatrix4d and
// prism::Matrix4d): a matrix whose depth entries depend on the clipping
// range; they are rewritten for the repaired range, and for a perspective
// near plane that is not in front of the camera. Only the depth terms
// change, so the image plane stays as given.
template <class Matrix>
bool RepairClippingRange(float& nearClip, float& farClip, bool orthographic, Matrix* projection = nullptr)
{
    const bool farValid = std::isfinite(farClip) && farClip > nearClip;
    if (farValid && !(projection && !orthographic && !(nearClip > 0.0f))) return false;
    if (!farValid) farClip = kUnboundedFarClip;
    if (projection) {
        const double f = farClip, n = orthographic ? nearClip : ProjectionNear(nearClip, f);
        Matrix& m = *projection;
        if (orthographic) {
            m[2][2] = -2.0 / (f - n);
            m[3][2] = -(f + n) / (f - n);
        } else {
            m[2][2] = -(f + n) / (f - n);
            m[3][2] = -2.0 * f * n / (f - n);
        }
    }
    return true;
}

} // namespace prism::camera
