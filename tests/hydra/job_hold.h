#pragma once

#include <pxr/base/tf/diagnosticMgr.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <utility>

namespace prism::hydra::test {

// Holds the nth conversion of a scene with a nurbsCurves and a later tetMesh
// prim: each conversion warns once about either type, on its own thread.
class JobHold final : public pxr::TfDiagnosticMgr::Delegate
{
public:
    explicit JobHold(int conversion) : _conversion(conversion)
    {
        pxr::TfDiagnosticMgr::GetInstance().AddDelegate(this);
    }
    ~JobHold() override { pxr::TfDiagnosticMgr::GetInstance().RemoveDelegate(this); }
    void IssueError(pxr::TfError const &) override {}
    void IssueFatalError(pxr::TfCallContext const &, std::string const &) override {}
    void IssueStatus(pxr::TfStatus const &) override {}
    void IssueWarning(pxr::TfWarning const &warning) override
    {
        std::string const &text = warning.GetCommentary();
        std::unique_lock lock(_mutex);
        if (text.find("'tetMesh'") != std::string::npos) ++_laterWarnings;
        if (text.find("'nurbsCurves'") == std::string::npos || ++_firstWarnings != _conversion) return;
        _holding = true;
        // Ends by itself only for a teardown that waits for the job.
        _released.wait_for(lock, std::chrono::seconds(60), [&] { return !_holding; });
        _holding = false;
    }
    bool Holding() const
    {
        std::lock_guard lock(_mutex);
        return _holding;
    }
    // False when the job was not held any more.
    bool Release()
    {
        std::lock_guard lock(_mutex);
        _released.notify_all();
        return std::exchange(_holding, false);
    }
    int LaterWarnings() const
    {
        std::lock_guard lock(_mutex);
        return _laterWarnings;
    }

private:
    const int _conversion;
    mutable std::mutex _mutex;
    std::condition_variable _released;
    int _firstWarnings = 0, _laterWarnings = 0;
    bool _holding = false;
};

} // namespace prism::hydra::test
