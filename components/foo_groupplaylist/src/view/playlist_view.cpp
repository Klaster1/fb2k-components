#include "stdafx.h"

#include "view/playlist_view_internal.h"

namespace {

constexpr unsigned kPlaylistCallbacks =
	playlist_callback_single::flag_on_items_added |
	playlist_callback_single::flag_on_items_reordered |
	playlist_callback_single::flag_on_items_removing |
	playlist_callback_single::flag_on_items_removed |
	playlist_callback_single::flag_on_items_selection_change |
	playlist_callback_single::flag_on_item_focus_change |
	playlist_callback_single::flag_on_items_modified |
	playlist_callback_single::flag_on_items_modified_fromplayback |
	playlist_callback_single::flag_on_items_replaced |
	playlist_callback_single::flag_on_item_ensure_visible |
	playlist_callback_single::flag_on_playlist_switch;

constexpr unsigned kPlaybackCallbacks =
	play_callback::flag_on_playback_new_track |
	play_callback::flag_on_playback_stop |
	play_callback::flag_on_playback_pause |
	play_callback::flag_on_playback_time |
	play_callback::flag_on_playback_seek;

} // namespace

// Both callback bases start with no events. Events are on only while the window exists,
// so no callback has to check for a missing window.
PlaylistView::PlaylistView()
	: playlist_callback_single_impl_base(0), play_callback_impl_base(0),
	  m_columnDefs(SavedColumnDefs()),
	  m_presets(LoadGroupPresets()),
	  m_covers([this] {
		  if (!m_hWnd) return;
		  Invalidate();
		  if (!m_coverLoadsPosted) m_coverLoadsPosted = PostMessage(kCoverLoadsMessage) != FALSE;
	  }) {
	LiveViews().push_back(this);
	if (!SelectPresetByName(kDefaultGroupPresetName)) SelectPreset(0);
}

PlaylistView::~PlaylistView() {
	auto& views = LiveViews();
	views.erase(std::remove(views.begin(), views.end(), this), views.end());
}

void PlaylistView::AttachToPlaylist() {
	SetPlaylistStyle();
	// HDS_BUTTONS makes the header report clicks, which sort the playlist (OnColumnHeaderClick).
	InitializeHeaderCtrl(HDS_FULLDRAG | (m_settings.dragColumns ? HDS_DRAGDROP : 0) | HDS_BUTTONS);
	SetWindowSubclass(GetHeaderCtrl(), HeaderProc, 0, reinterpret_cast<DWORD_PTR>(this));
	UpdateHeaderLayout();
	RebuildColumns();
	set_callback_flags(kPlaylistCallbacks);
	play_callback_reregister(kPlaybackCallbacks);
	ApplyPlaylistPreset();
	EnterPlaylistColumns();
	OnPlaylistContentChanged();
	RestoreScrollPosition();
}

// The time shown on the playing track changes every second.
void PlaylistView::RefreshPlayingRow() {
	t_size playlist = 0;
	t_size item = 0;
	if (!m_hWnd || !m_playlists->get_playing_item_location(&playlist, &item)) return;
	if (playlist == m_playlists->get_active_playlist() && item < GetItemCount()) UpdateItem(item);
}

bool PlaylistView::IsPlayingDurationCell(size_t item, size_t subItem) const {
	return subItem < m_listColumns.size() && m_listColumns[subItem].kind == ColumnKind::Duration && IsPlayingItem(item);
}

// A click on the Duration cell of the playing track switches between time played and time left.
// The click still goes on to the list control, so it also selects the row as usual.
LRESULT PlaylistView::OnDurationButtonDown(UINT, WPARAM, LPARAM position, BOOL& handled) {
	handled = FALSE;
	size_t item = 0;
	size_t subItem = 0;
	if (!GetItemAtPointAbsEx(PointClientToAbs(CPoint(position)), item, subItem)) return 0;
	if (!IsPlayingDurationCell(item, subItem)) return 0;
	SetDurationCountsDown(!GetDurationCountsDown());
	UpdateItem(item);
	return 0;
}

// A double click on an album header plays the album from its first track.
void PlaylistView::ExecuteDefaultActionGroup(t_size base, t_size count) {
	if (count > 0) m_playlists->activeplaylist_execute_default_action(base);
}

// Rows moved, so the star preview may point at another track. A tag change moves no rows and keeps
// the preview, so a click that is still pausing it stays paused when the new rating arrives.
void PlaylistView::OnRowsMoved() {
	m_starHover.MoveTo(std::nullopt);
	// The playlist changed after any column move, so Ctrl+Z undoes the playlist again.
	m_columnUndo.clear();
	m_columnRedo.clear();
	OnPlaylistContentChanged();
}

void PlaylistView::OnPlaylistContentChanged() {
	m_groupFocus = SIZE_MAX;
	RebuildGroups();
	ReloadData();
	ForgetWarmRows();
}

void PlaylistView::OnDestroy() {
	// The timing threads send frames to this window, so they stop before the window goes away.
	StopSmoothScroll();
	m_columnClock.Stop();
	m_effectClock.Stop();
	CloseInfoLinesPopupOf(this);
	SaveScrollPosition();
	LeavePlaylistColumns();
	ClaimEditContext(false);
	ClaimSelection(false);
	set_callback_flags(0);
	play_callback_reregister(0);
	SetMsgHandled(FALSE);
}

LRESULT PlaylistView::OnFocusChange(UINT message, WPARAM, LPARAM, BOOL& handled) {
	ClaimEditContext(message == WM_SETFOCUS);
	ClaimSelection(message == WM_SETFOCUS);
	handled = FALSE;
	return 0;
}

// The Edit menu and its shortcuts (Undo, Select all, Copy, Paste) act on the edit context
// of the focused panel. Without a context they stay disabled.
void PlaylistView::ClaimEditContext(bool claim) {
	auto manager = ui_edit_context_manager::get();
	if (m_editContext) {
		manager->unset_context(*m_editContext);
		m_editContext.reset();
	}
	if (claim) m_editContext = manager->set_context_active_playlist();
}

// The shared selection, as the SDK asks of a window with selectable items: taken with the focus, set to track
// the playlist selection, and let go with the focus (ui.h, ui_selection_holder).
void PlaylistView::ClaimSelection(bool claim) {
	m_selectionHolder.release();
	if (!claim) return;
	m_selectionHolder = ui_selection_manager::get()->acquire();
	m_selectionHolder->set_playlist_selection_tracking();
}

// User-defined keyboard shortcuts take priority over the built-in keys, as in the default playlist view.
LRESULT PlaylistView::OnShortcutKey(UINT, WPARAM key, LPARAM, BOOL& handled) {
	// Before the keyboard shortcuts, where Ctrl+Z is the playlist's undo.
	if (RunColumnUndoKey(key)) return 0;
	handled = (keyboard_shortcut_manager::get()->on_keydown_auto_playlist(key) || RunEditKey(key) || RunPageKey(key) || RunRefreshKey(key)) ? TRUE : FALSE;
	return 0;
}

// F5 reads every cover again, as other playlist views do, for covers added or changed on disk.
// A user who bound F5 to a command in Preferences > Keyboard Shortcuts keeps it: those run first.
bool PlaylistView::RunRefreshKey(WPARAM key) {
	if (key != VK_F5 || GetHotkeyModifierFlags() != 0) return false;
	ReloadAllCovers();
	return true;
}

// Page Up and Page Down move the focus by one window height in pixels.
// The base class moves by "rows that fit in the window", which assumes every row has the same
// height. Blocks make most rows taller, so that jumps several screens at once.
bool PlaylistView::RunPageKey(WPARAM key) {
	if (key != VK_PRIOR && key != VK_NEXT) return false;
	const t_size count = GetItemCount();
	if (count == 0) return true;

	t_size current = GetGroupFocus2();
	if (current == SIZE_MAX) current = GetFocusItem();
	if (current >= count) current = 0;

	const bool down = key == VK_NEXT;
	const int targetY = GetItemOffsetAbs(current) + (down ? GetVisibleHeight() : -GetVisibleHeight());
	t_size target = targetY <= 0 ? 0 : (std::min)(IndexFromPointAbs(targetY), count - 1);
	if (target == current) {
		if (down && current + 1 < count) ++target;
		if (!down && current > 0) --target;
	}
	MoveFocusWithModifiers(target);
	return true;
}

// Same rules as the base class uses for arrow keys: Ctrl moves the focus only,
// Shift extends the selection from its anchor, no modifier selects the one row.
void PlaylistView::MoveFocusWithModifiers(t_size index) {
	if (IsKeyPressed(VK_CONTROL)) {
		SetFocusItem(index);
	} else if (IsKeyPressed(VK_SHIFT)) {
		t_size anchor = m_selectionStart;
		if (anchor == SIZE_MAX) anchor = GetFocusItem();
		if (anchor == SIZE_MAX) anchor = index;
		const t_size first = (std::min)(anchor, index);
		SetSelection(pfc::bit_array_true(), pfc::bit_array_range(first, (std::max)(anchor, index) + 1 - first));
		SetFocusItem(index);
		m_selectionStart = anchor;
	} else {
		SetFocusItem(index);
		SetSelection(pfc::bit_array_true(), pfc::bit_array_one(index));
	}
}

// foobar2000 binds no shortcut to undo, copy, cut, or paste by default. A playlist view handles these keys itself.
bool PlaylistView::RunEditKey(WPARAM key) {
	if (GetHotkeyModifierFlags() != MOD_CONTROL) return false;
	switch (key) {
	case 'Z': m_playlists->activeplaylist_undo_restore(); return true;
	case 'Y': m_playlists->activeplaylist_redo_restore(); return true;
	case 'C': CopySelection(); return true;
	case 'X': CopySelection(); RequestRemoveSelection(); return true;
	case 'V': PasteClipboard(); return true;
	default: return false;
	}
}

void PlaylistView::CopySelection() {
	metadb_handle_list items;
	m_playlists->activeplaylist_get_selected_items(items);
	if (items.get_count() == 0) return;
	OleSetClipboard(ole_interaction::get()->create_dataobject(items).get_ptr());
}

// Pastes tracks that foobar2000 put on the clipboard. Files copied in Explorer are not handled yet.
void PlaylistView::PasteClipboard() {
	pfc::com_ptr_t<IDataObject> clipboard;
	if (FAILED(OleGetClipboard(clipboard.receive_ptr()))) return;
	metadb_handle_list items;
	if (FAILED(ole_interaction::get()->parse_dataobject_immediate(clipboard, items)) || items.get_count() == 0) return;
	const t_size insertAt = GetPasteTarget();
	m_playlists->activeplaylist_undo_backup();
	m_playlists->activeplaylist_clear_selection();
	m_playlists->activeplaylist_insert_items(insertAt, items, pfc::bit_array_true());
}

t_size PlaylistView::GetItemCount() const {
	return m_playlists->activeplaylist_get_item_count();
}

// Without the colour marks: the list control finds typed text, sizes columns and shows tooltips with this.
bool PlaylistView::GetSubItemText(t_size item, t_size subItem, pfc::string_base& out) const {
	if (!FormatCellText(item, subItem, out)) return false;
	if (HasColorMarks(out.c_str())) out = WithoutColorMarks(out.c_str()).c_str();
	return true;
}

bool PlaylistView::FormatCellText(t_size item, t_size subItem, pfc::string_base& out) const {
	if (subItem >= m_listColumns.size() || m_listColumns[subItem].script.is_empty()) return false;
	const ListColumn& column = m_listColumns[subItem];
	const bool countsDown = column.kind == ColumnKind::Duration && column.countdownScript.is_valid() && GetDurationCountsDown();
	m_playlists->activeplaylist_item_format_title(item, nullptr, out, countsDown ? column.countdownScript : column.script, nullptr, playback_control::display_level_all);
	return true;
}

t_size PlaylistView::GetFocusItem() const {
	if (m_groupFocus != SIZE_MAX) return SIZE_MAX;
	return m_playlists->activeplaylist_get_focus_item();
}

// The playlist sends no focus callback when its focus item stays the same,
// so the row is repainted here to show the focus mark again after a header had it.
void PlaylistView::SetFocusItem(t_size index) {
	ClearGroupFocus();
	m_selectionStart = index;
	m_playlists->activeplaylist_set_focus_item(index);
	if (index < GetItemCount()) UpdateItem(index);
}

void PlaylistView::SetGroupFocusByItem(t_size item) {
	const t_size rowFocus = GetFocusItem();
	ClearGroupFocus();
	m_groupFocus = item;
	if (rowFocus < GetItemCount()) UpdateItem(rowFocus);
	UpdateGroupHeader2(item);
	EnsureHeaderVisible2(item);
	OnFocusChangedGroup2(item);
}

size_t PlaylistView::GetGroupFocus2() const {
	return m_groupFocus < GetItemCount() ? m_groupFocus : SIZE_MAX;
}

void PlaylistView::ClearGroupFocus() {
	const size_t previous = m_groupFocus;
	m_groupFocus = SIZE_MAX;
	if (previous < GetItemCount()) UpdateGroupHeader2(previous);
}

bool PlaylistView::IsItemSelected(t_size index) const {
	return m_playlists->activeplaylist_is_item_selected(index);
}

void PlaylistView::SetSelection(pfc::bit_array const& affected, pfc::bit_array const& status) {
	m_playlists->activeplaylist_set_selection(affected, status);
}

void PlaylistView::ExecuteDefaultAction(t_size index) {
	m_playlists->activeplaylist_execute_default_action(index);
}

// Any change of order this view did not make itself (a drag, another sort, added or removed tracks)
// ends the order of the header click. Ctrl+Z arrives as a playlist switch (on_playlist_switch).
void PlaylistView::on_items_added(t_size, metadb_handle_list_cref, const bit_array&) {
	if (!m_sorting) ForgetHeaderSort();
	OnRowsMoved();
}

void PlaylistView::on_items_reordered(const t_size*, t_size) {
	if (!m_sorting) ForgetHeaderSort();
	OnRowsMoved();
}

// The row at the top of the view, while the rows are still those it was measured in.
void PlaylistView::on_items_removing(const bit_array&, t_size oldCount, t_size) {
	m_topBeforeRemoval.reset();
	if (!m_hWnd || oldCount == 0 || oldCount != GetItemCount()) return;
	m_topBeforeRemoval = CurrentTopRow();
}

void PlaylistView::on_items_removed(const bit_array& removed, t_size oldCount, t_size) {
	if (!m_sorting) ForgetHeaderSort();
	OnRowsMoved();
	if (const std::optional<TopRow> before = std::exchange(m_topBeforeRemoval, std::nullopt)) KeepTopRow(*before, removed, oldCount);
}

// After rows were removed the view keeps what was in it: the row that was at the top stays where it was.
// When that row went too, the first remaining row after it comes to the top with its album header, or the top of the
// playlist when nothing after it remains. Without this the list control only clamps the old position. A library viewer
// that narrows its playlist to an album removes the other tracks and moves neither the focus nor the view, so the
// album was shown from its end, often past it.
void PlaylistView::KeepTopRow(const TopRow& before, const bit_array& removed, size_t oldCount) {
	if (!m_hWnd || GetItemCount() == 0) return;
	size_t removedBefore = 0;
	for (size_t row = 0; row < before.row && row < oldCount; ++row) if (removed[row]) ++removedBefore;
	if (!removed[before.row]) {
		const size_t row = before.row - removedBefore;
		MoveViewOrigin(CPoint(GetViewOrigin().x, GetItemOffsetAbs(row) - before.offset));
		return;
	}
	size_t next = before.row;
	while (next < oldCount && removed[next]) {
		++removedBefore;
		++next;
	}
	if (next >= oldCount) {
		MoveViewOrigin(CPoint(GetViewOrigin().x, 0));
		return;
	}
	const size_t row = next - removedBefore;
	int top = GetItemOffsetAbs(row);
	if (row == 0 || GetItemGroup(row) != GetItemGroup(row - 1)) top -= GetGroupHeaderHeight();
	MoveViewOrigin(CPoint(GetViewOrigin().x, top));
}

void PlaylistView::on_items_selection_change(const bit_array& affected, const bit_array& state) {
	UpdateItems(affected);
	OnSelectionChanged(affected, state);
}

void PlaylistView::on_item_focus_change(t_size from, t_size to) {
	ClearGroupFocus();
	const t_size count = GetItemCount();
	if (from < count) UpdateItem(from);
	if (to < count) {
		UpdateItem(to);
		EnsureItemVisible(to);
	}
	OnFocusChanged(from, to);
}

// A tag edit can change an album name, which moves group boundaries.
void PlaylistView::on_items_modified(const bit_array&) {
	OnPlaylistContentChanged();
}

void PlaylistView::on_items_modified_fromplayback(const bit_array& mask, play_control::t_display_level) {
	ReloadItems(mask);
	ForgetWarmRows();
}

void PlaylistView::on_items_replaced(const bit_array&, const pfc::list_base_const_t<playlist_callback::t_on_items_replaced_entry>&) {
	OnPlaylistContentChanged();
}

void PlaylistView::on_item_ensure_visible(t_size index) {
	EnsureItemVisible(index);
}

// The view still shows the old playlist's rows here, so its scroll position is saved first.
// Undo and redo also arrive here, and they end the order of a header click as well.
void PlaylistView::on_playlist_switch() {
	ForgetHeaderSort();
	SaveScrollPosition();
	LeavePlaylistColumns();
	m_selectionStart = SIZE_MAX;
	ApplyPlaylistPreset();
	EnterPlaylistColumns();
	OnRowsMoved();
	RestoreScrollPosition();
}
