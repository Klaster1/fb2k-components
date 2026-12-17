#include "stdafx.h"

#include "view/playlist_view_internal.h"

// The top of the view, in pixels from the top of the list, is kept with the playlist the view showed.
void PlaylistView::SaveScrollPosition() {
	if (!m_settings.scrollPerPlaylist || m_shownPlaylist == pfc::guid_null || !m_hWnd) return;
	auto playlists = playlist_manager_v5::get();
	const t_size playlist = playlists->find_playlist_by_guid(m_shownPlaylist);
	if (playlist == pfc_infinite) return;
	playlists->playlist_set_property_int(playlist, guid_playlist_scroll, static_cast<t_int32>(GetViewOrigin().y));
}

// Shows the active playlist where it was left. Without a saved place the focused track is brought into view.
void PlaylistView::RestoreScrollPosition() {
	auto playlists = playlist_manager_v5::get();
	const t_size playlist = playlists->get_active_playlist();
	m_shownPlaylist = playlist == pfc_infinite ? pfc::guid_null : playlists->playlist_get_guid(playlist);
	t_int32 top = 0;
	if (m_settings.scrollPerPlaylist && playlist != pfc_infinite && playlists->playlist_get_property_int(playlist, guid_playlist_scroll, top)) {
		MoveViewOrigin(CPoint(GetViewOrigin().x, top));
		return;
	}
	const t_size focus = GetFocusItem();
	if (focus < GetItemCount()) EnsureItemVisible(focus);
}

// The window scrolls by moving its pixels, which moves the pinned header and the covers with the rows.
// They are drawn again in their place.
void PlaylistView::OnViewOriginChange(CPoint delta) {
	// The rows around the new place are drawn ahead once the panel is idle.
	if (m_hWnd) SetTimer(kWarmTimer, kWarmIdleMs, nullptr);
	// The copy of the picture moves as the rows did. When the list control marked the whole panel for this move
	// (FixedOverlayPresent), only the strip the move uncovered is drawn, and the whole copy goes to the screen.
	const bool movesBuffer = std::exchange(m_scrollMovesBuffer, false);
	if (m_paintBuffer.dc && m_hWnd) {
		CRect client;
		GetClientRect(client);
		m_paintBuffer.dc.ScrollDC(-delta.x, -delta.y, client, client, nullptr, nullptr);
		CRect kept = client;
		kept.OffsetRect(-delta.x, -delta.y);
		kept.IntersectRect(kept, client);
		CRgn uncovered;
		uncovered.CreateRectRgnIndirect(client);
		CRgn keptRegion;
		keptRegion.CreateRectRgnIndirect(kept);
		uncovered.CombineRgn(keptRegion, RGN_DIFF);
		if (movesBuffer) {
			ValidateRect(nullptr);
			InvalidateRgn(uncovered, FALSE);
			MarkScrolled(uncovered);
			m_blitWholeBuffer = true;
		}
	}
	__super::OnViewOriginChange(delta);
	// Any other move (scroll bar, keys, a jump to the playing track, another playlist) ends a wheel animation where it is.
	if (!m_animatingWheel && m_smoothScroll && m_smoothScroll->IsAnimating()) m_smoothScroll->AbandonAnimation();
	if (!m_settings.pinHeaders || delta.y == 0 || !m_hWnd) return;
	const CRect client = GetClientRectHook();
	// Scrolling up moves the header's old pixels down, below its place, so that strip is drawn again too.
	CRect band = client;
	band.bottom = (std::min)(client.bottom, client.top + GetGroupHeaderHeight() + (delta.y < 0 ? -delta.y : 0));
	InvalidateRect(band, FALSE);
	MarkScrolled(band);
	if (GetItemCount() == 0 || GetColumnCount() < kFirstTrackColumn) return;
	// Only a cover held under the pinned header stays in place while its rows move: below the header, as tall as the
	// tallest cover with its info lines, plus the pixels the move shifted it by. Lower covers move with their rows.
	const int pinnedHeight = (std::max)(Scaled(CoverColumnWidth(CoverSize())), m_blockLineCount * GetItemHeight());
	const int pinnedBottom = (std::min)(static_cast<int>(client.bottom), static_cast<int>(client.top + GetGroupHeaderHeight() + pinnedHeight + std::abs(delta.y)));
	for (size_t column = 0; column < kFirstTrackColumn; ++column) {
		const CRect cell = GetSubItemRect(0, column);
		InvalidateRect(CRect(cell.left, client.top, cell.right, pinnedBottom), FALSE);
		MarkScrolled(CRect(cell.left, client.top, cell.right, pinnedBottom));
	}
}

// With pinned headers the top of the view is covered by a header, so a row brought into view
// (by the arrow keys, a search, or the playing track) asks for that much room above it.
void PlaylistView::EnsureVisibleRectAbs(const CRect& rect) {
	if (!m_settings.pinHeaders || m_ungrouped) {
		__super::EnsureVisibleRectAbs(rect);
		return;
	}
	CRect withRoom = rect;
	withRoom.top -= GetGroupHeaderHeight();
	__super::EnsureVisibleRectAbs(withRoom);
}

// The wheel without Ctrl or Shift, while smooth scrolling is on, starts or extends an animation (smooth_scroll.h).
// A precision touchpad, a held mouse button (a drag), and a list that does not scroll go on to the list control.
LRESULT PlaylistView::OnSmoothWheel(UINT, WPARAM wheel, LPARAM point, BOOL& handled) {
	handled = FALSE;
	if (!m_settings.smoothScroll) return 0;
	const WORD keys = GET_KEYSTATE_WPARAM(wheel);
	if ((keys & (MK_SHIFT | MK_CONTROL | MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)) != 0) return 0;
	const CRect client = GetClientRectHook();
	if (client.Height() >= GetViewAreaRectAbs().Height()) return 0;
	if (!m_smoothScroll) {
		m_smoothScroll.emplace(m_hWnd, kSmoothScrollMessage, kSmoothScrollTimer,
			[this] { return static_cast<int>(GetViewOrigin().y); },
			[this](int position) { return static_cast<int>(ClipViewOrigin(CPoint(GetViewOrigin().x, position)).y); },
			[this](int position) {
				pfc::vartoggle_t<bool> moving(m_animatingWheel, true);
				MoveViewOrigin(CPoint(GetViewOrigin().x, position));
				// The list control shifts the old pixels and leaves the uncovered rows erased, to be painted before
				// its next move. That is a frame later here, so they would show as a blank band for a whole frame.
				// They are painted now, within this frame.
				UpdateWindow();
			});
	}
	const int wheelDelta = GET_WHEEL_DELTA_WPARAM(wheel);
	if (!m_smoothScroll->ShouldAnimateWheel(wheelDelta)) {
		// A touchpad's many small messages already move smoothly. With smooth scrolling on, the list control would
		// add its own 50 ms glide to each one, and it waits out that glide every time: the view falls behind the
		// fingers and the animation frames wait too. So the list control scrolls this message without it.
		pfc::vartoggle_t<bool> plain(m_plainWheel, true);
		LRESULT result = 0;
		CListControlWithSelectionBase::ProcessWindowMessage(m_hWnd, WM_MOUSEWHEEL, wheel, point, result);
		handled = TRUE;
		return result;
	}
	UINT lines = 3;
	SystemParametersInfo(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
	m_smoothScroll->DeltaScroll(smooth_scroll::WheelPixels(wheelDelta, lines, GetItemHeight(), client.Height()), LiveInertiaParams());
	handled = TRUE;
	return 0;
}

LRESULT PlaylistView::OnSmoothScrollFrame(UINT, WPARAM, LPARAM shownUs, BOOL&) {
	const double shownMs = static_cast<double>(shownUs) / 1000.0;
	if (m_smoothScroll) m_smoothScroll->OnMessage(shownMs);
	// The time left before the next frame draws the rows the view coasts toward. The pacing thread times this
	// message as the frame's paint, so the drawing ahead runs in a message of its own.
	if (m_smoothScroll && m_smoothScroll->IsAnimating()) {
		PostMessage(kWarmMessage, 0, static_cast<LPARAM>(std::llround((shownMs - kWarmMarginMs) * 1000.0)));
	}
	return 0;
}

LRESULT PlaylistView::OnWarmMessage(UINT, WPARAM, LPARAM deadlineUs, BOOL&) {
	if (m_smoothScroll && m_smoothScroll->IsAnimating()) {
		WarmRows(static_cast<double>(deadlineUs) / 1000.0, m_smoothScroll->Direction());
	}
	return 0;
}

// Rows are drawn ahead in slabs of this many rows.
constexpr int kWarmSlabRows = 2;

// Draws the rows from the view's edges out to one screen above and below, until deadlineMs. The rows land in the row
// cache; the scratch bitmap they are drawn into is thrown away.
// direction picks the edge: -1 the top, 1 the bottom, 0 both. True when there is nothing left to draw.
bool PlaylistView::WarmRows(double deadlineMs, int direction) {
	if (!m_hWnd || GetItemCount() == 0 || GetDropMark() != SIZE_MAX) return true;
	const CRect client = GetClientRectHook();
	if (client.IsRectEmpty()) return true;
	const CRect visible = GetVisibleRectAbs();
	const int total = GetViewAreaRectAbs().Height();
	if (!m_warm || m_warm->itemCount != GetItemCount() || m_warm->last < visible.top || m_warm->first > visible.bottom) {
		m_warm = WarmRange{ static_cast<int>(visible.top), static_cast<int>(visible.bottom), GetItemCount() };
	}
	m_warm->first = (std::min)(m_warm->first, static_cast<int>(visible.top));
	m_warm->last = (std::max)(m_warm->last, static_cast<int>(visible.bottom));
	const int wantFirst = (std::max)(0, static_cast<int>(visible.top) - client.Height());
	const int wantLast = (std::min)(total, static_cast<int>(visible.bottom) + client.Height());
	const int slab = kWarmSlabRows * GetItemHeight();
	{
		CClientDC screen(m_hWnd);
		m_warmBuffer.Fit(screen, CSize(client.Width(), slab));
	}
	pfc::vartoggle_t<bool> warming(m_warming, true);
	while (NowMs() < deadlineMs) {
		const bool down = direction >= 0 && m_warm->last < wantLast;
		const bool up = direction <= 0 && m_warm->first > wantFirst;
		if (!down && !up) return true;
		// Both ways: the nearer edge first.
		const bool goDown = down && (!up || m_warm->last - visible.bottom <= visible.top - m_warm->first);
		CRect abs(0, 0, client.Width(), 0);
		if (goDown) {
			abs.top = m_warm->last;
			abs.bottom = (std::min)(wantLast, m_warm->last + slab);
			m_warm->last = abs.bottom;
		} else {
			abs.bottom = m_warm->first;
			abs.top = (std::max)(wantFirst, m_warm->first - slab);
			m_warm->first = abs.top;
		}
		CRect rect = RectAbsToClient(abs);
		rect.left = client.left;
		rect.right = client.right;
		CDCHandle dc(m_warmBuffer.dc);
		DCStateScope state(dc);
		dc.SetViewportOrg(-rect.left, -rect.top);
		dc.IntersectClipRect(rect);
		RenderRect(rect, dc);
	}
	return false;
}

void PlaylistView::ForgetWarmRows() {
	m_warm.reset();
	ForgetDrawnRows();
	if (m_hWnd) SetTimer(kWarmTimer, kWarmIdleMs, nullptr);
}

// At rest the rows around the view are drawn ahead a little at a time, while the panel has nothing else to do.
LRESULT PlaylistView::OnWarmTimer(UINT, WPARAM timer, LPARAM, BOOL& handled) {
	if (timer != kWarmTimer) {
		handled = FALSE;
		return 0;
	}
	if (m_smoothScroll && m_smoothScroll->IsAnimating()) return 0;
	if (WarmRows(NowMs() + kWarmIdleSliceMs, 0)) KillTimer(kWarmTimer);
	return 0;
}

LRESULT PlaylistView::OnSmoothScrollTimer(UINT, WPARAM timer, LPARAM, BOOL& handled) {
	if (timer != kSmoothScrollTimer) {
		handled = FALSE;
		return 0;
	}
	if (m_smoothScroll) m_smoothScroll->OnTimer();
	else KillTimer(kSmoothScrollTimer);
	return 0;
}

// The list control scrolls by itself while something is dragged near the top or bottom edge, a step on each tick of
// its timer. With smooth scrolling on the panel takes that over and moves every frame (StepDropScroll), and the ticks
// only tell it that the drag still goes on: the list control stops its timer when the drag leaves or ends.
// With smooth scrolling off the list control scrolls as it always has.
constexpr UINT_PTR kListDropScrollTimer = 0x35bb25af;  // libPPUI's TDDScrollControl::KTimerID

namespace {

// The physical buttons, so a drag with the buttons swapped counts too.
bool MouseButtonDown() {
	return (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0 || (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
}

} // namespace

// A drag that holds no mouse button, as a pen or touch drag may, is left to the list control: StepDropScroll would
// take the free buttons for the end of the drag and not move at all.
LRESULT PlaylistView::OnDropScrollTimer(UINT, WPARAM timer, LPARAM, BOOL& handled) {
	if (timer != kListDropScrollTimer || !m_settings.smoothScroll || !MouseButtonDown()) {
		handled = FALSE;
		return 0;
	}
	const double now = NowMs();
	if (!m_dropScrollTickMs) {
		m_dropScrollFrameMs = now;
		m_dropScrollSpeed = 0;
		m_dropScrollCarry = 0;
		m_dropScrollSpeedX = 0;
		m_dropScrollCarryX = 0;
		m_dropScrollEdge = 0;
	}
	m_dropScrollTickMs = now;
	StartEffectClock();
	return 0;
}

// One frame of drop scrolling. The edge zones are the list control's: two rows deep, at most a quarter of the panel,
// at the top and bottom and, when the columns run past the panel, at the left and right.
// With pinned headers the top zone starts under the pinned header, where the rows show. False once the drag is over.
bool PlaylistView::StepDropScroll(double nowMs) {
	// The timer stops a little after the drag; the released button tells at once, so the view does not glide on after a drop.
	if (!MouseButtonDown() || nowMs - *m_dropScrollTickMs > 100) {
		m_dropScrollTickMs.reset();
		return false;
	}
	const double elapsed = (std::min)(nowMs - m_dropScrollFrameMs, 50.0);
	m_dropScrollFrameMs = nowMs;
	CPoint pointer;
	const CRect panel = GetClientRectHook();
	CRect client = panel;
	if (!GetCursorPos(&pointer) || !ScreenToClient(&pointer)) return true;
	if (const std::optional<PinnedHeader> pinned = FindPinnedHeader()) client.top = (std::max)(client.top, pinned->rect.bottom);
	const int zone = (std::min)(GetItemHeight() * 2, client.Height() / 4);
	double target = 0;
	if (pointer.x >= client.left && pointer.x < client.right) {
		// Over the pinned header counts as the far end of the top zone.
		if (pointer.y >= panel.top && pointer.y < client.top + zone) target = -smooth_scroll::DropScrollSpeedPxPerMs(client.top + zone - pointer.y, zone, m_dpi.cy);
		else if (pointer.y >= client.bottom - zone && pointer.y < client.bottom) target = smooth_scroll::DropScrollSpeedPxPerMs(pointer.y - (client.bottom - zone), zone, m_dpi.cy);
	}
	const int edge = target < 0 ? -1 : target > 0 ? 1 : 0;
	if (edge != m_dropScrollEdge) {
		m_dropScrollEdge = edge;
		m_dropScrollEdgeSinceMs = nowMs;
	}
	target *= smooth_scroll::DropScrollAcceleration(nowMs - m_dropScrollEdgeSinceMs);
	m_dropScrollSpeed = smooth_scroll::EaseDropScrollSpeed(m_dropScrollSpeed, target, elapsed);
	if (target == 0 && std::abs(m_dropScrollSpeed) < 0.01) m_dropScrollSpeed = 0;
	m_dropScrollCarry += m_dropScrollSpeed * elapsed;

	const int zoneX = (std::min)(GetItemHeight() * 2, client.Width() / 4);
	double targetX = 0;
	if (pointer.y >= panel.top && pointer.y < client.bottom) {
		if (pointer.x >= client.left && pointer.x < client.left + zoneX) targetX = -smooth_scroll::DropScrollSpeedPxPerMs(client.left + zoneX - pointer.x, zoneX, m_dpi.cx);
		else if (pointer.x >= client.right - zoneX && pointer.x < client.right) targetX = smooth_scroll::DropScrollSpeedPxPerMs(pointer.x - (client.right - zoneX), zoneX, m_dpi.cx);
	}
	m_dropScrollSpeedX = smooth_scroll::EaseDropScrollSpeed(m_dropScrollSpeedX, targetX, elapsed);
	if (targetX == 0 && std::abs(m_dropScrollSpeedX) < 0.01) m_dropScrollSpeedX = 0;
	m_dropScrollCarryX += m_dropScrollSpeedX * elapsed;

	const CPoint step(static_cast<int>(m_dropScrollCarryX), static_cast<int>(m_dropScrollCarry));
	if (step != CPoint(0, 0)) {
		m_dropScrollCarryX -= step.x;
		m_dropScrollCarry -= step.y;
		MoveViewOriginDelta(step);
	}
	return true;
}

void PlaylistView::StopSmoothScroll() {
	m_smoothScroll.reset();
}
