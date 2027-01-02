#pragma once

#include "core/internal_export.h"

#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>

#include <string>

namespace prism::usd {

// UsdStage::Open. On Windows it also opens the .mtlx files a stage references
// from a folder whose name the process's code page doesn't have: OpenUSD reads
// them with the C library's narrow functions.
PRISM_USD_INTERNAL_API pxr::UsdStageRefPtr OpenStage(std::string const& path);
PRISM_USD_INTERNAL_API pxr::UsdStageRefPtr OpenStage(pxr::SdfLayerHandle const& root,
                                                     pxr::SdfLayerHandle const& session);

// Call before the first use of OpenUSD's shader registry. The registry reads
// the MaterialX libraries when it is created; on Windows this creates it so
// that they, too, can be in such a folder.
void CreateShaderRegistry();

} // namespace prism::usd
