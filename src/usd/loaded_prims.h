#pragma once

#include <pxr/usd/usd/primFlags.h>

namespace prism::usd_detail {

// The prims the loader visits. As in Hydra's stage scene index, they include those below an
// `over`, which draw only as PointInstancer prototypes (USDMesh::placementsOf).
inline PXR_NS::Usd_PrimFlagsPredicate LoadedPrims()
{
    return PXR_NS::UsdPrimIsActive && PXR_NS::UsdPrimIsLoaded && !PXR_NS::UsdPrimIsAbstract;
}

} // namespace prism::usd_detail
