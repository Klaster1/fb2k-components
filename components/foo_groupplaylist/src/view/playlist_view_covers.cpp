#include "stdafx.h"

#include "view/playlist_view_internal.h"

// The cover column of a block reaches below its track rows: the last row is made taller to fit the
// cover. The list control does not count that extra space as part of any row, so the block is found
// from the full row heights here. Otherwise a block with one track could hardly be clicked at all.
std::optional<size_t> PlaylistView::CoverColumnBlockAt(CPoint clientPoint) const {
	return BlockInColumnAt(clientPoint, kCoverColumn);
}

// Only the picture is the cover. The cover column below it, or where a block has no cover, is empty space, which a
// click clears the selection on, as in the original SimPlaylist.
std::optional<size_t> PlaylistView::CoverBlockAt(CPoint clientPoint) const {
	const std::optional<size_t> block = CoverColumnBlockAt(clientPoint);
	if (!block) return std::nullopt;
	const std::optional<CRect> picture = CoverPictureRectOf(*block);
	if (!picture || !picture->PtInRect(clientPoint)) return std::nullopt;
	return block;
}

std::optional<CRect> PlaylistView::CoverPictureRectOf(size_t block) const {
	const size_t first = m_groups.BlockAt(block).firstItem;
	metadb_handle_ptr track;
	if (!m_playlists->activeplaylist_get_item_handle(track, first)) return std::nullopt;
	const int loadedPixels = Scaled(m_settings.coverSize);
	const std::optional<SIZE> picture = m_covers.PictureSize(track, loadedPixels);
	if (!picture) return std::nullopt;
	const CRect cell = GetSubItemRect(first, kCoverColumn);
	const int top = GetItemRect(first).top;
	const CRect blockRect(cell.left, top, cell.right, top + BlockHeight(block));
	const int size = Scaled(CoverSize());
	return CoverPictureRect(CoverBlockContentRect(block, blockRect), MulDiv(picture->cx, size, loadedPixels), MulDiv(picture->cy, size, loadedPixels));
}

// A cover that is not square sits in the middle of its square.
CRect PlaylistView::CoverPictureRect(const CRect& contentRect, int width, int height) const {
	const int inset = Scaled(kCoverInset);
	const int size = Scaled(CoverSize());
	const int left = contentRect.left + inset + (size - width) / 2;
	const int top = contentRect.top + inset + (size - height) / 2;
	return CRect(left, top, left + width, top + height);
}

std::optional<size_t> PlaylistView::InfoBlockAt(CPoint clientPoint) const {
	if (m_blockLineCount == 0) return std::nullopt;
	return BlockInColumnAt(clientPoint, kInfoColumn);
}

std::optional<size_t> PlaylistView::BlockInColumnAt(CPoint clientPoint, size_t column) const {
	size_t header = 0;
	if (GroupHeaderFromPoint2(clientPoint, header) || m_groups.ItemCount() == 0) return std::nullopt;
	const int y = PointClientToAbs(clientPoint).y;
	const size_t item = IndexFromPointAbs(y);
	if (item >= m_groups.ItemCount() || y < GetItemOffsetAbs(item)) return std::nullopt;
	const CRect cell = GetSubItemRect(item, column);
	if (clientPoint.x < cell.left || clientPoint.x >= cell.right) return std::nullopt;
	return m_groups.BlockIndexOf(item);
}

// Selects the tracks of a cover block and puts the focus on its first track, which it returns.
size_t PlaylistView::SelectCoverBlock(size_t block) {
	const size_t first = m_groups.BlockAt(block).firstItem;
	SetSelection(pfc::bit_array_true(), pfc::bit_array_range(first, m_groups.BlockSize(block)));
	SetFocusItem(first);
	return first;
}

// With Ctrl, a click on a label row or a cover takes its tracks into the selection or out of it; with Shift it
// adds them. An album header does the same in the list control. False without either key.
bool PlaylistView::SelectPartWithModifiers(WPARAM keys, size_t first, size_t count) {
	if ((keys & (MK_CONTROL | MK_SHIFT)) == 0 || count == 0) return false;
	const pfc::bit_array_range range(first, count);
	if ((keys & MK_CONTROL) != 0) SetSelection(range, pfc::bit_array_val(GetSelectedCount(range, 1) == 0));
	else SetSelection(range, pfc::bit_array_true());
	SetFocusItem(first);
	return true;
}

// A press on a cover selects the tracks under that cover, and a drag from there moves them (OnCoverMouseMove).
// The list control cannot start that drag: much of a cover lies below its track rows, where it sees no row.
// A selection that already holds the cover's tracks stays for the drag, so several covers move together.
LRESULT PlaylistView::OnCoverButtonDown(UINT, WPARAM keys, LPARAM position, BOOL& handled) {
	const CPoint point(position);
	const std::optional<size_t> block = CoverBlockAt(point);
	if (!block) {
		// Left to the list control, a press beside a track row would select that track.
		if (!CoverColumnBlockAt(point)) {
			handled = FALSE;
			return 0;
		}
		SetFocus();
		if ((keys & (MK_CONTROL | MK_SHIFT)) == 0) SetSelection(pfc::bit_array_true(), pfc::bit_array_false());
		return 0;
	}
	SetFocus();
	const size_t first = m_groups.BlockAt(*block).firstItem;
	const size_t count = m_groups.BlockSize(*block);
	if (SelectPartWithModifiers(keys, first, count)) return 0;
	SelectForMenu(first, count);
	SetFocusItem(first);
	m_coverPress = CoverPress{ point, first, count };
	SetCapture();
	return 0;
}

// Released without a drag: a click, which leaves only this cover's tracks selected.
LRESULT PlaylistView::OnCoverButtonUp(UINT, WPARAM, LPARAM, BOOL& handled) {
	handled = FALSE;
	if (!m_coverPress) return 0;
	const CoverPress press = *m_coverPress;
	m_coverPress.reset();
	if (GetCapture() == m_hWnd) ReleaseCapture();
	if (press.first + press.count <= GetItemCount()) SetSelection(pfc::bit_array_true(), pfc::bit_array_range(press.first, press.count));
	return 0;
}

LRESULT PlaylistView::OnCoverMouseMove(UINT, WPARAM buttons, LPARAM position, BOOL& handled) {
	handled = FALSE;
	if (!m_coverPress) return 0;
	if ((buttons & MK_LBUTTON) == 0) {
		m_coverPress.reset();
		return 0;
	}
	const CPoint point(position);
	const CPoint origin = m_coverPress->point;
	if (std::abs(point.x - origin.x) <= GetSystemMetrics(SM_CXDRAG) && std::abs(point.y - origin.y) <= GetSystemMetrics(SM_CYDRAG)) return 0;
	m_coverPress.reset();
	if (GetCapture() == m_hWnd) ReleaseCapture();
	m_coverDragActive = true;
	RunDragDrop(PointClientToAbs(origin), false);
	m_coverDragActive = false;
	handled = TRUE;
	return 0;
}

// Which blocks have no album art, as far as the covers read so far tell, for collapseMissingArt. True when that changed.
// What was learned is kept by file: the cache drops covers that were not drawn for a while, and F5 drops them all, and a
// block would grow and shrink again each time.
bool PlaylistView::UpdateBlocksWithoutArt() {
	const size_t count = m_ungrouped || !m_settings.collapseMissingArt ? 0 : m_groups.BlockCount();
	std::vector<bool> without(count, false);
	const int pixels = Scaled(m_settings.coverSize);
	metadb_handle_ptr track;
	for (size_t block = 0; block < count; ++block) {
		if (!m_playlists->activeplaylist_get_item_handle(track, m_groups.BlockAt(block).firstItem)) continue;
		const std::string path = track->get_path();
		if (m_covers.KnowsPicture(track, pixels)) m_withoutArtByPath[path] = !m_covers.PictureSize(track, pixels);
		const auto learned = m_withoutArtByPath.find(path);
		without[block] = learned != m_withoutArtByPath.end() && learned->second;
	}
	if (without == m_blockWithoutArt) return false;
	m_blockWithoutArt = std::move(without);
	return true;
}

// Covers load in the background, so a block learns that it has no album art after it was laid out.
LRESULT PlaylistView::OnCoverLoadsFinished(UINT, WPARAM, LPARAM, BOOL&) {
	m_coverLoadsPosted = false;
	if (UpdateBlocksWithoutArt()) ResizeBlocks(CurrentTopRow());
	return 0;
}

// For a cover that changed on disk, or one that failed to load.
void PlaylistView::ReloadCover(size_t block) {
	metadb_handle_ptr track;
	if (block >= m_groups.BlockCount() || !m_playlists->activeplaylist_get_item_handle(track, m_groups.BlockAt(block).firstItem)) return;
	m_covers.Forget(track);
	Invalidate();
}

void PlaylistView::ReloadAllCovers() {
	m_covers.Clear();
	Invalidate();
}

// Opens the folder of the block's first track in Explorer, with that file selected.
void PlaylistView::OpenCoverFolder(size_t block) {
	metadb_handle_ptr track;
	if (block >= m_groups.BlockCount() || !m_playlists->activeplaylist_get_item_handle(track, m_groups.BlockAt(block).firstItem)) return;
	pfc::string8 path;
	filesystem::g_get_display_path(track->get_path(), path);
	const std::wstring arguments = L"/select,\"" + std::wstring(pfc::stringcvt::string_os_from_utf8(path).get_ptr()) + L"\"";
	ShellExecuteW(m_hWnd, L"open", L"explorer.exe", arguments.c_str(), nullptr, SW_SHOWNORMAL);
}

// Where the cover and its text go inside the block. With pinned headers they stay in view below the
// pinned header while the block's tracks scroll, until the end of the block pushes them up.
CRect PlaylistView::CoverBlockContentRect(size_t block, const CRect& blockRect) const {
	if (!m_settings.pinHeaders) return blockRect;
	const int gap = m_groups.IsLastBlockOfAlbum(block) ? 0 : Scaled(kBlockGap);
	const int height = (std::min)(BlockMinimumHeight(block), blockRect.Height() - gap);
	const int lowest = static_cast<int>(blockRect.bottom) - gap - height;
	const int wanted = GetClientRectHook().top + GetGroupHeaderHeight();
	const int top = (std::max)(static_cast<int>(blockRect.top), (std::min)(wanted, lowest));
	return CRect(blockRect.left, top, blockRect.right, top + height);
}

// The caller clips drawing to the column, so a cover wider than the column is cut off, not squeezed.
// During a drag of the cover column the covers of the saved size are stretched to the dragged size, so no file is read
// again for each new width. After the drag, a cover still loading at the new size is stretched from its old size.
void PlaylistView::RenderCover(size_t block, const CRect& blockRect, CDCHandle dc) {
	const int size = Scaled(CoverSize());
	metadb_handle_ptr track;
	if (!m_playlists->activeplaylist_get_item_handle(track, m_groups.BlockAt(block).firstItem)) return;
	m_covers.DrawCover(track, Scaled(m_settings.coverSize), [&](HBITMAP cover, int madeForPixels, double arrivedMs) {
		BITMAP dimensions = {};
		if (!GetObject(cover, sizeof(dimensions), &dimensions) || madeForPixels <= 0) return;
		CDC memory;
		memory.CreateCompatibleDC(dc);
		SelectObjectScope bitmapScope(memory, cover);
		const int width = MulDiv(dimensions.bmWidth, size, madeForPixels);
		const int height = MulDiv(dimensions.bmHeight, size, madeForPixels);
		// A cover that just arrived fades in; the effect clock draws it again until it is fully there.
		const int opacity = FadeInOpacity(arrivedMs, NowMs(), kCoverFadeMs);
		if (opacity < 255 && !m_warming) {
			m_coversFading = true;
			StartEffectClock();
		}
		// The cover keeps its transparency, so a cover with a see-through background sits on the row colour.
		const BLENDFUNCTION blend = { AC_SRC_OVER, 0, static_cast<BYTE>(opacity), AC_SRC_ALPHA };
		const CRect picture = CoverPictureRect(blockRect, width, height);
		dc.AlphaBlend(picture.left, picture.top, width, height, memory, 0, 0, dimensions.bmWidth, dimensions.bmHeight, blend);
	});
}

void PlaylistView::RenderInfoLines(size_t block, const CRect& blockRect, CDCHandle dc) {
	if (m_infoLinesPicked) {
		RenderPickedInfoLines(block, blockRect, dc);
		return;
	}
	pfc::string8_fastalloc text;
	m_playlists->activeplaylist_item_format_title(m_groups.BlockAt(block).firstItem, nullptr, text, m_blockScript, nullptr, playback_control::display_level_none);

	SelectObjectScope fontScope(dc, static_cast<HGDIOBJ>(GetFont()));
	dc.SetTextColor(GetSysColorHook(colorText));
	dc.SetBkMode(TRANSPARENT);

	const int rowHeight = GetItemHeight();
	const int padding = static_cast<int>(GetColumnSpacing());
	CRect lineRect(blockRect.left + padding, blockRect.top, blockRect.right - padding, blockRect.top + rowHeight);
	const char* line = text.c_str();
	while (lineRect.top < blockRect.bottom) {
		const char* lineEnd = strchr(line, '|');
		const t_size length = lineEnd ? static_cast<t_size>(lineEnd - line) : strlen(line);
		RenderTextParts(std::string(line, length).c_str(), lineRect, TextPainter::Align::Left, false, dc);
		if (!lineEnd) break;
		line = lineEnd + 1;
		lineRect.OffsetRect(0, rowHeight);
	}
}

// Picked lines: a name in a paler colour, and the values lined up after the longest name. A line that gives nothing for
// this cover is left out, so the lines below move up instead of leaving a gap.
// A line with its own pattern shows the first value any track of the cover gives, so a field set on one track only,
// such as a rating, still shows.
void PlaylistView::RenderPickedInfoLines(size_t block, const CRect& blockRect, CDCHandle dc) {
	const size_t item = m_groups.BlockAt(block).firstItem;
	const size_t end = item + m_groups.BlockSize(block);
	pfc::string8_fastalloc text;
	std::vector<std::string> patternParts;
	bool patternFormatted = false;
	struct Shown {
		std::wstring label;
		std::string value;
	};
	std::vector<Shown> shown;
	const auto wide = [](const std::string& utf8) { return std::wstring(pfc::stringcvt::string_os_from_utf8(utf8.c_str()).get_ptr()); };
	for (const InfoLine& line : m_infoLines) {
		std::string value;
		if (line.script.is_valid()) {
			for (size_t track = item; track < end && WithoutColorMarks(value).empty(); ++track) {
				FormatShown(track, line.script, text);
				value = text.c_str();
			}
		} else {
			if (!patternFormatted) {
				m_playlists->activeplaylist_item_format_title(item, nullptr, text, m_blockScript, nullptr, playback_control::display_level_none);
				patternParts = PatternLines(text.c_str());
				patternFormatted = true;
			}
			if (line.patternLine >= 0 && static_cast<size_t>(line.patternLine) < patternParts.size()) value = patternParts[static_cast<size_t>(line.patternLine)];
		}
		if (!WithoutColorMarks(value).empty()) shown.push_back({ wide(line.label), value });
	}

	SelectObjectScope fontScope(dc, static_cast<HGDIOBJ>(GetFont()));
	dc.SetBkMode(TRANSPARENT);
	const COLORREF textColor = GetSysColorHook(colorText);
	const COLORREF labelColor = PaintUtils::BlendColor(textColor, GetSysColorHook(colorBackground), 45);
	int labelWidth = 0;
	for (const Shown& line : shown) {
		if (!line.label.empty()) labelWidth = (std::max)(labelWidth, m_text.Width(dc, line.label));
	}
	const int rowHeight = GetItemHeight();
	const int padding = static_cast<int>(GetColumnSpacing());
	const int valueOffset = labelWidth > 0 ? labelWidth + 2 * padding : 0;
	CRect lineRect(blockRect.left + padding, blockRect.top, blockRect.right - padding, blockRect.top + rowHeight);
	for (const Shown& line : shown) {
		if (lineRect.top >= blockRect.bottom) break;
		CRect valueRect = lineRect;
		if (!line.label.empty()) {
			dc.SetTextColor(labelColor);
			m_text.Draw(dc, line.label, lineRect, TextPainter::Align::Left, true);
			valueRect.left += valueOffset;
		}
		dc.SetTextColor(textColor);
		RenderTextParts(line.value.c_str(), valueRect, TextPainter::Align::Left, false, dc);
		lineRect.OffsetRect(0, rowHeight);
	}
}

// Ctrl with the mouse wheel resizes the album art of every panel, the same setting as on the Preferences page.
// Without Ctrl the wheel scrolls as usual.
LRESULT PlaylistView::OnCoverWheel(UINT, WPARAM wheel, LPARAM, BOOL& handled) {
	const bool ctrl = (GET_KEYSTATE_WPARAM(wheel) & MK_CONTROL) != 0 || GetKeyState(VK_CONTROL) < 0;
	if (!ctrl) {
		handled = FALSE;
		return 0;
	}
	const int notches = GET_WHEEL_DELTA_WPARAM(wheel) / WHEEL_DELTA;
	const int saved = LoadViewSettings().coverSize;
	const int size = ClampCoverSize(saved + notches * 8);
	if (size != saved) ApplyCoverSize(size);
	return 0;
}

// While the columns fill the panel, dragging a track column's divider moves only the border between it
// and the next column on screen, so the right edge stays at the panel's edge. The header's own change
// is refused and both widths are set here. The last column's divider is the panel's edge and does not move.
// A hidden column has no width, so it sits on the divider of the column to its left, and the header hands a drag
// there to the hidden one. The drag is meant for what the user sees.
bool PlaylistView::IsHiddenColumn(size_t column) const {
	if (column == kCoverColumn) return m_ungrouped;
	if (column == kInfoColumn) return m_ungrouped || m_blockLineCount == 0;
	return false;
}

// Where the hidden info column sits right after the cover, a drag of their shared divider is meant for the cover.
bool PlaylistView::InfoFollowsCover() const {
	const std::vector<int> order = GetColumnOrderArray();
	const auto cover = std::find(order.begin(), order.end(), kCoverOrderColumn);
	return cover != order.end() && cover + 1 != order.end() && *(cover + 1) == kInfoOrderColumn;
}

// A drag of the cover's divider, or of the hidden info column's divider on top of it, sets the cover size.
bool PlaylistView::IsCoverDrag(size_t column) const {
	if (m_ungrouped) return false;
	return column == kCoverColumn || (column == kInfoColumn && IsHiddenColumn(kInfoColumn) && InfoFollowsCover());
}

int PlaylistView::CoverSize() const {
	return m_dragCoverSize.value_or(m_settings.coverSize);
}

// The cover column stops at the smallest and the largest cover. While the columns fill the panel, the track columns give
// or take the difference in the same step, so the columns are never wider than the panel. Otherwise the list would show
// a horizontal scroll bar for a moment on every step, and fitting the columns to the panel would hide it again.
void PlaylistView::DragCoverColumn(int width) {
	const int clamped = std::clamp(width, Scaled(CoverColumnWidth(kMinCoverSize)), Scaled(CoverColumnWidth(kMaxCoverSize)));
	if (clamped == static_cast<int>(GetSubItemWidth(kCoverColumn))) return;
	// The header draws once, after every width is set.
	CHeaderCtrl headerCtrl = GetHeaderCtrl();
	headerCtrl.SetRedraw(FALSE);
	{
		pfc::vartoggle_t<bool> fitting(m_fittingColumns, true);
		ResizeColumn(kCoverColumn, static_cast<t_uint32>(clamped), false);
	}
	FitTrackColumns(false);
	headerCtrl.SetRedraw(TRUE);
	headerCtrl.Invalidate();
	const int size = CoverSizeForColumnWidth(WidthAt96DpiOf(clamped));
	if (size != CoverSize()) {
		m_dragCoverSize = size;
		// This lays the view out again, which the new widths need as well.
		ResizeBlocks(CurrentTopRow());
	} else {
		OnColumnsChanged();
	}
	// Windows paints only when no input is waiting, so while the mouse keeps moving the list would not be drawn until
	// the hand slows down. Each step is drawn at once, as libPPUI's own scrolling does (MoveViewOriginNoClip).
	RedrawWindow(nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
}

PlaylistView::TopRow PlaylistView::CurrentTopRow() const {
	const size_t count = GetItemCount();
	if (count == 0) return { 0, 0 };
	const int viewTop = GetViewOrigin().y;
	const size_t row = (std::min)(IndexFromPointAbs(viewTop), count - 1);
	return { row, GetItemOffsetAbs(row) - viewTop };
}

// Only the blocks' last rows change height with the cover. The rest of the list's layout is kept, unlike ReloadData,
// which forgets every height and would let the view jump and the scroll bar come and go while it lays the rows out again.
// Every last row is measured, so the rows above the view have their true heights, and the row that was at the top of
// the view goes back there.
void PlaylistView::ResizeBlocks(TopRow top) {
	const size_t count = GetItemCount();
	if (m_ungrouped || count == 0 || count != m_groups.ItemCount()) {
		OnViewAreaChanged();
		return;
	}
	pfc::bit_array_bittable lastRows(count);
	for (size_t block = 0; block < m_groups.BlockCount(); ++block) {
		lastRows.set(m_groups.BlockAt(block).firstItem + m_groups.BlockSize(block) - 1, true);
	}
	ReloadItems(lastRows);
	ForgetWarmRows();
	const size_t row = (std::min)(top.row, count - 1);
	const int into = std::clamp(-top.offset, 0, (std::max)(0, GetItemHeightCached(row) - 1));
	OnViewAreaChanged(CPoint(GetViewOrigin().x, GetItemOffsetAbs(row) + into));
}

// Dragging the cover column's divider sets the cover size, as in the Default UI playlist. The size is set when
// the drag ends, because each new size reads every cover again. The column snaps to the cover,
// so a width outside the allowed cover sizes springs back to the nearest one.
void PlaylistView::ApplyCoverColumnWidth() {
	const int width = WidthAt96DpiOf(GetSubItemWidth(kCoverColumn));
	const int size = CoverSizeForColumnWidth(width);
	if (size == m_settings.coverSize && width == CoverColumnWidth(size)) return;
	ApplyCoverSize(size);
}
