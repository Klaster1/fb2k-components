#include "stdafx.h"

#include "view/playlist_view_internal.h"

namespace {

// How a dragged column meets the next one (ColumnDragFeel): the next column holds out, giving way a quarter of how far
// it is covered (at most 16 pixels at 96 DPI), until 60% of it is covered and a few pixels more; then it gives in
// and slides quickly to its new place, going a little past it (ColumnSlides). Tuned by feel.
constexpr double kColumnSwapDepth = 0.6;
constexpr int kColumnSwapSlack = 6;
constexpr double kColumnResistShare = 0.25;
constexpr int kColumnResistMax = 16;
constexpr double kColumnSlideMs = 120;
constexpr double kColumnSlideOvershoot = 0.9;

// A column title starts to move once it has been pressed this long, or dragged this far at once (96 DPI pixels);
// before that, letting go is a click (ColumnDragStarts). A plain click takes about 100 ms. Tuned by feel.
constexpr unsigned kColumnDragHoldMs = 150;
constexpr int kColumnDragEscape = 12;

// How many column changes Ctrl+Z can undo in a row.
constexpr size_t kColumnUndoSteps = 20;

} // namespace

// The panel moves a dragged column itself instead of the header's drag image and drop marker: the columns change
// places while the title is dragged, so the order on screen is the one a drop gives (column_drag.h).
// The header reports a title moved past the system's small drag distance; the column waits until the press was held
// long enough or the move is long enough (WaitForColumnDrag), so a click that slips a little still sorts.
LRESULT PlaylistView::OnHeaderBeginDrag(int, LPNMHDR header, BOOL&) {
	if (!m_settings.dragColumns || m_headerDrag != HeaderDrag::None) return TRUE;
	const int column = reinterpret_cast<NMHEADER*>(header)->iItem;
	if (column < 0 || static_cast<size_t>(column) >= GetColumnCount()) return TRUE;
	CPoint pointer;
	::GetCursorPos(&pointer);
	GetHeaderCtrl().ScreenToClient(&pointer);
	m_waitingColumn = column;
	m_headerDrag = HeaderDrag::Waiting;
	WaitForColumnDrag(pointer.x);
	return TRUE;
}

// Called with the pointer while a title waits to move. The time is that of the mouse message being handled.
// The drag starts from where the title was pressed, so the column moves under the pointer from the first step.
void PlaylistView::WaitForColumnDrag(int x) {
	const DWORD held = static_cast<DWORD>(::GetMessageTime()) - m_headerPressTime;
	if (!ColumnDragStarts(held, std::abs(x - m_headerPressX), kColumnDragHoldMs, Scaled(kColumnDragEscape))) return;
	BeginColumnDrag(m_waitingColumn, m_headerPressX);
	MoveColumnDrag(x);
}

void PlaylistView::BeginColumnDrag(int column, int grabX) {
	if (column < 0 || static_cast<size_t>(column) >= GetColumnCount()) {
		m_headerDrag = HeaderDrag::Ended;
		return;
	}
	std::vector<int> widths(GetColumnCount());
	for (size_t walk = 0; walk < widths.size(); ++walk) widths[walk] = static_cast<int>(GetSubItemWidth(walk));
	// Without animation the columns only change places: the dragged one is not lifted, and the others neither give way
	// nor slide.
	const bool animate = AnimateColumnMoves();
	ColumnDragFeel feel;
	feel.swapDepth = kColumnSwapDepth;
	feel.slack = Scaled(kColumnSwapSlack);
	if (animate) {
		feel.resistShare = kColumnResistShare;
		feel.resistMax = Scaled(kColumnResistMax);
	}
	// The panel takes the keyboard, so Ctrl+Z after the drop reaches it (RunColumnUndoKey).
	SetFocus();
	m_columnsBeforeDrag = CaptureColumnState();
	m_columnDrag.emplace(GetColumnOrderArray(), std::move(widths), column, grabX, feel);
	m_headerDrag = HeaderDrag::Dragging;
	if (animate) m_columnSlides.emplace(GetColumnCount(), kColumnSlideMs, kColumnSlideOvershoot);
	else m_columnSlides.reset();
	DrawColumnFrame();
}

void PlaylistView::MoveColumnDrag(int x) {
	if (!m_columnDrag) return;
	const int count = static_cast<int>(m_columnDrag->Order().size());
	const double now = NowMs();
	std::vector<int> leftBefore(count);
	std::vector<int> givenBefore(count);
	std::vector<double> drawnBefore(count);
	for (int column = 0; column < count; ++column) {
		leftBefore[column] = m_columnDrag->LeftOf(column);
		givenBefore[column] = m_columnDrag->Resistance(column);
		drawnBefore[column] = leftBefore[column] + givenBefore[column] + (m_columnSlides ? m_columnSlides->Offset(column, now) : 0);
	}
	if (!m_columnDrag->MoveTo(x)) {
		if (m_columnSlides) DrawColumnFrame();
		return;
	}
	// Each column that changed places, or now gives way by another amount, goes on being drawn where it was and
	// slides from there.
	if (m_columnSlides) {
		for (int column = 0; column < count; ++column) {
			if (column == m_columnDrag->Dragged()) continue;
			const int left = m_columnDrag->LeftOf(column);
			const int given = m_columnDrag->Resistance(column);
			if (left != leftBefore[column] || given != givenBefore[column]) {
				m_columnSlides->StartFrom(column, drawnBefore[column] - left - given, now);
			}
		}
		StartColumnClock();
	}
	ShowColumnOrder(m_columnDrag->Order());
}

// keep: the order on screen stays (a drop). Otherwise the columns go back to where they were (the mouse lost). A drop
// is undone with Ctrl+Z instead of an Esc during the drag.
// The dragged column slides from under the pointer into its place, and on a cancel every column slides back.
void PlaylistView::EndColumnDrag(bool keep) {
	m_headerDrag = HeaderDrag::Ended;
	if (!m_columnDrag) return;
	const ColumnDrag drag = std::move(*m_columnDrag);
	m_columnDrag.reset();
	const std::vector<int>& start = drag.StartOrder();
	const bool moved = drag.Order() != start;
	if (m_columnSlides) {
		const double now = NowMs();
		const int dragged = drag.Dragged();
		for (int column = 0; column < static_cast<int>(drag.Order().size()); ++column) {
			const int given = column == dragged ? 0 : drag.Resistance(column);
			const double drawn = column == dragged ? drag.DraggedLeft() : drag.LeftOf(column) + given + m_columnSlides->Offset(column, now);
			const int home = keep ? drag.LeftOf(column) : drag.LeftIn(start, column);
			if (column == dragged || given != 0 || !keep) m_columnSlides->StartFrom(column, drawn - home, now);
		}
		StartColumnClock();
	}
	if (!keep && moved) ShowColumnOrder(start);
	else DrawColumnFrame();
	if (std::optional<ColumnState> before = std::exchange(m_columnsBeforeDrag, std::nullopt); before && keep && moved) {
		RememberColumnState(std::move(*before));
	}
}

// Ctrl+Z puts the columns back as they were before the latest change of their order, widths or set; Ctrl+Y makes it
// again. Without such a step the keys go on to the playlist's undo and redo.
bool PlaylistView::RunColumnUndoKey(WPARAM key) {
	if (GetHotkeyModifierFlags() != MOD_CONTROL || m_headerDrag != HeaderDrag::None) return false;
	if (key == 'Z') return StepColumnState(m_columnUndo, m_columnRedo);
	if (key == 'Y') return StepColumnState(m_columnRedo, m_columnUndo);
	return false;
}

PlaylistView::ColumnState PlaylistView::CaptureColumnState() {
	ColumnState state;
	state.layout = CapturedLayout();
	for (const ColumnLayout::Column& column : m_layout.columns) state.listNames.push_back(column.name);
	if (m_hWnd) {
		state.order = GetColumnOrderArray();
		for (size_t column = 0; column < GetColumnCount(); ++column) state.widths.push_back(static_cast<int>(GetSubItemWidth(column)));
	}
	return state;
}

// Called after a change of the columns with how they were before it. A change that left them as they were is not kept.
void PlaylistView::RememberColumnState(ColumnState before) {
	if (!m_hWnd) return;
	const ColumnState now = CaptureColumnState();
	if (before.listNames == now.listNames && before.order == now.order && before.widths == now.widths) return;
	m_columnUndo.push_back(std::move(before));
	if (m_columnUndo.size() > kColumnUndoSteps) m_columnUndo.erase(m_columnUndo.begin());
	m_columnRedo.clear();
}

bool PlaylistView::StepColumnState(std::vector<ColumnState>& from, std::vector<ColumnState>& to) {
	if (from.empty() || !m_hWnd) return false;
	FinishColumnWidthSlide();
	const ColumnState state = std::move(from.back());
	from.pop_back();
	to.push_back(CaptureColumnState());
	RestoreColumnState(state);
	return true;
}

// The same columns slide back to their order and widths. A column shown or hidden since needs the columns made again.
void PlaylistView::RestoreColumnState(const ColumnState& state) {
	std::vector<std::string> listNames;
	for (const ColumnLayout::Column& column : m_layout.columns) listNames.push_back(column.name);
	if (state.listNames != listNames || state.order.size() != GetColumnCount() || state.widths.size() != GetColumnCount()) {
		// The cover column is as wide as the album art, a setting of all panels that may have changed since, so it keeps
		// its width now (as EnterPlaylistColumns does).
		ColumnLayout layout = state.layout;
		layout.coverWidth = CapturedLayout().coverWidth;
		SetColumnLayout(layout);
		return;
	}
	// The saved proportions come back with the order, as the columns fill the panel by them.
	for (ColumnLayout::Column& column : m_layout.columns) {
		for (const ColumnLayout::Column& saved : state.layout.columns) {
			if (saved.name == column.name) column.width = saved.width;
		}
	}
	if (state.order != GetColumnOrderArray()) SlideToColumnOrder(state.order);
	const std::vector<size_t> onScreen = TrackColumnsOnScreen();
	std::vector<int> from;
	std::vector<int> to;
	for (const size_t column : onScreen) {
		from.push_back(static_cast<int>(GetSubItemWidth(column)));
		to.push_back(state.widths[column]);
	}
	SlideColumnWidths(onScreen, from, to, [this] {
		CaptureColumnWidths();
		FitTrackColumns();
	});
}

// The columns slide from where they are to their places in the new order, as after a drop.
void PlaylistView::SlideToColumnOrder(const std::vector<int>& order) {
	const std::vector<int> current = GetColumnOrderArray();
	if (AnimateColumnMoves()) {
		const auto lefts = [&](const std::vector<int>& sequence) {
			std::vector<int> left(sequence.size(), 0);
			int x = 0;
			for (const int column : sequence) {
				if (column < 0 || static_cast<size_t>(column) >= left.size()) continue;
				left[static_cast<size_t>(column)] = x;
				x += static_cast<int>(GetSubItemWidth(static_cast<size_t>(column)));
			}
			return left;
		};
		const std::vector<int> before = lefts(current);
		const std::vector<int> after = lefts(order);
		const double now = NowMs();
		m_columnSlides.emplace(current.size(), kColumnSlideMs, kColumnSlideOvershoot);
		for (size_t column = 0; column < current.size(); ++column) {
			if (before[column] != after[column]) m_columnSlides->StartFrom(column, before[column] - after[column], now);
		}
		StartColumnClock();
	}
	ShowColumnOrder(order);
}

// The same change of order as libPPUI's own drop (CListControlHeaderImpl::OnColumnHeaderDrag), drawn at once,
// because Windows does not paint while the mouse keeps moving.
void PlaylistView::ShowColumnOrder(const std::vector<int>& order) {
	GetHeaderCtrl().SetOrderArray(static_cast<int>(order.size()), const_cast<int*>(order.data()));
	OnColumnsChanged();
	DrawColumnFrame();
}

double PlaylistView::NowMs() {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The panel's own setting decides, not Windows' "Animation effects", which is off on many computers that want
// windows to open at once.
bool PlaylistView::AnimateColumnMoves() const {
	return m_settings.animateColumnMoves;
}

// Whether the columns are drawn anywhere but in their places: a lifted column, or columns still sliding.
bool PlaylistView::ColumnsMoving() const {
	if (!m_columnSlides) return false;
	return m_columnDrag.has_value() || m_columnSlides->Running(m_columnFrameMs);
}

std::optional<size_t> PlaylistView::LiftedColumn() const {
	if (!m_columnDrag || !m_columnSlides) return std::nullopt;
	return static_cast<size_t>(m_columnDrag->Dragged());
}

// How far from its place a column is drawn in the frame being drawn.
int PlaylistView::ColumnOffset(size_t column) const {
	if (!m_columnSlides) return 0;
	if (m_columnDrag && static_cast<int>(column) == m_columnDrag->Dragged()) {
		return m_columnDrag->DraggedLeft() - m_columnDrag->LeftOf(static_cast<int>(column));
	}
	const int given = m_columnDrag ? m_columnDrag->Resistance(static_cast<int>(column)) : 0;
	return given + static_cast<int>(std::lround(m_columnSlides->Offset(column, m_columnFrameMs)));
}

// Draws the frame at once, as the cover column drag does (Windows does not paint while the mouse keeps moving).
// After the last frame of a slide the clock stops and the columns are drawn as usual again.
void PlaylistView::DrawColumnFrame() {
	m_columnFrameMs = NowMs();
	RedrawWindow(nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
	if (!ColumnsMoving()) {
		m_columnClock.Pause();
		if (!m_columnDrag) m_columnSlides.reset();
	}
}

// The slides are drawn once per display refresh, on the thread that times smooth scrolling (smooth_scroll.h).
void PlaylistView::StartColumnClock() {
	const HWND wnd = m_hWnd;
	m_columnClock.Start([wnd](double) { SendMessageTimeout(wnd, kColumnSlideMessage, 0, 0, SMTO_BLOCK, 50, nullptr); });
}

LRESULT PlaylistView::OnColumnSlideFrame(UINT, WPARAM, LPARAM, BOOL&) {
	DrawColumnFrame();
	return 0;
}

void PlaylistView::StartEffectClock() {
	const HWND wnd = m_hWnd;
	if (wnd) m_effectClock.Start([wnd](double) { SendMessageTimeout(wnd, kEffectFrameMessage, 0, 0, SMTO_BLOCK, 50, nullptr); });
}

// One frame of every animation that runs. Painting a fading cover or a popping cell asks for the next frame again
// (RenderCover, PopScaleOf), so the clock stops once a frame has nothing left to move.
LRESULT PlaylistView::OnEffectFrame(UINT, WPARAM, LPARAM, BOOL&) {
	const double now = NowMs();
	bool running = false;
	if (m_columnWidthSlide) {
		if (m_columnWidthSlide->slide.Done(now)) {
			FinishColumnWidthSlide();
		} else {
			ShowTrackWidths(m_columnWidthSlide->columns, m_columnWidthSlide->slide.At(now));
			running = true;
		}
	}
	if (m_coversFading) {
		// Only the cover column fades. Marking the whole panel drew every row again on each frame of the fade, and a
		// scroll that brings in new covers fades them all the time.
		m_coversFading = false;
		if (GetItemCount() > 0 && GetColumnCount() > kCoverColumn) {
			const CRect cell = GetSubItemRect(0, kCoverColumn);
			const CRect client = GetClientRectHook();
			InvalidateRect(CRect(cell.left, client.top, cell.right, client.bottom), FALSE);
		}
		running = true;
	}
	if (m_pop) {
		if (m_pop->item < GetItemCount()) InvalidateRect(GetSubItemRect(m_pop->item, m_pop->subItem), FALSE);
		if (now - m_pop->startMs >= kPopMs) m_pop.reset();
		running = true;
	}
	if (m_sortArrowFadeStart) {
		InvalidateSortArrow();
		if (now - *m_sortArrowFadeStart >= kSortArrowFadeMs) m_sortArrowFadeStart.reset();
		running = true;
	}
	if (m_dropScrollTickMs && StepDropScroll(now)) running = true;
	if (running) UpdateWindow();
	else m_effectClock.Pause();
	return 0;
}

// Slides the widths of these list columns from from to to, then runs done. With nothing to slide, or no window, the
// widths are set and done runs at once. A slide still running finishes first.
void PlaylistView::SlideColumnWidths(const std::vector<size_t>& columns, const std::vector<int>& from, const std::vector<int>& to, std::function<void()> done) {
	FinishColumnWidthSlide();
	if (from == to || !m_hWnd) {
		ShowTrackWidths(columns, to);
		if (done) done();
		return;
	}
	m_columnWidthSlide.emplace(ColumnWidthSlide{ columns, WidthSlide(from, to, NowMs(), kWidthSlideMs), std::move(done) });
	ShowTrackWidths(columns, from);
	StartEffectClock();
}

// Jumps a running width slide to its end. Anything that changes the columns another way calls this first.
void PlaylistView::FinishColumnWidthSlide() {
	if (!m_columnWidthSlide) return;
	ColumnWidthSlide slide = std::move(*m_columnWidthSlide);
	m_columnWidthSlide.reset();
	if (m_hWnd && GetColumnCount() > 0) ShowTrackWidths(slide.columns, slide.slide.To());
	if (slide.done) slide.done();
}

// With column dragging off the header does not start a drag (ApplyHeaderDragging); this refuses one that starts anyway.
bool PlaylistView::OnColumnHeaderDrag(t_size listColumn, t_size newPosition) {
	if (!m_settings.dragColumns) return true;
	return __super::OnColumnHeaderDrag(listColumn, newPosition);
}

// The header's own drag style follows the setting, so with dragging off a column title does not even lift.
void PlaylistView::ApplyHeaderDragging() {
	if (!IsHeaderEnabled()) return;
	GetHeaderCtrl().ModifyStyle(m_settings.dragColumns ? 0 : HDS_DRAGDROP, m_settings.dragColumns ? HDS_DRAGDROP : 0);
}

// "Show column headers" off: the header control stays, because it holds the column widths and order, and is only
// hidden. The list control lays the header out by asking it (HDM_LAYOUT) and hides it and the line below it when
// the answer is no, on every resize, scroll, font and theme change. So the answer is given here, in one place.
LRESULT CALLBACK PlaylistView::HeaderProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR view) {
	PlaylistView* const owner = reinterpret_cast<PlaylistView*>(view);
	if (message == HDM_LAYOUT && !owner->m_settings.showColumnHeaders) return FALSE;
	if (owner->ColumnsMoving()) {
		if (message == WM_PAINT) {
			owner->PaintMovingHeader(window);
			return 0;
		}
		if (message == WM_ERASEBKGND) return TRUE;
	}
	// A title waiting to move (WaitForColumnDrag) counts from the press.
	if (message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK) {
		owner->m_headerPressTime = static_cast<DWORD>(::GetMessageTime());
		owner->m_headerPressX = static_cast<short>(LOWORD(lParam));
	}
	// A column drag the panel took over (OnHeaderBeginDrag). The header keeps the mouse until the button comes up.
	if (owner->m_headerDrag != HeaderDrag::None) {
		switch (message) {
		case WM_MOUSEMOVE:
			if (owner->m_headerDrag == HeaderDrag::Waiting) owner->WaitForColumnDrag(static_cast<short>(LOWORD(lParam)));
			else if (owner->m_headerDrag == HeaderDrag::Dragging) owner->MoveColumnDrag(static_cast<short>(LOWORD(lParam)));
			return 0;
		case WM_LBUTTONUP: {
			// Let go before the column moved: the header reports the click, which sorts as any click does.
			if (owner->m_headerDrag == HeaderDrag::Waiting) {
				owner->m_headerDrag = HeaderDrag::None;
				break;
			}
			if (owner->m_headerDrag == HeaderDrag::Dragging) owner->EndColumnDrag(true);
			// The header lets go of the mouse and reports a click, which OnColumnHeaderClick ignores while this is set.
			const LRESULT result = DefSubclassProc(window, message, wParam, lParam);
			owner->m_headerDrag = HeaderDrag::None;
			return result;
		}
		case WM_CAPTURECHANGED:
			if (owner->m_headerDrag == HeaderDrag::Dragging) owner->EndColumnDrag(false);
			owner->m_headerDrag = HeaderDrag::None;
			break;
		}
	}
	if (message == WM_NCDESTROY) RemoveWindowSubclass(window, HeaderProc, id);
	return DefSubclassProc(window, message, wParam, lParam);
}
