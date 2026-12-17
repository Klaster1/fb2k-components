#include "stdafx.h"

#include "view/playlist_view_internal.h"

// How much of the lifted column covers what is under it, out of 255.
constexpr BYTE kLiftedColumnOpacity = 180;

// While columns move, each column of a row is drawn where its column is drawn (ColumnOffset), the lifted one last,
// see-through, on a slightly darker strip with an edge on each side, so it reads as picked up. Where it came from
// stays empty.
void PlaylistView::RenderItemText(t_size item, const CRect& itemRect, const CRect& updateRect, CDCHandle dc, bool allowColors) {
	if (!ColumnsMoving()) {
		__super::RenderItemText(item, itemRect, updateRect, dc, allowColors);
		return;
	}
	SelectObjectScope fontScope(dc, GetFont());
	const std::optional<size_t> lifted = LiftedColumn();
	const auto drawColumn = [&](size_t column, int left) {
		const CRect rect(left, itemRect.top, left + static_cast<int>(GetSubItemWidth(column)), itemRect.bottom);
		CRect update;
		if (rect.Width() <= 0 || !update.IntersectRect(rect, updateRect)) return;
		DCStateScope scope(dc);
		if (dc.IntersectClipRect(rect) == NULLREGION) return;
		if (!lifted || column != *lifted) {
			RenderSubItemText(item, column, rect, update, dc, allowColors);
			return;
		}
		DrawSeeThrough(dc, update, kLiftedColumnOpacity, [&](CDCHandle target) {
			// BlendColor's percentage is the share of its second colour.
			const COLORREF fill = target.GetBkColor();
			const COLORREF text = GetSysColorHook(colorText);
			target.FillSolidRect(rect, PaintUtils::BlendColor(fill, text, 6));
			const COLORREF edge = PaintUtils::BlendColor(fill, text, 30);
			target.FillSolidRect(rect.left, rect.top, 1, rect.Height(), edge);
			target.FillSolidRect(rect.right - 1, rect.top, 1, rect.Height(), edge);
			RenderSubItemText(item, column, rect, update, target, allowColors);
		});
	};
	int x = itemRect.left;
	int liftedPlace = x;
	for (const int column : GetColumnOrderArray()) {
		if (lifted && static_cast<size_t>(column) == *lifted) liftedPlace = x;
		else drawColumn(static_cast<size_t>(column), x + ColumnOffset(static_cast<size_t>(column)));
		x += static_cast<int>(GetSubItemWidth(static_cast<size_t>(column)));
	}
	if (lifted) drawColumn(*lifted, liftedPlace + ColumnOffset(*lifted));
}

// The covers and their text move with their columns as the rows do (RenderItemText).
void PlaylistView::RenderGroupOverlay(size_t baseItem, const CRect& groupWhole, const CRect& updateRect, CDCHandle dc) {
	if (!ColumnsMoving()) {
		__super::RenderGroupOverlay(baseItem, groupWhole, updateRect, dc);
		return;
	}
	const std::optional<size_t> lifted = LiftedColumn();
	const auto drawColumn = [&](size_t column, int left) {
		const CRect rect(left, groupWhole.top, left + static_cast<int>(GetSubItemWidth(column)), groupWhole.bottom);
		CRect update;
		if (rect.Width() <= 0 || !update.IntersectRect(rect, updateRect)) return;
		DCStateScope scope(dc);
		if (dc.IntersectClipRect(rect) == NULLREGION) return;
		if (lifted && column == *lifted) {
			DrawSeeThrough(dc, update, kLiftedColumnOpacity, [&](CDCHandle target) { RenderGroupOverlayColumn(baseItem, column, rect, update, target); });
		} else {
			RenderGroupOverlayColumn(baseItem, column, rect, update, dc);
		}
	};
	int x = groupWhole.left;
	int liftedPlace = x;
	for (const int column : GetColumnOrderArray()) {
		if (lifted && static_cast<size_t>(column) == *lifted) liftedPlace = x;
		else drawColumn(static_cast<size_t>(column), x + ColumnOffset(static_cast<size_t>(column)));
		x += static_cast<int>(GetSubItemWidth(static_cast<size_t>(column)));
	}
	if (lifted) drawColumn(*lifted, liftedPlace + ColumnOffset(*lifted));
}

// The list shows a tooltip over text that does not fit. The Duration cell of the playing track changes
// every second, and a tooltip would freeze its old text over the cell, so that cell gets none.
bool PlaylistView::GetTooltipData(CPoint pointAbs, pfc::string_base& text, CRect& rect, CFontHandle& font) const {
	size_t item = 0;
	size_t subItem = 0;
	if (GetItemAtPointAbsEx(pointAbs, item, subItem) && IsPlayingDurationCell(item, subItem)) return false;
	if (!__super::GetTooltipData(pointAbs, text, rect, font)) return false;
	m_tooltipText = pfc::stringcvt::string_wide_from_utf8(text.c_str()).get_ptr();
	return true;
}

// With DirectWrite the header's own title text is cleared, and each title is drawn after Windows has drawn the item's
// background, hover and sort arrow, so titles go through the same painter as the rest of the panel and show colour
// emoji. The list control keeps its own copy of every title (GetColumnText) and never reads the header's text back.
// With GDI the header writes its own titles. Under Wine the drawing over the item does not happen, and cleared
// titles stayed blank.
void PlaylistView::ClearHeaderTitles() {
	CHeaderCtrl header = GetHeaderCtrl();
	const bool painterDraws = UseDirectWrite();
	const int count = header.GetItemCount();
	for (int index = 0; index < count; ++index) {
		pfc::string8 title;
		if (!painterDraws && static_cast<size_t>(index) < GetColumnCount()) GetColumnText(static_cast<size_t>(index), title);
		const pfc::stringcvt::string_os_from_utf8 wide(title);
		HDITEM item = {};
		item.mask = HDI_TEXT;
		item.pszText = const_cast<LPWSTR>(wide.get_ptr());
		header.SetItem(index, &item);
	}
}

LRESULT PlaylistView::OnChildCustomDraw(int, LPNMHDR header, BOOL& handled) {
	const bool fromHeader = IsHeaderEnabled() && header->hwndFrom == GetHeaderCtrl().m_hWnd;
	// A fading sort arrow is drawn over the header with GDI too.
	if (fromHeader && (UseDirectWrite() || m_sortArrowFadeStart)) return DrawHeaderItem(*reinterpret_cast<NMCUSTOMDRAW*>(header));
	// With GDI the header and the tooltip draw their text themselves (ClearHeaderTitles).
	if (!UseDirectWrite()) {
		handled = FALSE;
		return 0;
	}
	wchar_t className[32] = {};
	if (GetClassNameW(header->hwndFrom, className, 32) && wcscmp(className, TOOLTIPS_CLASSW) == 0) {
		return DrawTooltip(*reinterpret_cast<NMTTCUSTOMDRAW*>(header));
	}
	handled = FALSE;
	return 0;
}

LRESULT PlaylistView::DrawHeaderItem(NMCUSTOMDRAW& draw) {
	switch (draw.dwDrawStage) {
	case CDDS_PREPAINT:
		return CDRF_NOTIFYITEMDRAW;
	case CDDS_ITEMPREPAINT:
		// With GDI the header writes its titles, in the colour libPPUI's dark mode sets here when the panel does not take
		// over this notice. While a sort arrow fades the panel does, so it sets that colour itself.
		if (!UseDirectWrite()) ::SetTextColor(draw.hdc, HeaderTitleColor());
		return CDRF_NOTIFYPOSTPAINT;
	case CDDS_ITEMPOSTPAINT: {
		const size_t column = static_cast<size_t>(draw.dwItemSpec);
		if (column >= GetColumnCount()) return CDRF_DODEFAULT;
		if (UseDirectWrite()) DrawHeaderTitle(CDCHandle(draw.hdc), column, draw.rc);
		DrawFadingSortArrow(CDCHandle(draw.hdc), column, draw.rc);
		return CDRF_DODEFAULT;
	}
	default:
		return CDRF_DODEFAULT;
	}
}

// The colour the header itself would use: the dark scheme's (as libPPUI's dark mode sets it), else the theme's.
COLORREF PlaylistView::HeaderTitleColor() const {
	COLORREF color = GetSysColor(COLOR_BTNTEXT);
	if (GetDarkMode()) {
		color = 0xdedede;
	} else if (HTHEME theme = OpenThemeData(GetHeaderCtrl(), L"Header")) {
		GetThemeColor(theme, HP_HEADERITEM, HIS_NORMAL, TMT_TEXTCOLOR, &color);
		CloseThemeData(theme);
	}
	return color;
}

void PlaylistView::DrawHeaderTitle(CDCHandle dc, size_t column, const CRect& itemRect) {
	pfc::string8 title;
	GetColumnText(column, title);
	if (title.is_empty()) return;
	CHeaderCtrl header = GetHeaderCtrl();
	DCStateScope state(dc);
	dc.SelectFont(header.GetFont());
	dc.SetTextColor(HeaderTitleColor());
	dc.SetBkMode(TRANSPARENT);
	// Windows puts a header title three edge widths in from each side.
	const int margin = 3 * GetSystemMetrics(SM_CXEDGE);
	CRect textRect(itemRect);
	textRect.DeflateRect(margin, 0);
	const pfc::stringcvt::string_os_from_utf8 wide(title);
	m_text.Draw(dc, View(wide), textRect, AlignOfColumnFormat(GetColumnFormat(column)), true);
}

// While columns move, the header window is painted here in full, each title where its column is drawn: the header
// control itself only knows the columns' places. Its custom draw notice cannot do this, because the header paints
// over whatever that draws. The items are drawn with the header's own theme (dark or light), through a buffer.
void PlaylistView::PaintMovingHeader(HWND window) {
	CHeaderCtrl header = window;
	CPaintDC paint(window);
	CRect client;
	header.GetClientRect(client);
	CMemoryDC buffer(paint.m_hDC, client);
	CDCHandle dc(buffer.m_hDC);
	const HTHEME theme = OpenThemeData(header, L"Header");
	const auto drawItem = [&](size_t column, int left, int state) {
		CRect rect;
		if (!header.GetItemRect(static_cast<int>(column), rect) || rect.Width() <= 0) return;
		rect.MoveToX(left);
		const auto draw = [&](CDCHandle target) {
			if (theme) {
				DrawThemeBackground(theme, target, HP_HEADERITEM, state, rect, nullptr);
			} else {
				target.FillSolidRect(rect, GetSysColor(COLOR_BTNFACE));
				target.DrawEdge(rect, state == HIS_PRESSED ? EDGE_SUNKEN : EDGE_RAISED, BF_RECT);
			}
			DrawHeaderTitle(target, column, rect);
		};
		// The lifted title is see-through, as its column below.
		if (state == HIS_PRESSED) DrawSeeThrough(dc, rect, kLiftedColumnOpacity, draw);
		else draw(dc);
	};
	// Right of the last column the header shows an empty item.
	if (theme) DrawThemeBackground(theme, dc, HP_HEADERITEM, HIS_NORMAL, client, nullptr);
	else dc.FillSolidRect(client, GetSysColor(COLOR_BTNFACE));
	const std::optional<size_t> lifted = LiftedColumn();
	for (const int column : GetColumnOrderArray()) {
		if (lifted && static_cast<size_t>(column) == *lifted) continue;
		CRect rect;
		header.GetItemRect(column, rect);
		drawItem(static_cast<size_t>(column), rect.left + ColumnOffset(static_cast<size_t>(column)), HIS_NORMAL);
	}
	if (lifted) {
		CRect rect;
		header.GetItemRect(static_cast<int>(*lifted), rect);
		drawItem(*lifted, rect.left + ColumnOffset(*lifted), HIS_PRESSED);
	}
	if (theme) CloseThemeData(theme);
}

// The tooltip draws itself as usual. Then its text area is covered with its own background again and the text is
// drawn through the painter, in the tooltip's own colours, so it matches the cell it repeats.
LRESULT PlaylistView::DrawTooltip(NMTTCUSTOMDRAW& draw) {
	switch (draw.nmcd.dwDrawStage) {
	case CDDS_PREPAINT:
		return CDRF_NOTIFYPOSTPAINT;
	case CDDS_POSTPAINT: {
		if (m_tooltipText.empty()) return CDRF_DODEFAULT;
		CWindow tooltip(draw.nmcd.hdr.hwndFrom);
		CRect textRect;
		tooltip.GetWindowRect(textRect);
		tooltip.SendMessage(TTM_ADJUSTRECT, FALSE, reinterpret_cast<LPARAM>(&textRect));
		tooltip.ScreenToClient(textRect);
		CRect client;
		tooltip.GetClientRect(client);

		CDCHandle dc(draw.nmcd.hdc);
		DCStateScope state(dc);
		COLORREF color = static_cast<COLORREF>(tooltip.SendMessage(TTM_GETTIPTEXTCOLOR));
		if (HTHEME theme = OpenThemeData(tooltip, L"Tooltip")) {
			DrawThemeBackground(theme, dc, TTP_STANDARD, TTSS_NORMAL, client, textRect);
			GetThemeColor(theme, TTP_STANDARD, TTSS_NORMAL, TMT_TEXTCOLOR, &color);
			CloseThemeData(theme);
		} else {
			dc.FillSolidRect(textRect, static_cast<COLORREF>(tooltip.SendMessage(TTM_GETTIPBKCOLOR)));
		}
		dc.SelectFont(reinterpret_cast<HFONT>(tooltip.SendMessage(WM_GETFONT)));
		dc.SetTextColor(color);
		dc.SetBkMode(TRANSPARENT);
		m_text.Draw(dc, m_tooltipText, textRect, TextPainter::Align::Left, false);
		return CDRF_DODEFAULT;
	}
	default:
		return CDRF_DODEFAULT;
	}
}

// The list control knows one group level. An album is that group. Blocks inside an album
// are laid out here: the last row of a block is made taller to hold the cover and the gap.
PlaylistView::groupID_t PlaylistView::GetItemGroup(t_size item) const {
	// Group 0 everywhere draws no headers at all.
	if (m_ungrouped || item >= m_groups.ItemCount()) return 0;
	return m_groups.AlbumIndexOf(item) + 1;
}

bool PlaylistView::GetGroupHeaderText2(size_t baseItem, pfc::string_base& out) const {
	if (baseItem >= m_groups.ItemCount()) return false;
	out = WithoutColorMarks(m_groups.AlbumAt(m_groups.AlbumIndexOf(baseItem)).key).c_str();
	return true;
}

// The list control spaces rows by the font height plus a fixed margin. The setting adds to that margin.
int PlaylistView::GetItemHeight() const {
	return __super::GetItemHeight() + Scaled(m_settings.rowPadding);
}

int PlaylistView::GetGroupHeaderHeight() const {
	const int textHeight = m_settings.customHeaderFont && m_headerFont
		? static_cast<int>(GetFontHeight(m_headerFont)) + Scaled(4)
		: __super::GetGroupHeaderHeight();
	return textHeight + Scaled(kBlockGap);
}

HFONT PlaylistView::HeaderFont() const {
	return m_settings.customHeaderFont && m_headerFont ? static_cast<HFONT>(m_headerFont) : static_cast<HFONT>(GetGroupHeaderFont());
}

// Drawn here in place of the list control's own header text, because that one always uses the list control's header font.
void PlaylistView::RenderGroupHeaderText2(size_t baseItem, const CRect& headerRect, const CRect&, CDCHandle dc) {
	if (baseItem >= m_groups.ItemCount()) return;
	const std::string& label = m_groups.AlbumAt(m_groups.AlbumIndexOf(baseItem)).key;
	CRect textRect = headerRect;
	textRect.top += Scaled(kBlockGap);
	textRect = GetItemTextRect(textRect);
	SelectObjectScope fontScope(dc, HeaderFont());
	dc.SetTextColor(HeaderTextColor());

	// The summary sits at the right end in the track font. The album name and its rule stop before it.
	const pfc::stringcvt::string_os_from_utf8 summary(ShowsHeaderSummary(m_settings.showTrackSummary, m_settings.trackSummaryPlace) ? AlbumSummary(baseItem).c_str() : "");
	if (summary.length() > 0) {
		SelectObjectScope summaryFont(dc, static_cast<HFONT>(GetFont()));
		const int summaryWidth = m_text.Width(dc, View(summary));
		// The header spans every column, which can run past the window. The summary stays in sight.
		CRect client;
		GetClientRect(client);
		CRect summaryRect = textRect;
		summaryRect.right = (std::min)(textRect.right, client.right - Scaled(8));
		summaryRect.left = (std::max)(textRect.left, summaryRect.right - summaryWidth);
		m_text.Draw(dc, View(summary), summaryRect, TextPainter::Align::Right, false);
		textRect.right = summaryRect.left - Scaled(12);
	}
	RenderLeftText(label.c_str(), textRect, dc);
	pfc::stringcvt::string_os_from_utf8 text(WithoutColorMarks(label).c_str());
	const int textWidth = m_text.Width(dc, View(text));
	const int ruleGap = textRect.Height() / 2;
	if (textWidth + ruleGap < textRect.Width()) {
		const int y = textRect.CenterPoint().y;
		const COLORREF ruleColor = PaintUtils::BlendColor(HeaderTextColor(), GetSysColorHook(colorBackground), 25);
		PaintUtils::DrawSmoothedLine(dc, CPoint(textRect.left + textWidth + ruleGap, y), CPoint(textRect.right, y), ruleColor, 1.0 * m_dpi.cy / 96.0);
	}
}

// The panel keeps a copy of its picture in memory, the same size as the panel. Each paint draws what Windows marked
// into the copy, one marked rectangle at a time, and copies the result to the screen. The list control alone draws
// the box around everything marked: a scroll step marks a strip at one edge and the pinned parts at the top, and that
// box is the whole panel, every row laid out again on every frame.
// A scroll moves the copy (OnViewOriginChange), never the screen, and the finished frame reaches the screen in one
// copy, so the pinned header and cover never show at a moved place for a frame.
// A region of more rectangles than this is drawn as its box.
constexpr DWORD kMaxPaintRects = 16;

PlaylistView::PaintBuffer::~PaintBuffer() {
	Release();
}

void PlaylistView::PaintBuffer::Release() {
	if (dc && old) dc.SelectBitmap(old);
	old = nullptr;
	if (bitmap) bitmap.DeleteObject();
	if (dc) dc.DeleteDC();
	size = CSize(0, 0);
}

// True when the copy was made new, so all of it is drawn.
bool PlaylistView::PaintBuffer::Fit(HDC screen, CSize clientSize) {
	if (dc && size == clientSize) return false;
	Release();
	dc.CreateCompatibleDC(screen);
	// A DIB section lives in the process's memory. Each text draw copies its box out of the copy and back
	// (TextPainter), and a device bitmap would make each of those a read back from the display driver.
	BITMAPINFO info = {};
	info.bmiHeader.biSize = sizeof(info.bmiHeader);
	info.bmiHeader.biWidth = clientSize.cx;
	info.bmiHeader.biHeight = -clientSize.cy;
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;
	void* bits = nullptr;
	bitmap.Attach(CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0));
	old = dc.SelectBitmap(bitmap);
	size = clientSize;
	return true;
}

namespace {

std::vector<CRect> RegionRects(HRGN region, const CRect& box) {
	const DWORD size = GetRegionData(region, 0, nullptr);
	if (size == 0) return { box };
	std::vector<BYTE> buffer(size);
	auto* data = reinterpret_cast<RGNDATA*>(buffer.data());
	if (GetRegionData(region, size, data) == 0 || data->rdh.nCount == 0 || data->rdh.nCount > kMaxPaintRects) return { box };
	const RECT* rects = reinterpret_cast<const RECT*>(data->Buffer);
	return std::vector<CRect>(rects, rects + data->rdh.nCount);
}

} // namespace

LRESULT PlaylistView::OnPaintFromBuffer(UINT, WPARAM dc, LPARAM, BOOL& handled) {
	handled = FALSE;
	if (dc) return 0;
	CRect client;
	GetClientRect(client);
	if (client.IsRectEmpty()) return 0;
	handled = TRUE;
	CRgn update;
	update.CreateRectRgn(0, 0, 0, 0);
	GetUpdateRgn(update, FALSE);
	const bool wholeScreen = std::exchange(m_blitWholeBuffer, false);
	pfc::vartoggle_t<bool> painting(m_paintingFromBuffer, true);
	CPaintDC paint(m_hWnd);
	CRect box;
	if (m_paintBuffer.Fit(paint.m_hDC, client.Size())) {
		update.SetRectRgn(client.left, client.top, client.right, client.bottom);
	}
	{
		// What a scroll marked shows rows as they were; anything else marked is a change of content.
		CRgn changed;
		changed.CreateRectRgn(0, 0, 0, 0);
		changed.CopyRgn(update);
		if (!m_scrollMarks.IsNull()) {
			changed.CombineRgn(changed, m_scrollMarks, RGN_DIFF);
			m_scrollMarks.SetRectRgn(0, 0, 0, 0);
		}
		ForgetDrawnRows(changed);
	}
	update.GetRgnBox(box);
	CDCHandle buffer(m_paintBuffer.dc);
	for (const CRect& rect : RegionRects(update, box)) RenderBufferRect(rect, buffer);
	if (wholeScreen) {
		CClientDC screen(m_hWnd);
		screen.BitBlt(0, 0, client.Width(), client.Height(), buffer, 0, 0, SRCCOPY);
	} else {
		paint.BitBlt(box.left, box.top, box.Width(), box.Height(), buffer, box.left, box.top, SRCCOPY);
	}
	return 0;
}

// Draws one marked rectangle, without the rows nobody sees. The pinned header is opaque, so under it only the header
// is drawn. In a cover or info column the blocks paint over their rows, so there the rows are left out.
void PlaylistView::RenderBufferRect(const CRect& rect, CDCHandle dc) {
	const auto render = [&](const CRect& part) {
		if (part.IsRectEmpty()) return;
		DCStateScope state(dc);
		dc.IntersectClipRect(part);
		RenderBackground(dc, part);
		RenderRect(part, dc);
	};
	pfc::vartoggle_t<bool> rowsHidden(m_rowsHidden, InBlockColumn(rect));
	if (const std::optional<PinnedHeader> pinned = FindPinnedHeader()) {
		CRect covered;
		if (covered.IntersectRect(rect, pinned->rect) && covered.left == rect.left && covered.right == rect.right) {
			{
				DCStateScope state(dc);
				dc.IntersectClipRect(covered);
				RenderOverlay2(covered, dc);
			}
			render(CRect(rect.left, rect.top, rect.right, covered.top));
			render(CRect(rect.left, covered.bottom, rect.right, rect.bottom));
			return;
		}
	}
	render(rect);
}

// The rectangle lies inside one cover or info column of a grouped list.
bool PlaylistView::InBlockColumn(const CRect& rect) const {
	if (m_ungrouped || GetItemCount() == 0 || GetItemCount() != m_groups.ItemCount()) return false;
	for (size_t column = 0; column < kFirstTrackColumn && column < GetColumnCount(); ++column) {
		const CRect cell = GetSubItemRect(0, column);
		if (rect.left >= cell.left && rect.right <= cell.right) return true;
	}
	return false;
}

// The copy covers every marked pixel, so the erase Windows asks for at the start of the paint is skipped.
LRESULT PlaylistView::OnEraseBeforePaintFromBuffer(UINT, WPARAM, LPARAM, BOOL& handled) {
	handled = m_paintingFromBuffer;
	return FALSE;
}

// The list control asks this before it scrolls. True: it marks the whole panel for drawing instead of moving the
// screen's pixels, and OnViewOriginChange moves the copy and marks only what the move changed.
bool PlaylistView::FixedOverlayPresent() {
	m_scrollMovesBuffer = m_hWnd && (m_settings.pinHeaders || m_animatingWheel);
	return m_scrollMovesBuffer;
}

void PlaylistView::ListHandleResize() noexcept {
	ForgetWarmRows();
	__super::ListHandleResize();
	CRect client;
	GetClientRect(client);
	// A slide sets widths for the old panel width. A scroll bar coming and going during the slide changes only the height.
	if (client.Width() != m_lastClientWidth) FinishColumnWidthSlide();
	FitTrackColumns();
	if (client.Width() != m_lastClientWidth) {
		m_lastClientWidth = client.Width();
		Invalidate();
	}
}

int PlaylistView::ScreenWidth(WidthAt96Dpi width) const {
	return MulDiv(static_cast<int>(width.value + 0.5f), m_dpi.cx, 96);
}

int PlaylistView::WidthAt96DpiOf(int screenWidth) const {
	return MulDiv(screenWidth, 96, m_dpi.cx);
}

WidthAt96Dpi PlaylistView::ColumnWidthAt96Dpi(size_t column) const {
	return { GetColumnWidthF(column) };
}

int PlaylistView::Scaled(int pixelsAt96Dpi) const {
	return MulDiv(pixelsAt96Dpi, m_dpi.cy, 96);
}

int PlaylistView::LabelLinesAbove(size_t item) const {
	const GroupModel::Label* label = m_groups.LabelAt(item);
	return label ? static_cast<int>(label->lineCount) : 0;
}

// Height of the rows a block holds: one per track, one per subgroup label.
int PlaylistView::BlockRowsHeight(size_t block) const {
	return static_cast<int>(m_groups.BlockSize(block) + m_groups.LabelLinesInBlock(block)) * GetItemHeight();
}

int PlaylistView::BlockHeight(size_t block) const {
	const int gap = m_groups.IsLastBlockOfAlbum(block) ? 0 : Scaled(kBlockGap);
	return (std::max)(BlockRowsHeight(block), BlockMinimumHeight(block)) + gap;
}

// Tall enough for the cover and the info lines. A block known to have no album art needs only its info lines.
int PlaylistView::BlockMinimumHeight(size_t block) const {
	const int lines = m_blockLineCount * GetItemHeight();
	if (m_settings.collapseMissingArt && block < m_blockWithoutArt.size() && m_blockWithoutArt[block]) return lines;
	return (std::max)(Scaled(CoverColumnWidth(CoverSize())), lines);
}

// A row grows upward to hold subgroup labels, and the last row of a block grows downward
// to reach the height of the cover and to leave the gap before the next block.
int PlaylistView::GetItemHeight2(size_t item) const {
	if (m_ungrouped || item >= m_groups.ItemCount()) return -1;
	const int rowHeight = GetItemHeight();
	int height = (LabelLinesAbove(item) + 1) * rowHeight;
	const size_t block = m_groups.BlockIndexOf(item);
	const bool lastInBlock = item + 1 == m_groups.BlockAt(block).firstItem + m_groups.BlockSize(block);
	if (lastInBlock) height += BlockHeight(block) - BlockRowsHeight(block);
	// A block's last row always reports its height, even a plain one. Its height changes with the cover size, and the
	// list keeps an updated height of -1 instead of dropping it (ReloadItems), which would break the row offsets.
	return lastInBlock || height > rowHeight ? height : -1;
}

// The labels belong to the row's clickable area. The space below a block's last row does not.
int PlaylistView::GetItemHeight2Content(size_t item, int) const {
	return (LabelLinesAbove(item) + 1) * GetItemHeight();
}

void PlaylistView::RenderItem(t_size item, const CRect& itemRect, const CRect& updateRect, CDCHandle dc) {
	if (m_rowsHidden) return;
	const int labelHeight = item < m_groups.ItemCount() ? LabelLinesAbove(item) * GetItemHeight() : 0;
	if (labelHeight == 0) {
		RenderTrackRow(item, itemRect, updateRect, dc);
		return;
	}
	CRect labelRect = itemRect;
	labelRect.bottom = labelRect.top + labelHeight;
	RenderSubgroupLabels(item, labelRect, dc);

	CRect rowRect = itemRect;
	rowRect.top = labelRect.bottom;
	RenderTrackRow(item, rowRect, updateRect, dc);
}

// As the list control draws a row, except for the selection. The list control draws a selected row in the style of
// Windows' own lists, which frames every row and so puts a dark line between selected rows. Here a selected row is
// filled flat with a pale tint, so a run of selected tracks reads as one block, as in the original.
PlaylistView::RowCache::~RowCache() {
	Release();
}

void PlaylistView::RowCache::Release() {
	if (dc && old) dc.SelectBitmap(old);
	old = nullptr;
	if (bitmap) bitmap.DeleteObject();
	if (dc) dc.DeleteDC();
	rowSize = CSize(0, 0);
	slots.clear();
	slotOfItem.clear();
}

// What a drawn row depends on besides its content: selection, focus and the playing track. Nothing when the row
// changes from frame to frame (a moving column, the playing track's time, a star under the pointer or popping).
std::optional<uint32_t> PlaylistView::RowLook(t_size item) const {
	if (ColumnsMoving() || IsPlayingItem(item)) return std::nullopt;
	if (const std::optional<StarPosition>& hover = m_starHover.Position(); hover && hover->item == item) return std::nullopt;
	if (m_pop && m_pop->item == item) return std::nullopt;
	const bool weHaveFocus = ::GetFocus() == m_hWnd;
	return (IsItemSelected(item) ? 1u : 0u) | (weHaveFocus ? 2u : 0u) | (weHaveFocus && IsItemFocused(item) ? 4u : 0u);
}

void PlaylistView::ForgetDrawnRows() {
	m_rowCache.slots.assign(m_rowCache.slots.size(), RowSlot{});
	m_rowCache.slotOfItem.clear();
}

// Forgets the rows under a changed part of the window. Changes in the cover and info columns leave the rows as they
// were: those columns are drawn over the rows.
void PlaylistView::ForgetDrawnRows(const CRgn& changed) {
	if (m_rowCache.slotOfItem.empty()) return;
	CRect box;
	if (changed.GetRgnBox(box) == NULLREGION) return;
	CRect client;
	GetClientRect(client);
	CRect rows = client;
	if (!m_ungrouped && GetColumnCount() > kFirstTrackColumn) rows.left = GetSubItemRect(0, kFirstTrackColumn).left;
	CRgn trackPart;
	trackPart.CreateRectRgnIndirect(rows);
	if (trackPart.CombineRgn(trackPart, changed, RGN_AND) == NULLREGION) return;
	trackPart.GetRgnBox(box);
	if (box.top <= client.top && box.bottom >= client.bottom) {
		ForgetDrawnRows();
		return;
	}
	for (auto it = m_rowCache.slotOfItem.begin(); it != m_rowCache.slotOfItem.end();) {
		const CRect row = RectAbsToClient(GetItemRectAbs(it->first));
		CRect overlap;
		if (it->first < GetItemCount() && !(overlap.IntersectRect(row, box) && trackPart.RectInRegion(row))) {
			++it;
			continue;
		}
		m_rowCache.slots[it->second] = RowSlot{};
		it = m_rowCache.slotOfItem.erase(it);
	}
}

void PlaylistView::MarkScrolled(HRGN region) {
	if (m_scrollMarks.IsNull()) m_scrollMarks.CreateRectRgn(0, 0, 0, 0);
	m_scrollMarks.CombineRgn(m_scrollMarks, region, RGN_OR);
}

void PlaylistView::MarkScrolled(const CRect& rect) {
	CRgn add;
	add.CreateRectRgnIndirect(rect);
	MarkScrolled(add);
}

// A row seen before is copied from its slot. A new one is drawn into a free slot, then copied.
void PlaylistView::RenderTrackRow(t_size item, const CRect& rowRect, const CRect& updateRect, CDCHandle dc) {
	const std::optional<uint32_t> look = RowLook(item);
	if (!look || rowRect.IsRectEmpty()) {
		DrawTrackRow(item, rowRect, updateRect, dc);
		return;
	}
	RowCache& cache = m_rowCache;
	const CSize rowSize = rowRect.Size();
	if (cache.rowSize != rowSize || !cache.dc) {
		cache.Release();
		CRect client;
		GetClientRect(client);
		const size_t perScreen = static_cast<size_t>(client.Height() / (std::max)(1L, rowSize.cy)) + 2;
		const size_t count = perScreen * 3 + 16;
		CClientDC screen(m_hWnd);
		cache.dc.CreateCompatibleDC(screen);
		BITMAPINFO info = {};
		info.bmiHeader.biSize = sizeof(info.bmiHeader);
		info.bmiHeader.biWidth = rowSize.cx;
		info.bmiHeader.biHeight = -static_cast<LONG>(rowSize.cy * count);
		info.bmiHeader.biPlanes = 1;
		info.bmiHeader.biBitCount = 32;
		info.bmiHeader.biCompression = BI_RGB;
		void* bits = nullptr;
		cache.bitmap.Attach(CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0));
		if (!cache.bitmap) {
			cache.Release();
			DrawTrackRow(item, rowRect, updateRect, dc);
			return;
		}
		cache.old = cache.dc.SelectBitmap(cache.bitmap);
		cache.rowSize = rowSize;
		cache.slots.assign(count, RowSlot{});
	}
	size_t slot = SIZE_MAX;
	if (const auto found = cache.slotOfItem.find(item); found != cache.slotOfItem.end()) slot = found->second;
	const bool hit = slot != SIZE_MAX && cache.slots[slot].look == *look;
	if (!hit) {
		if (slot == SIZE_MAX) {
			slot = 0;
			for (size_t s = 1; s < cache.slots.size(); ++s) {
				if (cache.slots[s].lastUse < cache.slots[slot].lastUse) slot = s;
			}
			if (cache.slots[slot].item != SIZE_MAX) cache.slotOfItem.erase(cache.slots[slot].item);
			cache.slotOfItem[item] = slot;
		}
		cache.slots[slot].item = item;
		cache.slots[slot].look = *look;
		// The slot gets the row as the window would show it: the background, then the whole row.
		CDCHandle slotDC(cache.dc);
		DCStateScope state(slotDC);
		slotDC.SetViewportOrg(-rowRect.left, static_cast<int>(slot) * rowSize.cy - rowRect.top);
		slotDC.IntersectClipRect(rowRect);
		RenderBackground(slotDC, rowRect);
		DrawTrackRow(item, rowRect, rowRect, slotDC);
	}
	cache.slots[slot].lastUse = ++cache.clock;
	dc.BitBlt(rowRect.left, rowRect.top, rowSize.cx, rowSize.cy, cache.dc, 0, static_cast<int>(slot) * rowSize.cy, SRCCOPY);
}

void PlaylistView::DrawTrackRow(t_size item, const CRect& rowRect, const CRect& updateRect, CDCHandle dc) {
	const bool weHaveFocus = ::GetFocus() == m_hWnd;
	const COLORREF fill = IsItemSelected(item) ? SelectionFill(weHaveFocus) : GetSysColorHook(colorBackground);
	CRect selectionRect = rowRect;
	AdjustSelectionRect(item, selectionRect);
	RenderItemBackground(dc, selectionRect, item, fill);
	{
		DCStateScope state(dc);
		dc.SetBkMode(TRANSPARENT);
		dc.SetBkColor(fill);
		dc.SetTextColor(GetSysColorHook(colorText));
		RenderItemText(item, rowRect, updateRect, dc, true);
	}
	if (weHaveFocus && IsItemFocused(item)) PaintUtils::FocusRect2(dc, selectionRect, fill);
}

// A tint of the selection colour (the Default UI colour, or Windows' accent) over the background. The tint is
// stronger on a dark background, where a pale one would hardly show, and weaker while the panel has no focus.
COLORREF PlaylistView::HeaderTextColor() const {
	return m_settings.customHeaderColor ? m_settings.headerColor : GetSysColorHook(colorHighlight);
}

COLORREF PlaylistView::LabelTextColor() const {
	return m_settings.customLabelColor ? m_settings.labelColor : GetSysColorHook(colorHighlight);
}

COLORREF PlaylistView::StarFillColor() const {
	return m_settings.customStarColor ? m_settings.starColor : GetSysColorHook(colorHighlight);
}

COLORREF PlaylistView::SelectionFill(bool focused) const {
	const int percent = GetDarkMode() ? (focused ? 45 : 30) : (focused ? 22 : 13);
	return PaintUtils::BlendColor(GetSysColorHook(colorBackground), GetSysColorHook(colorSelection), percent);
}

// Labels sit over the track columns. The outermost subgroup level gets a rule to its right, as in the original.
void PlaylistView::RenderSubgroupLabels(size_t item, const CRect& labelRect, CDCHandle dc) {
	const GroupModel::Label* label = m_groups.LabelAt(item);
	if (!label) return;
	DCStateScope state(dc);
	dc.FillSolidRect(labelRect, GetSysColorHook(colorBackground));
	SelectObjectScope fontScope(dc, static_cast<HGDIOBJ>(GetFont()));
	dc.SetTextColor(LabelTextColor());
	dc.SetBkMode(TRANSPARENT);

	const int rowHeight = GetItemHeight();
	const int padding = static_cast<int>(GetColumnSpacing());
	CRect client;
	GetClientRect(client);
	// The labels go over the widest run of track columns side by side, clear of the cover and info columns wherever
	// the user put them. With those at one end, that is all the track columns.
	const std::vector<int> order = GetColumnOrderArray();
	std::vector<int> widths;
	for (const int column : order) widths.push_back(static_cast<int>(GetSubItemWidth(static_cast<size_t>(column))));
	const std::optional<std::pair<size_t, size_t>> run = WidestTrackRun(order, widths);
	if (!run) return;
	const int left = GetSubItemRect(item, static_cast<size_t>(order[run->first])).left;
	const int right = GetSubItemRect(item, static_cast<size_t>(order[run->second])).right;
	CRect lineRect(left + padding, labelRect.top, right - padding, labelRect.top + rowHeight);
	pfc::string8_fastalloc text;
	for (size_t level = label->firstLevel; level < m_subgroupScripts.size(); ++level) {
		if (!m_groups.IsLevelShown(item, level)) continue;
		FormatShown(item, m_subgroupScripts[level], text);
		if (text.is_empty()) continue;

		// The section's tracks and length sit at the right end, as the album's do on the header.
		// The label and its rule stop before them. The right end stays in sight when the columns run past the window.
		CRect textRect = lineRect;
		const bool showSummary = ShowsLabelSummary(m_settings.showTrackSummary, m_settings.trackSummaryPlace) && IsLabelSummaryShown(level);
		const pfc::stringcvt::string_os_from_utf8 summary(showSummary ? SectionSummary(item, level).c_str() : "");
		if (summary.length() > 0) {
			const int summaryWidth = m_text.Width(dc, View(summary));
			CRect summaryRect = lineRect;
			summaryRect.right = (std::min)(lineRect.right, client.right - Scaled(8));
			summaryRect.left = (std::max)(lineRect.left, summaryRect.right - summaryWidth);
			m_text.Draw(dc, View(summary), summaryRect, TextPainter::Align::Right, false);
			textRect.right = summaryRect.left - Scaled(12);
		}

		RenderLeftText(text, textRect, dc);
		pfc::stringcvt::string_os_from_utf8 wide(WithoutColorMarks(text.c_str()).c_str());
		const int ruleGap = rowHeight / 2;
		const int textWidth = level == 0 ? m_text.Width(dc, View(wide)) : 0;
		if (level == 0 && textWidth + ruleGap < textRect.Width()) {
			const int y = textRect.CenterPoint().y;
			const COLORREF ruleColor = PaintUtils::BlendColor(LabelTextColor(), GetSysColorHook(colorBackground), 25);
			PaintUtils::DrawSmoothedLine(dc, CPoint(textRect.left + textWidth + ruleGap, y), CPoint(textRect.right, y), ruleColor, 1.0 * m_dpi.cy / 96.0);
		}
		lineRect.OffsetRect(0, rowHeight);
	}
}

void PlaylistView::RenderGroupOverlayColumn(size_t baseItem, size_t subItem, const CRect& albumColumnRect, const CRect& updateRect, CDCHandle dc) {
	if (subItem >= kFirstTrackColumn || baseItem >= m_groups.ItemCount()) return;

	const size_t album = m_groups.AlbumIndexOf(baseItem);
	int top = albumColumnRect.top;
	for (size_t block = m_groups.AlbumAt(album).firstBlock; block < m_groups.AlbumBlockEnd(album); ++block) {
		const CRect blockRect(albumColumnRect.left, top, albumColumnRect.right, top + BlockHeight(block));
		top = blockRect.bottom;
		if (blockRect.bottom <= updateRect.top) continue;
		if (blockRect.top >= updateRect.bottom) break;

		dc.FillSolidRect(blockRect, GetSysColorHook(colorBackground));
		const CRect contentRect = CoverBlockContentRect(block, blockRect);
		if (subItem == kCoverColumn) {
			RenderCover(block, contentRect, dc);
		} else {
			RenderInfoLines(block, contentRect, dc);
		}
	}
}

// The group at the top of the view, when its own header has scrolled out above.
std::optional<PlaylistView::PinnedHeader> PlaylistView::FindPinnedHeader() const {
	const size_t count = m_groups.ItemCount();
	if (!m_settings.pinHeaders || count == 0 || GetItemCount() != count) return std::nullopt;
	const CRect visible = GetVisibleRectAbs();
	const size_t album = m_groups.AlbumIndexOf((std::min)(IndexFromPointAbs(visible.top), count - 1));
	const size_t first = m_groups.AlbumAt(album).firstItem;
	CRect header;
	if (!GetGroupHeaderRectAbs2(first, header) || header.top >= visible.top) return std::nullopt;
	int bottom = visible.top + header.Height();
	CRect nextHeader;
	if (album + 1 < m_groups.AlbumCount() && GetGroupHeaderRectAbs2(m_groups.AlbumAt(album + 1).firstItem, nextHeader)) {
		bottom = (std::min)(bottom, static_cast<int>(nextHeader.top));
	}
	if (bottom <= visible.top) return std::nullopt;
	const CRect pinned(header.left, bottom - header.Height(), header.right, bottom);
	return PinnedHeader{ first, RectAbsToClient(pinned) };
}

bool PlaylistView::IsOnPinnedHeader(CPoint clientPoint) const {
	const std::optional<PinnedHeader> pinned = FindPinnedHeader();
	return pinned && clientPoint.y >= GetClientRectHook().top && clientPoint.y < pinned->rect.bottom;
}

// Drawn over the rows after them, as the list control draws its drop marks.
void PlaylistView::RenderOverlay2(const CRect& updateRect, CDCHandle dc) {
	// Rows drawn ahead need no pinned header or drop line, and the drop line keeps where it was last drawn.
	if (m_warming) return;
	if (const std::optional<PinnedHeader> pinned = FindPinnedHeader()) {
		const CRect client = GetClientRectHook();
		CRect band(client.left, (std::max)(pinned->rect.top, client.top), client.right, pinned->rect.bottom);
		CRect area;
		if (area.IntersectRect(band, updateRect)) {
			DCStateScope state(dc);
			dc.IntersectClipRect(band);
			dc.FillSolidRect(band, GetSysColorHook(colorBackground));
			RenderGroupHeader2(pinned->firstItem, pinned->rect, area, dc);
			// A faint line under the band shows that rows pass beneath it.
			const COLORREF line = PaintUtils::BlendColor(GetSysColorHook(colorText), GetSysColorHook(colorBackground), 15);
			dc.FillSolidRect(CRect(band.left, band.bottom - 1, band.right, band.bottom), line);
		}
	}
	// The drop line goes where DropLineOffsetAbs puts it: the list control's own is clipped away and drawn there instead.
	const size_t mark = GetDropMark();
	const bool line = mark != SIZE_MAX && !IsDropMarkInside();
	const std::optional<int> lineAbs = line ? std::optional<int>(DropLineOffsetAbs(mark)) : std::nullopt;
	if (lineAbs != m_dropLineDrawnAbs) {
		// The list control repaints only around its own line when the place changes or the drag ends.
		if (m_dropLineDrawnAbs) InvalidateRect(DropMarkerRect(*m_dropLineDrawnAbs - GetViewOffset().y));
		if (lineAbs) InvalidateRect(DropMarkerRect(*lineAbs - GetViewOffset().y));
		m_dropLineDrawnAbs = lineAbs;
	}
	{
		DCStateScope state(dc);
		if (line) dc.ExcludeClipRect(DropMarkerUpdateRect(mark, false));
		__super::RenderOverlay2(updateRect, dc);
	}
	if (lineAbs) RenderDropMarkerByOffset2(*lineAbs - GetViewOffset().y, dc);
}

// Draws the text part by part. Bracketed parts take a colour halfway to the background, as the original did for titles
// such as "Song (Remastered 2012)". foobar2000's < > marks take the text a step towards the background or towards the
// highlight colour, as the Default UI playlist does. Text that does not fit starts at the left and ends in an ellipsis.
void PlaylistView::RenderTextParts(const char* text, const CRect& textRect, TextPainter::Align align, bool dimBrackets, CDCHandle dc) {
	const bool marks = HasColorMarks(text);
	if (!marks && !(dimBrackets && HasBracket(text))) {
		const pfc::stringcvt::string_os_from_utf8 wide(text);
		m_text.Draw(dc, View(wide), textRect, align, true);
		return;
	}
	DCStateScope state(dc);
	dc.SetBkMode(TRANSPARENT);
	const COLORREF plain = dc.GetTextColor();
	const COLORREF background = GetSysColorHook(colorBackground);
	// Header and label text is in the highlight colour already, so there the bright steps go towards the track text colour.
	const COLORREF highlight = plain == GetSysColorHook(colorHighlight) ? GetSysColorHook(colorText) : GetSysColorHook(colorHighlight);
	struct Drawn {
		std::wstring text;
		COLORREF color;
		int width;
	};
	std::vector<Drawn> parts;
	int total = 0;
	for (const TextPart& part : SplitTextParts(text, dimBrackets)) {
		// Steps measured on the Default UI's playlist in 2.26: about a fifth of the way to the background per dim step;
		// the brightest step is the highlight colour.
		COLORREF color = plain;
		if (part.shade < 0) color = PaintUtils::BlendColor(plain, background, -22 * part.shade);
		if (part.shade > 0) color = PaintUtils::BlendColor(plain, highlight, 100 * part.shade / kMarkSteps);
		if (part.dim) color = PaintUtils::BlendColor(color, background, 50);
		std::wstring wide = pfc::stringcvt::string_os_from_utf8(part.text.c_str()).get_ptr();
		const int width = m_text.Width(dc, wide);
		total += width;
		parts.push_back({ std::move(wide), color, width });
	}
	int x = textRect.left;
	if (total <= textRect.Width()) {
		if (align == TextPainter::Align::Right) x = textRect.right - total;
		if (align == TextPainter::Align::Center) x = textRect.left + (textRect.Width() - total) / 2;
	}
	for (const Drawn& part : parts) {
		if (x >= textRect.right) break;
		CRect partRect(x, textRect.top, textRect.right, textRect.bottom);
		const bool fits = x + part.width <= textRect.right;
		dc.SetTextColor(part.color);
		m_text.Draw(dc, part.text, partRect, TextPainter::Align::Left, !fits);
		if (!fits) break;
		x += part.width;
	}
}

// Header and label text, with bracketed parts dimmed as in the track cells when that setting is on.
void PlaylistView::RenderLeftText(const char* text, const CRect& textRect, CDCHandle dc) {
	RenderTextParts(text, textRect, TextPainter::Align::Left, m_settings.dimBrackets, dc);
}

void PlaylistView::RenderSubItemText(t_size item, t_size subItem, const CRect& subItemRect, const CRect& updateRect, CDCHandle dc, bool allowColors) {
	// The playing track is drawn in bold, so it stands out even when the Playing column is hidden.
	// The list control selects its own font for each row, so the bold font goes in here, per cell.
	if (IsLikeColumn(subItem)) {
		RenderLikeCell(item, subItem, subItemRect, dc);
		return;
	}
	if (!IsRatingColumn(subItem)) {
		const bool bold = m_settings.boldPlaying && m_playingFont && IsPlayingItem(item);
		SelectObjectScope fontScope(dc, bold ? static_cast<HGDIOBJ>(static_cast<HFONT>(m_playingFont)) : static_cast<HGDIOBJ>(dc.GetCurrentFont()));
		// The pause sign (U+23F8) is missing from common fonts, so it is drawn as two bars in the text colour.
		pfc::string8 text;
		if (FormatCellText(item, subItem, text) && strcmp(text.c_str(), "⏸") == 0) {
			const int barHeight = GetItemHeight() / 2;
			const int barWidth = (std::max)(2, barHeight / 4);
			const int gap = barWidth;
			const int top = subItemRect.top + (GetItemHeight() - barHeight) / 2;
			const int left = subItemRect.left + (subItemRect.Width() - (2 * barWidth + gap)) / 2;
			dc.FillSolidRect(CRect(left, top, left + barWidth, top + barHeight), dc.GetTextColor());
			dc.FillSolidRect(CRect(left + barWidth + gap, top, left + 2 * barWidth + gap, top + barHeight), dc.GetTextColor());
			return;
		}
		// Every track cell is a plain text cell (GetCellType is not overridden), drawn here as the list control would,
		// so its text goes through the same painter as the rest of the panel. Brackets are dimmed in left-aligned cells only.
		const bool leftAligned = (GetColumnFormat(subItem) & HDF_JUSTIFYMASK) == HDF_LEFT;
		RenderTextParts(text.c_str(), GetItemTextRectHook(item, subItem, subItemRect), AlignOfColumnFormat(GetColumnFormat(subItem)), m_settings.dimBrackets && leftAligned, dc);
		return;
	}
	const int savedRating = RatingOf(item, subItem);
	const int rating = m_starHover.ShownRating(item, subItem, savedRating);
	const int slot = StarSlotWidth();
	UpdateStarFont();
	DCStateScope state(dc);
	if (m_starFontIsIcons) dc.SelectFont(m_starFont);
	dc.SetBkMode(TRANSPARENT);
	dc.IntersectClipRect(subItemRect);
	const int left = subItemRect.left + RatingGapWidth(slot, static_cast<int>(GetColumnSpacing()));
	CRect starRect(left, subItemRect.top, left + slot, subItemRect.top + GetItemHeight());
	// Filled stars take the star colour and empty ones fade toward the background, so a rating reads at a glance.
	// While the pointer previews a rating the filled stars are paler, as in the Windows rating control,
	// so the preview does not look saved until the click.
	const COLORREF background = GetSysColorHook(colorBackground);
	const COLORREF filled = rating != savedRating ? PaintUtils::BlendColor(StarFillColor(), background, 45) : StarFillColor();
	const COLORREF empty = PaintUtils::BlendColor(dc.GetTextColor(), background, 55);
	const wchar_t* const filledGlyph = m_starFontIsIcons ? L"\xE735" : L"\x2605";
	const wchar_t* const emptyGlyph = m_starFontIsIcons ? L"\xE734" : L"\x2606";
	for (int star = 1; star <= kMaxRating; ++star) {
		dc.SetTextColor(star <= rating ? filled : empty);
		DrawScaled(dc, starRect, PopScaleOf(item, subItem, star), [&] {
			dc.DrawText(star <= rating ? filledGlyph : emptyGlyph, 1, starRect, DT_NOPREFIX | DT_SINGLELINE | DT_VCENTER | DT_CENTER);
		});
		starRect.OffsetRect(slot, 0);
	}
}
