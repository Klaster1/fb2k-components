#include "stdafx.h"

#include "view/playlist_view_internal.h"

namespace {

// Makes %bitrate% read as missing. Used only for block keys: tracks of one release differ in
// bitrate, and the original does not split a block on it.
class OmitBitrateHook : public titleformat_hook {
public:
	bool process_field(titleformat_text_out*, const char* name, t_size nameLength, bool& found) override {
		if (pfc::stricmp_ascii_ex(name, nameLength, "bitrate", SIZE_MAX) != 0) return false;
		found = false;
		return true;
	}
	bool process_function(titleformat_text_out*, const char*, t_size, titleformat_hook_function_params*, bool&) override {
		return false;
	}
};

int CountInfoLines(const char* pattern) {
	int lines = 1;
	for (const char* walk = pattern; *walk; ++walk) {
		if (*walk == '|') ++lines;
	}
	return lines;
}

// "12 tracks · 48:31". The length is left out when no track knows its length.
std::string TrackSummary(size_t tracks, double seconds) {
	std::string text = TrackCount(tracks);
	if (seconds > 0) {
		text += " · ";
		text += pfc::format_time(static_cast<t_int64>(seconds + 0.5)).c_str();
	}
	return text;
}

} // namespace

void PlaylistView::ChoosePreset(size_t index) {
	if (index >= m_presets.size()) return;
	SelectPreset(index);
	RememberPlaylistGrouping(m_presets[index].name);
	if (m_headerSort.SortedByColumn(ActivePlaylistGuid())) SortByActivePreset();
}

void PlaylistView::ChooseUngrouped() {
	SetUngrouped();
	RememberPlaylistGrouping(kUngroupedPresetMark);
}

// The playlist property holds the preset name, or kUngroupedPresetMark for "None".
void PlaylistView::SetPlaylistPreset(t_size playlist, const std::string& name) {
	pfc::array_t<t_uint8> data;
	data.set_data_fromptr(reinterpret_cast<const t_uint8*>(name.data()), name.size());
	playlist_manager_v2::get()->playlist_set_property(playlist, guid_playlist_preset, data);
}

void PlaylistView::RememberPlaylistGrouping(const std::string& name) {
	if (!m_settings.presetPerPlaylist) return;
	const t_size playlist = m_playlists->get_active_playlist();
	if (playlist == pfc_infinite) return;
	SetPlaylistPreset(playlist, name);
}

// A playlist that had a preset chosen for it shows that preset. Other playlists keep the panel's preset.
void PlaylistView::ApplyPlaylistPreset() {
	if (!m_settings.presetPerPlaylist) return;
	const t_size playlist = m_playlists->get_active_playlist();
	if (playlist == pfc_infinite) return;
	pfc::array_t<t_uint8> data;
	if (!playlist_manager_v2::get()->playlist_get_property(playlist, guid_playlist_preset, data)) return;
	const std::string name(reinterpret_cast<const char*>(data.get_ptr()), data.get_size());
	if (name == kUngroupedPresetMark) {
		SetUngrouped();
		return;
	}
	const std::optional<size_t> index = FindPresetByName(m_presets, name);
	if (index && (*index != m_activePreset || m_ungrouped)) SelectPreset(*index);
}

void PlaylistView::SortByActivePreset() {
	ForgetHeaderSort();
	SortPlaylist(m_presets[m_activePreset].sortPattern.c_str(), false);
}

void PlaylistView::SelectPreset(size_t index) {
	if (index >= m_presets.size()) return;
	CaptureColumnWidths();
	m_activePreset = index;
	m_ungrouped = false;
	const GroupPreset& preset = m_presets[index];
	auto compiler = titleformat_compiler::get();
	compiler->compile_safe(m_albumScript, WithColorMarks(preset.headerPattern).c_str());
	compiler->compile_safe(m_blockScript, WithColorMarks(preset.coverPattern).c_str());
	m_subgroupScripts.clear();
	for (const std::string& pattern : preset.subgroupPatterns) {
		titleformat_object::ptr script;
		compiler->compile_safe(script, WithColorMarks(pattern).c_str());
		m_subgroupScripts.push_back(script);
	}
	LoadInfoLines();
	if (m_hWnd) {
		ShowGroupingColumns();
		OnPlaylistContentChanged();
	}
}

void PlaylistView::SetUngrouped() {
	if (m_ungrouped) return;
	CaptureColumnWidths();
	m_ungrouped = true;
	if (m_hWnd) {
		ShowGroupingColumns();
		OnPlaylistContentChanged();
	}
}

// The cover column shows when there are groups. The info column also needs a preset with cover text.
void PlaylistView::ShowGroupingColumns() {
	const bool coverShown = GetSubItemWidth(kCoverColumn) > 0;
	if (coverShown == m_ungrouped) {
		if (coverShown) m_layout.coverWidth = ColumnWidthAt96Dpi(kCoverColumn);
		ResizeColumn(kCoverColumn, m_ungrouped ? 0 : ScreenWidth(m_layout.coverWidth));
	}
	ShowInfoColumn(!m_ungrouped && m_blockLineCount > 0);
	FitTrackColumns();
}

void PlaylistView::ShowInfoColumn(bool show) {
	const bool shown = GetSubItemWidth(kInfoColumn) > 0;
	if (show == shown) return;
	if (shown) m_layout.infoWidth = ColumnWidthAt96Dpi(kInfoColumn);
	ResizeColumn(kInfoColumn, show ? ScreenWidth(m_layout.infoWidth) : 0);
}

bool PlaylistView::SelectPresetByName(const char* name) {
	const std::optional<size_t> index = FindPresetByName(m_presets, name);
	if (index) SelectPreset(*index);
	return index.has_value();
}

void PlaylistView::ApplyGroupPresets(const std::vector<GroupPreset>& presets, const std::vector<std::pair<std::string, std::string>>& renames) {
	SaveGroupPresets(presets);
	SaveInfoLineChoices(ListsAfterPresetChange(LoadInfoLineChoices(), presets, renames));
	SaveHiddenLabelSummaries(ListsAfterPresetChange(LoadHiddenLabelSummaries(), presets, renames));
	for (PlaylistView* view : LiveViews()) view->OnGroupPresetsChanged(renames);
}

void PlaylistView::SetPresetInfoLines(const std::string& presetName, const std::optional<std::vector<std::string>>& lines) {
	PresetLists choices = LoadInfoLineChoices();
	SetListOfPreset(choices, presetName, lines);
	ApplyInfoLineChoices(choices);
}

void PlaylistView::ApplyInfoLineChoices(const PresetLists& choices) {
	SaveInfoLineChoices(choices);
	for (PlaylistView* view : LiveViews()) view->OnInfoLinesChanged();
}

std::optional<size_t> PlaylistView::LabelSummaryLevelAt(CPoint clientPoint) const {
	if (m_ungrouped || !ShowsLabelSummary(m_settings.showTrackSummary, m_settings.trackSummaryPlace)) return std::nullopt;
	// A label behind the pinned header is out of sight; a right-click there is on the header.
	if (IsOnPinnedHeader(clientPoint)) return std::nullopt;
	size_t item = 0;
	return LabelLevelAtPoint(clientPoint, item);
}

// A line is matched by its pattern, so the choice stays with the label when the preset's labels are reordered.
bool PlaylistView::IsLabelSummaryShown(size_t level) const {
	const std::vector<std::string>& patterns = m_presets[m_activePreset].subgroupPatterns;
	if (level >= patterns.size()) return true;
	return std::find(m_hiddenLabelSummaries.begin(), m_hiddenLabelSummaries.end(), patterns[level]) == m_hiddenLabelSummaries.end();
}

void PlaylistView::ToggleLabelSummary(size_t level) {
	const GroupPreset& preset = m_presets[m_activePreset];
	if (level >= preset.subgroupPatterns.size()) return;
	std::vector<std::string> hidden = m_hiddenLabelSummaries;
	const auto found = std::find(hidden.begin(), hidden.end(), preset.subgroupPatterns[level]);
	if (found == hidden.end()) hidden.push_back(preset.subgroupPatterns[level]);
	else hidden.erase(found);
	PresetLists lists = LoadHiddenLabelSummaries();
	SetListOfPreset(lists, preset.name, hidden.empty() ? std::nullopt : std::optional<std::vector<std::string>>(hidden));
	ApplyHiddenLabelSummaries(lists);
}

void PlaylistView::ApplyHiddenLabelSummaries(const PresetLists& lists) {
	SaveHiddenLabelSummaries(lists);
	for (PlaylistView* view : LiveViews()) {
		if (view->m_presets.empty() || view->m_activePreset >= view->m_presets.size()) continue;
		view->LoadInfoLines();
		if (view->m_hWnd) view->Invalidate();
	}
}

// The lines beside the covers: those picked in the info popup for the active preset, or else its cover pattern's text.
// Also the label lines that show no tracks and length.
void PlaylistView::LoadInfoLines() {
	m_infoLines.clear();
	const GroupPreset& preset = m_presets[m_activePreset];
	m_hiddenLabelSummaries = ListOfPreset(LoadHiddenLabelSummaries(), preset.name).value_or(std::vector<std::string>());
	const std::optional<std::vector<std::string>> picked = ListOfPreset(LoadInfoLineChoices(), preset.name);
	m_infoLinesPicked = picked.has_value();
	if (!picked) {
		m_blockLineCount = preset.showCoverText ? CountInfoLines(preset.coverPattern.c_str()) : 0;
		return;
	}
	const std::vector<std::string> patternLines = PatternLines(preset.coverPattern);
	auto compiler = titleformat_compiler::get();
	for (const std::string& entry : *picked) {
		InfoLine line;
		if (const InfoItem* item = InfoItemOfEntry(entry)) {
			if (item->labelled) line.label = Tr(item->name);
			compiler->compile_safe(line.script, item->pattern);
		} else {
			// A line taken out of the cover pattern since is left out.
			const auto at = std::find(patternLines.begin(), patternLines.end(), entry);
			if (at == patternLines.end()) continue;
			// On its own, so it does not take the place of another line when one before it gives nothing (WholePatternOf).
			if (const std::optional<std::string> whole = WholePatternOf(entry)) compiler->compile_safe(line.script, WithColorMarks(*whole).c_str());
			else line.patternLine = static_cast<int>(at - patternLines.begin());
		}
		m_infoLines.push_back(std::move(line));
	}
	m_blockLineCount = static_cast<int>(m_infoLines.size());
}

// Only the blocks' heights and the info column change, so the row at the top of the view stays there.
void PlaylistView::OnInfoLinesChanged() {
	if (m_presets.empty() || m_activePreset >= m_presets.size()) return;
	const int before = m_blockLineCount;
	LoadInfoLines();
	if (!m_hWnd || m_ungrouped) return;
	const TopRow top = CurrentTopRow();
	ShowInfoColumn(m_blockLineCount > 0);
	FitTrackColumns();
	if (m_blockLineCount != before) ResizeBlocks(top);
	Invalidate();
}

std::string PlaylistView::InfoValue(size_t block, const std::string& entry) const {
	if (m_ungrouped || block >= m_groups.BlockCount() || m_activePreset >= m_presets.size()) return {};
	const size_t item = m_groups.BlockAt(block).firstItem;
	pfc::string8_fastalloc text;
	if (const InfoItem* infoItem = InfoItemOfEntry(entry)) {
		titleformat_object::ptr script;
		titleformat_compiler::get()->compile_safe(script, infoItem->pattern);
		m_playlists->activeplaylist_item_format_title(item, nullptr, text, script, nullptr, playback_control::display_level_none);
		return text.c_str();
	}
	const std::vector<std::string> lines = PatternLines(m_presets[m_activePreset].coverPattern);
	const auto at = std::find(lines.begin(), lines.end(), entry);
	if (at == lines.end()) return {};
	// As the panel draws it (LoadInfoLines): on its own when it can stand alone, else by its place in the cover text.
	if (const std::optional<std::string> whole = WholePatternOf(entry)) {
		titleformat_object::ptr script;
		titleformat_compiler::get()->compile_safe(script, WithColorMarks(*whole).c_str());
		// The first value any track of the cover gives, as RenderPickedInfoLines draws it.
		const size_t end = item + m_groups.BlockSize(block);
		std::string value;
		for (size_t track = item; track < end && WithoutColorMarks(value).empty(); ++track) {
			m_playlists->activeplaylist_item_format_title(track, nullptr, text, script, nullptr, playback_control::display_level_none);
			value = text.c_str();
		}
		return value;
	}
	m_playlists->activeplaylist_item_format_title(item, nullptr, text, m_blockScript, nullptr, playback_control::display_level_none);
	const std::vector<std::string> parts = PatternLines(text.c_str());
	const size_t index = static_cast<size_t>(at - lines.begin());
	return index < parts.size() ? parts[index] : std::string();
}

// A panel keeps its preset through a rename. A panel whose preset was deleted shows the first preset.
void PlaylistView::OnGroupPresetsChanged(const std::vector<std::pair<std::string, std::string>>& renames) {
	std::string activeName = m_presets[m_activePreset].name;
	for (const auto& rename : renames) {
		if (SamePresetName(activeName, rename.first)) {
			activeName = rename.second;
			break;
		}
	}
	m_presets = LoadGroupPresets();
	if (!SelectPresetByName(activeName.c_str())) SelectPreset(0);
}

// Formats a pattern the panel shows. Text of colour marks alone reads as empty: it shows nothing, so it is no label.
void PlaylistView::FormatShown(size_t item, const titleformat_object::ptr& script, pfc::string_base& out, titleformat_hook* hook) const {
	m_playlists->activeplaylist_item_format_title(item, hook, out, script, nullptr, playback_control::display_level_none);
	if (HasColorMarks(out.c_str()) && WithoutColorMarks(out.c_str()).empty()) out.reset();
}

// Keys ignore playback state, so starting or stopping a track never moves a boundary.
void PlaylistView::RebuildGroups() {
	const t_size count = m_playlists->activeplaylist_get_item_count();
	std::vector<std::string> albumKeys(count), blockKeys(count);
	OmitBitrateHook omitBitrate;
	pfc::string8_fastalloc formatted;
	// Without groups every key is empty: one group, one block, no labels. Nothing is formatted.
	for (t_size item = 0; item < count && !m_ungrouped; ++item) {
		FormatShown(item, m_albumScript, formatted);
		albumKeys[item] = formatted.c_str();
		FormatShown(item, m_blockScript, formatted, &omitBitrate);
		blockKeys[item] = formatted.c_str();
	}
	std::vector<GroupModel::Keys> subgroupTexts(m_ungrouped ? 0 : m_subgroupScripts.size(), GroupModel::Keys(count));
	for (size_t level = 0; level < subgroupTexts.size(); ++level) {
		for (t_size item = 0; item < count; ++item) {
			FormatShown(item, m_subgroupScripts[level], formatted);
			subgroupTexts[level][item] = formatted.c_str();
		}
	}
	m_groups.Rebuild(albumKeys, blockKeys, subgroupTexts, m_presets[m_activePreset].hideUniformLabels);
	UpdateBlocksWithoutArt();

	metadb_handle_list tracks;
	m_playlists->activeplaylist_get_all_items(tracks);
	m_albumSeconds.assign(m_groups.AlbumCount(), 0.0);
	m_secondsBefore.assign(m_groups.ItemCount() + 1, 0.0);
	for (t_size item = 0; item < m_groups.ItemCount(); ++item) {
		const double length = item < tracks.get_count() ? tracks[item]->get_length() : 0;
		m_secondsBefore[item + 1] = m_secondsBefore[item] + (length > 0 ? length : 0);
		if (length > 0) m_albumSeconds[m_groups.AlbumIndexOf(item)] += length;
	}
}

// Tracks and length of the section a label line opens, such as one disc of an album.
// Shown even when the section holds every track under the header: in the artist presets the header is
// the artist and the label is the album, and every album shows its own count.
std::string PlaylistView::SectionSummary(size_t item, size_t level) const {
	const auto [first, end] = SectionRangeOf(item, level);
	if (end >= m_secondsBefore.size()) return {};
	return TrackSummary(end - first, m_secondsBefore[end] - m_secondsBefore[first]);
}

// Tracks and total length of the album that starts at baseItem, as "12 tracks · 48:31".
std::string PlaylistView::AlbumSummary(size_t baseItem) const {
	if (baseItem >= m_groups.ItemCount()) return {};
	const size_t album = m_groups.AlbumIndexOf(baseItem);
	const size_t first = m_groups.AlbumAt(album).firstItem;
	const size_t end = album + 1 < m_groups.AlbumCount() ? m_groups.AlbumAt(album + 1).firstItem : m_groups.ItemCount();
	return TrackSummary(end - first, album < m_albumSeconds.size() ? m_albumSeconds[album] : 0);
}

bool PlaylistView::IsPlayingItem(size_t item) const {
	t_size playlist = 0;
	t_size index = 0;
	return m_playlists->get_playing_item_location(&playlist, &index) && playlist == m_playlists->get_active_playlist() && index == item;
}

// A double click on a cover plays the tracks under that cover from the first one. In the album presets
// that is the album. In the artist presets the header is the artist and each cover is one album.
LRESULT PlaylistView::OnCoverDoubleClick(UINT, WPARAM, LPARAM position, BOOL& handled) {
	const CPoint point(position);
	const std::optional<size_t> block = CoverBlockAt(point);
	if (!block) {
		// Empty space in the cover column plays nothing, and the list control would play the track row beside it.
		handled = CoverColumnBlockAt(point) ? TRUE : FALSE;
		return 0;
	}
	// The cover's tracks are selected first, as a double click on an album header selects the album.
	m_playlists->activeplaylist_execute_default_action(SelectCoverBlock(*block));
	return 0;
}

std::pair<size_t, size_t> PlaylistView::AlbumRangeOf(size_t item) const {
	const size_t album = m_groups.AlbumIndexOf(item);
	const size_t first = m_groups.AlbumAt(album).firstItem;
	const size_t end = album + 1 < m_groups.AlbumCount() ? m_groups.AlbumAt(album + 1).firstItem : m_groups.ItemCount();
	return { first, end };
}

// The section at a label level that holds item. A section starts at a label row that shows that level
// or an outer one, runs to the next such row, and never leaves its cover block. A block without such
// rows is one section.
std::pair<size_t, size_t> PlaylistView::SectionRangeOf(size_t item, size_t level) const {
	const size_t block = m_groups.BlockIndexOf(item);
	const size_t blockFirst = m_groups.BlockAt(block).firstItem;
	const size_t blockEnd = blockFirst + m_groups.BlockSize(block);
	const auto opensSection = [&](size_t at) {
		const GroupModel::Label* label = m_groups.LabelAt(at);
		return label && label->firstLevel <= level;
	};
	size_t first = item;
	while (first > blockFirst && !opensSection(first)) --first;
	size_t end = item + 1;
	while (end < blockEnd && !opensSection(end)) ++end;
	return { first, end };
}
