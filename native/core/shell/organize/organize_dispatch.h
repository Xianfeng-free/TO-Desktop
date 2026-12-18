// Message dispatch for the desktop organize layer.
//
// Two windows take part: the grouped view's icon list (a shell SysListView32 that TO subclasses)
// and the paint/OLE around it. Everything the layer passes to itself goes through the protocol
// below — one place to read when a message means, and the only place allowed to invent a new one.
//
// This module owns:
//   - the posted-message protocol (formerly scattered `WM_APP + n`),
//   - the timer identities the drag/rebuild loops run on,
//   - the SEH policy for subclass callbacks: COMCTL32 turns any exception escaping a subclassed
//     window procedure into a user-callback fail-fast (0xC000041D), so the dispatch boundary is
//     wrapped in __try/__except at the proc, drops the offending message, and reports it here.
// It does not handle any message: routing tables live with their owners (GroupView::OnIcons).
#pragma once

#include <windows.h>

namespace to {
namespace organize {

// Posted-message protocol between the icon list subclass and the organize layer.
namespace msg {
// The press wandered past the drag threshold (4 px): start the OLE drag from the safe context.
inline constexpr UINT kBeginDrag = WM_APP + 1;
// Deferred hit test after a press returns (hit-testing inside the press re-enters the shell).
inline constexpr UINT kHitTest = WM_APP + 2;
// Pointer sample from the 250 Hz poller during a legacy ghost drag: lp = screen POINT.
inline constexpr UINT kPollCursor = WM_APP + 3;
// Desktop sync once an icon settled: wp = item index, lp = desktop slot POINT.
inline constexpr UINT kSettleItem = WM_APP + 4;
// Re-run the two-view mirror (after a rebuild, a drop, or a recovered fault).
inline constexpr UINT kMirror = WM_APP + 5;
} // namespace msg

namespace timer {
inline constexpr UINT_PTR kDragBeat = 8;  // 4 ms pacing for the drag path
inline constexpr UINT_PTR kRelook = 7;    // one more look for items that arrive after the view is up
inline constexpr UINT_PTR kFlagPoll = 9; // 400 ms poll of the view's flags (the View menu edits them)
} // namespace timer

// Called from the __except block of an icons subclass proc. Logs the fault's shape (exception
// code, message id, both parameters — the foreign pointer that caused it is in one of them) so
// the drop is diagnosable from core.log. The caller then resets its gesture state and returns 0;
// the message is never re-dispatched (re-entering DefSubclassProc with it hit the fault again).
void LogSehDrop(unsigned exceptionCode, UINT msg, WPARAM wp, LPARAM lp);

} // namespace organize
} // namespace to
