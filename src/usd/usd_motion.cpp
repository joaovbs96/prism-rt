// The USD loader's motion sample times (include/prism/usd.h,
// docs/motion_blur.md).

#include <prism/usd.h>

#include "motion/motion.h"
#include "usd/loaded_prims.h"

#include <pxr/base/gf/interval.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/pointBased.h>
#include <pxr/usd/usdLux/domeLight.h>
#include <pxr/usd/usdLux/domeLight_1.h>
#include <pxr/usd/usdLux/lightAPI.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdSkel/animation.h>

namespace prism::usd {

std::vector<double> MotionSampleTimes(pxr::UsdStageRefPtr const& stage, pxr::UsdTimeCode time, Shutter const& shutter)
{
    if (!stage || !motion::Open(shutter) || !time.IsNumeric()) return {};
    const double frame = time.GetValue();
    const pxr::GfInterval interval(frame + shutter.open, frame + shutter.close);
    std::vector<double> inner;
    bool moves = false, nonlinear = false;
    auto sampled = [&](pxr::UsdAttribute const& attribute) {
        if (!attribute || !attribute.ValueMightBeTimeVarying()) return;
        moves = true;
        std::vector<double> times;
        attribute.GetTimeSamplesInInterval(interval, &times);
        for (double t : times) inner.push_back(t - frame);
    };
    auto authored = [&](pxr::UsdAttribute const& attribute) {
        return attribute && attribute.HasAuthoredValue();
    };
    const auto predicate = pxr::UsdTraverseInstanceProxies(usd_detail::LoadedPrims());
    for (pxr::UsdPrim const& prim : pxr::UsdPrimRange(stage->GetPseudoRoot(), predicate)) {
        // Cameras have their own steps (LoadCamera); domes stay at one
        // instant (docs/motion_blur.md), other lights move by
        // their transforms.
        if (prim.IsA<pxr::UsdGeomCamera>() || prim.IsA<pxr::UsdLuxDomeLight>() || prim.IsA<pxr::UsdLuxDomeLight_1>())
            continue;
        if (pxr::UsdGeomXformable xformable{prim}) {
            bool resets = false;
            for (auto const& op : xformable.GetOrderedXformOps(&resets)) sampled(op.GetAttr());
        }
        if (pxr::UsdGeomPointBased points{prim}) {
            sampled(points.GetPointsAttr());
            if (authored(points.GetVelocitiesAttr())) moves = true;
            if (authored(points.GetAccelerationsAttr())) nonlinear = true;
        }
        if (pxr::UsdGeomPointInstancer instancer{prim}) {
            sampled(instancer.GetPositionsAttr());
            sampled(instancer.GetOrientationsAttr());
            sampled(instancer.GetOrientationsfAttr());
            sampled(instancer.GetScalesAttr());
            if (authored(instancer.GetVelocitiesAttr())) moves = true;
            if (authored(instancer.GetAccelerationsAttr()) || authored(instancer.GetAngularVelocitiesAttr()))
                moves = nonlinear = true;
        }
        if (pxr::UsdSkelAnimation animation{prim}) {
            sampled(animation.GetTranslationsAttr());
            sampled(animation.GetRotationsAttr());
            sampled(animation.GetScalesAttr());
        }
    }
    if (!moves) return {};
    // Accelerations and angular velocities move along curves: every step.
    const unsigned steps = motion::StepCount(shutter, inner, nonlinear ? motion::kMaxSteps : 2u);
    std::vector<double> times(steps);
    for (unsigned k = 0; k < steps; ++k) times[k] = motion::StepTime(shutter, k, steps);
    return times;
}

} // namespace prism::usd
