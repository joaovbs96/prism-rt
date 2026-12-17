#pragma once

#include "pxr/imaging/hd/renderPass.h"

#include <memory>

namespace prism::hydra { class SceneBridge; }
PXR_NAMESPACE_OPEN_SCOPE
class HdRenderThread;
class PrismRprimIds;

class PrismRenderPass final : public HdRenderPass
{
public:
    PrismRenderPass(HdRenderIndex *index, HdRprimCollection const &collection,
                    prism::hydra::SceneBridge *bridge,
                    HdRenderThread *renderThread,
                    std::shared_ptr<PrismRprimIds> rprimIds = nullptr);
    ~PrismRenderPass() override;
    bool IsConverged() const override;

protected:
    void _Execute(HdRenderPassStateSharedPtr const &state,
                  TfTokenVector const &renderTags) override;

private:
    prism::hydra::SceneBridge *_bridge;
    HdRenderThread *_renderThread;
    std::shared_ptr<PrismRprimIds> _rprimIds;
    bool _framingInvalid = false;
    bool _warnedFramingMismatch = false;
};

PXR_NAMESPACE_CLOSE_SCOPE
