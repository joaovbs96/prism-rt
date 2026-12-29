#include "usd_messages.h"

#include <pxr/pxr.h>
#include <pxr/base/tf/diagnosticMgr.h>
#include <pxr/base/tf/error.h>
#include <pxr/base/tf/status.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/base/tf/warning.h>

#include <atomic>
#include <iostream>
#include <string>
#include <string_view>

namespace prism::cli {
namespace {

std::atomic<int> g_pauses = 0;

// Called from any thread: a message is one write, so that lines stay whole.
class UsdMessages final : public pxr::TfDiagnosticMgr::Delegate {
public:
    void IssueWarning(pxr::TfWarning const& warning) override { print(warning); }
    void IssueStatus(pxr::TfStatus const& status) override { print(status); }
    void IssueError(pxr::TfError const& error) override
    {
        // A fault of the program, not of the scene: the place is the useful part.
        if (error.GetDiagnosticCode() == pxr::TF_DIAGNOSTIC_CODING_ERROR_TYPE) {
            if (!error.GetQuiet() && g_pauses == 0)
                std::cerr << pxr::TfDiagnosticMgr::FormatDiagnostic(error.GetDiagnosticCode(), error.GetContext(),
                                                                    error.GetCommentary(), pxr::TfDiagnosticInfo());
            return;
        }
        print(error);
    }
    // OpenUSD prints fatal errors itself, delegates or not.
    void IssueFatalError(pxr::TfCallContext const&, std::string const&) override {}

private:
    static void print(pxr::TfDiagnosticBase const& message)
    {
        if (message.GetQuiet() || g_pauses != 0) return;
        const std::string text = pxr::TfStringTrimRight(message.GetCommentary());
        std::string_view shown = text;
        // The tags PrismRT's own messages carry for a Hydra host's log.
        for (const std::string_view tag : {"[Hydra Material] ", "PrismRT: "})
            if (shown.starts_with(tag)) shown.remove_prefix(tag.size());
        std::cerr << "PrismRT: " + std::string(shown) + '\n';
    }
};

} // namespace

void ShowUsdMessages()
{
    // Kept until the process ends: worker threads report until then.
    static UsdMessages* const messages = [] {
        auto* created = new UsdMessages;
        pxr::TfDiagnosticMgr::GetInstance().AddDelegate(created);
        return created;
    }();
    (void)messages;
}

UsdMessagesPause::UsdMessagesPause() { ++g_pauses; }
UsdMessagesPause::~UsdMessagesPause() { --g_pauses; }

} // namespace prism::cli
