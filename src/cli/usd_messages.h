#pragma once

namespace prism::cli {

// Prints OpenUSD's warnings and errors, PrismRT's own among them, as
// "PrismRT: <text>" on standard error from now on, without the source file and
// line OpenUSD names. For the executable: a host process keeps its own reports.
void ShowUsdMessages();

// Leaves the messages to another reporter while it lives (the scene file
// plug-ins' messages go to the logger, which would report them a second time).
class UsdMessagesPause {
public:
    UsdMessagesPause();
    ~UsdMessagesPause();
    UsdMessagesPause(UsdMessagesPause const&) = delete;
    UsdMessagesPause& operator=(UsdMessagesPause const&) = delete;
};

} // namespace prism::cli
