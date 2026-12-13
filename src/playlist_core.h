#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include <unordered_map>
#include <limits>
namespace modern_playlist {
enum class row_kind { track, group };
enum class track_kind { file, stream };
template<class Handle> struct playlist_row {
    row_kind type = row_kind::track;
    size_t row_index = 0, track_index = 0, group_index = 0, track_index_in_group = 0;
    Handle metadb;
    unsigned height_in_rows = 1;
    track_kind tracktype = track_kind::file;
    std::vector<size_t> queue_positions; // 1-based; repeated queue occurrences stay distinct
    bool playing = false, paused = false;
};
struct group_position { size_t group = 0, index = 0; };
inline group_position next_group_position(const std::string& previous, const std::string& key,
                                          group_position position, bool first) {
    if (first) return {};
    if (key != previous) return {position.group+1,0};
    return {position.group,position.index+1};
}
inline bool alternate_row(size_t global, size_t in_group, bool grouped) {
    return ((grouped ? in_group : global) & 1) != 0;
}
// Entries with no playlist location identify media, so every matching occurrence
// receives the marker. Located entries identify one exact playlist occurrence.
inline constexpr size_t no_location = std::numeric_limits<size_t>::max();
struct queue_entry { size_t playlist, item; const void* handle; };
inline std::unordered_map<size_t,std::vector<size_t>> queue_positions(
    size_t playlist,const std::vector<const void*>& handles,const std::vector<queue_entry>& queue,bool queue_content=false) {
    std::unordered_map<size_t,std::vector<size_t>> result;
    if(queue_content) {
        // Queue Content mirrors queue order, not the source playlist locations.
        // Wait for its asynchronous synchronization if this snapshot is stale.
        if(handles.size()!=queue.size()) return result;
        for(size_t i=0;i<handles.size();++i) if(handles[i]!=queue[i].handle) return result;
        for(size_t i=0;i<handles.size();++i) result[i].push_back(i+1);
        return result;
    }
    std::unordered_map<const void*,std::vector<size_t>> by_handle;
    bool indexed=false;
    for(size_t i=0;i<queue.size();++i) {
        const auto& entry=queue[i];
        if(entry.playlist==no_location || entry.item==no_location) {
            if(!indexed) {
                for(size_t j=0;j<handles.size();++j) by_handle[handles[j]].push_back(j);
                indexed=true;
            }
            const auto found=by_handle.find(entry.handle);
            if(found!=by_handle.end()) for(auto item:found->second) result[item].push_back(i+1);
        } else if(entry.playlist==playlist && entry.item<handles.size() && handles[entry.item]==entry.handle)
            result[entry.item].push_back(i+1);
    }
    return result;
}
inline std::wstring queue_position_text(const std::vector<size_t>& positions) {
    std::wstring text;
    for(auto position:positions) {
        if(!text.empty()) text+=L", ";
        if(position<10) text+=L'0';
        text+=std::to_wstring(position);
    }
    return text;
}
struct core_settings {
    bool enqueue_on_double_click = false;
    bool alternating = true, group_parity = false, extra_line = false, derived_extra_color = true;
    bool center_single_line_extra = false; // Center single-line cells when Extra-line TF evaluates empty.
    bool extra_line_full_font = false; // Keep extra-line text at 100% of main font size instead of 90%.
    bool always_show_header_dividers = false; // Keep vertical column header separators visible even when not hovered.
    bool thin_scrollbar = false; // false: Default docked scrollbar; true: Thin auto-expanding overlay scrollbar.
    bool search_mode = false; // Clicking searchable track fields executes a quick search.
    bool chinese_tag_convert_menu = false; // Show Tags T->S / S->T inside Selection... submenu (off by default).
    std::string chinese_tag_convert_fields = "title,artist,album,album artist,genre,copyright";
    bool tooltips = false, selected_tooltips = true, truncated_tooltips = false;
    bool show_column_lock_indicator = true;
    unsigned column_lock_indicator_style = 0; // 0: horizontal dot (·), 1: upper-right asterisk (*).
    bool rounded_corners = false; // false: Square corners; true: Rounded corners across search, covers, buttons, drags, tooltips.
    bool thick_icon_strokes = false; // false: Normal (14px nominal, 2px at 150%); true: Thick (16px nominal, 2.5px at 150%).
    bool hide_tab_close = true; // Keep the playing-playlist speaker visible.
    bool tab_highlight_text = false, tab_underline = true, tab_separators = true;
    bool tab_color_emoji = true;
    bool tab_custom_highlight = false;
    unsigned tab_highlight_color = 0x00d77800; // COLORREF; host highlight is the default.
    bool rating_compact = false; // Default or compact star spacing.
    bool rating_dots = false; // Style 1: empty stars; Style 2: tiny dots.
    // Track row heights replacing the automatic one, in logical pixels at
    // 96 DPI and 100% zoom: the first pair for the ungrouped view, the second
    // for grouped track rows (group header lines keep the automatic height).
    bool minimum_row_height_enabled = false;
    unsigned minimum_row_height = 30;
    bool group_minimum_row_height_enabled = false;
    unsigned group_minimum_row_height = 30;
    unsigned selection_alpha = 60, focus_alpha = 75, tooltip_delay = 650; // A light selection tint keeps row text colors; a faint focus outline.
    unsigned tooltip_alpha = 255; // Hover tooltip opacity; lower values let the panel show through.
    // Ctrl+wheel zoom, which a touchpad pinch also sends; off so that a pinch
    // cannot resize the panel by accident.
    bool wheel_zoom = false;
    std::string tooltip_pattern = "%title%\n[%artist%]\n[%album%][ '('$date(%date%)')']\n[%codec% | ][%bitrate% kbps | ]%length%\n%path%";
};
// Where the track list and the playlist tabs were scrolled when the panel's
// layout was saved; restored once when the panel is created. Panel Settings
// never exports, imports, or resets it.
struct view_position {
    bool list = false;                    // The track list fields are set.
    std::array<uint32_t,4> playlist{};    // The shown playlist's GUID.
    bool group = false;                   // A group header, not a track, is at the top.
    uint32_t item = 0;                    // Playlist index of that track, or of the group's first track.
    int32_t offset = 0;                   // The view's top below the track's or header's top, in 1/1000 rows.
    bool tabs = false;                    // The tab fields are set.
    uint32_t tab = 0;                     // The leftmost visible tab.
    int32_t tab_offset = 0;               // The strip's left edge from that tab's, in 96-DPI pixels at 100% zoom.
};
struct column_pair_fit { int left_width, right_width; };
inline column_pair_fit fit_column_pair_widths(int left_width, int right_width, int left_min, int right_min, int desired_left) {
    const int min_left = std::min(left_min, left_width);
    const int min_right = std::min(right_min, right_width);
    const int max_left = left_width + right_width - min_right;
    const int new_left = std::clamp(desired_left, min_left, max_left);
    return {new_left, left_width + right_width - new_left};
}
// Given display-ordered lock flags and the display index `divider_pos` of a
// column whose right separator is dragged or double-clicked, return the display
// index of the nearest unlocked column to its right ("force transmission" across
// locked columns in between), or -1 if resizing is blocked.
inline int find_resize_partner(const std::vector<bool>& locked_in_display_order, int divider_pos) {
    if (divider_pos < 0 || size_t(divider_pos + 1) >= locked_in_display_order.size()) return -1;
    if (locked_in_display_order[size_t(divider_pos)]) return -1;
    for (size_t k = size_t(divider_pos + 1); k < locked_in_display_order.size(); ++k) {
        if (!locked_in_display_order[k]) return static_cast<int>(k);
    }
    return -1;
}
// Full-header + content column width allocation for Panel Settings -> Columns table:
// 0: Title, 1: Ungrouped, 2: Grouped, 3: Sort, 4: Semantic ref,
// 5: Alignment, 6: Width weight (%), 7: Lock column width, 8: Column width (px).
inline constexpr int columns_table_count = 9;
inline std::array<int, columns_table_count> compute_columns_table_widths(
    int available_width,
    const std::array<int, columns_table_count>& content_widths,
    const std::array<int, columns_table_count>& header_widths) {
    static constexpr std::array<int, columns_table_count> floors{48, 24, 24, 24, 40, 44, 32, 24, 36};
    std::array<int, columns_table_count> w{};
    int total = 0;
    for (int i = 0; i < columns_table_count; ++i) {
        w[size_t(i)] = std::max({floors[size_t(i)], content_widths[size_t(i)], header_widths[size_t(i)]});
        total += w[size_t(i)];
    }
    if (available_width > total) {
        w[0] += available_width - total;
    }
    return w;
}
// Cycles through direct-text-editable cells on a Columns table row:
// 0 (Title), 4 (Semantic ref), 6 (Width weight %, unlocked) or 8 (Column width px, locked).
inline int next_columns_table_text_subitem(int current_sub, bool locked, bool backward) {
    const std::array<int, 3> order{0, 4, locked ? 8 : 6};
    int pos = -1;
    for (int i = 0; i < 3; ++i) {
        if (order[size_t(i)] == current_sub) { pos = i; break; }
    }
    if (pos < 0) return backward ? order[2] : order[0];
    return order[size_t((pos + (backward ? 2 : 1)) % 3)];
}
// Serialize and restore user-adjusted Panel Settings -> Columns table widths
// in logical 96-DPI pixels so compacted layouts persist across sessions.
inline constexpr int columns_table_min_width = 16;
inline constexpr int columns_table_max_width = 1000;
inline std::string serialize_columns_table_widths(const std::array<int, columns_table_count>& widths) {
    std::string out;
    for (int i = 0; i < columns_table_count; ++i) {
        if (i) out.push_back(',');
        out += std::to_string(std::clamp(widths[size_t(i)], columns_table_min_width, columns_table_max_width));
    }
    return out;
}
inline bool deserialize_columns_table_widths(const std::string& raw, std::array<int, columns_table_count>& out) {
    if (raw.empty()) return false;
    std::array<int, columns_table_count> parsed{};
    size_t pos = 0;
    for (int i = 0; i < columns_table_count; ++i) {
        if (pos >= raw.size()) return false;
        const size_t comma = raw.find(',', pos);
        if (i + 1 < columns_table_count && comma == std::string::npos) return false;
        if (i + 1 == columns_table_count && comma != std::string::npos) return false;
        const size_t end = comma == std::string::npos ? raw.size() : comma;
        if (end <= pos || end - pos > 6) return false;
        int val = 0;
        for (size_t k = pos; k < end; ++k) {
            if (raw[k] < '0' || raw[k] > '9') return false;
            val = val * 10 + (raw[k] - '0');
        }
        if (val <= 0) return false;
        parsed[size_t(i)] = std::clamp(val, columns_table_min_width, columns_table_max_width);
        pos = end + 1;
    }
    out = parsed;
    return true;
}
// Minimum content-fitted pixel width for a single Columns table column when the
// user double-clicks its header divider (ignoring the header label so columns
// can be compacted to remove horizontal scrolling while keeping cell content readable).
inline int compute_columns_table_autofit_width(int col_index, int content_width, int checkbox_width, int pad_x, int floor_px) {
    if (col_index < 0 || col_index >= columns_table_count) return std::max(1, floor_px);
    if (col_index == 1 || col_index == 2 || col_index == 3 || col_index == 7) {
        return std::max(floor_px, checkbox_width);
    }
    return std::max(floor_px, content_width + pad_x);
}
}
