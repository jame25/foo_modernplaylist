#include <SDK/foobar2000.h>
#include <SDK/message_loop.h>
#include <SDK/coreDarkMode.h>
#include <helpers/playlist_position_reference_tracker.h>
#include <commctrl.h>
#include <richedit.h>
#include <dwrite.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <numeric>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <optional>
#include <random>
#include <future>
#include <functional>
#include <chrono>
#include <wincodec.h>
#include <wrl/client.h>
#include <shlwapi.h>
#include "grouping.h"
#include "shared_catalog.h"
#include "chinese_convert.h"
#include "artwork_win.h"
#include "search_model.h"
#include <commdlg.h>
#include <shellapi.h>
#include "manager_model.h"
#include "manager_win.h"
#include "tab_text_win.h"
#include "special_playlists.h"
#include "playlist_locks.h"
#include <SDK/autoplaylist.h>
#include "model.h"
#include "drag_drop.h"
#include "playlist_viewport.h"
#include "viewport_accessibility.h"
#include "playlist_core.h"
#include "special_columns_sdk.h"
#include "playlist_view.h"
#include "resource.h"

namespace {
constexpr auto element_id = modern_playlist::element_id;
constexpr UINT refresh_message = WM_APP + 71;
constexpr UINT search_timer = 1, incremental_timer = 6;
constexpr UINT wallpaper_timer = 8, parent_timer = 9, parent_repaint_message = WM_APP + 76;
constexpr UINT rename_message = WM_APP + 77; // An inline tab rename lost focus.
constexpr UINT cover_ready_message = WM_APP + 78; // Completed async cover batch.
constexpr UINT dynamic_info_message = WM_APP + 79; // Coalesced dynamic stream metadata refresh.
constexpr UINT state_timer = 3, state_message = WM_APP + 74;
constexpr UINT header_divider_timer = 10; // The column header's hover delay.
// The status bar shows the zoom until it has not changed for this long.
constexpr UINT zoom_indicator_timer = 11, zoom_indicator_ms = 1500;
constexpr UINT status_notice_timer = 12, status_notice_ms = 2500;
constexpr UINT search_history_timer = 13;
constexpr UINT paste_notice_timer = 14, paste_notice_ms = 4000;
// Global persistent search history shared across panels and restarts.
constexpr GUID guid_search_history = { 0x6f7b9a41, 0x2c4e, 0x4b93, { 0x8d, 0x52, 0x1a, 0x90, 0x3b, 0xc4, 0x77, 0x21 } };
cfg_string cfg_search_history(guid_search_history, "");
// Global persistent custom column and grouping template catalogs shared across panels.
constexpr GUID guid_shared_columns = { 0x9c42e81b, 0x7f13, 0x4a65, { 0xa2, 0x19, 0x5e, 0x83, 0x4d, 0x71, 0xc0, 0x38 } };
constexpr GUID guid_shared_groups  = { 0x4e71b30a, 0x52d8, 0x4c9e, { 0x91, 0x64, 0x2b, 0xf7, 0x8a, 0x35, 0x1e, 0x92 } };
constexpr GUID guid_columns_table_widths = { 0x7a31d9c4, 0x8b62, 0x4e15, { 0x94, 0x2f, 0x6c, 0x18, 0xb5, 0x3a, 0xe7, 0x09 } };
cfg_string cfg_shared_columns(guid_shared_columns, "");
cfg_string cfg_shared_groups(guid_shared_groups, "");
cfg_string cfg_columns_table_widths(guid_columns_table_widths, "");
class playlist_view;
std::vector<playlist_view*> active_panels;
std::string next_shared_id(char prefix) {
    static std::atomic<uint64_t> counter{1};
    static const uint64_t session_seed = []() -> uint64_t {
        std::random_device rd;
        return (uint64_t(rd()) << 32) ^ uint64_t(rd()) ^ uint64_t(GetTickCount64());
    }();
    return modern_playlist::make_shared_id(prefix, session_seed, counter.fetch_add(1, std::memory_order_relaxed));
}
modern_playlist::shared_column_catalog load_shared_columns() {
    return modern_playlist::deserialize_shared_columns(cfg_shared_columns.get().c_str());
}
void save_shared_columns(const modern_playlist::shared_column_catalog& catalog) {
    cfg_shared_columns = modern_playlist::serialize_shared_columns(catalog).c_str();
}
modern_playlist::shared_group_catalog load_shared_groups() {
    return modern_playlist::deserialize_shared_groups(cfg_shared_groups.get().c_str());
}
void save_shared_groups(const modern_playlist::shared_group_catalog& catalog) {
    cfg_shared_groups = modern_playlist::serialize_shared_groups(catalog).c_str();
}
std::vector<HWND> queue_windows;
class queue_notifications : public playback_queue_callback {
    void on_changed(t_change_origin) override { for (auto window : queue_windows) PostMessageW(window,state_message,0,0); }
};
service_factory_single_t<queue_notifications> queue_factory;
constexpr UINT fit_columns_message = WM_APP + 72, header_order_message = WM_APP + 75;
constexpr wchar_t search_placeholder_library[] = L"Search...";
constexpr wchar_t search_placeholder_playlist[] = L"Filter...";
HMODULE richedit_module() {
    static HMODULE mod = LoadLibraryW(L"Msftedit.dll");
    return mod;
}
// Apply Windows 11 DWM rounded corners (with Windows 10 region fallback) to
// popup windows when Rounded corners mode is active. Returns true when DWM
// owns the rounded outer frame/border.
bool apply_popup_rounded_corners(HWND wnd, bool rounded, COLORREF border_color, int radius) {
    if (!wnd || !IsWindow(wnd)) return false;
    using dwm_set_attr_fn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    static const dwm_set_attr_fn dwm_set_attr = []() -> dwm_set_attr_fn {
        HMODULE mod = LoadLibraryW(L"dwmapi.dll");
        return mod ? reinterpret_cast<dwm_set_attr_fn>(GetProcAddress(mod, "DwmSetWindowAttribute")) : nullptr;
    }();
    constexpr DWORD DWMWA_WINDOW_CORNER_PREFERENCE_ID = 33;
    constexpr DWORD DWMWA_BORDER_COLOR_ID = 34;
    constexpr DWORD DWMWCP_DONOTROUND_VAL = 1;
    constexpr DWORD DWMWCP_ROUND_VAL = 2;
    constexpr DWORD DWMWA_COLOR_DEFAULT_VAL = 0xFFFFFFFF;
    bool dwm_ok = false;
    if (dwm_set_attr) {
        const DWORD pref = rounded ? DWMWCP_ROUND_VAL : DWMWCP_DONOTROUND_VAL;
        dwm_ok = SUCCEEDED(dwm_set_attr(wnd, DWMWA_WINDOW_CORNER_PREFERENCE_ID, &pref, sizeof(pref)));
        const DWORD border = rounded ? DWORD(border_color) : DWMWA_COLOR_DEFAULT_VAL;
        dwm_set_attr(wnd, DWMWA_BORDER_COLOR_ID, &border, sizeof(border));
    }
    if (rounded && !dwm_ok) {
        RECT rc{};
        GetWindowRect(wnd, &rc);
        const int w = int(rc.right - rc.left), h = int(rc.bottom - rc.top);
        if (w > 0 && h > 0) {
            const int d = std::max(4, 2 * radius);
            HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, h + 1, d, d);
            if (rgn && !SetWindowRgn(wnd, rgn, TRUE)) DeleteObject(rgn);
        }
    } else {
        RECT rgn_box{};
        if (GetWindowRgnBox(wnd, &rgn_box) != ERROR)
            SetWindowRgn(wnd, nullptr, TRUE);
    }
    return rounded && dwm_ok;
}
LONG preferred_header_bold_weight(const LOGFONTW& base_lf) {
    Microsoft::WRL::ComPtr<IDWriteFactory> factory;
    if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(factory.GetAddressOf()))) && factory) {
        Microsoft::WRL::ComPtr<IDWriteGdiInterop> interop;
        if (SUCCEEDED(factory->GetGdiInterop(&interop)) && interop) {
            LOGFONTW probe = base_lf;
            probe.lfWeight = FW_NORMAL;
            Microsoft::WRL::ComPtr<IDWriteFont> base_font;
            if (SUCCEEDED(interop->CreateFontFromLOGFONT(&probe, &base_font)) && base_font) {
                Microsoft::WRL::ComPtr<IDWriteFontFamily> family;
                if (SUCCEEDED(base_font->GetFontFamily(&family)) && family) {
                    const DWRITE_FONT_STYLE style = base_lf.lfItalic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
                    Microsoft::WRL::ComPtr<IDWriteFont> semi;
                    if (SUCCEEDED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STRETCH_NORMAL, style, &semi)) && semi) {
                        const auto w = semi->GetWeight();
                        const auto sim = semi->GetSimulations();
                        if (w >= 550 && w <= 650 && (sim & DWRITE_FONT_SIMULATIONS_BOLD) == 0) {
                            return static_cast<LONG>(w);
                        }
                    }
                }
            }
        }
    }
    return FW_BOLD;
}
struct palette_colors {
    COLORREF surface;
    COLORREF row;
    COLORREF alternate;
    COLORREF search_bg;
    COLORREF text;
    COLORREF selected_text;
    COLORREF muted;
    COLORREF header;
    COLORREF divider;
    COLORREF selection;
    COLORREF border;
    COLORREF highlight = 0;
};
namespace palette {
constexpr palette_colors dark = {
    RGB(32,35,37),    // surface
    RGB(29,31,32),    // row
    RGB(20,22,23),    // alternate
    RGB(20,22,23),    // search_bg
    RGB(238,238,238), // text
    RGB(238,238,238), // selected_text
    RGB(156,164,170), // muted
    RGB(44,68,82),    // header
    RGB(77,96,108),   // divider
    RGB(52,173,225),  // selection
    RGB(64,76,83)     // border
};
constexpr palette_colors light = {
    RGB(242,244,246), // surface
    RGB(255,255,255), // row
    RGB(246,248,250), // alternate
    RGB(255,255,255), // search_bg
    RGB(32,35,38),    // text
    RGB(255,255,255), // selected_text
    RGB(120,130,140), // muted
    RGB(224,232,238), // header
    RGB(198,208,218), // divider
    RGB(48,150,206),  // selection
    RGB(205,212,218)  // border
};
}
void fill(HDC dc, const RECT& r, COLORREF color) {
    SetDCBrushColor(dc,color); FillRect(dc,&r,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}
std::wstring wide(const char* s) { return pfc::stringcvt::string_wide_from_utf8(s).get_ptr(); }
std::string utf8(const std::wstring& s) { return pfc::stringcvt::string_utf8_from_wide(s.c_str()).get_ptr(); }
std::wstring window_text(HWND w) {
    std::wstring s(GetWindowTextLengthW(w) + 1, L'\0');
    s.resize(GetWindowTextW(w, s.data(), static_cast<int>(s.size()))); return s;
}
struct column {
    std::string title, pattern;
    int width = 150, align = LVCFMT_LEFT;
    bool visible = true;
    titleformat_object::ptr script;
    std::string secondary_pattern;
    titleformat_object::ptr secondary_script;
    bool state = false;
    int percent = 0; // Visible width share in basis points.
    std::string ref = "Text", sort_pattern;
    titleformat_object::ptr sort_script;
    uint32_t primary_fields=0, secondary_fields=0;
    bool lock_width = false;
    int fixed_width = 0; // Logical pixels at 96 DPI / 100% zoom; 0 until displayed or set.
    std::string shared_id; // Non-empty for user-created columns shared across panels.
    bool show_in_sort = true; // Include this column in the Sort menu.
    // Independent visibility, order, width and weight for the other view
    // (grouped vs ungrouped; active view lives in visible/width/percent/index).
    bool other_visible = false;
    int other_order = -1;
    int other_width = 150;
    int other_percent = 0;
    std::string primary_search_tag, secondary_search_tag;
};
column state_column() { column c{"State","",65,LVCFMT_CENTER}; c.state=true; c.ref="State"; return c; }
std::vector<column> defaults() {
    std::vector<column> result={
        {"Cover","",75}, state_column(), {"Index","",60,LVCFMT_RIGHT},
        {"#","$if2(%tracknumber%,-)",55,LVCFMT_RIGHT}, {"Title","$if2(%title%,%filename_ext%)",240},
        {"Year","$if(%date%,$year(%date%),'-')",65,LVCFMT_RIGHT},
        {"Artist","$if(%isplaying%,%artist%,$if(%length%,%artist%,Stream))",170},
        {"Album","$if2(%album%,$if(%length%,'Single','Web radios'))",170},
        {"Genre","$if2(%genre%,'Other')",120}, {"Mood","$rgb(255,120,170)$if(%mood%,1,0)",65,LVCFMT_CENTER},
        {"Rating","$rgb(255,255,50)$if2(%rating%,0)",110,LVCFMT_CENTER},
        {"Plays","$if2(%play_count%,0)",65,LVCFMT_RIGHT},
        {"Bitrate","%bitrate% kbps",85,LVCFMT_RIGHT}, {"Time","$if(%isplaying%,$if(%length%,-%playback_time_remaining%,'0:00'),$if2(%length%,'00:00'))",80,LVCFMT_RIGHT}};    const char* refs[]={"Cover","State","Index","Tracknumber","Title","Date","Artist","Album",
                        "Genre","Mood","Rating","Playcount","Bitrate","Duration"};
    for (size_t i=0;i<result.size();++i) result[i].ref=refs[i];
    for (size_t i : {0,2,5,8,9,10,11,12}) result[i].visible=false;
    result[4].secondary_pattern="$if(%length%,%artist%,)";
    result[13].secondary_pattern="%bitrate% kbps";
    const char* orders[]={
        "", "", "",
        "%tracknumber% | %album artist% | $if(%album%,%date%,'9999') | %album% | %discnumber% | %title%",
        "%title% | %album artist% | $if(%album%,%date%,'9999') | %album% | %discnumber% | %tracknumber%",
        "%date% | %album artist% | %album% | %discnumber% | %tracknumber% | %title%",
        "%artist% | $if(%album%,%date%,'9999') | %album% | %discnumber% | %tracknumber% | %title%",
        "$if2(%album%,%artist%) | $if(%album%,%date%,'9999') | %album artist% | %discnumber% | %tracknumber% | %title%",
        "%genre% | %album artist% | $if(%album%,%date%,'9999') | %album% | %discnumber% | %tracknumber% | %title%",
        "%mood% | %album artist% | $if(%album%,%date%,'9999') | %album% | %discnumber% | %tracknumber% | %title%",
        "%rating% | %album artist% | $if(%album%,%date%,'9999') | %album% | %discnumber% | %tracknumber% | %title%",
        "$if2(%play_count%,0) | %album artist% | $if(%album%,%date%,'9999') | %album% | %discnumber% | %tracknumber% | %title%",
        "%bitrate% | %album artist% | $if(%album%,%date%,'9999') | %album% | %discnumber% | %tracknumber% | %title%",
        "$if2(%length%,' 0:00') | %album artist% | $if(%album%,%date%,'9999') | %album% | %discnumber% | %tracknumber% | %title%"};
    for (size_t i=3;i<result.size();++i) result[i].sort_pattern=orders[i];
    column artist{"Artist Art","",75}; artist.ref="ArtistArt"; artist.visible=false; result.push_back(artist);
    int total=0; for (const auto& c : result) if (c.visible) total+=c.width;
    for (size_t i=0;i<result.size();++i) {
        auto& c=result[i];
        if (c.visible) c.percent=c.width*10000/total;
        c.other_visible=c.visible;
        c.other_order=int(i);
        c.other_width=c.width;
        c.other_percent=c.percent;
    }
    return result;
}
void migrate_columns(std::vector<column>& columns,bool artist_cover=false,bool legacy_refs=false,bool legacy_v37=false) {
    const auto catalog=defaults();
    for(auto& c:columns) {
        if(legacy_refs && c.ref=="Text") for(const auto& built_in:catalog) {
            // Legacy layouts had no semantic reference. Keep their formatting.
            if(c.title==built_in.title) { c.ref=built_in.ref; break; }
        }
        if(c.ref=="Artist" && (c.pattern=="$if(%length%,%artist%,'Stream')" || c.pattern=="$if(%length%,%artist%,Stream)"))
            c.pattern="$if(%isplaying%,%artist%,$if(%length%,%artist%,Stream))";
        // Unedited earlier built-in formats follow the simpler current ones.
        const auto upgrade=[](std::string& text,const std::string& old,const std::string& current) { if(text==old) text=current; };
        const std::string order_tail=" | %album artist% | $if(%album%,%date%,'9999') | %album% | %discnumber% | %tracknumber% | %title%";
        if(c.ref=="Date") upgrade(c.pattern,"$if(%date%,$year($replace(%date%,/,-,.,-)),'-')","$if(%date%,$year(%date%),'-')");
        if(c.ref=="Playcount") {
            upgrade(c.pattern,"$if2(%play_counter%,$if2(%play_count%,0))","$if2(%play_count%,0)");
            upgrade(c.sort_pattern,"$if2(%play_counter%,$if2(%play_count%,0))"+order_tail,"$if2(%play_count%,0)"+order_tail);
        }
        if(c.ref=="Bitrate") {
            upgrade(c.pattern,"%__bitrate% kbps","%bitrate% kbps");
            upgrade(c.sort_pattern,"%__bitrate%"+order_tail,"%bitrate%"+order_tail);
        }
        if(c.ref=="Duration") {
            upgrade(c.secondary_pattern,"%__bitrate% kbps","%bitrate% kbps"); // Time's extra line.
            if(legacy_v37) upgrade(c.pattern,"$if2(%length%,'00:00')","$if(%isplaying%,$if(%length%,-%playback_time_remaining%,'0:00'),$if2(%length%,'00:00'))");
        }
        if(legacy_v37) {
            if(c.ref=="Genre") upgrade(c.secondary_pattern,"$if2(%genre%,'Other')","");
            if(c.ref=="Mood") {
                upgrade(c.pattern,"$if(%FEEDBACK%,1,0)","$rgb(255,120,170)$if(%mood%,1,0)");
                upgrade(c.pattern,"$if(%mood%,1,0)","$rgb(255,120,170)$if(%mood%,1,0)");
            }
            if(c.ref=="Rating") upgrade(c.pattern,"$if2(%rating%,0)","$rgb(255,255,50)$if2(%rating%,0)");
        }
        if(artist_cover && c.ref=="Cover") { c.ref="ArtistArt"; if(c.title=="Cover") c.title="Artist Art"; }
    }
    for(auto c:catalog) {
        if(columns.size()>=64) break;
        if(std::none_of(columns.begin(),columns.end(),[&](const auto& existing){return existing.ref==c.ref;})) {
            c.visible=false; c.percent=0; c.other_visible=false; c.other_percent=0; c.other_order=-1; columns.push_back(std::move(c));
        }
    }
}
std::string replace_newlines(const std::string& text,const char* replacement) {
    std::string result;
    result.reserve(text.size());
    for(size_t i=0;i<text.size();++i) {
        if(text[i]=='\r' || text[i]=='\n') {
            if(text[i]=='\r' && i+1<text.size() && text[i+1]=='\n') ++i;
            result+=replacement;
        } else result+=text[i];
    }
    return result;
}
std::string tooltip_titleformat(const std::string& text) { return replace_newlines(text,"$char(10)"); }
std::string edit_newlines(const std::string& text) { return replace_newlines(text,"\r\n"); }
std::string normalize_newlines(const std::string& text) { return replace_newlines(text,"\n"); }
void migrate_tooltip_pattern(std::string& pattern) {
    const auto legacy="%title%\n[%artist%]\n[%album%][ '('%date%')']\n[%codec% | ][%bitrate% kbps | ]%length%\n%path%";
    if(tooltip_titleformat(pattern)==tooltip_titleformat(legacy))
        pattern=modern_playlist::core_settings{}.tooltip_pattern;
}
std::vector<std::string> builtin_column_refs() {
    std::vector<std::string> refs;
    for (const auto& c : defaults()) refs.push_back(c.ref);
    return refs;
}
modern_playlist::shared_column_entry column_to_shared(const column& c) {
    return {c.shared_id, c.title, c.pattern, c.secondary_pattern, c.sort_pattern, c.ref,
            c.width, c.align, c.percent, c.lock_width, c.fixed_width};
}
modern_playlist::shared_group_entry group_to_shared(const modern_playlist::group_pattern& p) {
    return {p.shared_id, p.label, p.key, p.l1, p.r1, p.l2, p.r2, p.l3, p.r3, p.sort_order, p.show_headers};
}
void assign_legacy_shared_ids(std::vector<column>& columns, std::vector<modern_playlist::group_pattern>& patterns) {
    const auto custom = modern_playlist::detect_custom_columns(columns, builtin_column_refs());
    for (size_t i = 0; i < columns.size(); ++i) {
        if (custom[i] && columns[i].shared_id.empty()) {
            columns[i].shared_id = modern_playlist::legacy_column_shared_id(column_to_shared(columns[i]));
        }
    }
    for (auto& p : patterns) {
        if (!p.builtin && p.shared_id.empty()) {
            p.shared_id = modern_playlist::legacy_group_shared_id(group_to_shared(p));
        }
    }
}
std::vector<modern_playlist::shared_column_entry> collect_shared_columns(const std::vector<column>& columns) {
    std::vector<modern_playlist::shared_column_entry> out;
    for (const auto& c : columns) {
        if (!c.shared_id.empty()) out.push_back(column_to_shared(c));
    }
    return out;
}
std::vector<modern_playlist::shared_group_entry> collect_shared_groups(const std::vector<modern_playlist::group_pattern>& patterns) {
    std::vector<modern_playlist::shared_group_entry> out;
    for (const auto& p : patterns) {
        if (!p.builtin && !p.shared_id.empty()) out.push_back(group_to_shared(p));
    }
    return out;
}
struct dialog_data { std::wstring value; struct dialog_theme* theme=nullptr; }; // theme: dark mode while open.
void theme_dialog(HWND wnd,dialog_theme* theme);
// Everything a panel saves. Panel Settings stages a copy; Reset, Import and
// Export exchange this complete record.
struct panel_state {
    std::vector<column> columns=defaults();
    modern_playlist::core_settings core;
    modern_playlist::grouping_settings groups;
    modern_playlist::search_settings search;
    modern_playlist::artwork_settings artwork;
    bool show_tabs=false, show_header=true, headers_follow_alignment=true, header_bold=false; // Saved layouts keep their choice.
    bool manager_bottom=false, show_scrollbar=true, show_status=true;
    bool columns_view_grouped=false; // Whether `columns` currently holds the grouped view's order/visibility.
    int zoom_percent=100;
    modern_playlist::view_position view; // Saved with the panel only, never staged or exported.
};
struct column_preview { metadb_handle_ptr track; size_t index=0, total=0; bool playing=false; };
// Windows' case-insensitive natural order ("Column 2" before "Column 10").
// Ties fall back to the exact label, so the order never depends on positions.
bool natural_less(const std::wstring& a,const std::wstring& b) {
    const int order=StrCmpLogicalW(a.c_str(),b.c_str());
    return order?order<0:a<b;
}
// One line per display format (primary, then extra line). Without a focused
// track only invalid formats are reported, followed by one notice.
void update_column_preview(HWND wnd,const column_preview& data) {
    std::wstring result; bool needs_track=false;
    for(int id:{IDC_PATTERN,IDC_SECONDARY}) {
        const auto pattern=utf8(window_text(GetDlgItem(wnd,id)));
        titleformat_object::ptr script; pfc::string8 text;
        if(!titleformat_compiler::get()->compile(script,modern_playlist::column_display_pattern(pattern).c_str())) text="Invalid title format";
        else if(data.track.is_valid()) {
            modern_playlist::column_format_hook hook(data.index,data.total,data.playing);
            play_control::get()->playback_format_title_ex(data.track,&hook,text,script,nullptr,play_control::display_level_all);
        } else { needs_track=true; continue; }
        if(!result.empty()) result+=L"\r\n";
        result+=modern_playlist::parse_colors(wide(text.c_str())).text;
    }
    if(needs_track) {
        if(!result.empty()) result+=L"\r\n";
        result+=L"Select a track to preview these formats.";
    }
    SetDlgItemTextW(wnd,IDC_TF_PREVIEW,result.c_str());
}
INT_PTR CALLBACK dialog_proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* d = reinterpret_cast<dialog_data*>(GetWindowLongPtrW(wnd, DWLP_USER));
    if (msg == WM_INITDIALOG) {
        d = reinterpret_cast<dialog_data*>(lp); SetWindowLongPtrW(wnd, DWLP_USER, lp);
        theme_dialog(wnd, d->theme);
        SetDlgItemTextW(wnd, IDC_VALUE, d->value.c_str());
        return TRUE;
    }
    if (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL) { EndDialog(wnd, IDCANCEL); return TRUE; }
    if (msg == WM_COMMAND && LOWORD(wp) == IDOK && d) {
        d->value = window_text(GetDlgItem(wnd, IDC_VALUE));
        if (d->value.empty()) return TRUE;
        EndDialog(wnd, IDOK); return TRUE;
    }
    return FALSE;
}

// Pages reload their controls from the staged settings after Reset/Import.
constexpr UINT page_load_message=WM_APP+120, page_reveal_message=WM_APP+121;
constexpr UINT columns_close_inline_message=WM_APP+122, columns_edit_next_message=WM_APP+123;
void load_core_page(HWND wnd,const modern_playlist::core_settings& settings) {
    SendDlgItemMessageW(wnd,IDC_DOUBLE_CLICK,CB_SETCURSEL,settings.enqueue_on_double_click,0);
    SendDlgItemMessageW(wnd,IDC_CORNER_STYLE,CB_SETCURSEL,settings.rounded_corners?1:0,0);
    SendDlgItemMessageW(wnd,IDC_ICON_STROKE_WEIGHT,CB_SETCURSEL,settings.thick_icon_strokes?1:0,0);
    SendDlgItemMessageW(wnd,IDC_RATING_STYLE,CB_SETCURSEL,settings.rating_dots,0);
    SendDlgItemMessageW(wnd,IDC_RATING_SPACING,CB_SETCURSEL,settings.rating_compact,0);
    SetDlgItemInt(wnd,IDC_SELECTION_ALPHA,settings.selection_alpha,FALSE);
    SetDlgItemInt(wnd,IDC_FOCUS_ALPHA,settings.focus_alpha,FALSE);
    SetDlgItemInt(wnd,IDC_TOOLTIP_DELAY,settings.tooltip_delay,FALSE);
    SetDlgItemInt(wnd,IDC_TOOLTIP_ALPHA,settings.tooltip_alpha,FALSE);
    CheckDlgButton(wnd,IDC_MIN_ROW_HEIGHT_ENABLED,settings.minimum_row_height_enabled?BST_CHECKED:BST_UNCHECKED);
    SetDlgItemInt(wnd,IDC_MIN_ROW_HEIGHT,settings.minimum_row_height,FALSE);
    EnableWindow(GetDlgItem(wnd,IDC_MIN_ROW_HEIGHT),settings.minimum_row_height_enabled);
    CheckDlgButton(wnd,IDC_GROUP_MIN_ROW_HEIGHT_ENABLED,settings.group_minimum_row_height_enabled?BST_CHECKED:BST_UNCHECKED);
    SetDlgItemInt(wnd,IDC_GROUP_MIN_ROW_HEIGHT,settings.group_minimum_row_height,FALSE);
    EnableWindow(GetDlgItem(wnd,IDC_GROUP_MIN_ROW_HEIGHT),settings.group_minimum_row_height_enabled);
    CheckDlgButton(wnd,IDC_ALTERNATING,settings.alternating?BST_CHECKED:BST_UNCHECKED);
    CheckDlgButton(wnd,IDC_EXTRA_LINE,settings.extra_line?BST_CHECKED:BST_UNCHECKED);
    CheckDlgButton(wnd,IDC_CENTER_SINGLE_EXTRA,settings.center_single_line_extra?BST_CHECKED:BST_UNCHECKED);
    CheckDlgButton(wnd,IDC_EXTRA_LINE_FULL_FONT,settings.extra_line_full_font?BST_CHECKED:BST_UNCHECKED);
    EnableWindow(GetDlgItem(wnd,IDC_CENTER_SINGLE_EXTRA),settings.extra_line);
    EnableWindow(GetDlgItem(wnd,IDC_EXTRA_LINE_FULL_FONT),settings.extra_line);
    CheckDlgButton(wnd,IDC_COLUMN_LOCK_INDICATOR,settings.show_column_lock_indicator?BST_CHECKED:BST_UNCHECKED);
    CheckDlgButton(wnd,IDC_TRUNCATED_TOOLTIPS,settings.truncated_tooltips?BST_CHECKED:BST_UNCHECKED);
    CheckDlgButton(wnd,IDC_TOOLTIPS,settings.tooltips && !settings.truncated_tooltips?BST_CHECKED:BST_UNCHECKED);
    SendDlgItemMessageW(wnd,IDC_SELECTED_TOOLTIPS,CB_SETCURSEL,settings.selected_tooltips?1:0,0);
    const bool track_tips=!settings.truncated_tooltips && settings.tooltips;
    EnableWindow(GetDlgItem(wnd,IDC_SELECTED_TOOLTIPS),track_tips);
    SetDlgItemTextW(wnd,IDC_TOOLTIP_PATTERN,wide(edit_newlines(settings.tooltip_pattern).c_str()).c_str());
}
void update_tooltip_controls(HWND wnd) {
    const bool truncated=IsDlgButtonChecked(wnd,IDC_TRUNCATED_TOOLTIPS)==BST_CHECKED;
    const bool track_tips=!truncated && IsDlgButtonChecked(wnd,IDC_TOOLTIPS)==BST_CHECKED;
    EnableWindow(GetDlgItem(wnd,IDC_SELECTED_TOOLTIPS),track_tips);
}
INT_PTR CALLBACK core_dialog(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
    auto* settings=reinterpret_cast<modern_playlist::core_settings*>(GetWindowLongPtrW(wnd,DWLP_USER));
    if (msg==WM_INITDIALOG) {
        settings=reinterpret_cast<modern_playlist::core_settings*>(lp); SetWindowLongPtrW(wnd,DWLP_USER,lp);
        for (auto value : {L"Play",L"Add to playback queue"}) SendDlgItemMessageW(wnd,IDC_DOUBLE_CLICK,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(value));
        for (auto value : {L"Square",L"Rounded"}) SendDlgItemMessageW(wnd,IDC_CORNER_STYLE,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(value));
        for (auto value : {L"Normal",L"Thick"}) SendDlgItemMessageW(wnd,IDC_ICON_STROKE_WEIGHT,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(value));
        for (auto value : {L"Style 1 - Stars",L"Style 2 - Dots"}) SendDlgItemMessageW(wnd,IDC_RATING_STYLE,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(value));
        for (auto value : {L"Default",L"Compact"}) SendDlgItemMessageW(wnd,IDC_RATING_SPACING,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(value));
        for (auto value : {L"Hovered track",L"Selected track"}) SendDlgItemMessageW(wnd,IDC_SELECTED_TOOLTIPS,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(value));
        SendDlgItemMessageW(wnd,IDC_TOOLTIP_PATTERN,EM_SETLIMITTEXT,16384,0);
        load_core_page(wnd,*settings); return TRUE;
    }
    if (msg==page_load_message && settings) { load_core_page(wnd,*settings); return TRUE; }
    if (msg==WM_COMMAND && LOWORD(wp)==IDCANCEL) { SendMessageW(GetParent(wnd),WM_COMMAND,IDCANCEL,0); return TRUE; }
    if (msg==WM_COMMAND && (LOWORD(wp)==IDC_TOOLTIPS || LOWORD(wp)==IDC_TRUNCATED_TOOLTIPS)) {
        if (LOWORD(wp)==IDC_TRUNCATED_TOOLTIPS && IsDlgButtonChecked(wnd,IDC_TRUNCATED_TOOLTIPS)==BST_CHECKED)
            CheckDlgButton(wnd,IDC_TOOLTIPS,BST_UNCHECKED);
        else if (LOWORD(wp)==IDC_TOOLTIPS && IsDlgButtonChecked(wnd,IDC_TOOLTIPS)==BST_CHECKED)
            CheckDlgButton(wnd,IDC_TRUNCATED_TOOLTIPS,BST_UNCHECKED);
        update_tooltip_controls(wnd);
        return TRUE;
    }
    if (msg==WM_COMMAND && LOWORD(wp)==IDC_EXTRA_LINE) {
        const bool extra=IsDlgButtonChecked(wnd,IDC_EXTRA_LINE)==BST_CHECKED;
        EnableWindow(GetDlgItem(wnd,IDC_CENTER_SINGLE_EXTRA),extra);
        EnableWindow(GetDlgItem(wnd,IDC_EXTRA_LINE_FULL_FONT),extra);
        return TRUE;
    }
    if (msg==WM_COMMAND && (LOWORD(wp)==IDC_MIN_ROW_HEIGHT_ENABLED || LOWORD(wp)==IDC_GROUP_MIN_ROW_HEIGHT_ENABLED)) {
        const int edit=LOWORD(wp)==IDC_MIN_ROW_HEIGHT_ENABLED?IDC_MIN_ROW_HEIGHT:IDC_GROUP_MIN_ROW_HEIGHT;
        EnableWindow(GetDlgItem(wnd,edit),IsDlgButtonChecked(wnd,LOWORD(wp))==BST_CHECKED); return TRUE;
    }
    if (msg==WM_COMMAND && LOWORD(wp)==IDOK && settings) {
        BOOL a=FALSE,b=FALSE,c=FALSE,d=FALSE;
        const auto selection=GetDlgItemInt(wnd,IDC_SELECTION_ALPHA,&a,FALSE), focus=GetDlgItemInt(wnd,IDC_FOCUS_ALPHA,&b,FALSE), delay=GetDlgItemInt(wnd,IDC_TOOLTIP_DELAY,&c,FALSE);
        const auto tooltip=GetDlgItemInt(wnd,IDC_TOOLTIP_ALPHA,&d,FALSE);
        const auto pattern=normalize_newlines(utf8(window_text(GetDlgItem(wnd,IDC_TOOLTIP_PATTERN))));
        titleformat_object::ptr compiled;
        if (!a || !b || !c || !d || selection>255 || focus>255 || tooltip>255 || delay<100 || delay>5000 || pattern.size()>16384 ||
            (!pattern.empty() && !titleformat_compiler::get()->compile(compiled,tooltip_titleformat(pattern).c_str()))) {
            MessageBoxW(wnd,L"Use opacity 0-255, dwell 100-5000 ms, and a valid tooltip title format.",L"Playlist settings",MB_OK|MB_ICONINFORMATION); return FALSE;
        }
        // An unchecked height keeps its saved value unless a valid one is typed.
        struct row_height { bool enabled, valid; unsigned value; };
        auto read_row_height=[&](int check,int edit) {
            BOOL valid=FALSE; const auto value=GetDlgItemInt(wnd,edit,&valid,FALSE);
            return row_height{IsDlgButtonChecked(wnd,check)==BST_CHECKED,valid && value>=1 && value<=300,value};
        };
        const auto ungrouped=read_row_height(IDC_MIN_ROW_HEIGHT_ENABLED,IDC_MIN_ROW_HEIGHT);
        const auto grouped=read_row_height(IDC_GROUP_MIN_ROW_HEIGHT_ENABLED,IDC_GROUP_MIN_ROW_HEIGHT);
        if((ungrouped.enabled && !ungrouped.valid) || (grouped.enabled && !grouped.valid)) {
            MessageBoxW(wnd,L"Use minimum row heights from 1 to 300 pixels.",L"Playlist settings",MB_OK|MB_ICONINFORMATION);
            SetFocus(GetDlgItem(wnd,ungrouped.enabled && !ungrouped.valid?IDC_MIN_ROW_HEIGHT:IDC_GROUP_MIN_ROW_HEIGHT)); return FALSE;
        }
        settings->minimum_row_height_enabled=ungrouped.enabled;
        if(ungrouped.valid) settings->minimum_row_height=ungrouped.value;
        settings->group_minimum_row_height_enabled=grouped.enabled;
        if(grouped.valid) settings->group_minimum_row_height=grouped.value;
        settings->selection_alpha=selection; settings->focus_alpha=focus; settings->tooltip_delay=delay; settings->tooltip_pattern=pattern;
        settings->tooltip_alpha=tooltip;
        settings->enqueue_on_double_click=SendDlgItemMessageW(wnd,IDC_DOUBLE_CLICK,CB_GETCURSEL,0,0)==1;
        settings->rounded_corners=SendDlgItemMessageW(wnd,IDC_CORNER_STYLE,CB_GETCURSEL,0,0)==1;
        settings->thick_icon_strokes=SendDlgItemMessageW(wnd,IDC_ICON_STROKE_WEIGHT,CB_GETCURSEL,0,0)==1;
        settings->rating_dots=SendDlgItemMessageW(wnd,IDC_RATING_STYLE,CB_GETCURSEL,0,0)==1;
        settings->rating_compact=SendDlgItemMessageW(wnd,IDC_RATING_SPACING,CB_GETCURSEL,0,0)==1;
        settings->show_column_lock_indicator=IsDlgButtonChecked(wnd,IDC_COLUMN_LOCK_INDICATOR)==BST_CHECKED;
        settings->column_lock_indicator_style=0U;
        settings->group_parity=false;
        settings->alternating=IsDlgButtonChecked(wnd,IDC_ALTERNATING)==BST_CHECKED;
        settings->extra_line=IsDlgButtonChecked(wnd,IDC_EXTRA_LINE)==BST_CHECKED;
        settings->center_single_line_extra=IsDlgButtonChecked(wnd,IDC_CENTER_SINGLE_EXTRA)==BST_CHECKED;
        settings->extra_line_full_font=IsDlgButtonChecked(wnd,IDC_EXTRA_LINE_FULL_FONT)==BST_CHECKED;
        settings->derived_extra_color=true;
        settings->truncated_tooltips=IsDlgButtonChecked(wnd,IDC_TRUNCATED_TOOLTIPS)==BST_CHECKED;
        settings->tooltips=!settings->truncated_tooltips && IsDlgButtonChecked(wnd,IDC_TOOLTIPS)==BST_CHECKED;
        settings->selected_tooltips=SendDlgItemMessageW(wnd,IDC_SELECTED_TOOLTIPS,CB_GETCURSEL,0,0)==1;
        return TRUE;
    }
    return FALSE;
}

// Display order is independent of the source IDs stored in existing layouts.
constexpr unsigned artwork_source_ids[]={2,4,1,3};
void update_artwork_controls(HWND wnd) {
    const bool enabled=IsDlgButtonChecked(wnd,IDC_ART_ENABLED)==BST_CHECKED;
    const auto index=SendDlgItemMessageW(wnd,IDC_ART_SOURCE,CB_GETCURSEL,0,0);
    const auto source=SendDlgItemMessageW(wnd,IDC_ART_SOURCE,CB_GETITEMDATA,index,0);
    EnableWindow(GetDlgItem(wnd,IDC_ART_SOURCE),enabled);
    EnableWindow(GetDlgItem(wnd,IDC_ART_PATH),enabled && source==1);
    for(auto id:{IDC_ART_OPACITY,IDC_ART_BLUR,IDC_ART_REGION}) EnableWindow(GetDlgItem(wnd,id),enabled);
    for(auto id:{IDC_ART_MODE,IDC_ART_DIMMING}) EnableWindow(GetDlgItem(wnd,id),enabled && source!=3);
}
void load_artwork_page(HWND wnd,const modern_playlist::artwork_settings& settings) {
    CheckDlgButton(wnd,IDC_ART_ASPECT,settings.aspect?BST_CHECKED:BST_UNCHECKED);
    CheckDlgButton(wnd,IDC_ART_STUB,settings.use_stub?BST_CHECKED:BST_UNCHECKED);
    SetDlgItemInt(wnd,IDC_ART_MARGIN,settings.margin,FALSE);
    SetDlgItemInt(wnd,IDC_ART_OPACITY,settings.opacity,FALSE); SetDlgItemInt(wnd,IDC_ART_BLUR,settings.blur,FALSE);
    SetDlgItemInt(wnd,IDC_ART_DIMMING,settings.dimming,FALSE);
    SetDlgItemTextW(wnd,IDC_ART_PATH,wide(settings.path.c_str()).c_str());
    CheckDlgButton(wnd,IDC_ART_ENABLED,settings.enabled?BST_CHECKED:BST_UNCHECKED);
    for(unsigned i=0;i<std::size(artwork_source_ids);++i)
        if(artwork_source_ids[i]==settings.source) SendDlgItemMessageW(wnd,IDC_ART_SOURCE,CB_SETCURSEL,i,0);
    SendDlgItemMessageW(wnd,IDC_ART_MODE,CB_SETCURSEL,settings.mode==4?1:0,0); SendDlgItemMessageW(wnd,IDC_ART_REGION,CB_SETCURSEL,settings.region,0);
    update_artwork_controls(wnd);
}
INT_PTR CALLBACK artwork_dialog(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
    auto* settings=reinterpret_cast<modern_playlist::artwork_settings*>(GetWindowLongPtrW(wnd,DWLP_USER));
    if(msg==WM_INITDIALOG) {
        settings=reinterpret_cast<modern_playlist::artwork_settings*>(lp); SetWindowLongPtrW(wnd,DWLP_USER,lp);
        SendDlgItemMessageW(wnd,IDC_ART_PATH,EM_SETLIMITTEXT,16384,0);
        unsigned source_index=0;
        for(auto label:{L"Track front cover",L"Track Artist Image",L"Custom image",L"Pseudo transparency"}) {
            const auto index=SendDlgItemMessageW(wnd,IDC_ART_SOURCE,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(label));
            SendDlgItemMessageW(wnd,IDC_ART_SOURCE,CB_SETITEMDATA,index,artwork_source_ids[source_index++]);
        }
        for(auto label:{L"Center Crop",L"Top Crop"}) SendDlgItemMessageW(wnd,IDC_ART_MODE,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(label));
        // The two displayed choices keep their original serialized mode IDs.
        SendDlgItemMessageW(wnd,IDC_ART_MODE,CB_SETITEMDATA,0,1);
        SendDlgItemMessageW(wnd,IDC_ART_MODE,CB_SETITEMDATA,1,4);
        for(auto label:{L"Whole panel",L"Playlist"}) SendDlgItemMessageW(wnd,IDC_ART_REGION,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(label));
        load_artwork_page(wnd,*settings);
        return TRUE;
    }
    if(msg==page_load_message && settings) { load_artwork_page(wnd,*settings); return TRUE; }
    if(msg==WM_COMMAND && settings) {
        if(LOWORD(wp)==IDCANCEL) { SendMessageW(GetParent(wnd),WM_COMMAND,IDCANCEL,0); return TRUE; }
        if(LOWORD(wp)==IDOK) {
            auto next=*settings; BOOL a=FALSE,b=FALSE,c=FALSE,d=FALSE;
            next.aspect=IsDlgButtonChecked(wnd,IDC_ART_ASPECT)==BST_CHECKED;
            next.use_stub=IsDlgButtonChecked(wnd,IDC_ART_STUB)==BST_CHECKED;
            next.artist=false;
            next.margin=GetDlgItemInt(wnd,IDC_ART_MARGIN,&a,FALSE);
            next.opacity=GetDlgItemInt(wnd,IDC_ART_OPACITY,&b,FALSE); next.blur=GetDlgItemInt(wnd,IDC_ART_BLUR,&c,FALSE);
            next.dimming=GetDlgItemInt(wnd,IDC_ART_DIMMING,&d,FALSE);
            next.enabled=IsDlgButtonChecked(wnd,IDC_ART_ENABLED)==BST_CHECKED;
            const auto source=SendDlgItemMessageW(wnd,IDC_ART_SOURCE,CB_GETCURSEL,0,0);
            next.source=unsigned(SendDlgItemMessageW(wnd,IDC_ART_SOURCE,CB_GETITEMDATA,source,0));
            const auto mode=SendDlgItemMessageW(wnd,IDC_ART_MODE,CB_GETCURSEL,0,0);
            next.mode=unsigned(SendDlgItemMessageW(wnd,IDC_ART_MODE,CB_GETITEMDATA,mode,0));
            next.region=unsigned(SendDlgItemMessageW(wnd,IDC_ART_REGION,CB_GETCURSEL,0,0));
            next.path=utf8(window_text(GetDlgItem(wnd,IDC_ART_PATH)));
            titleformat_object::ptr script;
            if(!a || !b || !c || !d || !modern_playlist::valid_artwork(next) || (next.enabled && next.source==1 && next.path.empty()) ||
               (!next.path.empty() && !titleformat_compiler::get()->compile(script,next.path.c_str()))) {
                MessageBoxW(wnd,L"Use margin 0-24, opacity and dimming 0-255, blur 0-32, and a valid image path/title format.",L"Cover & Background",MB_OK|MB_ICONWARNING); return FALSE;
            }
            *settings=std::move(next); return TRUE;
        }
        if((LOWORD(wp)==IDC_ART_SOURCE && HIWORD(wp)==CBN_SELCHANGE) ||
           (LOWORD(wp)==IDC_ART_ENABLED && HIWORD(wp)==BN_CLICKED)) {
            update_artwork_controls(wnd);
            return TRUE;
        }
    }
    return FALSE;
}

// In group_font_styles order: top, bottom, then line 3, left before right.
constexpr int group_size_controls[]={IDC_GROUP_TOP_LEFT_SIZE,IDC_GROUP_TOP_RIGHT_SIZE,IDC_GROUP_BOTTOM_LEFT_SIZE,IDC_GROUP_BOTTOM_RIGHT_SIZE,
    IDC_GROUP_LINE3_LEFT_SIZE,IDC_GROUP_LINE3_RIGHT_SIZE};
constexpr int group_bold_controls[]={IDC_GROUP_TOP_LEFT_BOLD,IDC_GROUP_TOP_RIGHT_BOLD,IDC_GROUP_BOTTOM_LEFT_BOLD,IDC_GROUP_BOTTOM_RIGHT_BOLD,
    IDC_GROUP_LINE3_LEFT_BOLD,IDC_GROUP_LINE3_RIGHT_BOLD};
constexpr int column_editor_controls[]={IDC_PATTERN,IDC_SECONDARY,IDC_SORT_PATTERN,IDC_TF_PREVIEW,IDC_TF_HELP};
// The host's dark mode, tracked while one of the panel's dialogs is open, and
// the focus border of its edit boxes and lists (see paint_settings_frame()).
struct dialog_theme {
    fb2k::CCoreDarkModeHooks dark_mode;
    COLORREF focus_border=GetSysColor(COLOR_HIGHLIGHT); // The panel's highlight color.
};
struct panel_settings_data : dialog_theme {
    panel_state state;
    column_preview preview;
    // Appearance edits apply without the group sorting that pattern edits trigger.
    bool columns_changed=false, groups_changed=false, appearance_changed=false, panel_changed=false;
    bool zoom_changed=false; // Advanced → Reset zoom: state.zoom_percent applies.
    std::vector<std::string> deleted_column_ids, deleted_group_ids;
    HWND pages[7]{}; // General, Columns, Groups, Playlist Manager, Search, Cover Background, Advanced.
    HWND columns_header_tip_=nullptr, columns_list_header_=nullptr;
    HWND columns_inline_edit_=nullptr, columns_inline_combo_=nullptr;
    std::vector<HWND> columns_inline_trash_;
    int columns_inline_row_=-1, columns_inline_col_=-1, columns_inline_sub_=-1;
    bool columns_inline_committing_=false, columns_inline_combo_ok_=false, columns_inline_refocus_list_=false;
    int columns_click_row_=-1;
    bool columns_click_was_selected_=false;
    bool columns_table_widths_dirty_=false;
    int scroll[7]{}, content[7]{};
    bool scroll_dark[7]{}; // Theme applied to a page's own scrollbar.
    int column=-1, group=-1; // Entries shown by the inline Columns/Groups editors.
    int initial_page=0, initial_column=-1;
    bool loading=false; // Suppress change notifications while editors are filled.
    std::function<void(panel_settings_data&)> apply;
    std::function<std::string(const panel_state&)> serialize;
    std::function<panel_state(const std::string&)> parse; // Throws for invalid data.
};
void select_settings_page(HWND wnd,panel_settings_data& data,int index) {
    if(index<0 || index>=7) return;
    TabCtrl_SetCurSel(GetDlgItem(wnd,IDC_PANEL_TABS),index);
    for(int i=0;i<7;++i) ShowWindow(data.pages[i],i==index?SW_SHOW:SW_HIDE);
    SetFocus(GetNextDlgTabItem(data.pages[index],nullptr,FALSE));
}

// Columns and Groups keep their list and editor on one page. Content taller
// than the tab scrolls with the scrollbar, the mouse wheel and keyboard focus.
int page_line(HWND page) { RECT unit{0,0,0,10}; MapDialogRect(page,&unit); return std::max(1,int(unit.bottom)); }
void scroll_page(HWND page,panel_settings_data& data,int index,int target) {
    RECT client{}; GetClientRect(page,&client);
    target=std::clamp(target,0,std::max(0,data.content[index]-int(client.bottom)));
    const int delta=data.scroll[index]-target;
    if(delta) {
        data.scroll[index]=target;
        ScrollWindowEx(page,0,delta,nullptr,nullptr,nullptr,nullptr,SW_SCROLLCHILDREN|SW_INVALIDATE|SW_ERASE);
    }
    SCROLLINFO info{sizeof(info),SIF_POS}; info.nPos=target; SetScrollInfo(page,SB_VERT,&info,TRUE);
}
void layout_page_scrollbar(HWND page,panel_settings_data& data,int index) {
    RECT client{}; GetClientRect(page,&client);
    SCROLLINFO info{sizeof(info),SIF_RANGE|SIF_PAGE};
    info.nMax=std::max(0,data.content[index]-1); info.nPage=UINT(std::max(0L,LONG(client.bottom)));
    SetScrollInfo(page,SB_VERT,&info,TRUE);
    scroll_page(page,data,index,data.scroll[index]);
}
// The host's dark mode hooks theme the page's controls but not the page's own
// scrollbar. SetWindowTheme sends WM_THEMECHANGED, so apply only changes.
void theme_page_scrollbar(HWND page,panel_settings_data& data,int index) {
    const bool dark=bool(data.dark_mode);
    if(data.scroll_dark[index]==dark) return;
    data.scroll_dark[index]=dark;
    SetWindowTheme(page,dark?L"DarkMode_Explorer":L"Explorer",nullptr);
    RedrawWindow(page,nullptr,nullptr,RDW_FRAME|RDW_INVALIDATE);
}
// The themed client edges of edit boxes and lists differ by mode and Windows
// version. The dark one keeps a white inner line inside its 1px border, which
// made the controls look heavily framed, and darkens the border under the
// mouse until it almost disappears. Focus is a blue box in Windows 10, but
// light sides over a blue bottom line in Windows 11. So the inner line takes
// the control's background, and the outer line the panel's highlight color
// with focus, otherwise the theme's normal border color, also while hovered.
// A frame Panel Settings owns (below) has no theme border to keep when disabled.
void paint_settings_frame(HWND wnd,const dialog_theme& data,bool focused,bool owned) {
    if(HDC dc=GetWindowDC(wnd)) {
        RECT outer{}; GetWindowRect(wnd,&outer); OffsetRect(&outer,-outer.left,-outer.top);
        RECT inner=outer; InflateRect(&inner,-1,-1);
        wchar_t name[16]{}; GetClassNameW(wnd,name,16);
        const bool list=lstrcmpiW(name,WC_LISTBOXW)==0;
        const bool read_only=!IsWindowEnabled(wnd) || (GetWindowLongPtrW(wnd,GWL_STYLE)&ES_READONLY);
        // The dark mode hooks answer these with the control's background brush
        // and set the DC's background and text colors.
        auto brush=reinterpret_cast<HBRUSH>(SendMessageW(GetParent(wnd),list?WM_CTLCOLORLISTBOX:read_only?WM_CTLCOLORSTATIC:WM_CTLCOLOREDIT,
            reinterpret_cast<WPARAM>(dc),reinterpret_cast<LPARAM>(wnd)));
        if(brush) {
            FrameRect(dc,&inner,brush);
            if(focused) {
                SetDCBrushColor(dc,data.focus_border);
                FrameRect(dc,&outer,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            } else if(IsWindowEnabled(wnd) || owned) {
                // The themes' normal border, 0x7A7A7A, blends the background toward
                // the text: 144/255 from 0x202020 to 0xC0C0C0 in dark mode, and
                // 133/255 from white to black in light mode. Disabled, a quarter.
                LOGBRUSH solid{};
                const COLORREF background=brush==static_cast<HBRUSH>(GetStockObject(DC_BRUSH))?GetDCBrushColor(dc):
                    GetObjectW(brush,sizeof(solid),&solid) && solid.lbStyle==BS_SOLID?solid.lbColor:GetBkColor(dc);
                const COLORREF text=GetTextColor(dc);
                const unsigned weight=!IsWindowEnabled(wnd)?64:data.dark_mode?144:133;
                auto channel=[weight](unsigned a,unsigned b) { return (a*(255-weight)+b*weight+127)/255; };
                SetDCBrushColor(dc,RGB(channel(GetRValue(background),GetRValue(text)),channel(GetGValue(background),GetGValue(text)),
                    channel(GetBValue(background),GetBValue(text))));
                FrameRect(dc,&outer,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
        }
        ReleaseDC(wnd,dc);
    }
}
// Lists and multiline edit boxes have scrollbars in their client edge, so they
// keep it and repaint its border over the theme's. Light mode only repaints
// the focused border.
LRESULT CALLBACK settings_frame_proc(HWND wnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR settings) {
    if(msg==WM_NCDESTROY) { RemoveWindowSubclass(wnd,settings_frame_proc,id); return DefSubclassProc(wnd,msg,wp,lp); }
    const auto& data=*reinterpret_cast<const dialog_theme*>(settings);
    const bool focused=GetFocus()==wnd;
    if(msg!=WM_NCPAINT || (!data.dark_mode && !focused)) return DefSubclassProc(wnd,msg,wp,lp);
    const LRESULT result=DefSubclassProc(wnd,msg,wp,lp);
    paint_settings_frame(wnd,data,focused,false);
    return result;
}
// Windows 11 animates a themed border between states, painting frames that
// flickered over a border repainted only in WM_NCPAINT. Single-line edit boxes
// need no scrollbars, so their client edge is replaced by an equal 2px frame
// that only Panel Settings paints; without the edge the theme draws no border.
LRESULT CALLBACK settings_edit_frame_proc(HWND wnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR settings) {
    if(msg==WM_NCDESTROY) { RemoveWindowSubclass(wnd,settings_edit_frame_proc,id); return DefSubclassProc(wnd,msg,wp,lp); }
    const auto& data=*reinterpret_cast<const dialog_theme*>(settings);
    switch(msg) {
    case WM_NCCALCSIZE: {
        const LRESULT result=DefSubclassProc(wnd,msg,wp,lp);
        InflateRect(wp?&reinterpret_cast<NCCALCSIZE_PARAMS*>(lp)->rgrc[0]:reinterpret_cast<RECT*>(lp),-2,-2);
        return result;
    }
    case WM_NCPAINT: paint_settings_frame(wnd,data,GetFocus()==wnd,true); return 0;
    case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ENABLE: case WM_THEMECHANGED: {
        const LRESULT result=DefSubclassProc(wnd,msg,wp,lp);
        // The control still has focus during WM_KILLFOCUS.
        paint_settings_frame(wnd,data,msg!=WM_KILLFOCUS && GetFocus()==wnd,true);
        return result;
    }
    }
    return DefSubclassProc(wnd,msg,wp,lp);
}
BOOL CALLBACK frame_settings_control(HWND child,LPARAM settings) {
    wchar_t name[16]{}; GetClassNameW(child,name,16);
    const bool edit=lstrcmpiW(name,WC_EDITW)==0;
    if(!(edit || lstrcmpiW(name,WC_LISTBOXW)==0) || !(GetWindowLongPtrW(child,GWL_EXSTYLE)&WS_EX_CLIENTEDGE)) return TRUE;
    if(edit && !(GetWindowLongPtrW(child,GWL_STYLE)&(ES_MULTILINE|WS_HSCROLL|WS_VSCROLL))) {
        SetWindowSubclass(child,settings_edit_frame_proc,2,DWORD_PTR(settings));
        SetWindowLongPtrW(child,GWL_EXSTYLE,GetWindowLongPtrW(child,GWL_EXSTYLE)&~WS_EX_CLIENTEDGE);
        SetWindowPos(child,nullptr,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE|SWP_FRAMECHANGED);
    } else SetWindowSubclass(child,settings_frame_proc,2,DWORD_PTR(settings));
    return TRUE;
}
// The rename and New autoplaylist dialogs follow the host's dark mode like
// Panel Settings, with the same edit box borders. The caller keeps the theme
// alive until the dialog has closed.
void theme_dialog(HWND wnd,dialog_theme* theme) {
    if(!theme) return;
    theme->dark_mode.AddDialogWithControls(wnd);
    EnumChildWindows(wnd,frame_settings_control,reinterpret_cast<LPARAM>(theme));
}
LRESULT CALLBACK page_child_proc(HWND wnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR) {
    if(msg==WM_NCDESTROY) { RemoveWindowSubclass(wnd,page_child_proc,id); return DefSubclassProc(wnd,msg,wp,lp); }
    // Reveal controls reached with keyboard navigation (Tab/arrows), never on
    // mouse clicks or post-click focus transfers, so clicking controls on a
    // scrolled page never jumps the page scrollbar back to the top.
    // The wheel scrolls the page unless the control can scroll itself; closed
    // dropdowns never change their value.
    if(msg==WM_SETFOCUS) {
        const bool mouse_down=(GetKeyState(VK_LBUTTON)&0x8000) || (GetKeyState(VK_RBUTTON)&0x8000) || (GetKeyState(VK_MBUTTON)&0x8000);
        const bool key_nav=(GetKeyState(VK_TAB)&0x8000) || (GetKeyState(VK_UP)&0x8000) || (GetKeyState(VK_DOWN)&0x8000) ||
                           (GetKeyState(VK_LEFT)&0x8000) || (GetKeyState(VK_RIGHT)&0x8000);
        if(!mouse_down && key_nav)
            PostMessageW(GetParent(wnd),page_reveal_message,reinterpret_cast<WPARAM>(wnd),0);
    }
    if(msg==WM_MOUSEWHEEL) {
        wchar_t name[32]{}; GetClassNameW(wnd,name,32);
        const bool combo=lstrcmpiW(name,WC_COMBOBOXW)==0;
        if((combo && !SendMessageW(wnd,CB_GETDROPPEDSTATE,0,0)) || (!combo && !(GetWindowLongPtrW(wnd,GWL_STYLE)&WS_VSCROLL)))
            return SendMessageW(GetParent(wnd),msg,wp,lp);
    }
    return DefSubclassProc(wnd,msg,wp,lp);
}
BOOL CALLBACK subclass_page_child(HWND child,LPARAM) { SetWindowSubclass(child,page_child_proc,1,0); return TRUE; }
bool page_scroll_message(HWND page,panel_settings_data& data,int index,UINT msg,WPARAM wp) {
    // The hooks send WM_THEMECHANGED when the host switches dark mode.
    if(msg==WM_THEMECHANGED) { theme_page_scrollbar(page,data,index); return false; }
    if(msg!=WM_VSCROLL && msg!=WM_MOUSEWHEEL && msg!=page_reveal_message) return false;
    RECT client{}; GetClientRect(page,&client);
    const int line=page_line(page);
    if(msg==WM_VSCROLL) {
        SCROLLINFO info{sizeof(info),SIF_ALL}; GetScrollInfo(page,SB_VERT,&info);
        int target=data.scroll[index];
        switch(LOWORD(wp)) {
        case SB_LINEUP: target-=line; break;
        case SB_LINEDOWN: target+=line; break;
        case SB_PAGEUP: target-=int(client.bottom); break;
        case SB_PAGEDOWN: target+=int(client.bottom); break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: target=info.nTrackPos; break;
        case SB_TOP: target=0; break;
        case SB_BOTTOM: target=data.content[index]; break;
        default: return true;
        }
        scroll_page(page,data,index,target); return true;
    }
    if(msg==WM_MOUSEWHEEL) {
        UINT lines=3; SystemParametersInfoW(SPI_GETWHEELSCROLLLINES,0,&lines,0);
        const int distance=lines==WHEEL_PAGESCROLL?int(client.bottom):int(std::min(lines,100U))*line;
        scroll_page(page,data,index,data.scroll[index]-MulDiv(GET_WHEEL_DELTA_WPARAM(wp),distance,WHEEL_DELTA));
        return true;
    }
    if(msg==page_reveal_message) {
        const HWND child=reinterpret_cast<HWND>(wp);
        if(!IsWindow(child) || GetParent(child)!=page) return true;
        RECT rect{}; GetWindowRect(child,&rect); MapWindowPoints(nullptr,page,reinterpret_cast<POINT*>(&rect),2);
        if(rect.top<0) scroll_page(page,data,index,data.scroll[index]+int(rect.top)-line);
        else if(rect.bottom>client.bottom) scroll_page(page,data,index,data.scroll[index]+int(rect.bottom-client.bottom)+line);
        return true;
    }
    return false;
}
int list_item_data(HWND list,int item) { return item>=0?int(SendMessageW(list,LB_GETITEMDATA,item,0)):-1; }
int find_list_item(HWND list,int data) {
    const int count=int(SendMessageW(list,LB_GETCOUNT,0,0));
    for(int i=0;i<count;++i) if(list_item_data(list,i)==data) return i;
    return -1;
}
void relabel_list_item(HWND list,int data,const std::wstring& label) {
    const int item=find_list_item(list,data); if(item<0) return;
    const bool selected=SendMessageW(list,LB_GETCURSEL,0,0)==item;
    SendMessageW(list,LB_DELETESTRING,item,0);
    SendMessageW(list,LB_INSERTSTRING,item,reinterpret_cast<LPARAM>(label.c_str()));
    SendMessageW(list,LB_SETITEMDATA,item,data);
    if(selected) SendMessageW(list,LB_SETCURSEL,item,0);
}
// The item that takes a deleted entry's place: the next one, else the previous.
int list_neighbour(HWND list,int data) {
    const int item=find_list_item(list,data), count=int(SendMessageW(list,LB_GETCOUNT,0,0));
    if(item<0) return -1;
    return item+1<count?list_item_data(list,item+1):item>0?list_item_data(list,item-1):-1;
}
void fill_settings_list(HWND list,const std::vector<std::wstring>& labels,const std::vector<size_t>& order,int select) {
    // Refilling starts again at the first item; keep the previous top, so
    // selecting a visible entry does not scroll the list.
    const auto top=SendMessageW(list,LB_GETTOPINDEX,0,0);
    SendMessageW(list,WM_SETREDRAW,FALSE,0);
    SendMessageW(list,LB_RESETCONTENT,0,0);
    int selected=order.empty()?-1:0;
    for(const size_t index:order) {
        const int item=int(SendMessageW(list,LB_ADDSTRING,0,reinterpret_cast<LPARAM>(labels[index].c_str())));
        SendMessageW(list,LB_SETITEMDATA,item,LPARAM(index));
        if(int(index)==select) selected=item;
    }
    if(top>0) SendMessageW(list,LB_SETTOPINDEX,WPARAM(top),0);
    SendMessageW(list,LB_SETCURSEL,selected,0); // Scrolls only to show a hidden selection.
    SendMessageW(list,WM_SETREDRAW,TRUE,0); InvalidateRect(list,nullptr,TRUE);
}

bool built_in_ref(const std::string& ref) {
    const auto catalog=defaults();
    return std::any_of(catalog.begin(),catalog.end(),[&](const auto& c){return c.ref==ref;});
}
bool is_generated_column(const column& c) {
    return c.state || c.ref=="Cover" || c.ref=="ArtistArt" || c.ref=="Index";
}
bool& column_visible_for_view(column& c,bool grouped_view,bool current_is_grouped) {
    return grouped_view==current_is_grouped ? c.visible : c.other_visible;
}
bool column_visible_for_view(const column& c,bool grouped_view,bool current_is_grouped) {
    return grouped_view==current_is_grouped ? c.visible : c.other_visible;
}
int& column_percent_for_view(column& c,bool grouped_view,bool current_is_grouped) {
    return grouped_view==current_is_grouped ? c.percent : c.other_percent;
}
// Loading a layout restores missing built-ins as hidden entries, so a built-in
// can be deleted only while another column still supplies its semantic ref.
const wchar_t* column_delete_problem(const std::vector<column>& columns,size_t index) {
    const auto& c=columns[index];
    if(built_in_ref(c.ref) && std::count_if(columns.begin(),columns.end(),[&](const auto& other){return other.ref==c.ref;})==1)
        return L"Built-in columns stay in the catalog. Uncheck its view checkboxes to hide it.";
    if(c.visible && std::count_if(columns.begin(),columns.end(),[](const auto& other){return other.visible;})==1)
        return L"At least one column must remain visible in each view.";
    if(c.other_visible && std::count_if(columns.begin(),columns.end(),[](const auto& other){return other.other_visible;})==1)
        return L"At least one column must remain visible in each view.";
    return nullptr;
}
enum columns_table_col : int {
    col_tbl_title = 0,
    col_tbl_ungrouped = 1,
    col_tbl_grouped = 2,
    col_tbl_sort = 3,
    col_tbl_ref = 4,
    col_tbl_align = 5,
    col_tbl_weight = 6,
    col_tbl_lock = 7,
    col_tbl_width = 8
};
constexpr const wchar_t* columns_align_names[3]={L"Left",L"Right",L"Center"};
struct columns_lv_header_def { const wchar_t* label; const wchar_t* tip; int fmt; };
constexpr columns_lv_header_def columns_table_defs[modern_playlist::columns_table_count]={
    {L"Title",L"Title \u2014 Column header name (click selected title, double-click, or press F2 to edit)",LVCFMT_LEFT},
    {L"Ungrouped",L"Ungrouped \u2014 Show in ungrouped view",LVCFMT_CENTER},
    {L"Grouped",L"Grouped \u2014 Show in grouped view",LVCFMT_CENTER},
    {L"Sort",L"Sort \u2014 Show in sort menu",LVCFMT_CENTER},
    {L"Semantic ref",L"Semantic ref \u2014 Built-in role or custom identifier (click to edit)",LVCFMT_LEFT},
    {L"Alignment",L"Alignment \u2014 Text alignment (click to choose Left, Right, or Center)",LVCFMT_LEFT},
    {L"Width weight (%)",L"Width weight (%) \u2014 Share of remaining width when unlocked (0\u2013100)",LVCFMT_RIGHT},
    {L"Lock column width",L"Lock column width \u2014 Keep fixed pixel width when resizing",LVCFMT_CENTER},
    {L"Column width (px)",L"Column width (px) \u2014 Fixed logical width when locked (1\u20134000 px)",LVCFMT_RIGHT}
};
int column_display_percent(const column& c) {
    return c.visible ? c.percent : (c.other_visible && c.other_percent>0 ? c.other_percent : c.percent);
}
int column_display_width(const column& c) {
    return c.fixed_width>0 ? c.fixed_width : (c.visible ? c.width : (c.other_visible ? c.other_width : c.width));
}
int columns_lv_data(HWND list,int row) {
    if(row<0) return -1;
    LVITEMW item{}; item.mask=LVIF_PARAM; item.iItem=row;
    return ListView_GetItem(list,&item)?int(item.lParam):-1;
}
int columns_lv_selected_row(HWND list) {
    return ListView_GetNextItem(list,-1,LVNI_SELECTED);
}
int columns_lv_find(HWND list,int col_index) {
    const int count=ListView_GetItemCount(list);
    for(int i=0;i<count;++i) if(columns_lv_data(list,i)==col_index) return i;
    return -1;
}
int columns_lv_neighbour(HWND list,int col_index) {
    const int row=columns_lv_find(list,col_index), count=ListView_GetItemCount(list);
    if(row<0) return -1;
    return row+1<count?columns_lv_data(list,row+1):row>0?columns_lv_data(list,row-1):-1;
}
bool columns_lv_cell_rect(HWND list,int row,int sub,RECT& rc) {
    if(!list || row<0 || sub<0 || sub>=modern_playlist::columns_table_count) return false;
    if(!ListView_GetSubItemRect(list,row,sub,LVIR_BOUNDS,&rc)) return false;
    if(sub==0) {
        // Native SysListView32 returns the full row width for subitem 0; clamp to column 0's width.
        const int col0_w=ListView_GetColumnWidth(list,0);
        if(col0_w>0) rc.right=rc.left+col0_w;
    }
    return true;
}
// Use LVM_SETITEM (not LVM_SETITEMTEXT) so foobar2000's dark-mode CListControl
// ListView substitution receives subitem text updates cleanly too.
void columns_lv_set_text(HWND list,int row,int sub,const std::wstring& text) {
    if(!list || row<0) return;
    std::wstring buf=text;
    LVITEMW item{}; item.mask=LVIF_TEXT; item.iItem=row; item.iSubItem=sub;
    item.pszText=buf.data();
    ListView_SetItem(list,&item);
}
void update_columns_lv_row(HWND list,int row,const column& c) {
    if(!list || row<0) return;
    columns_lv_set_text(list,row,col_tbl_title,wide(c.title.c_str()));
    columns_lv_set_text(list,row,col_tbl_ref,wide(c.ref.c_str()));
    ListView_RedrawItems(list,row,row);
}
void sync_columns_header_tooltips(HWND list,HWND tip,HWND cached_hdr=nullptr) {
    if(!list || !tip || !IsWindow(tip)) return;
    HWND hdr=cached_hdr?cached_hdr:ListView_GetHeader(list);
    if(!hdr || !IsWindow(hdr)) return;
    for(int i=0;i<modern_playlist::columns_table_count;++i) {
        RECT hr{};
        if(Header_GetItemRect(hdr,i,&hr)) {
            TOOLINFOW ti{sizeof(ti)};
            ti.hwnd=hdr; ti.uId=UINT_PTR(i+1); ti.rect=hr;
            SendMessageW(tip,TTM_NEWTOOLRECTW,0,reinterpret_cast<LPARAM>(&ti));
        }
    }
}
void flush_inline_column_trash(panel_settings_data& data) {
    auto trash=std::move(data.columns_inline_trash_);
    data.columns_inline_trash_.clear();
    for(HWND w:trash) if(w && IsWindow(w)) DestroyWindow(w);
}
void defer_destroy_inline_column_editor(HWND page,panel_settings_data& data,HWND target,bool refocus_list) {
    if(target==data.columns_inline_edit_) data.columns_inline_edit_=nullptr;
    if(target==data.columns_inline_combo_) data.columns_inline_combo_=nullptr;
    data.columns_inline_row_=-1;
    data.columns_inline_col_=-1;
    data.columns_inline_sub_=-1;
    data.columns_inline_combo_ok_=false;
    if(refocus_list) data.columns_inline_refocus_list_=true;
    if(target && IsWindow(target)) {
        ShowWindow(target,SW_HIDE);
        data.columns_inline_trash_.push_back(target);
        PostMessageW(page,columns_close_inline_message,0,0);
    }
}
void destroy_inline_column_editors(panel_settings_data& data) {
    HWND edit=data.columns_inline_edit_;
    HWND combo=data.columns_inline_combo_;
    data.columns_inline_edit_=nullptr;
    data.columns_inline_combo_=nullptr;
    data.columns_inline_row_=-1;
    data.columns_inline_col_=-1;
    data.columns_inline_sub_=-1;
    data.columns_inline_combo_ok_=false;
    data.columns_inline_refocus_list_=false;
    if(edit && IsWindow(edit)) DestroyWindow(edit);
    if(combo && IsWindow(combo)) DestroyWindow(combo);
}
bool parse_inline_uint(const std::wstring& raw,unsigned& out) {
    size_t start=0, end=raw.size();
    while(start<end && (raw[start]==L' ' || raw[start]==L'\t')) ++start;
    while(end>start && (raw[end-1]==L' ' || raw[end-1]==L'\t')) --end;
    if(start>=end || end-start>6) return false;
    unsigned v=0;
    for(size_t i=start;i<end;++i) {
        if(raw[i]<L'0' || raw[i]>L'9') return false;
        v=v*10+unsigned(raw[i]-L'0');
    }
    out=v;
    return true;
}
void fill_column_list(HWND page,panel_settings_data& data,int select);
bool commit_inline_column_editor(HWND page,panel_settings_data& data,bool show_error,bool defer_destroy=false,bool* title_changed_out=nullptr) {
    if(title_changed_out) *title_changed_out=false;
    if(data.columns_inline_committing_) return true;
    struct guard_t { bool& flag; ~guard_t() { flag=false; } } guard{data.columns_inline_committing_};
    data.columns_inline_committing_=true;
    HWND list=GetDlgItem(page,IDC_SETTINGS_LIST);
    if(HWND combo=data.columns_inline_combo_) {
        const bool had_focus=IsWindow(combo) && (GetFocus()==combo || IsChild(combo,GetFocus()));
        if(IsWindow(combo) && data.columns_inline_combo_ok_ &&
           data.columns_inline_col_>=0 && size_t(data.columns_inline_col_)<data.state.columns.size()) {
            const int sel=int(SendMessageW(combo,CB_GETCURSEL,0,0));
            if(sel>=0 && sel<=2) {
                auto& c=data.state.columns[size_t(data.columns_inline_col_)];
                if(c.align!=sel) {
                    c.align=sel;
                    data.columns_changed=true;
                }
                const int row=columns_lv_find(list,data.columns_inline_col_);
                if(row>=0) update_columns_lv_row(list,row,c);
            }
        }
        if(defer_destroy) {
            defer_destroy_inline_column_editor(page,data,combo,had_focus);
        } else {
            destroy_inline_column_editors(data);
        }
        return true;
    }
    HWND edit=data.columns_inline_edit_;
    if(!edit || !IsWindow(edit)) { destroy_inline_column_editors(data); return true; }
    const int col_idx=data.columns_inline_col_;
    const int sub=data.columns_inline_sub_;
    if(col_idx<0 || size_t(col_idx)>=data.state.columns.size()) {
        if(defer_destroy) defer_destroy_inline_column_editor(page,data,edit,false);
        else destroy_inline_column_editors(data);
        return true;
    }
    auto& columns=data.state.columns;
    auto& c=columns[size_t(col_idx)];
    const std::wstring raw=window_text(edit);
    const wchar_t* err_msg=nullptr;
    if(sub==col_tbl_title) {
        const std::string title=utf8(raw);
        if(title.empty()) err_msg=L"Enter a column title.";
        else if(c.title!=title) {
            c.title=title;
            data.columns_changed=true;
            if(title_changed_out) *title_changed_out=true;
        }
    } else if(sub==col_tbl_ref) {
        std::string ref=utf8(raw);
        if(ref.empty()) ref="Text";
        if(ref.size()>64) err_msg=L"Enter a semantic ref of at most 64 characters.";
        else if(c.ref!=ref) {
            c.ref=ref;
            c.state=(ref=="State");
            data.columns_changed=true;
            EnableWindow(GetDlgItem(page,IDC_SETTINGS_DELETE),!column_delete_problem(columns,size_t(col_idx)));
        }
    } else if(sub==col_tbl_weight) {
        unsigned weight=0;
        if(!parse_inline_uint(raw,weight) || weight>100) err_msg=L"Enter a width weight from 0 to 100.";
        else {
            const int prev_shown=column_display_percent(c)/100;
            if(int(weight)!=prev_shown) {
                const int bp=int(weight)*100;
                if(c.visible) c.percent=bp?bp:1000;
                else if(c.other_visible) { c.other_percent=bp?bp:1000; c.percent=bp; }
                else c.percent=bp;
                data.columns_changed=true;
            }
        }
    } else if(sub==col_tbl_width) {
        unsigned fixed_val=0;
        if(!parse_inline_uint(raw,fixed_val) || fixed_val<1 || fixed_val>4000) err_msg=L"Enter a locked column width from 1 to 4000 pixels.";
        else if(c.fixed_width!=int(fixed_val)) {
            c.fixed_width=int(fixed_val);
            if(c.lock_width) c.width=std::clamp(int(fixed_val),32,4000);
            data.columns_changed=true;
        }
    }
    if(err_msg) {
        if(show_error) {
            select_settings_page(GetParent(page),data,1);
            MessageBoxW(page,err_msg,L"Playlist column",MB_OK|MB_ICONINFORMATION);
            if(IsWindow(edit)) { SetFocus(edit); SendMessageW(edit,EM_SETSEL,0,-1); }
            return false;
        }
        // On focus loss, discard invalid intermediate text and preserve the previous valid value.
    }
    const int row=columns_lv_find(list,col_idx);
    if(row>=0) update_columns_lv_row(list,row,c);
    if(defer_destroy) {
        defer_destroy_inline_column_editor(page,data,edit,false);
    } else {
        destroy_inline_column_editors(data);
    }
    return true;
}
void start_inline_column_edit(HWND page,panel_settings_data& data,int row,int col_idx,int sub);
LRESULT CALLBACK columns_inline_edit_proc(HWND wnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR ref) {
    if(msg==WM_NCDESTROY) { RemoveWindowSubclass(wnd,columns_inline_edit_proc,id); return DefSubclassProc(wnd,msg,wp,lp); }
    auto* data=reinterpret_cast<panel_settings_data*>(ref);
    HWND list=GetParent(wnd);
    HWND page=list?GetParent(list):nullptr;
    if(msg==WM_NCCALCSIZE) {
        const LRESULT r=DefSubclassProc(wnd,msg,wp,lp);
        InflateRect(wp?&reinterpret_cast<NCCALCSIZE_PARAMS*>(lp)->rgrc[0]:reinterpret_cast<RECT*>(lp),-1,-1);
        return r;
    }
    if(msg==WM_NCPAINT && data) {
        if(HDC dc=GetWindowDC(wnd)) {
            RECT outer{}; GetWindowRect(wnd,&outer); OffsetRect(&outer,-outer.left,-outer.top);
            SetDCBrushColor(dc,data->focus_border);
            FrameRect(dc,&outer,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            ReleaseDC(wnd,dc);
        }
        return 0;
    }
    if(msg==WM_GETDLGCODE) return DLGC_WANTALLKEYS;
    if(msg==WM_CHAR && (wp==VK_RETURN || wp==VK_ESCAPE || wp==VK_TAB)) return 0;
    if(msg==WM_KEYDOWN && data && page) {
        if(wp==VK_RETURN) {
            const int saved_col=data->columns_inline_col_;
            bool title_changed=false;
            if(commit_inline_column_editor(page,*data,true,false,&title_changed)) {
                if(title_changed && saved_col>=0) fill_column_list(page,*data,saved_col);
                if(list) SetFocus(list);
            }
            return 0;
        }
        if(wp==VK_ESCAPE) {
            destroy_inline_column_editors(*data);
            if(list) SetFocus(list);
            return 0;
        }
        if(wp==VK_TAB) {
            const int saved_col=data->columns_inline_col_;
            const int saved_sub=data->columns_inline_sub_;
            const bool backward=(GetKeyState(VK_SHIFT)&0x8000)!=0;
            bool title_changed=false;
            if(commit_inline_column_editor(page,*data,true,false,&title_changed)) {
                if(title_changed && saved_col>=0) fill_column_list(page,*data,saved_col);
                if(saved_col>=0 && size_t(saved_col)<data->state.columns.size()) {
                    const int next_sub=modern_playlist::next_columns_table_text_subitem(
                        saved_sub,data->state.columns[size_t(saved_col)].lock_width,backward);
                    PostMessageW(page,columns_edit_next_message,WPARAM(saved_col),LPARAM(next_sub));
                }
            }
            return 0;
        }
    }
    if(msg==WM_KILLFOCUS && data && page && !data->columns_inline_committing_ && data->columns_inline_edit_==wnd) {
        commit_inline_column_editor(page,*data,false,true);
    }
    return DefSubclassProc(wnd,msg,wp,lp);
}
LRESULT CALLBACK columns_inline_combo_proc(HWND wnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR ref) {
    if(msg==WM_NCDESTROY) { RemoveWindowSubclass(wnd,columns_inline_combo_proc,id); return DefSubclassProc(wnd,msg,wp,lp); }
    auto* data=reinterpret_cast<panel_settings_data*>(ref);
    HWND list=GetParent(wnd);
    HWND page=list?GetParent(list):nullptr;
    if(msg==WM_GETDLGCODE) return DLGC_WANTALLKEYS;
    if(msg==WM_KEYDOWN && wp==VK_ESCAPE && data && page) {
        SendMessageW(wnd,CB_SHOWDROPDOWN,FALSE,0);
        defer_destroy_inline_column_editor(page,*data,wnd,true);
        if(list) SetFocus(list);
        return 0;
    }
    return DefSubclassProc(wnd,msg,wp,lp);
}
void start_inline_column_edit(HWND page,panel_settings_data& data,int row,int col_idx,int sub) {
    HWND list=GetDlgItem(page,IDC_SETTINGS_LIST);
    if(!list || row<0 || col_idx<0 || size_t(col_idx)>=data.state.columns.size()) return;
    const auto& c=data.state.columns[size_t(col_idx)];
    if(sub==col_tbl_weight && c.lock_width) return;
    if(sub==col_tbl_width && !c.lock_width) return;
    if(sub!=col_tbl_title && sub!=col_tbl_ref && sub!=col_tbl_weight && sub!=col_tbl_width) return;
    if(data.columns_inline_edit_ && data.columns_inline_col_==col_idx && data.columns_inline_sub_==sub) {
        SetFocus(data.columns_inline_edit_);
        return;
    }
    if(!commit_inline_column_editor(page,data,true,false)) return;
    row=columns_lv_find(list,col_idx);
    if(row<0) return;
    ListView_EnsureVisible(list,row,FALSE);
    RECT cell{};
    if(!columns_lv_cell_rect(list,row,sub,cell)) return;
    RECT client{}; GetClientRect(list,&client);
    HWND hdr=ListView_GetHeader(list);
    int hdr_bottom=0;
    if(hdr && IsWindowVisible(hdr)) {
        RECT hrc{}; GetWindowRect(hdr,&hrc); MapWindowPoints(nullptr,list,reinterpret_cast<POINT*>(&hrc),2);
        hdr_bottom=std::max(0,int(hrc.bottom));
    }
    cell.left=std::clamp(cell.left,0L,client.right);
    cell.right=std::clamp(cell.right,cell.left,client.right);
    cell.top=std::clamp(cell.top,LONG(hdr_bottom),client.bottom);
    cell.bottom=std::clamp(cell.bottom,cell.top,client.bottom);
    if(cell.right-cell.left<12 || cell.bottom-cell.top<8) return;
    const bool numeric=(sub==col_tbl_weight || sub==col_tbl_width);
    const DWORD style=WS_CHILD|WS_VISIBLE|ES_AUTOHSCROLL|(numeric?(ES_NUMBER|ES_RIGHT):ES_LEFT);
    HWND edit=CreateWindowExW(0,WC_EDITW,L"",style,
        cell.left,cell.top,cell.right-cell.left,cell.bottom-cell.top,
        list,reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_COLUMNS_INLINE_EDIT)),core_api::get_my_instance(),nullptr);
    if(!edit) return;
    HFONT font=reinterpret_cast<HFONT>(SendMessageW(list,WM_GETFONT,0,0));
    if(!font) font=reinterpret_cast<HFONT>(SendMessageW(page,WM_GETFONT,0,0));
    if(font) SendMessageW(edit,WM_SETFONT,reinterpret_cast<WPARAM>(font),FALSE);
    const unsigned limit=sub==col_tbl_ref?64U:sub==col_tbl_weight?3U:sub==col_tbl_width?4U:16384U;
    SendMessageW(edit,EM_SETLIMITTEXT,limit,0);
    SendMessageW(edit,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(3,3));
    std::wstring init_text;
    if(sub==col_tbl_title) init_text=wide(c.title.c_str());
    else if(sub==col_tbl_ref) init_text=wide(c.ref.c_str());
    else if(sub==col_tbl_weight) init_text=std::to_wstring(std::max(0,column_display_percent(c)/100));
    else if(sub==col_tbl_width) init_text=std::to_wstring(std::max(1,column_display_width(c)));
    SetWindowTextW(edit,init_text.c_str());
    SetWindowSubclass(edit,columns_inline_edit_proc,12,reinterpret_cast<DWORD_PTR>(&data));
    SetWindowPos(edit,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_FRAMECHANGED|SWP_SHOWWINDOW);
    data.columns_inline_edit_=edit;
    data.columns_inline_row_=row;
    data.columns_inline_col_=col_idx;
    data.columns_inline_sub_=sub;
    SetFocus(edit);
    SendMessageW(edit,EM_SETSEL,0,-1);
}
void start_inline_column_combo(HWND page,panel_settings_data& data,int row,int col_idx) {
    HWND list=GetDlgItem(page,IDC_SETTINGS_LIST);
    if(!list || row<0 || col_idx<0 || size_t(col_idx)>=data.state.columns.size()) return;
    if(!commit_inline_column_editor(page,data,true,false)) return;
    row=columns_lv_find(list,col_idx);
    if(row<0) return;
    ListView_EnsureVisible(list,row,FALSE);
    RECT cell{};
    if(!columns_lv_cell_rect(list,row,col_tbl_align,cell)) return;
    RECT client{}; GetClientRect(list,&client);
    HWND hdr=ListView_GetHeader(list);
    int hdr_bottom=0;
    if(hdr && IsWindowVisible(hdr)) {
        RECT hrc{}; GetWindowRect(hdr,&hrc); MapWindowPoints(nullptr,list,reinterpret_cast<POINT*>(&hrc),2);
        hdr_bottom=std::max(0,int(hrc.bottom));
    }
    const int min_w=std::max(56,int(cell.right-cell.left));
    int left=std::clamp(int(cell.left),0,std::max(0,int(client.right)-min_w));
    int right=std::min(int(client.right),left+min_w);
    int top=std::clamp(int(cell.top),hdr_bottom,std::max(hdr_bottom,int(client.bottom)-12));
    int ch=std::max(16,int(cell.bottom-cell.top));
    if(right-left<24) return;
    HWND combo=CreateWindowExW(0,WC_COMBOBOXW,L"",
        WS_CHILD|WS_VISIBLE|CBS_DROPDOWNLIST|WS_TABSTOP,
        left,top,right-left,std::max(ch*5,110),
        list,reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_COLUMNS_INLINE_COMBO)),core_api::get_my_instance(),nullptr);
    if(!combo) return;
    HFONT font=reinterpret_cast<HFONT>(SendMessageW(list,WM_GETFONT,0,0));
    if(!font) font=reinterpret_cast<HFONT>(SendMessageW(page,WM_GETFONT,0,0));
    if(font) SendMessageW(combo,WM_SETFONT,reinterpret_cast<WPARAM>(font),FALSE);
    data.dark_mode.AddCtrlAuto(combo);
    for(auto* name:columns_align_names) SendMessageW(combo,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(name));
    SendMessageW(combo,CB_SETCURSEL,std::clamp(data.state.columns[size_t(col_idx)].align,0,2),0);
    SendMessageW(combo,CB_SETITEMHEIGHT,WPARAM(-1),std::max(10,ch-6));
    SetWindowSubclass(combo,columns_inline_combo_proc,13,reinterpret_cast<DWORD_PTR>(&data));
    SetWindowPos(combo,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_SHOWWINDOW);
    data.columns_inline_combo_=combo;
    data.columns_inline_row_=row;
    data.columns_inline_col_=col_idx;
    data.columns_inline_sub_=col_tbl_align;
    data.columns_inline_combo_ok_=false;
    SetFocus(combo);
    PostMessageW(combo,CB_SHOWDROPDOWN,TRUE,0);
}
int columns_table_dpi(HWND list) {
    HDC dc=list?GetDC(list):nullptr;
    const int dpi=dc?GetDeviceCaps(dc,LOGPIXELSX):96;
    if(dc) ReleaseDC(list,dc);
    return std::max(1,dpi);
}
void save_columns_table_widths(HWND list,int override_col=-1,int override_width=-1) {
    if(!list || !IsWindow(list)) return;
    const int dpi=columns_table_dpi(list);
    std::array<int,modern_playlist::columns_table_count> logical{};
    for(int i=0;i<modern_playlist::columns_table_count;++i) {
        const int phys=(i==override_col && override_width>0)
            ? override_width
            : std::max(1,ListView_GetColumnWidth(list,i));
        logical[size_t(i)]=std::clamp(MulDiv(phys,96,dpi),
            modern_playlist::columns_table_min_width,modern_playlist::columns_table_max_width);
    }
    cfg_columns_table_widths=modern_playlist::serialize_columns_table_widths(logical).c_str();
}
bool load_columns_table_widths(int dpi,std::array<int,modern_playlist::columns_table_count>& out) {
    std::array<int,modern_playlist::columns_table_count> logical{};
    if(!modern_playlist::deserialize_columns_table_widths(cfg_columns_table_widths.get().c_str(),logical))
        return false;
    const int safe_dpi=std::max(1,dpi);
    for(int i=0;i<modern_playlist::columns_table_count;++i)
        out[size_t(i)]=std::max(1,MulDiv(logical[size_t(i)],safe_dpi,96));
    return true;
}
void autofit_columns_table_column(HWND list,panel_settings_data& data,int col) {
    if(!list || !IsWindow(list) || col<0 || col>=modern_playlist::columns_table_count) return;
    HDC dc=GetDC(list);
    const int dpi=std::max(1,dc?GetDeviceCaps(dc,LOGPIXELSX):96);
    HFONT font=reinterpret_cast<HFONT>(SendMessageW(list,WM_GETFONT,0,0));
    if(!font) font=reinterpret_cast<HFONT>(SendMessageW(GetParent(list),WM_GETFONT,0,0));
    HGDIOBJ old_font=(dc && font)?SelectObject(dc,font):nullptr;
    auto spx=[dpi](int v) { return MulDiv(v,dpi,96); };
    auto measure=[dc](const wchar_t* s) -> int {
        if(!dc || !s || !*s) return 0;
        SIZE sz{}; GetTextExtentPoint32W(dc,s,int(wcslen(s)),&sz);
        return int(sz.cx);
    };
    RECT item_rc{};
    const int row_h=(ListView_GetItemCount(list)>0 && ListView_GetItemRect(list,0,&item_rc,LVIR_BOUNDS) && item_rc.bottom>item_rc.top)
        ? int(item_rc.bottom-item_rc.top) : spx(20);
    const int pad_x=std::max(4,row_h/4);
    const int checkbox_box=std::clamp(row_h*58/100,11,20);
    const int checkbox_w=std::max(spx(26),checkbox_box+spx(12));
    int content_w=0, extra_pad=0, floor_px=spx(26);
    if(col==col_tbl_title) {
        for(const auto& c:data.state.columns) content_w=std::max(content_w,measure(wide(c.title.c_str()).c_str()));
        extra_pad=spx(16); floor_px=spx(36);
    } else if(col==col_tbl_ref) {
        for(const auto& c:data.state.columns) content_w=std::max(content_w,measure(wide(c.ref.c_str()).c_str()));
        extra_pad=spx(16); floor_px=spx(36);
    } else if(col==col_tbl_align) {
        for(const auto& c:data.state.columns)
            content_w=std::max(content_w,measure(columns_align_names[std::clamp(c.align,0,2)]));
        if(content_w==0) content_w=measure(L"Center");
        const int chev_r=std::clamp(row_h/5,3,6);
        const double chev_t=std::max(1.0,chev_r/3.0);
        const auto chev=modern_playlist::chevron_icon(chev_r,chev_t,true,RGB(0,0,0));
        const int chev_slot=(chev?int(chev->width):(2*chev_r+2))+pad_x;
        extra_pad=pad_x+chev_slot+spx(6); floor_px=spx(44);
    } else if(col==col_tbl_weight) {
        for(const auto& c:data.state.columns) {
            const auto text=std::to_wstring(std::max(0,column_display_percent(c)/100))+L"%";
            content_w=std::max(content_w,measure(text.c_str()));
        }
        if(content_w==0) content_w=measure(L"100%");
        extra_pad=2*pad_x+spx(4); floor_px=spx(32);
    } else if(col==col_tbl_width) {
        for(const auto& c:data.state.columns) {
            const auto text=std::to_wstring(std::max(0,column_display_width(c)))+L" px";
            content_w=std::max(content_w,measure(text.c_str()));
        }
        if(content_w==0) content_w=measure(L"100 px");
        extra_pad=2*pad_x+spx(4); floor_px=spx(36);
    } else {
        floor_px=spx(26);
    }
    if(old_font) SelectObject(dc,old_font);
    if(dc) ReleaseDC(list,dc);
    const int target_w=modern_playlist::compute_columns_table_autofit_width(col,content_w,checkbox_w,extra_pad,floor_px);
    ListView_SetColumnWidth(list,col,target_w);
    sync_columns_header_tooltips(list,data.columns_header_tip_,data.columns_list_header_);
    data.columns_table_widths_dirty_=true;
    save_columns_table_widths(list);
}
LRESULT CALLBACK columns_header_proc(HWND wnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR ref) {
    if(msg==WM_NCDESTROY) { RemoveWindowSubclass(wnd,columns_header_proc,id); return DefSubclassProc(wnd,msg,wp,lp); }
    auto* data=reinterpret_cast<panel_settings_data*>(ref);
    const LRESULT r=DefSubclassProc(wnd,msg,wp,lp);
    if(data && (msg==HDM_SETITEMW || msg==HDM_SETITEMA || msg==HDM_LAYOUT || msg==WM_SIZE || msg==WM_WINDOWPOSCHANGED))
        sync_columns_header_tooltips(GetParent(wnd),data->columns_header_tip_,wnd);
    return r;
}
LRESULT CALLBACK columns_list_proc(HWND wnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR ref) {
    if(msg==WM_NCDESTROY) { RemoveWindowSubclass(wnd,columns_list_proc,id); return DefSubclassProc(wnd,msg,wp,lp); }
    auto* data=reinterpret_cast<panel_settings_data*>(ref);
    HWND page=GetParent(wnd);
    if(msg==WM_CTLCOLOREDIT || msg==WM_CTLCOLORLISTBOX || msg==WM_CTLCOLORSTATIC || msg==WM_CTLCOLORBTN)
        return page?SendMessageW(page,msg,wp,lp):DefSubclassProc(wnd,msg,wp,lp);
    if(msg==WM_COMMAND && (LOWORD(wp)==IDC_COLUMNS_INLINE_EDIT || LOWORD(wp)==IDC_COLUMNS_INLINE_COMBO))
        return page?SendMessageW(page,msg,wp,lp):0;
    if(msg==WM_NOTIFY && data && page) {
        auto* hdr=reinterpret_cast<NMHDR*>(lp);
        if(data->columns_list_header_ && hdr->hwndFrom==data->columns_list_header_) {
            if(hdr->code==HDN_DIVIDERDBLCLICKW || hdr->code==HDN_DIVIDERDBLCLICKA) {
                if(data->columns_inline_edit_ || data->columns_inline_combo_)
                    commit_inline_column_editor(page,*data,false,false);
                const int col=reinterpret_cast<const NMHEADERW*>(lp)->iItem;
                autofit_columns_table_column(wnd,*data,col);
                return 0;
            }
            if(hdr->code==HDN_BEGINTRACKW || hdr->code==HDN_BEGINTRACKA || hdr->code==HDN_TRACKW || hdr->code==HDN_TRACKA) {
                if(data->columns_inline_edit_ || data->columns_inline_combo_)
                    commit_inline_column_editor(page,*data,false,false);
            }
            const LRESULT r=DefSubclassProc(wnd,msg,wp,lp);
            if(hdr->code==HDN_ENDTRACKW || hdr->code==HDN_ENDTRACKA) {
                sync_columns_header_tooltips(wnd,data->columns_header_tip_,data->columns_list_header_);
                data->columns_table_widths_dirty_=true;
                const auto* nmh=reinterpret_cast<const NMHEADERW*>(lp);
                const int tracked_w=(nmh->pitem && (nmh->pitem->mask&HDI_WIDTH) && nmh->pitem->cxy>0)?nmh->pitem->cxy:-1;
                save_columns_table_widths(wnd,nmh->iItem,tracked_w);
            } else if(hdr->code==HDN_ITEMCHANGEDW || hdr->code==HDN_ITEMCHANGEDA) {
                sync_columns_header_tooltips(wnd,data->columns_header_tip_,data->columns_list_header_);
                if(data->columns_table_widths_dirty_) save_columns_table_widths(wnd);
            } else if(hdr->code==HDN_TRACKW || hdr->code==HDN_TRACKA) {
                sync_columns_header_tooltips(wnd,data->columns_header_tip_,data->columns_list_header_);
            }
            return r;
        }
    }
    if((msg==WM_HSCROLL || msg==WM_VSCROLL || msg==WM_MOUSEWHEEL || msg==WM_SIZE) && data && page) {
        if(data->columns_inline_edit_ || data->columns_inline_combo_)
            commit_inline_column_editor(page,*data,false,false);
        const LRESULT r=DefSubclassProc(wnd,msg,wp,lp);
        if(msg==WM_SIZE || msg==WM_HSCROLL) sync_columns_header_tooltips(wnd,data->columns_header_tip_,data->columns_list_header_);
        return r;
    }
    if(msg==WM_LBUTTONDOWN && data && page) {
        if(data->columns_inline_edit_ || data->columns_inline_combo_)
            commit_inline_column_editor(page,*data,false,false);
        LVHITTESTINFO hit{};
        hit.pt={GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        ListView_SubItemHitTest(wnd,&hit);
        data->columns_click_row_=hit.iItem;
        data->columns_click_was_selected_=hit.iItem>=0 && hit.iItem==columns_lv_selected_row(wnd);
    }
    if(msg==WM_KEYDOWN && wp==VK_F2 && data && page && data->column>=0) {
        const int row=columns_lv_find(wnd,data->column);
        if(row>=0) { start_inline_column_edit(page,*data,row,data->column,col_tbl_title); return 0; }
    }
    return DefSubclassProc(wnd,msg,wp,lp);
}
void init_columns_listview(HWND page,panel_settings_data& data) {
    HWND list=GetDlgItem(page,IDC_SETTINGS_LIST);
    if(!list) return;
    ListView_SetExtendedListViewStyle(list,LVS_EX_FULLROWSELECT|LVS_EX_DOUBLEBUFFER|LVS_EX_GRIDLINES|LVS_EX_INFOTIP);
    HDC dc=GetDC(list);
    const int dpi=dc?GetDeviceCaps(dc,LOGPIXELSX):96;
    HFONT font=reinterpret_cast<HFONT>(SendMessageW(list,WM_GETFONT,0,0));
    if(!font) font=reinterpret_cast<HFONT>(SendMessageW(page,WM_GETFONT,0,0));
    HGDIOBJ old_font=(dc && font)?SelectObject(dc,font):nullptr;
    auto spx=[dpi](int v) { return MulDiv(v,dpi,96); };
    auto measure=[dc](const wchar_t* s) -> int {
        if(!dc || !s || !*s) return 0;
        SIZE sz{}; GetTextExtentPoint32W(dc,s,int(wcslen(s)),&sz);
        return int(sz.cx);
    };
    const int pad=spx(12);
    const int hdr_pad=spx(22);
    const int checkbox_w=spx(30);
    int title_w=std::max(spx(108),measure(L"Artist Art")+spx(20));
    int ref_w=std::max({measure(L"Tracknumber"),measure(L"AlbumArtist"),measure(L"Playcount")});
    for(const auto& c:data.state.columns) {
        title_w=std::max(title_w,std::min(spx(140),measure(wide(c.title.c_str()).c_str())+pad));
        ref_w=std::max(ref_w,std::min(spx(100),measure(wide(c.ref.c_str()).c_str())));
    }
    ref_w+=pad;
    const int align_w=std::max({measure(L"Left"),measure(L"Right"),measure(L"Center")})+spx(16)+pad;
    const int weight_w=measure(L"100%")+pad;
    const int width_w=measure(L"4000 px")+pad;
    const std::array<int,modern_playlist::columns_table_count> content_widths{
        title_w,checkbox_w,checkbox_w,checkbox_w,ref_w,align_w,weight_w,checkbox_w,width_w
    };
    std::array<int,modern_playlist::columns_table_count> header_widths{};
    for(int i=0;i<modern_playlist::columns_table_count;++i) {
        header_widths[size_t(i)]=measure(columns_table_defs[i].label)+hdr_pad;
    }
    if(old_font) SelectObject(dc,old_font);
    if(dc) ReleaseDC(list,dc);
    RECT client{}; GetClientRect(list,&client);
    const int scroll_w=GetSystemMetrics(SM_CXVSCROLL);
    const int avail=std::max(0,int(client.right-client.left)-scroll_w-2);
    std::array<int,modern_playlist::columns_table_count> widths{};
    if(!load_columns_table_widths(dpi,widths))
        widths=modern_playlist::compute_columns_table_widths(avail,content_widths,header_widths);
    for(int i=0;i<modern_playlist::columns_table_count;++i) {
        LVCOLUMNW col{}; col.mask=LVCF_TEXT|LVCF_WIDTH|LVCF_FMT|LVCF_SUBITEM;
        col.pszText=const_cast<wchar_t*>(columns_table_defs[i].label);
        col.cx=widths[size_t(i)]; col.fmt=columns_table_defs[i].fmt; col.iSubItem=i;
        ListView_InsertColumn(list,i,&col);
    }
    SetWindowSubclass(list,columns_list_proc,10,reinterpret_cast<DWORD_PTR>(&data));
    HWND hdr=ListView_GetHeader(list);
    data.columns_list_header_=hdr;
    if(hdr) {
        SetWindowSubclass(hdr,columns_header_proc,11,reinterpret_cast<DWORD_PTR>(&data));
        HWND tip=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TRANSPARENT,TOOLTIPS_CLASSW,nullptr,
            WS_POPUP|TTS_NOPREFIX|TTS_ALWAYSTIP,CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,
            page,nullptr,core_api::get_my_instance(),nullptr);
        if(tip) {
            data.dark_mode.AddCtrlAuto(tip);
            SendMessageW(tip,TTM_SETMAXTIPWIDTH,0,400);
            SendMessageW(tip,TTM_SETDELAYTIME,TTDT_INITIAL,300);
            data.columns_header_tip_=tip;
            for(int i=0;i<modern_playlist::columns_table_count;++i) {
                RECT hr{};
                Header_GetItemRect(hdr,i,&hr);
                TOOLINFOW ti{sizeof(ti)};
                ti.uFlags=TTF_SUBCLASS;
                ti.hwnd=hdr; ti.uId=UINT_PTR(i+1); ti.rect=hr;
                ti.lpszText=const_cast<wchar_t*>(columns_table_defs[i].tip);
                SendMessageW(tip,TTM_ADDTOOLW,0,reinterpret_cast<LPARAM>(&ti));
            }
        }
    }
}
void draw_columns_lv_checkbox(HDC dc,const RECT& cell,bool checked,bool enabled,bool dark,COLORREF accent,COLORREF text_col,COLORREF bg_col) {
    const int ch=int(cell.bottom-cell.top), cw=int(cell.right-cell.left);
    if(ch<=4 || cw<8) return;
    auto mix_col=[](COLORREF a,COLORREF b,int pct) {
        return RGB((GetRValue(a)*(100-pct)+GetRValue(b)*pct)/100,
                   (GetGValue(a)*(100-pct)+GetGValue(b)*pct)/100,
                   (GetBValue(a)*(100-pct)+GetBValue(b)*pct)/100);
    };
    const int box=std::min(cw-4,std::clamp(ch*58/100,11,20));
    if(box<6) return;
    const int left=cell.left+(cw-box)/2;
    const int top=cell.top+(ch-box)/2;
    RECT r{left,top,left+box,top+box};
    const int saved=SaveDC(dc);
    if(!enabled) {
        const COLORREF dash_col=mix_col(bg_col,text_col,35);
        const int dw=std::max(4,box/2);
        const int cy=(r.top+r.bottom)/2;
        RECT dash{left+(box-dw)/2,cy,left+(box+dw)/2,cy+1};
        SetDCBrushColor(dc,dash_col);
        FillRect(dc,&dash,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    } else if(checked) {
        SetDCBrushColor(dc,accent);
        FillRect(dc,&r,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        const int luma=299*GetRValue(accent)+587*GetGValue(accent)+114*GetBValue(accent);
        const COLORREF check_ink=luma>=140000?RGB(0,0,0):RGB(255,255,255);
        const int icon_sz=std::max(8,box-2);
        const auto pixels=modern_playlist::state_check_icon(unsigned(icon_sz),check_ink);
        if(pixels) modern_playlist::draw_artwork_gdi(dc,*pixels,left+(box-icon_sz)/2,top+(box-icon_sz)/2,icon_sz,icon_sz);
    } else {
        const COLORREF border=mix_col(bg_col,text_col,dark?55:50);
        SetDCBrushColor(dc,border);
        FrameRect(dc,&r,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    RestoreDC(dc,saved);
}
void load_column_editor(HWND page,panel_settings_data& data,int index) {
    auto& columns=data.state.columns;
    data.loading=true;
    data.column=index>=0 && size_t(index)<columns.size()?index:-1;
    const column empty{};
    const auto& c=data.column>=0?columns[data.column]:empty;
    SetDlgItemTextW(page,IDC_PATTERN,wide(c.pattern.c_str()).c_str());
    SetDlgItemTextW(page,IDC_SECONDARY,wide(c.secondary_pattern.c_str()).c_str());
    SetDlgItemTextW(page,IDC_SORT_PATTERN,wide(c.sort_pattern.c_str()).c_str());
    for(int id:column_editor_controls) EnableWindow(GetDlgItem(page,id),data.column>=0);
    EnableWindow(GetDlgItem(page,IDC_SETTINGS_DELETE),data.column>=0 && !column_delete_problem(columns,size_t(data.column)));
    EnableWindow(GetDlgItem(page,IDC_SETTINGS_COPY),data.column>=0 && columns.size()<64);
    EnableWindow(GetDlgItem(page,IDC_SETTINGS_ADD),columns.size()<64);
    data.loading=false;
    update_column_preview(page,data.preview);
}
void fill_column_list(HWND page,panel_settings_data& data,int select) {
    destroy_inline_column_editors(data);
    const auto& columns=data.state.columns;
    std::vector<std::wstring> titles;
    for(const auto& c:columns) titles.push_back(wide(c.title.c_str()));
    std::vector<size_t> order(columns.size()); std::iota(order.begin(),order.end(),size_t(0));
    std::stable_sort(order.begin(),order.end(),[&](size_t a,size_t b){return natural_less(titles[a],titles[b]);});
    HWND list=GetDlgItem(page,IDC_SETTINGS_LIST);
    const int prev_top=ListView_GetTopIndex(list);
    data.loading=true;
    SendMessageW(list,WM_SETREDRAW,FALSE,0);
    ListView_DeleteAllItems(list);
    int selected_row=order.empty()?-1:0;
    for(size_t r=0;r<order.size();++r) {
        const size_t idx=order[r];
        const auto& c=columns[idx];
        LVITEMW item{}; item.mask=LVIF_TEXT|LVIF_PARAM;
        item.iItem=int(r); item.pszText=titles[idx].data(); item.lParam=LPARAM(idx);
        const int inserted=ListView_InsertItem(list,&item);
        columns_lv_set_text(list,inserted,col_tbl_ref,wide(c.ref.c_str()));
        if(int(idx)==select) selected_row=inserted;
    }
    if(selected_row>=0) {
        ListView_SetItemState(list,selected_row,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
        if(prev_top>0 && prev_top<int(order.size())) ListView_EnsureVisible(list,prev_top,FALSE);
        ListView_EnsureVisible(list,selected_row,FALSE);
    }
    SendMessageW(list,WM_SETREDRAW,TRUE,0);
    InvalidateRect(list,nullptr,TRUE);
    data.loading=false;
    load_column_editor(page,data,columns_lv_data(list,selected_row));
}
// Validate any active inline cell edit and the Selected column format fields,
// storing changes in the staged layout. Invalid input keeps focus on the field.
bool commit_column_editor(HWND page,panel_settings_data& data) {
    if(!commit_inline_column_editor(page,data,true,false)) return false;
    auto& columns=data.state.columns;
    if(data.column<0 || size_t(data.column)>=columns.size()) return true;
    auto edited=columns[data.column];
    const auto pattern=utf8(window_text(GetDlgItem(page,IDC_PATTERN)));
    const auto secondary=utf8(window_text(GetDlgItem(page,IDC_SECONDARY)));
    const auto sort=utf8(window_text(GetDlgItem(page,IDC_SORT_PATTERN)));
    const bool generated=is_generated_column(edited);
    auto compiles=[](const std::string& text) {
        titleformat_object::ptr script; return titleformat_compiler::get()->compile(script,text.c_str());
    };
    int failed=0;
    if(!generated && (pattern.empty() || !compiles(modern_playlist::column_display_pattern(pattern)))) failed=IDC_PATTERN;
    else if(!secondary.empty() && !compiles(modern_playlist::column_display_pattern(secondary))) failed=IDC_SECONDARY;
    else if(!sort.empty() && !compiles(sort)) failed=IDC_SORT_PATTERN;
    if(failed) {
        select_settings_page(GetParent(page),data,1);
        MessageBoxW(page,L"Enter valid title formats for this column.",L"Playlist column",MB_OK|MB_ICONINFORMATION);
        SetFocus(GetDlgItem(page,failed));
        return false;
    }
    if(edited.title.empty() || edited.ref.size()>64) {
        select_settings_page(GetParent(page),data,1);
        MessageBoxW(page,L"Enter a title and a semantic ref of at most 64 characters.",L"Playlist column",MB_OK|MB_ICONINFORMATION);
        HWND list=GetDlgItem(page,IDC_SETTINGS_LIST);
        const int row=columns_lv_find(list,data.column);
        if(row>=0) start_inline_column_edit(page,data,row,data.column,edited.title.empty()?col_tbl_title:col_tbl_ref);
        return false;
    }
    if(edited.lock_width && (edited.fixed_width<1 || edited.fixed_width>4000)) {
        select_settings_page(GetParent(page),data,1);
        MessageBoxW(page,L"Enter a locked column width from 1 to 4000 pixels.",L"Playlist column",MB_OK|MB_ICONINFORMATION);
        HWND list=GetDlgItem(page,IDC_SETTINGS_LIST);
        const int row=columns_lv_find(list,data.column);
        if(row>=0) start_inline_column_edit(page,data,row,data.column,col_tbl_width);
        return false;
    }
    edited.pattern=pattern; edited.secondary_pattern=secondary; edited.sort_pattern=sort;
    auto& current=columns[data.column];
    if(current.pattern!=edited.pattern || current.secondary_pattern!=edited.secondary_pattern || current.sort_pattern!=edited.sort_pattern) {
        current=std::move(edited); data.columns_changed=true;
    }
    return true;
}
INT_PTR CALLBACK columns_settings_dialog(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
    auto* data=reinterpret_cast<panel_settings_data*>(GetWindowLongPtrW(wnd,DWLP_USER));
    if(msg==WM_INITDIALOG) {
        data=reinterpret_cast<panel_settings_data*>(lp); SetWindowLongPtrW(wnd,DWLP_USER,lp);
        RECT client{}; GetClientRect(wnd,&client); data->content[1]=int(client.bottom);
        for(int id:{IDC_PATTERN,IDC_SECONDARY,IDC_SORT_PATTERN}) SendDlgItemMessageW(wnd,id,EM_SETLIMITTEXT,16384,0);
        // Apply dark-mode hooks BEFORE populating the ListView: CCoreDarkModeHooks
        // replaces SysListView32 with CListControl-Subst, which would discard any
        // columns, rows, or subclasses installed prior to AddDialogWithControls().
        data->dark_mode.AddDialogWithControls(wnd);
        init_columns_listview(wnd,*data);
        EnumChildWindows(wnd,subclass_page_child,0);
        fill_column_list(wnd,*data,data->initial_column);
        return TRUE;
    }
    if(msg==WM_DESTROY && data) {
        if(data->columns_table_widths_dirty_)
            save_columns_table_widths(GetDlgItem(wnd,IDC_SETTINGS_LIST));
        destroy_inline_column_editors(*data);
        flush_inline_column_trash(*data);
        data->columns_list_header_=nullptr;
        if(data->columns_header_tip_ && IsWindow(data->columns_header_tip_)) DestroyWindow(data->columns_header_tip_);
        data->columns_header_tip_=nullptr;
        return FALSE;
    }
    if(!data) return FALSE;
    if(msg==WM_SHOWWINDOW && !wp) {
        commit_inline_column_editor(wnd,*data,false,false);
        return FALSE;
    }
    if(msg==columns_close_inline_message) {
        HWND list=GetDlgItem(wnd,IDC_SETTINGS_LIST);
        const bool refocus=data->columns_inline_refocus_list_;
        data->columns_inline_refocus_list_=false;
        flush_inline_column_trash(*data);
        if(refocus && list && IsWindowVisible(wnd) && (!GetFocus() || GetFocus()==wnd)) SetFocus(list);
        return TRUE;
    }
    if(msg==columns_edit_next_message) {
        const int col_idx=int(wp), next_sub=int(lp);
        HWND list=GetDlgItem(wnd,IDC_SETTINGS_LIST);
        const int row=columns_lv_find(list,col_idx);
        if(row>=0) start_inline_column_edit(wnd,*data,row,col_idx,next_sub);
        return TRUE;
    }
    if(msg==page_load_message) {
        destroy_inline_column_editors(*data);
        data->column=-1; fill_column_list(wnd,*data,-1); return TRUE;
    }
    if(msg==WM_NOTIFY) {
        auto* hdr=reinterpret_cast<NMHDR*>(lp);
        HWND list=GetDlgItem(wnd,IDC_SETTINGS_LIST);
        if(hdr->idFrom==IDC_SETTINGS_LIST) {
            if(hdr->code==NM_CUSTOMDRAW) {
                auto* cd=reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
                if(cd->nmcd.dwDrawStage==CDDS_PREPAINT) { SetWindowLongPtrW(wnd,DWLP_MSGRESULT,CDRF_NOTIFYITEMDRAW); return TRUE; }
                if(cd->nmcd.dwDrawStage==CDDS_ITEMPREPAINT) { SetWindowLongPtrW(wnd,DWLP_MSGRESULT,CDRF_NOTIFYPOSTPAINT); return TRUE; }
                if(cd->nmcd.dwDrawStage==CDDS_ITEMPOSTPAINT) {
                    const int row=int(cd->nmcd.dwItemSpec);
                    const int col_idx=columns_lv_data(list,row);
                    if(col_idx>=0 && size_t(col_idx)<data->state.columns.size()) {
                        const auto& c=data->state.columns[size_t(col_idx)];
                        const bool cur_grouped=data->state.columns_view_grouped;
                        const bool dark=bool(data->dark_mode);
                        const COLORREF fg=dark?RGB(224,224,224):GetSysColor(COLOR_WINDOWTEXT);
                        const COLORREF bg=dark?RGB(32,32,32):GetSysColor(COLOR_WINDOW);
                        auto mix_col=[](COLORREF a,COLORREF b,int pct) {
                            return RGB((GetRValue(a)*(100-pct)+GetRValue(b)*pct)/100,
                                       (GetGValue(a)*(100-pct)+GetGValue(b)*pct)/100,
                                       (GetBValue(a)*(100-pct)+GetBValue(b)*pct)/100);
                        };
                        const COLORREF muted=mix_col(bg,fg,dark?48:45);
                        HDC dc=cd->nmcd.hdc;
                        const int saved=SaveDC(dc);
                        HFONT font=reinterpret_cast<HFONT>(SendMessageW(list,WM_GETFONT,0,0));
                        if(!font) font=reinterpret_cast<HFONT>(SendMessageW(wnd,WM_GETFONT,0,0));
                        if(font) SelectObject(dc,font);
                        SetBkMode(dc,TRANSPARENT);
                        RECT sub_rc{};
                        for(int sub:{col_tbl_ungrouped,col_tbl_grouped,col_tbl_sort,col_tbl_lock}) {
                            if(!columns_lv_cell_rect(list,row,sub,sub_rc)) continue;
                            bool checked=false, enabled=true;
                            if(sub==col_tbl_ungrouped) checked=column_visible_for_view(c,false,cur_grouped);
                            else if(sub==col_tbl_grouped) checked=column_visible_for_view(c,true,cur_grouped);
                            else if(sub==col_tbl_sort) { checked=c.show_in_sort; enabled=!is_generated_column(c); }
                            else if(sub==col_tbl_lock) checked=c.lock_width;
                            draw_columns_lv_checkbox(dc,sub_rc,checked,enabled,dark,data->focus_border,fg,bg);
                        }
                        if(columns_lv_cell_rect(list,row,col_tbl_align,sub_rc)) {
                            const int ch=int(sub_rc.bottom-sub_rc.top), cw=int(sub_rc.right-sub_rc.left);
                            const int pad_x=std::max(4,ch/4);
                            const int chev_r=std::clamp(ch/5,3,6);
                            const double chev_t=std::max(1.0,chev_r/3.0);
                            const auto chev=modern_playlist::chevron_icon(chev_r,chev_t,true,mix_col(bg,fg,65));
                            const int chev_slot=chev?int(chev->width)+pad_x:pad_x;
                            RECT txt_rc=sub_rc;
                            txt_rc.left+=pad_x;
                            txt_rc.right=std::max(txt_rc.left,sub_rc.right-chev_slot);
                            SetTextColor(dc,fg);
                            const wchar_t* align_lbl=columns_align_names[std::clamp(c.align,0,2)];
                            DrawTextW(dc,align_lbl,-1,&txt_rc,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
                            if(chev && cw>int(chev->width)+4) {
                                const int cx=sub_rc.right-pad_x-int(chev->width);
                                const int cy=sub_rc.top+(ch-int(chev->height))/2;
                                if(cx>=sub_rc.left) modern_playlist::draw_artwork_gdi(dc,*chev,cx,cy,int(chev->width),int(chev->height));
                            }
                        }
                        if(columns_lv_cell_rect(list,row,col_tbl_weight,sub_rc)) {
                            const int pad_x=std::max(4,int(sub_rc.bottom-sub_rc.top)/4);
                            RECT txt_rc=sub_rc; txt_rc.left+=pad_x; txt_rc.right=std::max(txt_rc.left,txt_rc.right-pad_x);
                            SetTextColor(dc,c.lock_width?muted:fg);
                            const auto text=std::to_wstring(std::max(0,column_display_percent(c)/100))+L"%";
                            DrawTextW(dc,text.c_str(),-1,&txt_rc,DT_RIGHT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
                        }
                        if(columns_lv_cell_rect(list,row,col_tbl_width,sub_rc)) {
                            const int pad_x=std::max(4,int(sub_rc.bottom-sub_rc.top)/4);
                            RECT txt_rc=sub_rc; txt_rc.left+=pad_x; txt_rc.right=std::max(txt_rc.left,txt_rc.right-pad_x);
                            SetTextColor(dc,c.lock_width?fg:muted);
                            const auto text=std::to_wstring(std::max(0,column_display_width(c)))+L" px";
                            DrawTextW(dc,text.c_str(),-1,&txt_rc,DT_RIGHT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
                        }
                        RestoreDC(dc,saved);
                    }
                    SetWindowLongPtrW(wnd,DWLP_MSGRESULT,CDRF_DODEFAULT); return TRUE;
                }
                return FALSE;
            }
            if(hdr->code==LVN_ITEMCHANGED && !data->loading) {
                auto* nmlv=reinterpret_cast<NMLISTVIEW*>(lp);
                if((nmlv->uChanged&LVIF_STATE) && (nmlv->uNewState&LVIS_SELECTED) && !(nmlv->uOldState&LVIS_SELECTED)) {
                    const int next=columns_lv_data(list,nmlv->iItem);
                    if(next!=data->column) {
                        if(!commit_column_editor(wnd,*data)) {
                            data->loading=true;
                            const int prev_row=columns_lv_find(list,data->column);
                            if(prev_row>=0) ListView_SetItemState(list,prev_row,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
                            data->loading=false;
                            return TRUE;
                        }
                        load_column_editor(wnd,*data,next);
                    }
                }
                return TRUE;
            }
            if((hdr->code==NM_CLICK || hdr->code==NM_DBLCLK) && !data->loading) {
                auto* act=reinterpret_cast<NMITEMACTIVATE*>(lp);
                LVHITTESTINFO hit{};
                if(hdr->code==NM_CLICK && act->iItem>=0) {
                    hit.iItem=act->iItem; hit.iSubItem=act->iSubItem;
                } else {
                    POINT pt{};
                    if(GetCursorPos(&pt)) { ScreenToClient(list,&pt); hit.pt=pt; }
                    else hit.pt=act->ptAction;
                    ListView_SubItemHitTest(list,&hit);
                }
                const int click_row=data->columns_click_row_;
                const bool was_selected=data->columns_click_was_selected_;
                data->columns_click_row_=-1;
                data->columns_click_was_selected_=false;
                if(hit.iItem<0) return FALSE;
                const int col_idx=columns_lv_data(list,hit.iItem);
                if(col_idx<0 || size_t(col_idx)>=data->state.columns.size()) return FALSE;
                if(col_idx!=data->column) {
                    if(!(ListView_GetItemState(list,hit.iItem,LVIS_SELECTED)&LVIS_SELECTED)) return TRUE;
                    if(!commit_column_editor(wnd,*data)) {
                        data->loading=true;
                        const int prev_row=columns_lv_find(list,data->column);
                        if(prev_row>=0) ListView_SetItemState(list,prev_row,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
                        data->loading=false;
                        return TRUE;
                    }
                    load_column_editor(wnd,*data,col_idx);
                }
                auto& columns=data->state.columns;
                auto& c=columns[size_t(col_idx)];
                const bool cur_grouped=data->state.columns_view_grouped;
                if(hit.iSubItem==col_tbl_title) {
                    if(hdr->code==NM_DBLCLK || (was_selected && click_row==hit.iItem))
                        start_inline_column_edit(wnd,*data,hit.iItem,col_idx,col_tbl_title);
                    return TRUE;
                }
                if(hit.iSubItem==col_tbl_ungrouped || hit.iSubItem==col_tbl_grouped) {
                    const bool target_grouped=hit.iSubItem==col_tbl_grouped;
                    bool& vis=column_visible_for_view(c,target_grouped,cur_grouped);
                    if(vis && std::count_if(columns.begin(),columns.end(),[&](const auto& other){return column_visible_for_view(other,target_grouped,cur_grouped);})==1) {
                        MessageBoxW(wnd,L"At least one column must remain visible in each view.",L"Playlist column",MB_OK|MB_ICONINFORMATION);
                        return TRUE;
                    }
                    vis=!vis;
                    if(vis && !column_percent_for_view(c,target_grouped,cur_grouped))
                        column_percent_for_view(c,target_grouped,cur_grouped)=1000;
                    data->columns_changed=true;
                    EnableWindow(GetDlgItem(wnd,IDC_SETTINGS_DELETE),!column_delete_problem(columns,size_t(col_idx)));
                    update_columns_lv_row(list,hit.iItem,c);
                    return TRUE;
                }
                if(hit.iSubItem==col_tbl_sort) {
                    if(is_generated_column(c)) return TRUE;
                    c.show_in_sort=!c.show_in_sort;
                    data->columns_changed=true;
                    update_columns_lv_row(list,hit.iItem,c);
                    return TRUE;
                }
                if(hit.iSubItem==col_tbl_ref) {
                    start_inline_column_edit(wnd,*data,hit.iItem,col_idx,col_tbl_ref);
                    return TRUE;
                }
                if(hit.iSubItem==col_tbl_align) {
                    start_inline_column_combo(wnd,*data,hit.iItem,col_idx);
                    return TRUE;
                }
                if(hit.iSubItem==col_tbl_weight) {
                    if(!c.lock_width) start_inline_column_edit(wnd,*data,hit.iItem,col_idx,col_tbl_weight);
                    return TRUE;
                }
                if(hit.iSubItem==col_tbl_lock) {
                    c.lock_width=!c.lock_width;
                    if(c.lock_width) {
                        if(c.fixed_width<=0) c.fixed_width=std::clamp(column_display_width(c),1,4000);
                        c.width=std::clamp(c.fixed_width,32,4000);
                    }
                    data->columns_changed=true;
                    update_columns_lv_row(list,hit.iItem,c);
                    return TRUE;
                }
                if(hit.iSubItem==col_tbl_width) {
                    if(c.lock_width) start_inline_column_edit(wnd,*data,hit.iItem,col_idx,col_tbl_width);
                    return TRUE;
                }
            }
        }
        return FALSE;
    }
    if(msg!=WM_COMMAND) return FALSE;
    const int command=LOWORD(wp), code=HIWORD(wp);
    if(command==IDC_COLUMNS_INLINE_COMBO && data->columns_inline_combo_) {
        if(code==CBN_SELENDOK) {
            data->columns_inline_combo_ok_=true;
            commit_inline_column_editor(wnd,*data,false,true);
            return TRUE;
        }
        if(code==CBN_SELENDCANCEL || code==CBN_CLOSEUP) {
            commit_inline_column_editor(wnd,*data,false,true);
            return TRUE;
        }
        if(code==CBN_KILLFOCUS && !SendMessageW(data->columns_inline_combo_,CB_GETDROPPEDSTATE,0,0)) {
            commit_inline_column_editor(wnd,*data,false,true);
            return TRUE;
        }
        return TRUE;
    }
    if(command==IDC_COLUMNS_INLINE_EDIT) return TRUE;
    if(command==IDCANCEL || command==IDOK) { SendMessageW(GetParent(wnd),WM_COMMAND,command,0); return TRUE; }
    if(data->loading) return FALSE;
    HWND list=GetDlgItem(wnd,IDC_SETTINGS_LIST);
    if(command==IDC_SETTINGS_ADD && code==BN_CLICKED) {
        if(!commit_column_editor(wnd,*data) || data->state.columns.size()>=64) return TRUE;
        column added{"New column","%title%",150}; added.percent=1000; added.shared_id=next_shared_id('c');
        added.other_visible=false; added.other_order=-1; added.other_width=150; added.other_percent=0;
        data->state.columns.push_back(std::move(added)); data->columns_changed=true;
        const int added_idx=int(data->state.columns.size())-1;
        fill_column_list(wnd,*data,added_idx);
        const int added_row=columns_lv_find(list,added_idx);
        if(added_row>=0) start_inline_column_edit(wnd,*data,added_row,added_idx,col_tbl_title);
        return TRUE;
    }
    if(command==IDC_SETTINGS_COPY && code==BN_CLICKED) {
        if(data->column<0 || !commit_column_editor(wnd,*data) || data->state.columns.size()>=64 || size_t(data->column)>=data->state.columns.size()) return TRUE;
        column copied=data->state.columns[size_t(data->column)];
        copied.title+=" (copy)";
        copied.shared_id=next_shared_id('c');
        copied.other_visible=false; copied.other_order=-1; copied.other_percent=0;
        data->state.columns.push_back(std::move(copied)); data->columns_changed=true;
        const int copied_idx=int(data->state.columns.size())-1;
        fill_column_list(wnd,*data,copied_idx);
        const int copied_row=columns_lv_find(list,copied_idx);
        if(copied_row>=0) start_inline_column_edit(wnd,*data,copied_row,copied_idx,col_tbl_title);
        return TRUE;
    }
    if(command==IDC_SETTINGS_DELETE && code==BN_CLICKED) {
        if(data->column<0) return TRUE;
        destroy_inline_column_editors(*data);
        const int index=data->column;
        if(const auto problem=column_delete_problem(data->state.columns,size_t(index))) {
            MessageBoxW(wnd,problem,L"Playlist column",MB_OK|MB_ICONINFORMATION); return TRUE;
        }
        // The deleted entry's unsaved edits are discarded, not validated.
        if(!data->state.columns[size_t(index)].shared_id.empty())
            data->deleted_column_ids.push_back(data->state.columns[size_t(index)].shared_id);
        int next=columns_lv_neighbour(list,index);
        data->state.columns.erase(data->state.columns.begin()+index); data->columns_changed=true; data->column=-1;
        if(!data->state.columns.empty() && std::none_of(data->state.columns.begin(),data->state.columns.end(),[](const auto& c){return c.other_visible;}))
            data->state.columns.front().other_visible=true;
        if(next>index) --next;
        fill_column_list(wnd,*data,next); SetFocus(list);
        return TRUE;
    }
    if(command==IDC_SETTINGS_RESET && code==BN_CLICKED) {
        destroy_inline_column_editors(*data);
        data->state.columns=defaults();
        data->deleted_column_ids.clear();
        bool dummy=false;
        modern_playlist::apply_column_catalog(load_shared_columns(),data->state.columns,dummy);
        data->columns_changed=true; data->column=-1;
        fill_column_list(wnd,*data,-1); return TRUE;
    }
    if(code==EN_CHANGE && (command==IDC_PATTERN || command==IDC_SECONDARY)) { update_column_preview(wnd,data->preview); return TRUE; }
    if(command==IDC_TF_HELP && code==BN_CLICKED) {
        ShellExecuteW(wnd,L"open",L"https://wiki.hydrogenaudio.org/index.php?title=Foobar2000:Title_Formatting_Reference",nullptr,nullptr,SW_SHOWNORMAL); return TRUE;
    }
    return FALSE;
}

std::wstring group_list_label(const modern_playlist::group_pattern& pattern) {
    const auto label=wide(pattern.label.c_str());
    return pattern.builtin?label+L"  (built-in)":label;
}
void load_group_appearance(HWND page,const modern_playlist::grouping_settings& groups) {
    SendDlgItemMessageW(page,IDC_GROUP_HEADER_ROWS,CB_SETCURSEL,std::clamp(groups.header_rows,2U,3U)-2,0);
    for(size_t i=0;i<groups.fonts.size();++i) {
        SendDlgItemMessageW(page,group_size_controls[i],CB_SETCURSEL,std::clamp(groups.fonts[i].size_offset,-2,4)+2,0);
        CheckDlgButton(page,group_bold_controls[i],groups.fonts[i].bold?BST_CHECKED:BST_UNCHECKED);
    }
}
// Header height and fonts are shared by every template and need no validation.
void read_group_appearance(HWND page,panel_settings_data& data) {
    auto& groups=data.state.groups;
    const auto rows=SendDlgItemMessageW(page,IDC_GROUP_HEADER_ROWS,CB_GETCURSEL,0,0);
    if(rows>=0 && rows<=1) groups.header_rows=unsigned(rows+2);
    for(size_t i=0;i<groups.fonts.size();++i) {
        const auto size=SendDlgItemMessageW(page,group_size_controls[i],CB_GETCURSEL,0,0);
        if(size>=0 && size<=6) groups.fonts[i].size_offset=int(size)-2;
        groups.fonts[i].bold=IsDlgButtonChecked(page,group_bold_controls[i])==BST_CHECKED;
    }
    data.appearance_changed=true;
}
// The third line's fields and fonts apply only to the Larger (three-row)
// header height. The fonts are shared, so they do not need a template.
constexpr int group_third_left=1320, group_third_right=1321;
void update_group_header_fields(HWND page,bool editing) {
    const bool headers=editing && IsDlgButtonChecked(page,IDC_GROUP_HEADERS)==BST_CHECKED;
    for(int id=1301;id<=1306;++id) EnableWindow(GetDlgItem(page,id),headers);
    const bool larger=SendDlgItemMessageW(page,IDC_GROUP_HEADER_ROWS,CB_GETCURSEL,0,0)==1;
    for(int id:{group_third_left,group_third_right}) EnableWindow(GetDlgItem(page,id),headers && larger);
    for(int id:{IDC_GROUP_LINE3_LEFT_SIZE,IDC_GROUP_LINE3_LEFT_BOLD,IDC_GROUP_LINE3_RIGHT_SIZE,IDC_GROUP_LINE3_RIGHT_BOLD})
        EnableWindow(GetDlgItem(page,id),larger);
}
void load_group_editor(HWND page,panel_settings_data& data,int index) {
    auto& patterns=data.state.groups.patterns;
    data.loading=true;
    data.group=index>=0 && size_t(index)<patterns.size()?index:-1;
    const modern_playlist::group_pattern empty{};
    const auto& pattern=data.group>=0?patterns[data.group]:empty;
    const std::string* fields[]={&pattern.label,&pattern.key,&pattern.l1,&pattern.r1,&pattern.l2,&pattern.r2,&pattern.sort_order,&pattern.playlist_filter};
    for(int i=0;i<8;++i) SetDlgItemTextW(page,1300+i,wide(fields[i]->c_str()).c_str());
    SetDlgItemTextW(page,group_third_left,wide(pattern.l3.c_str()).c_str());
    SetDlgItemTextW(page,group_third_right,wide(pattern.r3.c_str()).c_str());
    CheckDlgButton(page,IDC_GROUP_HEADERS,pattern.show_headers?BST_CHECKED:BST_UNCHECKED);
    for(int id:{1300,1307,int(IDC_GROUP_HEADERS)}) EnableWindow(GetDlgItem(page,id),data.group>=0);
    update_group_header_fields(page,data.group>=0);
    EnableWindow(GetDlgItem(page,IDC_SETTINGS_DELETE),data.group>=0 && patterns.size()>1);
    EnableWindow(GetDlgItem(page,IDC_SETTINGS_COPY),data.group>=0 && patterns.size()<64);
    EnableWindow(GetDlgItem(page,IDC_SETTINGS_ADD),patterns.size()<64);
    data.loading=false;
}
std::vector<size_t> group_list_order(const std::vector<modern_playlist::group_pattern>& patterns) {
    std::vector<size_t> order(patterns.size()); std::iota(order.begin(),order.end(),size_t(0));
    std::stable_sort(order.begin(),order.end(),[&](size_t a,size_t b) {
        if(patterns[a].builtin!=patterns[b].builtin) return patterns[a].builtin;
        return !patterns[a].builtin && natural_less(wide(patterns[a].label.c_str()),wide(patterns[b].label.c_str()));
    });
    return order;
}
void fill_group_list(HWND page,panel_settings_data& data,int select) {
    const auto& patterns=data.state.groups.patterns;
    std::vector<std::wstring> names, labels;
    for(const auto& pattern:patterns) { names.push_back(wide(pattern.label.c_str())); labels.push_back(group_list_label(pattern)); }
    const auto order=group_list_order(patterns);
    HWND list=GetDlgItem(page,IDC_SETTINGS_LIST);
    fill_settings_list(list,labels,order,select);
    load_group_editor(page,data,list_item_data(list,int(SendMessageW(list,LB_GETCURSEL,0,0))));
}
bool commit_group_editor(HWND page,panel_settings_data& data) {
    auto& patterns=data.state.groups.patterns;
    if(data.group<0 || size_t(data.group)>=patterns.size()) return true;
    auto edited=patterns[data.group];
    edited.show_headers=IsDlgButtonChecked(page,IDC_GROUP_HEADERS)==BST_CHECKED;
    std::string* fields[]={&edited.label,&edited.key,&edited.l1,&edited.r1,&edited.l2,&edited.r2,&edited.sort_order,&edited.playlist_filter};
    int failed=0;
    for(int i=0;i<8;++i) {
        *fields[i]=utf8(window_text(GetDlgItem(page,1300+i)));
        titleformat_object::ptr script;
        const std::string compiled=i>=2 && i<=5?modern_playlist::column_display_pattern(*fields[i]):*fields[i];
        if(!failed && edited.show_headers && i>=1 && i<=6 && !fields[i]->empty() && !titleformat_compiler::get()->compile(script,compiled.c_str())) failed=1300+i;
    }
    // The third line is validated whichever height is chosen, so switching to
    // Larger later cannot reveal an invalid format.
    for(const auto& [id,field]:{std::pair{group_third_left,&edited.l3},std::pair{group_third_right,&edited.r3}}) {
        *field=utf8(window_text(GetDlgItem(page,id)));
        titleformat_object::ptr script;
        if(!failed && edited.show_headers && !field->empty() && !titleformat_compiler::get()->compile(script,modern_playlist::column_display_pattern(*field).c_str())) failed=id;
    }
    if(edited.label.empty()) failed=1300;
    else if(!failed && edited.show_headers && edited.key.empty()) failed=1301;
    if(failed) {
        select_settings_page(GetParent(page),data,2);
        MessageBoxW(page,L"Enter a label. Group headers also require a group key and valid title formats.",L"Group pattern",MB_OK|MB_ICONWARNING);
        HWND target=GetDlgItem(page,failed);
        SetFocus(target);
        PostMessageW(page,page_reveal_message,reinterpret_cast<WPARAM>(target),0);
        return false;
    }
    auto& current=patterns[data.group];
    if(current.label!=edited.label || current.key!=edited.key || current.l1!=edited.l1 || current.r1!=edited.r1 ||
       current.l2!=edited.l2 || current.r2!=edited.r2 || current.l3!=edited.l3 || current.r3!=edited.r3 || current.sort_order!=edited.sort_order ||
       current.playlist_filter!=edited.playlist_filter || current.show_headers!=edited.show_headers) {
        current=std::move(edited); data.groups_changed=true;
    }
    return true;
}
INT_PTR CALLBACK groups_settings_dialog(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
    auto* data=reinterpret_cast<panel_settings_data*>(GetWindowLongPtrW(wnd,DWLP_USER));
    if(msg==WM_INITDIALOG) {
        data=reinterpret_cast<panel_settings_data*>(lp); SetWindowLongPtrW(wnd,DWLP_USER,lp);
        RECT client{}; GetClientRect(wnd,&client); data->content[2]=int(client.bottom);
        for(int id:{1300,1301,1302,1303,1304,1305,1306,1307,group_third_left,group_third_right}) SendDlgItemMessageW(wnd,id,EM_SETLIMITTEXT,16384,0);
        // Two-line and three-line headers (header_rows 2 and 3).
        for(auto value:{L"Default",L"Larger"}) SendDlgItemMessageW(wnd,IDC_GROUP_HEADER_ROWS,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(value));
        for(int control:group_size_controls) for(int offset=-2;offset<=4;++offset) {
            const auto label=std::to_wstring(offset);
            SendDlgItemMessageW(wnd,control,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(label.c_str()));
        }
        EnumChildWindows(wnd,subclass_page_child,0);
        load_group_appearance(wnd,data->state.groups);
        fill_group_list(wnd,*data,int(data->state.groups.pattern));
        return TRUE;
    }
    if(!data) return FALSE;
    if(page_scroll_message(wnd,*data,2,msg,wp)) return TRUE;
    if(msg==page_load_message) {
        load_group_appearance(wnd,data->state.groups);
        data->group=-1; fill_group_list(wnd,*data,int(data->state.groups.pattern));
        update_group_header_fields(wnd,data->group>=0); return TRUE;
    }
    if(msg!=WM_COMMAND) return FALSE;
    const int command=LOWORD(wp), code=HIWORD(wp);
    if(command==IDCANCEL || command==IDOK) { SendMessageW(GetParent(wnd),WM_COMMAND,command,0); return TRUE; }
    if(data->loading) return FALSE;
    HWND list=GetDlgItem(wnd,IDC_SETTINGS_LIST);
    auto& groups=data->state.groups;
    if(command==IDC_SETTINGS_LIST && code==LBN_SELCHANGE) {
        const int next=list_item_data(list,int(SendMessageW(list,LB_GETCURSEL,0,0)));
        if(next==data->group) return TRUE;
        if(!commit_group_editor(wnd,*data)) { SendMessageW(list,LB_SETCURSEL,find_list_item(list,data->group),0); return TRUE; }
        fill_group_list(wnd,*data,next); return TRUE;
    }
    if(command==IDC_SETTINGS_LIST && code==LBN_DBLCLK) { SetFocus(GetDlgItem(wnd,1300)); return TRUE; }
    if(command==IDC_SETTINGS_ADD && code==BN_CLICKED) {
        if(!commit_group_editor(wnd,*data) || groups.patterns.size()>=64) return TRUE;
        modern_playlist::group_pattern added; added.label="New pattern"; added.playlist_filter.clear(); added.builtin=false;
        added.shared_id=next_shared_id('g');
        groups.patterns.push_back(std::move(added)); data->groups_changed=true;
        fill_group_list(wnd,*data,int(groups.patterns.size())-1);
        HWND label=GetDlgItem(wnd,1300); SetFocus(label); SendMessageW(label,EM_SETSEL,0,-1);
        return TRUE;
    }
    if(command==IDC_SETTINGS_COPY && code==BN_CLICKED) {
        if(data->group<0 || !commit_group_editor(wnd,*data) || groups.patterns.size()>=64 || size_t(data->group)>=groups.patterns.size()) return TRUE;
        auto copied=groups.patterns[size_t(data->group)];
        copied.label+=" (copy)";
        copied.playlist_filter.clear();
        copied.builtin=false;
        copied.shared_id=next_shared_id('g');
        groups.patterns.push_back(std::move(copied)); data->groups_changed=true;
        fill_group_list(wnd,*data,int(groups.patterns.size())-1);
        HWND label=GetDlgItem(wnd,1300); SetFocus(label); SendMessageW(label,EM_SETSEL,0,-1);
        return TRUE;
    }
    if(command==IDC_SETTINGS_DELETE && code==BN_CLICKED) {
        if(data->group<0 || groups.patterns.size()<=1) return TRUE;
        const int index=data->group;
        if(!groups.patterns[size_t(index)].builtin && !groups.patterns[size_t(index)].shared_id.empty())
            data->deleted_group_ids.push_back(groups.patterns[size_t(index)].shared_id);
        int next=list_neighbour(list,index);
        groups.patterns.erase(groups.patterns.begin()+index); data->groups_changed=true; data->group=-1;
        if(groups.pattern==unsigned(index)) groups.pattern=0;
        else if(groups.pattern>unsigned(index)) --groups.pattern;
        if(next>index) --next;
        fill_group_list(wnd,*data,next); SetFocus(list);
        return TRUE;
    }
    if(command==IDC_GROUP_HEADERS && code==BN_CLICKED) { update_group_header_fields(wnd,data->group>=0); return TRUE; }
    if(command==1300 && code==EN_CHANGE && data->group>=0) {
        auto pattern=groups.patterns[data->group]; pattern.label=utf8(window_text(GetDlgItem(wnd,1300)));
        relabel_list_item(list,data->group,group_list_label(pattern)); return TRUE;
    }
    const bool size_control=std::find(std::begin(group_size_controls),std::end(group_size_controls),command)!=std::end(group_size_controls);
    const bool bold_control=std::find(std::begin(group_bold_controls),std::end(group_bold_controls),command)!=std::end(group_bold_controls);
    if((code==CBN_SELCHANGE && (command==IDC_GROUP_HEADER_ROWS || size_control)) || (code==BN_CLICKED && bold_control)) {
        read_group_appearance(wnd,*data);
        if(command==IDC_GROUP_HEADER_ROWS) update_group_header_fields(wnd,data->group>=0);
        return TRUE;
    }
    return FALSE;
}
void update_search_color_controls(HWND wnd,const modern_playlist::search_settings& settings) {
    const bool custom=settings.color!=modern_playlist::search_settings{}.color;
    const HWND reset=GetDlgItem(wnd,IDC_SEARCH_HIGHLIGHT_RESET);
    if(!custom && GetFocus()==reset) SendMessageW(GetParent(wnd),WM_NEXTDLGCTL,0,FALSE);
    EnableWindow(reset,custom);
}
INT_PTR CALLBACK search_settings_dialog(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
    auto* settings=reinterpret_cast<modern_playlist::search_settings*>(GetWindowLongPtrW(wnd,DWLP_USER));
    if(msg==WM_INITDIALOG) {
        settings=reinterpret_cast<modern_playlist::search_settings*>(lp); SetWindowLongPtrW(wnd,DWLP_USER,lp);
        for(unsigned i=1;i<modern_playlist::search_field_count;++i)
            SendDlgItemMessageW(wnd,IDC_TYPING_FIELD,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(modern_playlist::search_fields[i].label));
        SendDlgItemMessageW(wnd,IDC_TYPING_FIELD,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(L"Group key"));
    }
    if((msg==WM_INITDIALOG || msg==page_load_message) && settings) {
        SendDlgItemMessageW(wnd,IDC_TYPING_FIELD,CB_SETCURSEL,settings->typing_field-1,0);
        CheckDlgButton(wnd,IDC_COMPACT_SEARCH_BAR,settings->compact_search_bar?BST_CHECKED:BST_UNCHECKED);
        update_search_color_controls(wnd,*settings); return TRUE;
    }
    if(msg==WM_COMMAND && settings && LOWORD(wp)==IDC_SEARCH_HIGHLIGHT_COLOR && HIWORD(wp)==BN_CLICKED) {
        static COLORREF custom[16]{};
        CHOOSECOLORW choose{sizeof(choose)}; choose.hwndOwner=wnd;
        choose.rgbResult=settings->color; choose.lpCustColors=custom;
        choose.Flags=CC_FULLOPEN|CC_RGBINIT;
        if(ChooseColorW(&choose)) { settings->color=choose.rgbResult; update_search_color_controls(wnd,*settings); }
        return TRUE;
    }
    if(msg==WM_COMMAND && settings && LOWORD(wp)==IDC_SEARCH_HIGHLIGHT_RESET && HIWORD(wp)==BN_CLICKED) {
        settings->color=modern_playlist::search_settings{}.color;
        update_search_color_controls(wnd,*settings); return TRUE;
    }
    if(msg==WM_COMMAND && (LOWORD(wp)==IDCANCEL || LOWORD(wp)==IDOK)) {
        SendMessageW(GetParent(wnd),WM_COMMAND,LOWORD(wp),0); return TRUE;
    }
    return FALSE;
}
INT_PTR CALLBACK manager_settings_dialog(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
    auto* data=reinterpret_cast<panel_settings_data*>(GetWindowLongPtrW(wnd,DWLP_USER));
    if(msg==WM_INITDIALOG) {
        data=reinterpret_cast<panel_settings_data*>(lp); SetWindowLongPtrW(wnd,DWLP_USER,lp);
    }
    if((msg==WM_INITDIALOG || msg==page_load_message) && data) {
        const auto& core=data->state.core;
        CheckDlgButton(wnd,IDC_MANAGER_BOTTOM,data->state.manager_bottom?BST_CHECKED:BST_UNCHECKED);
        CheckDlgButton(wnd,IDC_TAB_COLOR_EMOJI,core.tab_color_emoji?BST_CHECKED:BST_UNCHECKED);
        CheckDlgButton(wnd,IDC_HIDE_TAB_CLOSE,core.hide_tab_close?BST_CHECKED:BST_UNCHECKED);
        CheckDlgButton(wnd,IDC_TAB_HIGHLIGHT_TEXT,core.tab_highlight_text?BST_CHECKED:BST_UNCHECKED);
        CheckDlgButton(wnd,IDC_TAB_UNDERLINE,core.tab_underline?BST_CHECKED:BST_UNCHECKED);
        CheckDlgButton(wnd,IDC_TAB_SEPARATORS,core.tab_separators?BST_CHECKED:BST_UNCHECKED);
        CheckDlgButton(wnd,IDC_TAB_CUSTOM_HIGHLIGHT,core.tab_custom_highlight?BST_CHECKED:BST_UNCHECKED);
        EnableWindow(GetDlgItem(wnd,IDC_TAB_HIGHLIGHT_COLOR),core.tab_custom_highlight);
        return TRUE;
    }
    if(msg==WM_COMMAND && data && LOWORD(wp)==IDC_TAB_CUSTOM_HIGHLIGHT) {
        EnableWindow(GetDlgItem(wnd,IDC_TAB_HIGHLIGHT_COLOR),IsDlgButtonChecked(wnd,IDC_TAB_CUSTOM_HIGHLIGHT)==BST_CHECKED);
        return TRUE;
    }
    if(msg==WM_COMMAND && data && LOWORD(wp)==IDC_TAB_HIGHLIGHT_COLOR) {
        static COLORREF custom[16]{};
        CHOOSECOLORW choose{sizeof(choose)}; choose.hwndOwner=wnd;
        choose.rgbResult=data->state.core.tab_highlight_color; choose.lpCustColors=custom;
        choose.Flags=CC_FULLOPEN|CC_RGBINIT;
        if(ChooseColorW(&choose)) data->state.core.tab_highlight_color=choose.rgbResult;
        return TRUE;
    }
    if(msg==WM_COMMAND && (LOWORD(wp)==IDCANCEL || LOWORD(wp)==IDOK)) {
        SendMessageW(GetParent(wnd),WM_COMMAND,LOWORD(wp),0); return TRUE;
    }
    return FALSE;
}
// The zoom Apply or OK gives the panel, and whether there is one to reset.
void update_zoom_controls(HWND wnd,const panel_settings_data& data) {
    const auto label=L"Panel zoom: "+std::to_wstring(data.state.zoom_percent)+L"%";
    SetDlgItemTextW(wnd,IDC_ZOOM_LEVEL,label.c_str());
    const HWND reset=GetDlgItem(wnd,IDC_ZOOM_RESET);
    // Disabling the focused button would leave focus nowhere; Panel Settings'
    // dialog manager moves it on, across its pages.
    if(data.state.zoom_percent==100 && GetFocus()==reset) SendMessageW(GetParent(wnd),WM_NEXTDLGCTL,0,FALSE);
    EnableWindow(reset,data.state.zoom_percent!=100);
}
// Input that is easy to trigger by accident: Ctrl+wheel zoom, which a touchpad
// pinch also sends, with the panel's zoom and a button that resets it to 100%
// (staged, like the other settings, until Apply or OK). Also the fields group
// header formats can use, in read-only boxes so they can be copied, with the
// built-in format that uses them.
INT_PTR CALLBACK advanced_settings_dialog(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
    auto* data=reinterpret_cast<panel_settings_data*>(GetWindowLongPtrW(wnd,DWLP_USER));
    if(msg==WM_INITDIALOG) {
        data=reinterpret_cast<panel_settings_data*>(lp); SetWindowLongPtrW(wnd,DWLP_USER,lp);
        RECT client{}; GetClientRect(wnd,&client); data->content[6]=int(client.bottom);
        SendDlgItemMessageW(wnd,IDC_CHINESE_TAG_FIELDS,EM_SETLIMITTEXT,4096,0);
        for(auto value : {L"Default",L"Thin"}) SendDlgItemMessageW(wnd,IDC_SCROLLBAR_STYLE,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(value));
        EnumChildWindows(wnd,subclass_page_child,0);
        auto field=[](const char* name) { return L"%"+wide(name)+L"%"; };
        SetDlgItemTextW(wnd,IDC_GROUP_COUNT_FIELD,field(modern_playlist::group_track_count_field).c_str());
        SetDlgItemTextW(wnd,IDC_GROUP_LENGTH_FIELD,field(modern_playlist::group_length_field).c_str());
        SetDlgItemTextW(wnd,IDC_GROUP_SUMMARY_FIELD,wide(modern_playlist::group_pattern{}.r2.c_str()).c_str());
    }
    if(!data) return FALSE;
    if(page_scroll_message(wnd,*data,6,msg,wp)) return TRUE;
    if(msg==WM_INITDIALOG || msg==page_load_message) {
        CheckDlgButton(wnd,IDC_WHEEL_ZOOM,data->state.core.wheel_zoom?BST_CHECKED:BST_UNCHECKED);
        CheckDlgButton(wnd,IDC_ALWAYS_HEADER_DIVIDERS,data->state.core.always_show_header_dividers?BST_CHECKED:BST_UNCHECKED);
        SendDlgItemMessageW(wnd,IDC_SCROLLBAR_STYLE,CB_SETCURSEL,data->state.core.thin_scrollbar?1:0,0);
        CheckDlgButton(wnd,IDC_CHINESE_TAG_MENU,data->state.core.chinese_tag_convert_menu?BST_CHECKED:BST_UNCHECKED);
        SetDlgItemTextW(wnd,IDC_CHINESE_TAG_FIELDS,wide(data->state.core.chinese_tag_convert_fields.c_str()).c_str());
        EnableWindow(GetDlgItem(wnd,IDC_CHINESE_TAG_FIELDS),data->state.core.chinese_tag_convert_menu);
        update_zoom_controls(wnd,*data);
        return TRUE;
    }
    if(msg==WM_COMMAND && LOWORD(wp)==IDC_CHINESE_TAG_MENU && HIWORD(wp)==BN_CLICKED) {
        EnableWindow(GetDlgItem(wnd,IDC_CHINESE_TAG_FIELDS),IsDlgButtonChecked(wnd,IDC_CHINESE_TAG_MENU)==BST_CHECKED);
        return TRUE;
    }
    if(msg==WM_COMMAND && LOWORD(wp)==IDC_ZOOM_RESET && HIWORD(wp)==BN_CLICKED) {
        data->state.zoom_percent=100; data->zoom_changed=true;
        update_zoom_controls(wnd,*data);
        return TRUE;
    }
    if(msg==WM_COMMAND && (LOWORD(wp)==IDCANCEL || LOWORD(wp)==IDOK)) {
        SendMessageW(GetParent(wnd),WM_COMMAND,LOWORD(wp),0); return TRUE;
    }
    return FALSE;
}
// Validate every page and stage its values without applying them.
bool commit_settings_pages(HWND wnd,panel_settings_data& data) {
    if(!core_dialog(data.pages[0],WM_COMMAND,IDOK,0)) { select_settings_page(wnd,data,0); return false; }
    if(!artwork_dialog(data.pages[5],WM_COMMAND,IDOK,0)) { select_settings_page(wnd,data,5); return false; }
    if(!commit_column_editor(data.pages[1],data) || !commit_group_editor(data.pages[2],data)) return false;
    data.state.search.typing_field=unsigned(std::clamp<LRESULT>(SendDlgItemMessageW(data.pages[4],IDC_TYPING_FIELD,CB_GETCURSEL,0,0),0,modern_playlist::search_field_count-1))+1;
    data.state.search.compact_search_bar=IsDlgButtonChecked(data.pages[4],IDC_COMPACT_SEARCH_BAR)==BST_CHECKED;
    auto& core=data.state.core; const auto page=data.pages[3];
    data.state.manager_bottom=IsDlgButtonChecked(page,IDC_MANAGER_BOTTOM)==BST_CHECKED;
    core.tab_color_emoji=IsDlgButtonChecked(page,IDC_TAB_COLOR_EMOJI)==BST_CHECKED;
    core.hide_tab_close=IsDlgButtonChecked(page,IDC_HIDE_TAB_CLOSE)==BST_CHECKED;
    core.tab_highlight_text=IsDlgButtonChecked(page,IDC_TAB_HIGHLIGHT_TEXT)==BST_CHECKED;
    core.tab_underline=IsDlgButtonChecked(page,IDC_TAB_UNDERLINE)==BST_CHECKED;
    core.tab_separators=IsDlgButtonChecked(page,IDC_TAB_SEPARATORS)==BST_CHECKED;
    core.tab_custom_highlight=IsDlgButtonChecked(page,IDC_TAB_CUSTOM_HIGHLIGHT)==BST_CHECKED;
    core.wheel_zoom=IsDlgButtonChecked(data.pages[6],IDC_WHEEL_ZOOM)==BST_CHECKED;
    core.always_show_header_dividers=IsDlgButtonChecked(data.pages[6],IDC_ALWAYS_HEADER_DIVIDERS)==BST_CHECKED;
    core.thin_scrollbar=SendDlgItemMessageW(data.pages[6],IDC_SCROLLBAR_STYLE,CB_GETCURSEL,0,0)==1;
    core.chinese_tag_convert_menu=IsDlgButtonChecked(data.pages[6],IDC_CHINESE_TAG_MENU)==BST_CHECKED;
    core.chinese_tag_convert_fields=utf8(window_text(GetDlgItem(data.pages[6],IDC_CHINESE_TAG_FIELDS)));
    if(core.chinese_tag_convert_fields.size()>4096) core.chinese_tag_convert_fields.resize(4096);
    return true;
}
// A file holds this tag followed by the panel's saved configuration record.
constexpr char settings_file_tag[8]={'M','P','L','S','E','T','S','1'};
bool choose_settings_file(HWND owner,bool save,std::wstring& path) {
    wchar_t buffer[MAX_PATH]{};
    if(save) lstrcpynW(buffer,L"Modern Playlist settings.mpsettings",MAX_PATH);
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.hwndOwner=owner; dialog.lpstrFile=buffer; dialog.nMaxFile=MAX_PATH;
    dialog.lpstrFilter=L"Modern Playlist settings (*.mpsettings)\0*.mpsettings\0All files (*.*)\0*.*\0";
    dialog.lpstrDefExt=L"mpsettings";
    dialog.Flags=OFN_EXPLORER|OFN_NOCHANGEDIR|OFN_PATHMUSTEXIST|(save?OFN_OVERWRITEPROMPT:OFN_FILEMUSTEXIST);
    if(!(save?GetSaveFileNameW(&dialog):GetOpenFileNameW(&dialog))) return false;
    path=buffer; return true;
}
bool write_settings_file(const std::wstring& path,const std::string& record) {
    const HANDLE file=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE) return false;
    const auto contents=std::string(settings_file_tag,sizeof(settings_file_tag))+record;
    DWORD written=0;
    const bool saved=WriteFile(file,contents.data(),DWORD(contents.size()),&written,nullptr) && written==contents.size();
    CloseHandle(file);
    return saved;
}
bool read_settings_file(const std::wstring& path,std::string& record) {
    const HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{}; std::string contents;
    bool loaded=GetFileSizeEx(file,&size) && size.QuadPart>=LONGLONG(sizeof(settings_file_tag)) && size.QuadPart<=1024*1024;
    if(loaded) {
        contents.resize(size_t(size.QuadPart)); DWORD read=0;
        loaded=ReadFile(file,contents.data(),DWORD(contents.size()),&read,nullptr) && read==contents.size();
    }
    CloseHandle(file);
    if(!loaded || contents.compare(0,sizeof(settings_file_tag),settings_file_tag,sizeof(settings_file_tag))!=0) return false;
    record=contents.substr(sizeof(settings_file_tag)); return true;
}
void reload_settings_pages(panel_settings_data& data) {
    // Everything staged may differ from the panel now, including settings
    // without a page such as the search row, header and manager placement.
    data.column=data.group=-1;
    data.columns_changed=data.groups_changed=data.appearance_changed=data.panel_changed=true;
    for(auto page:data.pages) SendMessageW(page,page_load_message,0,0);
}
// Alt+R, Alt+I, Alt+X and Alt+A press Reset, Import..., Export... and Apply
// wherever focus is in Panel Settings, including on a page. The dialog
// manager's own mnemonic search did not press Apply; this filter sees each key
// of the modal loop first, and the command runs in that loop.
HWND settings_dialog_window=nullptr; HHOOK settings_dialog_hook=nullptr;
LRESULT CALLBACK settings_mnemonics(int code,WPARAM wp,LPARAM lp) {
    const auto* msg=reinterpret_cast<const MSG*>(lp);
    if(code==MSGF_DIALOGBOX && msg && settings_dialog_window && msg->message==WM_SYSKEYDOWN && !(GetKeyState(VK_CONTROL)&0x8000) &&
        (msg->hwnd==settings_dialog_window || IsChild(settings_dialog_window,msg->hwnd))) {
        const int id=msg->wParam=='R'?IDC_PANEL_RESET:msg->wParam=='I'?IDC_PANEL_IMPORT:msg->wParam=='X'?IDC_PANEL_EXPORT:msg->wParam=='A'?IDC_PANEL_APPLY:0;
        const HWND button=id?GetDlgItem(settings_dialog_window,id):nullptr;
        if(button && IsWindowEnabled(button) && IsWindowVisible(button)) {
            PostMessageW(settings_dialog_window,WM_COMMAND,MAKEWPARAM(id,BN_CLICKED),reinterpret_cast<LPARAM>(button));
            return 1;
        }
    }
    return CallNextHookEx(settings_dialog_hook,code,wp,lp);
}
INT_PTR CALLBACK panel_settings_dialog(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
    auto* data=reinterpret_cast<panel_settings_data*>(GetWindowLongPtrW(wnd,DWLP_USER));
    if(msg==WM_DESTROY && settings_dialog_window==wnd) {
        if(settings_dialog_hook) UnhookWindowsHookEx(settings_dialog_hook);
        settings_dialog_hook=nullptr; settings_dialog_window=nullptr;
        return FALSE;
    }
    if(msg==WM_INITDIALOG) {
        data=reinterpret_cast<panel_settings_data*>(lp); SetWindowLongPtrW(wnd,DWLP_USER,lp);
        if(!settings_dialog_hook) {
            settings_dialog_window=wnd;
            settings_dialog_hook=SetWindowsHookExW(WH_MSGFILTER,settings_mnemonics,nullptr,GetCurrentThreadId());
        }
        HWND tabs=GetDlgItem(wnd,IDC_PANEL_TABS);
        for(auto label:{L"General",L"Columns",L"Groups",L"Playlist Manager",L"Search",L"Cover Background",L"Advanced && Help"}) {
            TCITEMW item{}; item.mask=TCIF_TEXT; item.pszText=const_cast<wchar_t*>(label);
            TabCtrl_InsertItem(tabs,TabCtrl_GetItemCount(tabs),&item);
        }
        data->dark_mode.AddDialogWithControls(wnd);
        data->pages[0]=CreateDialogParamW(core_api::get_my_instance(),MAKEINTRESOURCEW(IDD_PLAYLIST_CORE),wnd,core_dialog,reinterpret_cast<LPARAM>(&data->state.core));
        data->pages[1]=CreateDialogParamW(core_api::get_my_instance(),MAKEINTRESOURCEW(IDD_PANEL_COLUMNS),wnd,columns_settings_dialog,reinterpret_cast<LPARAM>(data));
        data->pages[2]=CreateDialogParamW(core_api::get_my_instance(),MAKEINTRESOURCEW(IDD_PANEL_GROUPS),wnd,groups_settings_dialog,reinterpret_cast<LPARAM>(data));
        data->pages[3]=CreateDialogParamW(core_api::get_my_instance(),MAKEINTRESOURCEW(IDD_PANEL_MANAGER),wnd,manager_settings_dialog,reinterpret_cast<LPARAM>(data));
        data->pages[4]=CreateDialogParamW(core_api::get_my_instance(),MAKEINTRESOURCEW(IDD_PANEL_SEARCH),wnd,search_settings_dialog,reinterpret_cast<LPARAM>(&data->state.search));
        data->pages[5]=CreateDialogParamW(core_api::get_my_instance(),MAKEINTRESOURCEW(IDD_ARTWORK),wnd,artwork_dialog,reinterpret_cast<LPARAM>(&data->state.artwork));
        data->pages[6]=CreateDialogParamW(core_api::get_my_instance(),MAKEINTRESOURCEW(IDD_PANEL_ADVANCED),wnd,advanced_settings_dialog,reinterpret_cast<LPARAM>(data));
        for(auto page:data->pages) if(!page) { EndDialog(wnd,IDCANCEL); return TRUE; }
        for(int i=0;i<7;++i) {
            // Columns page already ran AddDialogWithControls inside WM_INITDIALOG
            // before populating its ListView.
            if(i!=1) data->dark_mode.AddDialogWithControls(data->pages[i]);
            EnumChildWindows(data->pages[i],frame_settings_control,reinterpret_cast<LPARAM>(static_cast<dialog_theme*>(data)));
        }
        RECT area{}; GetClientRect(tabs,&area); TabCtrl_AdjustRect(tabs,FALSE,&area);
        MapWindowPoints(tabs,wnd,reinterpret_cast<POINT*>(&area),2);
        for(auto page:data->pages) SetWindowPos(page,HWND_TOP,area.left,area.top,area.right-area.left,area.bottom-area.top,SWP_NOACTIVATE);
        for(int index:{2,6}) {
            theme_page_scrollbar(data->pages[index],*data,index);
            layout_page_scrollbar(data->pages[index],*data,index);
        }
        select_settings_page(wnd,*data,std::clamp(data->initial_page,0,6)); return FALSE;
    }
    if(msg==WM_NOTIFY && data && reinterpret_cast<NMHDR*>(lp)->code==TCN_SELCHANGE) {
        select_settings_page(wnd,*data,TabCtrl_GetCurSel(GetDlgItem(wnd,IDC_PANEL_TABS))); return TRUE;
    }
    if(msg==WM_COMMAND && data) {
        if(LOWORD(wp)==IDCANCEL) { EndDialog(wnd,IDCANCEL); return TRUE; }
        if(LOWORD(wp)==IDOK || LOWORD(wp)==IDC_PANEL_APPLY) {
            if(!commit_settings_pages(wnd,*data)) return TRUE;
            // Catalog edits are validated by their editors and staged with the
            // other pages. Cancel discards only changes since the last Apply.
            data->apply(*data);
            data->columns_changed=data->groups_changed=data->appearance_changed=data->panel_changed=data->zoom_changed=false;
            if(LOWORD(wp)==IDOK) { EndDialog(wnd,IDOK); return TRUE; }
            // Re-sort committed names and show any filter-selected template.
            fill_column_list(data->pages[1],*data,data->column);
            fill_group_list(data->pages[2],*data,data->group);
            return TRUE;
        }
        if(LOWORD(wp)==IDC_PANEL_RESET) {
            if(MessageBoxW(wnd,L"Reset every setting of this panel to its default? The defaults take effect when you click Apply or OK.",
                L"Panel Settings",MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)!=IDYES) return TRUE;
            data->state=panel_state{};
            data->deleted_column_ids.clear(); data->deleted_group_ids.clear();
            bool dummy=false; unsigned base=data->state.groups.pattern;
            modern_playlist::apply_column_catalog(load_shared_columns(),data->state.columns,dummy);
            modern_playlist::apply_group_catalog(load_shared_groups(),data->state.groups,base,dummy);
            reload_settings_pages(*data); return TRUE;
        }
        if(LOWORD(wp)==IDC_PANEL_IMPORT) {
            std::wstring path; std::string record;
            if(!choose_settings_file(wnd,false,path)) return TRUE;
            try {
                if(!read_settings_file(path,record)) throw std::runtime_error("not a settings file");
                data->state=data->parse(record);
                assign_legacy_shared_ids(data->state.columns,data->state.groups.patterns);
                data->deleted_column_ids.clear(); data->deleted_group_ids.clear();
            } catch(const std::exception&) {
                MessageBoxW(wnd,L"The file is not a valid Modern Playlist settings file.",L"Import settings",MB_OK|MB_ICONWARNING); return TRUE;
            }
            reload_settings_pages(*data);
            MessageBoxW(wnd,L"Settings imported. They take effect when you click Apply or OK.",L"Import settings",MB_OK|MB_ICONINFORMATION);
            return TRUE;
        }
        if(LOWORD(wp)==IDC_PANEL_EXPORT) {
            // Export what the dialog shows, including edits not yet applied.
            if(!commit_settings_pages(wnd,*data)) return TRUE;
            std::wstring path;
            if(!choose_settings_file(wnd,true,path)) return TRUE;
            if(!write_settings_file(path,data->serialize(data->state)))
                MessageBoxW(wnd,L"The settings file could not be written.",L"Export settings",MB_OK|MB_ICONWARNING);
            return TRUE;
        }
    }
    return FALSE;
}

// Time-relative queries, such as %last_played% DURING LAST 5 DAYS, refresh
// themselves as time passes. The original create() expects a caller that can
// be told to refresh and can refuse them; with notifications suppressed,
// create_ex parses every query an autoplaylist accepts.
search_filter::ptr create_query_filter(const char* query) {
    return search_filter_manager_v2::get()->create_ex(query,completion_notify::ptr(),search_filter_manager_v2::KFlagSuppressNotify);
}

struct autoplaylist_data {
    std::string name="New Autoplaylist",query="ALL",sort="%album artist% | %album% | %discnumber% | %tracknumber%";
    bool force=false;
    dialog_theme* theme=nullptr; // Dark mode while the dialog is open.
};
INT_PTR CALLBACK autoplaylist_dialog(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
    auto* data=reinterpret_cast<autoplaylist_data*>(GetWindowLongPtrW(wnd,DWLP_USER));
    if(msg==WM_INITDIALOG) {
        data=reinterpret_cast<autoplaylist_data*>(lp); SetWindowLongPtrW(wnd,DWLP_USER,lp);
        theme_dialog(wnd,data->theme);
        SetDlgItemTextW(wnd,IDC_AUTO_NAME,wide(data->name.c_str()).c_str());
        SetDlgItemTextW(wnd,IDC_AUTO_QUERY,wide(data->query.c_str()).c_str());
        SetDlgItemTextW(wnd,IDC_AUTO_SORT,wide(data->sort.c_str()).c_str());
        for(int id:{IDC_AUTO_NAME,IDC_AUTO_QUERY,IDC_AUTO_SORT}) SendDlgItemMessageW(wnd,id,EM_SETLIMITTEXT,16384,0);
        CheckDlgButton(wnd,IDC_AUTO_FORCE,data->force?BST_CHECKED:BST_UNCHECKED); return TRUE;
    }
    if(msg==WM_COMMAND && data) {
        if(LOWORD(wp)==IDCANCEL) { EndDialog(wnd,IDCANCEL); return TRUE; }
        if(LOWORD(wp)==IDOK) {
            auto edited=*data;
            edited.name=utf8(window_text(GetDlgItem(wnd,IDC_AUTO_NAME)));
            edited.query=utf8(window_text(GetDlgItem(wnd,IDC_AUTO_QUERY)));
            edited.sort=utf8(window_text(GetDlgItem(wnd,IDC_AUTO_SORT)));
            edited.force=IsDlgButtonChecked(wnd,IDC_AUTO_FORCE)==BST_CHECKED;
            try {
                if(edited.name.empty() || edited.query.empty()) throw std::runtime_error("Enter a name and query.");
                create_query_filter(edited.query.c_str());
                titleformat_object::ptr script;
                if(!edited.sort.empty() && !titleformat_compiler::get()->compile(script,edited.sort.c_str())) throw std::runtime_error("Invalid sort title format.");
                *data=std::move(edited); EndDialog(wnd,IDOK);
            } catch(const std::exception& e) { MessageBoxW(wnd,wide(e.what()).c_str(),L"Autoplaylist",MB_OK|MB_ICONWARNING); }
            return TRUE;
        }
    }
    return FALSE;
}
class chinese_tag_filter : public file_info_filter {
    std::vector<std::string> fields_;
    bool to_traditional_;
public:
    chinese_tag_filter(std::vector<std::string> fields,bool to_traditional)
        : fields_(std::move(fields)), to_traditional_(to_traditional) {}
    bool apply_filter(trackRef,t_filestats,file_info& info) override {
        bool changed=false;
        for(const auto& field:fields_) {
            const t_size idx=info.meta_find_ex(field.c_str(),field.size());
            if(idx==pfc::infinite_size) continue;
            const t_size count=info.meta_enum_value_count(idx);
            for(t_size v=0;v<count;++v) {
                const char* raw=info.meta_enum_value(idx,v);
                if(!raw || !*raw) continue;
                const std::wstring text=wide(raw);
                if(!modern_playlist::should_convert_chinese_text(text)) continue;
                const std::wstring mapped=modern_playlist::map_chinese_string(text,to_traditional_);
                if(mapped.empty() || mapped==text) continue;
                const std::string encoded=utf8(mapped);
                info.meta_modify_value_ex(idx,v,encoded.c_str(),encoded.size());
                changed=true;
            }
        }
        return changed;
    }
};
struct mp_track_menu_state {
    ui_element_instance::ptr keep_alive;
    playlist_view* panel=nullptr;
    size_t epoch=0;
    t_size playlist=pfc::infinite_size;
    std::vector<t_size> selected;
    mainmenu_manager_v2::ptr sort_mm;
};
std::shared_ptr<mp_track_menu_state> g_mp_track_menu;
struct mp_track_menu_scope {
    std::shared_ptr<mp_track_menu_state> prev;
    explicit mp_track_menu_scope(std::shared_ptr<mp_track_menu_state> next)
        : prev(std::move(g_mp_track_menu)) { g_mp_track_menu=std::move(next); }
    ~mp_track_menu_scope() { g_mp_track_menu=std::move(prev); }
};
class mp_contextmenu_view_items;
class mp_contextmenu_track_items;
struct mp_contextmenu_helper;
class playlist_view : public ui_element_instance, private playlist_callback_impl_base, private play_callback_impl_base, private ui_config_callback_impl, private message_filter_impl_base {
    friend class mp_contextmenu_view_items;
    friend class mp_contextmenu_track_items;
    friend struct mp_contextmenu_helper;
public:
    playlist_view(HWND parent, ui_element_config::ptr config, ui_element_instance_callback_ptr callback, bool visible = true)
        : playlist_callback_impl_base(0), play_callback_impl_base(0), message_filter_impl_base(WM_KEYDOWN,WM_SYSKEYDOWN), callback_(callback) {
        read_config(config);
        INITCOMMONCONTROLSEX cc{sizeof(cc), ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES}; InitCommonControlsEx(&cc);
        WNDCLASSW wc{}; wc.hInstance = core_api::get_my_instance(); wc.lpfnWndProc = window_proc;
        wc.lpszClassName = L"foo_modernplaylist.view"; wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassW(&wc);
        hwnd_ = CreateWindowExW(WS_EX_CONTROLPARENT, wc.lpszClassName, L"Modern Playlist",
            WS_CHILD | (visible ? WS_VISIBLE : 0) | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0,0,0,0,parent,nullptr,wc.hInstance,this);
        if (!hwnd_) throw std::runtime_error("Cannot create Modern Playlist window");
        set_callback_flags(static_cast<t_uint32>(playlist_callback::flag_all));
        play_callback_reregister(play_callback::flag_on_playback_new_track | play_callback::flag_on_playback_stop | play_callback::flag_on_playback_pause | play_callback::flag_on_playback_time | play_callback::flag_on_playback_dynamic_info_track | play_callback::flag_on_playback_dynamic_info);
        queue_windows.push_back(hwnd_);
        active_panels.push_back(this);
    }
    ~playlist_view() {
        begin_destroy();
        if (hwnd_) DestroyWindow(hwnd_);
        clear_surface();
        if (background_) DeleteObject(background_);
        if (edit_background_) DeleteObject(edit_background_);
        if (search_pill_brush_) DeleteObject(search_pill_brush_);
        if (popup_background_) DeleteObject(popup_background_);
        if (font_) DeleteObject(font_);
        if (bold_font_) DeleteObject(bold_font_);
        if (tabs_font_) DeleteObject(tabs_font_);
        if (default_font_) DeleteObject(default_font_);
    }
    HWND get_wnd() override { return hwnd_; }
    GUID get_guid() override { return element_id; }
    GUID get_subclass() override { return ui_element_subclass_playlist_renderers; }
    void set_default_focus() override { SetFocus(list_); }
    void set_configuration(ui_element_config::ptr config) override {
        // A replaced layout keeps the current scroll positions.
        read_config(config); view_restore_.reset(); theme(); make_columns(); refresh(); layout();
    }
    ui_element_config::ptr get_configuration() override {
        save_playlist_columns();
        auto state=current_state();
        // Before the first refresh restored them, the loaded positions still apply.
        if(view_restore_) state.view=*view_restore_;
        else { if(!destroying_) capture_view_position(); state.view=saved_view_; }
        return write_state(state);
    }
    void notify(const GUID&, t_size, const void*, t_size) override { if (hwnd_ && !destroying_) { theme(); layout(); invalidate_all(); } }
    bool edit_mode_context_menu_test(const POINT&, bool) override { return !destroying_ && hwnd_!=nullptr; }
    bool edit_mode_context_menu_get_focus_point(POINT& pt) override {
        if (destroying_ || !hwnd_) return false;
        RECT r{};
        if (show_tabs_ && tabs_ && GetFocus()==tabs_ && GetWindowRect(tabs_,&r)) {
            pt={r.left+scale(8),(r.top+r.bottom)/2}; return true;
        }
        if (GetWindowRect(hwnd_,&r)) { pt={(r.left+r.right)/2,(r.top+r.bottom)/2}; return true; }
        return false;
    }
    void edit_mode_context_menu_build(const POINT& pt, bool, HMENU p_menu, unsigned p_id_base) override {
        if (destroying_ || !hwnd_ || !p_menu) return;
        edit_menu_={};
        bool on_tabs=false;
        if (show_tabs_) {
            for (HWND ctrl : {tabs_,add_,tab_list_,reveal_active_}) {
                RECT r{}; if (ctrl && IsWindowVisible(ctrl) && GetWindowRect(ctrl,&r) && PtInRect(&r,pt)) { on_tabs=true; break; }
            }
            if (!on_tabs && tabs_ && IsWindowVisible(tabs_)) {
                RECT strip{}; if (GetWindowRect(tabs_,&strip) && pt.y>=strip.top && pt.y<strip.bottom) on_tabs=true;
            }
        }
        edit_menu_.tab_mode=on_tabs;
        if (on_tabs) build_tab_menu(p_menu,pt,p_id_base,edit_menu_);
        else build_column_menu(p_menu,pt,p_id_base,edit_menu_);
    }
    void edit_mode_context_menu_command(const POINT&, bool, unsigned p_id, unsigned p_id_base) override {
        if (destroying_ || p_id<p_id_base) return;
        const int command=int(p_id-p_id_base);
        if (edit_menu_.tab_mode) execute_tab_menu_command(command,edit_menu_);
        else execute_column_menu_command(command,edit_menu_);
    }
private:
    struct menu_context {
        bool tab_mode=false;
        int tab_index=-1;
        GUID tab_guid{};
        t_size menu_playlist=pfc::infinite_size;
        size_t epoch=0;
        int clicked_column=-1;
        size_t enabled_columns=0;
    };
    menu_context edit_menu_;
    HWND hwnd_ = nullptr, tabs_ = nullptr, search_ = nullptr, list_ = nullptr, header_ = nullptr, notice_ = nullptr, add_ = nullptr, tab_list_ = nullptr;
    HWND tab_list_popup_ = nullptr;
    bool tab_list_open_ = false; // The overflow button's playlist list is open.
    bool tab_list_dwm_rounded_ = false, tab_list_tracking_ = false;
    bool tab_list_reordering_ = false, tab_list_suppress_click_ = false;
    ULONGLONG tab_list_closed_tick_ = 0;
    int tab_list_scroll_y_ = 0, tab_list_hover_ = -1, tab_list_scroll_dir_ = 0;
    modern_playlist::overflow_popup_zone tab_list_hover_zone_ = modern_playlist::overflow_popup_zone::none;
    int tab_list_drag_from_ = -1, tab_list_drag_before_ = -1;
    bool tab_list_drag_moved_ = false;
    POINT tab_list_drag_start_{};
    size_t tab_list_drag_epoch_ = 0;
    int tab_list_content_width_ = 0, tab_list_row_height_ = 0;
    RECT tab_list_anchor_{};
    t_size tab_list_active_ = pfc::infinite_size;
    std::vector<GUID> tab_list_ids_;
    std::vector<std::wstring> tab_list_names_;
    std::vector<bool> tab_list_playing_, tab_list_locked_, tab_list_pinned_;
    std::array<std::shared_ptr<modern_playlist::cover_pixels>,4> tab_list_arrow_pixels_;
    int tab_list_arrow_hw_ = 0, tab_list_arrow_h_ = 0;
    COLORREF tab_list_arrow_color_ = 0, tab_list_arrow_hover_color_ = 0;
    static constexpr UINT_PTR tab_list_scroll_timer = 1;
    HWND search_field_=nullptr, search_scope_=nullptr, search_action_=nullptr;
    bool search_action_hovered_=false, search_history_open_=false;
    bool search_is_richedit_=false, search_ime_composing_=false;
    int search_action_click_x_=-1;
    HWND search_history_popup_=nullptr;
    HWND search_field_subpopup_=nullptr;
    std::vector<std::string> search_history_items_;
    int search_history_hover_=-1;
    int search_field_subhover_=-1;
    bool search_history_hover_close_=false, search_history_tracking_=false;
    bool search_history_compact_=false, search_history_dwm_rounded_=false;
    bool search_field_subtracking_=false, search_field_sub_dwm_rounded_=false;
    bool search_selector_dwm_rounded_=false;
    ULONGLONG search_history_closed_tick_=0;
    std::wstring pending_history_query_;
    bool divider_lock_notice_active_=false;
    HWND ungrouped_view_=nullptr, grouped_view_=nullptr, grouping_tooltip_=nullptr, grouping_tooltip_target_=nullptr;
    std::wstring grouping_tooltip_text_;
    bool grouping_tooltip_ulw_=false;
    RECT grouping_tooltip_rect_{};
    unsigned grouping_tooltip_alpha_=255;
    HWND sort_tracks_=nullptr; bool sort_menu_open_=false; // The search row's Sort button and its open menu.
    HWND hovered_grouping_button_=nullptr, mouse_focused_grouping_=nullptr;
    RECT search_row_rect_{}, search_edit_face_{}, search_count_rect_{};
    int search_selector_sep_x_=-1;
    std::wstring search_match_count_text_;
    std::wstring search_inline_notice_;
    std::wstring viewport_notice_;
    bool search_status_is_error_=false;
    std::optional<size_t> library_search_match_count_;
    bool tabs_join_header_=false; // Top manager directly above the column header.
    // Window themes applied by theme()/update_search_controls(). Reapplying an
    // unchanged theme repaints the control immediately, which flickers on Apply.
    bool search_themed_=false; int themed_dark_=-1;
    bool startup_filled_=false; // The first visible erase covered the panel.
    HWND scrollbar_=nullptr, search_field_list_=nullptr, search_scope_list_=nullptr;
    HWND hovered_search_selector_=nullptr, open_search_selector_=nullptr;
    HWND opening_search_popup_=nullptr; // A list its selector is about to show (see open_search_popup()).
    bool search_selector_mouse_=false;
    int search_selector_pixels_=0; // Widest field or scope label plus the face's insets and chevron.
    std::array<int,modern_playlist::search_field_count> search_field_widths_{};
    std::array<int,2> search_scope_widths_{};
    int search_field_popup_width_=0, search_scope_popup_width_=0;
    HWND status_=nullptr, search_mode_btn_=nullptr, sort_az_=nullptr, sort_za_=nullptr, reveal_active_=nullptr;
    HWND hovered_manager_button_=nullptr, mouse_focused_manager_=nullptr;
    modern_playlist::search_settings search_settings_;
    modern_playlist::incremental_search incremental_;
    std::vector<std::wstring> highlight_terms_;
    std::wstring applied_query_;
    t_size search_reveal_=pfc::infinite_size;
    titleformat_object::ptr typing_search_, wallpaper_script_;
    ui_element_instance_callback_ptr callback_;
    HBRUSH background_ = nullptr, edit_background_ = nullptr, search_pill_brush_ = nullptr, popup_background_ = nullptr;
    HFONT font_ = nullptr, bold_font_ = nullptr, tabs_font_ = nullptr, default_font_ = nullptr;
    palette_colors colors_ = palette::dark;
    int row_pixels_ = 30, tab_pixels_ = 30, text_pixels_ = 19, header_pixels_ = 31;
    int search_line_pixels_ = 19; // The default font's own line height: the search box's text line.
    // Track row heights for each view, and group header lines (see theme()).
    int ungrouped_row_pixels_ = 30, grouped_row_pixels_ = 30, group_line_pixels_ = 30, automatic_row_pixels_ = 30;
    modern_playlist::viewport_style viewport_style_; // As last sent to the track list.
    UINT dpi_ = 96;
    int zoom_percent_ = 100, zoom_wheel_ = 0;
    bool zoom_shown_ = false; // The status bar shows the zoom (see show_zoom_indicator()).
    std::wstring status_notice_;
    bool status_notice_lock_ = false;
    bool destroying_ = false;
    bool tabs_dirty_ = true;
    bool center_active_tab_ = false;
    std::optional<GUID> center_active_tab_guid_;
    bool manager_bottom_=false;
    modern_playlist::manager_geometry manager_;
    modern_playlist::tab_text_renderer tab_text_;
    t_size measured_playing_=pfc::infinite_size;
    std::shared_ptr<modern_playlist::cover_pixels> speaker_pixels_, lock_pixels_, pin_pixels_, close_pixels_;
    COLORREF speaker_color_=0, lock_color_=0, pin_color_=0, close_color_=0;
    std::vector<std::wstring> tab_names_;
    int drag_before_=-1;
    size_t drag_epoch_=0;
    Microsoft::WRL::ComPtr<modern_playlist::viewport_accessibility> manager_accessible_;
    bool show_scrollbar_ = true, show_status_ = true;
    bool show_tabs_ = false, show_header_ = true, headers_follow_alignment_ = true, header_bold_ = false;
    bool columns_view_grouped_ = false;
    bool is_dark_mode() const noexcept {
        if (callback_.is_valid()) return callback_->is_dark_mode();
        return ui_config_manager::g_is_dark_mode();
    }
    bool is_layout_editing() const {
        return callback_.is_valid() && callback_->is_edit_mode_enabled();
    }
    const palette_colors& current_palette() const noexcept { return colors_; }
    std::wstring notice_text_;
    // One column layout belongs to the panel and is used by every playlist.
    std::vector<column> columns_;
    std::vector<int> visible_columns_;
    bool columns_artwork_in_header_=false;
    std::vector<t_size> rows_;
    std::vector<modern_playlist::playlist_row<metadb_handle_ptr>> row_data_;
    modern_playlist::core_settings core_;
    modern_playlist::grouping_settings grouping_;
    std::vector<t_size> filtered_rows_;
    std::vector<modern_playlist::viewport_group> groups_;
    std::vector<std::vector<t_size>> group_members_;
    std::vector<std::string> group_ids_;
    std::map<std::string,bool> collapsed_;
    // The track a click on a collapsed group's header focused, and when.
    t_size group_click_item_=pfc::infinite_size; ULONGLONG group_click_time_=0;
    titleformat_object::ptr group_labels_[6], group_sort_; // Top, bottom and third line, left then right.
    t_size auto_item_=pfc::infinite_size;
    int playing_group_=-1, stopped_group_=-1;
    t_size playing_group_item_=pfc::infinite_size;
    bool dynamic_info_pending_=false;
    // A track to reveal once the list has room again (see reveal_row()).
    t_size reveal_playlist_=pfc::infinite_size, reveal_item_=pfc::infinite_size;
    // Next, Previous, Play or a double-click stops the current track before the
    // new one starts, and a new track's playlist location can follow its
    // callback (see update_state_deferred()). Through both gaps the previous
    // playing location stands (see playing_location()).
    enum class track_switch { none, stopped, started } track_switch_=track_switch::none;
    mutable t_size held_playlist_=pfc::infinite_size, held_item_=pfc::infinite_size; // The last playing location.
    // Scroll positions for the saved layout (see capture_view_position()),
    // and those loaded with it, until the panel's first refresh restores them.
    modern_playlist::view_position saved_view_;
    std::optional<modern_playlist::view_position> view_restore_;
    // The playlist the rows were built from, and where the list was left in
    // others shown before (see remember_list_position()).
    std::optional<std::array<uint32_t,4>> shown_playlist_;
    std::map<std::array<uint32_t,4>,modern_playlist::view_position> list_positions_;
    ui_selection_holder::ptr selection_holder_; // While focus is in the panel (see hold_selection()).
    t_uint32 edit_context_id_ = 0;
    bool has_edit_context_ = false;
    bool apply_filter_next_=true;
    unsigned group_base_pattern_=0;
    modern_playlist::artwork_cache covers_;
    struct completed_cover {
        std::string key;
        size_t epoch=0;
        std::shared_ptr<modern_playlist::cover_pixels> pixels;
    };
    struct cover_loader_state {
        std::mutex mutex;
        std::vector<completed_cover> completed;
        std::set<std::pair<size_t,std::string>> in_flight;
        size_t active_jobs=0;
        bool notify_posted=false;
        std::atomic<bool> alive{true};
        std::atomic<size_t> disk_writes{0};
        std::atomic<bool> prune_running{false};
        HWND notify_hwnd=nullptr;
    };
    static constexpr size_t max_cover_jobs=4;
    std::shared_ptr<cover_loader_state> cover_loader_=std::make_shared<cover_loader_state>();
    std::vector<std::future<void>> cover_jobs_;
    std::wstring disk_cache_dir_;
    bool disk_cache_dir_resolved_=false;
    modern_playlist::artwork_settings artwork_;
    size_t artwork_epoch_=0, wallpaper_job_epoch_=0;
    std::future<std::shared_ptr<modern_playlist::cover_pixels>> wallpaper_job_;
    std::shared_ptr<modern_playlist::cover_pixels> wallpaper_, surface_;
    std::string wallpaper_key_, wallpaper_job_key_;
    bool wallpaper_known_=false, composing_surface_=false;
    HBRUSH surface_brush_=nullptr, search_surface_brush_=nullptr;
    // Pseudo transparency's blurred parent capture. Recomposing the surface
    // reuses it; check_parent_background() replaces it when the parent's
    // pixels or this panel's place in the parent change. F5 discards it.
    std::shared_ptr<modern_playlist::cover_pixels> parent_capture_;
    modern_playlist::cover_pixels parent_raw_, parent_scratch_; // Unblurred, for change detection.
    std::array<RECT,3> parent_capture_key_{};
    ULONGLONG parent_check_due_=0, parent_move_due_=0, parent_busy_until_=0;
    bool parent_watch_=false, parent_repaint_posted_=false;
    void forget_parent_capture() { parent_capture_.reset(); parent_raw_={}; }
    void clear_surface() {
        surface_.reset();
        if(search_surface_brush_) { DeleteObject(search_surface_brush_); search_surface_brush_=nullptr; }
        if(surface_brush_) { DeleteObject(surface_brush_); surface_brush_=nullptr; }
    }
    void toggle_background() {
        artwork_.enabled=!artwork_.enabled;
        // Preserve the source/options while hiding the background, and reject stale jobs.
        refresh_artwork(false,false);
    }
    std::wstring disk_cover_cache_dir() {
        if(disk_cache_dir_resolved_) return disk_cache_dir_;
        disk_cache_dir_resolved_=true;
        const char* profile_raw=core_api::get_profile_path();
        if(!profile_raw || !*profile_raw) return {};
        std::wstring profile_dir;
        try {
            pfc::string8 profile_native;
            if(filesystem::g_get_native_path(profile_raw,profile_native,cover_abort_)) profile_dir=wide(profile_native.c_str());
        } catch(...) {}
        if(profile_dir.empty()) {
            std::string raw(profile_raw);
            if(raw.rfind("file://",0)==0) raw.erase(0,7);
            profile_dir=wide(raw.c_str());
        }
        while(!profile_dir.empty() && (profile_dir.back()==L'\\' || profile_dir.back()==L'/')) profile_dir.pop_back();
        if(!profile_dir.empty()) disk_cache_dir_=profile_dir+L"\\foo_modernplaylist\\cover_cache";
        return disk_cache_dir_;
    }
    void prune_finished_cover_jobs() {
        cover_jobs_.erase(std::remove_if(cover_jobs_.begin(),cover_jobs_.end(),[](std::future<void>& f) {
            return !f.valid() || f.wait_for(std::chrono::milliseconds(0))==std::future_status::ready;
        }),cover_jobs_.end());
    }
    void refresh_artwork(bool retain_background=false,bool clear_covers=true,bool clear_disk=false) {
        ++artwork_epoch_; if(clear_covers) covers_.clear();
        if(clear_disk && !destroying_) {
            const auto dir=disk_cover_cache_dir();
            if(!dir.empty()) {
                const std::wstring old_dir=dir+L".old."+std::to_wstring(GetTickCount64());
                if(MoveFileW(dir.c_str(),old_dir.c_str())) {
                    auto* abort=&cover_abort_;
                    prune_finished_cover_jobs();
                    cover_jobs_.push_back(std::async(std::launch::async,[old_dir,abort] {
                        modern_playlist::remove_disk_cache_dir(old_dir,*abort);
                    }));
                }
            }
        }
        if(!retain_background) { wallpaper_.reset(); forget_parent_capture(); }
        wallpaper_known_=false;
        clear_surface(); invalidate_all();
    }

    abort_callback_impl cover_abort_;
    titleformat_object::ptr group_script_, tooltip_script_;
    metadb_handle_list items_;
    std::vector<std::wstring> queries_;
    t_size active_ = pfc::infinite_size;
    modern_playlist::drop_registrations drop_targets_;
    std::shared_ptr<bool> drag_alive_=std::make_shared<bool>(true);
    IDataObject* drag_object_=nullptr;
    GUID drag_playlist_{};
    metadb_handle_list drag_items_;
    std::vector<t_size> drag_indices_;
    size_t drag_content_epoch_=0;
    ULONGLONG drop_scroll_time_=0;
    int drop_tab_=-1;
    bool rebuilding_ = false, pending_ = false, dragging_tracks_ = false;
    size_t playlist_epoch_ = 0, content_epoch_ = 0;
    // Register the tracker with the panel, never from inside a playlist callback.
    // Its destructor unregisters it when the panel is released.
    playlist_position_reference_tracker ensure_visible_position_;
    size_t ensure_visible_request_ = 0;
    bool fitting_columns_ = false;
    int sort_column_ = -1, sort_direction_ = 1, drag_tab_ = -1;
    HWND drag_ghost_ = nullptr; POINT drag_tab_start_{}, drag_grab_{}; bool drag_tab_moved_ = false;
    HWND drag_badge_ = nullptr; // The dragged track count beside the pointer.
    modern_playlist::track_drop_source* drag_source_ = nullptr;
    std::wstring drag_badge_count_; modern_playlist::drop_description drag_badge_drop_; // What the badge shows.
    // What a drop at the pointer would do. Every panel shares it: the drop
    // target under the pointer, in any panel, writes it and clears it when the
    // pointer leaves, and the panel the drag started in shows it on its badge.
    static inline modern_playlist::drop_description drop_description_;
    bool add_drop_ = false; // + is the drop target, and shows its hover face.
    // Inline tab rename: the edit box (a child of the strip), the playlist it
    // renames, the strip area its frame covers, and where focus returns.
    HWND rename_edit_ = nullptr, rename_focus_ = nullptr;
    GUID rename_guid_{}, clicked_tab_{}; // clicked_tab_: the tab the last single click activated.
    RECT rename_frame_{};
    std::wstring cell_;
    int header_candidate_=-1, header_before_=-1;
    int header_resize_left_=-1, header_resize_right_=-1;
    int header_resize_x_=0, header_resize_left_width_=0, header_resize_right_width_=0;
    POINT header_start_{}, header_grab_{}; // header_grab_: the clicked point within the dragged column.
    // Whether the pointer is over the column header, and whether the
    // dividers are drawn: once it has been there for the hover time.
    bool header_hovered_=false, header_dividers_shown_=false;
    bool grouping_tooltip_header_=false;
    int header_tooltip_logical_=-1;
    HWND header_ghost_=nullptr;
    HBITMAP header_bitmap_=nullptr;
    SIZE header_ghost_size_{};
    enum class hover_area { none, search, playlist };
    hover_area hover_ = hover_area::none;
    int hovered_tab_ = -1;
    bool hovered_close_ = false; // The pointer is on the hovered tab's close target.
    int tab_wheel_accumulator_ = 0;
    int scale(int n) const { return MulDiv(n, static_cast<int>(dpi_) * zoom_percent_, 9600); }
    void update_dpi() {
        using get_dpi_t = UINT(WINAPI*)(HWND);
        const auto get_dpi = reinterpret_cast<get_dpi_t>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
        if (get_dpi) dpi_ = std::max(96U, get_dpi(hwnd_));
        else { HDC dc=GetDC(hwnd_); dpi_=GetDeviceCaps(dc,LOGPIXELSX); ReleaseDC(hwnd_,dc); }
    }
    // Ctrl+wheel, and a touchpad pinch (which Windows sends as Ctrl+wheel),
    // change the zoom only with Panel Settings → Advanced's option; otherwise
    // they do nothing, rather than scroll.
    void zoom(short delta) {
        if (!core_.wheel_zoom) { zoom_wheel_=0; return; }
        zoom_wheel_ += delta;
        const int steps=zoom_wheel_/WHEEL_DELTA; zoom_wheel_%=WHEEL_DELTA;
        set_zoom(std::clamp(zoom_percent_+steps*10,50,250));
    }
    // Also at 50% and 250%, where the wheel no longer changes it, the status
    // bar shows the zoom while it is being changed.
    void set_zoom(int percent) {
        show_zoom_indicator();
        if (percent==zoom_percent_) return;
        capture_columns(); zoom_percent_=percent;
        const int sorted=sort_column_;
        theme(); make_columns(); sort_column_=sorted; layout(); invalidate_all();
    }
    // The zoom shows at the status bar's right, before the sort buttons,
    // until it has not changed for zoom_indicator_ms.
    void show_zoom_indicator() {
        divider_lock_notice_active_=false;
        if(hwnd_) KillTimer(hwnd_,status_notice_timer);
        status_notice_.clear(); status_notice_lock_=false;
        zoom_shown_=true; SetTimer(hwnd_,zoom_indicator_timer,zoom_indicator_ms,nullptr);
        if(status_) InvalidateRect(status_,nullptr,FALSE);
    }
    void hide_zoom_indicator() {
        KillTimer(hwnd_,zoom_indicator_timer);
        if(!zoom_shown_) return;
        zoom_shown_=false; if(status_) InvalidateRect(status_,nullptr,FALSE);
    }
    void forget_child(HWND wnd) noexcept {
        if(wnd==tabs_ && manager_accessible_) manager_accessible_->disconnect();
        if(wnd==hovered_manager_button_) hovered_manager_button_=nullptr;
        if(wnd==mouse_focused_manager_) mouse_focused_manager_=nullptr;
        if(wnd==hovered_grouping_button_) hovered_grouping_button_=nullptr;
        if(wnd==mouse_focused_grouping_) mouse_focused_grouping_=nullptr;
        if(wnd==grouping_tooltip_target_) { hide_grouping_tooltip(); grouping_tooltip_target_=nullptr; }
        for (HWND* child : {&tabs_,&search_,&list_,&header_,&notice_,&add_,&tab_list_,&search_field_,&search_scope_,&search_action_,&ungrouped_view_,&grouped_view_,&sort_tracks_,&status_,&search_mode_btn_,&sort_az_,&sort_za_,&reveal_active_,&scrollbar_,&search_field_list_,&search_scope_list_})
            if (*child==wnd) *child=nullptr;
    }
    void begin_destroy() noexcept {
        if (destroying_) return;
        destroying_=true;
        end_rename(false);
        close_tab_list_popup();
        close_search_history_popup();
        selection_holder_.release();
        clear_edit_context();
        if(grouping_tooltip_) { DestroyWindow(grouping_tooltip_); grouping_tooltip_=nullptr; }
        cancel_header_drag();
        stop_track_drop();
        if(manager_accessible_) manager_accessible_->disconnect();
        cover_loader_->alive.store(false,std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(cover_loader_->mutex);
            cover_loader_->notify_hwnd=nullptr;
        }
        cover_abort_.abort();
        for(auto& job:cover_jobs_) if(job.valid()) job.wait();
        cover_jobs_.clear();
        if(wallpaper_job_.valid()) wallpaper_job_.wait();
        if(hwnd_) { KillTimer(hwnd_,4); KillTimer(hwnd_,wallpaper_timer); KillTimer(hwnd_,parent_timer); KillTimer(hwnd_,5); KillTimer(hwnd_,incremental_timer); KillTimer(hwnd_,header_divider_timer); KillTimer(hwnd_,zoom_indicator_timer); KillTimer(hwnd_,status_notice_timer); KillTimer(hwnd_,paste_notice_timer); }
        queue_windows.erase(std::remove(queue_windows.begin(),queue_windows.end(),hwnd_),queue_windows.end());
        active_panels.erase(std::remove(active_panels.begin(),active_panels.end(),this),active_panels.end());
        if (hwnd_) KillTimer(hwnd_,state_timer);
        // Default UI can destroy the HWND before releasing this service object.
        // Capture while the controls still exist; later get_configuration() uses
        // the saved column data without sending messages to dead/reused HWNDs.
        try { save_playlist_columns(); capture_view_position(); } catch (...) { /* Keep the last saved layout. */ }
        set_callback_flags(0);
        play_callback_reregister(0);
        pending_=false;
        dragging_tracks_=false;
        drag_tab_=-1;
        if (drag_ghost_) { DestroyWindow(drag_ghost_); drag_ghost_=nullptr; }
        hide_drag_badge();
        if (hwnd_) KillTimer(hwnd_,search_timer);
        cancel_search_history();
        close_tab_list_popup();
        close_search_history_popup();
        for (HWND child : {tabs_,search_,list_,header_,add_,tab_list_,search_field_,search_scope_,search_action_,ungrouped_view_,grouped_view_,sort_tracks_,status_,search_mode_btn_,sort_az_,sort_za_,reveal_active_,notice_,scrollbar_,search_field_list_,search_scope_list_})
            if (child) RemoveWindowSubclass(child,child_proc,1);
        if ((list_ && GetCapture()==list_) || (tabs_ && GetCapture()==tabs_)) ReleaseCapture();
    }
    static void write_search(ui_element_config_builder& b,const modern_playlist::search_settings& settings) {
        b << t_uint32(settings.visible) << t_uint32(0) << t_uint32(0)
          << t_uint32(settings.field) << t_uint32(settings.scope) << t_uint32(settings.color);
    }
    static modern_playlist::search_settings read_search(ui_element_config_parser& p,t_uint32 version) {
        modern_playlist::search_settings settings;
        if(version<11) return settings;
        t_uint32 visible,group,locate,field,scope,color;
        p >> visible >> group >> locate >> field >> scope >> color;
        if(visible>1 || group>1 || locate>1 || field>=(version>=16?modern_playlist::search_field_count:4U) || scope>1 || color>0xffffff)
            throw std::runtime_error("Invalid search settings");
        settings.visible=visible!=0; settings.typing_field=group?modern_playlist::search_field_count:1;
        settings.field=field; settings.scope=scope; settings.color=color; return settings;
    }
    static void write_artwork(ui_element_config_builder& b,const modern_playlist::artwork_settings& s) {
        // Preserve the retired reflection field's slot for existing configurations.
        b << t_uint32(s.aspect) << t_uint32(0) << t_uint32(s.artist) << t_uint32(s.margin)
          << t_uint32(s.source) << t_uint32(s.opacity) << t_uint32(s.blur) << t_uint32(s.mode) << t_uint32(s.region) << pfc::string8(s.path.c_str());
    }
    static modern_playlist::artwork_settings read_artwork(ui_element_config_parser& p,t_uint32 version) {
        modern_playlist::artwork_settings s; if(version<12) return s;
        t_uint32 aspect,reflection,artist; pfc::string8 path;
        p >> aspect >> reflection >> artist >> s.margin >> s.source >> s.opacity >> s.blur >> s.mode >> s.region >> path;
        s.aspect=aspect!=0; s.artist=artist!=0; s.path=path.c_str();
        if(version<23) {
            if(s.source>3 || s.mode>4 || s.region>2) throw std::runtime_error("Invalid legacy artwork settings");
            if(s.mode!=1 && s.mode!=4) s.mode=4;
            if(s.region==2) s.region=1;
        }
        s.enabled=s.source!=0;
        if(version<29 && s.source==0) s.source=2; // Off keeps backgrounds disabled, with front cover selected.
        if(aspect>1 || reflection>1 || artist>1 || !modern_playlist::valid_artwork(s)) throw std::runtime_error("Invalid artwork settings");
        return s;
    }
    static void read_artwork_enabled(ui_element_config_parser& p,t_uint32 version,modern_playlist::artwork_settings& s) {
        if(version<29) return; // read_artwork already migrated the old Off/source choice.
        t_uint32 enabled; p >> enabled;
        if(enabled>1) throw std::runtime_error("Invalid background enable flag");
        s.enabled=enabled!=0;
    }
    static bool read_scrollbar(ui_element_config_parser& p,t_uint32 version) {
        if(version<13) return true;
        t_uint32 visible; p >> visible;
        if(visible>1) throw std::runtime_error("Invalid scrollbar visibility");
        return visible!=0;
    }
    static bool read_status(ui_element_config_parser& p,t_uint32 version) {
        if(version<14) return true;
        t_uint32 visible; p >> visible;
        if(visible>1) throw std::runtime_error("Invalid status bar visibility");
        return visible!=0;
    }
    static bool read_tooltip_target(ui_element_config_parser& p,t_uint32 version) {
        if(version<15) return true;
        t_uint32 selected; p >> selected;
        if(selected>1) throw std::runtime_error("Invalid tooltip target");
        return selected!=0;
    }
    static bool read_rating_dots(ui_element_config_parser& p,t_uint32 version) {
        if(version<17) return false;
        t_uint32 dots; p >> dots;
        if(dots>1) throw std::runtime_error("Invalid rating style");
        return dots!=0;
    }
    static bool read_group_artwork_in_header(ui_element_config_parser& p,t_uint32 version) {
        if(version<20) return true;
        t_uint32 header_artwork; p >> header_artwork;
        if(header_artwork>1) throw std::runtime_error("Invalid group artwork placement");
        return header_artwork!=0;
    }
    static void write_appearance(ui_element_config_builder& b,const modern_playlist::core_settings& core,const modern_playlist::grouping_settings& groups) {
        b << t_uint32(core.minimum_row_height_enabled) << t_uint32(core.minimum_row_height) << t_uint32(groups.header_rows);
        // Store signed point offsets as dropdown indices (0-6). This block
        // keeps the top and bottom lines' fonts; line 3's follow in version 36.
        for(size_t i=0;i<4;++i) b << t_uint32(groups.fonts[i].size_offset+2) << t_uint32(groups.fonts[i].bold);
    }
    static void read_appearance(ui_element_config_parser& p,t_uint32 version,modern_playlist::core_settings& core,modern_playlist::grouping_settings& groups) {
        if(version<21) return;
        t_uint32 enabled,height,rows; p >> enabled >> height >> rows;
        if(enabled>1 || height<1 || height>300 || rows<2 || rows>3) throw std::runtime_error("Invalid row heights");
        auto fonts=modern_playlist::default_group_fonts;
        for(size_t i=0;i<4;++i) {
            auto& font=fonts[i]; t_uint32 size,bold; p >> size >> bold;
            if(size>6 || bold>1) throw std::runtime_error("Invalid group font");
            font.size_offset=static_cast<int>(size)-2; font.bold=bold!=0;
        }
        core.minimum_row_height_enabled=enabled!=0; core.minimum_row_height=height;
        groups.header_rows=rows; groups.fonts=fonts;
    }
    static void write_groups(ui_element_config_builder& b,const modern_playlist::grouping_settings& settings) {
        b << t_uint32(settings.enabled) << t_uint32(settings.playlist_filter) << t_uint32(settings.collapse_default)
          << t_uint32(settings.autocollapse) << t_uint32(0) << t_uint32(0) // Retired minimum/extra padding slots.
          << t_uint32(settings.pattern) << t_uint32(settings.patterns.size());
        for(const auto& p:settings.patterns)
            b << pfc::string8(p.label.c_str()) << pfc::string8(p.key.c_str()) << pfc::string8(p.l1.c_str()) << pfc::string8(p.r1.c_str())
              << pfc::string8(p.l2.c_str()) << pfc::string8(p.r2.c_str()) << pfc::string8(p.sort_order.c_str()) << pfc::string8(p.playlist_filter.c_str())
              << t_uint32(p.show_headers);
    }
    static modern_playlist::grouping_settings read_groups(ui_element_config_parser& p,t_uint32 version) {
        modern_playlist::grouping_settings settings;
        t_uint32 enabled,filter,collapsed,automatic,minimum,extra,index,count;
        p >> enabled >> filter >> collapsed >> automatic >> minimum >> extra >> index >> count;
        if(enabled>1 || filter>1 || collapsed>1 || automatic>1 || minimum>100 || extra>100 || count<1 || count>64 || index>=count)
            throw std::runtime_error("Invalid grouping settings");
        settings.enabled=enabled!=0; settings.playlist_filter=filter!=0; settings.collapse_default=collapsed!=0; settings.autocollapse=automatic!=0;
        // Consume legacy padding counts without applying them. Artwork columns
        // still add the space they need using the current viewport geometry.
        settings.pattern=index; settings.patterns.clear();
        for(t_uint32 i=0;i<count;++i) {
            modern_playlist::group_pattern pattern;
            std::string* fields[]={&pattern.label,&pattern.key,&pattern.l1,&pattern.r1,&pattern.l2,&pattern.r2,&pattern.sort_order,&pattern.playlist_filter};
            for(auto field:fields) { pfc::string8 text; p >> text; if(text.length()>16384) throw std::runtime_error("Group pattern too long"); *field=text.c_str(); }
            if(version>=19) {
                t_uint32 headers; p >> headers;
                if(headers>1) throw std::runtime_error("Invalid group header flag");
                pattern.show_headers=headers!=0;
            }
            if(pattern.label.empty() || (pattern.show_headers && pattern.key.empty())) throw std::runtime_error("Empty group pattern");
            if(pattern.r1=="[%date%]") pattern.r1=modern_playlist::group_pattern{}.r1;
            settings.patterns.push_back(std::move(pattern));
        }
        // Older templates all show headers. Offer the new opt-out without
        // changing their filters, selected template or master grouping switch.
        if(version<19 && settings.patterns.size()<64)
            settings.patterns.push_back(modern_playlist::ungrouped_pattern());
        return settings;
    }
    static bool read_manager_position(ui_element_config_parser& p,t_uint32 version) {
        if(version<10) return false;
        t_uint32 bottom; p >> bottom;
        if(bottom>1) throw std::runtime_error("Invalid manager position");
        return bottom!=0;
    }
    static void write_columns(ui_element_config_builder& b, const std::vector<column>& columns) {
        b << t_uint32(columns.size());
        for (const auto& c : columns)
            b << pfc::string8(c.title.c_str()) << pfc::string8(c.pattern.c_str())
              << t_uint32(c.width) << t_uint32(c.align) << t_uint32(c.visible)
              << pfc::string8(c.secondary_pattern.c_str()) << t_uint32(c.state)
              << t_uint32(c.percent) << pfc::string8(c.ref.c_str()) << pfc::string8(c.sort_pattern.c_str());
    }
    static std::vector<column> read_columns(ui_element_config_parser& p,t_uint32 version) {
        t_uint32 count; p >> count;
        if (count == 0 || count > 64) throw std::runtime_error("Invalid column count");
        std::vector<column> loaded;
        for (t_uint32 i=0;i<count;++i) {
            pfc::string8 title, pattern; t_uint32 width, align, visible;
            p >> title >> pattern >> width >> align >> visible;
            if (width < 20 || width > 4000 || align > 2)
                throw std::runtime_error("Invalid column dimensions");
            loaded.push_back({title.c_str(),pattern.c_str(),static_cast<int>(width),static_cast<int>(align),visible != 0});
            if (version>=7) {
                pfc::string8 secondary; t_uint32 state; p >> secondary >> state;
                if (state>1) throw std::runtime_error("Invalid column type");
                loaded.back().secondary_pattern=secondary.c_str(); loaded.back().state=state!=0;
            } else if (pattern=="%title%") loaded.back().secondary_pattern="[%artist%]";
            if (version>=8) {
                t_uint32 percent; pfc::string8 ref, sort; p >> percent >> ref >> sort;
                if (percent>100000 || ref.length()>64 || sort.length()>16384) throw std::runtime_error("Invalid column metadata");
                loaded.back().percent=static_cast<int>(percent); loaded.back().ref=ref.c_str(); loaded.back().sort_pattern=sort.c_str();
            } else loaded.back().ref=loaded.back().state?"State":"Text";
        }
        if (std::none_of(loaded.begin(),loaded.end(),[](const auto& c){return c.visible;}))
            loaded[0].visible=true;
        if (version<7 && loaded.size()<64) loaded.insert(loaded.begin(),state_column());
        if (version<8) {
            int total=0; for (const auto& c:loaded) if (c.visible) total+=c.width;
            for (auto& c:loaded) if (c.visible) c.percent=std::max(1,c.width*10000/total);
        }
        return loaded;
    }
    static std::vector<column> read_legacy_playlist_columns(ui_element_config_parser& p,t_uint32 version,
        std::vector<column> loaded,const GUID* active_id) {
        if(version<5 || version>=18) return loaded;
        t_uint32 count; p >> count;
        if(count>65536) throw std::runtime_error("Invalid playlist layout count");
        bool matched_active=false;
        // Select one shared layout. Consume all legacy records even after a
        // match, so the following panel settings stay aligned in the stream.
        for(t_uint32 i=0;i<count;++i) {
            GUID id; p >> id;
            auto legacy=read_columns(p,version);
            const bool matches=active_id && id==*active_id;
            if(i==0 || (!matched_active && matches)) {
                loaded=std::move(legacy); matched_active=matches;
            }
        }
        return loaded;
    }
    static void write_tab_appearance(ui_element_config_builder& b,const modern_playlist::core_settings& core) {
        b << t_uint32(core.tab_highlight_text) << t_uint32(core.tab_underline) << t_uint32(core.tab_separators)
          << t_uint32(core.tab_custom_highlight) << t_uint32(core.tab_highlight_color) << t_uint32(core.tab_color_emoji);
    }
    static void read_tab_appearance(ui_element_config_parser& p,t_uint32 version,modern_playlist::core_settings& core) {
        if(version<25) return;
        t_uint32 text,underline,separators,custom,color;
        p >> text >> underline >> separators >> custom >> color;
        if(text>1 || underline>1 || separators>1 || custom>1 || color>0xffffff)
            throw std::runtime_error("Invalid tab appearance");
        core.tab_highlight_text=text!=0; core.tab_underline=underline!=0; core.tab_separators=separators!=0;
        core.tab_custom_highlight=custom!=0; core.tab_highlight_color=color;
        if(version>=26) {
            t_uint32 colored; p >> colored;
            if(colored>1) throw std::runtime_error("Invalid tab emoji color setting");
            core.tab_color_emoji=colored!=0;
        }
    }
    static void write_typing_search(ui_element_config_builder& b,const modern_playlist::search_settings& search) {
        b << t_uint32(search.typing_field);
    }
    static void read_typing_search(ui_element_config_parser& p,t_uint32 version,modern_playlist::search_settings& search) {
        if(version<28) return;
        t_uint32 field; p >> field;
        if(field<1 || field>modern_playlist::search_field_count) throw std::runtime_error("Invalid typing search field");
        search.typing_field=field;
    }
    static void write_tooltip_opacity(ui_element_config_builder& b,const modern_playlist::core_settings& core) {
        b << t_uint32(core.tooltip_alpha);
    }
    static void read_tooltip_opacity(ui_element_config_parser& p,t_uint32 version,modern_playlist::core_settings& core) {
        if(version<30) return; // Older tooltips were opaque.
        t_uint32 alpha; p >> alpha;
        if(alpha>255) throw std::runtime_error("Invalid tooltip opacity");
        core.tooltip_alpha=alpha;
    }
    static void write_group_third_lines(ui_element_config_builder& b,const modern_playlist::grouping_settings& groups) {
        b << t_uint32(groups.patterns.size());
        for(const auto& pattern:groups.patterns) b << pfc::string8(pattern.l3.c_str()) << pfc::string8(pattern.r3.c_str());
    }
    static void read_group_third_lines(ui_element_config_parser& p,t_uint32 version,modern_playlist::grouping_settings& groups) {
        if(version<33) { // Older templates have no third line.
            for(auto& pattern:groups.patterns) { pattern.l3.clear(); pattern.r3.clear(); }
            return;
        }
        t_uint32 count; p >> count;
        if(count!=groups.patterns.size()) throw std::runtime_error("Invalid third group header lines");
        for(auto& pattern:groups.patterns) {
            pfc::string8 left,right; p >> left >> right;
            if(left.length()>16384 || right.length()>16384) throw std::runtime_error("Invalid third group header line");
            pattern.l3=left.c_str(); pattern.r3=right.c_str();
        }
    }
    static void write_wheel_zoom(ui_element_config_builder& b,const modern_playlist::core_settings& core) {
        b << t_uint32(core.wheel_zoom);
    }
    static void read_wheel_zoom(ui_element_config_parser& p,t_uint32 version,modern_playlist::core_settings& core) {
        if(version<35) { core.wheel_zoom=false; return; } // Off for older layouts too.
        t_uint32 enabled; p >> enabled;
        if(enabled>1) throw std::runtime_error("Invalid zoom input setting");
        core.wheel_zoom=enabled!=0;
    }
    static void write_group_third_line_fonts(ui_element_config_builder& b,const modern_playlist::grouping_settings& groups) {
        for(size_t i=4;i<6;++i) b << t_uint32(groups.fonts[i].size_offset+2) << t_uint32(groups.fonts[i].bold);
    }
    static void read_group_third_line_fonts(ui_element_config_parser& p,t_uint32 version,modern_playlist::grouping_settings& groups) {
        if(version<36) { // Line 3 used the bottom line's fonts.
            groups.fonts[4]=groups.fonts[2]; groups.fonts[5]=groups.fonts[3];
            return;
        }
        for(size_t i=4;i<6;++i) {
            t_uint32 size,bold; p >> size >> bold;
            if(size>6 || bold>1) throw std::runtime_error("Invalid group font");
            groups.fonts[i].size_offset=static_cast<int>(size)-2; groups.fonts[i].bold=bold!=0;
        }
    }
    static void write_group_row_height(ui_element_config_builder& b,const modern_playlist::core_settings& core) {
        b << t_uint32(core.group_minimum_row_height_enabled) << t_uint32(core.group_minimum_row_height);
    }
    static void read_group_row_height(ui_element_config_parser& p,t_uint32 version,modern_playlist::core_settings& core) {
        if(version<32) {
            // The single minimum applied to both views.
            core.group_minimum_row_height_enabled=core.minimum_row_height_enabled;
            core.group_minimum_row_height=core.minimum_row_height;
            return;
        }
        t_uint32 enabled,height; p >> enabled >> height;
        if(enabled>1 || height<1 || height>300) throw std::runtime_error("Invalid grouped row height");
        core.group_minimum_row_height_enabled=enabled!=0; core.group_minimum_row_height=height;
    }
    static void write_view_position(ui_element_config_builder& b,const modern_playlist::view_position& view) {
        b << t_uint32(view.list) << t_uint32(view.group);
        for(const auto word:view.playlist) b << t_uint32(word);
        b << t_uint32(view.item) << t_uint32(view.offset) << t_uint32(view.tabs) << t_uint32(view.tab) << t_uint32(view.tab_offset);
    }
    static void read_view_position(ui_element_config_parser& p,t_uint32 version,modern_playlist::view_position& view) {
        if(version<31) return; // Older panels open at the top.
        t_uint32 list, group, offset, tabs, tab_offset; p >> list >> group;
        for(auto& word:view.playlist) { t_uint32 value; p >> value; word=value; }
        p >> view.item >> offset >> tabs >> view.tab >> tab_offset;
        if(list>1 || group>1 || tabs>1) throw std::runtime_error("Invalid view position");
        view.list=list!=0; view.group=group!=0; view.tabs=tabs!=0;
        view.offset=static_cast<int32_t>(offset); view.tab_offset=static_cast<int32_t>(tab_offset);
    }
    static void write_rating_spacing(ui_element_config_builder& b,const modern_playlist::core_settings& core) {
        b << t_uint32(core.rating_compact);
    }
    static void read_rating_spacing(ui_element_config_parser& p,t_uint32 version,modern_playlist::core_settings& core) {
        if(version<27) return;
        t_uint32 compact; p >> compact;
        if(compact>1) throw std::runtime_error("Invalid rating spacing");
        core.rating_compact=compact!=0;
    }
    static std::array<uint32_t,4> guid_words(const GUID& id) {
        auto bytes=[&](int first) {
            return uint32_t(id.Data4[first])|uint32_t(id.Data4[first+1])<<8|uint32_t(id.Data4[first+2])<<16|uint32_t(id.Data4[first+3])<<24;
        };
        return {uint32_t(id.Data1),uint32_t(id.Data2)|uint32_t(id.Data3)<<16,bytes(0),bytes(4)};
    }
    // Record where the track list and the tabs are scrolled, for the saved
    // layout. The list is anchored to the playlist item at the top of the view
    // (or to its group's header), the tabs to the leftmost visible tab, so
    // fonts, DPI, zoom and the window size can change before the restore.
    // While a refresh is queued, rows may be stale; the last capture stays.
    void capture_view_position() {
        if(!hwnd_ || !list_) return;
        if(!pending_) {
            saved_view_.list=false;
            auto pm=playlist_manager_v5::get();
            if(active_<pm->get_playlist_count()) capture_list_position(guid_words(pm->playlist_get_guid(active_)),saved_view_);
        }
        saved_view_.tabs=false;
        if(!manager_.widths.empty()) {
            size_t first=0; int x=manager_.padding;
            while(first+1<manager_.widths.size() && x+manager_.widths[first]<=manager_.offset) x+=manager_.widths[first++];
            saved_view_.tabs=true; saved_view_.tab=uint32_t(first);
            saved_view_.tab_offset=MulDiv(manager_.offset-x,9600,int(dpi_)*zoom_percent_);
        }
    }
    // The list fields of a view position, for the playlist the rows show.
    void capture_list_position(const std::array<uint32_t,4>& playlist,modern_playlist::view_position& view) const {
        view.list=false;
        const auto anchor=modern_playlist::get_playlist_scroll_anchor(list_);
        t_size item=pfc::infinite_size;
        if(anchor.row>=0 && size_t(anchor.row)<rows_.size()) item=rows_[size_t(anchor.row)];
        else if(anchor.group>=0 && size_t(anchor.group)<group_members_.size() && !group_members_[size_t(anchor.group)].empty())
            item=group_members_[size_t(anchor.group)].front();
        if(item>UINT32_MAX) return;
        view.list=true; view.group=anchor.row<0; view.playlist=playlist;
        view.item=uint32_t(item); view.offset=int32_t(std::lround(std::clamp(anchor.offset,-1e6,1e6)*1000));
    }
    // Switching playlists keeps each one's place in this panel: before the
    // list shows another playlist, the one it showed is remembered by GUID;
    // a playlist shown again returns to where it was, the same way as after a
    // restart. Positions of removed playlists are dropped. They are not saved.
    void remember_list_position() {
        if(!list_ || !shown_playlist_) return;
        auto& view=list_positions_[*shown_playlist_]; capture_list_position(*shown_playlist_,view);
        if(!view.list) list_positions_.erase(*shown_playlist_);
        auto pm=playlist_manager_v5::get();
        if(list_positions_.size()<=pm->get_playlist_count()) return;
        std::set<std::array<uint32_t,4>> current;
        for(t_size i=0;i<pm->get_playlist_count();++i) current.insert(guid_words(pm->playlist_get_guid(i)));
        for(auto entry=list_positions_.begin();entry!=list_positions_.end();)
            entry=current.count(entry->first)?std::next(entry):list_positions_.erase(entry);
    }
    bool return_to_list_position() {
        auto pm=playlist_manager_v5::get();
        if(active_>=pm->get_playlist_count()) return false;
        const auto found=list_positions_.find(guid_words(pm->playlist_get_guid(active_)));
        return found!=list_positions_.end() && restore_list_position(found->second);
    }
    // Once, after the panel's first refresh: scroll the tabs, and the list if
    // it shows the same playlist, back to where they were when foobar2000
    // closed.
    void restore_view_position(const modern_playlist::view_position& view) {
        if(view.tabs && !manager_.widths.empty()) {
            const size_t first=std::min<size_t>(view.tab,manager_.widths.size()-1);
            int x=manager_.padding; for(size_t i=0;i<first;++i) x+=manager_.widths[i];
            manager_.offset=x+scale(view.tab_offset); manager_.clamp();
            InvalidateRect(tabs_,nullptr,FALSE); update_arrows();
        }
        restore_list_position(view);
    }
    // Scroll the list back to a saved place if it shows that playlist. A track
    // that is now in a collapsed group shows the group's header at the top;
    // one that no longer exists, the track after it.
    bool restore_list_position(const modern_playlist::view_position& view) {
        auto pm=playlist_manager_v5::get();
        if(!view.list || (rows_.empty() && groups_.empty()) || active_>=pm->get_playlist_count() ||
            guid_words(pm->playlist_get_guid(active_))!=view.playlist) return false;
        const t_size item=view.item;
        modern_playlist::viewport_scroll_anchor anchor; anchor.offset=view.offset/1000.0;
        const auto row=std::lower_bound(rows_.begin(),rows_.end(),item);
        for(size_t g=0;g<groups_.size() && g<group_members_.size();++g) {
            const auto& members=group_members_[g];
            if(std::find(members.begin(),members.end(),item)==members.end()) continue;
            if(view.group || groups_[g].collapsed) { anchor.group=int(g); if(!view.group) anchor.offset=0; }
            break;
        }
        if(anchor.group<0) {
            if(rows_.empty()) return false;
            if(view.group || row==rows_.end() || *row!=item) anchor.offset=0;
            anchor.row=int(std::min<size_t>(size_t(row-rows_.begin()),rows_.size()-1));
        }
        modern_playlist::set_playlist_scroll_anchor(list_,anchor);
        return true;
    }
    void save_playlist_columns() {
        // Capture the panel's shared layout, including when no playlist exists.
        finish_header_resize(false);
        capture_columns();
    }
    static void write_group_origins(ui_element_config_builder& b,const modern_playlist::grouping_settings& settings) {
        b << t_uint32(settings.patterns.size());
        for(const auto& pattern:settings.patterns) b << t_uint32(pattern.builtin);
    }
    static void read_group_origins(ui_element_config_parser& p,t_uint32 version,modern_playlist::grouping_settings& settings) {
        if(version<24) {
            // Every panel started with the Album template at index 0, and
            // version 19 added the headerless No grouping template.
            for(auto& pattern:settings.patterns) pattern.builtin=false;
            if(settings.patterns.empty()) return;
            settings.patterns.front().builtin=true;
            const auto none=modern_playlist::ungrouped_pattern();
            const auto found=std::find_if(settings.patterns.begin()+1,settings.patterns.end(),
                [&](const auto& pattern){return !pattern.show_headers && pattern.label==none.label;});
            if(found!=settings.patterns.end()) found->builtin=true;
            return;
        }
        t_uint32 count; p >> count;
        if(count!=settings.patterns.size()) throw std::runtime_error("Invalid group template origins");
        for(auto& pattern:settings.patterns) {
            t_uint32 builtin; p >> builtin;
            if(builtin>1) throw std::runtime_error("Invalid group template origin");
            pattern.builtin=builtin!=0;
        }
    }
    static void write_v38_settings(ui_element_config_builder& b,const std::vector<column>& columns,const modern_playlist::core_settings& core) {
        b << t_uint32(core.truncated_tooltips)
          << t_uint32(core.show_column_lock_indicator)
          << t_uint32(std::min(core.column_lock_indicator_style,1U))
          << t_uint32(columns.size());
        for(const auto& c:columns)
            b << t_uint32(c.lock_width) << t_uint32(std::clamp(c.fixed_width,0,4000));
    }
    static void read_v38_settings(ui_element_config_parser& p,t_uint32 version,std::vector<column>& columns,modern_playlist::core_settings& core) {
        if(version<38) return;
        t_uint32 truncated=0, show_ind=1, ind_style=0, count=0;
        p >> truncated >> show_ind >> ind_style >> count;
        if(truncated>1 || show_ind>1 || ind_style>1 || count!=columns.size())
            throw std::runtime_error("Invalid column lock or tooltip settings");
        core.truncated_tooltips=truncated!=0;
        if(core.truncated_tooltips) core.tooltips=false;
        core.show_column_lock_indicator=show_ind!=0;
        core.column_lock_indicator_style=ind_style;
        for(size_t i=0;i<count;++i) {
            t_uint32 locked=0, fixed=0; p >> locked >> fixed;
            if(locked>1 || fixed>4000) throw std::runtime_error("Invalid column lock entry");
            columns[i].lock_width=locked!=0;
            columns[i].fixed_width=int(fixed);
        }
    }
    static void write_v39_settings(ui_element_config_builder& b,const modern_playlist::core_settings& core) {
        b << t_uint32(core.thick_icon_strokes);
    }
    static void read_v39_settings(ui_element_config_parser& p,t_uint32 version,modern_playlist::core_settings& core) {
        if(version<39) { core.thick_icon_strokes=false; return; }
        t_uint32 thick=0; p >> thick;
        if(thick>1) throw std::runtime_error("Invalid icon stroke weight");
        core.thick_icon_strokes=thick!=0;
    }
    static void write_v40_settings(ui_element_config_builder& b,const modern_playlist::artwork_settings& artwork) {
        b << t_uint32(artwork.use_stub);
    }
    static void read_v40_settings(ui_element_config_parser& p,t_uint32 version,modern_playlist::artwork_settings& artwork) {
        if(version<40) { artwork.use_stub=false; return; }
        t_uint32 stub=0; p >> stub;
        if(stub>1) throw std::runtime_error("Invalid stub image setting");
        artwork.use_stub=stub!=0;
    }
    static void write_v41_settings(ui_element_config_builder& b,const std::vector<column>& columns,const modern_playlist::grouping_settings& groups) {
        b << t_uint32(columns.size());
        for(const auto& c:columns) b << pfc::string8(c.shared_id.c_str());
        b << t_uint32(groups.patterns.size());
        for(const auto& p:groups.patterns) b << pfc::string8(p.shared_id.c_str());
    }
    static void read_v41_settings(ui_element_config_parser& p,t_uint32 version,std::vector<column>& columns,modern_playlist::grouping_settings& groups) {
        if(version<41) return;
        t_uint32 col_count=0; p >> col_count;
        if(col_count!=columns.size()) throw std::runtime_error("Invalid shared column IDs");
        for(size_t i=0;i<col_count;++i) {
            pfc::string8 id; p >> id;
            if(id.length()>modern_playlist::shared_catalog_id_limit) throw std::runtime_error("Invalid shared column ID");
            columns[i].shared_id=id.c_str();
        }
        t_uint32 grp_count=0; p >> grp_count;
        if(grp_count!=groups.patterns.size()) throw std::runtime_error("Invalid shared group IDs");
        for(size_t i=0;i<grp_count;++i) {
            pfc::string8 id; p >> id;
            if(id.length()>modern_playlist::shared_catalog_id_limit) throw std::runtime_error("Invalid shared group ID");
            groups.patterns[i].shared_id=id.c_str();
        }
    }
    static void write_v42_settings(ui_element_config_builder& b,const modern_playlist::core_settings& core) {
        b << t_uint32(core.rounded_corners);
    }
    static void read_v42_settings(ui_element_config_parser& p,t_uint32 version,modern_playlist::core_settings& core) {
        if(version<42) { core.rounded_corners=false; return; }
        t_uint32 rounded=0; p >> rounded;
        if(rounded>1) throw std::runtime_error("Invalid corner style");
        core.rounded_corners=rounded!=0;
    }
    static void write_v43_settings(ui_element_config_builder& b,const panel_state& s) {
        const auto& core=s.core;
        b << t_uint32(core.center_single_line_extra)
          << t_uint32(core.extra_line_full_font)
          << t_uint32(core.always_show_header_dividers)
          << t_uint32(core.search_mode)
          << t_uint32(core.chinese_tag_convert_menu)
          << pfc::string8(core.chinese_tag_convert_fields.c_str())
          << t_uint32(s.search.compact_search_bar)
          << t_uint32(s.header_bold)
          << t_uint32(s.columns_view_grouped)
          << t_uint32(s.columns.size());
        for(const auto& c:s.columns) {
            b << t_uint32(c.show_in_sort)
              << t_uint32(c.other_visible)
              << t_uint32(c.other_order>=0?c.other_order:0xffffffffU)
              << t_uint32(std::clamp(c.other_width,20,4000))
              << t_uint32(std::clamp(c.other_percent,0,100000));
        }
    }
    static void read_v43_settings(ui_element_config_parser& p,t_uint32 version,std::vector<column>& columns,panel_state& s) {
        if(version<43) {
            s.header_bold=false;
            s.columns_view_grouped=s.groups.active();
            for(size_t i=0;i<columns.size();++i) {
                columns[i].show_in_sort=true;
                columns[i].other_visible=columns[i].visible;
                columns[i].other_order=int(i);
                columns[i].other_width=columns[i].width;
                columns[i].other_percent=columns[i].percent;
            }
            return;
        }
        t_uint32 center_single=0, full_font=0, always_div=0, search_mode=0, cn_menu=0;
        pfc::string8 cn_fields;
        t_uint32 compact_search=0, header_bold=0, cols_grouped=0, count=0;
        p >> center_single >> full_font >> always_div >> search_mode >> cn_menu >> cn_fields
          >> compact_search >> header_bold >> cols_grouped >> count;
        if(center_single>1 || full_font>1 || always_div>1 || search_mode>1 || cn_menu>1 ||
           cn_fields.length()>4096 || compact_search>1 || header_bold>1 || cols_grouped>1 || count!=columns.size())
            throw std::runtime_error("Invalid v43 settings");
        s.core.center_single_line_extra=center_single!=0;
        s.core.extra_line_full_font=full_font!=0;
        s.core.always_show_header_dividers=always_div!=0;
        s.core.search_mode=search_mode!=0;
        s.core.chinese_tag_convert_menu=cn_menu!=0;
        s.core.chinese_tag_convert_fields=cn_fields.c_str();
        s.search.compact_search_bar=compact_search!=0;
        s.header_bold=header_bold!=0;
        s.columns_view_grouped=cols_grouped!=0;
        for(size_t i=0;i<count;++i) {
            t_uint32 show_sort=1, other_vis=0, other_ord=0xffffffffU, other_w=150, other_pct=0;
            p >> show_sort >> other_vis >> other_ord >> other_w >> other_pct;
            if(show_sort>1 || other_vis>1 || (other_ord!=0xffffffffU && other_ord>4096) ||
               other_w<20 || other_w>4000 || other_pct>100000)
                throw std::runtime_error("Invalid v43 column settings");
            columns[i].show_in_sort=show_sort!=0;
            columns[i].other_visible=other_vis!=0;
            columns[i].other_order=other_ord==0xffffffffU?-1:int(other_ord);
            columns[i].other_width=int(other_w);
            columns[i].other_percent=int(other_pct);
        }
        if(!columns.empty() && std::none_of(columns.begin(),columns.end(),[](const auto& c){return c.other_visible;}))
            columns.front().other_visible=true;
    }
    static void write_v44_settings(ui_element_config_builder& b,const modern_playlist::core_settings& core) {
        b << t_uint32(core.thin_scrollbar);
    }
    static void read_v44_settings(ui_element_config_parser& p,t_uint32 version,modern_playlist::core_settings& core) {
        if(version<44) { core.thin_scrollbar=false; return; }
        t_uint32 thin=0; p >> thin;
        if(thin>1) throw std::runtime_error("Invalid scrollbar style");
        core.thin_scrollbar=thin!=0;
    }
    static ui_element_config::ptr write_state(const panel_state& s) {
        ui_element_config_builder b;
        b << t_uint32(44);
        write_columns(b,s.columns);
        b << t_uint32(s.show_tabs) << t_uint32(0) << t_uint32(1);
        b << t_uint32(s.zoom_percent);
        const auto& core=s.core;
        b << t_uint32(core.enqueue_on_double_click) << t_uint32(core.alternating) << t_uint32(core.group_parity)
          << t_uint32(core.extra_line) << t_uint32(core.derived_extra_color) << t_uint32(core.tooltips)
          << t_uint32(core.selection_alpha) << t_uint32(core.focus_alpha) << t_uint32(core.tooltip_delay)
          << pfc::string8(core.tooltip_pattern.c_str()) << t_uint32(s.show_header) << t_uint32(s.headers_follow_alignment);
        write_groups(b,s.groups);
        b << t_uint32(s.manager_bottom);
        write_search(b,s.search);
        write_artwork(b,s.artwork);
        b << t_uint32(s.show_scrollbar) << t_uint32(s.show_status) << t_uint32(core.selected_tooltips);
        b << t_uint32(core.rating_dots);
        b << t_uint32(s.groups.artwork_in_header);
        write_appearance(b,core,s.groups);
        b << t_uint32(core.hide_tab_close) << t_uint32(s.artwork.dimming);
        write_group_origins(b,s.groups);
        write_tab_appearance(b,core);
        write_rating_spacing(b,core);
        write_typing_search(b,s.search);
        b << t_uint32(s.artwork.enabled);
        write_tooltip_opacity(b,core);
        write_view_position(b,s.view);
        write_group_row_height(b,core);
        write_group_third_lines(b,s.groups);
        write_wheel_zoom(b,s.core);
        write_group_third_line_fonts(b,s.groups);
        write_v38_settings(b,s.columns,s.core);
        write_v39_settings(b,s.core);
        write_v40_settings(b,s.artwork);
        write_v41_settings(b,s.columns,s.groups);
        write_v42_settings(b,s.core);
        write_v43_settings(b,s);
        write_v44_settings(b,s.core);
        return b.finish(element_id);
    }
    // Parse a saved panel (or an imported settings file). Throws on invalid data.
    static panel_state read_state(ui_element_config::ptr config) {
        panel_state s;
        ui_element_config_parser p(config); t_uint32 version; p >> version;
        if (version < 1 || version > 44) throw std::runtime_error("Invalid column configuration");
        auto loaded=read_columns(p,version);
        t_uint32 tabs=0, fit=1;
        if (version >= 2) p >> tabs;
        if (version >= 3) { t_uint32 reserved; p >> reserved; }
        if (version >= 4) p >> fit;
        if (version >= 5 && version < 18) {
            auto pm=playlist_manager_v5::get();
            const auto active=pm->get_active_playlist();
            const bool have_active=active<pm->get_playlist_count();
            const GUID active_id=have_active?pm->playlist_get_guid(active):GUID{};
            loaded=read_legacy_playlist_columns(p,version,std::move(loaded),have_active?&active_id:nullptr);
        }
        t_uint32 zoom=100;
        if (version >= 6) { p >> zoom; if (zoom < 50 || zoom > 250) throw std::runtime_error("Invalid zoom"); }
        auto& core=s.core;
        if (version>=7) {
            t_uint32 enqueue, alternating, parity, extra, derived, tips, selection, focus, delay; pfc::string8 pattern;
            p >> enqueue >> alternating >> parity >> extra >> derived >> tips >> selection >> focus >> delay >> pattern;
            if (enqueue>1 || alternating>1 || parity>1 || extra>1 || derived>1 || tips>1 || selection>255 || focus>255 || delay<100 || delay>5000 || pattern.length()>16384)
                throw std::runtime_error("Invalid playlist settings");
            core.enqueue_on_double_click=enqueue!=0; core.alternating=alternating!=0; core.group_parity=parity!=0;
            core.extra_line=extra!=0; core.derived_extra_color=derived!=0; core.tooltips=tips!=0;
            core.selection_alpha=selection; core.focus_alpha=focus; core.tooltip_delay=delay; core.tooltip_pattern=pattern.c_str();
            migrate_tooltip_pattern(core.tooltip_pattern);
            if (version>=8) {
                t_uint32 header, alignment; p >> header >> alignment;
                if (header>1 || alignment>1) throw std::runtime_error("Invalid header settings");
                s.show_header=header!=0; s.headers_follow_alignment=alignment!=0;
            }
        }
        if(version>=9) s.groups=read_groups(p,version);
        s.manager_bottom=read_manager_position(p,version);
        s.search=read_search(p,version);
        s.artwork=read_artwork(p,version);
        s.show_scrollbar=read_scrollbar(p,version);
        s.show_status=read_status(p,version);
        core.selected_tooltips=read_tooltip_target(p,version);
        core.rating_dots=read_rating_dots(p,version);
        s.groups.artwork_in_header=read_group_artwork_in_header(p,version);
        read_appearance(p,version,core,s.groups);
        if(version>=22) {
            t_uint32 hidden; p >> hidden;
            if(hidden>1) throw std::runtime_error("Invalid tab close visibility");
            core.hide_tab_close=hidden!=0;
        }
        if(version>=23) {
            t_uint32 dimming; p >> dimming;
            if(dimming>255) throw std::runtime_error("Invalid image dimming");
            s.artwork.dimming=dimming;
        }
        read_group_origins(p,version,s.groups);
        if(version<28) modern_playlist::migrate_default_group_filter(s.groups);
        read_tab_appearance(p,version,core);
        read_rating_spacing(p,version,core);
        read_typing_search(p,version,s.search);
        read_artwork_enabled(p,version,s.artwork);
        read_tooltip_opacity(p,version,core);
        read_view_position(p,version,s.view);
        read_group_row_height(p,version,core);
        read_group_third_lines(p,version,s.groups);
        read_wheel_zoom(p,version,core);
        read_group_third_line_fonts(p,version,s.groups);
        read_v38_settings(p,version,loaded,core);
        read_v39_settings(p,version,core);
        read_v40_settings(p,version,s.artwork);
        read_v41_settings(p,version,loaded,s.groups);
        read_v42_settings(p,version,core);
        read_v43_settings(p,version,loaded,s);
        read_v44_settings(p,version,core);
        // Version 34 shows the track count and length through format fields.
        if(version>=9 && version<34) modern_playlist::migrate_group_summary(s.groups,version>=33);
        if(version<15) core.tooltips=false;
        core.group_parity=false; core.derived_extra_color=true;
        migrate_columns(loaded,s.artwork.artist,version<8,version<37);
        s.artwork.artist=false;
        s.zoom_percent=static_cast<int>(zoom);
        s.columns=std::move(loaded);
        s.show_tabs=tabs != 0;
        return s;
    }
    panel_state current_state() const {
        panel_state s;
        s.columns=columns_; s.core=core_; s.groups=grouping_; s.search=search_settings_; s.artwork=artwork_;
        if(!s.groups.patterns.empty()) s.groups.pattern=std::min<unsigned>(group_base_pattern_,unsigned(s.groups.patterns.size()-1));
        s.show_tabs=show_tabs_; s.show_header=show_header_;
        s.headers_follow_alignment=headers_follow_alignment_; s.header_bold=header_bold_;
        s.manager_bottom=manager_bottom_;
        s.show_scrollbar=show_scrollbar_; s.show_status=show_status_;
        s.columns_view_grouped=columns_view_grouped_;
        s.zoom_percent=zoom_percent_;
        return s;
    }
    void read_config(ui_element_config::ptr config) {
        artwork_={}; refresh_artwork();
        incremental_.clear(); applied_query_.clear(); highlight_terms_.clear();
        collapsed_.clear(); apply_filter_next_=true;
        sort_column_=-1; sort_direction_=1;
        panel_state state;
        if (config.is_valid() && config->get_data_size()) try {
            state=read_state(config);
        } catch (const std::exception&) {
            console::print("Modern Playlist: invalid saved layout; using default settings.");
            state=panel_state{};
        }
        columns_=std::move(state.columns); core_=state.core; grouping_=std::move(state.groups);
        group_base_pattern_=grouping_.pattern;
        search_settings_=state.search; artwork_=std::move(state.artwork);
        show_tabs_=state.show_tabs; show_header_=state.show_header;
        headers_follow_alignment_=state.headers_follow_alignment; header_bold_=state.header_bold;
        manager_bottom_=state.manager_bottom;
        show_scrollbar_=state.show_scrollbar; show_status_=state.show_status;
        columns_view_grouped_=state.columns_view_grouped;
        zoom_percent_=state.zoom_percent;
        saved_view_=state.view;
        if(state.view.list || state.view.tabs) view_restore_=state.view; else view_restore_.reset();
        assign_legacy_shared_ids(columns_,grouping_.patterns);
        auto col_catalog=load_shared_columns();
        auto grp_catalog=load_shared_groups();
        bool broadcast=false;
        if(modern_playlist::publish_column_catalog(col_catalog,collect_shared_columns(columns_),{},false)) {
            save_shared_columns(col_catalog);
            broadcast=true;
        }
        if(modern_playlist::publish_group_catalog(grp_catalog,collect_shared_groups(grouping_.patterns),{},false)) {
            save_shared_groups(grp_catalog);
            broadcast=true;
        }
        bool dummy=false;
        modern_playlist::apply_column_catalog(col_catalog,columns_,dummy);
        modern_playlist::apply_group_catalog(grp_catalog,grouping_,group_base_pattern_,dummy);
        if(columns_view_grouped_!=grouping_.active()) switch_column_view(grouping_.active());
        compile_columns();
        if(broadcast) broadcast_shared_catalogs(this);
    }
    static void broadcast_shared_catalogs(const playlist_view* origin) {
        auto snapshot=active_panels;
        for(auto* panel:snapshot) {
            if(panel && panel!=origin && std::find(active_panels.begin(),active_panels.end(),panel)!=active_panels.end())
                panel->sync_shared_catalogs();
        }
    }
    void sync_shared_catalogs() {
        if(destroying_ || !hwnd_) return;
        const auto col_catalog=load_shared_columns();
        const auto grp_catalog=load_shared_groups();
        if(list_ && header_) capture_columns();
        bool visible_col_changed=false;
        const bool cols_changed=modern_playlist::apply_column_catalog(col_catalog,columns_,visible_col_changed);
        bool active_grp_changed=false;
        const bool grps_changed=modern_playlist::apply_group_catalog(grp_catalog,grouping_,group_base_pattern_,active_grp_changed);
        if(!cols_changed && !grps_changed) return;
        compile_columns();
        if(visible_col_changed) { sort_column_=-1; make_columns(); }
        if(active_grp_changed) { collapsed_.clear(); apply_filter_next_=true; }
        if(visible_col_changed || active_grp_changed) {
            refresh(false);
            invalidate_all();
        }
    }
    void compile_columns() {
        for (auto& c: columns_) {
            c.primary_fields=modern_playlist::search_format_fields(c.pattern);
            c.secondary_fields=modern_playlist::search_format_fields(c.secondary_pattern);
            c.primary_search_tag=modern_playlist::quick_search_tag_for_column(c.pattern,c.ref,false);
            c.secondary_search_tag=modern_playlist::quick_search_tag_for_column(c.secondary_pattern,c.ref,true);
            c.state=c.ref=="State";
            if(c.ref=="Mood" && c.pattern=="$if(%FEEDBACK%,1,0)") c.pattern="$if(%mood%,1,0)";
            if(c.ref=="Mood" && c.sort_pattern=="%FEEDBACK% | %album artist% | $if(%album%,%date%,'9999') | %album% | %discnumber% | %tracknumber% | %title%") c.sort_pattern.replace(0,10,"%mood%");
            titleformat_compiler::get()->compile_safe(c.script,modern_playlist::column_display_pattern(c.pattern).c_str());
            titleformat_compiler::get()->compile_safe(c.secondary_script,modern_playlist::column_display_pattern(c.secondary_pattern).c_str());
            titleformat_compiler::get()->compile_safe(c.sort_script,c.sort_pattern.empty()?c.pattern.c_str():c.sort_pattern.c_str());
        }
        titleformat_compiler::get()->compile_safe(typing_search_,modern_playlist::search_fields[search_settings_.typing_field<modern_playlist::search_field_count?search_settings_.typing_field:1].pattern);
        titleformat_compiler::get()->compile_safe(wallpaper_script_,artwork_.path.c_str());
        const auto& pattern=grouping_.patterns[grouping_.pattern];
        titleformat_compiler::get()->compile_safe(group_script_,pattern.key.c_str());
        const std::string* labels[]={&pattern.l1,&pattern.r1,&pattern.l2,&pattern.r2,&pattern.l3,&pattern.r3};
        for(int i=0;i<6;++i) titleformat_compiler::get()->compile_safe(group_labels_[i],modern_playlist::column_display_pattern(*labels[i]).c_str());
        titleformat_compiler::get()->compile_safe(group_sort_,pattern.sort_order.c_str());
        titleformat_compiler::get()->compile_safe(tooltip_script_,tooltip_titleformat(core_.tooltip_pattern).c_str());
    }
    void capture_columns() {
        if (!list_ || !header_ || visible_columns_.empty()) return;
        std::vector<int> order(visible_columns_.size());
        if (!ListView_GetColumnOrderArray(list_,static_cast<int>(order.size()),order.data())) return;
        // Reorder only displayed slots. Artwork moved into group headers keeps
        // its enabled state, width and saved position in the shared layout.
        auto slots=visible_columns_;
        std::sort(slots.begin(),slots.end());
        auto result=columns_;
        std::vector<int> column_mapping(columns_.size()), old_mapping(order.size());
        std::iota(column_mapping.begin(),column_mapping.end(),0);
        for(size_t i=0;i<order.size();++i) {
            const int logical=order[i], from=visible_columns_[logical], to=slots[i];
            auto c=columns_[from];
            result[to]=std::move(c);
            column_mapping[from]=to; old_mapping[logical]=to;
        }
        columns_ = std::move(result);
        if (sort_column_>=0 && static_cast<size_t>(sort_column_)<column_mapping.size())
            sort_column_=column_mapping[sort_column_];
        // The old control's logical indices still describe its original insertion order.
        visible_columns_ = std::move(old_mapping);
    }
    void normalize_percents() {
        int total=0; for (const auto& c:columns_) if (c.visible) total+=c.width;
        for (auto& c:columns_) c.percent=c.visible && total ? std::max(1,c.width*10000/total) : 0;
    }
    // Swap active column visibility, display order, widths, and weights with
    // the alternate view's saved layout (grouped <-> ungrouped).
    void switch_column_view(bool next_grouped) {
        if(next_grouped==columns_view_grouped_) return;
        if(list_ && header_) capture_columns();
        const size_t n=columns_.size();
        std::vector<size_t> indices(n);
        std::iota(indices.begin(),indices.end(),size_t(0));
        std::vector<int> target_order(n,-1);
        for(size_t i=0;i<n;++i) {
            target_order[i]=columns_[i].other_order;
            columns_[i].other_order=int(i);
            std::swap(columns_[i].visible,columns_[i].other_visible);
            std::swap(columns_[i].width,columns_[i].other_width);
            std::swap(columns_[i].percent,columns_[i].other_percent);
        }
        std::stable_sort(indices.begin(),indices.end(),[&](size_t a,size_t b) {
            const int oa=target_order[a], ob=target_order[b];
            if(oa>=0 && ob>=0) return oa<ob;
            if(oa>=0) return true;
            if(ob>=0) return false;
            return a<b;
        });
        std::vector<column> reordered;
        reordered.reserve(n);
        int next_sort=-1;
        for(size_t new_pos=0;new_pos<n;++new_pos) {
            const size_t old_pos=indices[new_pos];
            if(sort_column_==int(old_pos)) next_sort=int(new_pos);
            reordered.push_back(std::move(columns_[old_pos]));
        }
        columns_=std::move(reordered);
        sort_column_=next_sort;
        if(!columns_.empty() && std::none_of(columns_.begin(),columns_.end(),[](const auto& c){return c.visible;}))
            columns_.front().visible=true;
        bool has_nonzero_percent=false;
        for(const auto& c:columns_) if(c.visible && c.percent>0) { has_nonzero_percent=true; break; }
        if(!has_nonzero_percent) normalize_percents();
        columns_view_grouped_=next_grouped;
    }
    // Switching between the grouped and ungrouped view switches the track row
    // height when the two views' minimums differ.
    int logical_row_height_for(int physical_px) const {
        return std::max(1,MulDiv(physical_px,9600,std::max(1,int(dpi_)*zoom_percent_)));
    }
    int search_corner_radius() const { return std::max(2,scale(5)); }
    double search_box_corner_radius(int height=0) const {
        const int h=height>0?height:int(search_edit_face_.bottom-search_edit_face_.top);
        return std::max(double(search_corner_radius()),double(std::max(0,h))/2.0);
    }
    int button_corner_radius() const { return std::max(2,scale(4)); }
    COLORREF search_pill_color() const noexcept {
        const auto& pal=current_palette();
        return blend(pal.search_bg,pal.text,is_dark_mode()?7:5);
    }
    COLORREF search_edit_bg_color() const noexcept {
        return core_.rounded_corners?search_pill_color():current_palette().search_bg;
    }
    int search_selector_chrome(bool is_scope=false) const {
        const int pad_l=core_.rounded_corners?scale(8):scale(6);
        const int pad_r=core_.rounded_corners?(is_scope?scale(11):scale(7)):scale(6);
        const int chev_r=std::max(2,scale(4));
        const int chev_gap=scale(4);
        return pad_l+chev_gap+2*chev_r+pad_r;
    }
    void apply_row_height() {
        const int rows=grouping_.active()?grouped_row_pixels_:ungrouped_row_pixels_;
        if(rows==row_pixels_ || !list_) return;
        row_pixels_=rows; viewport_style_.row_height=rows;
        viewport_style_.logical_row_height=logical_row_height_for(rows);
        const auto rating=rating_dimensions();
        viewport_style_.rating_pitch=rating.pitch; viewport_style_.rating_icon_size=rating.icon_size;
        modern_playlist::configure_playlist_viewport(list_,viewport_style_);
    }
    modern_playlist::rating_cell_metrics rating_dimensions() const {
        LOGFONTW font{}; if(font_) GetObjectW(font_,sizeof(font),&font);
        return modern_playlist::rating_cells(scale(14),row_pixels_,
            std::max(int(std::abs(font.lfHeight)),3*scale(6)),scale(6),scale(1),core_.rating_compact);
    }
    int column_minimum_width(const column& c) const {
        if(c.ref=="Rating") return std::max(scale(32),rating_dimensions().minimum_width);
        // With extra lines, a Cover or Artist Art column is at least as wide
        // as a track row is tall, so a row's square image keeps the row's
        // height less the cover margin above and below it, instead of
        // shrinking to a narrow column and floating in the middle of the row.
        if(core_.extra_line && (c.ref=="Cover" || c.ref=="ArtistArt")) return std::max(scale(32),row_pixels_);
        return scale(32);
    }
    int column_minimum_width(int logical) const {
        return logical>=0 && size_t(logical)<visible_columns_.size()
            ?column_minimum_width(columns_[visible_columns_[logical]]):scale(32);
    }
    void make_columns() {
        cancel_header_drag();
        rebuilding_ = true;
        SendMessageW(list_,WM_SETREDRAW,FALSE,0);
        while (ListView_DeleteColumn(list_,0)) {}
        visible_columns_.clear();
        columns_artwork_in_header_=grouping_.active() && grouping_.artwork_in_header;
        for (size_t i=0;i<columns_.size();++i) if (columns_[i].visible) {
            if(columns_artwork_in_header_ && (columns_[i].ref=="Cover" || columns_[i].ref=="ArtistArt")) continue;
            auto& c = columns_[i]; auto title = wide(c.title.c_str());
            LVCOLUMNW col{}; col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
            col.pszText = title.data(); col.cx = std::max(scale(c.width),column_minimum_width(c)); col.fmt = c.align;
            ListView_InsertColumn(list_,static_cast<int>(visible_columns_.size()),&col);
            visible_columns_.push_back(static_cast<int>(i));
        }
        std::vector<int> order(visible_columns_.size()); std::iota(order.begin(),order.end(),0);
        if(!order.empty()) ListView_SetColumnOrderArray(list_,int(order.size()),order.data());
        // DPI/zoom rebuilds can assign new logical indices after a header drag.
        int cover_column=-1, artist_column=-1;
        for(size_t i=0;i<visible_columns_.size();++i) {
            const auto& ref=columns_[visible_columns_[i]].ref;
            if(ref=="Cover") cover_column=int(i);
            else if(ref=="ArtistArt") artist_column=int(i);
        }
        for(auto& group:groups_) {
            group.cover_column=cover_column; group.artist_column=artist_column;
            group.artwork_in_header=grouping_.artwork_in_header;
        }
        modern_playlist::set_playlist_groups(list_,groups_);
        SendMessageW(list_,WM_SETREDRAW,TRUE,0);
        rebuilding_ = false;
    }
    void fit_columns() {
        if (destroying_ || !list_ || !header_ || fitting_columns_ || header_resize_left_>=0 || visible_columns_.empty()) return;
        fitting_columns_ = true;
        const int count=static_cast<int>(visible_columns_.size());
        {
            // Always fit the viewport. If minimum widths cannot fit, clip the
            // excess at the right edge; Rating keeps all five slots.
            std::vector<int> logicals(count), weights(count), widths(count), minimums(count);
            int minimum_total=0;
            for(int i=0;i<count;++i) minimum_total+=column_minimum_width(i);
            for (int pass=0;pass<2;++pass) {
                const int available=std::max(int(SendMessageW(list_,modern_playlist::viewport_content_width,0,0)),minimum_total);
                int remaining=available, remaining_weight=0;
                for (int order=0;order<count;++order) {
                    const int logical=static_cast<int>(SendMessageW(header_,HDM_ORDERTOINDEX,order,0));
                    logicals[order]=logical; minimums[order]=column_minimum_width(logical);
                    const auto& col=columns_[visible_columns_[logical]];
                    if (col.lock_width) {
                        const int fixed_logical=col.fixed_width>0?col.fixed_width:col.width;
                        widths[order]=std::max(scale(fixed_logical),minimums[order]);
                        remaining-=widths[order];
                        weights[order]=0;
                    } else {
                        weights[order]=std::max(1,col.percent>0?col.percent:col.width);
                        remaining_weight+=weights[order];
                        widths[order]=0;
                    }
                }
                remaining=std::max(0,remaining);
                // Reserve minimum widths first for unlocked columns, then proportionally share the rest.
                bool changed;
                do {
                    changed=false;
                    for (int order=0;order<count;++order) if (!widths[order] &&
                        static_cast<long long>(weights[order])*remaining<static_cast<long long>(minimums[order])*remaining_weight) {
                        widths[order]=minimums[order];
                        remaining=std::max(0,remaining-minimums[order]); remaining_weight-=weights[order]; changed=true;
                    }
                } while (changed && remaining_weight>0);
                int assigned=0; long long cumulative=0;
                for (int order=0;order<count;++order) if (!widths[order]) {
                    cumulative+=weights[order];
                    const int edge=remaining_weight>0?static_cast<int>(cumulative*remaining/remaining_weight):assigned;
                    widths[order]=std::max(minimums[order],edge-assigned); assigned=edge;
                }
                for (int order=0;order<count;++order) if (ListView_GetColumnWidth(list_,logicals[order])!=widths[order])
                    ListView_SetColumnWidth(list_,logicals[order],widths[order]);
            }
            const int offset = int(SendMessageW(list_,modern_playlist::viewport_horizontal_offset,0,0));
            if (offset) ListView_Scroll(list_,-offset,0);
            fitting_columns_=false;
            InvalidateRect(list_,nullptr,FALSE);
            InvalidateRect(header_,nullptr,FALSE);
            return;
        }
    }
    void ui_fonts_changed() override { if (hwnd_ && !destroying_) { theme(); layout(); invalidate_all(); } }
    void ui_colors_changed() override {
        if (hwnd_ && !destroying_) {
            theme();
            layout();
            invalidate_all();
        }
    }
    void invalidate_all() {
        if (!hwnd_ || destroying_) return;
        InvalidateRect(hwnd_, nullptr, TRUE);
        if (list_) InvalidateRect(list_, nullptr, TRUE);
        if (header_) InvalidateRect(header_, nullptr, TRUE);
        if (scrollbar_) InvalidateRect(scrollbar_, nullptr, FALSE);
        if (tabs_) InvalidateRect(tabs_, nullptr, TRUE);
        if (search_) InvalidateRect(search_, nullptr, TRUE);
        if (notice_) InvalidateRect(notice_, nullptr, TRUE);
        if (add_) InvalidateRect(add_, nullptr, TRUE);
        if (tab_list_) InvalidateRect(tab_list_, nullptr, TRUE);
        for(auto child:{status_,search_mode_btn_,sort_az_,sort_za_,reveal_active_,search_field_,search_scope_,search_action_,ungrouped_view_,grouped_view_,sort_tracks_}) if(child) InvalidateRect(child,nullptr,FALSE);
    }
    static COLORREF blend(COLORREF a, COLORREF b, int percent) {
        return RGB((GetRValue(a)*(100-percent)+GetRValue(b)*percent)/100,
                   (GetGValue(a)*(100-percent)+GetGValue(b)*percent)/100,
                   (GetBValue(a)*(100-percent)+GetBValue(b)*percent)/100);
    }
    HFONT copy_ui_font(const GUID& role, bool bold = false) {
        LOGFONTW lf{};
        const HFONT host=callback_.is_valid()?callback_->query_font_ex(role):nullptr;
        if (!host || !GetObjectW(host,sizeof(lf),&lf)) {
            lf.lfHeight=-scale(13); lf.lfWeight=FW_NORMAL;
            lf.lfQuality=CLEARTYPE_QUALITY; lstrcpyW(lf.lfFaceName,L"Segoe UI");
        }
        else lf.lfHeight=MulDiv(lf.lfHeight,zoom_percent_,100);
        if (bold) lf.lfWeight=preferred_header_bold_weight(lf);
        // Host fonts are borrowed; create our own copy so replacement/destruction is safe.
        return CreateFontIndirectW(&lf);
    }
    // Keep the current font when the new copy describes the same font.
    static HFONT keep_font(HFONT current, HFONT created) {
        LOGFONTW a{}, b{};
        if (!current || !created || GetObjectW(current,sizeof(a),&a)!=sizeof(a) || GetObjectW(created,sizeof(b),&b)!=sizeof(b) ||
            memcmp(&a,&b,offsetof(LOGFONTW,lfFaceName))!=0 || wcsncmp(a.lfFaceName,b.lfFaceName,LF_FACESIZE)!=0) return created;
        DeleteObject(created); return current;
    }
    int font_height(HFONT font) const {
        HDC dc=GetDC(hwnd_); const auto old=SelectObject(dc,font);
        TEXTMETRICW metrics{}; GetTextMetricsW(dc,&metrics);
        SelectObject(dc,old); ReleaseDC(hwnd_,dc);
        return metrics.tmHeight;
    }
    void theme() {
        cancel_header_drag();
        if(drag_tab_>=0) cancel_tab_drag();
        const bool dark=is_dark_mode();
        colors_=dark?palette::dark:palette::light;
        colors_.highlight=colors_.selection;
        if (callback_.is_valid()) {
            colors_.text=callback_->query_std_color(ui_color_text);
            colors_.row=callback_->query_std_color(ui_color_background);
            colors_.surface=colors_.search_bg=colors_.alternate=colors_.row;
            colors_.selection=callback_->query_std_color(ui_color_selection);
            colors_.highlight=callback_->query_std_color(ui_color_highlight);
            colors_.header=blend(colors_.row,colors_.text,8);
            colors_.border=colors_.divider=blend(colors_.row,colors_.text,25);
            colors_.muted=blend(colors_.row,colors_.text,65);
            // Default UI exposes no selected-text role; choose readable contrast.
            const auto c=colors_.selection;
            colors_.selected_text=(299*GetRValue(c)+587*GetGValue(c)+114*GetBValue(c)>=128000)
                ? RGB(0,0,0) : RGB(255,255,255);
        }
        const auto& pal=current_palette();
        const HFONT old_font=font_, old_header=bold_font_, old_tabs=tabs_font_, old_default=default_font_;
        font_=keep_font(old_font,copy_ui_font(ui_font_playlists));
        bold_font_=keep_font(old_header,copy_ui_font(ui_font_playlists,header_bold_));
        tabs_font_=keep_font(old_tabs,copy_ui_font(ui_font_tabs));
        tab_text_.configure(tabs_font_);
        default_font_=keep_font(old_default,copy_ui_font(ui_font_default));
        // The automatic height is the roomy modern default. Each view's enabled
        // minimum replaces it for track rows, down to compact classic rows that
        // still fit the text. Group header lines always use the automatic height
        // of a one-line row: each holds one line of text, so extra lines in the
        // track rows must not make the header taller.
        const int text_height=font_height(font_);
        const int single_line=std::max(scale(30),text_height+scale(10));
        const int automatic=core_.extra_line?std::max(scale(36),text_height*19/10+scale(4)):single_line;
        const int fitted=core_.extra_line?text_height*19/10+scale(2):text_height+scale(2);
        auto track_rows=[&](bool enabled,unsigned minimum) { return enabled?std::max(scale(int(minimum)),fitted):automatic; };
        ungrouped_row_pixels_=track_rows(core_.minimum_row_height_enabled,core_.minimum_row_height);
        grouped_row_pixels_=track_rows(core_.group_minimum_row_height_enabled,core_.group_minimum_row_height);
        group_line_pixels_=single_line; automatic_row_pixels_=automatic;
        row_pixels_=grouping_.active()?grouped_row_pixels_:ungrouped_row_pixels_;
        header_pixels_=std::max(scale(31),font_height(bold_font_)+scale(10));
        tab_pixels_=std::max(scale(30),font_height(tabs_font_)+scale(10));
        search_line_pixels_=font_height(default_font_);
        text_pixels_=std::max(scale(19),search_line_pixels_);
        // Measure every label, so opening/selecting an item cannot resize its
        // neighbour. Host fonts, panel zoom and DPI all contribute to the width.
        HDC search_dc=GetDC(hwnd_); auto search_font=SelectObject(search_dc,default_font_);
        // Measure each selector label individually so the closed selector face
        // hugs its displayed text tightly while the dropdown list keeps a fixed
        // width matching its longest item (like Windows Explorer).
        int widest=0, widest_field=0, widest_scope=0;
        auto measure=[&](const wchar_t* label) {
            SIZE size{}; GetTextExtentPoint32W(search_dc,label,lstrlenW(label),&size);
            widest=std::max(widest,int(size.cx));
            return int(size.cx);
        };
        for(unsigned i=0;i<modern_playlist::search_field_count;++i) {
            search_field_widths_[i]=measure(modern_playlist::search_fields[i].label);
            widest_field=std::max(widest_field,search_field_widths_[i]);
        }
        for(unsigned i=0;i<2;++i) {
            search_scope_widths_[i]=measure(modern_playlist::search_scopes[i]);
            widest_scope=std::max(widest_scope,search_scope_widths_[i]);
        }
        search_selector_pixels_=widest+search_selector_chrome(true);
        search_field_popup_width_=std::max(scale(96),widest_field+scale(24)+2);
        search_scope_popup_width_=std::max(scale(96),widest_scope+scale(24)+2);
        SelectObject(search_dc,search_font); ReleaseDC(hwnd_,search_dc);
        // A combo box re-measures and repaints itself on WM_SETFONT; only
        // controls whose font actually changed receive it.
        if (default_font_!=old_default)
            for (HWND child : {search_,notice_,search_field_,search_scope_,search_action_,ungrouped_view_,grouped_view_,sort_tracks_})
                if (child) SendMessageW(child,WM_SETFONT,reinterpret_cast<WPARAM>(default_font_),TRUE);
        if (tabs_font_!=old_tabs)
            for (HWND child : {tabs_,add_,tab_list_,status_,search_mode_btn_,sort_az_,sort_za_,reveal_active_,rename_edit_})
                if (child) SendMessageW(child,WM_SETFONT,reinterpret_cast<WPARAM>(tabs_font_),TRUE);
        if (font_!=old_font) SendMessageW(list_,WM_SETFONT,reinterpret_cast<WPARAM>(font_),TRUE);
        if (bold_font_!=old_header) SendMessageW(header_,WM_SETFONT,reinterpret_cast<WPARAM>(bold_font_),TRUE);
        for (auto [old,current] : {std::pair{old_font,font_},std::pair{old_header,bold_font_},std::pair{old_tabs,tabs_font_},std::pair{old_default,default_font_}})
            if (old && old!=current) DeleteObject(old);
        if (background_) DeleteObject(background_);
        if (edit_background_) DeleteObject(edit_background_);
        if (search_pill_brush_) DeleteObject(search_pill_brush_);
        if (popup_background_) DeleteObject(popup_background_);
        background_=CreateSolidBrush(pal.surface);
        edit_background_=CreateSolidBrush(pal.search_bg);
        search_pill_brush_=CreateSolidBrush(search_pill_color());
        popup_background_=CreateSolidBrush(search_popup_color());
        modern_playlist::viewport_style style{row_pixels_,header_pixels_,scale(6),
            pal.row,blend(pal.row,pal.text,4),pal.text,pal.selection,pal.selected_text,pal.highlight};
        style.show_scrollbar=show_scrollbar_; style.thin_scrollbar=core_.thin_scrollbar; style.scrollbar_dpi=scale(96);
        style.thick_icon_strokes=core_.thick_icon_strokes;
        style.rounded_corners=core_.rounded_corners;
        style.logical_row_height=logical_row_height_for(row_pixels_);
        style.header_height=show_header_?header_pixels_:0;
        ShowWindow(header_,show_header_?SW_SHOWNA:SW_HIDE);
        style.alternating=core_.alternating; style.group_parity=core_.group_parity; style.extra_line=core_.extra_line;
        style.center_single_line_extra=core_.center_single_line_extra;
        style.extra_line_full_font=core_.extra_line_full_font;
        style.search_mode=core_.search_mode;
        style.derived_extra_color=core_.derived_extra_color; style.secondary=pal.muted;
        style.selection_alpha=core_.selection_alpha; style.focus_alpha=core_.focus_alpha;
        style.tooltips=core_.tooltips; style.selected_tooltips=core_.selected_tooltips; style.truncated_tooltips=core_.truncated_tooltips; style.tooltip_delay=core_.tooltip_delay;
        style.tooltip_alpha=core_.tooltip_alpha;
        style.enqueue_default=core_.enqueue_on_double_click;
        style.rating_dots=core_.rating_dots;
        const auto rating=rating_dimensions();
        style.rating_pitch=rating.pitch; style.rating_shadow_offset=float(scale(100))/200; // Half a logical pixel.
        style.mood_icon_size=scale(15); style.rating_icon_size=rating.icon_size; style.rating_dot_size=std::max(1,scale(2));
        style.state_check_size=scale(18); style.state_play_size=scale(17);
        style.artwork=artwork_; style.cover_margin=scale(int(artwork_.margin));
        style.group_header_rows=grouping_.header_rows; style.group_fonts=grouping_.fonts;
        style.group_line_height=group_line_pixels_;
        style.extra_line_height=automatic_row_pixels_; // The automatic height, with extra lines when shown.
        forget_parent_capture(); clear_surface(); // Host color changes can repaint the parent too.
        viewport_style_=style;
        modern_playlist::configure_playlist_viewport(list_,style);
        apply_search_edit_colors();
        update_search_controls(); update_search_visuals();
        measure_tabs();
        if(grouping_tooltip_ && IsWindowVisible(grouping_tooltip_)) {
            if(grouping_tooltip_ulw_!=core_.rounded_corners) hide_grouping_tooltip();
            else if(core_.rounded_corners) render_grouping_tooltip_rounded(grouping_tooltip_rect_.left,grouping_tooltip_rect_.top,
                grouping_tooltip_rect_.right-grouping_tooltip_rect_.left,grouping_tooltip_rect_.bottom-grouping_tooltip_rect_.top,grouping_tooltip_alpha_,false);
        }
        if(grouping_tooltip_ && IsWindowVisible(grouping_tooltip_)) InvalidateRect(grouping_tooltip_,nullptr,FALSE);
        if(tab_list_popup_ && IsWindow(tab_list_popup_)) {
            const COLORREF base=search_popup_color();
            tab_list_dwm_rounded_=apply_popup_rounded_corners(tab_list_popup_,core_.rounded_corners,
                blend(base,pal.text,40),search_corner_radius());
            InvalidateRect(tab_list_popup_,nullptr,FALSE);
        }
        if(themed_dark_!=int(dark)) {
            themed_dark_=int(dark);
            SetWindowTheme(list_,dark?L"DarkMode_Explorer":L"Explorer",nullptr);
            SetWindowTheme(search_,dark?L"DarkMode_CFD":nullptr,nullptr);
            if(rename_edit_) SetWindowTheme(rename_edit_,dark?L"DarkMode_CFD":nullptr,nullptr);
            SetWindowTheme(header_,L"",L"");
        }
    }
    bool tab_has_close(int index,t_size playing) const {
        return !core_.hide_tab_close && t_size(index)!=playing && modern_playlist::can_close_playlist(index);
    }
    // Icons sit right to left: the speaker or close button, then the lock next
    // to the name. A locked playlist cannot be closed, so at most two appear.
    int tab_icon_count(int index,t_size playing) const {
        return int(t_size(index)==playing || tab_has_close(index,playing))+int(modern_playlist::user_locked(index));
    }
    // Compact Excel-style geometry. Name-only tabs keep 8px on both sides;
    // icons tighten the padding around the name and keep 2px between them.
    int tab_chrome_width(int index,t_size playing) const {
        const int icons=tab_icon_count(index,playing);
        return icons?scale(6)+icons*(scale(2)+scale(14))+scale(4):2*scale(8);
    }
    RECT tab_icon_rect(const RECT& tab,int slot=0) const {
        RECT icon=tab; icon.right-=scale(4)+slot*(scale(14)+scale(2)); icon.left=icon.right-scale(14); return icon;
    }
    RECT tab_label_rect(const RECT& tab,int icons) const {
        RECT label=tab; label.left+=scale(icons?6:8);
        label.right=icons?tab_icon_rect(tab,icons-1).left-scale(2):tab.right-scale(8);
        return label;
    }
    // The free edge of every tab leaves a strip-colored gap; the active sheet
    // reaches the playlist across the joined edge.
    int tab_gap() const { return scale(3); }
    RECT tab_content_rect(const RECT& tab) const {
        RECT content=tab;
        if(manager_bottom_) content.bottom-=tab_gap(); else content.top+=tab_gap();
        return content;
    }
    // Hit target for the tab close button: square, coaxial with the hover face
    // and vertically bounded to the tab's content box (never into tab_gap()).
    RECT close_hit_rect(const RECT& tab) const {
        const RECT icon=tab_icon_rect(tab_content_rect(tab));
        const int cx=(icon.left+icon.right)/2, cy=(icon.top+icon.bottom)/2;
        const int half=std::min(scale(16),int(icon.bottom-icon.top))/2+scale(2);
        return {cx-half,cy-half,cx+half,cy+half};
    }
    int tab_text_width(HDC dc,const std::wstring& text) {
        const int width=tab_text_.measure(text);
        if(width>=0) return width;
        SIZE size{}; GetTextExtentPoint32W(dc,text.c_str(),int(text.size()),&size);
        return int(size.cx);
    }
    void draw_tab_text(HDC dc,const std::wstring& text,const RECT& rect,COLORREF color,bool center=false) {
        if(tab_text_.draw(dc,text,rect,color,core_.tab_color_emoji,center)) return;
        SetTextColor(dc,color); RECT label=rect;
        DrawTextW(dc,text.c_str(),int(text.size()),&label,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX|(center?DT_CENTER:DT_LEFT));
    }
    void measure_tabs() {
        const auto playing=playing_playlist(); measured_playing_=playing;
        std::vector<int> widths; widths.reserve(tab_names_.size());
        HDC dc=GetDC(hwnd_); auto old=SelectObject(dc,tabs_font_);
        for(size_t i=0;i<tab_names_.size();++i) {
            const auto& name=tab_names_[i];
            const int text_width=tab_text_width(dc,name);
            // No minimum tab width: reserve only text, padding and a visible icon.
            widths.push_back(std::min(text_width+tab_chrome_width(int(i),playing),scale(240)));
        }
        SelectObject(dc,old); ReleaseDC(hwnd_,dc);
        if(widths!=manager_.widths) {
            if(drag_tab_>=0) cancel_tab_drag();
            manager_.widths=std::move(widths);
        }
        manager_.clamp();
    }
    bool tab_rect(int index,RECT* rect) const {
        if(index<0 || size_t(index)>=manager_.widths.size()) return false;
        const int x=manager_.left(index); *rect={x,0,x+manager_.widths[index],tab_pixels_}; return true;
    }
    int tab_hit(POINT pt) const { return pt.y>=0 && pt.y<tab_pixels_?manager_.hit(pt.x):-1; }
    // The overflow list button repaints with the strip (artwork, hover).
    void update_arrows() const { if(tab_list_) InvalidateRect(tab_list_,nullptr,FALSE); }
    // The overflow button's list: a custom themed popup showing every playlist in
    // tab order, with Edge-style centered hover-scroll arrows when taller than the
    // screen, drag-and-drop playlist reordering, active checkmark, Material kind
    // glyph, playing speaker, lock/pin badges, item counts, and filter squares.
    // Choosing a playlist activates it and centers its tab in the tab bar.
    void close_tab_list_popup() {
        const bool was_open=tab_list_popup_!=nullptr || tab_list_open_;
        if(tab_list_popup_ && IsWindow(tab_list_popup_)) {
            KillTimer(tab_list_popup_,tab_list_scroll_timer);
            if(GetCapture()==tab_list_popup_) ReleaseCapture();
        }
        tab_list_open_=false;
        tab_list_dwm_rounded_=false;
        tab_list_tracking_=false;
        tab_list_scroll_dir_=0;
        tab_list_hover_=-1;
        tab_list_hover_zone_=modern_playlist::overflow_popup_zone::none;
        tab_list_drag_from_=-1;
        tab_list_drag_before_=-1;
        tab_list_drag_moved_=false;
        if(was_open) tab_list_closed_tick_=GetTickCount64();
        if(tab_list_popup_) {
            HWND popup=tab_list_popup_;
            tab_list_popup_=nullptr;
            if(IsWindow(popup)) DestroyWindow(popup);
        }
        if(tab_list_ && IsWindow(tab_list_)) InvalidateRect(tab_list_,nullptr,FALSE);
    }
    void set_tab_list_scroll_dir(int dir) {
        if(dir==tab_list_scroll_dir_) return;
        tab_list_scroll_dir_=dir;
        if(!tab_list_popup_ || !IsWindow(tab_list_popup_)) return;
        if(dir!=0) SetTimer(tab_list_popup_,tab_list_scroll_timer,16,nullptr);
        else KillTimer(tab_list_popup_,tab_list_scroll_timer);
    }
    void cancel_tab_list_drag(bool release_capture=true) {
        const bool was_dragging=tab_list_drag_from_>=0 || tab_list_drag_moved_;
        tab_list_drag_from_=-1;
        tab_list_drag_before_=-1;
        tab_list_drag_moved_=false;
        set_tab_list_scroll_dir(0);
        if(release_capture && tab_list_popup_ && GetCapture()==tab_list_popup_) ReleaseCapture();
        if(was_dragging && tab_list_popup_ && IsWindow(tab_list_popup_)) InvalidateRect(tab_list_popup_,nullptr,FALSE);
    }
    RECT tab_list_work_area() const {
        MONITORINFO monitor{sizeof(monitor)};
        RECT work{0,0,GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN)};
        if(GetMonitorInfoW(MonitorFromRect(&tab_list_anchor_,MONITOR_DEFAULTTONEAREST),&monitor)) work=monitor.rcWork;
        return work;
    }
    void load_tab_list_items(bool preserve_scroll) {
        auto pm=playlist_manager_v5::get();
        const t_size count=std::min<t_size>(pm->get_playlist_count(),0x3fff);
        const auto playing=playing_playlist();
        tab_list_active_=pm->get_active_playlist();
        tab_list_ids_.clear(); tab_list_names_.clear();
        tab_list_kinds_.clear(); tab_list_counts_.clear(); tab_list_filters_.clear();
        tab_list_playing_.clear(); tab_list_locked_.clear(); tab_list_pinned_.clear();
        tab_list_ids_.reserve(count); tab_list_names_.reserve(count);
        tab_list_kinds_.reserve(count); tab_list_counts_.reserve(count); tab_list_filters_.reserve(count);
        tab_list_playing_.reserve(count); tab_list_locked_.reserve(count); tab_list_pinned_.reserve(count);
        const auto filter_order=group_list_order(grouping_.patterns);
        for(t_size i=0;i<count;++i) {
            tab_list_ids_.push_back(pm->playlist_get_guid(i));
            pfc::string8 raw_name; pm->playlist_get_name(i,raw_name);
            tab_list_names_.push_back(wide(raw_name.c_str()));
            tab_list_kinds_.push_back(playlist_kind(i));
            tab_list_counts_.push_back(std::to_wstring(pm->playlist_get_item_count(i)));
            tab_list_filters_.push_back(grouping_.playlist_filter
                ? modern_playlist::inspect_playlist_filter(grouping_.patterns,raw_name.c_str(),filter_order).match
                : modern_playlist::playlist_filter_match::none);
            tab_list_playing_.push_back(i==playing);
            tab_list_locked_.push_back(modern_playlist::user_locked(i));
            tab_list_pinned_.push_back(modern_playlist::library_pinned(i));
        }
        // Counts are right-aligned in one column as wide as the widest; cache row
        // measurements once per load so 60fps hover-scrolling stays allocation-free.
        tab_list_count_width_=0;
        tab_list_content_width_=scale(180);
        tab_list_row_height_=std::max(scale(24),font_height(tabs_font_)+scale(8));
        if(HDC dc=GetDC(hwnd_)) {
            const auto old=SelectObject(dc,tabs_font_);
            for(const auto& cnt:tab_list_counts_)
                tab_list_count_width_=std::max(tab_list_count_width_,tab_text_width(dc,cnt));
            const int count_col=tab_list_count_column();
            const int icon=tab_list_icon();
            for(size_t i=0;i<tab_list_names_.size();++i) {
                const int text_w=tab_text_width(dc,tab_list_names_[i]);
                const int icons=int(tab_list_playing_[i])+int(tab_list_locked_[i])+int(tab_list_pinned_[i]);
                const int item_w=scale(28)+tab_list_kind_icon()+scale(8)+text_w+scale(4)+icons*(icon+scale(4))+count_col;
                tab_list_content_width_=std::max(tab_list_content_width_,item_w);
            }
            SelectObject(dc,old);
            ReleaseDC(hwnd_,dc);
        }
        if(!preserve_scroll) tab_list_scroll_y_=0;
    }
    modern_playlist::overflow_popup_metrics measure_tab_list_popup(const RECT& work) const {
        const int pad_y=scale(4);
        const int row_h=tab_list_row_height_>0?tab_list_row_height_:std::max(scale(24),tab_pixels_);
        const int arrow_h=std::max(scale(22),row_h-scale(2));
        const int work_w=std::max(scale(180),int(work.right-work.left)-scale(16));
        const int width=std::clamp(tab_list_content_width_+2,scale(180),std::min(scale(480)+2,work_w));
        const int max_h=std::max(1,int(work.bottom-work.top));
        return modern_playlist::compute_overflow_popup_metrics(
            int(tab_list_ids_.size()),width,row_h,pad_y,arrow_h,max_h,1);
    }
    void layout_tab_list_popup(bool show) {
        if(!tab_list_popup_ || !IsWindow(tab_list_popup_)) return;
        const RECT work=tab_list_work_area();
        const auto m=measure_tab_list_popup(work);
        const int desired_h=2*m.border+2*m.pad_y+m.content_height;
        const auto pos=modern_playlist::overflow_popup_placement(
            tab_list_anchor_.left,tab_list_anchor_.top,tab_list_anchor_.right,tab_list_anchor_.bottom,
            work.left,work.top,work.right,work.bottom,m.width,desired_h,manager_bottom_);
        tab_list_scroll_y_=modern_playlist::overflow_popup_clamp_scroll(m,tab_list_scroll_y_);
        SetWindowPos(tab_list_popup_,HWND_TOPMOST,pos.x,pos.y,pos.width,pos.height,SWP_NOACTIVATE);
        const auto& pal=current_palette();
        const COLORREF base=search_popup_color();
        tab_list_dwm_rounded_=apply_popup_rounded_corners(tab_list_popup_,core_.rounded_corners,
            blend(base,pal.text,40),search_corner_radius());
        if(show) SetWindowPos(tab_list_popup_,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_SHOWWINDOW);
        InvalidateRect(tab_list_popup_,nullptr,FALSE);
    }
    void activate_tab_list_item(size_t item_index) {
        if(destroying_ || item_index>=tab_list_ids_.size()) return;
        ui_element_instance::ptr keep_alive=this;
        const GUID id=tab_list_ids_[item_index];
        close_tab_list_popup();
        auto pm=playlist_manager_v5::get();
        const auto index=pm->find_playlist_by_guid(id);
        if(index==pfc::infinite_size) return;
        end_rename(true);
        center_active_tab_=true;
        center_active_tab_guid_=id;
        if(pm->get_active_playlist()==index) {
            if(pending_) {
                refresh();
            } else {
                measure_tabs();
                layout();
                manager_.reveal(int(index),true);
                center_active_tab_=false;
                center_active_tab_guid_.reset();
                InvalidateRect(tabs_,nullptr,FALSE);
                update_arrows();
            }
        } else {
            pm->set_active_playlist(index);
            if(!pending_ && active_==index) {
                measure_tabs();
                layout();
                manager_.reveal(int(index),true);
                center_active_tab_=false;
                center_active_tab_guid_.reset();
                InvalidateRect(tabs_,nullptr,FALSE);
                update_arrows();
            }
        }
    }
    void update_tab_list_pointer(POINT pt,bool dragging) {
        if(!tab_list_popup_ || !IsWindow(tab_list_popup_)) return;
        const auto m=measure_tab_list_popup(tab_list_work_area());
        if(dragging) {
            const int pinned=(!tab_list_pinned_.empty() && tab_list_pinned_[0])?0:-1;
            const int list_top=modern_playlist::overflow_popup_list_top(m,tab_list_scroll_y_);
            const int list_bottom=modern_playlist::overflow_popup_list_bottom(m,tab_list_scroll_y_);
            const int drag_y=std::clamp(int(pt.y),list_top,std::max(list_top,list_bottom));
            const int next_before=modern_playlist::overflow_popup_insertion(m,tab_list_scroll_y_,drag_y,pinned);
            auto next_zone=modern_playlist::overflow_popup_zone::none;
            int next_dir=0;
            if(modern_playlist::overflow_popup_has_top_arrow(m,tab_list_scroll_y_) && pt.y<m.border+m.arrow_h) {
                next_zone=modern_playlist::overflow_popup_zone::top_arrow; next_dir=-1;
            } else if(modern_playlist::overflow_popup_has_bottom_arrow(m,tab_list_scroll_y_) && pt.y>=m.height-m.border-m.arrow_h) {
                next_zone=modern_playlist::overflow_popup_zone::bottom_arrow; next_dir=1;
            }
            set_tab_list_scroll_dir(next_dir);
            if(next_before!=tab_list_drag_before_ || next_zone!=tab_list_hover_zone_) {
                tab_list_drag_before_=next_before;
                tab_list_hover_zone_=next_zone;
                InvalidateRect(tab_list_popup_,nullptr,FALSE);
            }
            return;
        }
        const auto hit=modern_playlist::overflow_popup_hit_test(m,tab_list_scroll_y_,pt.x,pt.y);
        int next_dir=0;
        if(hit.zone==modern_playlist::overflow_popup_zone::top_arrow) next_dir=-1;
        else if(hit.zone==modern_playlist::overflow_popup_zone::bottom_arrow) next_dir=1;
        set_tab_list_scroll_dir(next_dir);
        if(hit.zone!=tab_list_hover_zone_ || hit.item!=tab_list_hover_) {
            tab_list_hover_zone_=hit.zone;
            tab_list_hover_=hit.item;
            InvalidateRect(tab_list_popup_,nullptr,FALSE);
        }
    }
    void tick_tab_list_scroll() {
        if(!tab_list_popup_ || !IsWindow(tab_list_popup_) || tab_list_scroll_dir_==0) {
            set_tab_list_scroll_dir(0);
            return;
        }
        const auto m=measure_tab_list_popup(tab_list_work_area());
        const int step=std::max(2,scale(4));
        const int next=modern_playlist::overflow_popup_scroll_step(m,tab_list_scroll_y_,tab_list_scroll_dir_,step);
        if(next==tab_list_scroll_y_) {
            set_tab_list_scroll_dir(0);
            POINT pt{};
            if(GetCursorPos(&pt)) { ScreenToClient(tab_list_popup_,&pt); update_tab_list_pointer(pt,tab_list_drag_moved_); }
            InvalidateRect(tab_list_popup_,nullptr,FALSE);
            return;
        }
        tab_list_scroll_y_=next;
        if((tab_list_scroll_dir_<0 && tab_list_scroll_y_<=0) ||
           (tab_list_scroll_dir_>0 && tab_list_scroll_y_>=m.max_scroll)) {
            set_tab_list_scroll_dir(0);
        }
        POINT pt{};
        if(GetCursorPos(&pt)) {
            ScreenToClient(tab_list_popup_,&pt);
            if(tab_list_drag_moved_) {
                const int pinned=(!tab_list_pinned_.empty() && tab_list_pinned_[0])?0:-1;
                const int list_top=modern_playlist::overflow_popup_list_top(m,tab_list_scroll_y_);
                const int list_bottom=modern_playlist::overflow_popup_list_bottom(m,tab_list_scroll_y_);
                const int drag_y=std::clamp(int(pt.y),list_top,std::max(list_top,list_bottom));
                tab_list_drag_before_=modern_playlist::overflow_popup_insertion(m,tab_list_scroll_y_,drag_y,pinned);
            } else if(tab_list_scroll_dir_==0) {
                const auto hit=modern_playlist::overflow_popup_hit_test(m,tab_list_scroll_y_,pt.x,pt.y);
                tab_list_hover_zone_=hit.zone;
                tab_list_hover_=hit.item;
            }
        }
        InvalidateRect(tab_list_popup_,nullptr,FALSE);
    }
    void finish_tab_list_drag(POINT pt) {
        ui_element_instance::ptr keep_alive=this;
        const int from=tab_list_drag_from_;
        const bool moved=tab_list_drag_moved_;
        const bool valid=tab_list_drag_epoch_==playlist_epoch_;
        const auto m=measure_tab_list_popup(tab_list_work_area());
        const int pinned=(!tab_list_pinned_.empty() && tab_list_pinned_[0])?0:-1;
        const int list_top=modern_playlist::overflow_popup_list_top(m,tab_list_scroll_y_);
        const int list_bottom=modern_playlist::overflow_popup_list_bottom(m,tab_list_scroll_y_);
        const int drag_y=std::clamp(int(pt.y),list_top,std::max(list_top,list_bottom));
        const int before=modern_playlist::overflow_popup_insertion(m,tab_list_scroll_y_,drag_y,pinned);
        const auto hit=modern_playlist::overflow_popup_hit_test(m,tab_list_scroll_y_,pt.x,pt.y);
        cancel_tab_list_drag();
        if(!valid || destroying_ || from<0 || size_t(from)>=tab_list_ids_.size()) return;
        if(moved) {
            const int margin=scale(24);
            const bool in_drop_zone=pt.x>=-margin && pt.x<=m.width+margin && pt.y>=-margin && pt.y<=m.height+margin;
            if(in_drop_zone) {
                auto pm=playlist_manager::get();
                const int count=int(pm->get_playlist_count());
                const int to=modern_playlist::manager_drop_destination(from,before,count,pinned);
                if(to>=0 && to!=from) {
                    auto order=modern_playlist::move_order(pm->get_playlist_count(),size_t(from),size_t(to));
                    tab_list_reordering_=true;
                    pm->reorder(order.data(),order.size());
                    tab_list_reordering_=false;
                    load_tab_list_items(true);
                    layout_tab_list_popup(false);
                }
            }
            if(tab_list_popup_ && IsWindow(tab_list_popup_)) {
                POINT cur{};
                if(GetCursorPos(&cur)) { ScreenToClient(tab_list_popup_,&cur); update_tab_list_pointer(cur,false); }
                InvalidateRect(tab_list_popup_,nullptr,FALSE);
            }
            return;
        }
        if(hit.zone==modern_playlist::overflow_popup_zone::item && hit.item==from) {
            activate_tab_list_item(size_t(from));
        }
    }
    void draw_tab_list_scroll_arrow(HDC dc,const RECT& arrow_rc,bool down,bool hovered) {
        const auto& pal=current_palette();
        const COLORREF base=search_popup_color();
        fill(dc,arrow_rc,base);
        if(hovered) {
            if(core_.rounded_corners) draw_popup_row_hover(dc,arrow_rc,pal.text,16);
            else fill(dc,arrow_rc,blend(base,pal.text,10));
        }
        const int div_y=down?arrow_rc.top:arrow_rc.bottom-1;
        const RECT div{arrow_rc.left+scale(6),div_y,std::max(arrow_rc.left+scale(6),arrow_rc.right-scale(6)),div_y+1};
        fill(dc,div,blend(base,pal.text,16));
        const int half_w=std::max(4,scale(5));
        const int tri_h=std::max(3,scale(5));
        const COLORREF normal_ink=icon_color(base);
        const COLORREF hover_ink=pal.text;
        if(tab_list_arrow_hw_!=half_w || tab_list_arrow_h_!=tri_h ||
           tab_list_arrow_color_!=normal_ink || tab_list_arrow_hover_color_!=hover_ink) {
            tab_list_arrow_pixels_={};
            tab_list_arrow_hw_=half_w;
            tab_list_arrow_h_=tri_h;
            tab_list_arrow_color_=normal_ink;
            tab_list_arrow_hover_color_=hover_ink;
        }
        const size_t slot=(down?1U:0U)+(hovered?2U:0U);
        auto& arrow=tab_list_arrow_pixels_[slot];
        if(!arrow) arrow=modern_playlist::triangle_arrow_icon(half_w,tri_h,down,hovered?hover_ink:normal_ink);
        if(arrow) {
            const int ax=(arrow_rc.left+arrow_rc.right-int(arrow->width))/2;
            const int ay=(arrow_rc.top+arrow_rc.bottom-int(arrow->height))/2;
            modern_playlist::draw_artwork_gdi(dc,*arrow,ax,ay,int(arrow->width),int(arrow->height));
        }
    }
    void paint_tab_list_popup() {
        if(!tab_list_popup_) return;
        PAINTSTRUCT ps{}; HDC paint=BeginPaint(tab_list_popup_,&ps);
        RECT bounds{}; GetClientRect(tab_list_popup_,&bounds);
        HDC memory=CreateCompatibleDC(paint);
        HBITMAP bitmap=CreateCompatibleBitmap(paint,std::max(1L,bounds.right),std::max(1L,bounds.bottom));
        HGDIOBJ old_bitmap=nullptr; HDC dc=paint;
        if(memory && bitmap) { old_bitmap=SelectObject(memory,bitmap); dc=memory; }
        const int saved=SaveDC(dc);
        const auto& pal=current_palette();
        const COLORREF base=search_popup_color();
        fill(dc,bounds,base);
        const auto m=measure_tab_list_popup(tab_list_work_area());
        tab_list_scroll_y_=modern_playlist::overflow_popup_clamp_scroll(m,tab_list_scroll_y_);
        const int list_top=modern_playlist::overflow_popup_list_top(m,tab_list_scroll_y_);
        const int list_bottom=modern_playlist::overflow_popup_list_bottom(m,tab_list_scroll_y_);
        {
            const int clip_saved=SaveDC(dc);
            IntersectClipRect(dc,m.border,list_top,std::max(m.border,m.width-m.border),std::max(list_top,list_bottom));
            if(m.item_count>0 && m.row_h>0 && list_bottom>list_top) {
                const int first=std::max(0,(list_top-m.inner_top+tab_list_scroll_y_)/m.row_h);
                const int last=std::min(m.item_count-1,(list_bottom-1-m.inner_top+tab_list_scroll_y_)/m.row_h);
                for(int i=first;i<=last;++i) {
                    const int row_y=m.inner_top+i*m.row_h-tab_list_scroll_y_;
                    const RECT row_rc{m.border,row_y,m.width-m.border,row_y+m.row_h};
                    const bool dragged=tab_list_drag_moved_ && i==tab_list_drag_from_;
                    const bool selected=!tab_list_drag_moved_ &&
                        tab_list_hover_zone_==modern_playlist::overflow_popup_zone::item && i==tab_list_hover_;
                    draw_tab_list_item(dc,size_t(i),row_rc,selected,dragged);
                }
            }
            RestoreDC(dc,clip_saved);
        }
        if(tab_list_drag_moved_ && tab_list_drag_before_>=0 && list_bottom>list_top) {
            const COLORREF accent=core_.tab_custom_highlight?COLORREF(core_.tab_highlight_color):pal.highlight;
            const int marker_h=std::max(2,scale(2));
            const int raw_y=m.inner_top+tab_list_drag_before_*m.row_h-tab_list_scroll_y_;
            const int cy=std::clamp(raw_y,list_top+marker_h/2,std::max(list_top+marker_h/2,list_bottom-(marker_h-marker_h/2)));
            const int left_x=m.border+scale(8), right_x=std::max(left_x+2,m.width-m.border-scale(8));
            const RECT bar{left_x,cy-marker_h/2,right_x,cy-marker_h/2+marker_h};
            fill(dc,bar,accent);
            const int cap=std::max(4,scale(4));
            const RECT cap_l{left_x,cy-cap/2,left_x+marker_h,cy-cap/2+cap};
            const RECT cap_r{right_x-marker_h,cy-cap/2,right_x,cy-cap/2+cap};
            fill(dc,cap_l,accent);
            fill(dc,cap_r,accent);
        }
        if(modern_playlist::overflow_popup_has_top_arrow(m,tab_list_scroll_y_)) {
            const RECT top_rc{m.border,m.border,m.width-m.border,m.border+m.arrow_h};
            draw_tab_list_scroll_arrow(dc,top_rc,false,
                tab_list_hover_zone_==modern_playlist::overflow_popup_zone::top_arrow);
        }
        if(modern_playlist::overflow_popup_has_bottom_arrow(m,tab_list_scroll_y_)) {
            const RECT bot_rc{m.border,m.height-m.border-m.arrow_h,m.width-m.border,m.height-m.border};
            draw_tab_list_scroll_arrow(dc,bot_rc,true,
                tab_list_hover_zone_==modern_playlist::overflow_popup_zone::bottom_arrow);
        }
        draw_popup_rounded_border_if_needed(dc,bounds,tab_list_dwm_rounded_,blend(base,pal.text,40));
        RestoreDC(dc,saved);
        if(dc==memory) { BitBlt(paint,0,0,bounds.right,bounds.bottom,memory,0,0,SRCCOPY); SelectObject(memory,old_bitmap); }
        if(bitmap) DeleteObject(bitmap);
        if(memory) DeleteDC(memory);
        EndPaint(tab_list_popup_,&ps);
    }
    static LRESULT CALLBACK tab_list_popup_proc(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
        if(msg==WM_NCCREATE)
            SetWindowLongPtrW(wnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto* self=reinterpret_cast<playlist_view*>(GetWindowLongPtrW(wnd,GWLP_USERDATA));
        if(self) {
            if(msg==WM_PAINT) { self->paint_tab_list_popup(); return 0; }
            if(msg==WM_ERASEBKGND) return 1;
            if(msg==WM_TIMER && wp==tab_list_scroll_timer) { self->tick_tab_list_scroll(); return 0; }
            if(msg==WM_ACTIVATE && LOWORD(wp)==WA_INACTIVE) { self->close_tab_list_popup(); return 0; }
            if(msg==WM_ACTIVATEAPP && !wp) { self->close_tab_list_popup(); return 0; }
            if(msg==WM_KILLFOCUS) { self->close_tab_list_popup(); return 0; }
            if(msg==WM_CANCELMODE) {
                if(self->tab_list_drag_from_>=0) self->cancel_tab_list_drag();
                else self->close_tab_list_popup();
                return 0;
            }
            if(msg==WM_CAPTURECHANGED) {
                if(self->tab_list_drag_from_>=0) self->cancel_tab_list_drag(false);
                return 0;
            }
            if(msg==WM_MOUSEMOVE) {
                if(!self->tab_list_tracking_) {
                    TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,wnd,0};
                    TrackMouseEvent(&track);
                    self->tab_list_tracking_=true;
                }
                POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                if(self->tab_list_drag_from_>=0 && (wp&MK_LBUTTON)) {
                    if(self->tab_list_drag_epoch_!=self->playlist_epoch_) { self->cancel_tab_list_drag(); return 0; }
                    const bool source_pinned=size_t(self->tab_list_drag_from_)<self->tab_list_pinned_.size() &&
                        self->tab_list_pinned_[size_t(self->tab_list_drag_from_)];
                    if(!self->tab_list_drag_moved_ && !source_pinned &&
                       (std::abs(pt.x-self->tab_list_drag_start_.x)>=self->scale(4) ||
                        std::abs(pt.y-self->tab_list_drag_start_.y)>=self->scale(4))) {
                        self->tab_list_drag_moved_=true;
                        self->tab_list_hover_=-1;
                    }
                    if(self->tab_list_drag_moved_) {
                        self->update_tab_list_pointer(pt,true);
                        return 0;
                    }
                }
                self->update_tab_list_pointer(pt,false);
                return 0;
            }
            if(msg==WM_MOUSELEAVE) {
                self->tab_list_tracking_=false;
                if(self->tab_list_drag_from_<0) {
                    self->set_tab_list_scroll_dir(0);
                    if(self->tab_list_hover_>=0 || self->tab_list_hover_zone_!=modern_playlist::overflow_popup_zone::none) {
                        self->tab_list_hover_=-1;
                        self->tab_list_hover_zone_=modern_playlist::overflow_popup_zone::none;
                        InvalidateRect(wnd,nullptr,FALSE);
                    }
                }
                return 0;
            }
            if(msg==WM_LBUTTONDOWN) {
                POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                const auto m=self->measure_tab_list_popup(self->tab_list_work_area());
                const auto hit=modern_playlist::overflow_popup_hit_test(m,self->tab_list_scroll_y_,pt.x,pt.y);
                if(hit.zone==modern_playlist::overflow_popup_zone::item && hit.item>=0 && size_t(hit.item)<self->tab_list_ids_.size()) {
                    self->tab_list_drag_from_=hit.item;
                    self->tab_list_drag_before_=-1;
                    self->tab_list_drag_moved_=false;
                    self->tab_list_drag_start_=pt;
                    self->tab_list_drag_epoch_=self->playlist_epoch_;
                    SetCapture(wnd);
                } else if(hit.zone==modern_playlist::overflow_popup_zone::top_arrow ||
                          hit.zone==modern_playlist::overflow_popup_zone::bottom_arrow) {
                    const int dir=hit.zone==modern_playlist::overflow_popup_zone::bottom_arrow?1:-1;
                    self->tab_list_scroll_y_=modern_playlist::overflow_popup_scroll_step(m,self->tab_list_scroll_y_,dir,m.row_h);
                    self->update_tab_list_pointer(pt,false);
                    InvalidateRect(wnd,nullptr,FALSE);
                }
                return 0;
            }
            if(msg==WM_LBUTTONUP) {
                POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                if(self->tab_list_drag_from_>=0) self->finish_tab_list_drag(pt);
                return 0;
            }
            if(msg==WM_RBUTTONDOWN) {
                if(self->tab_list_drag_from_>=0) { self->cancel_tab_list_drag(); return 0; }
                return 0;
            }
            if(msg==WM_MOUSEWHEEL) {
                const auto m=self->measure_tab_list_popup(self->tab_list_work_area());
                if(m.overflowing) {
                    const int delta=GET_WHEEL_DELTA_WPARAM(wp);
                    const int shift=MulDiv(-delta,3*m.row_h,WHEEL_DELTA);
                    const int next=modern_playlist::overflow_popup_clamp_scroll(m,self->tab_list_scroll_y_+shift);
                    if(next!=self->tab_list_scroll_y_) {
                        self->tab_list_scroll_y_=next;
                        POINT pt{};
                        if(GetCursorPos(&pt)) { ScreenToClient(wnd,&pt); self->update_tab_list_pointer(pt,self->tab_list_drag_moved_); }
                        InvalidateRect(wnd,nullptr,FALSE);
                    }
                }
                return 0;
            }
            if(msg==WM_KEYDOWN) {
                if(wp==VK_ESCAPE) {
                    if(self->tab_list_drag_from_>=0) self->cancel_tab_list_drag();
                    else self->close_tab_list_popup();
                    return 0;
                }
                const int count=int(self->tab_list_ids_.size());
                if(count<=0 || self->tab_list_drag_moved_) return 0;
                const auto m=self->measure_tab_list_popup(self->tab_list_work_area());
                if(wp==VK_UP || wp==VK_DOWN || wp==VK_HOME || wp==VK_END || wp==VK_PRIOR || wp==VK_NEXT) {
                    self->set_tab_list_scroll_dir(0);
                    const int page=std::max(1,(m.inner_bottom-m.inner_top)/std::max(1,m.row_h)-2);
                    int cur=self->tab_list_hover_;
                    if(cur<0) cur=self->tab_list_active_<t_size(count)?int(self->tab_list_active_):0;
                    int next=cur;
                    if(wp==VK_HOME) next=0;
                    else if(wp==VK_END) next=count-1;
                    else if(wp==VK_UP) next=std::max(0,self->tab_list_hover_<0?cur:cur-1);
                    else if(wp==VK_DOWN) next=std::min(count-1,self->tab_list_hover_<0?cur:cur+1);
                    else if(wp==VK_PRIOR) next=std::max(0,cur-page);
                    else if(wp==VK_NEXT) next=std::min(count-1,cur+page);
                    self->tab_list_hover_=next;
                    self->tab_list_hover_zone_=modern_playlist::overflow_popup_zone::item;
                    self->tab_list_scroll_y_=modern_playlist::overflow_popup_ensure_visible(m,self->tab_list_scroll_y_,next);
                    InvalidateRect(wnd,nullptr,FALSE);
                    return 0;
                }
                if((wp==VK_RETURN || wp==VK_SPACE) && self->tab_list_hover_>=0 && size_t(self->tab_list_hover_)<self->tab_list_ids_.size()) {
                    self->activate_tab_list_item(size_t(self->tab_list_hover_));
                    return 0;
                }
            }
            if(msg==WM_NCDESTROY) {
                KillTimer(wnd,tab_list_scroll_timer);
                if(self->tab_list_popup_==wnd) { self->tab_list_popup_=nullptr; self->tab_list_open_=false; }
                SetWindowLongPtrW(wnd,GWLP_USERDATA,0);
            }
        }
        return DefWindowProcW(wnd,msg,wp,lp);
    }
    void show_tab_list() {
        if(destroying_ || !hwnd_) return;
        if(tab_list_popup_ && IsWindow(tab_list_popup_)) { close_tab_list_popup(); return; }
        if(GetTickCount64()-tab_list_closed_tick_<200) return;
        close_open_search_popups();
        if(pending_) refresh();
        if(destroying_ || tab_names_.empty()) return;
        RECT button{};
        const bool button_visible=show_tabs_ && tab_list_ && IsWindowVisible(tab_list_)!=FALSE;
        if(button_visible) GetWindowRect(tab_list_,&button);
        else {
            // With few tabs (or hidden tabs), anchor at the right-hand overflow slot.
            RECT client{}; GetClientRect(hwnd_,&client);
            COMBOBOXINFO selector{sizeof(selector)};
            const int control_height=GetComboBoxInfo(search_field_,&selector)
                ? std::max(text_pixels_,int(selector.rcItem.top+selector.rcItem.bottom))
                : text_pixels_+scale(6);
            const int spacing=std::min(scale(6),int(client.right)/14);
            const int usable=std::max(0,int(client.right)-7*spacing);
            const int button_width=std::min(control_height,usable/9);
            const auto slot=modern_playlist::manager_list_slot(client.right,button_width,spacing);
            RECT strip{};
            const bool have_strip=show_tabs_ && ((reveal_active_ && IsWindowVisible(reveal_active_) && GetWindowRect(reveal_active_,&strip)) ||
                (tabs_ && GetWindowRect(tabs_,&strip)));
            button={slot.left,0,slot.right,0};
            MapWindowPoints(hwnd_,nullptr,reinterpret_cast<POINT*>(&button),2);
            if(have_strip) { button.top=strip.top; button.bottom=strip.bottom; }
        }
        tab_list_anchor_=button;
        load_tab_list_items(false);
        if(tab_list_ids_.empty()) return;
        tab_list_hover_=-1;
        tab_list_hover_zone_=modern_playlist::overflow_popup_zone::none;
        tab_list_tracking_=false;
        tab_list_scroll_dir_=0;
        tab_list_drag_from_=-1;
        tab_list_drag_before_=-1;
        tab_list_drag_moved_=false;
        WNDCLASSW wc{}; wc.hInstance=core_api::get_my_instance(); wc.lpfnWndProc=tab_list_popup_proc;
        wc.lpszClassName=L"foo_modernplaylist.tab_list_popup"; wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
        RegisterClassW(&wc);
        HWND owner=GetAncestor(hwnd_,GA_ROOT);
        if(!owner) owner=hwnd_;
        tab_list_popup_=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,wc.lpszClassName,L"Playlists",
            WS_POPUP,0,0,0,0,owner,nullptr,wc.hInstance,this);
        if(!tab_list_popup_) return;
        tab_list_open_=true; if(button_visible) InvalidateRect(tab_list_,nullptr,FALSE);
        layout_tab_list_popup(true);
        SetActiveWindow(tab_list_popup_);
        SetFocus(tab_list_popup_);
    }
    int tab_list_icon() { return scale(14); }
    // The icon before each name in the playlist list (see playlist_icon).
    std::vector<modern_playlist::playlist_icon> tab_list_kinds_;
    std::array<std::shared_ptr<modern_playlist::cover_pixels>,8> tab_list_kind_pixels_;
    int tab_list_kind_size_=0; COLORREF tab_list_kind_color_=0;
    int tab_list_kind_icon() { return scale(16); }
    // Each playlist's item count, and the width of the column they share.
    std::vector<std::wstring> tab_list_counts_; int tab_list_count_width_=0;
    std::vector<modern_playlist::playlist_filter_match> tab_list_filters_;
    std::shared_ptr<modern_playlist::cover_pixels> filter_solid_pixels_, filter_hollow_pixels_;
    int filter_square_size_=0; double filter_square_border_=0; COLORREF filter_square_color_=0;
    int tab_list_filter_square() const { return std::max(4,scale(4)); }
    double tab_list_filter_border() const { return std::max(1.0,dpi_*zoom_percent_/9600.0); }
    int tab_list_filter_column() const { return grouping_.playlist_filter?tab_list_filter_square():0; }
    // The count column's right edge is 12px from the item's, 16px after the
    // name and icons (plus filter indicator space when Playlist Filter is on).
    int tab_list_count_column() {
        const int filter_col=tab_list_filter_column();
        return (tab_list_count_width_>0?scale(16)+tab_list_count_width_+scale(12):scale(8))+filter_col;
    }
    modern_playlist::playlist_icon playlist_kind(t_size playlist) const {
        using modern_playlist::playlist_icon;
        modern_playlist::special_playlist special;
        if(modern_playlist::special_playlist_at(playlist,special))
            return special==modern_playlist::special_playlist::library?playlist_icon::library:
                special==modern_playlist::special_playlist::history?playlist_icon::history:playlist_icon::queue;
        try {
            auto manager=autoplaylist_manager::get();
            if(!manager->is_client_present(playlist)) return playlist_icon::playlist;
            pfc::array_t<t_uint8> configuration; manager->query_client(playlist)->get_configuration(configuration);
            return modern_playlist::autoplaylist_icon(std::string(reinterpret_cast<const char*>(configuration.get_ptr()),configuration.get_size()));
        } catch(const std::exception&) { return playlist_icon::autoplaylist; }
    }
    void draw_tab_list_item(HDC dc,size_t index,const RECT& rect,bool selected,bool dragged) {
        const auto& pal=current_palette();
        const auto base=search_popup_color();
        if(dragged) {
            if(core_.rounded_corners) draw_popup_row_hover(dc,rect,pal.text,12);
            else fill(dc,rect,blend(base,pal.text,7));
        } else if(selected) {
            if(core_.rounded_corners) draw_popup_row_hover(dc,rect,pal.text,18);
            else fill(dc,rect,blend(base,pal.text,12));
        }
        const int saved=SaveDC(dc); SetBkMode(dc,TRANSPARENT); SelectObject(dc,tabs_font_);
        const int check=scale(28), icon=tab_list_icon();
        if(index==tab_list_active_) {
            const int size=std::max(1,std::min(icon,int(rect.bottom-rect.top)));
            const auto mark=modern_playlist::state_check_icon(unsigned(size),pal.text);
            modern_playlist::draw_artwork_gdi(dc,*mark,rect.left+(check-size)/2,(rect.top+rect.bottom-size)/2,size,size);
        }
        const auto ink=icon_color(base);
        // The playlist's kind, in the button icons' color, before its name.
        const int kind_size=std::max(0,std::min(tab_list_kind_icon(),int(rect.bottom-rect.top)-scale(4)));
        if(index<tab_list_kinds_.size() && kind_size>0) {
            if(tab_list_kind_size_!=kind_size || tab_list_kind_color_!=ink) {
                tab_list_kind_pixels_={}; tab_list_kind_size_=kind_size; tab_list_kind_color_=ink;
            }
            auto& pixels=tab_list_kind_pixels_[size_t(tab_list_kinds_[index])];
            if(!pixels) pixels=modern_playlist::playlist_type_icon(tab_list_kinds_[index],unsigned(kind_size),ink);
            modern_playlist::draw_artwork_gdi(dc,*pixels,rect.left+check,(rect.top+rect.bottom-kind_size)/2,kind_size,kind_size);
        }
        const bool playing=index<tab_list_playing_.size() && tab_list_playing_[index];
        const bool locked=index<tab_list_locked_.size() && tab_list_locked_[index];
        const bool pinned=index<tab_list_pinned_.size() && tab_list_pinned_[index];
        RECT label{rect.left+check+tab_list_kind_icon()+scale(8),rect.top,rect.right-tab_list_count_column()-(int(playing)+int(locked)+int(pinned))*(icon+scale(4)),rect.bottom};
        if(index<tab_list_names_.size() && label.right>label.left) draw_tab_text(dc,tab_list_names_[index],label,pal.text);
        RECT slot{label.right+scale(4),rect.top,label.right+scale(4)+icon,rect.bottom};
        if(playing) { draw_speaker(dc,slot,ink); OffsetRect(&slot,icon+scale(4),0); }
        if(locked) { draw_lock(dc,slot,ink); OffsetRect(&slot,icon+scale(4),0); }
        if(pinned) draw_pin(dc,slot,ink);
        // The item count, right-aligned before the optional filter square, in the kind icons' color.
        const int filter_col=tab_list_filter_column();
        if(index<tab_list_counts_.size()) {
            const auto& count=tab_list_counts_[index];
            const LONG right=rect.right-scale(12)-filter_col;
            RECT number{right-tab_text_width(dc,count),rect.top,right+scale(2),rect.bottom};
            if(number.left>label.right) draw_tab_text(dc,count,number,ink);
        }
        if(grouping_.playlist_filter && index<tab_list_filters_.size() &&
            tab_list_filters_[index]!=modern_playlist::playlist_filter_match::none) {
            const int sq=tab_list_filter_square();
            const double border=tab_list_filter_border();
            // Soften slightly toward base so solid/hollow squares match the anti-aliased count digits' visual weight.
            const auto badge_ink=blend(base,ink,88);
            if(filter_square_size_!=sq || filter_square_border_!=border || filter_square_color_!=badge_ink) {
                filter_solid_pixels_=modern_playlist::filter_square_icon(true,unsigned(sq),badge_ink,border);
                filter_hollow_pixels_=modern_playlist::filter_square_icon(false,unsigned(sq),badge_ink,border);
                filter_square_size_=sq; filter_square_border_=border; filter_square_color_=badge_ink;
            }
            const auto& pixels=tab_list_filters_[index]==modern_playlist::playlist_filter_match::exact
                ?filter_solid_pixels_:filter_hollow_pixels_;
            const int sx=rect.right-scale(5)-sq, sy=rect.bottom-scale(3)-sq;
            if(sx>label.right) modern_playlist::draw_artwork_gdi(dc,*pixels,sx,sy,sq,sq);
        }
        RestoreDC(dc,saved);
    }
    void scroll_tabs(int delta) {
        if(!show_tabs_) return;
        manager_.offset+=delta*scale(120); manager_.clamp();
        InvalidateRect(tabs_,nullptr,FALSE); update_arrows();
    }
    // Over the tabs, the wheel switches to the previous (up) or next (down)
    // playlist, as in Edge, stopping at either end; the strip follows the
    // active tab. Shift+wheel, a horizontal wheel, and the wheel during a tab
    // drag scroll the strip instead.
    void on_tabs_wheel(short delta,bool switch_tabs=false) {
        if (!show_tabs_ || !tabs_) return;
        tab_wheel_accumulator_ += delta;
        const int steps = tab_wheel_accumulator_ / WHEEL_DELTA;
        tab_wheel_accumulator_ %= WHEEL_DELTA;
        if (!steps) return;
        if (!switch_tabs || drag_tab_>=0) { scroll_tabs(-steps); return; }
        auto pm=playlist_manager::get(); const int count=int(std::min<t_size>(pm->get_playlist_count(),t_size(std::numeric_limits<int>::max())));
        if (count<=0) return;
        const auto current=pm->get_active_playlist();
        const int next=current<t_size(count)?std::clamp(int(current)-steps,0,count-1):(steps>0?count-1:0);
        if (t_size(next)==current) return;
        end_rename(true); pm->set_active_playlist(t_size(next));
    }
    void layout() {
        RECT r{}; GetClientRect(hwnd_,&r);
        const int width=std::max(0,int(r.right)), height=std::max(0,int(r.bottom));
        // Leave room for the sheet flares (draw_sheet_tab's 3px radius) at both
        // ends, so the first and last tabs keep complete, symmetric corners.
        manager_.padding=scale(3);
        const int status_height=show_status_?std::min(height,tab_pixels_):0;
        const int strip=show_tabs_?std::min(height-status_height,tab_pixels_):0;
        const int manager_y=manager_bottom_?height-status_height-strip:0;
        const int search_y=manager_bottom_?0:strip;
        // At zero width (hidden tabs / Quick Setup), GetWindowRect can retain
        // the requested dropdown height. The selection field keeps its native
        // vertical inset; mirror it below the field to measure only the closed face.
        COMBOBOXINFO selector{sizeof(selector)};
        const int control_height=GetComboBoxInfo(search_field_,&selector)
            ? std::max(text_pixels_,int(selector.rcItem.top+selector.rcItem.bottom))
            : text_pixels_+scale(6);
        const int row_height=std::max(text_pixels_+scale(10),control_height+2*scale(2));
        const int spacing=std::min(scale(6),width/14);
        const int usable=std::max(0,width-7*spacing);
        const int button_width=std::min(control_height,usable/9);
        const int sort_x=std::max(0,width-spacing-button_width);
        const int grouped_x=std::max(0,sort_x-spacing-button_width);
        const int ungrouped_x=std::max(0,grouped_x-spacing-button_width);
        // Unify the search input and both selectors inside one browser-style
        // search capsule, keeping the three view/sort buttons separate on the right.
        const bool compact_search=search_settings_.compact_search_bar;
        const int edit_x=spacing;
        const int capsule_width=compact_search
            ? std::max(0,width-2*spacing)
            : std::max(0,ungrouped_x-spacing-edit_x);
        const int field_chrome=search_selector_chrome(false);
        const int scope_chrome=search_selector_chrome(true);
        const unsigned field_idx=std::min<unsigned>(search_settings_.field,modern_playlist::search_field_count-1);
        const unsigned scope_idx=std::min<unsigned>(search_settings_.scope,1U);
        const int desired_field=search_field_widths_[field_idx]>0?search_field_widths_[field_idx]+field_chrome:search_selector_pixels_;
        const int desired_scope=search_scope_widths_[scope_idx]>0?search_scope_widths_[scope_idx]+scope_chrome:search_selector_pixels_;
        const int sep_gap=scale(7);
        const int max_selector=std::max(0,(capsule_width-sep_gap)/3);
        const int field_width=compact_search?0:std::min(desired_field,max_selector);
        const int scope_width=compact_search?0:std::min(desired_scope,max_selector);
        const int scope_x=edit_x+capsule_width-scope_width;
        const int field_x=scope_x-field_width;
        const bool has_selectors=!compact_search && (field_width>0 || scope_width>0);
        const int sep_slot=(has_selectors && field_x-edit_x>sep_gap)?sep_gap:0;
        const int edit_area_w=std::max(0,field_x-sep_slot-edit_x);
        // Align the tab strip's right-side buttons (⌄, +, ◎) directly over the
        // search row's three right-side buttons (Ungrouped, Grouped, Sort).
        const auto list_slot=modern_playlist::manager_list_slot(width,button_width,spacing);
        const int reveal_x=sort_x, reveal_w=std::min(button_width,std::max(0,width-reveal_x));
        const int add_w=std::min(button_width,std::max(0,reveal_x-spacing>=0?button_width:width));
        const int overflow_add_x=grouped_x;
        const bool overflow=manager_.total()+spacing>overflow_add_x;
        const int list_w=overflow?list_slot.right-list_slot.left:0;
        const int tabs_x=0;
        const int available=overflow?std::max(0,list_slot.left-spacing):std::max(0,overflow_add_x-spacing);
        manager_.viewport=std::min(manager_.total(),available); manager_.clamp();
        // All children have disjoint rectangles, even when the splitter is narrower than +.
        const int add_x=overflow?overflow_add_x:std::min(overflow_add_x,tabs_x+manager_.viewport+spacing);
        auto position=[](HWND child,int x,int y,int w,int h,bool visible) {
            SetWindowPos(child,nullptr,x,y,std::max(0,w),std::max(0,h),SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOCOPYBITS|(visible?SWP_SHOWWINDOW:SWP_HIDEWINDOW));
        };
        const int tabs_height=std::min(strip,tab_pixels_);
        position(tabs_,tabs_x,manager_y,manager_.viewport,tabs_height,show_tabs_);
        position(add_,add_x,manager_y,add_w,tabs_height,show_tabs_ && add_w>0);
        position(reveal_active_,reveal_x,manager_y,reveal_w,tabs_height,show_tabs_ && reveal_w>0);
        position(tab_list_,overflow?list_slot.left:std::max(0,add_x-spacing),manager_y,list_w,tabs_height,show_tabs_ && list_w>0);
        const auto status_layout=modern_playlist::manager_status_layout(width,scale(36),3);
        const int status_y=height-status_height;
        position(status_,0,status_y,status_layout.count_width,status_height,show_status_ && status_height>0);
        position(search_mode_btn_,status_layout.count_width,status_y,status_layout.button_width,status_height,show_status_ && status_height>0 && status_layout.button_width>0);
        position(sort_az_,status_layout.count_width+status_layout.button_width,status_y,status_layout.button_width,status_height,show_status_ && status_height>0 && status_layout.button_width>0);
        position(sort_za_,status_layout.count_width+2*status_layout.button_width,status_y,status_layout.button_width,status_height,show_status_ && status_height>0 && status_layout.button_width>0);
        update_arrows();
        const int content_bottom=height-status_height-(manager_bottom_?strip:0);
        const bool search_visible=search_settings_.visible && content_bottom-search_y>=row_height;
        const bool joined=show_tabs_ && !manager_bottom_ && !search_visible && notice_text_.empty() && show_header_;
        if(joined!=tabs_join_header_) {
            tabs_join_header_=joined;
            for(HWND child:{tabs_,add_,reveal_active_,tab_list_}) if(child) InvalidateRect(child,nullptr,FALSE);
        }
        const int control_y=search_y+(row_height-control_height)/2;
        search_row_rect_=search_visible?RECT{0,search_y,width,search_y+row_height}:RECT{};
        search_edit_face_=(search_visible && capsule_width>0)?RECT{edit_x,control_y,edit_x+capsule_width,control_y+control_height}:RECT{};
        search_selector_sep_x_=(search_visible && sep_slot>0)?(field_x-(sep_slot+std::max(1,scale(1)))/2):-1;
        // Paint the full capsule face in the parent, retaining a centered native
        // text/caret/IME area inside it. All visible search faces share one height.
        // A single-line edit draws its text at its top, so anchor the top at
        // the centered single-line position; RichEdit extends downward only for
        // inline IME composition underlines without shifting the text upward.
        const int action_width=std::min(control_height+(core_.rounded_corners?scale(3):0)+(compact_search?scale(core_.rounded_corners?18:12):0),edit_area_w);
        const int base_line=std::min(search_line_pixels_,control_height);
        const int search_top=control_y+(control_height-base_line)/2;
        const int search_h=search_is_richedit_
            ? std::min(control_y+control_height-search_top,base_line+scale(4))
            : base_line;
        search_count_rect_={};
        const std::wstring& search_status_text=active_search_status_text();
        const bool search_status_clamped=active_search_status_clamped();
        const int count_right_pad=has_selectors?scale(4):(core_.rounded_corners?scale(10):scale(8));
        if(search_visible && !search_status_text.empty() && edit_area_w>action_width) {
            int count_text_w=0;
            if(HDC dc=GetDC(hwnd_)) {
                const auto old=SelectObject(dc,default_font_);
                SIZE sz{};
                GetTextExtentPoint32W(dc,search_status_text.c_str(),int(search_status_text.size()),&sz);
                count_text_w=int(sz.cx);
                SelectObject(dc,old); ReleaseDC(hwnd_,dc);
            }
            const int count_overhead=scale(10)+std::max(1,scale(1))+count_right_pad;
            const int max_status_w=std::max(0,edit_area_w-action_width-scale(60));
            const int count_w=search_status_clamped
                ? std::min(count_text_w+count_overhead,max_status_w)
                : count_text_w+count_overhead;
            if(count_w>scale(24) && edit_area_w-action_width-count_w>=scale(60))
                search_count_rect_={edit_x+edit_area_w-count_w,control_y,edit_x+edit_area_w,control_y+control_height};
        }
        const int count_reserve=IsRectEmpty(&search_count_rect_)
            ? (has_selectors?scale(2):(core_.rounded_corners?scale(10):0))
            : int(search_count_rect_.right-search_count_rect_.left)+scale(2);
        const int edit_text_w=std::max(0,edit_area_w-action_width-count_reserve);
        position(search_action_,edit_x,control_y,action_width,control_height,search_visible && action_width>0);
        position(search_,edit_x+action_width,search_top,edit_text_w,search_h,search_visible && edit_text_w>0);
        position(search_field_,field_x,control_y,field_width,row_height+(text_pixels_+scale(6))*modern_playlist::search_field_count,search_visible && !compact_search && field_width>0);
        position(search_scope_,scope_x,control_y,scope_width,row_height+scale(120),search_visible && !compact_search && scope_width>0);
        position(ungrouped_view_,ungrouped_x,control_y,button_width,control_height,search_visible && !compact_search && button_width>0);
        position(grouped_view_,grouped_x,control_y,button_width,control_height,search_visible && !compact_search && button_width>0);
        position(sort_tracks_,sort_x,control_y,button_width,control_height,search_visible && !compact_search && button_width>0);
        SendMessageW(search_field_,CB_SETDROPPEDWIDTH,std::max(field_width,search_field_popup_width_),0);
        SendMessageW(search_scope_,CB_SETDROPPEDWIDTH,std::max(scope_width,search_scope_popup_width_),0);
        int y=search_y+(search_visible?row_height:0);
        const int notice_height=std::min(text_pixels_+scale(7),std::max(0,content_bottom-y));
        position(notice_,0,y,width,notice_height,!notice_text_.empty() && notice_height>0);
        if(!notice_text_.empty()) y+=notice_height;
        position(list_,0,y,width,content_bottom-y,true);
        position_rename(); // Follows the strip's size, scrolling and visibility.
        fit_columns(); InvalidateRect(hwnd_,nullptr,FALSE);
        apply_pending_reveal(); // A track revealed while the list had no height.
    }
    const std::wstring& active_search_status_text() const noexcept {
        return !search_inline_notice_.empty()?search_inline_notice_:search_match_count_text_;
    }
    bool active_search_status_clamped() const noexcept {
        return !search_inline_notice_.empty() || search_status_is_error_;
    }
    void clear_paste_notice(bool relayout=true) {
        if(hwnd_) KillTimer(hwnd_,paste_notice_timer);
        const bool had_inline=!search_inline_notice_.empty();
        const bool had_viewport=!viewport_notice_.empty();
        search_inline_notice_.clear();
        viewport_notice_.clear();
        if(had_viewport) update_search_visuals();
        if(had_inline && relayout) layout();
    }
    void show_paste_notice(const std::wstring& text) {
        if(destroying_ || !hwnd_) return;
        KillTimer(hwnd_,paste_notice_timer);
        notice(L"");
        if(search_settings_.visible && !IsRectEmpty(&search_edit_face_)) {
            const bool had_viewport=!viewport_notice_.empty();
            viewport_notice_.clear();
            search_inline_notice_=text;
            SetTimer(hwnd_,paste_notice_timer,paste_notice_ms,nullptr);
            if(had_viewport) update_search_visuals();
            layout();
        } else if(show_status_ && status_) {
            const bool had_inline=!search_inline_notice_.empty();
            const bool had_viewport=!viewport_notice_.empty();
            search_inline_notice_.clear();
            viewport_notice_.clear();
            if(had_viewport) update_search_visuals();
            if(had_inline) layout();
            show_status_notice(text,false,paste_notice_ms);
        } else {
            const bool had_inline=!search_inline_notice_.empty();
            search_inline_notice_.clear();
            viewport_notice_=text;
            SetTimer(hwnd_,paste_notice_timer,paste_notice_ms,nullptr);
            update_search_visuals();
            if(had_inline) layout();
        }
    }
    void notice(const std::wstring& text) {
        if (notice_text_==text) return;
        notice_text_=text; SetWindowTextW(notice_,text.c_str()); layout();
    }
    void toggle_tabs() {
        cancel_tab_drag(); end_rename(true);
        show_tabs_=!show_tabs_;
        if(!show_tabs_ && (GetFocus()==tabs_ || GetFocus()==add_ || GetFocus()==tab_list_ || GetFocus()==reveal_active_)) SetFocus(list_);
        layout();
    }
    void toggle_status() {
        show_status_=!show_status_;
        if(!show_status_ && (GetFocus()==search_mode_btn_ || GetFocus()==sort_az_ || GetFocus()==sort_za_)) SetFocus(list_);
        layout(); invalidate_all();
    }
    void toggle_search_mode() {
        core_.search_mode=!core_.search_mode;
        viewport_style_.search_mode=core_.search_mode;
        if(list_) modern_playlist::configure_playlist_viewport(list_,viewport_style_);
        if(search_mode_btn_) {
            const wchar_t* label=core_.search_mode?L"Search mode (active)":L"Search mode";
            if(window_text(search_mode_btn_)!=label) SetWindowTextW(search_mode_btn_,label);
            InvalidateRect(search_mode_btn_,nullptr,FALSE);
        }
        if(list_) InvalidateRect(list_,nullptr,FALSE);
    }
    const wchar_t* search_placeholder_text() const noexcept {
        return search_settings_.scope?search_placeholder_library:search_placeholder_playlist;
    }
    void apply_search_edit_colors() {
        if(!search_ || !search_is_richedit_) return;
        const auto& pal=current_palette();
        SendMessageW(search_,EM_SETBKGNDCOLOR,0,static_cast<LPARAM>(search_edit_bg_color()));
        CHARFORMAT2W cf{}; cf.cbSize=sizeof(cf);
        cf.dwMask=CFM_COLOR;
        cf.crTextColor=pal.text;
        cf.dwEffects=0;
        SendMessageW(search_,EM_SETCHARFORMAT,SCF_DEFAULT,reinterpret_cast<LPARAM>(&cf));
        SendMessageW(search_,EM_SETCHARFORMAT,SCF_ALL,reinterpret_cast<LPARAM>(&cf));
    }
    void toggle_header() { show_header_=!show_header_; theme(); layout(); invalidate_all(); }
    COLORREF hover_background() const noexcept {
        const auto& pal=current_palette();
        return RGB((3*GetRValue(pal.header)+GetRValue(pal.selection))/4,
                   (3*GetGValue(pal.header)+GetGValue(pal.selection))/4,
                   (3*GetBValue(pal.header)+GetBValue(pal.selection))/4);
    }
    // A pressed manager button, or the list button while its list is open, is the
    // hover face darkened slightly, in light and dark mode alike. The selection
    // color itself could be far from the strip (white, for example).
    COLORREF pressed_background() const noexcept { return blend(hover_background(),RGB(0,0,0),15); }
    // The active sheet normally continues the rows (or search row) below it.
    // With the manager on top and no search row it rests on the column header
    // instead, so swap the sheet and strip colors: the active tab continues the
    // header rather than floating on it as a row-colored island.
    COLORREF tab_strip_color() const noexcept {
        const auto& pal=current_palette();
        return tabs_join_header_?pal.row:blend(pal.row,pal.text,8);
    }
    COLORREF active_tab_color() const noexcept {
        const auto& pal=current_palette();
        return tabs_join_header_?pal.header:pal.row;
    }
    // Button icons (+, ◎, the list chevron, view toggles, Sort, sort arrows,
    // search/clear and the header's sort arrow) blend the text color into their
    // face, so they do not stand out in light themes. Disabled icons fade
    // further. The scrollbar arrows use the same 65%.
    COLORREF icon_color(COLORREF face,bool enabled=true) const noexcept {
        return blend(face,current_palette().text,enabled?65:30);
    }
    // The tab underline's thickness, the scrollbar arrows' stroke
    // (SM_CXVSCROLL/8, rounded down): 2px at 100% and 125%, 3px at 150%, 4px
    // at 200% DPI/zoom.
    int icon_stroke() { return std::max(1,scale(17)/8); }
    // Shared stroke weight for control icons (dropdown/tab-list chevrons,
    // + / ◎ / ↑↓, view toggles, Sort ⇅): Normal uses 14px nominal, Thick 16px.
    double control_icon_weight(int cap=0) const {
        const int nominal=scale(core_.thick_icon_strokes?16:14);
        return modern_playlist::glyph_weight(cap>0?std::min(cap,nominal):nominal);
    }
    bool is_manager_button(HWND control) const noexcept {
        return control && (control==add_ || control==reveal_active_ || control==tab_list_ ||
            control==search_mode_btn_ || control==sort_az_ || control==sort_za_);
    }
    void paint_status_top_divider(HDC dc,const RECT& rect,bool has_artwork) {
        if(rect.bottom<=rect.top || rect.right<=rect.left) return;
        const auto& pal=current_palette();
        const RECT divider{rect.left,rect.top,rect.right,rect.top+1};
        if(has_artwork)
            modern_playlist::tint_artwork_gdi(dc,divider,pal.text,32);
        else
            fill(dc,divider,blend(pal.surface,pal.text,12));
    }
    void draw_manager_button(const DRAWITEMSTRUCT& draw) {
        update_hover();
        const auto& pal=current_palette();
        const bool enabled=IsWindowEnabled(draw.hwndItem)!=FALSE;
        const bool mode_btn=draw.hwndItem==search_mode_btn_;
        const bool active=mode_btn && core_.search_mode;
        const bool pressed=enabled && ((draw.itemState&ODS_SELECTED)!=0 || (draw.hwndItem==tab_list_ && tab_list_open_));
        // During a drag the pointer does not hover; + takes the face as the drop target.
        const bool hovered=enabled && (hovered_manager_button_==draw.hwndItem || (draw.hwndItem==add_ && add_drop_));
        const bool sort=draw.hwndItem==sort_az_ || draw.hwndItem==sort_za_ || mode_btn;
        const auto base=sort?pal.surface:tab_strip_color();
        const int saved=SaveDC(draw.hDC);
        const RECT rect=draw.rcItem;
        IntersectClipRect(draw.hDC,rect.left,rect.top,rect.right,rect.bottom);
        fill(draw.hDC,rect,base);
        const bool artwork=paint_artwork_surface(draw.hDC,draw.hwndItem,rect);
        if(artwork && !sort) modern_playlist::tint_artwork_gdi(draw.hDC,rect,pal.text,20);
        if(sort) paint_status_top_divider(draw.hDC,rect,artwork);
        if(pressed || hovered || active) {
            RECT face=rect;
            const int pad_x=sort?scale(2):scale(1);
            const int pad_y=tab_gap();
            if(face.right-face.left>2*pad_x) { face.left+=pad_x; face.right-=pad_x; }
            if(face.bottom-face.top>2*pad_y) { face.top+=pad_y; face.bottom-=pad_y; }
            const COLORREF solid_bg=pressed?pressed_background():hover_background();
            if(core_.rounded_corners) {
                const double r=button_corner_radius();
                if(!artwork) modern_playlist::fill_rounded_rect_gdi(draw.hDC,face,r,solid_bg,255);
                else {
                    modern_playlist::fill_rounded_rect_gdi(draw.hDC,face,r,pal.selection,active && !hovered && !pressed?60:80);
                    if(pressed) modern_playlist::fill_rounded_rect_gdi(draw.hDC,face,r,RGB(0,0,0),38);
                }
            } else {
                if(!artwork) fill(draw.hDC,face,solid_bg);
                else {
                    // Over an image, the same 15% darkening on the hover tint.
                    modern_playlist::tint_artwork_gdi(draw.hDC,face,pal.selection,active && !hovered && !pressed?60:80);
                    if(pressed) modern_playlist::tint_artwork_gdi(draw.hDC,face,RGB(0,0,0),38);
                }
            }
        }
        const bool list=draw.hwndItem==tab_list_;
        // A button is disabled with nothing to sort. Dim it clearly, so its
        // missing hover feedback reads as unavailable.
        const auto accent=core_.tab_custom_highlight?COLORREF(core_.tab_highlight_color):pal.highlight;
        const auto ink=active?accent:icon_color(base,enabled);
        const int width=rect.right-rect.left, height=rect.bottom-rect.top;
        const int cx=(rect.left+rect.right)/2, cy=(rect.top+rect.bottom)/2;
        if(list) {
            // One small chevron pointing away from the strip, toward where the
            // list opens: the scrollbar's renderer at the shared glyph weight
            // (1.5px at 100%), 5px radius, so about 6.5px tall.
            const int radius=std::min(scale(5),std::max(0,(std::min(width,height)-scale(4))/2));
            if(radius>0) modern_playlist::draw_smooth_chevron(draw.hDC,cx,cy,radius,
                control_icon_weight(),!manager_bottom_,ink);
        } else {
            // + / ◎, Search mode and the ↑ / ↓ sort arrows share one size and weight; the
            // weight comes from the nominal icon box (14px Normal / 16px Thick),
            // so a taller strip enlarges the icons without thickening their strokes.
            const int margin=sort?2*scale(5):scale(6);
            const int size=std::min(std::max(scale(16),tab_pixels_/2),std::min(width,height)-margin);
            const double stroke=control_icon_weight(size);
            if(size>0) {
                const auto pixels=mode_btn?modern_playlist::search_mode_icon(unsigned(size),ink,stroke):
                    sort?modern_playlist::sort_arrow_icon(draw.hwndItem==sort_za_,unsigned(size),ink,stroke):
                    modern_playlist::manager_action_icon(draw.hwndItem==reveal_active_,unsigned(size),ink,stroke);
                modern_playlist::draw_artwork_gdi(draw.hDC,*pixels,(rect.left+rect.right-size)/2,(rect.top+rect.bottom-size)/2,size,size);
            }
        }
        if(enabled && (draw.itemState&ODS_FOCUS) && !(draw.itemState&ODS_NOFOCUSRECT) && mouse_focused_manager_!=draw.hwndItem) {
            RECT cue{rect.left+scale(6),rect.bottom-scale(2),rect.right-scale(6),rect.bottom-scale(1)};
            if(cue.right>cue.left && cue.top>=rect.top) fill(draw.hDC,cue,blend(base,pal.text,45));
        }
        RestoreDC(draw.hDC,saved);
    }
    void update_hover() {
        if (destroying_ || !hwnd_) return;
        POINT pt{};
        GetCursorPos(&pt);
        HWND target = WindowFromPoint(pt);
        int tab=-1; bool close=false;
        if (target==tabs_ && IsWindowEnabled(tabs_)) {
            TCHITTESTINFO hit{}; hit.pt=pt;
            ScreenToClient(tabs_,&hit.pt);
            tab=tab_hit(hit.pt);
            // The close button's hover face follows its click target.
            RECT rect{};
            if(tab>=0 && !drag_tab_moved_ && tab_has_close(tab,playing_playlist()) && tab_rect(tab,&rect)) {
                const RECT close_box=close_hit_rect(rect); close=PtInRect(&close_box,hit.pt)!=FALSE;
            }
        }
        if (tab!=hovered_tab_ || close!=hovered_close_) {
            hovered_tab_=tab; hovered_close_=close;
            if (tabs_) InvalidateRect(tabs_,nullptr,FALSE);
        }
        const HWND button=is_manager_button(target) && IsWindowEnabled(target)?target:nullptr;
        if(button!=hovered_manager_button_) {
            const HWND previous=hovered_manager_button_;
            hovered_manager_button_=button;
            if(previous) InvalidateRect(previous,nullptr,FALSE);
            if(button) InvalidateRect(button,nullptr,FALSE);
        }
    }
    // Until the panel and its children first paint, their area shows the host
    // window's blank surface, which is white. In a dark theme that flashes while
    // startup work delays the first WM_PAINT. Windows erases a newly shown panel
    // synchronously, before any paint, so the first visible erase fills the whole
    // panel, beneath the children too, with the background color. Later erases
    // paint nothing, so ordinary repaints do not flicker.
    void fill_startup_background() {
        RECT r{}; GetClientRect(hwnd_,&r);
        if(IsRectEmpty(&r) || !IsWindowVisible(hwnd_)) return;
        startup_filled_=true;
        if(HDC dc=GetDCEx(hwnd_,nullptr,DCX_CACHE|DCX_CLIPSIBLINGS)) {
            const auto& pal=current_palette(); fill(dc,r,pal.row);
            if(!IsRectEmpty(&search_row_rect_)) fill(dc,search_row_rect_,pal.search_bg);
            ReleaseDC(hwnd_,dc);
        }
        // A child that already painted repaints over the fill.
        EnumChildWindows(hwnd_,[](HWND child,LPARAM) -> BOOL { InvalidateRect(child,nullptr,FALSE); return TRUE; },0);
    }
    void paint_frame() {
        const auto& pal=current_palette(); PAINTSTRUCT ps{}; const HDC paint=BeginPaint(hwnd_,&ps);
        // Compose off screen and copy once. Painted on screen, the plain fills
        // showed until the background image covered them, and composing a new
        // image took long enough for the strip and search row to flicker.
        const RECT dirty=ps.rcPaint; const int width=dirty.right-dirty.left, height=dirty.bottom-dirty.top;
        HDC buffer=width>0 && height>0?CreateCompatibleDC(paint):nullptr;
        HBITMAP bitmap=buffer?CreateCompatibleBitmap(paint,width,height):nullptr;
        HGDIOBJ old_bitmap=nullptr;
        HDC dc=paint;
        if(buffer && bitmap) { old_bitmap=SelectObject(buffer,bitmap); SetViewportOrgEx(buffer,-dirty.left,-dirty.top,nullptr); dc=buffer; }
        RECT r{}; GetClientRect(hwnd_,&r); fill(dc,r,pal.surface);
        if(show_tabs_ && tabs_) {
            RECT strip{}; GetWindowRect(tabs_,&strip);
            MapWindowPoints(nullptr,hwnd_,reinterpret_cast<POINT*>(&strip),2);
            strip.left=0; strip.right=r.right;
            fill(dc,strip,tab_strip_color());
        }
        if(!IsRectEmpty(&search_row_rect_)) fill(dc,search_row_rect_,pal.search_bg);
        if(paint_artwork_surface(dc,hwnd_,r) && show_tabs_ && tabs_) {
            RECT strip{}; GetWindowRect(tabs_,&strip);
            MapWindowPoints(nullptr,hwnd_,reinterpret_cast<POINT*>(&strip),2);
            strip.left=0; strip.right=r.right;
            modern_playlist::tint_artwork_gdi(dc,strip,pal.text,20);
        }
        if(!IsRectEmpty(&search_edit_face_)) {
            if(core_.rounded_corners) {
                const double rad=search_box_corner_radius(int(search_edit_face_.bottom-search_edit_face_.top));
                if(artwork_.region==0 && background_surface()!=nullptr) {
                    paint_search_face(dc,hwnd_,search_edit_face_);
                    modern_playlist::fill_rounded_rect_gdi(dc,search_edit_face_,rad,pal.text,16);
                } else {
                    modern_playlist::fill_rounded_rect_gdi(dc,search_edit_face_,rad,search_pill_color(),255);
                }
            } else {
                paint_search_face(dc,hwnd_,search_edit_face_);
            }
            const std::wstring& search_status_text=active_search_status_text();
            if(!IsRectEmpty(&search_count_rect_) && !search_status_text.empty()) {
                const int sep_x=search_count_rect_.left+scale(4);
                const int sep_w=std::max(1,scale(1));
                const int h=int(search_count_rect_.bottom-search_count_rect_.top);
                const int inset=std::max(scale(4),h/5);
                const RECT sep{sep_x,search_count_rect_.top+inset,sep_x+sep_w,search_count_rect_.bottom-inset};
                if(sep.bottom>sep.top) {
                    if(artwork_.region==0 && background_surface()!=nullptr)
                        modern_playlist::tint_artwork_gdi(dc,sep,pal.text,48);
                    else
                        fill(dc,sep,blend(search_edit_bg_color(),pal.text,20));
                }
                const int saved_txt=SaveDC(dc);
                SelectObject(dc,default_font_); SetBkMode(dc,TRANSPARENT); SetTextColor(dc,pal.text);
                const int right_pad=search_selector_sep_x_>=0?scale(4):(core_.rounded_corners?scale(10):scale(8));
                RECT text_r{sep_x+sep_w+scale(6),search_count_rect_.top,search_count_rect_.right-right_pad,search_count_rect_.bottom};
                if(text_r.right>text_r.left)
                    DrawTextW(dc,search_status_text.c_str(),int(search_status_text.size()),&text_r,DT_RIGHT|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX|DT_END_ELLIPSIS);
                RestoreDC(dc,saved_txt);
            }
            if(search_selector_sep_x_>=0) {
                const int sep_w=std::max(1,scale(1));
                const int h=int(search_edit_face_.bottom-search_edit_face_.top);
                const int inset=std::max(scale(5),h/4);
                const RECT sep{search_selector_sep_x_,search_edit_face_.top+inset,search_selector_sep_x_+sep_w,search_edit_face_.bottom-inset};
                if(sep.bottom>sep.top) {
                    if(artwork_.region==0 && background_surface()!=nullptr)
                        modern_playlist::tint_artwork_gdi(dc,sep,pal.text,40);
                    else
                        fill(dc,sep,blend(search_edit_bg_color(),pal.text,18));
                }
            }
        }
        if(!show_header_ && !IsRectEmpty(&search_row_rect_) && search_row_rect_.bottom>search_row_rect_.top) {
            const RECT divider{search_row_rect_.left,search_row_rect_.bottom-1,search_row_rect_.right,search_row_rect_.bottom};
            if(artwork_.region==0 && background_surface()!=nullptr)
                modern_playlist::tint_artwork_gdi(dc,divider,pal.text,32);
            else
                fill(dc,divider,blend(pal.search_bg,pal.text,12));
        }
        if(dc==buffer) { BitBlt(paint,dirty.left,dirty.top,width,height,buffer,dirty.left,dirty.top,SRCCOPY); SelectObject(buffer,old_bitmap); }
        if(bitmap) DeleteObject(bitmap); if(buffer) DeleteDC(buffer);
        EndPaint(hwnd_,&ps);
    }
    // Paint a face off screen and copy it once. Drawn on screen, it showed its
    // plain fill until the background image, tint and label covered it, and
    // that could reach the screen as a flash, as when Apply repaints the row.
    template<class Paint> static void paint_buffered(HDC dc,const RECT& rect,Paint&& paint) {
        const int width=rect.right-rect.left, height=rect.bottom-rect.top;
        HDC buffer=width>0 && height>0?CreateCompatibleDC(dc):nullptr;
        HBITMAP bitmap=buffer?CreateCompatibleBitmap(dc,width,height):nullptr;
        if(!bitmap) { if(buffer) DeleteDC(buffer); paint(dc); return; }
        const auto old=SelectObject(buffer,bitmap);
        SetViewportOrgEx(buffer,-rect.left,-rect.top,nullptr);
        paint(buffer);
        BitBlt(dc,rect.left,rect.top,width,height,buffer,rect.left,rect.top,SRCCOPY);
        SelectObject(buffer,old); DeleteObject(bitmap); DeleteDC(buffer);
    }
    void paint_search_face(HDC dc,HWND control,RECT rect) {
        const auto& pal=current_palette(); fill(dc,rect,pal.search_bg);
        if(paint_artwork_surface(dc,control,rect)) modern_playlist::tint_artwork_gdi(dc,rect,pal.search_bg,72);
    }
    void draw_search_selector(HDC dc,HWND control,RECT rect) {
        const int saved=SaveDC(dc); IntersectClipRect(dc,rect.left,rect.top,rect.right,rect.bottom);
        paint_search_face(dc,control,rect);
        const auto& pal=current_palette();
        const bool field=control==search_field_;
        const bool active_state=control==hovered_search_selector_ || control==open_search_selector_;
        if(core_.rounded_corners) {
            const double rad=search_box_corner_radius(int(rect.bottom-rect.top));
            if(field) {
                if(artwork_.region==0 && background_surface()!=nullptr)
                    modern_playlist::tint_artwork_gdi(dc,rect,pal.text,16);
                else
                    fill(dc,rect,search_pill_color());
            } else {
                if(artwork_.region==0 && background_surface()!=nullptr)
                    modern_playlist::fill_rounded_rect_gdi(dc,rect,rad,pal.text,16,false,0,255,false,true);
                else
                    modern_playlist::fill_rounded_rect_gdi(dc,rect,rad,search_pill_color(),255,false,0,255,false,true);
            }
            if(active_state) {
                const int inset=std::max(2,scale(2));
                const int left_inset=std::max(1,inset/2);
                const int right_inset=field?std::max(1,inset/2):inset;
                RECT hp{rect.left+left_inset,rect.top+inset,rect.right-right_inset,rect.bottom-inset};
                if(hp.right>hp.left && hp.bottom>hp.top) {
                    const double inner_rad=std::max(2.0,rad-double(inset));
                    modern_playlist::fill_rounded_rect_gdi(dc,hp,inner_rad,pal.text,control==open_search_selector_?31:18);
                }
            }
        } else {
            // Translucent like the view toggles (12% or 7% of the text color).
            if(active_state)
                modern_playlist::tint_artwork_gdi(dc,rect,pal.text,control==open_search_selector_?31:18);
        }
        const auto text=field?modern_playlist::search_fields[search_settings_.field].label:modern_playlist::search_scopes[search_settings_.scope];
        SelectObject(dc,default_font_); SetBkMode(dc,TRANSPARENT); SetTextColor(dc,current_palette().text);
        const int pad_l=core_.rounded_corners?scale(8):scale(6);
        const int pad_r=core_.rounded_corners?(field?scale(7):scale(11)):scale(6);
        const int r=std::max(2,scale(4));
        const int chev_gap=scale(4);
        RECT label=rect; label.left+=pad_l; label.right=std::max(label.left,rect.right-(chev_gap+2*r+pad_r));
        DrawTextW(dc,text,-1,&label,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
        const int x=rect.right-pad_r-r, y=(rect.top+rect.bottom)/2;
        // Matches the tab-list chevron and other control icons' shared weight.
        modern_playlist::draw_smooth_chevron(dc,x,y,r,control_icon_weight(),true,current_palette().muted);
        // Keyboard navigation retains a subtle cue; mouse clicks never leave a
        // dashed focus rectangle behind after the popup closes.
        if(GetFocus()==control && !(SendMessageW(control,WM_QUERYUISTATE,0,0)&UISF_HIDEFOCUS) && !search_selector_mouse_) {
            const int cue_r=core_.rounded_corners && !field?scale(12):scale(6);
            RECT cue{rect.left+scale(6),rect.bottom-scale(2),std::max(rect.left+scale(6),rect.right-cue_r),rect.bottom-scale(1)};
            fill(dc,cue,current_palette().muted);
        }
        RestoreDC(dc,saved);
    }
    // Into the window's DC, or into a WM_PRINT target (window coordinates).
    void paint_search_popup_frame(HWND control,HDC target={}) {
        HDC dc=target?target:GetWindowDC(control); if(!dc) return;
        const int saved=SaveDC(dc);
        RECT window{},client{}; GetWindowRect(control,&window); GetClientRect(control,&client);
        MapWindowPoints(control,nullptr,reinterpret_cast<POINT*>(&client),2);
        OffsetRect(&client,-window.left,-window.top); OffsetRect(&window,-window.left,-window.top);
        ExcludeClipRect(dc,client.left,client.top,client.right,client.bottom);
        const COLORREF frame_col=(core_.rounded_corners && search_selector_dwm_rounded_)
            ? search_popup_color()
            : blend(search_popup_color(),current_palette().text,16);
        fill(dc,window,frame_col);
        RestoreDC(dc,saved); if(!target) ReleaseDC(control,dc);
    }
    void paint_search_selector(HWND control) {
        PAINTSTRUCT ps{}; HDC dc=BeginPaint(control,&ps); RECT rect{}; GetClientRect(control,&rect);
        paint_buffered(dc,rect,[&](HDC target) { draw_search_selector(target,control,rect); }); EndPaint(control,&ps);
    }
    COLORREF search_popup_color() const {
        const auto& pal=current_palette();
        return blend(pal.search_bg,pal.text,12); // Same fill as the open selector.
    }
    void position_search_popup(HWND popup,WINDOWPOS& pos) {
        if((pos.flags&SWP_HIDEWINDOW) || (!(pos.flags&SWP_SHOWWINDOW) && !IsWindowVisible(popup))) return;
        const HWND selector=popup==search_field_list_?search_field_:search_scope_;
        RECT face{},previous{};
        if(!GetWindowRect(selector,&face) || !GetWindowRect(popup,&previous)) return;
        MONITORINFO monitor{sizeof(monitor)};
        if(!GetMonitorInfoW(MonitorFromRect(&face,MONITOR_DEFAULTTONEAREST),&monitor)) return;
        const auto& work=monitor.rcWork;
        const int gap=scale(4);
        const int below=std::max(0L,work.bottom-face.bottom-gap), above=std::max(0L,face.top-work.top-gap);
        const int requested=(pos.flags&SWP_NOSIZE)?previous.bottom-previous.top:pos.cy;
        const int proposed_y=(pos.flags&SWP_NOMOVE)?previous.top:pos.y;
        bool upwards=proposed_y<face.top;
        if(requested>(upwards?above:below) && (upwards?below:above)>(upwards?above:below)) upwards=!upwards;
        const int height=std::min(requested,upwards?above:below);
        const int fixed_width=popup==search_field_list_?search_field_popup_width_:search_scope_popup_width_;
        const int desired_width=std::max(int(face.right-face.left),fixed_width);
        const int width=std::min(desired_width,int(work.right-work.left));
        if(width<=0 || height<=0) return;
        pos.x=std::clamp(face.left,work.left,work.right-width);
        pos.y=upwards?face.top-gap-height:face.bottom+gap;
        pos.cx=width; pos.cy=height; pos.flags&=~(SWP_NOMOVE|SWP_NOSIZE);
    }
    // With Windows' slide-open animation on, a selector places its hidden list
    // right after CBN_DROPDOWN and then slides it open with AnimateWindow,
    // which shows the list without painting it and copies in a captured image
    // step by step. A frame of that unpainted list could flash white. Instead,
    // that first placement also shows the list, erased in the popup color and
    // then painted at once (see child_proc()), as when the animation is off;
    // AnimateWindow leaves a list that is already visible alone.
    void open_search_popup(HWND popup,WINDOWPOS& pos) {
        if(popup!=opening_search_popup_) return;
        opening_search_popup_=nullptr;
        if(!IsWindowVisible(popup) && !(pos.flags&SWP_HIDEWINDOW)) pos.flags=(pos.flags|SWP_SHOWWINDOW)&~SWP_NOREDRAW;
    }
    void update_grouping_controls() {
        const bool grouped=grouping_.view_grouped();
        // The native button erases its label area on every WM_SETTEXT, even for
        // the same text, and every refresh() (e.g. a rating edit) reaches here.
        // The owner-drawn icon then stays blank until the refresh returns and
        // WM_PAINT runs, so only write the accessible name when it changes.
        auto label=[](HWND button,const wchar_t* text) {
            if(window_text(button)==text) return;
            SetWindowTextW(button,text); InvalidateRect(button,nullptr,FALSE);
        };
        if(ungrouped_view_) label(ungrouped_view_,grouped?L"Ungrouped view":L"Ungrouped view (active)");
        if(grouped_view_) {
            EnableWindow(grouped_view_,std::any_of(grouping_.patterns.begin(),grouping_.patterns.end(),
                [](const auto& pattern){return pattern.show_headers;}));
            label(grouped_view_,grouped?L"Grouped view (active)":L"Grouped view");
        }
    }
    void set_grouped_view(bool grouped) {
        if(pending_) refresh(false);
        if(grouped?grouping_.view_grouped():!grouping_.enabled) return;
        bool keep_playing_visible=false;
        t_size playing_pl=pfc::infinite_size, playing_item=pfc::infinite_size;
        if(playing_location(playing_pl,playing_item) && playing_pl==active_ && list_has_room()) {
            const auto found=std::lower_bound(rows_.begin(),rows_.end(),playing_item);
            RECT item_rect{}, client{};
            if(found!=rows_.end() && *found==playing_item &&
               ListView_GetItemRect(list_,static_cast<int>(found-rows_.begin()),&item_rect,LVIR_BOUNDS) &&
               GetClientRect(list_,&client)) {
                const int top=show_header_?header_pixels_:0;
                keep_playing_visible=item_rect.bottom>top && item_rect.top<client.bottom;
            }
        }
        grouping_.enabled=grouped;
        if(grouped) {
            if(group_base_pattern_>=grouping_.patterns.size()) group_base_pattern_=0;
            if(!grouping_.patterns[group_base_pattern_].show_headers) {
                const auto found=std::find_if(grouping_.patterns.begin(),grouping_.patterns.end(),
                    [](const auto& pattern){return pattern.show_headers;});
                if(found==grouping_.patterns.end()) { grouping_.enabled=false; return; }
                group_base_pattern_=unsigned(found-grouping_.patterns.begin());
            }
            grouping_.pattern=group_base_pattern_;
            if(grouping_.playlist_filter && active_<playlist_manager::get()->get_playlist_count()) {
                pfc::string8 name; playlist_manager::get()->playlist_get_name(active_,name);
                modern_playlist::apply_playlist_filter(grouping_,name.c_str(),group_base_pattern_,group_list_order(grouping_.patterns));
            } else grouping_.filter_matched=false;
            collapsed_.clear(); compile_columns();
        } else grouping_.filter_matched=false;
        // Changing the view alone must not reorder playlist items.
        apply_filter_next_=false; search_reveal_=pfc::infinite_size;
        refresh(false);
        if(keep_playing_visible) show_now_playing(false);
    }
    void draw_grouping_button(const DRAWITEMSTRUCT& draw) {
        const int saved=SaveDC(draw.hDC);
        const auto& rect=draw.rcItem; const auto& pal=current_palette();
        IntersectClipRect(draw.hDC,rect.left,rect.top,rect.right,rect.bottom);
        paint_search_face(draw.hDC,draw.hwndItem,rect);
        const bool sort_button=draw.hwndItem==sort_tracks_;
        const bool grouped=draw.hwndItem==grouped_view_, active=!sort_button && grouped==grouping_.view_grouped();
        const bool enabled=IsWindowEnabled(draw.hwndItem)!=FALSE;
        const bool pressed=(draw.itemState&ODS_SELECTED)!=0 || (sort_button && sort_menu_open_);
        const bool hovered=hovered_grouping_button_==draw.hwndItem;
        const auto accent=core_.tab_custom_highlight?COLORREF(core_.tab_highlight_color):pal.highlight;
        const COLORREF ink=(enabled && active)?accent:icon_color(pal.search_bg,enabled);
        if(enabled && (pressed || hovered)) {
            if(core_.rounded_corners)
                modern_playlist::fill_rounded_rect_gdi(draw.hDC,rect,search_corner_radius(),pal.text,pressed?46:18);
            else
                modern_playlist::tint_artwork_gdi(draw.hDC,rect,pal.text,pressed?46:18);
        }
        const int size=std::max(1,std::min({scale(16),int(rect.right-rect.left)-scale(6),int(rect.bottom-rect.top)-scale(4)}));
        const int x=(rect.left+rect.right-size)/2,y=(rect.top+rect.bottom-size)/2;
        // Bars or the ⇅ pair, at the control icons' shared weight.
        const double stroke=control_icon_weight(size);
        const auto pixels=sort_button?modern_playlist::sort_pair_icon(unsigned(size),ink,stroke):
            modern_playlist::view_icon(grouped,unsigned(size),ink,stroke);
        modern_playlist::draw_artwork_gdi(draw.hDC,*pixels,x,y,size,size);
        if(enabled && (draw.itemState&ODS_FOCUS) && !(draw.itemState&ODS_NOFOCUSRECT) && mouse_focused_grouping_!=draw.hwndItem) {
            RECT cue{rect.left+scale(4),rect.bottom-scale(2),rect.right-scale(4),rect.bottom-scale(1)};
            if(cue.right>cue.left) fill(draw.hDC,cue,pal.muted);
        }
        RestoreDC(draw.hDC,saved);
    }
    LRESULT draw_header(NMCUSTOMDRAW* draw) {
        const auto& pal = current_palette();
        // Over a background image or pseudo transparency (the Whole panel
        // region), lines are a translucent 25% tint of the text color, so the
        // image shows through them; otherwise the opaque divider color.
        const bool image=draw->dwDrawStage==CDDS_POSTPAINT && artwork_.region==0 && background_surface()!=nullptr;
        auto line=[&](const RECT& r) {
            if(r.right<=r.left || r.bottom<=r.top) return;
            if(image) modern_playlist::tint_artwork_gdi(draw->hdc,r,pal.text,64); else fill(draw->hdc,r,pal.divider);
        };
        if (draw->dwDrawStage==CDDS_PREPAINT) {
            RECT r{}; GetClientRect(header_,&r); fill(draw->hdc,r,pal.header); paint_artwork_surface(draw->hdc,header_,r);
            return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
        }
        if (draw->dwDrawStage==CDDS_POSTPAINT) {
            // Native headers paint a raised trailing face after the last item.
            // Erase it before drawing the lines, which span the full header.
            HWND header=header_; RECT tail{}; GetClientRect(header,&tail);
            int end=0;
            for (int i=0;i<Header_GetItemCount(header);++i) { RECT item{}; Header_GetItemRect(header,i,&item); end=std::max(end,int(item.right)); }
            tail.left=end; if(tail.left<tail.right) { fill(draw->hdc,tail,pal.header); paint_artwork_surface(draw->hdc,header_,tail); }
            // Lines are painted last, after artwork and the trailing face. The
            // header has no bottom line. The vertical dividers are drawn only
            // once the pointer has been over the header for the hover time
            // (update_header_dividers()), all of them but the right edge: one
            // scaled pixel wide like the tab separators, as tall as the title's
            // line height, at least 2 scaled pixels from the header's edges,
            // and centered in the header. The line above stays one device pixel.
            RECT bounds{}; GetClientRect(header_,&bounds);
            if(header_dividers_shown_ || core_.always_show_header_dividers) {
                TEXTMETRICW metrics{}; const auto old_font=SelectObject(draw->hdc,bold_font_);
                GetTextMetricsW(draw->hdc,&metrics); SelectObject(draw->hdc,old_font);
                const int height=int(bounds.bottom-bounds.top);
                const int length=std::max(0,std::min(int(metrics.tmHeight),height-2*scale(2)));
                const int top=int(bounds.top)+(height-length)/2;
                // As wide as the separators between tabs.
                const int stroke=std::max(1,scale(1));
                for(int i=0;i<Header_GetItemCount(header_);++i) {
                    RECT item{}; Header_GetItemRect(header_,i,&item);
                    if(item.right>bounds.left && item.right<bounds.right) line(RECT{item.right-stroke,top,item.right,top+length});
                }
            }
            // A background image keeps a line above the header. It divides the
            // header from the search row above, so it keeps the 25% tint rather
            // than the fainter one of the lines above group headers.
            if(artwork_.enabled) line(RECT{bounds.left,bounds.top,bounds.right,std::min(bounds.bottom,bounds.top+1)});
            if(header_ghost_ && header_before_>=0) {
                int x=0; const int count=Header_GetItemCount(header_);
                if(header_before_<count) {
                    RECT item{}; Header_GetItemRect(header_,Header_OrderToIndex(header_,header_before_),&item); x=item.left;
                } else x=end;
                // The tab drag's insertion line: 2 scaled pixels in the
                // highlight color, kept inside the header at either end.
                x=std::clamp(x-scale(1),0,std::max(0,int(bounds.right)-scale(2)));
                RECT marker{x,0,x+scale(2),header_pixels_}; fill(draw->hdc,marker,pal.highlight);
            }
            return CDRF_DODEFAULT;
        }
        if (draw->dwDrawStage!=CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;
        int logical=static_cast<int>(draw->dwItemSpec);
        if (logical<0 || static_cast<size_t>(logical)>=visible_columns_.size()) return CDRF_SKIPDEFAULT;
        HDC dc=draw->hdc; int saved=SaveDC(dc); RECT r=draw->rc;
        fill(dc,r,pal.header); paint_artwork_surface(dc,header_,r);
        paint_header_label(dc,r,visible_columns_[logical]);
        RestoreDC(dc,saved); return CDRF_SKIPDEFAULT;
    }
    // Header items and the column drag image share this, so a dragged title
    // and its sort chevron match the header exactly; only the face differs.
    void paint_header_label(HDC dc,RECT r,int col) {
        const auto& pal=current_palette();
        SelectObject(dc,bold_font_); SetBkMode(dc,TRANSPARENT); SetTextColor(dc,pal.text);
        auto title=wide(columns_[col].title.c_str());
        r.left+=scale(6); r.right-=scale(6);
        const int alignment=headers_follow_alignment_?columns_[col].align:LVCFMT_CENTER;
        const UINT flags=alignment==LVCFMT_RIGHT?DT_RIGHT:alignment==LVCFMT_LEFT?DT_LEFT:DT_CENTER;
        const bool lock_mark=core_.show_column_lock_indicator && columns_[col].lock_width;
        const int dot_size=std::max(3,scale(3));
        const int mark_gap=lock_mark?std::max(2,scale(3)):0;
        const int mark_w=lock_mark?dot_size:0;
        RECT text_box=r;
        if(lock_mark && text_box.right-text_box.left>mark_w+mark_gap+scale(8)) text_box.right-=mark_w+mark_gap;
        SIZE measured{};
        if(!title.empty()) GetTextExtentPoint32W(dc,title.c_str(),int(title.size()),&measured);
        RECT label=text_box;
        DrawTextW(dc,title.c_str(),static_cast<int>(title.size()),&label,flags|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
        if(lock_mark && r.right-r.left>=mark_w) {
            const int drawn_w=std::min(int(measured.cx),std::max(0,int(text_box.right-text_box.left)));
            int text_right=text_box.left+drawn_w;
            if(alignment==LVCFMT_RIGHT) text_right=text_box.right;
            else if(alignment!=LVCFMT_LEFT) text_right=text_box.left+(int(text_box.right-text_box.left)+drawn_w)/2;
            const int mark_x=std::clamp(text_right+mark_gap,int(r.left),std::max(int(r.left),int(r.right)-mark_w));
            const auto dot=modern_playlist::rating_dot_icon(unsigned(dot_size),pal.muted,255);
            const int cy=(r.top+r.bottom-dot_size)/2;
            modern_playlist::draw_artwork_gdi(dc,*dot,mark_x,cy,dot_size,dot_size);
        }
        if (sort_column_==col) {
            // Smooth, one logical pixel thick (a fraction at fractional DPI),
            // in the button icons' color; its ink starts 3 scaled pixels down.
            const int cx=(r.left+r.right)/2, top=r.top+scale(3), radius=std::max(2,scale(3));
            const auto arrow=modern_playlist::chevron_icon(radius,std::max(1.0,dpi_*zoom_percent_/9600.0),sort_direction_<0,icon_color(pal.header));
            modern_playlist::draw_artwork_gdi(dc,*arrow,cx-int(arrow->width)/2,top-1,int(arrow->width),int(arrow->height));
        }
    }
    void format_cell(size_t row, const column& col, pfc::string_base& text) {
        if (col.ref=="Cover" || col.ref=="ArtistArt") return;
        if (col.ref=="Index") { text=std::to_string(rows_[row]+1).c_str(); return; }
        if (col.state) {
            if (row>=row_data_.size()) return;
            const auto& state=row_data_[row];
            if (state.playing) text=state.paused?"Paused":"Playing";
            if (!state.queue_positions.empty()) {
                if (text.length()) text << "; "; text << "Queue: ";
                text << utf8(modern_playlist::queue_position_text(state.queue_positions)).c_str();
            }
            return;
        }
        modern_playlist::column_format_hook hook(rows_[row],items_.get_count(),row<row_data_.size() && row_data_[row].playing);
        // The playlist API associates dynamic info with the playing occurrence,
        // including stream title changes and custom playback-related fields.
        if (!pending_ && active_ != pfc::infinite_size) {
            playlist_manager::get()->playlist_item_format_title(active_,rows_[row],
                &hook,text,col.script,nullptr,play_control::display_level_all);
        } else {
            // A queued structural refresh can leave row indices temporarily stale.
            items_[rows_[row]]->format_title(&hook,text,col.script,nullptr);
        }
    }
    void reveal_playing_track() {
        auto pm=playlist_manager::get();
        const auto playing=playing_playlist();
        // The host's active playlist is the selected tab, not necessarily the playing one.
        if (playing!=pfc::infinite_size && pm->get_active_playlist()!=playing) pm->set_active_playlist(playing);
        if (pending_ || active_!=pm->get_active_playlist()) refresh(false);
        manager_.reveal(active_==pfc::infinite_size?-1:int(active_)); InvalidateRect(tabs_,nullptr,FALSE); update_arrows();
        // Check the destination playlist's restored search before revealing its song.
        if (applied_query_.empty() && window_text(search_).empty()) show_now_playing(false);
        SetFocus(list_);
    }
    // Where the playing track is. While a track switch has no location yet,
    // the previous one stands, so the playing group's header highlight, its
    // auto-collapse, the State column's marker and the tab's speaker do not go
    // off and come back when the new track belongs to the same album or
    // playlist; JSPlaylist likewise ignores a stop that starts another track.
    bool playing_location(t_size& playlist,t_size& item) const {
        playlist=item=pfc::infinite_size;
        if(play_control::get()->is_playing() && playlist_manager::get()->get_playing_item_location(&playlist,&item)) {
            held_playlist_=playlist; held_item_=item; return true;
        }
        if(track_switch_!=track_switch::none && held_playlist_!=pfc::infinite_size) { playlist=held_playlist_; item=held_item_; return true; }
        held_playlist_=held_item_=playlist=item=pfc::infinite_size; return false;
    }
    t_size playing_playlist() const {
        t_size playlist=pfc::infinite_size, item=pfc::infinite_size;
        return playing_location(playlist,item)?playlist:pfc::infinite_size;
    }
    void draw_speaker(HDC dc,const RECT& rect,COLORREF color) {
        const int size=std::min({scale(16),int(rect.right-rect.left),int(rect.bottom-rect.top)});
        if(size<=0) return;
        if(!speaker_pixels_ || speaker_pixels_->width!=unsigned(size) || speaker_color_!=color) {
            speaker_pixels_=modern_playlist::speaker_icon(unsigned(size),color); speaker_color_=color;
        }
        modern_playlist::draw_artwork_gdi(dc,*speaker_pixels_,(rect.left+rect.right-size)/2,(rect.top+rect.bottom-size)/2,size,size);
    }
    void draw_lock(HDC dc,const RECT& rect,COLORREF color) {
        const int size=std::min({scale(16),int(rect.right-rect.left),int(rect.bottom-rect.top)});
        if(size<=0) return;
        if(!lock_pixels_ || lock_pixels_->width!=unsigned(size) || lock_color_!=color) {
            lock_pixels_=modern_playlist::lock_icon(unsigned(size),color); lock_color_=color;
        }
        modern_playlist::draw_artwork_gdi(dc,*lock_pixels_,(rect.left+rect.right-size)/2,(rect.top+rect.bottom-size)/2,size,size);
    }
    void draw_pin(HDC dc,const RECT& rect,COLORREF color) {
        const int size=std::min({scale(16),int(rect.right-rect.left),int(rect.bottom-rect.top)});
        if(size<=0) return;
        if(!pin_pixels_ || pin_pixels_->width!=unsigned(size) || pin_color_!=color) {
            pin_pixels_=modern_playlist::pin_icon(unsigned(size),color); pin_color_=color;
        }
        modern_playlist::draw_artwork_gdi(dc,*pin_pixels_,(rect.left+rect.right-size)/2,(rect.top+rect.bottom-size)/2,size,size);
    }
    void draw_close(HDC dc,const RECT& rect,COLORREF color) {
        const int size=std::min({scale(16),int(rect.right-rect.left),int(rect.bottom-rect.top)});
        if(size<=0) return;
        if(!close_pixels_ || close_pixels_->width!=unsigned(size) || close_color_!=color) {
            close_pixels_=modern_playlist::search_action_icon(unsigned(size),color,true,modern_playlist::glyph_weight(size));
            close_color_=color;
        }
        modern_playlist::draw_artwork_gdi(dc,*close_pixels_,(rect.left+rect.right-size)/2,(rect.top+rect.bottom-size)/2,size,size);
    }
    void repaint_playing_tab() {
        if(destroying_ || !tabs_) return;
        if(!pending_ && measured_playing_!=playing_playlist()) {
            measure_tabs(); layout();
            manager_.reveal(active_==pfc::infinite_size?-1:int(active_));
        }
        InvalidateRect(tabs_,nullptr,FALSE); update_arrows();
    }
    void on_playback_new_track(metadb_handle_ptr) override {
        // Natural advance has no stop, but its location can follow this callback too.
        track_switch_=track_switch::started;
        request_wallpaper(); invalidate_all();
        if(parent_watch_) parent_busy(3000); // The host may now show this track's art behind the panel.
        repaint_playing_tab();
        update_state();
        if (list_) modern_playlist::invalidate_playlist_row(list_,-1);
        // The playlist location can become available after this callback returns.
        if (hwnd_) PostMessageW(hwnd_,state_message,0,0);
    }
    void on_playback_stop(play_control::t_stop_reason reason) override {
        track_switch_=reason==play_control::stop_reason_starting_another?track_switch::stopped:track_switch::none;
        if(reason!=play_control::stop_reason_starting_another) {
            request_wallpaper();
            if(playing_group_>=0) { stopped_group_=playing_group_; post_dynamic_info_refresh(); }
        }
        if(parent_watch_) parent_busy(3000);
        invalidate_all(); repaint_playing_tab(); update_state();
        if (list_) modern_playlist::invalidate_playlist_row(list_,-1);
    }
    void on_playback_pause(bool) override { update_state(); }
    void on_playback_time(double) override {
        if(destroying_ || !list_ || pending_) return;
        t_size playlist=pfc::infinite_size, item=pfc::infinite_size;
        if(!playing_location(playlist,item) || playlist!=active_) return;
        const auto row=std::lower_bound(rows_.begin(),rows_.end(),item);
        if(row!=rows_.end() && *row==item) modern_playlist::invalidate_playlist_row(list_,static_cast<int>(row-rows_.begin()));
    }
    void post_dynamic_info_refresh() {
        if(destroying_ || !hwnd_ || dynamic_info_pending_) return;
        dynamic_info_pending_=true;
        PostMessageW(hwnd_,dynamic_info_message,0,0);
    }
    void on_playback_dynamic_info(const file_info&) override { post_dynamic_info_refresh(); }
    void on_playback_dynamic_info_track(const file_info&) override { post_dynamic_info_refresh(); }
    static LRESULT CALLBACK ghost_proc(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
        if (msg==WM_NCCREATE)
            SetWindowLongPtrW(wnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto* self=reinterpret_cast<playlist_view*>(GetWindowLongPtrW(wnd,GWLP_USERDATA));
        if (msg==WM_NCHITTEST) return HTTRANSPARENT;
        if (msg==WM_PAINT && self && wnd==self->drag_badge_) {
            PAINTSTRUCT ps{}; HDC dc=BeginPaint(wnd,&ps); self->paint_drag_badge(dc); EndPaint(wnd,&ps); return 0;
        }
        if (msg==WM_PAINT && self) {
            PAINTSTRUCT ps{}; HDC dc=BeginPaint(wnd,&ps); RECT r{}; GetClientRect(wnd,&r);
            const auto& pal=self->current_palette(); fill(dc,r,pal.header);
            SetBkMode(dc,TRANSPARENT); SetTextColor(dc,pal.text); SelectObject(dc,self->tabs_font_);
            const auto label=window_text(wnd);
            InflateRect(&r,-self->scale(6),0);
            self->draw_tab_text(dc,label,r,pal.text,true);
            EndPaint(wnd,&ps); return 0;
        }
        return DefWindowProcW(wnd,msg,wp,lp);
    }
    void move_drag_ghost(POINT pointer) {
        if (!drag_ghost_) return;
        RECT tab{}; if (!tab_rect(drag_tab_,&tab)) return;
        POINT screen{pointer.x-drag_grab_.x,pointer.y-drag_grab_.y};
        ClientToScreen(tabs_,&screen);
        SetWindowPos(drag_ghost_,HWND_TOPMOST,screen.x,screen.y,0,0,SWP_NOSIZE|SWP_NOACTIVATE);
    }
    // The tab drag image and the dragged track count (show_drag_badge()):
    // the window's text on the header color.
    static const wchar_t* ghost_class() {
        WNDCLASSW wc{}; wc.lpfnWndProc=ghost_proc; wc.hInstance=core_api::get_my_instance();
        wc.lpszClassName=L"foo_modernplaylist.dragghost"; wc.style=CS_DROPSHADOW;
        RegisterClassW(&wc); return wc.lpszClassName;
    }
    void start_drag_ghost(POINT pointer) {
        if (drag_ghost_ || drag_tab_<0) return;
        RECT tab{}; if (!tab_rect(drag_tab_,&tab)) return;
        const auto& label=tab_names_[drag_tab_];
        const int w=tab.right-tab.left, h=tab.bottom-tab.top;
        drag_ghost_=CreateWindowExW(WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST,
            ghost_class(),label.c_str(),WS_POPUP,0,0,w,h,hwnd_,nullptr,core_api::get_my_instance(),this);
        if (drag_ghost_) {
            if(core_.rounded_corners) {
                POINT screen{pointer.x-drag_grab_.x,pointer.y-drag_grab_.y};
                ClientToScreen(tabs_,&screen);
                const auto& pal=current_palette();
                modern_playlist::update_rounded_layered_window(drag_ghost_,screen.x,screen.y,w,h,true,
                    search_corner_radius(),pal.header,true,blend(pal.header,pal.text,22),255,
                    [&](HDC dc,RECT bounds) {
                        SetBkMode(dc,TRANSPARENT); SetTextColor(dc,pal.text); SelectObject(dc,tabs_font_);
                        InflateRect(&bounds,-scale(6),0);
                        draw_tab_text(dc,label,bounds,pal.text,true);
                    });
                ShowWindow(drag_ghost_,SW_SHOWNA);
            } else {
                // Opaque, like a dragged column header's image.
                SetLayeredWindowAttributes(drag_ghost_,0,255,LWA_ALPHA);
                move_drag_ghost(pointer);
                ShowWindow(drag_ghost_,SW_SHOWNA);
            }
        }
    }
    void cancel_tab_drag() {
        drag_tab_=-1; drag_tab_moved_=false; drag_before_=-1;
        KillTimer(hwnd_,5); stop_drag_ghost();
        if(GetCapture()==tabs_) ReleaseCapture();
        InvalidateRect(tabs_,nullptr,FALSE);
    }
    void stop_drag_ghost() {
        if (drag_ghost_) { DestroyWindow(drag_ghost_); drag_ghost_=nullptr; }
    }
    // Both hover and active sheets join the playlist, with no shadow.
    void draw_sheet_tab(HDC dc,const RECT& body,COLORREF color,unsigned opacity,bool artwork) {
        modern_playlist::sheet_tab_geometry shape;
        shape.width=body.right-body.left; shape.height=body.bottom-body.top;
        if(shape.width<=0 || shape.height<=0) return;
        shape.radius=scale(3); shape.attached_top=manager_bottom_;
        shape.flare=std::min(shape.radius,shape.height/2); // Same radius at the joined and free corners.
        const auto pixels=modern_playlist::sheet_tab_shape(shape,color,opacity);
        const int left=body.left-shape.margin();
        if(artwork) {
            if(const auto surface=background_surface()) {
                POINT origin{}; MapWindowPoints(tabs_,hwnd_,&origin,1);
                modern_playlist::sheet_tab_artwork(*pixels,*surface,origin.x+left,origin.y+body.top);
            }
        }
        modern_playlist::draw_artwork_gdi(dc,*pixels,left,body.top,int(pixels->width),int(pixels->height));
    }
    // Under the pointer, a tab's close button sits on a rounded square a little
    // larger than its ✕: 16px at 100%, with the tabs' 3px corners, a 16% tint
    // of the text, so it shows on hovered and active tabs and over images.
    void draw_close_hover(HDC dc,const RECT& icon) {
        const int side=std::min(scale(16),int(icon.bottom-icon.top));
        if(side<=0) return;
        const auto face=modern_playlist::rounded_square(unsigned(side),scale(3),current_palette().text);
        modern_playlist::draw_artwork_gdi(dc,*face,(icon.left+icon.right-side)/2,(icon.top+icon.bottom-side)/2,side,side,40);
    }
    void paint_tabs() {
        // Moving the rename box first lets this paint cover the area it left.
        position_rename();
        // Paint only indices from the current playlist generation.
        if(pending_) { PAINTSTRUCT ps{}; auto dc=BeginPaint(tabs_,&ps); RECT r{}; GetClientRect(tabs_,&r); fill(dc,r,tab_strip_color()); EndPaint(tabs_,&ps); return; }
        update_hover();
        const auto& pal = current_palette();
        PAINTSTRUCT ps{}; HDC paint=BeginPaint(tabs_,&ps); RECT bounds{}; GetClientRect(tabs_,&bounds);
        HDC buffer=CreateCompatibleDC(paint); HBITMAP bitmap=CreateCompatibleBitmap(paint,std::max(1L,bounds.right),std::max(1L,bounds.bottom));
        HGDIOBJ old_bitmap=nullptr;
        HDC dc=paint;
        if(buffer && bitmap) { old_bitmap=SelectObject(buffer,bitmap); dc=buffer; }
        int saved=SaveDC(dc); fill(dc,bounds,tab_strip_color()); const bool artwork=paint_artwork_surface(dc,tabs_,bounds);
        if(artwork) modern_playlist::tint_artwork_gdi(dc,bounds,pal.text,20);
        SetBkMode(dc,TRANSPARENT); SelectObject(dc,tabs_font_);
        const auto playing=playing_playlist();
        const int count=int(tab_names_.size());
        // Hover first, active last so adjacent flares never darken the active
        // sheet. Text is painted afterwards and remains above both contours.
        for(int pass=0;pass<2;++pass) for (int i=0;i<count;++i) {
            const bool active=size_t(i)==active_;
            if(active!=(pass==1) || (!active && i!=hovered_tab_)) continue;
            RECT r{}; tab_rect(i,&r); r.bottom=std::min(r.bottom,bounds.bottom);
            if (r.right <= -scale(8) || r.left >= bounds.right+scale(8)) continue;
            const RECT body=tab_content_rect(r);
            if(artwork) draw_sheet_tab(dc,body,pal.row,active?255:128,true);
            else draw_sheet_tab(dc,body,active?active_tab_color():hover_background(),255,false);
        }
        const int stroke=std::max(1,scale(1));
        for (int i=0;i<count;++i) {
            // Separators end where a sheet begins, including after the last tab.
            if(!core_.tab_separators || size_t(i)==active_ || i==hovered_tab_ || size_t(i+1)==active_ || i+1==hovered_tab_) continue;
            RECT r{}; tab_rect(i,&r); r.bottom=std::min(r.bottom,bounds.bottom);
            if (r.right <= 0 || r.right-stroke >= bounds.right) continue;
            const RECT content=tab_content_rect(r);
            const int inset=std::max(1,int(content.bottom-content.top)/4);
            RECT separator{r.right-stroke,content.top+inset,r.right,content.bottom-inset};
            // Over an image, a translucent tint of the text, so it shows through.
            if(separator.bottom>separator.top) {
                if(artwork) modern_playlist::tint_artwork_gdi(dc,separator,pal.text,64); else fill(dc,separator,pal.divider);
            }
        }
        for (int i=0;i<count;++i) {
            RECT r{}; tab_rect(i,&r); r.bottom=std::min(r.bottom,bounds.bottom);
            if (r.right <= 0 || r.left >= bounds.right) continue;
            const bool active=size_t(i)==active_;
            const RECT content=tab_content_rect(r);
            const int icons=tab_icon_count(i,playing);
            RECT label=tab_label_rect(content,icons);
            const auto& title=tab_names_[i];
            const auto accent=core_.tab_custom_highlight?COLORREF(core_.tab_highlight_color):pal.highlight;
            const bool highlight_text=core_.tab_highlight_text && (active || static_cast<t_size>(i)==playing);
            draw_tab_text(dc,title,label,highlight_text?accent:pal.text);
            if((active && core_.tab_underline) || i==drop_tab_) {
                // Underline the name and the icons after it, so a lock,
                // speaker or close button does not leave the accent short.
                const LONG right=icons?tab_icon_rect(content).right:std::min(label.right,LONG(label.left+tab_text_width(dc,title)));
                const LONG underline_y=std::max(content.top,content.bottom-scale(3));
                RECT line{label.left,underline_y,right,std::min(content.bottom,underline_y+icon_stroke())};
                if(line.right>line.left && line.bottom>line.top) fill(dc,line,accent);
            }
            // Icons share the name's vertical centre and match the playlist icons' intensity.
            const COLORREF tab_face=active?active_tab_color():i==hovered_tab_?hover_background():tab_strip_color();
            const COLORREF tab_ink=icon_color(tab_face);
            const COLORREF speaker_ink=core_.tab_highlight_text?blend(tab_face,accent,65):tab_ink;
            int slot=0;
            if(static_cast<t_size>(i)==playing) draw_speaker(dc,tab_icon_rect(content,slot++),speaker_ink);
            else if(tab_has_close(i,playing)) {
                RECT icon=tab_icon_rect(content,slot++);
                const bool hovered=i==hovered_tab_ && hovered_close_;
                if(hovered) draw_close_hover(dc,icon);
                draw_close(dc,icon,pal.muted);
            }
            if(modern_playlist::user_locked(i)) draw_lock(dc,tab_icon_rect(content,slot),tab_ink);
        }
        if(rename_edit_ && !IsRectEmpty(&rename_frame_)) {
            // The rename box's field and focus frame, around the edit itself.
            fill(dc,rename_frame_,pal.search_bg);
            SetDCBrushColor(dc,core_.tab_custom_highlight?COLORREF(core_.tab_highlight_color):pal.highlight);
            FrameRect(dc,&rename_frame_,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        }
        if(drag_tab_moved_ && drag_before_>=0) {
            int x=manager_.left(drag_before_); x=std::clamp(x,0,std::max(0,manager_.viewport-scale(2)));
            RECT marker{x,0,x+scale(2),tab_pixels_}; fill(dc,marker,pal.highlight);
        }
        RestoreDC(dc,saved);
        if(dc==buffer) { BitBlt(paint,0,0,bounds.right,bounds.bottom,buffer,0,0,SRCCOPY); SelectObject(buffer,old_bitmap); }
        if(bitmap) DeleteObject(bitmap); if(buffer) DeleteDC(buffer);
        EndPaint(tabs_,&ps);
        update_arrows();
    }
    void schedule() { search_reveal_=pfc::infinite_size; ++content_epoch_; if (hwnd_ && !destroying_ && !pending_) { pending_ = true; modern_playlist::suspend_playlist_input(list_,true); PostMessageW(hwnd_,refresh_message,0,0); } }
    void refresh(bool reveal_playing=true) {
        if (destroying_ || !list_) return;
        pending_ = false;
        auto pm = playlist_manager::get(); auto next = pm->get_active_playlist();
        queries_.resize(pm->get_playlist_count());
        const bool switched = next != active_;
        if(switched) remember_list_position(); // The rows still show the previous playlist.
        if(switched) hide_status_notice();
        if(switched) clear_paste_notice(false);
        active_ = next;
        if(switched) {
            cancel_header_drag();
            sort_column_=-1; sort_direction_=1;
            InvalidateRect(header_,nullptr,FALSE);
            collapsed_.clear(); clear_incremental(); search_reveal_=pfc::infinite_size;
        }
        bool group_sort_needed=false;
        if(grouping_.enabled && grouping_.playlist_filter && (switched || apply_filter_next_) && active_<pm->get_playlist_count()) {
            pfc::string8 name; pm->playlist_get_name(active_,name);
            if(modern_playlist::apply_playlist_filter(grouping_,name.c_str(),group_base_pattern_,group_list_order(grouping_.patterns))) {
                collapsed_.clear(); compile_columns(); group_sort_needed=true;
            }
        } else if(!grouping_.enabled || !grouping_.playlist_filter) {
            grouping_.filter_matched=false;
        }
        apply_filter_next_=false;
        const bool want_grouped_cols=grouping_.active();
        if(columns_view_grouped_!=want_grouped_cols) {
            cancel_header_drag();
            switch_column_view(want_grouped_cols);
            make_columns();
        } else if(columns_artwork_in_header_!=(grouping_.active() && grouping_.artwork_in_header)) {
            cancel_header_drag(); capture_columns(); make_columns();
        }
        apply_row_height();
        rebuilding_ = true;
        // Track metadata and selection updates must not recreate the tab strip.
        // Rebuilding resets its scroll position and exposes intermediate paints.
        if(tabs_dirty_) {
            tab_names_.clear(); tab_text_.clear();
            for(t_size i=0;i<pm->get_playlist_count();++i) { pfc::string8 name; pm->playlist_get_name(i,name); tab_names_.push_back(wide(name.c_str())); }
            tabs_dirty_=false;
        }
        measure_tabs();
        InvalidateRect(tabs_,nullptr,FALSE);
        if (switched) {
            if (!search_settings_.scope) {
                KillTimer(hwnd_,search_timer);
                SetWindowTextW(search_,active_ < queries_.size() ? queries_[active_].c_str() : L"");
                apply_search_edit_colors();
                applied_query_=window_text(search_);
            } else {
                const bool is_library_search = active_ < pm->get_playlist_count() &&
                    active_ == pm->find_playlist("Media Library Search");
                if (!is_library_search) {
                    KillTimer(hwnd_,search_timer);
                    cancel_search_history();
                    if (GetWindowTextLengthW(search_) > 0) {
                        SetWindowTextW(search_,L"");
                        apply_search_edit_colors();
                    }
                    applied_query_.clear();
                    highlight_terms_.clear();
                    library_search_match_count_.reset();
                }
            }
        }
        if (switched) modern_playlist::reset_playlist_scroll(list_);
        rows_.clear(); items_.remove_all();
        std::wstring error;
        if (active_ < pm->get_playlist_count()) {
            pm->playlist_get_all_items(active_,items_);
            if(search_settings_.scope || applied_query_.empty()) {
                for(t_size i=0;i<items_.get_count();++i) rows_.push_back(i);
            } else try {
                const auto matches=search_items(items_,applied_query_);
                for(t_size i=0;i<matches.size();++i) if(matches[i]) rows_.push_back(i);
            } catch(const std::exception& e) { error=wide(e.what()); }
        }
        filtered_rows_=rows_;
        std::wstring banner_notice;
        if(!error.empty()) {
            if(search_settings_.visible) {
                search_match_count_text_=error;
                search_status_is_error_=true;
            } else {
                search_match_count_text_.clear();
                search_status_is_error_=false;
                banner_notice=L"Search: "+error;
            }
        } else {
            search_status_is_error_=false;
            std::wstring next_count;
            if(!applied_query_.empty()) {
                if(!search_settings_.scope) {
                    next_count=modern_playlist::format_search_match_count(filtered_rows_.size());
                } else if(active_<pm->get_playlist_count() && active_==pm->find_playlist("Media Library Search") &&
                          library_search_match_count_.has_value()) {
                    next_count=modern_playlist::format_search_match_count(*library_search_match_count_);
                }
            }
            search_match_count_text_=std::move(next_count);
        }
        update_manager_status();
        build_rows();
        shown_playlist_.reset();
        if(active_<pm->get_playlist_count()) shown_playlist_=guid_words(playlist_manager_v5::get()->playlist_get_guid(active_));
        SendMessageW(list_,WM_SETREDRAW,FALSE,0);
        ListView_SetItemCountEx(list_,static_cast<int>(rows_.size()),LVSICF_NOSCROLL);
        modern_playlist::set_playlist_groups(list_,groups_);
        ListView_SetItemState(list_,-1,0,LVIS_SELECTED | LVIS_FOCUSED);
        if (active_ < pm->get_playlist_count()) {
            bit_array_bittable selected(items_.get_count()); pm->playlist_get_selection_mask(active_,selected);
            auto focus = pm->playlist_get_focus_item(active_);
            for (size_t i=0;i<rows_.size();++i) ListView_SetItemState(list_,static_cast<int>(i),
                (selected[rows_[i]] ? LVIS_SELECTED : 0) | (focus == rows_[i] ? LVIS_FOCUSED : 0),LVIS_SELECTED | LVIS_FOCUSED);
        }

        SendMessageW(list_,WM_SETREDRAW,TRUE,0); InvalidateRect(list_,nullptr,TRUE);
        highlight_terms_=error.empty()?box_highlights():std::vector<std::wstring>{};
        update_search_visuals();
        update_grouping_controls();
        notice(banner_notice);
        layout();
        const bool center_target_matches=center_active_tab_ &&
            (!center_active_tab_guid_ ||
             (active_<pm->get_playlist_count() &&
              playlist_manager_v5::get()->playlist_get_guid(active_)==*center_active_tab_guid_));
        const bool center_tab=center_target_matches;
        if(switched || center_target_matches) {
            center_active_tab_=false;
            center_active_tab_guid_.reset();
        }
        if(switched || center_tab) {
            if(switched) NotifyWinEvent(EVENT_OBJECT_SELECTION,tabs_,OBJID_CLIENT,active_==pfc::infinite_size?CHILDID_SELF:LONG(active_+1));
            manager_.reveal(active_==pfc::infinite_size?-1:int(active_),center_tab);
            InvalidateRect(tabs_,nullptr,FALSE); update_arrows();
        }
        if(tab_list_popup_ && IsWindow(tab_list_popup_) && !tab_list_reordering_) {
            if(tab_names_.empty()) close_tab_list_popup();
            else { load_tab_list_items(true); layout_tab_list_popup(false); }
        }
        // A playlist shown before returns to its place, which then also wins
        // over revealing the playing track; ◎ still reveals it.
        bool returned=false;
        if(view_restore_) { const auto view=*view_restore_; view_restore_.reset(); restore_view_position(view); }
        else if(switched) returned=return_to_list_position();
        EnableWindow(search_,TRUE); rebuilding_ = false;
        modern_playlist::suspend_playlist_input(list_,false);
        update_state();
        if (switched && reveal_playing && !returned) show_now_playing(false);
        if(group_sort_needed && grouping_.active()) apply_group_sort();
    }
    void update_search_controls() {
        update_grouping_controls();
        // Combo boxes paint their native face directly while handling these
        // messages, so send them only for real changes (Apply calls this too).
        auto select_index=[](HWND control,unsigned index) {
            if(SendMessageW(control,CB_GETCURSEL,0,0)!=LRESULT(index)) SendMessageW(control,CB_SETCURSEL,index,0);
        };
        select_index(search_field_,search_settings_.field); select_index(search_scope_,search_settings_.scope);
        for(auto control:{search_field_,search_scope_}) {
            if(SendMessageW(control,CB_GETITEMHEIGHT,WPARAM(-1),0)!=text_pixels_) SendMessageW(control,CB_SETITEMHEIGHT,WPARAM(-1),text_pixels_);
            if(SendMessageW(control,CB_GETITEMHEIGHT,0,0)!=text_pixels_+scale(6)) SendMessageW(control,CB_SETITEMHEIGHT,0,text_pixels_+scale(6));
        }
        for(auto popup:{search_field_list_,search_scope_list_}) if(popup) {
            search_selector_dwm_rounded_=apply_popup_rounded_corners(popup,core_.rounded_corners,
                blend(search_popup_color(),current_palette().text,24),search_corner_radius());
        }
        if(search_themed_) return;
        search_themed_=true;
        // Native input/accessibility, with one painting path for every state.
        for(auto control:{search_field_,search_scope_}) SetWindowTheme(control,L"",L"");
        for(auto popup:{search_field_list_,search_scope_list_}) if(popup) {
            SetWindowTheme(popup,L"",L"");
            SetWindowLongPtrW(popup,GWL_EXSTYLE,GetWindowLongPtrW(popup,GWL_EXSTYLE)&~(WS_EX_CLIENTEDGE|WS_EX_STATICEDGE));
            SetWindowLongPtrW(popup,GWL_STYLE,GetWindowLongPtrW(popup,GWL_STYLE)|WS_BORDER);
            SetWindowPos(popup,nullptr,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE|SWP_FRAMECHANGED);
            search_selector_dwm_rounded_=apply_popup_rounded_corners(popup,core_.rounded_corners,
                blend(search_popup_color(),current_palette().text,24),search_corner_radius());
        }
    }
    std::vector<std::wstring> box_highlights() const {
        if(search_settings_.field && !modern_playlist::is_query_syntax_expression(applied_query_))
            return applied_query_.empty()?std::vector<std::wstring>{}:std::vector<std::wstring>{applied_query_};
        return modern_playlist::literal_search_terms(applied_query_);
    }
    void update_search_action() {
        if(!search_action_) return;
        // Setting a button's text erases and repaints it at once; skip no-ops.
        const wchar_t* label=GetWindowTextLengthW(search_)?L"Clear search":L"Search history";
        if(window_text(search_action_)!=label) SetWindowTextW(search_action_,label);
        InvalidateRect(search_action_,nullptr,FALSE);
    }
    void cancel_search_history() {
        pending_history_query_.clear();
        if(hwnd_) KillTimer(hwnd_,search_history_timer);
    }
    void schedule_search_history(const std::wstring& query) {
        if(destroying_ || !hwnd_ || query.empty()) { cancel_search_history(); return; }
        pending_history_query_=query;
        SetTimer(hwnd_,search_history_timer,modern_playlist::search_history_delay_ms,nullptr);
    }
    void record_applied_search_history(const std::wstring& query) {
        auto items=modern_playlist::deserialize_search_history(cfg_search_history.get().c_str());
        if(modern_playlist::record_search_history(items,utf8(query)))
            cfg_search_history=modern_playlist::serialize_search_history(items).c_str();
    }
    void close_search_field_subpopup() {
        search_field_subhover_=-1;
        search_field_subtracking_=false;
        search_field_sub_dwm_rounded_=false;
        if(search_field_subpopup_) {
            HWND sub=search_field_subpopup_;
            search_field_subpopup_=nullptr;
            if(IsWindow(sub)) DestroyWindow(sub);
        }
    }
    void close_search_history_popup() {
        const bool was_open=search_history_popup_!=nullptr || search_history_open_;
        close_search_field_subpopup();
        search_history_open_=false;
        search_history_compact_=false;
        search_history_dwm_rounded_=false;
        search_history_hover_=-1;
        search_history_hover_close_=false;
        search_history_tracking_=false;
        if(was_open) search_history_closed_tick_=GetTickCount64();
        if(search_history_popup_) {
            HWND popup=search_history_popup_;
            search_history_popup_=nullptr;
            if(IsWindow(popup)) DestroyWindow(popup);
        }
        if(search_action_ && IsWindow(search_action_)) InvalidateRect(search_action_,nullptr,FALSE);
    }
    void close_open_search_popups() {
        if(destroying_) return;
        if(search_history_popup_ || search_history_open_) close_search_history_popup();
        for(HWND sel:{search_field_,search_scope_}) {
            if(sel && IsWindow(sel) && SendMessageW(sel,CB_GETDROPPEDSTATE,0,0)) {
                const HWND list_wnd=sel==search_field_?search_field_list_:search_scope_list_;
                const HWND cap=GetCapture();
                if(cap && (cap==sel || cap==list_wnd)) ReleaseCapture();
                SendMessageW(sel,CB_SHOWDROPDOWN,FALSE,0);
            }
        }
    }
    bool handle_search_selector_dismiss(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
        if(destroying_) return false;
        // Filter dismissal messages BEFORE querying CB_GETDROPPEDSTATE: calling
        // SendMessageW(selector, CB_GETDROPPEDSTATE, ...) unconditionally from
        // child_proc re-enters child_proc on CB_GETDROPPEDSTATE and overflows the stack.
        const bool is_dismiss_msg=(msg==WM_ACTIVATEAPP && !wp) ||
            msg==WM_RBUTTONDOWN || msg==WM_NCRBUTTONDOWN || msg==WM_RBUTTONUP ||
            msg==WM_MBUTTONDOWN || msg==WM_NCMBUTTONDOWN || msg==WM_CONTEXTMENU;
        if(!is_dismiss_msg) return false;
        const bool is_list=(wnd==search_field_list_ || wnd==search_scope_list_);
        const bool is_combo=(wnd==search_field_ || wnd==search_scope_);
        if(!is_list && !is_combo) return false;
        const HWND selector=(wnd==search_field_list_ || wnd==search_field_)?search_field_:search_scope_;
        if(is_combo && (!selector || !SendMessageW(selector,CB_GETDROPPEDSTATE,0,0))) return false;
        if(msg==WM_ACTIVATEAPP && !wp) {
            close_open_search_popups();
            return false;
        }
        if(msg==WM_RBUTTONDOWN || msg==WM_NCRBUTTONDOWN) {
            const HWND list_wnd=selector==search_field_?search_field_list_:search_scope_list_;
            POINT screen_pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
            if(msg==WM_RBUTTONDOWN) ClientToScreen(wnd,&screen_pt);
            RECT list_rc{};
            const bool outside=!list_wnd || !GetWindowRect(list_wnd,&list_rc) || !PtInRect(&list_rc,screen_pt);
            close_open_search_popups();
            if(outside) {
                HWND target=WindowFromPoint(screen_pt);
                if(target && IsWindow(target) && IsWindowEnabled(target) &&
                   GetWindowThreadProcessId(target,nullptr)==GetCurrentThreadId() &&
                   target!=wnd && target!=selector &&
                   target!=search_field_ && target!=search_scope_ &&
                   target!=search_field_list_ && target!=search_scope_list_) {
                    if(SendMessageW(target,WM_NCHITTEST,0,MAKELPARAM(screen_pt.x,screen_pt.y))==HTCLIENT) {
                        POINT client_pt=screen_pt;
                        ScreenToClient(target,&client_pt);
                        SendMessageW(target,WM_RBUTTONDOWN,wp,MAKELPARAM(client_pt.x,client_pt.y));
                    }
                }
            }
            return true;
        }
        if(msg==WM_RBUTTONUP || msg==WM_MBUTTONDOWN || msg==WM_NCMBUTTONDOWN || msg==WM_CONTEXTMENU) {
            close_open_search_popups();
            return true;
        }
        return false;
    }
    enum class search_popup_kind { scope, field_submenu, help, history, clear_history };
    struct search_history_row_rect {
        RECT row{};
        RECT close{};
        search_popup_kind kind=search_popup_kind::help;
        bool enabled=true;
        bool checked=false;
        unsigned value=0;
        std::wstring label;
    };
    struct search_history_metrics {
        int width=0, height=0, pad_x=0, pad_y=0, row_h=0, sep_h=0, close_w=0, check_w=0;
        std::vector<search_history_row_rect> rows;
        std::vector<int> separators;
    };
    search_history_metrics measure_search_history_popup(const RECT& work) const {
        search_history_metrics m{};
        m.pad_x=scale(12);
        m.pad_y=scale(4);
        m.row_h=std::max(scale(26),search_line_pixels_+scale(8));
        m.sep_h=std::max(5,scale(9));
        m.close_w=std::max(scale(16),std::min(scale(18),m.row_h-scale(8)));
        m.check_w=search_history_compact_?scale(16):0;
        const int max_w=std::max(scale(200),std::min(int(work.right-work.left)-scale(16),scale(420)));
        const unsigned cur_field=std::min<unsigned>(search_settings_.field,modern_playlist::search_field_count-1);
        const std::wstring field_label=std::wstring(L"Search field (")+modern_playlist::search_fields[cur_field].label+L")";
        int content_w=scale(200);
        if(HDC dc=GetDC(hwnd_)) {
            auto old=SelectObject(dc,default_font_);
            auto text_w=[&](const std::wstring& s) {
                SIZE sz{};
                if(!s.empty()) GetTextExtentPoint32W(dc,s.c_str(),int(s.size()),&sz);
                return int(sz.cx);
            };
            const int left_pad=m.pad_x+m.check_w;
            if(search_history_compact_) {
                for(unsigned i=0;i<2;++i)
                    content_w=std::max(content_w,left_pad+text_w(modern_playlist::search_scopes[i])+m.pad_x);
                content_w=std::max(content_w,left_pad+text_w(field_label)+scale(20)+m.pad_x);
            }
            content_w=std::max(content_w,left_pad+text_w(L"Query syntax help")+m.pad_x);
            content_w=std::max(content_w,left_pad+text_w(L"Clear history")+m.pad_x);
            for(size_t i=0;i<search_history_items_.size() && i<modern_playlist::max_search_history;++i) {
                const auto label=wide(search_history_items_[i].c_str());
                content_w=std::max(content_w,left_pad+text_w(label)+scale(8)+m.close_w+scale(6));
            }
            SelectObject(dc,old);
            ReleaseDC(hwnd_,dc);
        }
        m.width=std::clamp(content_w,scale(200),max_w);
        int y=1+m.pad_y;
        const int left=1, right=m.width-1;
        if(search_history_compact_) {
            const unsigned cur_scope=std::min<unsigned>(search_settings_.scope,1U);
            for(unsigned i=0;i<2;++i) {
                m.rows.push_back({{left,y,right,y+m.row_h},{},search_popup_kind::scope,true,cur_scope==i,i,modern_playlist::search_scopes[i]});
                y+=m.row_h;
            }
            m.separators.push_back(y+m.sep_h/2);
            y+=m.sep_h;
            m.rows.push_back({{left,y,right,y+m.row_h},{},search_popup_kind::field_submenu,true,false,0,field_label});
            y+=m.row_h;
            m.separators.push_back(y+m.sep_h/2);
            y+=m.sep_h;
        }
        m.rows.push_back({{left,y,right,y+m.row_h},{},search_popup_kind::help,true,false,0,L"Query syntax help"});
        y+=m.row_h;
        m.separators.push_back(y+m.sep_h/2);
        y+=m.sep_h;
        if(!search_history_items_.empty()) {
            for(size_t i=0;i<search_history_items_.size() && i<modern_playlist::max_search_history;++i) {
                RECT r{left,y,right,y+m.row_h};
                const int close_top=y+(m.row_h-m.close_w)/2;
                RECT close_r{right-scale(6)-m.close_w,close_top,right-scale(6),close_top+m.close_w};
                m.rows.push_back({r,close_r,search_popup_kind::history,true,false,unsigned(i),wide(search_history_items_[i].c_str())});
                y+=m.row_h;
            }
            m.separators.push_back(y+m.sep_h/2);
            y+=m.sep_h;
        }
        m.rows.push_back({{left,y,right,y+m.row_h},{},search_popup_kind::clear_history,!search_history_items_.empty(),false,0,L"Clear history"});
        y+=m.row_h+m.pad_y+1;
        m.height=std::min(int(work.bottom-work.top),y);
        return m;
    }
    void layout_search_history_popup(bool show) {
        if(!search_history_popup_ || !IsWindow(search_history_popup_)) return;
        RECT anchor=search_edit_face_;
        if(IsRectEmpty(&anchor)) GetWindowRect(search_action_,&anchor);
        else MapWindowPoints(hwnd_,nullptr,reinterpret_cast<POINT*>(&anchor),2);
        MONITORINFO monitor{sizeof(monitor)};
        RECT work{0,0,GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN)};
        if(GetMonitorInfoW(MonitorFromRect(&anchor,MONITOR_DEFAULTTONEAREST),&monitor)) work=monitor.rcWork;
        const auto m=measure_search_history_popup(work);
        const int gap=scale(2);
        const int x=std::clamp(int(anchor.left),int(work.left),std::max(int(work.left),int(work.right)-m.width));
        const int y=int(anchor.bottom)+gap+m.height<=int(work.bottom)
            ? int(anchor.bottom)+gap
            : std::max(int(work.top),int(anchor.top)-gap-m.height);
        SetWindowPos(search_history_popup_,HWND_TOPMOST,x,y,m.width,m.height,
            (show?SWP_SHOWWINDOW:SWP_NOACTIVATE));
        const auto& pal=current_palette();
        search_history_dwm_rounded_=apply_popup_rounded_corners(search_history_popup_,core_.rounded_corners,
            blend(pal.row,pal.text,40),search_corner_radius());
        InvalidateRect(search_history_popup_,nullptr,FALSE);
    }
    void draw_popup_rounded_border_if_needed(HDC dc,const RECT& bounds,bool dwm_rounded,COLORREF border_col) const {
        if(core_.rounded_corners) {
            if(!dwm_rounded) {
                const int d=std::max(4,2*search_corner_radius());
                HPEN pen=CreatePen(PS_SOLID,1,border_col);
                auto old_pen=SelectObject(dc,pen);
                auto old_brush=SelectObject(dc,GetStockObject(NULL_BRUSH));
                RoundRect(dc,bounds.left,bounds.top,bounds.right,bounds.bottom,d,d);
                SelectObject(dc,old_brush); SelectObject(dc,old_pen);
                DeleteObject(pen);
            }
        } else {
            SetDCBrushColor(dc,border_col);
            FrameRect(dc,&bounds,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        }
    }
    void draw_popup_row_hover(HDC dc,const RECT& row,COLORREF ink,unsigned alpha) const {
        if(core_.rounded_corners) {
            RECT pill=row;
            const int ix=scale(4), iy=std::max(1,scale(1));
            if(pill.right-pill.left>2*ix) { pill.left+=ix; pill.right-=ix; }
            if(pill.bottom-pill.top>2*iy) { pill.top+=iy; pill.bottom-=iy; }
            modern_playlist::fill_rounded_rect_gdi(dc,pill,button_corner_radius(),ink,alpha);
        } else {
            modern_playlist::tint_artwork_gdi(dc,row,ink,alpha);
        }
    }
    void draw_popup_radio_dot(HDC dc,const RECT& row,int pad_x,int check_w,COLORREF ink) const {
        const int dot=std::max(4,scale(5));
        const int cx=row.left+pad_x+check_w/2-scale(2);
        const int cy=(row.top+row.bottom)/2;
        RECT r{cx-dot/2,cy-dot/2,cx-dot/2+dot,cy-dot/2+dot};
        modern_playlist::fill_rounded_rect_gdi(dc,r,double(dot)/2.0,ink,255);
    }
    void paint_search_history_popup() {
        if(!search_history_popup_) return;
        PAINTSTRUCT ps{}; HDC paint=BeginPaint(search_history_popup_,&ps);
        RECT bounds{}; GetClientRect(search_history_popup_,&bounds);
        HDC memory=CreateCompatibleDC(paint);
        HBITMAP bitmap=CreateCompatibleBitmap(paint,std::max(1L,bounds.right),std::max(1L,bounds.bottom));
        HGDIOBJ old_bitmap=nullptr; HDC dc=paint;
        if(memory && bitmap) { old_bitmap=SelectObject(memory,bitmap); dc=memory; }
        const int saved=SaveDC(dc);
        const auto& pal=current_palette();
        fill(dc,bounds,pal.row);
        draw_popup_rounded_border_if_needed(dc,bounds,search_history_dwm_rounded_,blend(pal.row,pal.text,40));
        RECT work{0,0,bounds.right+scale(64),bounds.bottom+scale(64)};
        MONITORINFO monitor{sizeof(monitor)};
        if(GetMonitorInfoW(MonitorFromWindow(search_history_popup_,MONITOR_DEFAULTTONEAREST),&monitor)) work=monitor.rcWork;
        const auto m=measure_search_history_popup(work);
        const COLORREF sep_color=blend(pal.row,pal.text,28);
        for(int sy:m.separators) {
            RECT sep{1+scale(6),sy,bounds.right-1-scale(6),sy+1};
            fill(dc,sep,sep_color);
        }
        SetBkMode(dc,TRANSPARENT);
        SelectObject(dc,default_font_);
        const int close_icon_sz=std::max(8,std::min(scale(14),m.close_w-scale(4)));
        const auto close_icon=modern_playlist::search_action_icon(unsigned(close_icon_sz),pal.muted,true,modern_playlist::glyph_weight(close_icon_sz));
        for(size_t i=0;i<m.rows.size();++i) {
            const auto& row=m.rows[i];
            const bool hovered=(int(i)==search_history_hover_ && row.enabled) ||
                (row.kind==search_popup_kind::field_submenu && search_field_subpopup_!=nullptr);
            if(hovered) draw_popup_row_hover(dc,row.row,pal.text,18);
            if(row.checked && m.check_w>0) draw_popup_radio_dot(dc,row.row,m.pad_x,m.check_w,pal.text);
            RECT text_r=row.row;
            text_r.left+=m.pad_x+m.check_w;
            text_r.right-=row.kind==search_popup_kind::history?(m.close_w+scale(12)):
                row.kind==search_popup_kind::field_submenu?(scale(16)+m.pad_x):m.pad_x;
            SetTextColor(dc,row.enabled?pal.text:pal.muted);
            DrawTextW(dc,row.label.c_str(),int(row.label.size()),&text_r,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX|DT_END_ELLIPSIS);
            if(row.kind==search_popup_kind::field_submenu) {
                const int chev_r=std::max(2,scale(3));
                const int cx=row.row.right-m.pad_x-chev_r;
                const int cy=(row.row.top+row.row.bottom)/2;
                modern_playlist::draw_smooth_chevron(dc,cx,cy,chev_r,control_icon_weight(),true,pal.muted,true);
            }
            if(row.kind==search_popup_kind::history && int(i)==search_history_hover_ && row.enabled) {
                if(search_history_hover_close_) {
                    if(core_.rounded_corners) {
                        const double cr=std::max(2.0,double(button_corner_radius())-1.0);
                        modern_playlist::fill_rounded_rect_gdi(dc,row.close,cr,pal.text,32);
                    } else {
                        modern_playlist::tint_artwork_gdi(dc,row.close,pal.text,28);
                    }
                }
                if(close_icon) modern_playlist::draw_artwork_gdi(dc,*close_icon,
                    (row.close.left+row.close.right-close_icon_sz)/2,
                    (row.close.top+row.close.bottom-close_icon_sz)/2,
                    close_icon_sz,close_icon_sz);
            }
        }
        RestoreDC(dc,saved);
        if(dc==memory) { BitBlt(paint,0,0,bounds.right,bounds.bottom,memory,0,0,SRCCOPY); SelectObject(memory,old_bitmap); }
        if(bitmap) DeleteObject(bitmap);
        if(memory) DeleteDC(memory);
        EndPaint(search_history_popup_,&ps);
    }
    struct search_field_submetrics {
        int width=0, height=0, pad_x=0, pad_y=0, row_h=0, check_w=0;
        std::vector<RECT> rows;
    };
    search_field_submetrics measure_search_field_subpopup() const {
        search_field_submetrics m{};
        m.pad_x=scale(12); m.pad_y=scale(4);
        m.row_h=std::max(scale(26),search_line_pixels_+scale(8));
        m.check_w=scale(16);
        int content_w=scale(140);
        if(HDC dc=GetDC(hwnd_)) {
            auto old=SelectObject(dc,default_font_);
            for(unsigned i=0;i<modern_playlist::search_field_count;++i) {
                SIZE sz{};
                const wchar_t* s=modern_playlist::search_fields[i].label;
                GetTextExtentPoint32W(dc,s,lstrlenW(s),&sz);
                content_w=std::max(content_w,m.pad_x+m.check_w+int(sz.cx)+m.pad_x);
            }
            SelectObject(dc,old); ReleaseDC(hwnd_,dc);
        }
        m.width=std::clamp(content_w,scale(140),scale(260));
        int y=1+m.pad_y;
        for(unsigned i=0;i<modern_playlist::search_field_count;++i) {
            m.rows.push_back({1,y,m.width-1,y+m.row_h});
            y+=m.row_h;
        }
        m.height=y+m.pad_y+1;
        return m;
    }
    void paint_search_field_subpopup() {
        if(!search_field_subpopup_) return;
        PAINTSTRUCT ps{}; HDC paint=BeginPaint(search_field_subpopup_,&ps);
        RECT bounds{}; GetClientRect(search_field_subpopup_,&bounds);
        HDC memory=CreateCompatibleDC(paint);
        HBITMAP bitmap=CreateCompatibleBitmap(paint,std::max(1L,bounds.right),std::max(1L,bounds.bottom));
        HGDIOBJ old_bitmap=nullptr; HDC dc=paint;
        if(memory && bitmap) { old_bitmap=SelectObject(memory,bitmap); dc=memory; }
        const int saved=SaveDC(dc);
        const auto& pal=current_palette();
        fill(dc,bounds,pal.row);
        draw_popup_rounded_border_if_needed(dc,bounds,search_field_sub_dwm_rounded_,blend(pal.row,pal.text,40));
        const auto m=measure_search_field_subpopup();
        SetBkMode(dc,TRANSPARENT); SelectObject(dc,default_font_); SetTextColor(dc,pal.text);
        const unsigned cur_field=std::min<unsigned>(search_settings_.field,modern_playlist::search_field_count-1);
        for(unsigned i=0;i<modern_playlist::search_field_count && i<m.rows.size();++i) {
            const RECT& r=m.rows[i];
            if(int(i)==search_field_subhover_) draw_popup_row_hover(dc,r,pal.text,18);
            if(i==cur_field) draw_popup_radio_dot(dc,r,m.pad_x,m.check_w,pal.text);
            RECT tr=r; tr.left+=m.pad_x+m.check_w; tr.right-=m.pad_x;
            const wchar_t* lbl=modern_playlist::search_fields[i].label;
            DrawTextW(dc,lbl,-1,&tr,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX|DT_END_ELLIPSIS);
        }
        RestoreDC(dc,saved);
        if(dc==memory) { BitBlt(paint,0,0,bounds.right,bounds.bottom,memory,0,0,SRCCOPY); SelectObject(memory,old_bitmap); }
        if(bitmap) DeleteObject(bitmap); if(memory) DeleteDC(memory);
        EndPaint(search_field_subpopup_,&ps);
    }
    void open_search_field_subpopup(const RECT& row_client_rect) {
        if(!search_history_popup_ || !IsWindow(search_history_popup_)) return;
        RECT parent_rc{}; GetWindowRect(search_history_popup_,&parent_rc);
        RECT row_screen=row_client_rect;
        MapWindowPoints(search_history_popup_,nullptr,reinterpret_cast<POINT*>(&row_screen),2);
        MONITORINFO monitor{sizeof(monitor)};
        RECT work{0,0,GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN)};
        if(GetMonitorInfoW(MonitorFromRect(&parent_rc,MONITOR_DEFAULTTONEAREST),&monitor)) work=monitor.rcWork;
        const auto m=measure_search_field_subpopup();
        const int gap=scale(2);
        int x=int(parent_rc.right)+gap;
        if(x+m.width>int(work.right)) x=std::max(int(work.left),int(parent_rc.left)-gap-m.width);
        int y=int(row_screen.top)-m.pad_y-1;
        if(y+m.height>int(work.bottom)) y=std::max(int(work.top),int(work.bottom)-m.height);
        if(!search_field_subpopup_ || !IsWindow(search_field_subpopup_)) {
            WNDCLASSW wc{}; wc.hInstance=core_api::get_my_instance(); wc.lpfnWndProc=search_field_subpopup_proc;
            wc.lpszClassName=L"foo_modernplaylist.search_field_subpopup"; wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
            RegisterClassW(&wc);
            search_field_subhover_=-1; search_field_subtracking_=false;
            search_field_subpopup_=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,wc.lpszClassName,L"Search field",
                WS_POPUP,x,y,m.width,m.height,search_history_popup_,nullptr,wc.hInstance,this);
        }
        if(!search_field_subpopup_) return;
        SetWindowPos(search_field_subpopup_,HWND_TOPMOST,x,y,m.width,m.height,SWP_NOACTIVATE|SWP_SHOWWINDOW);
        const auto& pal=current_palette();
        search_field_sub_dwm_rounded_=apply_popup_rounded_corners(search_field_subpopup_,core_.rounded_corners,
            blend(pal.row,pal.text,40),search_corner_radius());
        InvalidateRect(search_field_subpopup_,nullptr,FALSE);
        InvalidateRect(search_history_popup_,nullptr,FALSE);
    }
    static LRESULT CALLBACK search_field_subpopup_proc(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
        if(msg==WM_NCCREATE)
            SetWindowLongPtrW(wnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto* self=reinterpret_cast<playlist_view*>(GetWindowLongPtrW(wnd,GWLP_USERDATA));
        if(self) {
            if(msg==WM_MOUSEACTIVATE) return MA_NOACTIVATE;
            if(msg==WM_PAINT) { self->paint_search_field_subpopup(); return 0; }
            if(msg==WM_ERASEBKGND) return 1;
            if(msg==WM_MOUSEMOVE) {
                if(!self->search_field_subtracking_) {
                    TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,wnd,0};
                    TrackMouseEvent(&track);
                    self->search_field_subtracking_=true;
                }
                POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                const auto m=self->measure_search_field_subpopup();
                int next=-1;
                for(size_t i=0;i<m.rows.size();++i) if(PtInRect(&m.rows[i],pt)) { next=int(i); break; }
                if(next!=self->search_field_subhover_) {
                    self->search_field_subhover_=next;
                    InvalidateRect(wnd,nullptr,FALSE);
                }
                return 0;
            }
            if(msg==WM_MOUSELEAVE) {
                self->search_field_subtracking_=false;
                if(self->search_field_subhover_>=0) {
                    self->search_field_subhover_=-1;
                    InvalidateRect(wnd,nullptr,FALSE);
                }
                return 0;
            }
            if(msg==WM_LBUTTONUP) {
                POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                const auto m=self->measure_search_field_subpopup();
                int chosen=-1;
                for(size_t i=0;i<m.rows.size();++i) if(PtInRect(&m.rows[i],pt)) { chosen=int(i); break; }
                if(chosen>=0 && unsigned(chosen)<modern_playlist::search_field_count) {
                    const unsigned next_field=unsigned(chosen);
                    self->close_search_history_popup();
                    if(!self->destroying_ && next_field!=self->search_settings_.field) {
                        KillTimer(self->hwnd_,search_timer);
                        self->search_settings_.field=next_field;
                        self->update_search_controls();
                        self->layout();
                        self->apply_search();
                    }
                }
                return 0;
            }
            if(msg==WM_NCDESTROY) {
                if(self->search_field_subpopup_==wnd) self->search_field_subpopup_=nullptr;
                SetWindowLongPtrW(wnd,GWLP_USERDATA,0);
            }
        }
        return DefWindowProcW(wnd,msg,wp,lp);
    }
    void delete_search_history_entry(size_t index) {
        if(!modern_playlist::remove_search_history(search_history_items_,index)) return;
        cfg_search_history=modern_playlist::serialize_search_history(search_history_items_).c_str();
        search_history_hover_=-1;
        search_history_hover_close_=false;
        layout_search_history_popup(false);
        if(search_history_popup_) {
            POINT pt{}; GetCursorPos(&pt); ScreenToClient(search_history_popup_,&pt);
            update_search_history_hover(pt);
        }
    }
    void update_search_history_hover(POINT pt) {
        if(!search_history_popup_) return;
        MONITORINFO monitor{sizeof(monitor)};
        RECT work{0,0,GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN)};
        if(GetMonitorInfoW(MonitorFromWindow(search_history_popup_,MONITOR_DEFAULTTONEAREST),&monitor)) work=monitor.rcWork;
        const auto m=measure_search_history_popup(work);
        int next_row=-1; bool next_close=false;
        for(size_t i=0;i<m.rows.size();++i) {
            if(m.rows[i].enabled && PtInRect(&m.rows[i].row,pt)) {
                next_row=int(i);
                next_close=m.rows[i].kind==search_popup_kind::history && PtInRect(&m.rows[i].close,pt)!=FALSE;
                break;
            }
        }
        if(next_row!=search_history_hover_ || next_close!=search_history_hover_close_) {
            search_history_hover_=next_row;
            search_history_hover_close_=next_close;
            if(next_row>=0 && size_t(next_row)<m.rows.size() && m.rows[size_t(next_row)].kind==search_popup_kind::field_submenu) {
                open_search_field_subpopup(m.rows[size_t(next_row)].row);
            } else if(next_row>=0) {
                close_search_field_subpopup();
            }
            InvalidateRect(search_history_popup_,nullptr,FALSE);
        }
    }
    void activate_search_history_row(int row_index,bool close_clicked) {
        if(destroying_ || row_index<0) return;
        MONITORINFO monitor{sizeof(monitor)};
        RECT work{0,0,GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN)};
        if(search_history_popup_ && GetMonitorInfoW(MonitorFromWindow(search_history_popup_,MONITOR_DEFAULTTONEAREST),&monitor)) work=monitor.rcWork;
        const auto m=measure_search_history_popup(work);
        if(size_t(row_index)>=m.rows.size() || !m.rows[size_t(row_index)].enabled) return;
        const auto& row=m.rows[size_t(row_index)];
        if(row.kind==search_popup_kind::scope) {
            const unsigned next_scope=std::min<unsigned>(row.value,1U);
            close_search_history_popup();
            if(next_scope!=search_settings_.scope) {
                KillTimer(hwnd_,search_timer);
                search_settings_.scope=next_scope;
                update_search_controls();
                if(!search_settings_.scope && active_<queries_.size()) queries_[active_]=window_text(search_);
                if(search_) InvalidateRect(search_,nullptr,TRUE);
                layout();
                apply_search();
            }
            return;
        }
        if(row.kind==search_popup_kind::field_submenu) {
            open_search_field_subpopup(row.row);
            return;
        }
        if(row.kind==search_popup_kind::help) {
            close_search_history_popup();
            try { search_filter_manager_v2::get()->show_manual(); } catch(const std::exception&) {}
            return;
        }
        if(row.kind==search_popup_kind::history) {
            if(close_clicked) { delete_search_history_entry(size_t(row.value)); return; }
            if(size_t(row.value)>=search_history_items_.size()) return;
            const auto chosen=wide(search_history_items_[size_t(row.value)].c_str());
            close_search_history_popup();
            KillTimer(hwnd_,search_timer);
            cancel_search_history();
            rebuilding_=true; SetWindowTextW(search_,chosen.c_str()); rebuilding_=false;
            apply_search_edit_colors();
            if(!search_settings_.scope && active_<queries_.size()) queries_[active_]=chosen;
            SetFocus(search_);
            SendMessageW(search_,EM_SETSEL,chosen.size(),chosen.size());
            apply_search(true);
            return;
        }
        cfg_search_history="";
        search_history_items_.clear();
        close_search_history_popup();
    }
    static LRESULT CALLBACK search_history_proc(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
        if(msg==WM_NCCREATE)
            SetWindowLongPtrW(wnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto* self=reinterpret_cast<playlist_view*>(GetWindowLongPtrW(wnd,GWLP_USERDATA));
        if(self) {
            if(msg==WM_PAINT) { self->paint_search_history_popup(); return 0; }
            if(msg==WM_ERASEBKGND) return 1;
            if(msg==WM_ACTIVATE && LOWORD(wp)==WA_INACTIVE && (!lp || reinterpret_cast<HWND>(lp)!=self->search_field_subpopup_)) {
                self->close_search_history_popup(); return 0;
            }
            if(msg==WM_ACTIVATEAPP && !wp) { self->close_search_history_popup(); return 0; }
            if(msg==WM_KILLFOCUS && (!wp || reinterpret_cast<HWND>(wp)!=self->search_field_subpopup_)) {
                self->close_search_history_popup(); return 0;
            }
            if(msg==WM_CANCELMODE) { self->close_search_history_popup(); return 0; }
            if(msg==WM_MOUSEMOVE) {
                if(!self->search_history_tracking_) {
                    TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,wnd,0};
                    TrackMouseEvent(&track);
                    self->search_history_tracking_=true;
                }
                POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                self->update_search_history_hover(pt);
                return 0;
            }
            if(msg==WM_MOUSELEAVE) {
                self->search_history_tracking_=false;
                if(self->search_history_hover_>=0 || self->search_history_hover_close_) {
                    self->search_history_hover_=-1;
                    self->search_history_hover_close_=false;
                    InvalidateRect(wnd,nullptr,FALSE);
                }
                return 0;
            }
            if(msg==WM_LBUTTONUP) {
                POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                self->update_search_history_hover(pt);
                self->activate_search_history_row(self->search_history_hover_,self->search_history_hover_close_);
                return 0;
            }
            if(msg==WM_KEYDOWN) {
                if(wp==VK_ESCAPE) {
                    if(self->search_field_subpopup_) { self->close_search_field_subpopup(); InvalidateRect(wnd,nullptr,FALSE); }
                    else self->close_search_history_popup();
                    return 0;
                }
                MONITORINFO monitor{sizeof(monitor)};
                RECT work{0,0,GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN)};
                if(GetMonitorInfoW(MonitorFromWindow(wnd,MONITOR_DEFAULTTONEAREST),&monitor)) work=monitor.rcWork;
                const auto m=self->measure_search_history_popup(work);
                if(wp==VK_LEFT && self->search_field_subpopup_) {
                    self->close_search_field_subpopup(); InvalidateRect(wnd,nullptr,FALSE); return 0;
                }
                if(wp==VK_RIGHT && self->search_history_hover_>=0 && size_t(self->search_history_hover_)<m.rows.size() &&
                   m.rows[size_t(self->search_history_hover_)].kind==search_popup_kind::field_submenu) {
                    self->open_search_field_subpopup(m.rows[size_t(self->search_history_hover_)].row);
                    return 0;
                }
                if((wp==VK_UP || wp==VK_DOWN) && !m.rows.empty()) {
                    const int total=int(m.rows.size());
                    const int dir=wp==VK_DOWN?1:-1;
                    int next=self->search_history_hover_<0?(dir>0?-1:total):self->search_history_hover_;
                    for(int step=0;step<total;++step) {
                        next=(next+dir+total)%total;
                        if(m.rows[size_t(next)].enabled) break;
                    }
                    self->search_history_hover_=next;
                    self->search_history_hover_close_=false;
                    if(m.rows[size_t(next)].kind!=search_popup_kind::field_submenu) self->close_search_field_subpopup();
                    InvalidateRect(wnd,nullptr,FALSE);
                    return 0;
                }
                if(wp==VK_DELETE && self->search_history_hover_>=0 && size_t(self->search_history_hover_)<m.rows.size() &&
                   m.rows[size_t(self->search_history_hover_)].kind==search_popup_kind::history) {
                    self->delete_search_history_entry(size_t(m.rows[size_t(self->search_history_hover_)].value));
                    return 0;
                }
                if(wp==VK_RETURN && self->search_history_hover_>=0) {
                    self->activate_search_history_row(self->search_history_hover_,false);
                    return 0;
                }
            }
            if(msg==WM_NCDESTROY) {
                if(self->search_history_popup_==wnd) { self->search_history_popup_=nullptr; self->search_history_open_=false; }
                SetWindowLongPtrW(wnd,GWLP_USERDATA,0);
            }
        }
        return DefWindowProcW(wnd,msg,wp,lp);
    }
    void open_search_popup_menu(bool compact) {
        if(destroying_ || !search_action_ || !hwnd_) return;
        if(tab_list_popup_ || tab_list_open_) close_tab_list_popup();
        if(search_history_popup_ && IsWindow(search_history_popup_)) { close_search_history_popup(); return; }
        if(GetTickCount64()-search_history_closed_tick_<200) return;
        search_history_items_=modern_playlist::deserialize_search_history(cfg_search_history.get().c_str());
        search_history_compact_=compact;
        search_history_hover_=-1;
        search_history_hover_close_=false;
        search_history_tracking_=false;
        WNDCLASSW wc{}; wc.hInstance=core_api::get_my_instance(); wc.lpfnWndProc=search_history_proc;
        wc.lpszClassName=L"foo_modernplaylist.search_history"; wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
        RegisterClassW(&wc);
        HWND owner=GetAncestor(hwnd_,GA_ROOT);
        if(!owner) owner=hwnd_;
        search_history_popup_=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,wc.lpszClassName,
            compact?L"Search options":L"Search history",
            WS_POPUP,0,0,0,0,owner,nullptr,wc.hInstance,this);
        if(!search_history_popup_) return;
        search_history_open_=true; InvalidateRect(search_action_,nullptr,FALSE);
        layout_search_history_popup(true);
        SetActiveWindow(search_history_popup_);
        SetFocus(search_history_popup_);
    }
    void show_search_history_menu() { open_search_popup_menu(false); }
    void show_compact_search_menu() { open_search_popup_menu(true); }
    void draw_search_action(const DRAWITEMSTRUCT& draw) {
        const auto& pal=current_palette(); const auto r=draw.rcItem;
        const int saved=SaveDC(draw.hDC);
        IntersectClipRect(draw.hDC,r.left,r.top,r.right,r.bottom);
        paint_search_face(draw.hDC,draw.hwndItem,r);
        const bool pressed=(draw.itemState&ODS_SELECTED)!=0 || search_history_open_;
        if(core_.rounded_corners) {
            const double rad=search_box_corner_radius(int(r.bottom-r.top));
            if(artwork_.region==0 && background_surface()!=nullptr)
                modern_playlist::fill_rounded_rect_gdi(draw.hDC,r,rad,pal.text,16,false,0,255,true,false);
            else
                modern_playlist::fill_rounded_rect_gdi(draw.hDC,r,rad,search_pill_color(),255,false,0,255,true,false);
            if(search_action_hovered_ || pressed) {
                const int inset=std::max(2,scale(2));
                RECT hp{r.left+inset,r.top+inset,r.right-inset,r.bottom-inset};
                if(hp.right>hp.left && hp.bottom>hp.top)
                    modern_playlist::fill_rounded_rect_gdi(draw.hDC,hp,std::max(2.0,rad-double(inset)),pal.text,pressed?24:12);
            }
        } else {
            if(search_action_hovered_ || pressed)
                modern_playlist::tint_artwork_gdi(draw.hDC,r,pal.text,pressed?24:12);
        }
        const bool show_chevron=search_settings_.compact_search_bar && int(r.right-r.left)>scale(20);
        const int chev_w=show_chevron?scale(12):0;
        const int compact_right_pad=(show_chevron && core_.rounded_corners)?scale(6):0;
        const int left_pad=core_.rounded_corners?scale(2):0;
        const RECT icon_rect{r.left+left_pad,r.top,r.right-chev_w-compact_right_pad,r.bottom};
        const COLORREF ink=icon_color(search_edit_bg_color());
        const int size=std::min({scale(16),int(icon_rect.right-icon_rect.left)-2*scale(4),int(icon_rect.bottom-icon_rect.top)-2*scale(4)});
        if(size>0) {
            // Fixed weight (2px at 150%, independent of Normal/Thick toggle) so
            // the search magnifier / clear ✕ stays balanced beside the search text.
            const auto pixels=modern_playlist::search_action_icon(unsigned(size),ink,GetWindowTextLengthW(search_)>0,
                modern_playlist::glyph_weight(scale(14)));
            modern_playlist::draw_artwork_gdi(draw.hDC,*pixels,(icon_rect.left+icon_rect.right-size)/2,(icon_rect.top+icon_rect.bottom-size)/2,size,size);
        }
        if(show_chevron) {
            const int chev_r=std::max(2,scale(3));
            const int cx=r.right-compact_right_pad-chev_w/2-scale(1), cy=(r.top+r.bottom)/2;
            modern_playlist::draw_smooth_chevron(draw.hDC,cx,cy,chev_r,control_icon_weight(),true,ink);
        }
        if((draw.itemState&ODS_FOCUS) && !(draw.itemState&ODS_NOFOCUSRECT)) {
            const int cue_l=core_.rounded_corners?scale(10):scale(5);
            RECT cue{r.left+cue_l,r.bottom-std::max(1,scale(2)),std::max(r.left+cue_l,r.right-scale(5)),r.bottom-std::max(1,scale(1))};
            fill(draw.hDC,cue,pal.highlight);
        }
        RestoreDC(draw.hDC,saved);
    }
    void update_search_visuals(bool found=true) {
        update_search_action();
        modern_playlist::viewport_search state;
        state.terms=highlight_terms_; // Typing locates tracks; only the search box highlights cells.
        state.overlay=incremental_.text; state.notice=viewport_notice_; state.found=found; state.color=search_settings_.color; state.field=search_settings_.field;
        modern_playlist::set_playlist_search(list_,state);
    }
    void clear_incremental() {
        KillTimer(hwnd_,incremental_timer); incremental_.clear(); update_search_visuals();
    }
    const wchar_t* grouping_tooltip_label(HWND button) const {
        return button==ungrouped_view_?L"Show tracks without groups":button==grouped_view_?L"Show grouped tracks":L"Sort tracks";
    }
    void hide_grouping_tooltip() {
        grouping_tooltip_target_=nullptr;
        grouping_tooltip_header_=false;
        header_tooltip_logical_=-1;
        if(grouping_tooltip_ && IsWindowVisible(grouping_tooltip_)) ShowWindow(grouping_tooltip_,SW_HIDE);
    }
    void ensure_grouping_tooltip_layered(bool ulw,bool need_layered) {
        if(!grouping_tooltip_) return;
        auto extended=GetWindowLongPtrW(grouping_tooltip_,GWL_EXSTYLE);
        if(grouping_tooltip_ulw_!=ulw) {
            if(extended&WS_EX_LAYERED) {
                extended&=~LONG_PTR(WS_EX_LAYERED);
                SetWindowLongPtrW(grouping_tooltip_,GWL_EXSTYLE,extended);
            }
            grouping_tooltip_ulw_=ulw;
        }
        if(need_layered!=((extended&WS_EX_LAYERED)!=0))
            SetWindowLongPtrW(grouping_tooltip_,GWL_EXSTYLE,need_layered?extended|WS_EX_LAYERED:extended&~LONG_PTR(WS_EX_LAYERED));
    }
    void apply_grouping_tooltip_opacity(unsigned alpha) {
        if(!grouping_tooltip_) return;
        grouping_tooltip_alpha_=alpha;
        if(core_.rounded_corners) {
            ensure_grouping_tooltip_layered(true,true);
            return;
        }
        const bool layered=alpha<255;
        ensure_grouping_tooltip_layered(false,layered);
        if(layered) SetLayeredWindowAttributes(grouping_tooltip_,0,BYTE(alpha),LWA_ALPHA);
    }
    void paint_grouping_tooltip_text(HDC dc,const RECT& bounds) {
        const auto& pal=current_palette();
        SetBkMode(dc,TRANSPARENT); SetTextColor(dc,pal.text); SelectObject(dc,default_font_);
        if(grouping_tooltip_header_) {
            const int pad_x=std::max(4,scale(6)), pad_y=std::max(2,scale(3));
            RECT text{pad_x,pad_y,bounds.right-pad_x,bounds.bottom-pad_y};
            DrawTextW(dc,grouping_tooltip_text_.c_str(),int(grouping_tooltip_text_.size()),&text,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
        } else {
            DrawTextW(dc,grouping_tooltip_text_.c_str(),int(grouping_tooltip_text_.size()),const_cast<RECT*>(&bounds),DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
        }
    }
    void render_grouping_tooltip_rounded(int x,int y,int width,int height,unsigned alpha,bool show) {
        if(!grouping_tooltip_ || width<=0 || height<=0) return;
        ensure_grouping_tooltip_layered(true,true);
        const auto& pal=current_palette();
        const COLORREF back=grouping_tooltip_header_?pal.row:pal.surface;
        const COLORREF border=grouping_tooltip_header_?pal.muted:blend(back,pal.text,32);
        modern_playlist::update_rounded_layered_window(grouping_tooltip_,x,y,width,height,true,
            search_corner_radius(),back,true,border,alpha,
            [&](HDC dc,const RECT& bounds) { paint_grouping_tooltip_text(dc,bounds); });
        grouping_tooltip_rect_={x,y,x+width,y+height};
        grouping_tooltip_alpha_=alpha;
        if(show) SetWindowPos(grouping_tooltip_,HWND_TOPMOST,x,y,width,height,SWP_NOACTIVATE|SWP_SHOWWINDOW);
    }
    void paint_grouping_tooltip() {
        PAINTSTRUCT ps{}; HDC paint=BeginPaint(grouping_tooltip_,&ps);
        RECT bounds{}; GetClientRect(grouping_tooltip_,&bounds);
        HDC memory=CreateCompatibleDC(paint);
        HBITMAP bitmap=CreateCompatibleBitmap(paint,std::max(1L,bounds.right),std::max(1L,bounds.bottom));
        HGDIOBJ old_bitmap=nullptr; HDC dc=paint;
        if(memory && bitmap) { old_bitmap=SelectObject(memory,bitmap); dc=memory; }
        const int saved=SaveDC(dc);
        const auto& pal=current_palette();
        const COLORREF back=grouping_tooltip_header_?pal.row:pal.surface;
        fill(dc,bounds,back);
        SetDCBrushColor(dc,grouping_tooltip_header_?pal.muted:blend(back,pal.text,32));
        FrameRect(dc,&bounds,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        paint_grouping_tooltip_text(dc,bounds);
        RestoreDC(dc,saved);
        if(dc==memory) { BitBlt(paint,0,0,bounds.right,bounds.bottom,memory,0,0,SRCCOPY); SelectObject(memory,old_bitmap); }
        if(bitmap) DeleteObject(bitmap);
        if(memory) DeleteDC(memory);
        EndPaint(grouping_tooltip_,&ps);
    }
    static LRESULT CALLBACK grouping_tooltip_proc(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
        if(msg==WM_NCCREATE)
            SetWindowLongPtrW(wnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto* self=reinterpret_cast<playlist_view*>(GetWindowLongPtrW(wnd,GWLP_USERDATA));
        if(self) {
            if(msg==WM_PAINT) { self->paint_grouping_tooltip(); return 0; }
            if(msg==WM_ERASEBKGND) return 1;
            if(msg==WM_MOUSEACTIVATE) return MA_NOACTIVATE;
            if(msg==WM_NCHITTEST) return HTTRANSPARENT;
            if(msg==WM_NCDESTROY) {
                if(self->search_history_popup_==wnd) { self->search_history_popup_=nullptr; self->search_history_open_=false; }
                SetWindowLongPtrW(wnd,GWLP_USERDATA,0);
            }
        }
        return DefWindowProcW(wnd,msg,wp,lp);
    }
    void show_grouping_tooltip(HWND button) {
        if(!grouping_tooltip_ || !button || destroying_ || sort_menu_open_ || !search_settings_.visible || !IsWindowVisible(button)) return;
        grouping_tooltip_target_=button;
        grouping_tooltip_header_=false;
        apply_grouping_tooltip_opacity(255);
        grouping_tooltip_text_=grouping_tooltip_label(button);
        RECT text{};
        HDC dc=GetDC(grouping_tooltip_);
        if(dc) {
            auto old=SelectObject(dc,default_font_);
            DrawTextW(dc,grouping_tooltip_text_.c_str(),int(grouping_tooltip_text_.size()),&text,DT_SINGLELINE|DT_NOPREFIX|DT_CALCRECT);
            SelectObject(dc,old);
            ReleaseDC(grouping_tooltip_,dc);
        }
        const int pad_x=MulDiv(8,int(dpi_),96), pad_y=MulDiv(4,int(dpi_),96), gap=MulDiv(4,int(dpi_),96);
        const int width=std::max(1,int(text.right))+2*pad_x;
        const int height=std::max(1,int(text.bottom))+2*pad_y;
        RECT anchor{}; GetWindowRect(button,&anchor);
        MONITORINFO monitor{sizeof(monitor)};
        int x=anchor.left, y=anchor.bottom+gap;
        if(GetMonitorInfoW(MonitorFromRect(&anchor,MONITOR_DEFAULTTONEAREST),&monitor)) {
            const auto& work=monitor.rcWork;
            x=std::clamp(x,int(work.left),std::max(int(work.left),int(work.right)-width));
            y=anchor.bottom+gap+height<=work.bottom?anchor.bottom+gap:std::max(int(work.top),int(anchor.top)-gap-height);
        }
        grouping_tooltip_rect_={x,y,x+width,y+height};
        if(core_.rounded_corners) {
            render_grouping_tooltip_rounded(x,y,width,height,255,true);
        } else {
            SetWindowPos(grouping_tooltip_,HWND_TOPMOST,x,y,width,height,SWP_NOACTIVATE|SWP_SHOWWINDOW);
            InvalidateRect(grouping_tooltip_,nullptr,FALSE);
        }
    }
    void show_header_truncated_tooltip() {
        if(!core_.truncated_tooltips || !grouping_tooltip_ || !header_ || destroying_ || !show_header_ ||
           header_resize_left_>=0 || header_ghost_) return;
        POINT pt{};
        if(!GetCursorPos(&pt) || WindowFromPoint(pt)!=header_) return;
        HDHITTESTINFO hit{}; hit.pt=pt; ScreenToClient(header_,&hit.pt);
        const int logical=int(SendMessageW(header_,HDM_HITTEST,0,reinterpret_cast<LPARAM>(&hit)));
        if(!(hit.flags&HHT_ONHEADER) || (hit.flags&(HHT_ONDIVIDER|HHT_ONDIVOPEN)) ||
           logical<0 || size_t(logical)>=visible_columns_.size()) return;
        const int col=visible_columns_[size_t(logical)];
        const auto title=wide(columns_[col].title.c_str());
        if(title.empty()) return;
        RECT item{};
        if(!Header_GetItemRect(header_,logical,&item)) return;
        RECT text_box=item;
        text_box.left+=scale(6); text_box.right-=scale(6);
        const bool lock_mark=core_.show_column_lock_indicator && columns_[col].lock_width;
        HDC dc=GetDC(grouping_tooltip_);
        if(!dc) return;
        const auto old=SelectObject(dc,bold_font_);
        SIZE measured{}; GetTextExtentPoint32W(dc,title.c_str(),int(title.size()),&measured);
        int mark_reserve=0;
        if(lock_mark) {
            const int mark_gap=std::max(2,scale(3));
            const int mark_w=std::max(3,scale(3));
            if(text_box.right-text_box.left>mark_w+mark_gap+scale(8)) mark_reserve=mark_w+mark_gap;
        }
        SIZE tip_measured{};
        SelectObject(dc,default_font_);
        GetTextExtentPoint32W(dc,title.c_str(),int(title.size()),&tip_measured);
        SelectObject(dc,old); ReleaseDC(grouping_tooltip_,dc);
        const int avail=std::max(0,int(text_box.right-text_box.left)-mark_reserve);
        if(int(measured.cx)<=avail) return;
        grouping_tooltip_target_=header_;
        grouping_tooltip_header_=true;
        header_tooltip_logical_=logical;
        grouping_tooltip_text_=title;
        apply_grouping_tooltip_opacity(core_.tooltip_alpha);
        const int pad_x=std::max(4,scale(6)), pad_y=std::max(2,scale(3));
        int width=std::max(1,int(tip_measured.cx))+2*pad_x+2;
        int height=std::max(1,int(tip_measured.cy))+2*pad_y+2;
        RECT anchor_screen=text_box;
        MapWindowPoints(header_,nullptr,reinterpret_cast<POINT*>(&anchor_screen),2);
        const int gap=scale(10);
        int x=int(anchor_screen.left), y=int(anchor_screen.bottom)+gap;
        MONITORINFO monitor{sizeof(monitor)};
        if(GetMonitorInfoW(MonitorFromRect(&anchor_screen,MONITOR_DEFAULTTONEAREST),&monitor)) {
            const auto& work=monitor.rcWork;
            width=std::min(int(work.right-work.left),width);
            height=std::min(int(work.bottom-work.top),height);
            x=std::clamp(x,int(work.left),std::max(int(work.left),int(work.right)-width));
            const int below_y=int(anchor_screen.bottom)+gap;
            const int above_y=int(anchor_screen.top)-height-gap;
            y=below_y+height<=int(work.bottom)
                ? below_y
                : std::clamp(above_y,int(work.top),std::max(int(work.top),int(work.bottom)-height));
        }
        grouping_tooltip_rect_={x,y,x+width,y+height};
        if(core_.rounded_corners) {
            render_grouping_tooltip_rounded(x,y,width,height,core_.tooltip_alpha,true);
        } else {
            SetWindowPos(grouping_tooltip_,HWND_TOPMOST,x,y,width,height,SWP_NOACTIVATE|SWP_SHOWWINDOW);
            InvalidateRect(grouping_tooltip_,nullptr,FALSE);
        }
    }
    void toggle_search() {
        search_settings_.visible=!search_settings_.visible;
        if(!search_settings_.visible) {
            clear_paste_notice(false);
            SendMessageW(search_field_,CB_SHOWDROPDOWN,FALSE,0);
            SendMessageW(search_scope_,CB_SHOWDROPDOWN,FALSE,0);
            hide_grouping_tooltip();
            close_search_history_popup();
            if(GetFocus()==search_ || GetFocus()==search_action_ || GetFocus()==search_field_ || GetFocus()==search_scope_ ||
               GetFocus()==ungrouped_view_ || GetFocus()==grouped_view_ || GetFocus()==sort_tracks_) SetFocus(list_);
        }
        layout();
    }
    std::vector<bool> search_items(metadb_handle_list_cref items,const std::wstring& query) {
        std::vector<bool> result(items.get_count(),true);
        if(query.empty()) return result;
        if(!search_settings_.field || modern_playlist::is_query_syntax_expression(query)) {
            auto filter=create_query_filter(utf8(query).c_str());
            std::unique_ptr<bool[]> matches(new bool[items.get_count()]); filter->test_multi(items,matches.get());
            for(size_t i=0;i<result.size();++i) result[i]=matches[i];
        } else {
            titleformat_object::ptr script;
            titleformat_compiler::get()->compile_safe(script,modern_playlist::search_fields[search_settings_.field].pattern);
            for(size_t i=0;i<result.size();++i) {
                pfc::string8 text; items[i]->format_title(nullptr,text,script,nullptr);
                result[i]=!modern_playlist::search_matches(wide(text.c_str()),{query}).empty();
            }
        }
        return result;
    }
    bool locate_track(t_size track) {
        if(pending_ || track>=items_.get_count()) return false;
        search_reveal_=track;
        auto row=std::lower_bound(rows_.begin(),rows_.end(),track);
        if(row==rows_.end() || *row!=track) {
            // A search reveal temporarily overrides both manual and automatic collapse.
            refresh(); row=std::lower_bound(rows_.begin(),rows_.end(),track);
        }
        if(row==rows_.end() || *row!=track) return false;
        const int index=int(row-rows_.begin());
        rebuilding_=true;
        ListView_SetItemState(list_,-1,0,LVIS_SELECTED|LVIS_FOCUSED);
        ListView_SetItemState(list_,index,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
        // The match always lands just above the middle of the view, clear of
        // the typing banner, not at whichever edge the shortest scroll reaches
        // (top when above, bottom when below).
        rebuilding_=false; select_view(); modern_playlist::center_playlist_row(list_,index); return true;
    }
    void incremental_input(wchar_t ch) {
        if(pending_ || dragging_tracks_) return;
        const auto now=GetTickCount64();
        // Space retains its selection action until a typing search is in progress.
        if(ch==L' ' && (incremental_.text.empty() || incremental_.expired(now))) return;
        incremental_.input(ch,now);
        if(incremental_.text.empty()) { clear_incremental(); return; }
        // Wait for the low surrogate instead of searching half a UTF-16 character.
        const bool high=ch>=0xd800 && ch<=0xdbff;
        bool found=false;
        if(!high) for(auto track:filtered_rows_) {
            pfc::string8 value; items_[track]->format_title(nullptr,value,search_settings_.typing_field==modern_playlist::search_field_count?group_script_:typing_search_,nullptr);
            if(modern_playlist::search_prefix(wide(value.c_str()),incremental_.text)) { found=locate_track(track); break; }
        }
        update_search_visuals(found);
        SetTimer(hwnd_,incremental_timer,modern_playlist::incremental_idle_ms,nullptr);
    }
    void apply_search(bool record_immediately=false) {
        if(destroying_) return;
        clear_paste_notice(false);
        clear_incremental(); search_reveal_=pfc::infinite_size; applied_query_=window_text(search_);
        if(search_settings_.scope) {
            // Empty library queries do not copy the entire library or erase the last results.
            if(applied_query_.empty()) { library_search_match_count_.reset(); cancel_search_history(); highlight_terms_.clear(); refresh(); return; }
            try {
                metadb_handle_list library,results; library_manager::get()->get_all_items(library);
                const auto matches=search_items(library,applied_query_);
                for(size_t i=0;i<matches.size();++i) if(matches[i]) results.add_item(library[i]);
                auto pm=playlist_manager::get();
                auto target=pm->find_playlist("Media Library Search");
                if(target!=pfc::infinite_size && (!playlist_allows(target,playlist_lock::filter_add|playlist_lock::filter_remove) || modern_playlist::special_reserved(target)))
                    throw std::runtime_error("Media Library Search is locked; its contents were left unchanged.");
                if(target==pfc::infinite_size) target=pm->create_playlist("Media Library Search",pfc::infinite_size,pfc::infinite_size);
                if(target==pfc::infinite_size) throw std::runtime_error("Cannot create Media Library Search.");
                results=library_search_order(results,target);
                library_search_match_count_=results.get_count();
                pm->playlist_undo_backup(target);
                pm->playlist_remove_items(target,bit_array_true());
                pm->playlist_insert_items(target,pfc::infinite_size,results,bit_array_false());
                pm->set_active_playlist(target); refresh();
                if(record_immediately) { cancel_search_history(); record_applied_search_history(applied_query_); }
                else schedule_search_history(applied_query_);
            } catch(const std::exception& e) {
                library_search_match_count_.reset();
                cancel_search_history(); highlight_terms_.clear();
                const std::wstring err=wide(e.what());
                if(search_settings_.visible) {
                    search_match_count_text_=err;
                    search_status_is_error_=true;
                    notice(L"");
                } else {
                    search_match_count_text_.clear();
                    search_status_is_error_=false;
                    notice(L"Search: "+err);
                }
                update_search_visuals();
                layout();
            }
            return;
        }
        library_search_match_count_.reset();
        refresh();
        if(!applied_query_.empty() && notice_text_.empty() && !search_status_is_error_) {
            if(record_immediately) { cancel_search_history(); record_applied_search_history(applied_query_); }
            else schedule_search_history(applied_query_);
        } else cancel_search_history();
    }
    // The library lists tracks in its own order, so an album found in several
    // places of it came out in several groups. Results go in the sort order of
    // the group template the playlist shows (as Apply Group Sorting would):
    // the one assigned to Media Library Search by a playlist filter, or else
    // the selected one, in either view. Without a sort order they keep the
    // library's order; equal keys keep it too.
    metadb_handle_list library_search_order(const metadb_handle_list& results,t_size target) const {
        size_t index=grouping_.pattern;
        // Switching to the playlist applies its filter assignment (refresh()).
        if(target!=active_ && grouping_.enabled && grouping_.playlist_filter)
            index=modern_playlist::matching_pattern(grouping_.patterns,"Media Library Search",group_base_pattern_,group_list_order(grouping_.patterns));
        if(index>=grouping_.patterns.size()) return results;
        const auto& pattern=grouping_.patterns[index];
        if(!pattern.show_headers || pattern.sort_order.empty() || results.get_count()<2) return results;
        titleformat_object::ptr script;
        if(!titleformat_compiler::get()->compile(script,pattern.sort_order.c_str())) return results;
        std::vector<t_size> order(results.get_count());
        metadb_handle_list_helper::sort_by_format_get_order(results,order.data(),script,nullptr,1);
        metadb_handle_list sorted;
        for(const auto i:order) sorted.add_item(results[i]);
        return sorted;
    }
    void append_search_menu(HMENU menu) {
        AppendMenuW(menu,MF_STRING|(search_settings_.visible?MF_CHECKED:0),500,L"Show search row\tF3");
        AppendMenuW(menu,MF_STRING|(core_.search_mode?MF_CHECKED:0),501,L"Search mode");
    }
    bool search_command(int command) {
        if(command==500) { toggle_search(); update_search_visuals(); return true; }
        if(command==501) { toggle_search_mode(); return true; }
        return false;
    }
    bool pretranslate_message(MSG* message) override {
        // While a tab is renamed, its edit box owns the keyboard. foobar2000 keeps
        // only unmodified typing keys away from its shortcuts, so a shortcut on
        // Ctrl+A, Ctrl+Z, Ctrl+V or an F key would otherwise act on the playlist.
        if(!destroying_ && rename_edit_ && message->hwnd==rename_edit_ && message->message==WM_KEYDOWN) {
            TranslateMessage(message); DispatchMessageW(message); return true;
        }
        if(!destroying_ && search_ && message->hwnd==search_ && message->message==WM_KEYDOWN &&
           message->wParam==VK_RETURN && !search_ime_composing_ &&
           !(GetKeyState(VK_CONTROL)&0x8000) && !(GetKeyState(VK_SHIFT)&0x8000) && !(GetKeyState(VK_MENU)&0x8000)) {
            TranslateMessage(message); DispatchMessageW(message); return true;
        }
        if(destroying_ || !hwnd_ || (message->message!=WM_KEYDOWN && message->message!=WM_SYSKEYDOWN)) return false;
        const HWND source=message->hwnd;
        if(!source || (source!=hwnd_ && !IsChild(hwnd_,source) && source!=search_field_list_ && source!=search_scope_list_)) return false;
        const bool ctrl_down=(GetKeyState(VK_CONTROL)&0x8000)!=0;
        const bool shift_down=(GetKeyState(VK_SHIFT)&0x8000)!=0;
        const bool alt_down=(GetKeyState(VK_MENU)&0x8000)!=0;
        const bool is_ctrl_f=message->message==WM_KEYDOWN && message->wParam=='F' && ctrl_down && !shift_down && !alt_down;
        const bool is_f3=message->message==WM_KEYDOWN && message->wParam==VK_F3 && !ctrl_down && !shift_down && !alt_down;
        if(!is_ctrl_f && !is_f3)
            return !callback_.is_valid() && columns_ui_key(*message);
        if(is_layout_editing() || (is_f3 && source==search_ && search_ime_composing_)) return false;
        // Do not interrupt captured track/column/tab/scrollbar gestures.
        const auto captured=GetCapture();
        if(header_ghost_ || dragging_tracks_ || drag_tab_>=0 || (captured && (captured==list_ || captured==header_ || captured==tabs_ || captured==scrollbar_))) return true;
        if(is_f3) {
            if(!(message->lParam&(LPARAM(1)<<30))) {
                try { toggle_search(); update_search_visuals(); } catch(const std::exception& error) { console::error(error.what()); }
            }
            return true;
        }
        try { focus_search(); } catch(const std::exception& error) { console::error(error.what()); }
        return true;
    }
    // Columns UI moves focus on Tab itself and leaves foobar2000's keyboard
    // shortcuts (Ctrl+P and the rest) to its panels, which Default UI runs for
    // its elements. Tab toggles the playlist manager where it does under
    // Default UI; other keys go to the shortcut manager, which ignores typing
    // in the search box and rename box.
    bool columns_ui_key(const MSG& message) {
        const HWND source=message.hwnd;
        const bool shift=(GetKeyState(VK_SHIFT)&0x8000)!=0, control=(GetKeyState(VK_CONTROL)&0x8000)!=0, alt=(GetKeyState(VK_MENU)&0x8000)!=0;
        if(message.message==WM_KEYDOWN && message.wParam==VK_TAB && !shift && !control && !alt && source!=search_ && source!=search_field_ &&
            source!=search_scope_ && source!=ungrouped_view_ && source!=grouped_view_ && source!=sort_tracks_ &&
            source!=search_field_list_ && source!=search_scope_list_) {
            if(!(message.lParam&(LPARAM(1)<<30))) toggle_tabs();
            return true;
        }
        // Captured gestures keep their keys (Escape cancels them), and the
        // panel's own keys keep working where foobar2000 binds them too.
        const auto captured=GetCapture();
        if(header_ghost_ || dragging_tracks_ || drag_tab_>=0 || (captured && (captured==list_ || captured==header_ || captured==tabs_ || captured==scrollbar_))) return false;
        if(message.message==WM_KEYDOWN && control && !shift && !alt && (message.wParam=='T' || message.wParam=='N')) return false;
        if(message.message==WM_KEYDOWN && !control && !shift && !alt && (message.wParam==VK_F2 || message.wParam==VK_F3 || message.wParam==VK_F5)) return false;
        return keyboard_shortcut_manager_v2::get()->pretranslate_message(&message,GetAncestor(hwnd_,GA_ROOT));
    }
    void focus_search() {
        if(destroying_ || !search_) return;
        SendMessageW(search_field_,CB_SHOWDROPDOWN,FALSE,0);
        SendMessageW(search_scope_,CB_SHOWDROPDOWN,FALSE,0);
        search_settings_.visible=true; layout(); EnableWindow(search_,TRUE);
        SetFocus(search_); SendMessageW(search_,EM_SETSEL,0,-1);
    }
    void clear_search() {
        if (destroying_ || !search_) return;
        clear_paste_notice(false);
        KillTimer(hwnd_, search_timer);
        cancel_search_history();
        rebuilding_=true; SetWindowTextW(search_, L""); rebuilding_=false;
        apply_search_edit_colors();
        applied_query_.clear(); search_reveal_=pfc::infinite_size; clear_incremental();
        library_search_match_count_.reset();
        if (!search_settings_.scope && active_ < queries_.size()) queries_[active_].clear();
        InvalidateRect(search_, nullptr, TRUE);
        refresh();
        if (list_) SetFocus(list_);
    }
    void select_view() {
        if (rebuilding_ || pending_ || active_ == pfc::infinite_size) return;
        auto pm = playlist_manager::get();
        bit_array_bittable affected(items_.get_count()), selected(items_.get_count());
        for (size_t i=0;i<rows_.size();++i) { affected.set(rows_[i],true); selected.set(rows_[i],(ListView_GetItemState(list_,static_cast<int>(i),LVIS_SELECTED) & LVIS_SELECTED) != 0); }
        // Filtered-out selection is intentionally untouched.
        rebuilding_ = true;
        pm->playlist_set_selection(active_,affected,selected);
        int focus = ListView_GetNextItem(list_,-1,LVNI_FOCUSED);
        if (focus >= 0 && static_cast<size_t>(focus) < rows_.size()) pm->playlist_set_focus_item(active_,rows_[focus]);
        rebuilding_ = false;
        update_manager_status();
        if (in_panel(GetFocus()) && (!selection_holder_.is_valid() || !has_edit_context_)) hold_selection(nullptr);
    }
    std::vector<t_size> selected_rows() const {
        std::vector<t_size> result;
        for (int i=ListView_GetNextItem(list_,-1,LVNI_SELECTED); i >= 0; i=ListView_GetNextItem(list_,i,LVNI_SELECTED))
            if (static_cast<size_t>(i) < rows_.size()) result.push_back(rows_[i]);
        return result;
    }
    void play() {
        int row = ListView_GetNextItem(list_,-1,LVNI_FOCUSED);
        if (!pending_ && row >= 0 && static_cast<size_t>(row)<rows_.size()) playlist_manager::get()->playlist_execute_default_action(active_,rows_[row]);
    }
    void remove_tracks() {
        if (pending_ || !accepts_tracks(active_,playlist_lock::filter_remove)) return;
        auto selected = selected_rows(); if (selected.empty()) return;
        bit_array_bittable mask(items_.get_count());
        for (auto i:selected) mask.set(i,true);
        auto pm = playlist_manager::get(); pm->playlist_undo_backup(active_); pm->playlist_remove_items(active_,mask);
    }
    void copy_tracks(bool cut) {
        if (pending_ || !playlist_allows(active_,0) || autoplaylist_manager::get()->is_client_present(active_) ||
            (cut && !playlist_allows(active_,playlist_lock::filter_remove))) return;
        metadb_handle_list selected; for (auto i : selected_rows()) selected.add_item(items_[i]);
        if (!selected.get_count()) return;
        auto object = ole_interaction::get()->create_dataobject(selected);
        if (SUCCEEDED(OleSetClipboard(object.get_ptr()))) {
            OleFlushClipboard();
            if (cut) remove_tracks();
        }
    }
    void paste_tracks() {
        if (pending_ || !accepts_tracks(active_)) return;
        pfc::com_ptr_t<IDataObject> object;
        if (FAILED(OleGetClipboard(object.receive_ptr()))) return;
        metadb_handle_list incoming;
        if (FAILED(ole_interaction::get()->parse_dataobject_immediate(object,incoming))) {
            show_paste_notice(L"Paste tracks copied from foobar2000. Use Add files for other files."); return;
        }
        clear_paste_notice();
        auto pm = playlist_manager::get(); pm->playlist_undo_backup(active_);
        pm->playlist_insert_items(active_,pfc::infinite_size,incoming,bit_array_true());
    }
    void move_tracks(int direction) {
        if (pending_ || rows_.empty() || !playlist_allows(active_,playlist_lock::filter_reorder)) return;
        auto selected = selected_rows();
        std::vector<bool> mask(rows_.size());
        for (size_t i=0;i<rows_.size();++i) mask[i]=std::find(selected.begin(),selected.end(),rows_[i])!=selected.end();
        auto sorted=modern_playlist::nudge_order(mask,direction);
        auto order=modern_playlist::visible_order(rows_,sorted,items_.get_count());
        auto pm=playlist_manager::get(); pm->playlist_undo_backup(active_); pm->playlist_reorder_items(active_,order.data(),order.size());
    }
    void clear_track_drop() {
        if(list_) SendMessageW(list_,modern_playlist::viewport_drop_clear,0,0);
        if(drop_tab_!=-1) { drop_tab_=-1; if(tabs_) InvalidateRect(tabs_,nullptr,FALSE); }
        if(add_drop_) { add_drop_=false; if(add_) InvalidateRect(add_,nullptr,FALSE); }
        drop_description_={};
        if(hwnd_) KillTimer(hwnd_,7);
    }
    void stop_track_drop() noexcept {
        *drag_alive_=false;
        drop_targets_.clear(); // Disconnected targets no longer clear the description.
        drop_description_={};
        if(hwnd_) KillTimer(hwnd_,7);
    }
    bool accepts_tracks(t_size index,t_uint32 operation=playlist_lock::filter_add) const {
        return playlist_allows(index,operation) &&
            (operation==playlist_lock::filter_reorder || !autoplaylist_manager::get()->is_client_present(index));
    }
    static bool same_items(metadb_handle_list_cref a,metadb_handle_list_cref b) {
        if(a.get_count()!=b.get_count()) return false;
        for(t_size i=0;i<a.get_count();++i) if(a[i]!=b[i]) return false;
        return true;
    }
    // Drags the selected tracks, or the given playlist items: a group's
    // tracks, collapsed ones too, when the drag starts on its header. Within
    // the playlist the drop moves them (Ctrl copies); elsewhere it copies.
    void start_track_drag(std::vector<t_size> tracks={}) {
        if(pending_ || destroying_ || dragging_tracks_) return;
        if(tracks.empty()) tracks=selected_rows();
        if(tracks.empty()) return;
        metadb_handle_list handles;
        for(auto i:tracks) handles.add_item(items_[i]);
        auto object=ole_interaction::get()->create_dataobject(handles);
        // Keep the service alive across DoDragDrop's nested loop, including host
        // layout changes that destroy this panel's HWND.
        ui_element_instance::ptr keep_alive=this;
        Microsoft::WRL::ComPtr<modern_playlist::track_drop_source> source;
        source.Attach(new modern_playlist::track_drop_source(drag_alive_));
        source->moved=[this] { move_drag_badge(); };
        drag_source_=source.Get();
        show_drag_badge(tracks.size());
        drag_object_=object.get_ptr(); drag_indices_=std::move(tracks);
        drag_items_=items_; drag_playlist_=playlist_manager_v5::get()->playlist_get_guid(active_);
        drag_content_epoch_=content_epoch_; dragging_tracks_=true;
        ReleaseCapture();
        DWORD effect=0;
        // Advertise only DROPEFFECT_COPY so external targets like Windows Explorer
        // default to copying files instead of moving them out of the library.
        // Same-playlist reordering is still handled internally by receive_track_drop().
        DoDragDrop(object.get_ptr(),source.Get(),DROPEFFECT_COPY,&effect);
        source->moved=nullptr; drag_source_=nullptr; hide_drag_badge();
        dragging_tracks_=false; drag_object_=nullptr; drag_indices_.clear(); drag_items_.remove_all();
        if(!destroying_) clear_track_drop();
    }
    // Beside the pointer while tracks are dragged, over any window: how many,
    // as "12 tracks", on a face like the tab drag image's. Over a playlist,
    // tab or + of any panel, a second line says what a drop there would do.
    void show_drag_badge(size_t count) {
        hide_drag_badge();
        if(!hwnd_ || destroying_) return;
        drag_badge_count_=std::to_wstring(count)+(count==1?L" track":L" tracks");
        drag_badge_drop_={};
        const auto layout=layout_drag_badge();
        drag_badge_=CreateWindowExW(WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST,
            ghost_class(),drag_badge_count_.c_str(),WS_POPUP,0,0,layout.size.cx,layout.size.cy,hwnd_,nullptr,core_api::get_my_instance(),this);
        if(!drag_badge_) return;
        if(core_.rounded_corners) {
            render_drag_badge_rounded(layout.size.cx,layout.size.cy);
            move_drag_badge(); ShowWindow(drag_badge_,SW_SHOWNA);
        } else {
            SetLayeredWindowAttributes(drag_badge_,0,230,LWA_ALPHA);
            move_drag_badge(); ShowWindow(drag_badge_,SW_SHOWNA);
        }
    }
    // The count alone is centered at the tab height. With a description, the
    // count and the description's line are left-aligned one below the other,
    // the description led by its mark (→ for a move, + for a copy) at the
    // icons' 16px size, and the badge is at most 400px wide.
    struct drag_badge_layout { RECT count{}, mark{}, text{}; SIZE size{}; };
    drag_badge_layout layout_drag_badge() {
        HDC dc=GetDC(hwnd_); const auto old=SelectObject(dc,tabs_font_);
        const int count=tab_text_width(dc,drag_badge_count_);
        const int words=drag_badge_drop_.text.empty()?0:tab_text_width(dc,drag_badge_drop_.text);
        SelectObject(dc,old); ReleaseDC(hwnd_,dc);
        // Text gets 2px more than it measures, so rounding never trims it.
        const int pad=scale(8), right=scale(6);
        drag_badge_layout layout;
        if(drag_badge_drop_.text.empty()) {
            layout.size={count+2*pad,tab_pixels_};
            layout.count={right,0,layout.size.cx-right,layout.size.cy};
            return layout;
        }
        const int line=font_height(tabs_font_), mark=scale(16), gap=scale(6), spacing=scale(4);
        const int inset=std::max(0,(tab_pixels_-line)/2);
        const int width=std::min(std::max(count,mark+gap+words)+2*pad,scale(400));
        layout.size={width,2*inset+2*line+spacing};
        layout.count={pad,inset,width-right,inset+line};
        const int second=inset+line+spacing;
        layout.mark={pad,second+(line-mark)/2,pad+mark,second+(line-mark)/2+mark};
        layout.text={pad+mark+gap,second,width-right,second+line};
        return layout;
    }
    void paint_drag_badge_content(HDC dc) {
        const auto& pal=current_palette();
        SetBkMode(dc,TRANSPARENT); const auto old=SelectObject(dc,tabs_font_);
        const auto layout=layout_drag_badge();
        const bool described=!drag_badge_drop_.text.empty();
        draw_tab_text(dc,drag_badge_count_,layout.count,pal.text,!described);
        if(described) {
            // The mark is in the accent of a tab's drop underline.
            const auto accent=core_.tab_custom_highlight?COLORREF(core_.tab_highlight_color):pal.highlight;
            const int size=layout.mark.right-layout.mark.left;
            const auto pixels=modern_playlist::drop_action_icon(drag_badge_drop_.move,unsigned(size),accent,modern_playlist::glyph_weight(size));
            modern_playlist::draw_artwork_gdi(dc,*pixels,layout.mark.left,layout.mark.top,size,size);
            draw_tab_text(dc,drag_badge_drop_.text,layout.text,pal.text);
        }
        SelectObject(dc,old);
    }
    void render_drag_badge_rounded(int width,int height) {
        if(!drag_badge_ || width<=0 || height<=0) return;
        const auto& pal=current_palette();
        modern_playlist::update_rounded_layered_window(drag_badge_,0,0,width,height,false,
            search_corner_radius(),pal.header,true,blend(pal.header,pal.text,22),230,
            [&](HDC dc,const RECT&) { paint_drag_badge_content(dc); });
    }
    void paint_drag_badge(HDC dc) {
        const auto& pal=current_palette();
        RECT client{}; GetClientRect(drag_badge_,&client); fill(dc,client,pal.header);
        paint_drag_badge_content(dc);
    }
    // Below and right of the pointer, clear of the drag cursor; at the work
    // area's right or bottom edge it moves to the pointer's other side. A new
    // description, from the drop target the pointer is now over, resizes it.
    void move_drag_badge() {
        if(!drag_badge_ || destroying_) return;
        const auto resolved=modern_playlist::resolve_drag_description(
            drop_description_,drag_source_?unsigned(drag_source_->effect()):0U);
        if(!(drag_badge_drop_==resolved)) {
            drag_badge_drop_=resolved;
            const auto size=layout_drag_badge().size;
            if(core_.rounded_corners) {
                render_drag_badge_rounded(size.cx,size.cy);
            } else {
                SetWindowPos(drag_badge_,nullptr,0,0,size.cx,size.cy,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
                InvalidateRect(drag_badge_,nullptr,FALSE);
            }
        }
        POINT pointer{}; RECT badge{};
        if(!GetCursorPos(&pointer) || !GetWindowRect(drag_badge_,&badge)) return;
        const int width=badge.right-badge.left, height=badge.bottom-badge.top;
        // Compact prohibited cursor is centered at scale(8) from the hotspot,
        // so tighten the offset to match the normal drag cursor's edge clearance.
        const bool prohibited=drag_source_ && drag_source_->prohibited();
        const int dx=prohibited?scale(10):GetSystemMetrics(SM_CXCURSOR)*5/8;
        const int dy=prohibited?scale(10):GetSystemMetrics(SM_CYCURSOR)*5/8;
        int x=pointer.x+dx, y=pointer.y+dy;
        const int back=prohibited?scale(10):scale(4);
        MONITORINFO monitor{sizeof(monitor)};
        if(GetMonitorInfoW(MonitorFromPoint(pointer,MONITOR_DEFAULTTONEAREST),&monitor)) {
            if(x+width>monitor.rcWork.right) x=pointer.x-width-back;
            if(y+height>monitor.rcWork.bottom) y=pointer.y-height-back;
        }
        SetWindowPos(drag_badge_,HWND_TOPMOST,x,y,0,0,SWP_NOSIZE|SWP_NOACTIVATE);
    }
    void hide_drag_badge() {
        if(drag_badge_) { DestroyWindow(drag_badge_); drag_badge_=nullptr; }
    }
    DWORD receive_track_drop(HWND window,IDataObject* data,DWORD keys,POINTL screen,DWORD allowed,bool commit) {
        if(destroying_ || pending_) { clear_track_drop(); return DROPEFFECT_NONE; }
        auto pm=playlist_manager_v5::get();
        const bool local=dragging_tracks_ && data==drag_object_;
        POINT point{screen.x,screen.y}; ScreenToClient(window,&point);
        t_size target=pfc::infinite_size, before=pfc::infinite_size;
        const bool create=window==add_;
        bool list_target=window==list_;
        if(list_target) {
            modern_playlist::viewport_drop_position hit; hit.point=point; hit.scroll=!commit;
            SendMessageW(list_,modern_playlist::viewport_drop_hit,0,reinterpret_cast<LPARAM>(&hit));
            if(!hit.valid) { clear_track_drop(); return DROPEFFECT_NONE; }
            target=active_;
            if(hit.row>=0 && size_t(hit.row)<rows_.size()) before=rows_[hit.row]+size_t(hit.after);
            else if(hit.group>=0 && size_t(hit.group)<group_members_.size() && !group_members_[hit.group].empty()) {
                const auto& members=group_members_[hit.group]; before=hit.after?members.back()+1:members.front();
            } else before=items_.get_count();
        } else if(window==tabs_) {
            if(!commit) {
                const auto now=GetTickCount64();
                if(now-drop_scroll_time_>=60) {
                    if(point.x<scale(20)) manager_.offset-=scale(16);
                    else if(point.x>=manager_.viewport-scale(20)) manager_.offset+=scale(16);
                    manager_.clamp(); drop_scroll_time_=now; InvalidateRect(tabs_,nullptr,FALSE);
                }
            }
            int tab=tab_hit(point);
            if(tab>=0) target=size_t(tab);
        } else if(!create) return DROPEFFECT_NONE;
        const bool move=local && list_target && target<pm->get_playlist_count() &&
            pm->playlist_get_guid(target)==drag_playlist_ && !(keys&MK_CONTROL);
        const DWORD effect=(move && (allowed&DROPEFFECT_MOVE))?DROPEFFECT_MOVE:DROPEFFECT_COPY;
        if(!(allowed&effect) || (!create && !accepts_tracks(target,move?playlist_lock::filter_reorder:playlist_lock::filter_add)) ||
            (local && (drag_content_epoch_!=content_epoch_ || (commit && !same_items(items_,drag_items_))))) {
            clear_track_drop(); return DROPEFFECT_NONE;
        }
        if(!playlist_incoming_item_filter::get()->process_dropped_files_check(data)) { clear_track_drop(); return DROPEFFECT_NONE; }
        if(!list_target) {
            SendMessageW(list_,modern_playlist::viewport_drop_clear,0,0);
            const int tab=window==tabs_?int(target):-1;
            if(tab!=drop_tab_) { drop_tab_=tab; InvalidateRect(tabs_,nullptr,FALSE); }
        }
        // + shows its hover face, as a tab shows its underline.
        if(create!=add_drop_) { add_drop_=create; InvalidateRect(add_,nullptr,FALSE); }
        if(!commit) {
            using modern_playlist::drop_place;
            drop_description_=list_target?modern_playlist::describe_drop(drop_place::list,move):
                create?modern_playlist::describe_drop(drop_place::new_playlist,false):
                modern_playlist::describe_drop(drop_place::tab,false,target<tab_names_.size()?tab_names_[target]:std::wstring());
            SetTimer(hwnd_,7,60,nullptr); return effect;
        }
        if(move) {
            std::vector<bool> selected(items_.get_count()); for(auto i:drag_indices_) selected[i]=true;
            const auto order=modern_playlist::drop_order(selected,before);
            bool changed=false; for(size_t i=0;i<order.size();++i) if(order[i]!=i) { changed=true; break; }
            if(changed) { pm->playlist_undo_backup(target); pm->playlist_reorder_items(target,order.data(),order.size()); }
            return effect;
        }
        // Snapshot the exact target contents for a positioned asynchronous drop.
        // If those contents change while loading files, cancel instead of using
        // stale occurrence indices. Tab drops append to the current contents.
        const GUID id=create?GUID{}:pm->playlist_get_guid(target);
        auto original=std::make_shared<metadb_handle_list>();
        if(list_target) pm->playlist_get_all_items(target,*original);
        auto complete=[id,before,create,list_target,original](metadb_handle_list_cref incoming) {
            try {
                if(!incoming.get_count()) return;
                auto manager=playlist_manager_v5::get();
                auto index=create?pfc::infinite_size:manager->find_playlist_by_guid(id);
                if(!create) {
                    if(index==pfc::infinite_size || autoplaylist_manager::get()->is_client_present(index) ||
                        (manager->playlist_lock_get_filter_mask(index)&playlist_lock::filter_add)) return;
                    if(list_target) {
                        metadb_handle_list current; manager->playlist_get_all_items(index,current);
                        if(!same_items(current,*original)) { console::warning("Modern Playlist: drop cancelled because destination contents changed while loading."); return; }
                    }
                } else index=manager->create_playlist_autoname();
                if(index==pfc::infinite_size) return;
                manager->playlist_undo_backup(index);
                manager->playlist_insert_items(index,before,incoming,bit_array_true());
                if(create) manager->set_active_playlist(index);
            } catch(const std::exception& e) { console::error(e.what()); }
        };
        if(local) {
            metadb_handle_list incoming; for(auto i:drag_indices_) incoming.add_item(drag_items_[i]);
            complete(incoming);
        } else {
            playlist_incoming_item_filter_v2::get()->process_dropped_files_async(data,
                playlist_incoming_item_filter_v2::op_flag_no_filter|playlist_incoming_item_filter_v2::op_flag_delay_ui,
                core_api::get_main_window(),process_locations_notify::create(complete));
        }
        return effect;
    }
    void register_track_drops() {
        for(HWND window:{list_,tabs_,add_}) {
            if(!drop_targets_.add(window,[this,window](IDataObject* data,DWORD keys,POINTL point,DWORD allowed,bool commit) {
                ui_element_instance::ptr keep_alive=this;
                return receive_track_drop(window,data,keys,point,allowed,commit);
            },[this] { clear_track_drop(); })) console::warning("Modern Playlist: could not register an OLE drop target.");
        }
    }
    void crop_tracks() {
        if(pending_ || !accepts_tracks(active_,playlist_lock::filter_remove)) return;
        const auto selected=selected_rows(); if(selected.empty()) return;
        bit_array_bittable mask(items_.get_count());
        bool changed=false;
        for(auto row:rows_) if(!std::binary_search(selected.begin(),selected.end(),row)) {
            mask.set(row,true); changed=true;
        }
        if(changed) {
            auto pm=playlist_manager::get(); pm->playlist_undo_backup(active_); pm->playlist_remove_items(active_,mask);
        }
    }
    void transfer_selection(const GUID& destination,bool replace,bool create) {
        if(pending_) return;
        metadb_handle_list tracks; for(auto i:selected_rows()) tracks.add_item(items_[i]);
        if(!tracks.get_count()) return;
        auto pm=playlist_manager_v5::get();
        auto target=create?pfc::infinite_size:pm->find_playlist_by_guid(destination);
        const auto operation=playlist_lock::filter_add|(replace?playlist_lock::filter_remove:0);
        if(!create && !accepts_tracks(target,operation)) return;
        // Snapshot first: creating a playlist synchronously invalidates this view.
        if(create) target=pm->create_playlist_autoname();
        if(target==pfc::infinite_size || !accepts_tracks(target,operation)) return;
        pm->playlist_undo_backup(target);
        if(replace && !pm->playlist_remove_items(target,bit_array_true())) return;
        pm->playlist_insert_items(target,pfc::infinite_size,tracks,bit_array_true());
        if(replace || create) pm->set_active_playlist(target);
    }
    void convert_selected_tags_chinese(bool to_traditional) {
        if(pending_ || destroying_) return;
        const auto fields=modern_playlist::parse_tag_field_list(core_.chinese_tag_convert_fields);
        if(fields.empty()) {
            show_status_notice(L"No tag fields configured for Chinese conversion.");
            return;
        }
        metadb_handle_list tracks;
        std::set<const void*> seen;
        for(auto i:selected_rows()) {
            if(i<items_.get_count() && seen.insert(items_[i].get_ptr()).second)
                tracks.add_item(items_[i]);
        }
        if(!tracks.get_count()) return;
        try {
            auto filter=fb2k::service_new<chinese_tag_filter>(fields,to_traditional);
            metadb_io_v2::get()->update_info_async(tracks,filter,hwnd_,metadb_io_v2::op_flag_delay_ui,nullptr);
        } catch(const std::exception& e) {
            popup_message::g_show(e.what(),"Modern Playlist: Chinese tag conversion failed");
        }
    }
    void track_menu(POINT pt) {
        if (pending_) return;
        ui_element_instance::ptr keep_alive=this;
        const auto selected=selected_rows();
        const auto epoch=content_epoch_;
        const bool any=!selected.empty();
        if (any) {
            if (!has_edit_context_) hold_selection(nullptr);
            metadb_handle_list handles;
            for (auto i:selected) handles.add_item(items_[i]);
            auto state=std::make_shared<mp_track_menu_state>();
            state->keep_alive=keep_alive;
            state->panel=this;
            state->epoch=epoch;
            state->playlist=active_;
            state->selected=selected;
            if (selected.size()>1 && playlist_allows(active_,playlist_lock::filter_reorder)) {
                mainmenu_manager_v2::ptr mm;
                if (mainmenu_manager_v2::tryGet(mm) && mm.is_valid()) {
                    mm->instantiate(mainmenu_groups::edit_part2_selection_sort);
                    state->sort_mm=mm;
                }
            }
            auto context=contextmenu_manager::g_create();
            {
                mp_track_menu_scope scope(state);
                context->init_context(handles,contextmenu_manager::flag_show_shortcuts);
            }
            HMENU menu=CreatePopupMenu();
            context->win32_build_menu(menu,0x4000,0x4000);
            const int command=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,pt.x,pt.y,0,hwnd_,nullptr);
            DestroyMenu(menu);
            if (command>=0x4000 && command<=0x7fff && !destroying_) {
                context->execute_by_id(unsigned(command-0x4000));
            }
            return;
        }
        // Empty playlist area (no selected tracks): show lightweight fallback menu.
        HMENU menu=CreatePopupMenu(), view=CreatePopupMenu();
        auto flags=[](bool allowed) -> UINT { return MF_STRING|(allowed?0:MF_GRAYED); };
        AppendMenuW(view,MF_STRING,13,L"Panel Settings…");
        AppendMenuW(view,MF_STRING|(core_.extra_line?MF_CHECKED:0),14,L"Show Row Extra-Line Infos");
        AppendMenuW(view,MF_STRING|(show_scrollbar_?MF_CHECKED:0),508,L"Show scrollbar");
        AppendMenuW(view,MF_STRING|(show_status_?MF_CHECKED:0),509,L"Show status bar");
        AppendMenuW(view,MF_STRING|(artwork_.enabled?MF_CHECKED:0),510,L"Enable cover background");
        AppendMenuW(view,MF_STRING|(show_header_?MF_CHECKED:0),9,L"Show column headers\tCtrl+T");
        append_search_menu(view); append_groups_menu(view);
        AppendMenuW(menu,MF_POPUP,reinterpret_cast<UINT_PTR>(view),L"View");
        AppendMenuW(menu,MF_STRING,12,L"Show playback queue");
        AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
        AppendMenuW(menu,flags(accepts_tracks(active_)),8,L"Paste\tCtrl+V");
        const int command=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,pt.x,pt.y,0,hwnd_,nullptr);
        DestroyMenu(menu);
        if (!command || destroying_) return;
        if (search_command(command)) return;
        if (pending_ || content_epoch_!=epoch) return;
        if (command==510) { toggle_background(); return; }
        if (command==509) { toggle_status(); return; }
        if (command==508) { show_scrollbar_=!show_scrollbar_; theme(); fit_columns(); return; }
        if (command==307) { edit_core_settings(2); return; }
        if (group_command(command)) return;
        switch(command) {
        case 8: paste_tracks(); break;
        case 9: toggle_header(); break;
        case 12: modern_playlist::show_playback_queue(); break;
        case 13: edit_core_settings(); break;
        case 14: core_.extra_line=!core_.extra_line; theme(); layout(); break;
        }
    }
    bool is_forced_autoplaylist(t_size playlist) const {
        auto pm=playlist_manager::get();
        return playlist<pm->get_playlist_count() &&
            autoplaylist_manager::get()->is_client_present(playlist) &&
            !playlist_allows(playlist,playlist_lock::filter_reorder);
    }
    void click_column_header(int logical) {
        if(logical<0 || static_cast<size_t>(logical)>=visible_columns_.size()) return;
        if(!pending_ && is_forced_autoplaylist(active_)) {
            show_status_notice(L"Autoplaylist (forced sorting)",true);
            return;
        }
        sort(logical);
    }
    void sort(int logical) {
        if (logical >= 0 && static_cast<size_t>(logical)<visible_columns_.size()) sort_column(visible_columns_[logical],true);
    }
    // Every sort reorders the tracks shown and leaves tracks hidden by a
    // search in their places, with one undo step.
    bool can_sort() const { return !pending_ && !filtered_rows_.empty() && playlist_allows(active_,playlist_lock::filter_reorder); }
    static bool sortable(const column& c) { return !c.state && c.ref!="Cover" && c.ref!="ArtistArt" && c.ref!="Index"; }
    void reorder_shown(const std::vector<t_size>& sorted) {
        auto order = modern_playlist::visible_order(filtered_rows_,sorted,items_.get_count());
        auto pm = playlist_manager::get(); pm->playlist_undo_backup(active_); pm->playlist_reorder_items(active_,order.data(),order.size());
    }
    void sort_by_script(const titleformat_object::ptr& script,int direction) {
        metadb_handle_list visible; for (auto i: filtered_rows_) visible.add_item(items_[i]);
        std::vector<t_size> sorted(filtered_rows_.size());
        metadb_handle_list_helper::sort_by_format_get_order(visible,sorted.data(),script,nullptr,direction);
        reorder_shown(sorted);
    }
    // By a column's sort format, hidden columns included. Clicking the sorted
    // column's header again reverses it; the Sort menu always sorts ascending.
    void sort_column(int col,bool toggle) {
        if (!can_sort() || col<0 || static_cast<size_t>(col)>=columns_.size() || !sortable(columns_[col])) return;
        sort_direction_ = toggle && sort_column_ == col ? -sort_direction_ : 1; sort_column_ = col;
        sort_by_script(columns_[col].sort_script,sort_direction_);
        InvalidateRect(header_,nullptr,TRUE);
    }
    // The Sort menu, in the track menu and under the search row's Sort button:
    // the template's group sorting while grouped, every sortable column in the
    // Columns menu's order, then file path, random and reversed order.
    void fill_sort_menu(HMENU menu) {
        const UINT allowed=MF_STRING|(can_sort()?0:MF_GRAYED);
        if(grouping_.active()) {
            AppendMenuW(menu,grouping_.patterns[grouping_.pattern].sort_order.empty()?MF_STRING|MF_GRAYED:allowed,600,L"Apply Group Sorting");
            AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
        }
        std::vector<std::wstring> names; std::vector<size_t> order;
        for(const auto& c:columns_) names.push_back(wide(c.title.c_str()));
        for(size_t i=0;i<columns_.size() && i<64;++i) if(sortable(columns_[i]) && columns_[i].show_in_sort) order.push_back(i);
        std::stable_sort(order.begin(),order.end(),[&](size_t a,size_t b) { return natural_less(names[a],names[b]); });
        for(const auto i:order) {
            auto label=L"Sort by "+names[i];
            for(size_t at=0;(at=label.find(L'&',at))!=std::wstring::npos;at+=2) label.insert(at,1,L'&');
            AppendMenuW(menu,allowed,610+UINT(i),label.c_str());
        }
        if(!order.empty()) AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
        AppendMenuW(menu,allowed,601,L"Sort by File Path");
        AppendMenuW(menu,allowed,602,L"Randomize");
        AppendMenuW(menu,allowed,603,L"Reverse");
    }
    bool sort_command(int command) {
        if(command<600 || command>=610+64 || (command>603 && command<610)) return false;
        if(command==600) { apply_group_sort(); return true; }
        if(command>=610) { sort_column(command-610,false); return true; }
        if(!can_sort()) return true;
        std::vector<t_size> sorted(filtered_rows_.size()); std::iota(sorted.begin(),sorted.end(),t_size(0));
        if(command==601) {
            titleformat_object::ptr path; titleformat_compiler::get()->compile_safe(path,"%path_sort%");
            sort_by_script(path,1);
        } else {
            if(command==602) std::shuffle(sorted.begin(),sorted.end(),std::mt19937(std::random_device{}()));
            else std::reverse(sorted.begin(),sorted.end());
            reorder_shown(sorted);
        }
        sort_column_=-1; sort_direction_=1; InvalidateRect(header_,nullptr,TRUE);
        return true;
    }
    void show_sort_menu() {
        if(pending_) refresh();
        if(!sort_tracks_ || destroying_) return;
        const auto epoch=content_epoch_; const auto playlist=active_;
        HMENU menu=CreatePopupMenu(); fill_sort_menu(menu);
        RECT button{}; GetWindowRect(sort_tracks_,&button);
        TPMPARAMS exclude{sizeof(exclude),button};
        sort_menu_open_=true; InvalidateRect(sort_tracks_,nullptr,FALSE);
        const int command=TrackPopupMenuEx(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON|TPM_RIGHTALIGN|TPM_TOPALIGN|TPM_VERTICAL,
            button.right,button.bottom,hwnd_,&exclude);
        sort_menu_open_=false; if(sort_tracks_) InvalidateRect(sort_tracks_,nullptr,FALSE);
        DestroyMenu(menu);
        if(!command || destroying_ || pending_ || content_epoch_!=epoch || active_!=playlist) return;
        sort_command(command);
    }
    void new_playlist() {
        auto pm = playlist_manager::get();
        const auto index = pm->create_playlist_autoname();
        if (index != pfc::infinite_size) pm->set_active_playlist(index);
    }
    bool playlist_allows(t_size index,t_uint32 operation) const {
        auto pm=playlist_manager::get();
        return index<pm->get_playlist_count() && !(pm->playlist_lock_get_filter_mask(index)&operation);
    }
    // F2, the tab menu and double-clicking a tab rename in place, in an edit
    // box over the tab's name. Without a visible strip, the dialog is used.
    void rename_playlist(t_size index) {
        if(!playlist_allows(index,playlist_lock::filter_rename) || modern_playlist::special_reserved(index)) return;
        end_rename(true);
        if(pending_) refresh();
        if(!begin_rename(index)) rename_playlist_dialog(index);
    }
    void rename_playlist_dialog(t_size index) {
        auto pm=playlist_manager_v5::get();
        if(!playlist_allows(index,playlist_lock::filter_rename) || modern_playlist::special_reserved(index)) return;
        const GUID id=pm->playlist_get_guid(index);
        pfc::string8 name; pm->playlist_get_name(index,name); dialog_data data; data.value=wide(name.c_str());
        dialog_theme theme; theme.focus_border=current_palette().highlight; data.theme=&theme;
        if(DialogBoxParamW(core_api::get_my_instance(),MAKEINTRESOURCEW(IDD_TEXT),hwnd_,dialog_proc,reinterpret_cast<LPARAM>(&data))!=IDOK) return;
        commit_rename(id,data.value);
    }
    // Locks are checked again here: they may change while the name is edited.
    void commit_rename(const GUID& id,const std::wstring& value) {
        auto pm=playlist_manager_v5::get(); const auto index=pm->find_playlist_by_guid(id);
        if(!playlist_allows(index,playlist_lock::filter_rename) || modern_playlist::special_reserved(index)) return;
        const auto text=utf8(value); pfc::string8 current; pm->playlist_get_name(index,current);
        if(!text.empty() && text!=current.c_str()) pm->playlist_rename(index,text.c_str(),text.size());
    }
    bool begin_rename(t_size index) {
        if(destroying_ || !tabs_ || !show_tabs_ || !IsWindowVisible(tabs_) || index>=tab_names_.size()) return false;
        RECT strip{}; GetClientRect(tabs_,&strip);
        if(strip.bottom<font_height(tabs_font_)+2) return false; // The strip is clipped too short to type in.
        cancel_tab_drag();
        manager_.reveal(int(index)); update_arrows();
        pfc::string8 name; playlist_manager::get()->playlist_get_name(index,name);
        const HWND edit=CreateWindowExW(0,L"EDIT",wide(name.c_str()).c_str(),WS_CHILD|ES_AUTOHSCROLL,0,0,0,0,
            tabs_,nullptr,core_api::get_my_instance(),nullptr);
        if(!edit) return false;
        rename_focus_=GetFocus(); rename_guid_=playlist_manager_v5::get()->playlist_get_guid(index); rename_edit_=edit;
        SendMessageW(edit,WM_SETFONT,reinterpret_cast<WPARAM>(tabs_font_),FALSE);
        SendMessageW(edit,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(scale(2),scale(2)));
        if(themed_dark_==1) SetWindowTheme(edit,L"DarkMode_CFD",nullptr);
        SetWindowSubclass(edit,rename_proc,1,reinterpret_cast<DWORD_PTR>(this));
        position_rename(); if(!rename_edit_) return true; // Its tab vanished; nothing to edit.
        SetFocus(edit); SendMessageW(edit,EM_SETSEL,0,-1);
        InvalidateRect(tabs_,nullptr,FALSE);
        return true;
    }
    // Place the box over its tab's name, widening it to the typed text up to the
    // longest tab width, and the frame around it. The box ends when the strip is
    // hidden or the playlist is gone.
    void position_rename() {
        if(!rename_edit_ || pending_ || destroying_) return;
        const auto index=playlist_manager_v5::get()->find_playlist_by_guid(rename_guid_);
        RECT tab{};
        if(!show_tabs_ || !IsWindowVisible(tabs_) || index>=tab_names_.size() || !tab_rect(int(index),&tab)) { end_rename(true); return; }
        const RECT content=tab_content_rect(tab);
        const RECT label=tab_label_rect(content,tab_icon_count(int(index),playing_playlist()));
        RECT strip{}; GetClientRect(tabs_,&strip);
        const auto text=window_text(rename_edit_); SIZE extent{};
        if(HDC dc=GetDC(rename_edit_)) {
            const auto old=SelectObject(dc,tabs_font_);
            GetTextExtentPoint32W(dc,text.c_str(),int(text.size()),&extent);
            SelectObject(dc,old); ReleaseDC(rename_edit_,dc);
        }
        const int margin=scale(2), pad=scale(2), font=font_height(tabs_font_);
        const int left=std::max(1,int(label.left)-margin);
        const int least=int(label.right-label.left)+2*margin;
        const int width=std::min(std::clamp(int(extent.cx)+2*margin+scale(4),least,std::max(least,scale(240))),int(strip.right)-left-1);
        const int height=std::min(font,int(content.bottom-content.top)-2*(pad+1));
        const int top=int(content.top)+(int(content.bottom-content.top)-height)/2;
        RECT frame{left-1,top-pad-1,left+width+1,top+height+pad+1};
        if(width<=0 || height<=0) frame={};
        RECT current{}; GetWindowRect(rename_edit_,&current); MapWindowPoints(nullptr,tabs_,reinterpret_cast<POINT*>(&current),2);
        const RECT wanted{left,top,left+std::max(0,width),top+std::max(0,height)};
        if(!EqualRect(&frame,&rename_frame_)) { rename_frame_=frame; InvalidateRect(tabs_,nullptr,FALSE); }
        if(EqualRect(&current,&wanted) && IsWindowVisible(rename_edit_)) return;
        const bool grew=IsWindowVisible(rename_edit_) && wanted.right-wanted.left>current.right-current.left;
        SetWindowPos(rename_edit_,HWND_TOP,wanted.left,wanted.top,wanted.right-wanted.left,wanted.bottom-wanted.top,
            SWP_NOACTIVATE|(IsRectEmpty(&frame)?SWP_HIDEWINDOW:SWP_SHOWWINDOW));
        if(grew && int(extent.cx)+2*margin<=width) {
            // Typing scrolled the narrower box; show the whole name from its start.
            DWORD first=0,last=0; SendMessageW(rename_edit_,EM_GETSEL,reinterpret_cast<WPARAM>(&first),reinterpret_cast<LPARAM>(&last));
            SendMessageW(rename_edit_,EM_SETSEL,0,0); SendMessageW(rename_edit_,EM_SETSEL,first,last);
        }
    }
    void end_rename(bool commit) {
        const HWND edit=rename_edit_; if(!edit) return;
        rename_edit_=nullptr; rename_frame_={};
        commit=commit && !destroying_;
        const auto text=commit?window_text(edit):std::wstring{}; const GUID id=rename_guid_;
        // Enter or Escape returns focus to where renaming started.
        if(GetFocus()==edit && !destroying_) {
            const HWND back=rename_focus_;
            SetFocus(back && back!=edit && IsWindowVisible(back) && (back==hwnd_ || IsChild(hwnd_,back))?back:
                IsWindowVisible(tabs_)?tabs_:list_);
        }
        DestroyWindow(edit);
        if(tabs_) InvalidateRect(tabs_,nullptr,FALSE);
        if(commit) commit_rename(id,text);
    }
    // The native edit supplies typing, caret movement, selection by keyboard,
    // mouse drag and double-click, Ctrl+C/V/X/Z, its context menu and IME.
    // This handles only the keys that finish the edit, plus Ctrl+A and
    // Ctrl+Backspace, which a single-line edit box does not provide.
    static LRESULT CALLBACK rename_proc(HWND wnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR data) {
        auto* self=reinterpret_cast<playlist_view*>(data);
        switch(msg) {
        case WM_NCDESTROY:
            RemoveWindowSubclass(wnd,rename_proc,id);
            if(self->rename_edit_==wnd) { self->rename_edit_=nullptr; self->rename_frame_={}; } // Destroyed with the strip.
            break;
        // Keep Enter, Escape and Tab away from the host's dialog navigation.
        case WM_GETDLGCODE: return DefSubclassProc(wnd,msg,wp,lp)|DLGC_WANTALLKEYS;
        case WM_KEYDOWN: {
            const bool control=(GetKeyState(VK_CONTROL)&0x8000)!=0, alt=(GetKeyState(VK_MENU)&0x8000)!=0;
            if(wp==VK_RETURN || wp==VK_TAB) { self->end_rename(true); return 0; }
            if(wp==VK_ESCAPE) { self->end_rename(false); return 0; }
            if(control && !alt && wp=='A') { SendMessageW(wnd,EM_SETSEL,0,-1); return 0; }
            if(control && !alt && wp==VK_BACK) {
                DWORD first=0,last=0; SendMessageW(wnd,EM_GETSEL,reinterpret_cast<WPARAM>(&first),reinterpret_cast<LPARAM>(&last));
                if(first==last) {
                    // Delete back to the start of the previous word.
                    const auto text=window_text(wnd); size_t start=std::min<size_t>(first,text.size());
                    while(start && (text[start-1]==L' ' || text[start-1]==L'\t')) --start;
                    while(start && text[start-1]!=L' ' && text[start-1]!=L'\t') --start;
                    SendMessageW(wnd,EM_SETSEL,start,last);
                }
                SendMessageW(wnd,EM_REPLACESEL,TRUE,reinterpret_cast<LPARAM>(L""));
                return 0;
            }
            break;
        }
        // The keys above still produce characters; never type or beep for them.
        case WM_CHAR: if(wp==VK_RETURN || wp==L'\n' || wp==VK_TAB || wp==VK_ESCAPE || wp==1 || wp==127) return 0; break;
        // Clicking elsewhere or switching windows keeps the typed name.
        case WM_KILLFOCUS:
            if(self->hwnd_) PostMessageW(self->hwnd_,rename_message,reinterpret_cast<WPARAM>(wnd),0);
            self->release_selection(reinterpret_cast<HWND>(wp));
            break;
        }
        return DefSubclassProc(wnd,msg,wp,lp);
    }
    void create_autoplaylist(const autoplaylist_data& data,t_size before) {
        auto pm=playlist_manager_v5::get();
        // Validate before creating anything, including predefined queries.
        create_query_filter(data.query.c_str());
        if(before==0 && modern_playlist::library_pinned(0)) before=1;
        const auto index=pm->create_playlist(data.name.c_str(),data.name.size(),before);
        if(index==pfc::infinite_size) return;
        try { autoplaylist_manager::get()->add_client_simple(data.query.c_str(),data.sort.c_str(),index,data.force?autoplaylist_flag_sort:0); }
        catch(...) { pm->remove_playlist(index); throw; }
        pm->set_active_playlist(index);
    }
    void update_manager_status() {
        auto pm=playlist_manager::get();
        const auto active=pm->get_active_playlist();
        const bool valid=active<pm->get_playlist_count();
        const size_t total=valid?pm->playlist_get_item_count(active):0;
        size_t selected=0, shown=total;
        if(valid && active==active_ && !pending_ && total>0 && items_.get_count()==total) {
            if(!search_settings_.scope && !applied_query_.empty()) shown=filtered_rows_.size();
            bit_array_bittable mask(items_.get_count());
            pm->playlist_get_selection_mask(active_,mask);
            for(const auto row:filtered_rows_) if(mask[row]) ++selected;
        }
        const auto text=modern_playlist::manager_status_text(valid,total,selected,shown);
        if(window_text(status_)!=text) SetWindowTextW(status_,text.c_str());
        const bool sortable=pm->get_playlist_count()>(modern_playlist::library_pinned(0)?2U:1U);
        EnableWindow(sort_az_,sortable); EnableWindow(sort_za_,sortable);
    }
    void show_status_notice(std::wstring text,bool lock_icon=false,unsigned duration_ms=status_notice_ms) {
        if(destroying_ || !hwnd_) return;
        divider_lock_notice_active_=false;
        KillTimer(hwnd_,zoom_indicator_timer); zoom_shown_=false;
        status_notice_=std::move(text); status_notice_lock_=lock_icon;
        SetTimer(hwnd_,status_notice_timer,duration_ms,nullptr);
        if(status_) InvalidateRect(status_,nullptr,FALSE);
    }
    void set_divider_lock_notice(bool active) {
        if(active==divider_lock_notice_active_) return;
        divider_lock_notice_active_=active;
        if(active) {
            if(hwnd_) { KillTimer(hwnd_,zoom_indicator_timer); KillTimer(hwnd_,status_notice_timer); }
            zoom_shown_=false;
            status_notice_=L"Column width locked"; status_notice_lock_=true;
            if(status_) InvalidateRect(status_,nullptr,FALSE);
        } else {
            hide_status_notice();
        }
    }
    void hide_status_notice() {
        divider_lock_notice_active_=false;
        if(hwnd_) KillTimer(hwnd_,status_notice_timer);
        if(status_notice_.empty() && !status_notice_lock_) return;
        status_notice_.clear(); status_notice_lock_=false;
        if(status_) InvalidateRect(status_,nullptr,FALSE);
    }
    void sort_playlists(bool ascending) {
        cancel_tab_drag();
        auto pm=playlist_manager::get();
        std::vector<std::wstring> names;
        for(t_size i=0;i<pm->get_playlist_count();++i) { pfc::string8 name; pm->playlist_get_name(i,name); names.push_back(wide(name.c_str())); }
        const modern_playlist::explorer_name_compare compare;
        const auto order=modern_playlist::manager_name_order(names.size(),modern_playlist::library_pinned(0),[&](size_t a,size_t b) {
            const int comparison=compare(names[a],names[b]);
            return ascending?comparison<0:comparison>0;
        });
        pm->reorder(order.data(),order.size());
    }
    static void offset_menu_ids(HMENU menu,unsigned id_base) {
        if(!menu || !id_base) return;
        const int count=GetMenuItemCount(menu);
        for(int i=0;i<count;++i) {
            MENUITEMINFOW info{sizeof(info)}; info.fMask=MIIM_ID|MIIM_SUBMENU|MIIM_FTYPE;
            if(!GetMenuItemInfoW(menu,UINT(i),TRUE,&info)) continue;
            if(info.hSubMenu) offset_menu_ids(info.hSubMenu,id_base);
            else if(!(info.fType&MFT_SEPARATOR) && info.wID!=UINT(-1)) {
                info.fMask=MIIM_ID; info.wID+=id_base;
                SetMenuItemInfoW(menu,UINT(i),TRUE,&info);
            }
        }
    }
    static void append_menu_items(HMENU dest,HMENU source) {
        while(GetMenuItemCount(source)>0) {
            wchar_t text[512]{};
            MENUITEMINFOW info{sizeof(info)};
            info.fMask=MIIM_FTYPE|MIIM_STATE|MIIM_ID|MIIM_SUBMENU|MIIM_STRING;
            info.dwTypeData=text; info.cch=512;
            if(!GetMenuItemInfoW(source,0,TRUE,&info)) {
                RemoveMenu(source,0,MF_BYPOSITION);
                continue;
            }
            // Detach before inserting so any submenu handle transfers ownership to dest.
            RemoveMenu(source,0,MF_BYPOSITION);
            if(info.fType&MFT_SEPARATOR) {
                AppendMenuW(dest,MF_SEPARATOR,0,nullptr);
                continue;
            }
            if(info.hSubMenu) info.fMask&=~MIIM_ID;
            else info.fMask&=~MIIM_SUBMENU;
            InsertMenuItemW(dest,UINT(GetMenuItemCount(dest)),TRUE,&info);
        }
    }
    void tab_menu(POINT pt) {
        menu_context ctx;
        HMENU menu=CreatePopupMenu();
        build_tab_menu(menu,pt,0,ctx);
        const int command=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,pt.x,pt.y,0,hwnd_,nullptr); DestroyMenu(menu);
        if(!command) return;
        execute_tab_menu_command(command,ctx);
    }
    void build_tab_menu(HMENU target_menu,POINT pt,unsigned id_base,menu_context& ctx) {
        end_rename(true);
        if(pending_) refresh();
        POINT local=pt; ScreenToClient(tabs_,&local);
        auto pm=playlist_manager_v5::get();
        int index=show_tabs_?tab_hit(local):-1;
        ctx.tab_index=index;
        ctx.tab_guid=index>=0?pm->playlist_get_guid(index):GUID{};
        const bool automatic=index>=0 && autoplaylist_manager::get()->is_client_present(index);
        const bool reserved=index>=0 && modern_playlist::special_reserved(index);
        auto flags=[&](t_uint32 mask,bool normal=false) -> UINT {
            return MF_STRING|((index<0 || !playlist_allows(index,mask) || (normal && reserved))?MF_GRAYED:0);
        };
        HMENU menu=id_base?CreatePopupMenu():target_menu;
        HMENU create=CreatePopupMenu(), presets=CreatePopupMenu();
        AppendMenuW(create,MF_STRING,1,L"New Playlist\tCtrl+N");
        AppendMenuW(create,MF_STRING,6,L"New Autoplaylist...");
        const char* names[]={"Tracks never played","Tracks played in the last 5 days","Tracks unrated","Tracks rated 3 to 5","Tracks rated 4","Tracks rated 5","Loved Tracks"};
        for(int i=0;i<7;++i) AppendMenuW(presets,MF_STRING,100+i,wide(names[i]).c_str());
        AppendMenuW(create,MF_POPUP,reinterpret_cast<UINT_PTR>(presets),L"Pre-defined Autoplaylist");
        AppendMenuW(create,MF_SEPARATOR,0,nullptr);
        using kind=modern_playlist::special_playlist;
        AppendMenuW(create,MF_STRING|(modern_playlist::special_enabled(kind::library)?MF_CHECKED:0),20,L"Media Library (first playlist)");
        AppendMenuW(create,MF_STRING|(modern_playlist::special_enabled(kind::history)?MF_CHECKED:0),21,L"Historic (played tracks)");
        AppendMenuW(create,MF_STRING|(modern_playlist::special_enabled(kind::queue)?MF_CHECKED:0),22,L"Queue Content (read-only)");
        AppendMenuW(menu,MF_POPUP,reinterpret_cast<UINT_PTR>(create),index>=0?L"Insert...":L"Add...");
        AppendMenuW(menu,MF_STRING,7,L"Load a Playlist...");
        AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
        if(index>=0) {
            AppendMenuW(menu,MF_STRING|(accepts_tracks(index)?0:MF_GRAYED),11,L"Add files...");
            AppendMenuW(menu,MF_STRING|(accepts_tracks(index)?0:MF_GRAYED),12,L"Add folder...");
            AppendMenuW(menu,flags(playlist_lock::filter_rename,true),2,L"Rename\tF2");
            AppendMenuW(menu,MF_STRING|(modern_playlist::can_close_playlist(index)?0:MF_GRAYED),3,L"Remove");
            // One lock covers item edits, renaming and removal. Autoplaylists and
            // playlists another owner has locked cannot take it.
            AppendMenuW(menu,MF_STRING|(modern_playlist::user_locked(index)?MF_CHECKED:0)|
                (modern_playlist::can_toggle_user_lock(index)?0:MF_GRAYED),27,L"Lock");
            AppendMenuW(menu,MF_STRING,9,L"Duplicate");
            AppendMenuW(menu,MF_STRING,8,L"Save this Playlist...");
            if(automatic) {
                auto client=autoplaylist_manager::get()->query_client(index);
                autoplaylist_client_v2::ptr v2; const bool supported=!client->service_query_t(v2) || v2->show_ui_available();
                AppendMenuW(menu,MF_STRING|((!supported || reserved)?MF_GRAYED:0),10,L"Autoplaylist properties...");
            }
            if(grouping_.playlist_filter) {
                AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
                HMENU filter_menu=CreatePopupMenu();
                pfc::string8 raw_name; pm->playlist_get_name(index,raw_name);
                const auto order=group_list_order(grouping_.patterns);
                const auto assigned=modern_playlist::inspect_playlist_filter(grouping_.patterns,raw_name.c_str(),order);
                const bool has_exact=assigned.match==modern_playlist::playlist_filter_match::exact;
                if(has_exact) {
                    AppendMenuW(filter_menu,MF_STRING,399,L"Remove Playlist Filter");
                    AppendMenuW(filter_menu,MF_SEPARATOR,0,nullptr);
                }
                const UINT first_pos=has_exact?2U:0U;
                UINT checked_pos=UINT(-1), count=0;
                for(size_t slot=0;slot<order.size() && slot<64;++slot) {
                    const size_t p=order[slot];
                    auto label=wide(grouping_.patterns[p].label.c_str());
                    for(size_t at=0;(at=label.find(L'&',at))!=std::wstring::npos;at+=2) label.insert(at,1,L'&');
                    if(has_exact && assigned.pattern==p) checked_pos=first_pos+count;
                    AppendMenuW(filter_menu,MF_STRING,400+UINT(p),label.c_str());
                    ++count;
                }
                if(checked_pos!=UINT(-1) && count>0) CheckMenuRadioItem(filter_menu,first_pos,first_pos+count-1,checked_pos,MF_BYPOSITION);
                AppendMenuW(menu,MF_POPUP,reinterpret_cast<UINT_PTR>(filter_menu),L"Set Group Playlist Filter");
            }
            AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
            const bool pin=modern_playlist::library_pinned(index);
            AppendMenuW(menu,MF_STRING|((pin || index==0 || modern_playlist::library_pinned(index-1))?MF_GRAYED:0),4,L"Move left");
            AppendMenuW(menu,MF_STRING|((pin || size_t(index+1)>=pm->get_playlist_count())?MF_GRAYED:0),5,L"Move right");
        }
        AppendMenuW(menu,MF_STRING,23,L"Sort playlists by name (ascending)");
        AppendMenuW(menu,MF_STRING,24,L"Sort playlists by name (descending)");
        AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
        AppendMenuW(menu,MF_STRING,26,L"Panel Settings...");
        if(id_base) {
            offset_menu_ids(menu,id_base);
            append_menu_items(target_menu,menu);
            DestroyMenu(menu);
        }
    }
    void execute_tab_menu_command(int command,const menu_context& ctx) {
        if(!command || destroying_) return;
        const int index=ctx.tab_index;
        const GUID target=ctx.tab_guid;
        auto pm=playlist_manager_v5::get();
        using kind=modern_playlist::special_playlist;
        const char* names[]={"Tracks never played","Tracks played in the last 5 days","Tracks unrated","Tracks rated 3 to 5","Tracks rated 4","Tracks rated 5","Loved Tracks"};
        const char* queries[]={"%play_count% MISSING OR %play_count% IS 0","%last_played% DURING LAST 5 DAYS","%rating% MISSING OR %rating% IS 0","%rating% GREATER 2 AND %rating% LESS 6","%rating% IS 4","%rating% IS 5","%mood% GREATER 0"};
        if(command==26) { edit_core_settings(3); return; }
        const auto resolved=index>=0?pm->find_playlist_by_guid(target):pfc::infinite_size;
        if(command>=20 && command<=22) { modern_playlist::toggle_special(command==20?kind::library:command==21?kind::history:kind::queue); return; }
        if(command==23 || command==24) { sort_playlists(command==23); return; }
        if(command==7) { standard_commands::main_load_playlist(); return; }
        if(index>=0 && resolved==pfc::infinite_size) return;
        auto before=resolved;
        if(command==1) {
            if(before==0 && modern_playlist::library_pinned(0)) before=1;
            auto created=pm->create_playlist_autoname(before); if(created!=pfc::infinite_size) pm->set_active_playlist(created); return;
        }
        if(command==6 || (command>=100 && command<107)) {
            autoplaylist_data data;
            dialog_theme theme; theme.focus_border=current_palette().highlight; data.theme=&theme;
            if(command>=100) { data.name=names[command-100]; data.query=queries[command-100]; if(command==101) data.sort="%last_played%"; }
            else if(DialogBoxParamW(core_api::get_my_instance(),MAKEINTRESOURCEW(IDD_AUTOPLAYLIST),hwnd_,autoplaylist_dialog,reinterpret_cast<LPARAM>(&data))!=IDOK) return;
            before=index>=0?pm->find_playlist_by_guid(target):pfc::infinite_size;
            if(index>=0 && before==pfc::infinite_size) return;
            // Say why nothing was created, instead of only in the console.
            try { create_autoplaylist(data,before); }
            catch(const std::exception& error) { popup_message::g_show(error.what(),"Modern Playlist: autoplaylist not created"); }
            return;
        }
        if(resolved==pfc::infinite_size) return;
        if(command==399 && grouping_.playlist_filter) {
            pfc::string8 raw_name; pm->playlist_get_name(resolved,raw_name);
            if(modern_playlist::clear_playlist_filter(grouping_.patterns,raw_name.c_str()) && resolved==active_) {
                apply_filter_next_=true; refresh(false);
            }
            return;
        }
        if(command>=400 && command<464 && grouping_.playlist_filter) {
            pfc::string8 raw_name; pm->playlist_get_name(resolved,raw_name);
            if(modern_playlist::assign_playlist_filter(grouping_.patterns,size_t(command-400),raw_name.c_str()) && resolved==active_) {
                apply_filter_next_=true; refresh(false);
            }
            return;
        }
        if(command==2) rename_playlist(resolved);
        if(command==3) modern_playlist::close_playlist(resolved);
        if(command==27) modern_playlist::toggle_user_lock(resolved);
        if((command==4 || command==5) && !modern_playlist::library_pinned(resolved)) {
            const auto to=command==4?(resolved?resolved-1:resolved):std::min(resolved+1,pm->get_playlist_count()-1);
            if(!modern_playlist::library_pinned(to)) { auto order=modern_playlist::move_order(pm->get_playlist_count(),resolved,to); pm->reorder(order.data(),order.size()); }
        }
        if(command==9) {
            metadb_handle_list tracks; pm->playlist_get_all_items(resolved,tracks);
            pfc::string8 name; pm->playlist_get_name(resolved,name); name << " (copy)";
            const auto copy=pm->create_playlist(name.c_str(),name.length(),resolved+1);
            if(copy!=pfc::infinite_size) { pm->playlist_insert_items(copy,0,tracks,bit_array_false()); pm->set_active_playlist(copy); }
        }
        if(command==10 && !modern_playlist::special_reserved(resolved) && autoplaylist_manager::get()->is_client_present(resolved))
            autoplaylist_manager::get()->query_client(resolved)->show_ui(resolved);
        if(command==8 || ((command==11 || command==12) && accepts_tracks(resolved))) {
            // Host commands address the active playlist; activate the actual menu target first.
            pm->set_active_playlist(resolved);
            if(command==8) standard_commands::main_save_playlist();
            if(command==11) standard_commands::main_add_files();
            if(command==12) standard_commands::main_add_directory();
        }
    }
    bool group_pattern_locked() const {
        if(!grouping_.enabled || !grouping_.playlist_filter) return false;
        auto pm=playlist_manager::get(); if(active_>=pm->get_playlist_count()) return false;
        pfc::string8 name; pm->playlist_get_name(active_,name);
        return modern_playlist::assigned_pattern(grouping_.patterns,name.c_str(),group_list_order(grouping_.patterns))<grouping_.patterns.size();
    }
    void append_groups_menu(HMENU menu) {
        HMENU groups=CreatePopupMenu(), patterns=CreatePopupMenu();
        AppendMenuW(groups,MF_STRING|(grouping_.enabled?MF_CHECKED:0),300,L"Enable Groups");
        AppendMenuW(groups,MF_STRING|(grouping_.playlist_filter?MF_CHECKED:0),301,L"Enable Playlist Filter");
        AppendMenuW(groups,MF_STRING|(grouping_.artwork_in_header?MF_CHECKED:0),312,L"Display artwork in group headers");
        // An assigned pattern grays the choices, not the submenu, so the
        // pattern in use stays visible with its radio mark.
        const bool assigned=group_pattern_locked();
        const auto order=group_list_order(grouping_.patterns);
        UINT current=0;
        for(UINT position=0;position<order.size();++position) {
            const auto i=order[position]; if(i==grouping_.pattern) current=position;
            AppendMenuW(patterns,MF_STRING|(assigned?MF_GRAYED:0),400+i,wide(grouping_.patterns[i].label.c_str()).c_str());
        }
        if(!order.empty()) CheckMenuRadioItem(patterns,0,UINT(order.size()-1),current,MF_BYPOSITION);
        AppendMenuW(groups,MF_POPUP,reinterpret_cast<UINT_PTR>(patterns),L"Change Group Pattern");
        AppendMenuW(groups,MF_STRING|(grouping_.patterns[grouping_.pattern].show_headers && playlist_allows(active_,playlist_lock::filter_reorder)?0:MF_GRAYED),302,L"Apply Group Sorting");
        AppendMenuW(groups,MF_STRING,303,L"Collapse All"); AppendMenuW(groups,MF_STRING,304,L"Expand All");
        AppendMenuW(groups,MF_STRING|(grouping_.collapse_default?MF_CHECKED:0),305,L"Collapse groups by default");
        AppendMenuW(groups,MF_STRING|(grouping_.autocollapse?MF_CHECKED:0),306,L"Auto-collapse non-playing groups");
        // Opens the inline template editor on Panel Settings -> Groups.
        AppendMenuW(groups,MF_SEPARATOR,0,nullptr);
        AppendMenuW(groups,MF_STRING,307,L"More...");
        AppendMenuW(menu,MF_POPUP,reinterpret_cast<UINT_PTR>(groups),L"Groups");
    }
    void apply_group_sort() {
        if(pending_ || !grouping_.patterns[grouping_.pattern].show_headers || filtered_rows_.empty() || grouping_.patterns[grouping_.pattern].sort_order.empty()) return;
        auto pm=playlist_manager::get();
        if(pm->playlist_lock_get_filter_mask(active_)&playlist_lock::filter_reorder) { show_status_notice(L"This playlist does not allow reordering."); return; }
        metadb_handle_list tracks; for(auto i:filtered_rows_) tracks.add_item(items_[i]);
        std::vector<t_size> sorted(filtered_rows_.size());
        metadb_handle_list_helper::sort_by_format_get_order(tracks,sorted.data(),group_sort_,nullptr,1);
        auto order=modern_playlist::visible_order(filtered_rows_,sorted,items_.get_count());
        bool changed=false; for(size_t i=0;i<order.size();++i) if(order[i]!=i) { changed=true; break; }
        sort_column_=-1; InvalidateRect(header_,nullptr,FALSE);
        if(changed) { pm->playlist_undo_backup(active_); pm->playlist_reorder_items(active_,order.data(),order.size()); }
    }
    bool group_command(int command) {
        if(!((command>=300 && command<=306) || command==312 || (command>=400 && command<464))) return false;
        if(command==312) {
            grouping_.artwork_in_header=!grouping_.artwork_in_header;
            refresh(false); return true;
        }
        search_reveal_=pfc::infinite_size;
        if(command>=400) {
            if(size_t(command-400)>=grouping_.patterns.size() || group_pattern_locked()) return true;
            grouping_.pattern=command-400; group_base_pattern_=grouping_.pattern; grouping_.enabled=true; grouping_.filter_matched=false;
            // Manual selection stays in effect until the next filter evaluation.
            collapsed_.clear(); compile_columns();
            const bool filter=grouping_.playlist_filter; grouping_.playlist_filter=false; refresh(); grouping_.playlist_filter=filter;
            if(grouping_.active()) apply_group_sort();
            return true;
        }
        if(command==300) { grouping_.enabled=!grouping_.enabled; apply_filter_next_=grouping_.enabled; }
        else if(command==301) { grouping_.playlist_filter=!grouping_.playlist_filter; apply_filter_next_=true; }
        else if(command==302) { apply_group_sort(); return true; }
        else if(command==303 || command==304) {
            for(const auto& id:group_ids_) collapsed_[id]=command==303;
        } else if(command==305) { grouping_.collapse_default=!grouping_.collapse_default; collapsed_.clear(); }
        else if(command==306) { grouping_.autocollapse=!grouping_.autocollapse; collapsed_.clear(); }
        else return false;
        refresh(); return true;
    }
    void column_menu(POINT pt) {
        menu_context ctx;
        HMENU menu=CreatePopupMenu();
        build_column_menu(menu,pt,0,ctx);
        int command=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,pt.x,pt.y,0,hwnd_,nullptr);
        DestroyMenu(menu);
        if (!command || destroying_) return;
        execute_column_menu_command(command,ctx);
    }
    void build_column_menu(HMENU target_menu,POINT pt,unsigned id_base,menu_context& ctx) {
        if (pending_) refresh();
        ctx.menu_playlist=active_;
        ctx.epoch=playlist_epoch_;
        capture_columns();
        // More... opens the Columns page on the header under the pointer.
        int clicked_column=-1;
        if(header_ && IsWindowVisible(header_)) {
            HDHITTESTINFO hit{}; hit.pt=pt; ScreenToClient(header_,&hit.pt);
            const int logical=int(SendMessageW(header_,HDM_HITTEST,0,reinterpret_cast<LPARAM>(&hit)));
            if(logical>=0 && (hit.flags&HHT_ONHEADER) && size_t(logical)<visible_columns_.size()) clicked_column=visible_columns_[logical];
        }
        ctx.clicked_column=clicked_column;
        HMENU menu=id_base?CreatePopupMenu():target_menu;
        HMENU column_items=CreatePopupMenu(), header_items=CreatePopupMenu();
        // Sort a menu-only index independently of the saved column layout, so
        // the order also survives changes to visibility and header placement.
        std::vector<std::wstring> column_names;
        for(const auto& c:columns_) column_names.push_back(wide(c.title.c_str()));
        std::vector<size_t> menu_order(columns_.size());
        std::iota(menu_order.begin(),menu_order.end(),size_t(0));
        std::stable_sort(menu_order.begin(),menu_order.end(),[&](size_t a,size_t b) {
            return natural_less(column_names[a],column_names[b]);
        });
        const auto enabled_count=std::count_if(columns_.begin(),columns_.end(),[](const auto& c){return c.visible;});
        ctx.enabled_columns=size_t(enabled_count);
        for (const size_t i:menu_order) {
            const UINT flags=MF_STRING|(columns_[i].visible?MF_CHECKED:0)|
                (columns_[i].visible && enabled_count==1?MF_GRAYED:0);
            AppendMenuW(column_items,flags,100+i,column_names[i].c_str());
        }
        AppendMenuW(column_items,MF_SEPARATOR,0,nullptr);
        AppendMenuW(column_items,MF_STRING,15,L"More...");
        AppendMenuW(header_items,MF_STRING|(show_header_?MF_CHECKED:0),11,L"Show column headers\tCtrl+T");
        AppendMenuW(header_items,MF_STRING|(headers_follow_alignment_?MF_CHECKED:0),12,L"Headers follow content alignment");
        AppendMenuW(header_items,MF_STRING|(header_bold_?MF_CHECKED:0),17,L"Bold column headers");
        AppendMenuW(header_items,MF_STRING|(show_tabs_?MF_CHECKED:0),5,L"Show playlist tabs\tTab");
        AppendMenuW(header_items,MF_STRING|(manager_bottom_?MF_CHECKED:0),14,L"Playlist manager below playlist");
        AppendMenuW(menu,MF_STRING,8,L"Panel Settings…");
        AppendMenuW(menu,MF_STRING|(core_.extra_line?MF_CHECKED:0),7,L"Show Row Extra-Line Infos");
        AppendMenuW(menu,MF_STRING|(show_scrollbar_?MF_CHECKED:0),508,L"Show scrollbar");
        AppendMenuW(menu,MF_STRING|(show_status_?MF_CHECKED:0),509,L"Show status bar");
        append_search_menu(menu);
        AppendMenuW(menu,MF_STRING|(artwork_.enabled?MF_CHECKED:0),510,L"Enable cover background");
        AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
        AppendMenuW(menu,MF_STRING|(play_control::get()->is_playing()?0:MF_GRAYED),9,L"Show NOW Playing");
        AppendMenuW(menu,MF_STRING,16,L"Refresh artwork\tF5");
        AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
        AppendMenuW(menu,MF_POPUP,reinterpret_cast<UINT_PTR>(header_items),L"Header Bar");
        append_groups_menu(menu);
        AppendMenuW(menu,MF_POPUP,reinterpret_cast<UINT_PTR>(column_items),L"Columns");
        if(id_base) {
            offset_menu_ids(menu,id_base);
            append_menu_items(target_menu,menu);
            DestroyMenu(menu);
        }
    }
    void execute_column_menu_command(int command,const menu_context& ctx) {
        if (!command || destroying_) return;
        if(search_command(command)) return; // Search remains available during playlist updates.
        if (ctx.epoch!=playlist_epoch_ || ctx.menu_playlist!=active_ || pending_) return;
        if(command==510) { toggle_background(); return; }
        if(command==509) { toggle_status(); return; }
        if(command==508) { show_scrollbar_=!show_scrollbar_; theme(); fit_columns(); return; }
        if(command==307) { edit_core_settings(2); return; }
        if(group_command(command)) return;
        if (command==5) { toggle_tabs(); return; }
        if (command==14) {
            cancel_tab_drag(); hovered_tab_=-1; hovered_close_=false;
            SendMessageW(hwnd_,WM_SETREDRAW,FALSE,0);
            manager_bottom_=!manager_bottom_; clear_surface(); layout();
            SendMessageW(hwnd_,WM_SETREDRAW,TRUE,0);
            invalidate_all();
            RedrawWindow(hwnd_,nullptr,nullptr,RDW_INVALIDATE|RDW_ALLCHILDREN|RDW_UPDATENOW);
            return;
        }
        if (command==7) { core_.extra_line=!core_.extra_line; theme(); layout(); return; }
        if (command==16) { refresh_artwork(false,true,true); return; }
        if (command==8) { edit_core_settings(); return; }
        if (command==15) { edit_core_settings(1,ctx.clicked_column); return; }
        if (command==9) { show_now_playing(true); return; }
        if (command==11) { toggle_header(); return; }
        if (command==12) { headers_follow_alignment_=!headers_follow_alignment_; InvalidateRect(header_,nullptr,FALSE); return; }
        if (command==17) { header_bold_=!header_bold_; theme(); layout(); invalidate_all(); return; }
        if (command>=100 && command<200 && static_cast<size_t>(command-100)<columns_.size()) {
            auto& c=columns_[command-100];
            if (!c.visible || ctx.enabled_columns>1) {
                c.visible=!c.visible;
                normalize_percents();
            }
        } else return;
        compile_columns(); make_columns(); save_playlist_columns(); refresh();
    }
    // Transfer pixels between neighbours in DISPLAY order as one viewport update.
    void set_header_pair_widths(int left,int right,int left_width,int right_width) {
        const bool fitting=fitting_columns_; fitting_columns_=true;
        modern_playlist::resize_playlist_column_pair(list_,left,right,left_width,right_width);
        fitting_columns_=fitting;
    }
    void set_header_pair_widths(int left_width,int right_width) {
        set_header_pair_widths(header_resize_left_,header_resize_right_,left_width,right_width);
    }
    void commit_column_widths() {
        for(size_t i=0;i<visible_columns_.size();++i) {
            auto& col=columns_[visible_columns_[i]];
            if(col.lock_width) continue;
            const int width=ListView_GetColumnWidth(list_,int(i));
            col.width=std::clamp(MulDiv(width,96,scale(96)),32,4000);
        }
        normalize_percents(); save_playlist_columns();
        // Do not fit here: rounding/reapplying ratios would move other dividers.
    }
    // Resolve the unlocked partner column to the right of `logical`'s divider
    // ("force transmission" across any locked columns in between). Returns -1
    // when `logical` is locked, is the last displayed column, or every column
    // to its right is locked.
    int resolve_header_resize_partner(int logical,bool* is_outer=nullptr) const {
        if(is_outer) *is_outer=false;
        if(!header_ || visible_columns_.empty() || logical<0 || size_t(logical)>=visible_columns_.size()) return -1;
        std::vector<int> order(visible_columns_.size());
        if(!Header_GetOrderArray(header_,int(order.size()),order.data())) return -1;
        const auto found=std::find(order.begin(),order.end(),logical);
        if(found==order.end() || found+1==order.end()) { if(is_outer) *is_outer=true; return -1; }
        std::vector<bool> locked(order.size(),false);
        for(size_t i=0;i<order.size();++i) {
            const int idx=order[i];
            if(idx>=0 && size_t(idx)<visible_columns_.size()) locked[i]=columns_[visible_columns_[idx]].lock_width;
        }
        const int partner_pos=modern_playlist::find_resize_partner(locked,int(found-order.begin()));
        return partner_pos>=0?order[size_t(partner_pos)]:-1;
    }
    void update_divider_lock_prompt() {
        if(!header_dividers_shown_ || !header_ || header_resize_left_>=0 || header_ghost_) {
            set_divider_lock_notice(false); return;
        }
        POINT pt{};
        if(!GetCursorPos(&pt) || WindowFromPoint(pt)!=header_) { set_divider_lock_notice(false); return; }
        HDHITTESTINFO hit{}; hit.pt=pt; ScreenToClient(header_,&hit.pt);
        const int logical=int(SendMessageW(header_,HDM_HITTEST,0,reinterpret_cast<LPARAM>(&hit)));
        bool outer=false;
        const bool blocked=(hit.flags&(HHT_ONDIVIDER|HHT_ONDIVOPEN))!=0 &&
            resolve_header_resize_partner(logical,&outer)<0 && !outer;
        set_divider_lock_notice(blocked);
    }
    void auto_fit_column(int logical) {
        cancel_header_drag();
        if(pending_ || destroying_ || !list_ || !header_ || visible_columns_.empty()) return;
        const int left=logical, right=resolve_header_resize_partner(logical);
        if(left<0 || size_t(left)>=visible_columns_.size() || right<0 || size_t(right)>=visible_columns_.size()) return;
        const int left_width=ListView_GetColumnWidth(list_,left);
        const int right_width=ListView_GetColumnWidth(list_,right);
        const int left_min=column_minimum_width(left), right_min=column_minimum_width(right);
        const auto& col=columns_[visible_columns_[left]];
        int desired=left_min;
        if(col.ref=="Cover" || col.ref=="ArtistArt") {
            desired=std::max(left_min,row_pixels_);
        } else if(col.ref=="Mood") {
            desired=std::max(left_min,viewport_style_.mood_icon_size+2*scale(6));
        } else if(col.ref=="Rating") {
            desired=left_min;
        } else if(col.state) {
            modern_playlist::viewport_column_measure query;
            query.row_count=std::min(rows_.size(),row_data_.size());
            query.state_column=true;
            query.state_at=[&](size_t row,bool& playing,std::wstring& queue) {
                const auto& st=row_data_[row];
                playing=st.playing;
                queue=modern_playlist::queue_position_text(st.queue_positions);
            };
            desired=std::max(left_min,modern_playlist::measure_playlist_column(list_,query));
        } else {
            column secondary_col=col; secondary_col.script=col.secondary_script;
            const bool has_extra=core_.extra_line && !col.secondary_pattern.empty();
            modern_playlist::viewport_column_measure query;
            query.row_count=rows_.size();
            query.text_at=[&](size_t row,std::wstring& primary,std::wstring& secondary) {
                pfc::string8 text; format_cell(row,col,text);
                primary=modern_playlist::parse_colors(wide(text.c_str())).text;
                secondary.clear();
                if(has_extra) {
                    pfc::string8 sec_text; format_cell(row,secondary_col,sec_text);
                    secondary=modern_playlist::parse_colors(wide(sec_text.c_str())).text;
                }
            };
            desired=std::max(left_min,modern_playlist::measure_playlist_column(list_,query));
        }
        const auto fitted=modern_playlist::fit_column_pair_widths(left_width,right_width,left_min,right_min,desired);
        if(fitted.left_width==left_width && fitted.right_width==right_width) return;
        set_header_pair_widths(left,right,fitted.left_width,fitted.right_width);
        commit_column_widths();
    }
    void begin_header_resize(int logical,int x) {
        cancel_header_drag();
        const int partner=resolve_header_resize_partner(logical);
        // Locked column, outer edge, or all subsequent columns locked: cannot resize.
        if(partner<0) return;
        header_resize_left_=logical; header_resize_right_=partner; header_resize_x_=x;
        header_resize_left_width_=ListView_GetColumnWidth(list_,header_resize_left_);
        header_resize_right_width_=ListView_GetColumnWidth(list_,header_resize_right_);
        SetFocus(header_); SetCapture(header_);
    }
    void move_header_resize(int x) {
        const int left_minimum=column_minimum_width(header_resize_left_), right_minimum=column_minimum_width(header_resize_right_);
        const int delta=std::clamp(x-header_resize_x_,
            std::min(left_minimum,header_resize_left_width_)-header_resize_left_width_,
            header_resize_right_width_-std::min(right_minimum,header_resize_right_width_));
        set_header_pair_widths(header_resize_left_width_+delta,header_resize_right_width_-delta);
    }
    void finish_header_resize(bool commit) {
        if(header_resize_left_<0) return;
        const bool changed=ListView_GetColumnWidth(list_,header_resize_left_)!=header_resize_left_width_;
        if(!commit) set_header_pair_widths(header_resize_left_width_,header_resize_right_width_);
        header_resize_left_=header_resize_right_=-1;
        if(GetCapture()==header_) ReleaseCapture();
        update_header_dividers(); // The drag may end outside the header.
        if(!commit || !changed) return;
        commit_column_widths();
    }
    void cancel_header_drag() {
        finish_header_resize(false);
        if(grouping_tooltip_target_==header_) hide_grouping_tooltip();
        header_candidate_=header_before_=-1;
        if(header_ghost_) { DestroyWindow(header_ghost_); header_ghost_=nullptr; }
        if(header_bitmap_) { DeleteObject(header_bitmap_); header_bitmap_=nullptr; }
        if(header_ && GetCapture()==header_) ReleaseCapture();
        if(header_) InvalidateRect(header_,nullptr,FALSE);
        update_header_dividers();
    }
    // Column dividers stay hidden until the pointer has been anywhere over
    // the header for the system hover time; then all of them are drawn, so a
    // divider shows before the pointer reaches (and covers) it. Moving within
    // the header keeps them; leaving it hides them. Dragging a divider or
    // dragging a column header keeps them visible without waiting.
    bool header_under_cursor() const {
        if(!header_ || !show_header_) return false;
        if(header_resize_left_>=0 || header_ghost_) return true;
        POINT point{}; return GetCursorPos(&point) && WindowFromPoint(point)==header_;
    }
    void update_header_dividers(bool dwell_elapsed=false) {
        if(destroying_ || !hwnd_) return;
        const bool over=header_under_cursor();
        const bool dragging=header_resize_left_>=0 || header_ghost_!=nullptr;
        bool shown=header_dividers_shown_;
        if(over && !dragging) { TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,header_,0}; TrackMouseEvent(&track); }
        if(over!=header_hovered_) {
            // Arriving starts the delay; dragging shows immediately; leaving hides the dividers.
            header_hovered_=over; shown=dragging; KillTimer(hwnd_,header_divider_timer);
            if(over && !dragging) {
                UINT delay=0;
                if(!SystemParametersInfoW(SPI_GETMOUSEHOVERTIME,0,&delay,0) || !delay) delay=400;
                SetTimer(hwnd_,header_divider_timer,delay,nullptr);
            }
        } else if((dwell_elapsed || dragging) && over) { KillTimer(hwnd_,header_divider_timer); shown=true; }
        if(shown!=header_dividers_shown_) { header_dividers_shown_=shown; if(header_) InvalidateRect(header_,nullptr,FALSE); }
        update_divider_lock_prompt();
    }
    static LRESULT CALLBACK column_ghost_proc(HWND wnd,UINT msg,WPARAM wp,LPARAM lp) {
        if(msg==WM_NCCREATE) SetWindowLongPtrW(wnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto* self=reinterpret_cast<playlist_view*>(GetWindowLongPtrW(wnd,GWLP_USERDATA));
        if(msg==WM_NCHITTEST) return HTTRANSPARENT;
        if(msg==WM_ERASEBKGND) return 1;
        if(msg==WM_PAINT && self) {
            PAINTSTRUCT ps{}; auto dc=BeginPaint(wnd,&ps); auto memory=CreateCompatibleDC(dc);
            if(memory && self->header_bitmap_) {
                auto old=SelectObject(memory,self->header_bitmap_);
                BitBlt(dc,0,0,self->header_ghost_size_.cx,self->header_ghost_size_.cy,memory,0,0,SRCCOPY); SelectObject(memory,old);
            }
            if(memory) DeleteDC(memory); EndPaint(wnd,&ps); return 0;
        }
        return DefWindowProcW(wnd,msg,wp,lp);
    }
    void move_header_drag(POINT point) {
        std::vector<int> order(visible_columns_.size()); Header_GetOrderArray(header_,int(order.size()),order.data());
        header_before_=int(order.size());
        for(size_t i=0;i<order.size();++i) {
            RECT rect{}; Header_GetItemRect(header_,order[i],&rect);
            if(point.x<(rect.left+rect.right)/2) { header_before_=int(i); break; }
        }
        // The clicked point stays under the pointer, as in Explorer. Centering
        // the image on the pointer put the cursor over a centered title.
        POINT screen=point; ClientToScreen(header_,&screen);
        SetWindowPos(header_ghost_,HWND_TOPMOST,screen.x-header_grab_.x,screen.y-header_grab_.y,
            0,0,SWP_NOSIZE|SWP_NOACTIVATE|SWP_SHOWWINDOW);
        InvalidateRect(header_,nullptr,FALSE);
    }
    void start_header_drag(POINT point) {
        RECT rect{}; if(header_candidate_<0 || !Header_GetItemRect(header_,header_candidate_,&rect)) return;
        header_ghost_size_={rect.right-rect.left,rect.bottom-rect.top};
        header_grab_={header_start_.x-rect.left,header_start_.y-rect.top};
        auto dc=GetDC(header_); auto memory=CreateCompatibleDC(dc);
        header_bitmap_=CreateCompatibleBitmap(dc,std::max(1L,header_ghost_size_.cx),std::max(1L,header_ghost_size_.cy));
        if(!memory || !header_bitmap_) { if(memory) DeleteDC(memory); ReleaseDC(header_,dc); cancel_header_drag(); return; }
        auto old=SelectObject(memory,header_bitmap_); const int saved=SaveDC(memory);
        // Like Explorer's, the image is the header item with only its face
        // changed (the 18% text tint of pressed buttons). It is opaque: through
        // a translucent image the header's own title showed as a double image.
        const RECT bounds{0,0,header_ghost_size_.cx,header_ghost_size_.cy};
        fill(memory,bounds,blend(current_palette().header,current_palette().text,18));
        paint_header_label(memory,bounds,visible_columns_[header_candidate_]);
        RestoreDC(memory,saved); SelectObject(memory,old); DeleteDC(memory); ReleaseDC(header_,dc);
        WNDCLASSW wc{}; wc.lpfnWndProc=column_ghost_proc; wc.hInstance=core_api::get_my_instance(); wc.lpszClassName=L"foo_modernplaylist.column_ghost"; RegisterClassW(&wc);
        header_ghost_=CreateWindowExW(WS_EX_LAYERED|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE|WS_EX_TRANSPARENT,wc.lpszClassName,L"",WS_POPUP,
            0,0,header_ghost_size_.cx,header_ghost_size_.cy,hwnd_,nullptr,wc.hInstance,this);
        if(!header_ghost_) { cancel_header_drag(); return; }
        if(core_.rounded_corners) {
            const auto& pal=current_palette();
            const COLORREF face=blend(pal.header,pal.text,18);
            modern_playlist::update_rounded_layered_window(header_ghost_,0,0,header_ghost_size_.cx,header_ghost_size_.cy,false,
                search_corner_radius(),face,true,blend(face,pal.text,22),255,
                [&](HDC mem,const RECT& b) { paint_header_label(mem,b,visible_columns_[header_candidate_]); });
        } else {
            SetLayeredWindowAttributes(header_ghost_,0,255,LWA_ALPHA);
        }
        SetCapture(header_); update_header_dividers(); move_header_drag(point);
    }
    void finish_header_drag(POINT point) {
        std::vector<int> order(visible_columns_.size()); Header_GetOrderArray(header_,int(order.size()),order.data());
        const auto found=std::find(order.begin(),order.end(),header_candidate_);
        const int before=header_before_; RECT bounds{}; GetClientRect(header_,&bounds);
        const bool valid=found!=order.end() && before>=0 && PtInRect(&bounds,point);
        if(valid) {
            const int from=int(found-order.begin()),item=*found;
            order.erase(found); order.insert(order.begin()+std::clamp(before-(before>from?1:0),0,int(order.size())),item);
        }
        cancel_header_drag();
        if(valid) { ListView_SetColumnOrderArray(list_,int(order.size()),order.data()); save_playlist_columns(); fit_columns(); }
    }
    static LRESULT CALLBACK child_proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR subclass_id, DWORD_PTR data) {
        auto* self=reinterpret_cast<playlist_view*>(data);
        // Never query a child control to identify it here: SendMessage would
        // re-enter this subclass (LVM_GETHEADER caused the exit stack overflow).
        if (msg==WM_NCDESTROY) {
            RemoveWindowSubclass(wnd,child_proc,subclass_id);
            self->forget_child(wnd);
            return DefSubclassProc(wnd,msg,wp,lp);
        }
        if (self->destroying_) return DefSubclassProc(wnd,msg,wp,lp);
        try {
            // Focus anywhere in the panel makes its selection the UI selection.
            if(msg==WM_SETFOCUS) self->hold_selection(reinterpret_cast<HWND>(wp));
            if(msg==WM_KILLFOCUS) self->release_selection(reinterpret_cast<HWND>(wp));
            if((msg==WM_RBUTTONDOWN || msg==WM_CONTEXTMENU) && wnd!=self->search_field_list_ && wnd!=self->search_scope_list_ &&
               wnd!=self->search_field_ && wnd!=self->search_scope_) {
                if(self->open_search_selector_) self->close_open_search_popups();
                else if((self->search_history_popup_ || self->search_history_open_) && wnd!=self->search_action_)
                    self->close_search_history_popup();
                if(self->tab_list_popup_ || self->tab_list_open_)
                    self->close_tab_list_popup();
            }
            if ((msg==WM_CONTEXTMENU || msg==WM_RBUTTONDOWN || msg==WM_RBUTTONUP || msg==WM_RBUTTONDBLCLK) && self->is_layout_editing()) {
                // Own the right-click gesture before native controls or the
                // viewport can show a menu, change selection, or take focus.
                if (msg==WM_RBUTTONDOWN || msg==WM_RBUTTONDBLCLK) return 0;
                if (msg==WM_RBUTTONUP) {
                    POINT point{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                    ClientToScreen(wnd,&point); lp=MAKELPARAM(point.x,point.y);
                }
                return SendMessageW(self->hwnd_,WM_CONTEXTMENU,reinterpret_cast<WPARAM>(self->hwnd_),lp);
            }
            if(wnd==self->status_ && msg==WM_LBUTTONDBLCLK) { self->reveal_playing_track(); return 0; }
            // The status row has no context menu outside Default UI layout editing.
            if((wnd==self->status_ || wnd==self->search_mode_btn_ || wnd==self->sort_az_ || wnd==self->sort_za_) &&
                (msg==WM_CONTEXTMENU || msg==WM_RBUTTONDOWN || msg==WM_RBUTTONUP || msg==WM_RBUTTONDBLCLK)) return 0;
            if(wnd==self->search_action_) {
                if(msg==WM_ERASEBKGND) return 1;
                if(msg==WM_LBUTTONDOWN || msg==WM_LBUTTONDBLCLK) self->search_action_click_x_=GET_X_LPARAM(lp);
                if(self->search_settings_.compact_search_bar && (msg==WM_RBUTTONUP || msg==WM_CONTEXTMENU)) {
                    self->show_compact_search_menu(); return 0;
                }
                if(msg==WM_MOUSEMOVE) {
                    self->search_action_hovered_=true;
                    TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,wnd,0}; TrackMouseEvent(&track);
                }
                if(msg==WM_MOUSELEAVE || msg==WM_CANCELMODE || msg==WM_SHOWWINDOW) self->search_action_hovered_=false;
                if(msg==WM_MOUSEMOVE || msg==WM_MOUSELEAVE || msg==WM_SETFOCUS || msg==WM_KILLFOCUS || msg==WM_CANCELMODE)
                    InvalidateRect(wnd,nullptr,FALSE);
            }
            if(self->is_manager_button(wnd)) {
                // Keep native button capture/activation, but distinguish mouse
                // focus from keyboard focus so a click cannot leave a focus box.
                if(msg==WM_LBUTTONDOWN || msg==WM_LBUTTONDBLCLK) {
                    self->mouse_focused_manager_=wnd;
                    if(wnd==self->tab_list_)
                        self->tab_list_suppress_click_=self->tab_list_popup_!=nullptr || self->tab_list_open_ ||
                            (GetTickCount64()-self->tab_list_closed_tick_<150);
                }
                if((msg==WM_KEYDOWN || msg==WM_SYSKEYDOWN || msg==WM_KILLFOCUS) && self->mouse_focused_manager_==wnd)
                    self->mouse_focused_manager_=nullptr;
                if(msg==WM_LBUTTONDOWN || msg==WM_LBUTTONDBLCLK || msg==WM_LBUTTONUP ||
                    msg==WM_KEYDOWN || msg==WM_SYSKEYDOWN || msg==WM_KEYUP || msg==WM_SETFOCUS || msg==WM_KILLFOCUS ||
                    msg==WM_CAPTURECHANGED || msg==WM_CANCELMODE || msg==WM_ENABLE || msg==WM_UPDATEUISTATE)
                    InvalidateRect(wnd,nullptr,FALSE);
            }
            if(wnd==self->search_field_list_ || wnd==self->search_scope_list_) {
                if(self->handle_search_selector_dismiss(wnd,msg,wp,lp)) return 0;
                if(msg==WM_WINDOWPOSCHANGING) {
                    auto& pos=*reinterpret_cast<WINDOWPOS*>(lp);
                    self->open_search_popup(wnd,pos); self->position_search_popup(wnd,pos);
                }
                // A list shown by open_search_popup() paints its items before
                // the selector goes on, so it never appears empty.
                if(msg==WM_WINDOWPOSCHANGED) {
                    const auto flags=reinterpret_cast<WINDOWPOS*>(lp)->flags;
                    const auto result=DefSubclassProc(wnd,msg,wp,lp);
                    if((flags&SWP_SHOWWINDOW) || !(flags&SWP_NOSIZE)) {
                        self->search_selector_dwm_rounded_=apply_popup_rounded_corners(wnd,self->core_.rounded_corners,
                            blend(self->search_popup_color(),self->current_palette().text,24),self->search_corner_radius());
                    }
                    if(flags&SWP_SHOWWINDOW) UpdateWindow(wnd);
                    return result;
                }
                if(msg==WM_NCPAINT) { self->paint_search_popup_frame(wnd); return 0; }
                // The list's own background, whichever DC it is given.
                if(msg==WM_ERASEBKGND) { RECT r{}; GetClientRect(wnd,&r); fill(reinterpret_cast<HDC>(wp),r,self->search_popup_color()); return 1; }
                // Anything that captures the list with WM_PRINT, such as a slide
                // animation, gets DefWindowProc's classic frame; draw this one over it.
                if(msg==WM_PRINT) {
                    const auto result=DefSubclassProc(wnd,msg,wp,lp);
                    if(lp&PRF_NONCLIENT) self->paint_search_popup_frame(wnd,reinterpret_cast<HDC>(wp));
                    return result;
                }
                // Combo dropdowns run a native modal loop, outside SDK filters.
                if(msg==WM_KEYDOWN) { MSG key{}; key.hwnd=wnd; key.message=msg; key.wParam=wp; key.lParam=lp;
                    if(self->pretranslate_message(&key)) return 0;
                }
            }
            // These controls need only edit-mode routing and popup frame painting.
            // Preserve their native input behavior (especially the combo lists).
            if (wnd==self->notice_ || wnd==self->scrollbar_ || wnd==self->search_field_list_ || wnd==self->search_scope_list_)
                return DefSubclassProc(wnd,msg,wp,lp);
            if(wnd==self->ungrouped_view_ || wnd==self->grouped_view_ || wnd==self->sort_tracks_) {
                if(msg==WM_ERASEBKGND) return 1;
                if(msg==WM_LBUTTONDOWN || msg==WM_LBUTTONDBLCLK) {
                    self->mouse_focused_grouping_=wnd;
                    self->hide_grouping_tooltip();
                }
                if(msg==WM_RBUTTONDOWN || msg==WM_KEYDOWN || msg==WM_SYSKEYDOWN || msg==WM_KILLFOCUS || (msg==WM_SHOWWINDOW && !wp) || (msg==WM_ENABLE && !wp))
                    self->hide_grouping_tooltip();
                if((msg==WM_KEYDOWN || msg==WM_SYSKEYDOWN || msg==WM_KILLFOCUS) && self->mouse_focused_grouping_==wnd)
                    self->mouse_focused_grouping_=nullptr;
                if(msg==WM_MOUSEMOVE) {
                    self->hovered_grouping_button_=wnd;
                    if(self->grouping_tooltip_target_!=wnd) {
                        self->hide_grouping_tooltip();
                        self->grouping_tooltip_target_=wnd;
                        TRACKMOUSEEVENT track{sizeof(track),TME_HOVER|TME_LEAVE,wnd,HOVER_DEFAULT};
                        TrackMouseEvent(&track);
                    }
                }
                if(msg==WM_MOUSEHOVER) { self->show_grouping_tooltip(wnd); return 0; }
                if(msg==WM_MOUSELEAVE) {
                    if(self->hovered_grouping_button_==wnd) self->hovered_grouping_button_=nullptr;
                    if(self->grouping_tooltip_target_==wnd) self->hide_grouping_tooltip();
                }
                if(msg==WM_LBUTTONDOWN || msg==WM_LBUTTONDBLCLK || msg==WM_LBUTTONUP ||
                    msg==WM_KEYDOWN || msg==WM_SYSKEYDOWN || msg==WM_KEYUP || msg==WM_SETFOCUS || msg==WM_KILLFOCUS ||
                    msg==WM_CAPTURECHANGED || msg==WM_CANCELMODE || msg==WM_ENABLE || msg==WM_UPDATEUISTATE ||
                    msg==WM_MOUSEMOVE || msg==WM_MOUSELEAVE) InvalidateRect(wnd,nullptr,FALSE);
            }
            if(self->header_ghost_ && (msg==WM_KILLFOCUS || (msg==WM_SHOWWINDOW && !wp))) self->cancel_header_drag();
            if(msg==WM_MBUTTONUP && (wnd==self->tabs_ || wnd==self->status_ || wnd==self->header_ || wnd==self->list_) &&
                self->drag_tab_<0 && !self->header_ghost_ && self->header_resize_left_<0 && !self->dragging_tracks_ && GetCapture()!=wnd) {
                self->show_tab_list(); return 0;
            }
            if(wnd==self->header_) {
                // Keep the normal arrow cursor over locked / non-resizable column separators.
                if(msg==WM_SETCURSOR && LOWORD(lp)==HTCLIENT && self->header_resize_left_<0) {
                    POINT pt{};
                    if(GetCursorPos(&pt)) {
                        HDHITTESTINFO hit{}; hit.pt=pt; ScreenToClient(wnd,&hit.pt);
                        const int logical=int(SendMessageW(wnd,HDM_HITTEST,0,reinterpret_cast<LPARAM>(&hit)));
                        if((hit.flags&(HHT_ONDIVIDER|HHT_ONDIVOPEN)) && self->resolve_header_resize_partner(logical)<0) {
                            SetCursor(LoadCursor(nullptr,IDC_ARROW)); return TRUE;
                        }
                    }
                }
                // The header never takes focus itself; like a click on the
                // tracks, a click on it moves focus (e.g. out of the search box)
                // to the track list before sorting, dragging or its menu.
                if((msg==WM_LBUTTONDOWN || msg==WM_RBUTTONDOWN || msg==WM_MBUTTONDOWN || msg==WM_LBUTTONDBLCLK ||
                    msg==WM_RBUTTONDBLCLK) && self->list_ && GetFocus()!=self->list_) SetFocus(self->list_);
                if(msg==WM_MOUSEMOVE || msg==WM_MOUSELEAVE) self->update_header_dividers();
                if(msg==WM_MOUSEMOVE && self->core_.truncated_tooltips && self->header_resize_left_<0 && !self->header_ghost_) {
                    HDHITTESTINFO hit{}; hit.pt={GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                    const int logical=int(SendMessageW(wnd,HDM_HITTEST,0,reinterpret_cast<LPARAM>(&hit)));
                    if((hit.flags&HHT_ONHEADER) && !(hit.flags&(HHT_ONDIVIDER|HHT_ONDIVOPEN)) && logical>=0) {
                        if(logical!=self->header_tooltip_logical_) {
                            if(self->grouping_tooltip_target_==wnd) self->hide_grouping_tooltip();
                            self->header_tooltip_logical_=logical;
                            TRACKMOUSEEVENT track{sizeof(track),TME_HOVER|TME_LEAVE,wnd,self->core_.tooltip_delay};
                            TrackMouseEvent(&track);
                        }
                    } else if(self->grouping_tooltip_target_==wnd || self->header_tooltip_logical_>=0) {
                        self->hide_grouping_tooltip();
                    }
                }
                if(msg==WM_MOUSEHOVER && self->core_.truncated_tooltips) { self->show_header_truncated_tooltip(); return 0; }
                if((msg==WM_MOUSELEAVE || msg==WM_LBUTTONDOWN || msg==WM_RBUTTONDOWN || msg==WM_LBUTTONDBLCLK ||
                    msg==WM_CAPTURECHANGED || msg==WM_CANCELMODE) &&
                    (self->grouping_tooltip_target_==wnd || self->header_tooltip_logical_>=0)) {
                    self->hide_grouping_tooltip();
                }
                if(self->header_resize_left_>=0) {
                    if(msg==WM_MOUSEMOVE) { self->move_header_resize(GET_X_LPARAM(lp)); return 0; }
                    if(msg==WM_LBUTTONUP) {
                        self->move_header_resize(GET_X_LPARAM(lp)); self->finish_header_resize(true); return 0;
                    }
                    if(msg==WM_CAPTURECHANGED || msg==WM_CANCELMODE || msg==WM_KILLFOCUS ||
                        (msg==WM_SHOWWINDOW && !wp) || (msg==WM_KEYDOWN && wp==VK_ESCAPE)) {
                        self->finish_header_resize(false); return 0;
                    }
                }
                if(msg==WM_LBUTTONDOWN || msg==WM_LBUTTONDBLCLK) {
                    HDHITTESTINFO hit{}; hit.pt={GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                    const int logical=int(SendMessageW(wnd,HDM_HITTEST,0,reinterpret_cast<LPARAM>(&hit)));
                    if(hit.flags&(HHT_ONDIVIDER|HHT_ONDIVOPEN)) {
                        if(msg==WM_LBUTTONDBLCLK) { self->auto_fit_column(logical); self->header_candidate_=-1; }
                        else self->begin_header_resize(logical,hit.pt.x);
                        return 0;
                    }
                    self->header_candidate_=(hit.flags&HHT_ONHEADER)?logical:-1; self->header_start_=hit.pt;
                }
                if(msg==WM_MOUSEMOVE && (wp&MK_LBUTTON) && self->header_candidate_>=0) {
                    POINT point{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                    if(!self->header_ghost_ && (std::abs(point.x-self->header_start_.x)>=GetSystemMetrics(SM_CXDRAG) ||
                        std::abs(point.y-self->header_start_.y)>=GetSystemMetrics(SM_CYDRAG))) {
                        const int candidate=self->header_candidate_;
                        DefSubclassProc(wnd,WM_CANCELMODE,0,0); self->header_candidate_=candidate;
                        self->start_header_drag(point);
                    }
                    if(self->header_ghost_) { self->move_header_drag(point); return 0; }
                }
                if(msg==WM_LBUTTONUP) {
                    if(self->header_ghost_) { self->finish_header_drag({GET_X_LPARAM(lp),GET_Y_LPARAM(lp)}); return 0; }
                    self->header_candidate_=-1;
                }
                if(msg==WM_CAPTURECHANGED || msg==WM_CANCELMODE || (msg==WM_KEYDOWN && wp==VK_ESCAPE)) self->cancel_header_drag();
            }
            if (msg==HDM_LAYOUT && wnd==self->header_) {
                LRESULT result=DefSubclassProc(wnd,msg,wp,lp);
                auto* layout=reinterpret_cast<HDLAYOUT*>(lp);
                const int height=self->show_header_?self->header_pixels_:0;
                layout->pwpos->cy=height; layout->prc->top=layout->pwpos->y+height;
                return result;
            }
            if(wnd==self->tabs_) {
                // The shared MSAA adapter queries this read-only list-message contract.
                if(msg==WM_GETOBJECT && static_cast<LONG>(lp)==OBJID_CLIENT) {
                    if(!self->manager_accessible_) self->manager_accessible_.Attach(new modern_playlist::viewport_accessibility(wnd,true));
                    return LresultFromObject(IID_IAccessible,wp,self->manager_accessible_.Get());
                }
                if(msg==LVM_GETITEMCOUNT) return self->pending_?0:self->tab_names_.size();
                if(msg==LVM_GETITEMTEXTW) {
                    auto* item=reinterpret_cast<LVITEMW*>(lp);
                    if(item && item->pszText && item->cchTextMax>0 && wp<self->tab_names_.size()) {
                        lstrcpynW(item->pszText,self->tab_names_[wp].c_str(),item->cchTextMax); return lstrlenW(item->pszText);
                    }
                    return 0;
                }
                if(msg==LVM_GETITEMRECT) return self->tab_rect(int(wp),reinterpret_cast<RECT*>(lp));
                if(msg==LVM_HITTEST) { auto* hit=reinterpret_cast<LVHITTESTINFO*>(lp); return hit->iItem=self->tab_hit(hit->pt); }
                if(msg==LVM_GETITEMSTATE) return wp==self->active_?(LVIS_SELECTED|LVIS_FOCUSED)&lp:0;
                if(msg==LVM_GETNEXTITEM) return self->active_<self->tab_names_.size() && int(wp)<int(self->active_)?LRESULT(self->active_):-1;
                if(msg==modern_playlist::viewport_access_action) {
                    if(self->pending_ || wp>=self->tab_names_.size()) return FALSE;
                    SetFocus(wnd); playlist_manager::get()->set_active_playlist(wp); return TRUE;
                }
            }
            if(msg==WM_CONTEXTMENU && (wnd==self->tabs_ || wnd==self->add_ || wnd==self->tab_list_ || wnd==self->reveal_active_))
                return SendMessageW(self->hwnd_,msg,reinterpret_cast<WPARAM>(wnd),lp);
            if (wnd==self->list_ && msg==WM_SIZE && !self->fitting_columns_ && !self->rebuilding_)
                PostMessageW(self->hwnd_,fit_columns_message,0,0);
            if (wnd==self->list_ && msg==WM_NOTIFY) {
                auto* header=reinterpret_cast<NMHDR*>(lp);
                if (header->hwndFrom==self->header_) {
                    if (header->code==NM_CUSTOMDRAW) return self->draw_header(reinterpret_cast<NMCUSTOMDRAW*>(lp));
                    if (header->code==HDN_ITEMCHANGINGW || header->code==HDN_ITEMCHANGINGA) {
                        auto* change=reinterpret_cast<NMHEADERW*>(lp);
                        if (!self->fitting_columns_ && !self->rebuilding_ && change->pitem &&
                            (change->pitem->mask&HDI_WIDTH) && change->pitem->cxy<self->column_minimum_width(change->iItem)) return TRUE;
                    }
                    // Divider gestures are handled above as adjacent pairs.
                    if(header->code==HDN_BEGINTRACKW || header->code==HDN_BEGINTRACKA) return TRUE;
                    if (header->code==HDN_ENDDRAG) {
                        PostMessageW(self->hwnd_,header_order_message,0,0);
                    }
                }
            }
            // Owner drawing covers the complete face, including its hover fill.
            if(msg==WM_ERASEBKGND && (self->is_manager_button(wnd) || wnd==self->status_)) return 1;
            if (wnd==self->tabs_ && msg==WM_PAINT) { self->paint_tabs(); return 0; }
            if (wnd==self->tabs_ && msg==WM_ERASEBKGND) return 1;
            if (msg==WM_MOUSEWHEEL && (GET_KEYSTATE_WPARAM(wp)&MK_CONTROL)) {
                self->zoom(GET_WHEEL_DELTA_WPARAM(wp)); return 0;
            }
            // A dialog manager asks WM_GETDLGCODE with the key in wParam;
            // Columns UI's message hook passes the message in lParam and 0 in
            // wParam, and moves focus on Tab unless the window wants it.
            const bool tab_key=msg==WM_GETDLGCODE?wp==VK_TAB || (lp && reinterpret_cast<const MSG*>(lp)->message==WM_KEYDOWN &&
                reinterpret_cast<const MSG*>(lp)->wParam==VK_TAB):wp==VK_TAB;
            const bool plain_tab=tab_key && !(GetKeyState(VK_CONTROL)&0x8000) &&
                !(GetKeyState(VK_SHIFT)&0x8000) && !(GetKeyState(VK_MENU)&0x8000) &&
                wnd!=self->search_ && wnd!=self->search_field_ && wnd!=self->search_scope_ &&
                wnd!=self->ungrouped_view_ && wnd!=self->grouped_view_ && wnd!=self->sort_tracks_;
            if(msg==WM_GETDLGCODE && plain_tab) return DefSubclassProc(wnd,msg,wp,lp)|DLGC_WANTTAB;
            if (msg==WM_KEYDOWN) {
                if(self->header_ghost_) { if(wp==VK_ESCAPE) self->cancel_header_drag(); return 0; }
                if(wnd==self->list_ && SendMessageW(wnd,modern_playlist::viewport_scrollbar_capture,wp,0)) return 0;
                // Captured cell edits (and track drags) own their keyboard gesture.
                if(wnd==self->list_ && GetCapture()==wnd) {
                    if(wp==VK_ESCAPE) SendMessageW(wnd,WM_CANCELMODE,0,0);
                    return 0;
                }
                const bool shift=(GetKeyState(VK_SHIFT)&0x8000)!=0, alt=(GetKeyState(VK_MENU)&0x8000)!=0;
                const bool control=(GetKeyState(VK_CONTROL)&0x8000)!=0;
                const bool ctrl=control && !shift && !alt;
                if(plain_tab) { if(!(lp&(LPARAM(1)<<30))) self->toggle_tabs(); return 0; }
                if(!control && !shift && !alt && wp==VK_F3 && !(wnd==self->search_ && self->search_ime_composing_)) {
                    if(!(lp&(LPARAM(1)<<30))) { self->toggle_search(); self->update_search_visuals(); }
                    return 0;
                }
                if(!control && !shift && !alt && wp==VK_F5) { self->refresh_artwork(false,true,true); return 0; }
                if(!control && !shift && !alt && wp==VK_F2 && wnd!=self->search_ && wnd!=self->search_field_ && wnd!=self->search_scope_ &&
                    wnd!=self->ungrouped_view_ && wnd!=self->grouped_view_ && wnd!=self->sort_tracks_) {
                    self->rename_playlist(playlist_manager::get()->get_active_playlist()); return 0;
                }
                if (ctrl && wp=='F') { self->focus_search(); return 0; }
                if (ctrl && wp=='T') { self->toggle_header(); return 0; }
                if (ctrl && wp=='N') { self->new_playlist(); return 0; }
                if (wp==VK_ESCAPE && self->drag_tab_>=0) { self->cancel_tab_drag(); return 0; }
                if (wp==VK_ESCAPE && wnd==self->list_ && !self->incremental_.text.empty()) { self->clear_incremental(); return 0; }
                if (wp==VK_ESCAPE) {
                    if (wnd==self->search_ || (wnd==self->list_ && GetWindowTextLengthW(self->search_) > 0)) {
                        self->clear_search(); return 0;
                    }
                }
                if (wnd==self->search_ && !control && !shift && !alt && wp==VK_RETURN && !self->search_ime_composing_) {
                    KillTimer(self->hwnd_,search_timer);
                    self->apply_search(true); return 0;
                }
                if (wnd==self->list_ && !self->pending_) {
                    if(wp==VK_SPACE && !ctrl && !self->incremental_.text.empty() && !self->incremental_.expired(GetTickCount64())) return 0;
                    if (!control && !shift && !alt && wp==VK_RETURN) { self->play(); return 0; }
                    if (!control && !shift && !alt && wp==VK_DELETE) { self->remove_tracks(); return 0; }
                    if (ctrl && wp=='A') { ListView_SetItemState(wnd,-1,LVIS_SELECTED,LVIS_SELECTED); return 0; }
                    if (ctrl && wp=='Z') { playlist_manager::get()->activeplaylist_undo_restore(); return 0; }
                    if (ctrl && wp=='Y') { playlist_manager::get()->activeplaylist_redo_restore(); return 0; }
                    if (ctrl && (wp=='C' || wp=='X')) { self->copy_tracks(wp=='X'); return 0; }
                    if (ctrl && wp=='V') { self->paste_tracks(); return 0; }
                }
            }
            if (wnd==self->search_ && msg==WM_CHAR && (wp==VK_RETURN || wp==VK_ESCAPE)) return 0;
            if (wnd==self->list_) {
                if(msg==WM_KILLFOCUS) self->clear_incremental();
                if((msg==WM_CHAR || msg==WM_SYSKEYDOWN) && SendMessageW(wnd,modern_playlist::viewport_scrollbar_capture,0,0)) return 0;
                if(msg==WM_CHAR && wp==VK_TAB) return 0;
                if(msg==WM_CHAR && !(GetKeyState(VK_CONTROL)&0x8000) && !(GetKeyState(VK_MENU)&0x8000)) {
                    if(wp==VK_BACK || (wp>=32 && wp!=127)) { self->incremental_input(wchar_t(wp)); return 0; }
                }
                if (msg==WM_SYSKEYDOWN && (wp==VK_UP || wp==VK_DOWN)) { self->move_tracks(wp==VK_UP?-1:1); return 0; }
            }
            if (wnd==self->tabs_) {
                if(msg==WM_GETDLGCODE) return DLGC_WANTARROWS|DLGC_WANTCHARS;
                // The rename box is the strip's child: its colors and growth.
                if(msg==WM_CTLCOLOREDIT && self->rename_edit_ && reinterpret_cast<HWND>(lp)==self->rename_edit_) {
                    const auto& pal=self->current_palette();
                    SetTextColor(reinterpret_cast<HDC>(wp),pal.text); SetBkColor(reinterpret_cast<HDC>(wp),pal.search_bg);
                    return reinterpret_cast<LRESULT>(self->edit_background_);
                }
                if(msg==WM_COMMAND && self->rename_edit_ && reinterpret_cast<HWND>(lp)==self->rename_edit_) {
                    if(HIWORD(wp)==EN_CHANGE) self->position_rename();
                    return 0;
                }
                // The first click activated the tab; a double-click renames it.
                // A click that closed or dragged a tab never leads to a rename.
                if(msg==WM_LBUTTONDBLCLK) {
                    self->end_rename(true);
                    if(self->pending_) self->refresh();
                    POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)}; const int hit=self->tab_hit(pt); RECT tab{};
                    if(hit>=0 && self->tab_rect(hit,&tab) && playlist_manager_v5::get()->playlist_get_guid(hit)==self->clicked_tab_) {
                        const RECT close_box=self->close_hit_rect(tab);
                        if(!(self->tab_has_close(hit,self->playing_playlist()) && PtInRect(&close_box,pt))) self->rename_playlist(t_size(hit));
                    }
                    self->clicked_tab_={};
                    return 0;
                }
                if(msg==WM_SETFOCUS || msg==WM_KILLFOCUS) InvalidateRect(wnd,nullptr,FALSE);
                if(msg==WM_KEYDOWN && (wp==VK_LEFT || wp==VK_RIGHT || wp==VK_HOME || wp==VK_END)) {
                    auto pm=playlist_manager::get(); int count=int(pm->get_playlist_count());
                    if(count) { int next=wp==VK_HOME?0:wp==VK_END?count-1:int(pm->get_active_playlist())+(wp==VK_LEFT?-1:1); pm->set_active_playlist(std::clamp(next,0,count-1)); }
                    return 0;
                }
                if(msg==WM_LBUTTONDOWN) {
                    // Finish a rename first, so the click hits the refreshed tabs.
                    self->end_rename(true);
                    if(self->pending_) self->refresh();
                    SetFocus(wnd); POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                    self->clicked_tab_={};
                    self->drag_tab_=self->tab_hit(pt); self->drag_epoch_=self->playlist_epoch_;
                    self->drag_tab_start_=pt; self->drag_tab_moved_=false;
                    if(self->drag_tab_>=0) self->drag_grab_={pt.x-self->manager_.left(self->drag_tab_),pt.y};
                    if(self->drag_tab_>=0) SetCapture(wnd);
                    return 0;
                }
                if(msg==WM_MOUSEMOVE && self->drag_tab_>=0 && (wp&MK_LBUTTON)) {
                    POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                    if(self->drag_epoch_!=self->playlist_epoch_) { self->cancel_tab_drag(); return 0; }
                    if(!self->drag_tab_moved_ && !modern_playlist::library_pinned(self->drag_tab_) &&
                        (std::abs(pt.x-self->drag_tab_start_.x)>=self->scale(4) || std::abs(pt.y-self->drag_tab_start_.y)>=self->scale(4))) {
                        self->drag_tab_moved_=true; self->start_drag_ghost(pt);
                        SetTimer(self->hwnd_,5,120,nullptr);
                    }
                    if(self->drag_tab_moved_) {
                        self->drag_before_=self->manager_.insertion(pt.x);
                        if(modern_playlist::library_pinned(0)) self->drag_before_=std::max(1,self->drag_before_);
                        self->move_drag_ghost(pt); InvalidateRect(wnd,nullptr,FALSE);
                    }
                    return 0;
                }
                if(msg==WM_LBUTTONUP && self->drag_tab_>=0) {
                    POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)}; const int hit=self->tab_hit(pt),from=self->drag_tab_;
                    const bool moved=self->drag_tab_moved_,valid=self->drag_epoch_==self->playlist_epoch_;
                    const int before=self->manager_.insertion(pt.x);
                    self->cancel_tab_drag();
                    if(!valid) return 0;
                    auto pm=playlist_manager::get();
                    if(moved && pt.y>=0 && pt.y<self->tab_pixels_ && pt.x>=0 && pt.x<self->manager_.viewport) {
                        int to=modern_playlist::manager_drop_destination(from,before,int(pm->get_playlist_count()),modern_playlist::library_pinned(0)?0:-1);
                        if(to>=0 && to!=from) { auto order=modern_playlist::move_order(pm->get_playlist_count(),from,to); pm->reorder(order.data(),order.size()); }
                    } else if(!moved && hit==from) {
                        RECT tab{}; self->tab_rect(hit,&tab);
                        const RECT close_box=self->close_hit_rect(tab);
                        if(self->tab_has_close(hit,self->playing_playlist()) && PtInRect(&close_box,pt))
                            modern_playlist::close_playlist(hit);
                        else { self->clicked_tab_=playlist_manager_v5::get()->playlist_get_guid(hit); pm->set_active_playlist(hit); }
                    }
                    return 0;
                }
                if(msg==WM_CAPTURECHANGED || msg==WM_CANCELMODE || (msg==WM_KEYDOWN && wp==VK_ESCAPE)) { self->cancel_tab_drag(); return 0; }
                // The wheel reaches the strip itself under the pointer (Windows
                // and Columns UI send it there), not only through the panel.
                if(msg==WM_MOUSEWHEEL) { self->on_tabs_wheel(GET_WHEEL_DELTA_WPARAM(wp),!(GET_KEYSTATE_WPARAM(wp)&MK_SHIFT)); return 0; }
                if(msg==WM_MOUSEHWHEEL) { self->on_tabs_wheel(-GET_WHEEL_DELTA_WPARAM(wp)); return 0; }
            }
            if (msg == WM_MOUSEMOVE) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, wnd, 0};
                TrackMouseEvent(&tme);
                self->update_hover();
            } else if (msg == WM_MOUSELEAVE) {
                self->update_hover();
            }
            if(wnd==self->search_field_ || wnd==self->search_scope_) {
                if(self->handle_search_selector_dismiss(wnd,msg,wp,lp)) return 0;
                if(msg==WM_PAINT) { self->paint_search_selector(wnd); return 0; }
                if(msg==WM_PRINTCLIENT) { RECT rect{}; GetClientRect(wnd,&rect); self->draw_search_selector(reinterpret_cast<HDC>(wp),wnd,rect); return 0; }
                if(msg==WM_ERASEBKGND) return 1;
                if(msg==WM_LBUTTONDOWN) self->search_selector_mouse_=true;
                if(msg==WM_KEYDOWN) self->search_selector_mouse_=false;
                if(msg==WM_MOUSEMOVE) self->hovered_search_selector_=wnd;
                if(msg==WM_MOUSELEAVE && self->hovered_search_selector_==wnd) self->hovered_search_selector_=nullptr;
                if(msg==WM_SETFOCUS || msg==WM_KILLFOCUS || msg==CB_SETCURSEL || msg==CB_SHOWDROPDOWN ||
                    msg==WM_LBUTTONDOWN || msg==WM_LBUTTONUP || msg==WM_KEYDOWN || msg==WM_KEYUP ||
                    msg==WM_MOUSEMOVE || msg==WM_MOUSELEAVE || msg==WM_UPDATEUISTATE) {
                    // Combo boxes can paint directly during input, outside WM_PAINT.
                    // Restore the complete face after that native processing finishes.
                    const auto result=DefSubclassProc(wnd,msg,wp,lp);
                    if(!self->destroying_ && IsWindow(wnd)) RedrawWindow(wnd,nullptr,nullptr,RDW_INVALIDATE|RDW_UPDATENOW|RDW_NOERASE);
                    return result;
                }
            }
            if (wnd == self->search_) {
                if (msg == WM_IME_STARTCOMPOSITION) {
                    self->search_ime_composing_ = true;
                } else if (msg == WM_IME_ENDCOMPOSITION) {
                    self->search_ime_composing_ = false;
                    const LRESULT lr = DefSubclassProc(wnd, msg, wp, lp);
                    if (!self->rebuilding_) {
                        self->update_search_action();
                        if (!self->search_settings_.scope && self->active_ < self->queries_.size())
                            self->queries_[self->active_] = window_text(wnd);
                        self->cancel_search_history();
                        SetTimer(self->hwnd_, search_timer, modern_playlist::search_delay_ms, nullptr);
                    }
                    return lr;
                }
                if (msg == WM_KILLFOCUS) self->search_ime_composing_ = false;
                if (msg == WM_GETDLGCODE) {
                    LRESULT res = DefSubclassProc(wnd, msg, wp, lp);
                    const WPARAM key = lp && reinterpret_cast<MSG*>(lp)->message == WM_KEYDOWN
                        ? reinterpret_cast<MSG*>(lp)->wParam : wp;
                    if (key == VK_ESCAPE || (key == VK_RETURN && !self->search_ime_composing_)) {
                        return res | DLGC_WANTALLKEYS;
                    }
                    return res;
                }
                if (msg == WM_CHAR && (wp == VK_ESCAPE || (wp == VK_RETURN && !self->search_ime_composing_))) return 0;
                if (msg == WM_PAINT) {
                    // Let the native edit paint every focused state, including
                    // uncommitted IME composition when its text length is still zero.
                    if (GetFocus()!=wnd && GetWindowTextLengthW(wnd) == 0) {
                        PAINTSTRUCT ps{};
                        HDC dc = BeginPaint(wnd, &ps);
                        if (dc) {
                            int saved = SaveDC(dc);
                            const auto& pal = self->current_palette();
                            RECT client{};
                            GetClientRect(wnd, &client);
                            if(self->core_.rounded_corners) {
                                if(self->artwork_.region==0 && self->background_surface()!=nullptr) {
                                    self->paint_search_face(dc,wnd,client);
                                    modern_playlist::tint_artwork_gdi(dc,client,pal.text,16);
                                } else {
                                    fill(dc,client,self->search_pill_color());
                                }
                            } else {
                                self->paint_search_face(dc,wnd,client);
                            }
                            SelectObject(dc, self->default_font_);
                            SetTextColor(dc, pal.muted);
                            SetBkMode(dc, TRANSPARENT);
                            RECT text_rect = client;
                            text_rect.bottom = std::min(client.bottom, LONG(std::max(1, self->search_line_pixels_)));
                            text_rect.left += self->scale(2);
                            text_rect.right -= self->scale(2);
                            DrawTextW(dc, self->search_placeholder_text(), -1, &text_rect, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
                            RestoreDC(dc, saved);
                            EndPaint(wnd, &ps);
                        }
                        return 0;
                    }
                    return DefSubclassProc(wnd, msg, wp, lp);
                }
                if (msg == WM_ERASEBKGND) {
                    if (GetFocus()!=wnd && GetWindowTextLengthW(wnd) == 0) return 1;
                }
                if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == EM_SETSEL) {
                    LRESULT lr = DefSubclassProc(wnd, msg, wp, lp);
                    if (GetWindowTextLengthW(wnd) == 0) {
                        InvalidateRect(wnd, nullptr, FALSE);
                    }
                    return lr;
                }
                if (msg == WM_SETTEXT) {
                    LRESULT lr = DefSubclassProc(wnd, msg, wp, lp);
                    InvalidateRect(wnd, nullptr, TRUE);
                    return lr;
                }
            }
        } catch (const std::exception& e) { console::error(e.what()); }
        return DefSubclassProc(wnd,msg,wp,lp);
    }
    static LRESULT CALLBACK window_proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self=reinterpret_cast<playlist_view*>(GetWindowLongPtrW(wnd,GWLP_USERDATA));
        if (msg==WM_NCCREATE) {
            self=static_cast<playlist_view*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            self->hwnd_=wnd; SetWindowLongPtrW(wnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(wnd,msg,wp,lp);
        try { return self->message(msg,wp,lp); }
        catch (const std::exception& e) { self->rebuilding_=false; console::error(e.what()); return 0; }
    }
    LRESULT message(UINT msg, WPARAM wp, LPARAM lp) {
        if (msg==WM_DESTROY) { begin_destroy(); return 0; }
        if (msg==WM_NCDESTROY) {
            const auto wnd=hwnd_;
            hwnd_=tabs_=search_=list_=header_=notice_=add_=tab_list_=search_field_=search_scope_=search_action_=ungrouped_view_=grouped_view_=sort_tracks_=grouping_tooltip_=status_=search_mode_btn_=sort_az_=sort_za_=reveal_active_=scrollbar_=search_field_list_=search_scope_list_=nullptr;
            search_is_richedit_=false; search_ime_composing_=false;
            search_themed_=false; themed_dark_=-1;
            SetWindowLongPtrW(wnd,GWLP_USERDATA,0);
            return DefWindowProcW(wnd,msg,wp,lp);
        }
        if (destroying_) return DefWindowProcW(hwnd_,msg,wp,lp);
        switch(msg) {
        case WM_CREATE: {
            auto instance=core_api::get_my_instance();
            // Clip children: the strip's buffered paint must not cover the rename box.
            tabs_=CreateWindowExW(0,L"STATIC",L"Playlist manager",WS_CHILD|WS_TABSTOP|WS_CLIPCHILDREN|SS_NOTIFY,0,0,0,0,hwnd_,nullptr,instance,nullptr);
            add_=CreateWindowExW(0,L"BUTTON",L"+",WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,0,0,0,0,hwnd_,reinterpret_cast<HMENU>(10),instance,nullptr);
            reveal_active_=CreateWindowExW(0,L"BUTTON",L"Show playing playlist",WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,0,0,0,0,hwnd_,reinterpret_cast<HMENU>(20),instance,nullptr);
            tab_list_=CreateWindowExW(0,L"BUTTON",L"Show all playlists",WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,0,0,0,0,hwnd_,reinterpret_cast<HMENU>(12),instance,nullptr);
            status_=CreateWindowExW(0,L"STATIC",L"No active playlist",WS_CHILD|SS_OWNERDRAW|SS_NOTIFY,0,0,0,0,hwnd_,reinterpret_cast<HMENU>(17),instance,nullptr);
            search_mode_btn_=CreateWindowExW(0,L"BUTTON",core_.search_mode?L"Search mode (active)":L"Search mode",WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,0,0,0,0,hwnd_,reinterpret_cast<HMENU>(25),instance,nullptr);
            sort_az_=CreateWindowExW(0,L"BUTTON",L"Sort playlists by name (ascending)",WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,0,0,0,0,hwnd_,reinterpret_cast<HMENU>(18),instance,nullptr);
            sort_za_=CreateWindowExW(0,L"BUTTON",L"Sort playlists by name (descending)",WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,0,0,0,0,hwnd_,reinterpret_cast<HMENU>(19),instance,nullptr);
            search_is_richedit_=false;
            if(richedit_module()) {
                search_=CreateWindowExW(0,MSFTEDIT_CLASS,L"",WS_CHILD|WS_VISIBLE|WS_TABSTOP|ES_AUTOHSCROLL,0,0,0,0,hwnd_,reinterpret_cast<HMENU>(11),instance,nullptr);
                if(search_) {
                    search_is_richedit_=true;
                    SendMessageW(search_,EM_SETTEXTMODE,TM_PLAINTEXT|TM_MULTILEVELUNDO|TM_MULTICODEPAGE,0);
                    SendMessageW(search_,EM_SETEVENTMASK,0,ENM_CHANGE);
                    SendMessageW(search_,EM_SETEDITSTYLE,SES_USECTF,SES_USECTF);
                    SendMessageW(search_,EM_EXLIMITTEXT,0,16384);
                    SendMessageW(search_,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(0,0));
                }
            }
            if(!search_) {
                search_=CreateWindowExW(0,L"EDIT",L"",WS_CHILD|WS_VISIBLE|WS_TABSTOP|ES_AUTOHSCROLL,0,0,0,0,hwnd_,reinterpret_cast<HMENU>(11),instance,nullptr);
                SendMessageW(search_,EM_SETLIMITTEXT,16384,0);
            }
            search_action_=CreateWindowExW(0,L"BUTTON",L"Search history",WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,0,0,0,0,hwnd_,reinterpret_cast<HMENU>(23),instance,nullptr);
            search_field_=CreateWindowExW(0,L"COMBOBOX",L"Search field",WS_CHILD|WS_CLIPSIBLINGS|WS_TABSTOP|CBS_DROPDOWNLIST|CBS_OWNERDRAWFIXED|CBS_HASSTRINGS,0,0,0,0,hwnd_,reinterpret_cast<HMENU>(15),instance,nullptr);
            search_scope_=CreateWindowExW(0,L"COMBOBOX",L"Search scope",WS_CHILD|WS_CLIPSIBLINGS|WS_TABSTOP|CBS_DROPDOWNLIST|CBS_OWNERDRAWFIXED|CBS_HASSTRINGS,0,0,0,0,hwnd_,reinterpret_cast<HMENU>(16),instance,nullptr);
            ungrouped_view_=CreateWindowExW(0,L"BUTTON",L"Ungrouped view",WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,0,0,0,0,hwnd_,reinterpret_cast<HMENU>(21),instance,nullptr);
            grouped_view_=CreateWindowExW(0,L"BUTTON",L"Grouped view",WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,0,0,0,0,hwnd_,reinterpret_cast<HMENU>(22),instance,nullptr);
            sort_tracks_=CreateWindowExW(0,L"BUTTON",L"Sort tracks",WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,0,0,0,0,hwnd_,reinterpret_cast<HMENU>(24),instance,nullptr);
            WNDCLASSW tip_wc{}; tip_wc.hInstance=instance; tip_wc.lpfnWndProc=grouping_tooltip_proc;
            tip_wc.lpszClassName=L"foo_modernplaylist.grouping_tooltip"; tip_wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
            RegisterClassW(&tip_wc);
            grouping_tooltip_=CreateWindowExW(WS_EX_TOPMOST|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TRANSPARENT,tip_wc.lpszClassName,L"",WS_POPUP,
                0,0,0,0,hwnd_,nullptr,instance,this);
            for(const auto& field:modern_playlist::search_fields) SendMessageW(search_field_,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(field.label));
            for(auto label:modern_playlist::search_scopes) SendMessageW(search_scope_,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(label));
            list_=modern_playlist::create_playlist_viewport(hwnd_,instance);
            if (!list_) throw std::runtime_error("Cannot create playlist viewport");
            notice_=CreateWindowExW(0,L"STATIC",L"",WS_CHILD|SS_LEFT,0,0,0,0,hwnd_,nullptr,instance,nullptr);
            // Resolve nested controls once, before installing subclasses.
            header_=ListView_GetHeader(list_);
            scrollbar_=reinterpret_cast<HWND>(SendMessageW(list_,modern_playlist::viewport_scrollbar_window,0,0));
            COMBOBOXINFO combo{sizeof(combo)};
            if (GetComboBoxInfo(search_field_,&combo)) search_field_list_=combo.hwndList;
            if (GetComboBoxInfo(search_scope_,&combo)) search_scope_list_=combo.hwndList;
            for (HWND child:{tabs_,search_,list_,add_,header_,tab_list_,search_field_,search_scope_,search_action_,ungrouped_view_,grouped_view_,sort_tracks_,status_,search_mode_btn_,sort_az_,sort_za_,reveal_active_,notice_,scrollbar_,search_field_list_,search_scope_list_})
                if (child) SetWindowSubclass(child,child_proc,1,reinterpret_cast<DWORD_PTR>(this));
            // The virtual viewport owns its HWND; do not let host dark-list helpers replace it.
            // Establish the tab viewport before inserting/selecting tabs.
            update_dpi(); make_columns(); theme(); layout(); refresh(); register_track_drops(); return 0;
        }
        case WM_ERASEBKGND: if(!startup_filled_) fill_startup_background(); return 1;
        case WM_PAINT: paint_frame(); return 0;
        case WM_LBUTTONDOWN: {
            POINT point{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
            const bool in_text_zone=PtInRect(&search_edit_face_,point) &&
                !PtInRect(&search_count_rect_,point) &&
                (search_selector_sep_x_<0 || point.x<search_selector_sep_x_);
            if(in_text_zone) {
                // The edit's vertical padding belongs to its full clickable face.
                SetFocus(search_); MapWindowPoints(hwnd_,search_,&point,1);
                point.y=std::clamp(point.y,0L,LONG(std::max(0,text_pixels_-1)));
                SendMessageW(search_,msg,wp,MAKELPARAM(point.x,point.y)); return 0;
            }
            break;
        }
        case WM_SETCURSOR:
            if(LOWORD(lp)==HTCLIENT) {
                // The search/clear icon sits on the edit face but is a button;
                // embedded selectors keep the standard arrow cursor.
                if(reinterpret_cast<HWND>(wp)==search_action_) { SetCursor(LoadCursor(nullptr,IDC_HAND)); return TRUE; }
                if(reinterpret_cast<HWND>(wp)==search_field_ || reinterpret_cast<HWND>(wp)==search_scope_) {
                    SetCursor(LoadCursor(nullptr,IDC_ARROW)); return TRUE;
                }
                POINT point{}; GetCursorPos(&point); ScreenToClient(hwnd_,&point);
                const bool in_text_zone=PtInRect(&search_edit_face_,point) &&
                    !PtInRect(&search_count_rect_,point) &&
                    (search_selector_sep_x_<0 || point.x<search_selector_sep_x_);
                if(in_text_zone) { SetCursor(LoadCursor(nullptr,IDC_IBEAM)); return TRUE; }
            }
            break;
        case WM_CANCELMODE:
            close_open_search_popups();
            break;
        case WM_RBUTTONDOWN:
            close_open_search_popups();
            break;
        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
            TrackMouseEvent(&tme);
            update_hover();
            return 0;
        }
        case WM_MOUSELEAVE: {
            update_hover();
            return 0;
        }
        case WM_ACTIVATE: {
            if (LOWORD(wp) == WA_INACTIVE && hover_ != hover_area::none) {
                hover_ = hover_area::none;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            break;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT: {
            const auto& pal = current_palette();
            SetTextColor(reinterpret_cast<HDC>(wp),pal.text);
            // The search selectors' faces use the search box's colors too. A
            // drop-down list's face paints natively while it opens, before the
            // panel repaints it.
            const bool search_control=reinterpret_cast<HWND>(lp)==search_ ||
                reinterpret_cast<HWND>(lp)==search_field_ || reinterpret_cast<HWND>(lp)==search_scope_;
            if(artwork_.region==0) if(auto pixels=background_surface()) {
                auto& brush=search_control?search_surface_brush_:surface_brush_;
                if(!brush) {
                    auto info=modern_playlist::artwork_bitmap_info(*pixels); void* bits=nullptr;
                    auto bitmap=CreateDIBSection(reinterpret_cast<HDC>(wp),&info,DIB_RGB_COLORS,&bits,nullptr,0);
                    if(bitmap && bits) {
                        auto composed=*pixels;
                        if(search_control) {
                            modern_playlist::cover_pixels tint{1,1,{GetBValue(pal.search_bg),GetGValue(pal.search_bg),GetRValue(pal.search_bg),255}};
                            modern_playlist::composite_image(composed,tint,72,0);
                            if(core_.rounded_corners) {
                                modern_playlist::cover_pixels pill{1,1,{GetBValue(pal.text),GetGValue(pal.text),GetRValue(pal.text),255}};
                                modern_playlist::composite_image(composed,pill,16,0);
                            }
                        }
                        memcpy(bits,composed.bgra.data(),composed.bgra.size()); brush=CreatePatternBrush(bitmap);
                    }
                    if(bitmap) DeleteObject(bitmap);
                }
                if(brush) { POINT origin{}; MapWindowPoints(reinterpret_cast<HWND>(lp),hwnd_,&origin,1);
                    SetBrushOrgEx(reinterpret_cast<HDC>(wp),-origin.x,-origin.y,nullptr); SetBkMode(reinterpret_cast<HDC>(wp),TRANSPARENT); return reinterpret_cast<LRESULT>(brush); }
            }
            const bool rounded_search=search_control && core_.rounded_corners;
            SetBkColor(reinterpret_cast<HDC>(wp),rounded_search?search_pill_color():search_control?pal.search_bg:pal.surface);
            return reinterpret_cast<LRESULT>(rounded_search && search_pill_brush_?search_pill_brush_:search_control?edit_background_:background_);
        }
        case WM_CTLCOLORLISTBOX:
            if(reinterpret_cast<HWND>(lp)==search_field_list_ || reinterpret_cast<HWND>(lp)==search_scope_list_) {
                SetBkColor(reinterpret_cast<HDC>(wp),search_popup_color());
                SetTextColor(reinterpret_cast<HDC>(wp),current_palette().text);
                // A real brush: a stock DC brush takes its color from the DC it
                // is used on, which is white unless it is the one set here.
                SetDCBrushColor(reinterpret_cast<HDC>(wp),search_popup_color());
                return reinterpret_cast<LRESULT>(popup_background_?popup_background_:GetStockObject(DC_BRUSH));
            }
            // A drop-down list's selection field can ask for list colors as it
            // opens. Unanswered, it got the system's white window brush.
            if(reinterpret_cast<HWND>(lp)==search_field_ || reinterpret_cast<HWND>(lp)==search_scope_) {
                SetBkColor(reinterpret_cast<HDC>(wp),search_edit_bg_color());
                SetTextColor(reinterpret_cast<HDC>(wp),current_palette().text);
                return reinterpret_cast<LRESULT>(core_.rounded_corners && search_pill_brush_?search_pill_brush_:edit_background_);
            }
            break;
        case WM_MEASUREITEM: {
            auto* measure=reinterpret_cast<MEASUREITEMSTRUCT*>(lp);
            if(measure->CtlID==15 || measure->CtlID==16) { measure->itemHeight=text_pixels_+scale(6); return TRUE; }
            break;
        }
        case WM_DRAWITEM: {
            auto* draw=reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            if(draw->CtlType==ODT_MENU) break;
            // The search row's faces paint off screen, so a repaint never shows
            // a half-drawn face (see paint_buffered()).
            auto buffered=[&](auto&& paint) {
                paint_buffered(draw->hDC,draw->rcItem,[&](HDC target) { auto copy=*draw; copy.hDC=target; paint(copy); });
            };
            if(draw->hwndItem==search_action_) { buffered([&](const DRAWITEMSTRUCT& item) { draw_search_action(item); }); return TRUE; }
            if(draw->hwndItem==ungrouped_view_ || draw->hwndItem==grouped_view_ || draw->hwndItem==sort_tracks_) {
                buffered([&](const DRAWITEMSTRUCT& item) { draw_grouping_button(item); }); return TRUE;
            }
            if(draw->hwndItem==search_field_ || draw->hwndItem==search_scope_) {
                if(draw->itemState&ODS_COMBOBOXEDIT) {
                    RECT rect{}; GetClientRect(draw->hwndItem,&rect);
                    paint_buffered(draw->hDC,rect,[&](HDC target) { draw_search_selector(target,draw->hwndItem,rect); }); return TRUE;
                }
                const auto& pal=current_palette(); const int saved=SaveDC(draw->hDC);
                const bool selected=(draw->itemState&ODS_SELECTED)!=0;
                const auto base=search_popup_color();
                fill(draw->hDC,draw->rcItem,base);
                if(selected) {
                    if(core_.rounded_corners) {
                        RECT pill=draw->rcItem;
                        const int ix=scale(3), iy=std::max(1,scale(1));
                        if(pill.right-pill.left>2*ix) { pill.left+=ix; pill.right-=ix; }
                        if(pill.bottom-pill.top>2*iy) { pill.top+=iy; pill.bottom-=iy; }
                        modern_playlist::fill_rounded_rect_gdi(draw->hDC,pill,button_corner_radius(),blend(base,pal.text,14),255);
                    } else {
                        fill(draw->hDC,draw->rcItem,blend(base,pal.text,12));
                    }
                }
                SetTextColor(draw->hDC,pal.text); SetBkMode(draw->hDC,TRANSPARENT); SelectObject(draw->hDC,default_font_);
                if(draw->itemID!=UINT(-1)) {
                    const auto length=SendMessageW(draw->hwndItem,CB_GETLBTEXTLEN,draw->itemID,0);
                    if(length>=0) {
                        std::wstring text(size_t(length)+1,L'\0'); SendMessageW(draw->hwndItem,CB_GETLBTEXT,draw->itemID,reinterpret_cast<LPARAM>(text.data()));
                        RECT label=draw->rcItem; label.left+=scale(6);
                        DrawTextW(draw->hDC,text.c_str(),-1,&label,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
                    }
                }
                RestoreDC(draw->hDC,saved); return TRUE;
            }
            if(draw->hwndItem==status_) {
                const auto& pal=current_palette();
                const int saved=SaveDC(draw->hDC);
                fill(draw->hDC,draw->rcItem,pal.surface);
                const bool status_artwork=paint_artwork_surface(draw->hDC,draw->hwndItem,draw->rcItem);
                paint_status_top_divider(draw->hDC,draw->rcItem,status_artwork);
                SetBkMode(draw->hDC,TRANSPARENT); SelectObject(draw->hDC,tabs_font_); SetTextColor(draw->hDC,pal.text);
                const auto text=window_text(status_);
                RECT rect=draw->rcItem; rect.left+=scale(6); rect.right=std::max(rect.left,rect.right-scale(6));
                if(!status_notice_.empty()) {
                    SIZE size{}; GetTextExtentPoint32W(draw->hDC,status_notice_.c_str(),int(status_notice_.size()),&size);
                    const int lock_size=status_notice_lock_?std::min(scale(14),int(rect.bottom-rect.top)):0;
                    const int lock_gap=status_notice_lock_ && lock_size>0?scale(4):0;
                    const int total_notice=int(size.cx)+lock_size+lock_gap;
                    const int notice_left=std::max(int(rect.left),int(rect.right)-total_notice);
                    RECT note_rect{notice_left+lock_size+lock_gap,rect.top,rect.right,rect.bottom};
                    DrawTextW(draw->hDC,status_notice_.c_str(),int(status_notice_.size()),&note_rect,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
                    if(status_notice_lock_ && lock_size>0 && notice_left+lock_size<=rect.right) {
                        RECT icon_rect{notice_left,rect.top,notice_left+lock_size,rect.bottom};
                        draw_lock(draw->hDC,icon_rect,icon_color(pal.surface));
                    }
                    rect.right=std::max(int(rect.left),notice_left-scale(12));
                } else if(zoom_shown_) {
                    // While zooming, the zoom at the right; the count keeps the rest.
                    const auto zoom=L"Zoom: "+std::to_wstring(zoom_percent_)+L"%";
                    DrawTextW(draw->hDC,zoom.c_str(),int(zoom.size()),&rect,DT_RIGHT|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
                    SIZE size{}; GetTextExtentPoint32W(draw->hDC,zoom.c_str(),int(zoom.size()),&size);
                    rect.right=std::max(rect.left,rect.right-int(size.cx)-scale(12));
                }
                DrawTextW(draw->hDC,text.c_str(),int(text.size()),&rect,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
                RestoreDC(draw->hDC,saved); return TRUE;
            }
            if(is_manager_button(draw->hwndItem)) {
                draw_manager_button(*draw); return TRUE;
            }
            break;
        }
        case WM_MOUSEWHEEL: {
            if (GET_KEYSTATE_WPARAM(wp)&MK_CONTROL) { zoom(GET_WHEEL_DELTA_WPARAM(wp)); return 0; }
            if (show_tabs_) {
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd_, &pt);
                RECT strip{}; GetWindowRect(tabs_,&strip); MapWindowPoints(nullptr,hwnd_,reinterpret_cast<POINT*>(&strip),2);
                if (pt.y >= strip.top && pt.y < strip.bottom) {
                    on_tabs_wheel(GET_WHEEL_DELTA_WPARAM(wp),!(GET_KEYSTATE_WPARAM(wp)&MK_SHIFT));
                    return 0;
                }
            }
            break;
        }
        case WM_MOUSEHWHEEL: {
            if (show_tabs_) {
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd_, &pt);
                RECT strip{}; GetWindowRect(tabs_,&strip); MapWindowPoints(nullptr,hwnd_,reinterpret_cast<POINT*>(&strip),2);
                if (pt.y >= strip.top && pt.y < strip.bottom) {
                    on_tabs_wheel(-GET_WHEEL_DELTA_WPARAM(wp));
                    return 0;
                }
            }
            break;
        }
        case WM_DPICHANGED:
        case 0x02E3: // WM_DPICHANGED_AFTERPARENT (newer than the SDK minimum target)
            close_tab_list_popup(); capture_columns(); update_dpi(); theme(); make_columns(); layout(); invalidate_all(); return 0;
        case WM_SIZE: close_tab_list_popup(); cancel_header_drag(); cancel_tab_drag(); own_geometry_changed(); layout(); invalidate_all(); return 0;
        case WM_MOVE: own_geometry_changed(); invalidate_all(); return 0;
        case parent_repaint_message: parent_repaint_posted_=false; invalidate_all(); return 0;
        case WM_SETFOCUS: SetFocus(list_); return 0;
        case WM_MBUTTONUP: {
            if(drag_tab_<0 && !header_ghost_ && header_resize_left_<0 && !dragging_tracks_) {
                POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
                ClientToScreen(hwnd_,&pt);
                auto in_band=[&](HWND control) {
                    RECT band{}; return control && IsWindowVisible(control) && GetWindowRect(control,&band) && pt.y>=band.top && pt.y<band.bottom;
                };
                if((show_tabs_ && in_band(tabs_)) || (show_status_ && in_band(status_)) || in_band(list_)) show_tab_list();
            }
            return 0;
        }
        case WM_COMMAND:
            if(LOWORD(wp)==23 && HIWORD(wp)==BN_CLICKED) {
                const bool has_text=GetWindowTextLengthW(search_)>0;
                if(search_settings_.compact_search_bar) {
                    RECT rc{}; GetClientRect(search_action_,&rc);
                    const int split=int(rc.right)-scale(core_.rounded_corners?18:12);
                    const bool on_chevron=!has_text || (search_action_click_x_>=split && split>0);
                    search_action_click_x_=-1;
                    if(on_chevron) show_compact_search_menu();
                    else { clear_search(); focus_search(); }
                } else {
                    if(has_text) { clear_search(); focus_search(); }
                    else show_search_history_menu();
                }
                return 0;
            }
            if(LOWORD(wp)==25 && HIWORD(wp)==BN_CLICKED) { toggle_search_mode(); return 0; }
            if(LOWORD(wp)==24 && HIWORD(wp)==BN_CLICKED) { show_sort_menu(); return 0; }
            if((LOWORD(wp)==21 || LOWORD(wp)==22) && HIWORD(wp)==BN_CLICKED) {
                set_grouped_view(LOWORD(wp)==22); return 0;
            }
            if((LOWORD(wp)==15 || LOWORD(wp)==16) && (HIWORD(wp)==CBN_DROPDOWN || HIWORD(wp)==CBN_CLOSEUP)) {
                const HWND control=reinterpret_cast<HWND>(lp);
                open_search_selector_=HIWORD(wp)==CBN_DROPDOWN?control:nullptr;
                if(HIWORD(wp)==CBN_CLOSEUP) {
                    hovered_search_selector_=nullptr;
                    if(search_selector_mouse_ && GetFocus()==control) SetFocus(search_);
                }
                RedrawWindow(control,nullptr,nullptr,RDW_INVALIDATE|RDW_UPDATENOW|RDW_NOERASE);
                // The selector places and shows its list next (see open_search_popup()).
                opening_search_popup_=HIWORD(wp)!=CBN_DROPDOWN?nullptr:control==search_field_?search_field_list_:search_scope_list_;
                return 0;
            }
            if((LOWORD(wp)==15 || LOWORD(wp)==16) && HIWORD(wp)==CBN_SELCHANGE) {
                KillTimer(hwnd_,search_timer);
                search_settings_.field=unsigned(SendMessageW(search_field_,CB_GETCURSEL,0,0));
                search_settings_.scope=unsigned(SendMessageW(search_scope_,CB_GETCURSEL,0,0));
                if(!search_settings_.scope && active_<queries_.size()) queries_[active_]=window_text(search_);
                if(search_) InvalidateRect(search_,nullptr,TRUE);
                layout();
                apply_search(); return 0;
            }
            if ((LOWORD(wp)==18 || LOWORD(wp)==19) && HIWORD(wp)==BN_CLICKED) { sort_playlists(LOWORD(wp)==18); return 0; }
            if (LOWORD(wp)==IDCANCEL) { clear_search(); return 0; }
            if (LOWORD(wp)==10 && HIWORD(wp)==BN_CLICKED) { new_playlist(); SendMessageW(add_,BM_SETSTATE,FALSE,0); SetFocus(tabs_); InvalidateRect(add_,nullptr,FALSE); }
            if (LOWORD(wp)==20 && HIWORD(wp)==BN_CLICKED) { reveal_playing_track(); return 0; }
            if (LOWORD(wp)==12 && HIWORD(wp)==BN_CLICKED) {
                if(tab_list_suppress_click_) { tab_list_suppress_click_=false; return 0; }
                show_tab_list();
            }
            if (LOWORD(wp)==11 && HIWORD(wp)==EN_CHANGE && !rebuilding_) {
                if(search_ime_composing_) return 0;
                clear_paste_notice();
                update_search_action();
                int len = GetWindowTextLengthW(search_);
                if (len <= 1) {
                    InvalidateRect(search_, nullptr, TRUE);
                }
                if (!search_settings_.scope && active_<queries_.size()) queries_[active_]=window_text(search_);
                cancel_search_history();
                SetTimer(hwnd_,search_timer,modern_playlist::search_delay_ms,nullptr);
            }
            return 0;
        case state_message: SetTimer(hwnd_,state_timer,1,nullptr); return 0;
        case rename_message: if(rename_edit_ && reinterpret_cast<HWND>(wp)==rename_edit_ && GetFocus()!=rename_edit_) end_rename(true); return 0;
        case cover_ready_message: finish_cover(); return 0;
        case dynamic_info_message: refresh_dynamic_playback(); return 0;
        case WM_TIMER:
            if(wp==7) { drop_targets_.tick(); return 0; } if(wp==incremental_timer) {
            if(incremental_.expired(GetTickCount64())) clear_incremental(); return 0;
        } if(wp==5) {
            if(drag_epoch_!=playlist_epoch_ || !drag_tab_moved_) { cancel_tab_drag(); return 0; }
            POINT pt{}; GetCursorPos(&pt); ScreenToClient(tabs_,&pt);
            if(pt.x<scale(20)) scroll_tabs(-1); else if(pt.x>=manager_.viewport-scale(20)) scroll_tabs(1);
            drag_before_=manager_.insertion(pt.x); if(modern_playlist::library_pinned(0)) drag_before_=std::max(1,drag_before_);
            InvalidateRect(tabs_,nullptr,FALSE); return 0;
        } if(wp==header_divider_timer) { update_header_dividers(true); return 0;
        } if(wp==zoom_indicator_timer) { hide_zoom_indicator(); return 0;
        } if(wp==status_notice_timer) { hide_status_notice(); return 0;
        } if(wp==paste_notice_timer) { clear_paste_notice(); return 0;
        } if(wp==4) { finish_cover(); return 0; } if(wp==wallpaper_timer) { finish_wallpaper(); return 0; } if(wp==parent_timer) { check_parent_background(); return 0; } if (wp==state_timer) { KillTimer(hwnd_,state_timer); update_state_deferred(); return 0; } if (wp==search_timer) { KillTimer(hwnd_,search_timer); apply_search(); return 0; } if (wp==search_history_timer) { KillTimer(hwnd_,search_history_timer); if(!destroying_ && !pending_history_query_.empty() && pending_history_query_==applied_query_) record_applied_search_history(pending_history_query_); pending_history_query_.clear(); } return 0;
        case fit_columns_message: fit_columns(); return 0;
        case header_order_message: save_playlist_columns(); fit_columns(); return 0;
        case refresh_message: if (pending_) refresh(); return 0;
        case WM_NOTIFY: {
            auto* h=reinterpret_cast<NMHDR*>(lp);
            if (h->hwndFrom==list_) {
                if(h->code==modern_playlist::viewport_group_select) {
                    const int g=reinterpret_cast<modern_playlist::viewport_group_request*>(lp)->group;
                    if(!pending_ && g>=0 && size_t(g)<group_members_.size() && !group_members_[g].empty()) {
                        // Use playlist occurrences, including collapsed members.
                        // Preserve selection outside the current search results.
                        const auto members=group_members_[g];
                        bit_array_bittable affected(items_.get_count()), selected(items_.get_count());
                        for(auto item:filtered_rows_) affected.set(item,true);
                        for(auto item:members) selected.set(item,true);
                        auto pm=playlist_manager::get();
                        // A collapsed group's first track is focused but hidden;
                        // see on_item_ensure_visible().
                        group_click_item_=size_t(g)<groups_.size() && groups_[g].collapsed?members.front():pfc::infinite_size;
                        group_click_time_=GetTickCount64();
                        pm->playlist_set_selection(active_,affected,selected);
                        pm->playlist_set_focus_item(active_,members.front());
                    }
                    return 0;
                }
                if(h->code==modern_playlist::viewport_group_drag) {
                    const int g=reinterpret_cast<modern_playlist::viewport_group_request*>(lp)->group;
                    if(!pending_ && g>=0 && size_t(g)<group_members_.size()) start_track_drag(group_members_[g]);
                    return 0;
                }
                if(h->code==modern_playlist::viewport_group_toggle) {
                    const auto& request=*reinterpret_cast<modern_playlist::viewport_group_request*>(lp);
                    const int g=request.group;
                    if(!pending_ && g>=0 && size_t(g)<groups_.size()) {
                        search_reveal_=pfc::infinite_size; group_click_item_=pfc::infinite_size;
                        collapsed_[group_ids_[g]]=request.collapse;
                        if(groups_[g].collapsed!=request.collapse) refresh(false);
                    }
                    return 0;
                }
                if(h->code==modern_playlist::viewport_background) {
                    auto& request=*reinterpret_cast<modern_playlist::viewport_background_request*>(lp);
                    request.pixels=background_surface(); MapWindowPoints(list_,hwnd_,&request.origin,1); return 0;
                }
                if(h->code==modern_playlist::viewport_group_cover) {
                    auto& request=*reinterpret_cast<modern_playlist::viewport_group_request*>(lp);
                    if(!pending_ && request.group>=0 && size_t(request.group)<group_members_.size())
                        request.pixels=group_cover(group_members_[request.group].front(),request.load,request.artist,request.size);
                    return 0;
                }
                if(h->code==modern_playlist::viewport_row_cover) {
                    auto& request=*reinterpret_cast<modern_playlist::viewport_cover_request*>(lp);
                    if(!pending_ && request.row>=0 && size_t(request.row)<rows_.size())
                        request.pixels=group_cover(rows_[request.row],request.load,request.artist,request.size);
                    return 0;
                }
                if (h->code==modern_playlist::viewport_row_info) {
                    auto& request=*reinterpret_cast<modern_playlist::viewport_row_request*>(lp);
                    if (request.row>=0 && static_cast<size_t>(request.row)<row_data_.size()) {
                        const auto& row=row_data_[request.row]; request.global_index=row.track_index; request.group_index=row.track_index_in_group;
                        request.playing=row.playing; request.paused=row.paused;
                        request.queue=modern_playlist::queue_position_text(row.queue_positions);
                    }
                    return 0;
                }
                if(h->code==modern_playlist::viewport_show_playing) { reveal_playing_track(); return 0; }
                if (h->code==modern_playlist::viewport_special_edit) {
                    const auto& request=*reinterpret_cast<modern_playlist::viewport_special_request*>(lp);
                    if(!pending_ && request.row>=0 && size_t(request.row)<rows_.size() && request.column>=0 && size_t(request.column)<visible_columns_.size()) {
                        const auto& ref=columns_[visible_columns_[request.column]].ref;
                        const auto kind=ref=="Mood"?modern_playlist::special_column::mood:ref=="Rating"?modern_playlist::special_column::rating:modern_playlist::special_column::none;
                        if(kind!=modern_playlist::special_column::none && request.value>=0 && request.value<=(kind==modern_playlist::special_column::mood?1:5)) {
                            try { modern_playlist::write_special_column(hwnd_,items_[rows_[request.row]],kind,request.value); }
                            catch(const std::exception& error) { popup_message::g_show(error.what(),"Modern Playlist: metadata update failed"); }
                        }
                    }
                    return 0;
                }
                if (h->code==modern_playlist::viewport_cell_info) {
                    auto& request=*reinterpret_cast<modern_playlist::viewport_cell_request*>(lp);
                    if (request.row>=0 && static_cast<size_t>(request.row)<rows_.size() && request.column>=0 && static_cast<size_t>(request.column)<visible_columns_.size()) {
                        const auto& col=columns_[visible_columns_[request.column]]; request.state_column=col.state;
                        request.cover=col.ref=="Cover" || col.ref=="ArtistArt"; request.artist=col.ref=="ArtistArt";
                        request.primary_fields=col.primary_fields; request.secondary_fields=col.secondary_fields;
                        request.primary_searchable=core_.search_mode && !col.primary_search_tag.empty();
                        request.secondary_searchable=core_.search_mode && !col.secondary_search_tag.empty();
                        request.special=col.ref=="Mood"?modern_playlist::special_column::mood:col.ref=="Rating"?modern_playlist::special_column::rating:modern_playlist::special_column::none;
                        if (core_.extra_line && !col.state && !col.secondary_pattern.empty()) {
                            column secondary=col; secondary.script=col.secondary_script; pfc::string8 text;
                            format_cell(request.row,secondary,text); request.secondary=wide(text.c_str());
                        }
                    }
                    return 0;
                }
                if (h->code==modern_playlist::viewport_quick_search) {
                    const auto& request=*reinterpret_cast<modern_playlist::viewport_quick_search_request*>(lp);
                    auto run_quick_search=[&](const std::wstring& query) {
                        if(query.empty()) return;
                        KillTimer(hwnd_,search_timer);
                        cancel_search_history();
                        search_settings_.visible=true;
                        search_settings_.field=0;
                        update_search_controls();
                        rebuilding_=true; SetWindowTextW(search_,query.c_str()); rebuilding_=false;
                        apply_search_edit_colors();
                        if(!search_settings_.scope && active_<queries_.size()) queries_[active_]=query;
                        layout();
                        apply_search(true);
                    };
                    if(!pending_ && core_.search_mode && request.group>=0 && static_cast<size_t>(request.group)<groups_.size() &&
                       request.group_slot>=0 && request.group_slot<6 && grouping_.active() && grouping_.pattern<grouping_.patterns.size()) {
                        const auto& pattern=grouping_.patterns[grouping_.pattern];
                        const std::string* sources[]={&pattern.l1,&pattern.r1,&pattern.l2,&pattern.r2,&pattern.l3,&pattern.r3};
                        const std::string tag=modern_playlist::quick_search_tag_for_column(*sources[request.group_slot],"");
                        if(!tag.empty()) {
                            const auto& grp=groups_[static_cast<size_t>(request.group)];
                            const std::wstring* labels[]={&grp.l1,&grp.r1,&grp.l2,&grp.r2,&grp.l3,&grp.r3};
                            const auto plain=modern_playlist::parse_colors(*labels[request.group_slot]).text;
                            run_quick_search(modern_playlist::build_quick_search_query(tag,plain));
                        }
                    } else if(!pending_ && core_.search_mode && request.row>=0 && static_cast<size_t>(request.row)<rows_.size() &&
                       request.column>=0 && static_cast<size_t>(request.column)<visible_columns_.size()) {
                        const auto& col=columns_[visible_columns_[request.column]];
                        const std::string& tag=request.secondary?col.secondary_search_tag:col.primary_search_tag;
                        if(!tag.empty()) {
                            column target_col=col;
                            if(request.secondary) target_col.script=col.secondary_script;
                            pfc::string8 raw_text;
                            format_cell(static_cast<size_t>(request.row),target_col,raw_text);
                            const auto plain=modern_playlist::parse_colors(wide(raw_text.c_str())).text;
                            run_quick_search(modern_playlist::build_quick_search_query(tag,plain));
                        }
                    }
                    return 0;
                }
                if (h->code==modern_playlist::viewport_tooltip_info) {
                    auto& request=*reinterpret_cast<modern_playlist::viewport_tooltip_request*>(lp);
                    if (!pending_ && core_.tooltips && request.row>=0 && static_cast<size_t>(request.row)<rows_.size()) {
                        auto pm=playlist_manager::get(); t_size track=rows_[request.row];
                        if(core_.selected_tooltips) {
                            bit_array_bittable selection(items_.get_count()); pm->playlist_get_selection_mask(active_,selection);
                            track=selection.find_first(true,0,items_.get_count());
                            if(track>=items_.get_count()) return 0;
                        }
                        pfc::string8 text; pm->playlist_item_format_title(active_,track,nullptr,text,tooltip_script_,nullptr,play_control::display_level_all);
                        request.text=wide(text.c_str());
                    }
                    return 0;
                }

                if (h->code==LVN_GETDISPINFOW) {
                    auto* info=reinterpret_cast<NMLVDISPINFOW*>(lp); auto& item=info->item;
                    if ((item.mask & LVIF_TEXT) && item.iItem>=0 && static_cast<size_t>(item.iItem)<rows_.size() && item.iSubItem>=0 && static_cast<size_t>(item.iSubItem)<visible_columns_.size()) {
                        pfc::string8 text; format_cell(static_cast<size_t>(item.iItem),columns_[visible_columns_[item.iSubItem]],text);
                        cell_=wide(text.c_str()); item.pszText=cell_.data();
                    } return 0;
                }
                if(h->code==modern_playlist::viewport_width_changed) { PostMessageW(hwnd_,fit_columns_message,0,0); return 0; }
                if (h->code==LVN_ITEMCHANGED || h->code==LVN_ODSTATECHANGED) {
                    select_view();
                    // With nothing playing, the background follows the focused track.
                    // The current image stays until finish_wallpaper() repaints with
                    // its replacement; recomposing and repainting the whole panel on
                    // every selection change made it flicker.
                    if(artwork_.enabled && !play_control::get()->is_playing()) request_wallpaper();
                    return 0;
                }
                if (h->code==NM_DBLCLK) { if (reinterpret_cast<NMITEMACTIVATE*>(lp)->iItem>=0) default_action(); return 0; }
                if (h->code==LVN_BEGINDRAG && !pending_) { start_track_drag(); return 0; }
                if (h->code==LVN_COLUMNCLICK) { click_column_header(reinterpret_cast<NMLISTVIEW*>(lp)->iSubItem); return 0; }
            }
            break;
        }
        case WM_CONTEXTMENU: {
            close_tab_list_popup();
            close_open_search_popups();
            if (is_layout_editing()) {
                // Default UI owns this menu. Identify the whole UI element,
                // preserving screen coordinates and the keyboard (-1,-1) marker.
                // A host menu command may remove or replace this panel.
                ui_element_instance::ptr keep_alive=this;
                return DefWindowProcW(hwnd_,msg,reinterpret_cast<WPARAM>(hwnd_),lp);
            }
            HWND source=reinterpret_cast<HWND>(wp); POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
            if(source==status_ || source==search_mode_btn_ || source==sort_az_ || source==sort_za_) return 0;
            if (pt.x==-1 && pt.y==-1) {
                pt={10,10};
                if(source==tabs_) { manager_.reveal(active_==pfc::infinite_size?-1:int(active_)); RECT tab{};
                    if(tab_rect(int(active_),&tab)) pt={std::max(0L,tab.left)+scale(8),scale(8)};
                }
                if (source==list_) {
                    RECT row{}; int focus=ListView_GetNextItem(list_,-1,LVNI_FOCUSED);
                    if (focus>=0 && ListView_GetItemRect(list_,focus,&row,LVIR_BOUNDS)) pt={row.left+8,row.top+8};
                    else { RECT header{}; GetWindowRect(header_,&header); pt.y=header.bottom-header.top+8; }
                }
                ClientToScreen(source,&pt);
            }
            RECT header{}; GetWindowRect(header_,&header);
            if ((source==list_ || source==header_) && PtInRect(&header,pt)) column_menu(pt);
            else if (source==tabs_ || source==add_ || source==tab_list_ || source==reveal_active_) tab_menu(pt);
            else if(source==hwnd_ && show_tabs_) {
                RECT strip{}; GetWindowRect(tabs_,&strip);
                if(pt.y>=strip.top && pt.y<strip.bottom) tab_menu(pt); else break;
            }
            else if (source==list_ && !pending_) {
                track_menu(pt);
            } else break;
            return 0;
        }
        }
        return DefWindowProcW(hwnd_,msg,wp,lp);
    }
    static std::shared_ptr<modern_playlist::cover_pixels> load_artwork(metadb_handle_ptr handle,
            album_art_manager_v2::ptr manager,const std::wstring& path,bool artist,unsigned maximum,unsigned blur,abort_callback& abort,bool allow_stub=false) {
        const HRESULT initialized=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        struct com_scope { HRESULT result; ~com_scope(){if(SUCCEEDED(result)) CoUninitialize();} } scope{initialized};
        try {
            Microsoft::WRL::ComPtr<IStream> stream;
            if(path.empty()) {
                if(handle.is_empty()) return {};
                metadb_handle_list tracks; tracks.add_item(handle);
                const GUID id=artist?album_art_ids::artist:album_art_ids::cover_front;
                pfc::list_t<GUID> ids; ids.add_item(id);
                album_art_data_ptr data;
                try {
                    auto extractor=manager->open(tracks,ids,abort);
                    if(extractor.is_valid()) data=extractor->query(id,abort);
                } catch(const exception_aborted&) { throw; }
                catch(...) {}
                if(data.is_empty() && allow_stub) {
                    try {
                        auto stub=manager->open_stub(abort);
                        if(stub.is_valid()) data=stub->query(id,abort);
                    } catch(const exception_aborted&) { throw; }
                    catch(...) {}
                }
                if(data.is_empty() || data->get_size()>32*1024*1024) return {};
                stream.Attach(SHCreateMemStream(static_cast<const BYTE*>(data->get_ptr()),static_cast<UINT>(data->get_size())));
                if(!stream) return {};
            }
            std::wstring native_path=path;
            if(!path.empty()) {
                std::wstring resolved_path=path;
                if(resolved_path[0]==L'~' && (resolved_path.size()==1 || resolved_path[1]==L'\\' || resolved_path[1]==L'/')) {
                    pfc::string8 profile_native;
                    const char* profile_raw=core_api::get_profile_path();
                    std::wstring profile_dir;
                    if(profile_raw && *profile_raw) {
                        if(filesystem::g_get_native_path(profile_raw,profile_native,abort)) profile_dir=wide(profile_native.c_str());
                        else {
                            std::string raw(profile_raw);
                            if(raw.rfind("file://",0)==0) raw.erase(0,7);
                            profile_dir=wide(raw.c_str());
                        }
                    }
                    resolved_path=modern_playlist::expand_profile_path(resolved_path,std::move(profile_dir));
                }
                pfc::string8 native;
                if(filesystem::g_get_native_path(utf8(resolved_path).c_str(),native,abort)) native_path=wide(native.c_str());
                else native_path=std::move(resolved_path);
            }
            auto pixels=modern_playlist::decode_artwork(stream.Get(),native_path,maximum,abort);
            if(pixels) modern_playlist::box_blur(*pixels,blur);
            abort.check(); return pixels;
        } catch(...) { return {}; }
    }
    std::shared_ptr<modern_playlist::cover_pixels> group_cover(t_size track,bool load,bool artist=false,unsigned requested_px=0) {
        if(track>=items_.get_count()) return {};
        const auto handle=items_[track];
        const unsigned bucket=modern_playlist::cover_cache_bucket(requested_px);
        const std::string base=std::string(artist?"artist:":"cover:")+handle->get_path()+"#"+std::to_string(handle->get_subsong_index());
        const std::string key=base+"@"+std::to_string(bucket);
        std::shared_ptr<modern_playlist::cover_pixels> cached;
        const bool found=covers_.lookup(key,cached);
        const bool is_stale=found && covers_.stale(key);
        if(found && !is_stale) return cached;
        // Reuse a higher-resolution cached bucket for the same track when available.
        if(!found) {
            for(unsigned higher : {128U,256U}) {
                if(higher<=bucket) continue;
                const std::string hi_key=base+"@"+std::to_string(higher);
                std::shared_ptr<modern_playlist::cover_pixels> hi;
                if(covers_.lookup(hi_key,hi) && !covers_.stale(hi_key)) return hi;
            }
        }
        if(load && !destroying_) {
            bool launch=false;
            const auto epoch=artwork_epoch_;
            {
                std::lock_guard<std::mutex> lock(cover_loader_->mutex);
                const std::pair<size_t,std::string> flight{epoch,key};
                if(cover_loader_->active_jobs<max_cover_jobs && cover_loader_->in_flight.count(flight)==0) {
                    cover_loader_->in_flight.insert(flight);
                    ++cover_loader_->active_jobs;
                    cover_loader_->notify_hwnd=hwnd_;
                    launch=true;
                }
            }
            if(launch) {
                prune_finished_cover_jobs();
                auto manager=album_art_manager_v2::get(); auto* abort=&cover_abort_;
                const bool allow_stub=artwork_.use_stub;
                const std::wstring disk_dir=disk_cover_cache_dir();
                const uint64_t mtime=uint64_t(handle->get_filetimestamp());
                const std::string disk_key=key+(allow_stub?":stub":"");
                auto loader=cover_loader_;
                cover_jobs_.push_back(std::async(std::launch::async,
                    [handle,manager,abort,artist,bucket,allow_stub,is_stale,disk_dir,mtime,key,disk_key,epoch,loader] {
                        std::shared_ptr<modern_playlist::cover_pixels> pixels;
                        bool hit=false;
                        if(!is_stale && !disk_dir.empty() && mtime!=0)
                            hit=modern_playlist::read_disk_cover(disk_dir,disk_key,mtime,pixels);
                        if(!hit) {
                            pixels=load_artwork(handle,manager,{},artist,bucket,0,*abort,allow_stub);
                            if(!abort->is_aborting() && !disk_dir.empty() && mtime!=0) {
                                modern_playlist::write_disk_cover(disk_dir,disk_key,mtime,pixels);
                                if((loader->disk_writes.fetch_add(1,std::memory_order_relaxed)+1)%256==0 &&
                                   !loader->prune_running.exchange(true,std::memory_order_acq_rel)) {
                                    modern_playlist::prune_disk_cover_cache(disk_dir,*abort);
                                    loader->prune_running.store(false,std::memory_order_release);
                                }
                            }
                        }
                        HWND notify=nullptr;
                        {
                            std::lock_guard<std::mutex> lock(loader->mutex);
                            loader->completed.push_back({key,epoch,std::move(pixels)});
                            loader->in_flight.erase({epoch,key});
                            if(loader->active_jobs>0) --loader->active_jobs;
                            if(loader->alive.load(std::memory_order_acquire) && !loader->notify_posted && loader->notify_hwnd) {
                                loader->notify_posted=true;
                                notify=loader->notify_hwnd;
                            }
                        }
                        if(notify) PostMessageW(notify,cover_ready_message,0,0);
                    }));
            }
        }
        // A stale image stays visible until finish_cover() replaces it; otherwise
        // the viewport draws pending/missing artwork using its current style.
        return cached;
    }
    void finish_cover() {
        if(destroying_) return;
        std::vector<completed_cover> ready;
        {
            std::lock_guard<std::mutex> lock(cover_loader_->mutex);
            ready.swap(cover_loader_->completed);
            cover_loader_->notify_posted=false;
        }
        prune_finished_cover_jobs();
        for(auto& item:ready) {
            if(item.epoch==artwork_epoch_) {
                // A null entry remembers a failed lookup without caching theme-colored pixels.
                covers_.store(item.key,std::move(item.pixels));
            }
        }
        // Repaint whenever a batch completes (including discarded stale-epoch jobs
        // that freed worker slots) without discarding text layouts or cell edits.
        if(!ready.empty() && list_) InvalidateRect(list_,nullptr,FALSE);
    }
    void request_wallpaper() {
        if(!artwork_.enabled || artwork_.source==3 || destroying_) return;
        metadb_handle_ptr handle; play_control::get()->get_now_playing(handle);
        if(handle.is_empty()) {
            const auto pm=playlist_manager::get(); const auto active=pm->get_active_playlist();
            const auto focus=active<pm->get_playlist_count()?pm->playlist_get_focus_item(active):pfc::infinite_size;
            if(active<pm->get_playlist_count() && focus<pm->playlist_get_item_count(active)) pm->playlist_get_item_handle(handle,active,focus);
        }
        std::wstring path;
        if(artwork_.source==1) {
            pfc::string8 formatted;
            if(handle.is_valid()) handle->format_title(nullptr,formatted,wallpaper_script_,nullptr);
            else wallpaper_script_->run(nullptr,formatted,nullptr);
            path=wide(formatted.c_str());
            if(path.empty()) {
                // An empty TF result means no image, not the previous track's image.
                if(!wallpaper_key_.empty() || !wallpaper_known_ || wallpaper_) {
                    const bool shown=wallpaper_!=nullptr;
                    wallpaper_key_.clear(); wallpaper_known_=true; wallpaper_.reset(); clear_surface();
                    if(shown) invalidate_all(); // Every part of the panel showed the image.
                }
                return;
            }
        }
        const bool artist=artwork_.source==4;
        const std::string identity=artwork_.source==1?utf8(path):handle.is_valid()?std::string(handle->get_path())+"#"+std::to_string(handle->get_subsong_index()):"<none>";
        const std::string key=std::to_string(artwork_.source)+":"+identity;
        if(key!=wallpaper_key_) { wallpaper_key_=key; wallpaper_known_=false; } // Keep the previous image until its replacement is ready.
        if(wallpaper_known_ || wallpaper_job_.valid()) return;
        const unsigned blur=artwork_.blur; auto manager=album_art_manager_v2::get(); auto* abort=&cover_abort_;
        wallpaper_job_key_=key; wallpaper_job_epoch_=artwork_epoch_;
        wallpaper_job_=std::async(std::launch::async,[handle,manager,path,artist,blur,abort] { return load_artwork(handle,manager,path,artist,1920,blur,*abort); });
        SetTimer(hwnd_,wallpaper_timer,30,nullptr);
    }
    void finish_wallpaper() {
        if(!wallpaper_job_.valid()) { KillTimer(hwnd_,wallpaper_timer); return; }
        if(wallpaper_job_.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready) return;
        auto pixels=wallpaper_job_.get(); KillTimer(hwnd_,wallpaper_timer);
        if(wallpaper_job_epoch_==artwork_epoch_ && wallpaper_job_key_==wallpaper_key_) {
            const bool identical=wallpaper_ && pixels && wallpaper_->width==pixels->width && wallpaper_->height==pixels->height && wallpaper_->bgra==pixels->bgra;
            if(!identical) { wallpaper_=std::move(pixels); clear_surface(); }
            wallpaper_known_=true;
        }
        invalidate_all();
    }
    // Capture the parent behind the whole panel. Returns false when the pixels
    // match the last capture, which is then kept without blurring it again.
    bool capture_parent(unsigned width,unsigned height) {
        auto& raw=parent_scratch_; raw.width=width; raw.height=height; raw.bgra.resize(size_t(width)*height*4);
        const auto color=current_palette().row;
        for(size_t i=0;i<raw.bgra.size();i+=4) { raw.bgra[i]=GetBValue(color); raw.bgra[i+1]=GetGValue(color); raw.bgra[i+2]=GetRValue(color); raw.bgra[i+3]=255; }
        composing_surface_=true;
        modern_playlist::capture_parent_background(hwnd_,raw);
        composing_surface_=false;
        parent_capture_key_=modern_playlist::parent_background_key(hwnd_);
        if(parent_capture_ && raw.width==parent_raw_.width && raw.height==parent_raw_.height && raw.bgra==parent_raw_.bgra) return false;
        std::swap(parent_raw_,parent_scratch_);
        auto blurred=std::make_shared<modern_playlist::cover_pixels>(parent_raw_);
        modern_playlist::box_blur(*blurred,artwork_.blur);
        parent_capture_=std::move(blurred); return true;
    }
    // The host does not say when it repaints behind the panel. While pseudo
    // transparency is used, a timer checks every 100 ms whether this panel or
    // an ancestor moved, and compares the parent's pixels with the last
    // capture: every 250 ms for a few seconds after a change, a new track or
    // startup, otherwise every second, and less often if the parent paints
    // slowly. Only a changed capture is blurred and repainted.
    void watch_parent_background() {
        if(parent_watch_ || !hwnd_ || destroying_) return;
        parent_watch_=true; parent_busy(3000);
        SetTimer(hwnd_,parent_timer,100,nullptr);
    }
    // Check sooner for a while, e.g. while the host loads a new track's art.
    void parent_busy(ULONGLONG duration) {
        const auto now=GetTickCount64();
        parent_busy_until_=std::max(parent_busy_until_,now+duration); parent_check_due_=std::min(parent_check_due_,now);
    }
    void check_parent_background() {
        if(!artwork_.enabled || artwork_.source!=3 || !artwork_.opacity || destroying_) {
            KillTimer(hwnd_,parent_timer); parent_watch_=false; return;
        }
        if(!IsWindowVisible(hwnd_) || IsIconic(GetAncestor(hwnd_,GA_ROOT))) return;
        RECT r{}; GetClientRect(hwnd_,&r);
        if(r.right<=0 || r.bottom<=0 || uint64_t(r.right)*r.bottom>16000000) return;
        const auto now=GetTickCount64();
        const bool moved=!modern_playlist::same_parent_background(modern_playlist::parent_background_key(hwnd_),parent_capture_key_);
        if(now<(moved?parent_move_due_:parent_check_due_)) return;
        const auto started=std::chrono::steady_clock::now();
        const bool changed=capture_parent(unsigned(r.right),unsigned(r.bottom));
        const auto cost=ULONGLONG(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-started).count());
        if(changed) { parent_busy(2000); clear_surface(); invalidate_all(); }
        // Keep capturing to a small share of the UI thread's time.
        parent_move_due_=now+cost*3;
        parent_check_due_=now+std::max<ULONGLONG>(now<parent_busy_until_?250:1000,cost*20);
    }
    // This panel moved or resized and repaints in full anyway, so the next
    // paint recaptures without the extra repaint an ancestor's move needs.
    void own_geometry_changed() {
        if(artwork_.source==3) { forget_parent_capture(); parent_capture_key_=modern_playlist::parent_background_key(hwnd_); }
        clear_surface();
    }
    void post_parent_repaint() {
        if(!parent_repaint_posted_ && hwnd_) parent_repaint_posted_=PostMessageW(hwnd_,parent_repaint_message,0,0)!=FALSE;
    }
    std::shared_ptr<modern_playlist::cover_pixels> background_surface() {
        if(!artwork_.enabled || !artwork_.opacity || composing_surface_) return {};
        request_wallpaper();
        RECT r{}; GetClientRect(hwnd_,&r);
        if(r.right<=0 || r.bottom<=0 || uint64_t(r.right)*r.bottom>16000000) return {};
        // Every painted part asks for the surface, so capturing per request made
        // each repaint capture and blur the whole panel many times. Recapture
        // only when the parent may show different pixels behind this panel.
        if(artwork_.source==3) {
            watch_parent_background();
            const auto key=modern_playlist::parent_background_key(hwnd_);
            if(!modern_playlist::same_parent_background(key,parent_capture_key_)) {
                // An ancestor moved. This paint may cover only part of the panel,
                // so repaint all of it, or the rest keeps the old background.
                parent_capture_key_=key; forget_parent_capture(); clear_surface(); post_parent_repaint();
            }
        }
        if(surface_ && surface_->width==unsigned(r.right) && surface_->height==unsigned(r.bottom)) return surface_;
        auto pixels=std::make_shared<modern_playlist::cover_pixels>(); pixels->width=r.right; pixels->height=r.bottom; pixels->bgra.resize(size_t(r.right)*r.bottom*4);
        const auto color=current_palette().row;
        for(size_t i=0;i<pixels->bgra.size();i+=4) { pixels->bgra[i]=GetBValue(color); pixels->bgra[i+1]=GetGValue(color); pixels->bgra[i+2]=GetRValue(color); pixels->bgra[i+3]=255; }
        if(artwork_.source==3) {
            if(!parent_capture_ || parent_capture_->width!=pixels->width || parent_capture_->height!=pixels->height)
                capture_parent(pixels->width,pixels->height);
            modern_playlist::composite_image(*pixels,*parent_capture_,artwork_.opacity,0);
        } else if(wallpaper_) {
            modern_playlist::composite_image(*pixels,*wallpaper_,artwork_.opacity,artwork_.mode);
            // Dim the finished image with the normal panel background color.
            // Compose once so GDI controls and the Direct2D viewport share it.
            const modern_playlist::cover_pixels overlay{1,1,{GetBValue(color),GetGValue(color),GetRValue(color),255}};
            modern_playlist::composite_image(*pixels,overlay,artwork_.dimming,0);
        }
        surface_=std::move(pixels); return surface_;
    }
    bool paint_artwork_surface(HDC dc,HWND child,const RECT& rect) {
        // Playlist also covers the entire status row, including the search mode and sort buttons.
        // Search, column headers and playlist tabs belong to Whole panel only.
        if(artwork_.region!=0 && child!=status_ && child!=search_mode_btn_ && child!=sort_az_ && child!=sort_za_) return false;
        auto pixels=background_surface(); if(!pixels) return false;
        POINT origin{}; MapWindowPoints(child,hwnd_,&origin,1);
        const int saved=SaveDC(dc); IntersectClipRect(dc,rect.left,rect.top,rect.right,rect.bottom);
        modern_playlist::draw_surface_gdi(dc,*pixels,-origin.x,-origin.y);
        RestoreDC(dc,saved); return true;
    }
    // The playing occurrence that auto-collapse keeps open and whose header is
    // highlighted. playing_location() holds it through a track switch: its
    // group collapsed and expanded again when Next was clicked within an album.
    t_size auto_collapse_item(bool located,t_size playlist,t_size item) const {
        return located && playlist==active_?item:pfc::infinite_size;
    }
    // Posted after a new track starts, when its playlist location is known.
    void update_state_deferred() {
        if(track_switch_==track_switch::started) track_switch_=track_switch::none;
        update_state();
    }
    static bool is_stream_path(const char* path) {
        return path && strstr(path,"://") && _strnicmp(path,"file://",7)!=0;
    }
    t_size group_header_track(const std::vector<t_size>& tracks,t_size playing_playlist,t_size playing_item) const {
        t_size track=tracks.front();
        if(playing_playlist==active_ && playing_item<items_.get_count() && playing_item!=track &&
           is_stream_path(items_[playing_item]->get_path()) &&
           std::binary_search(tracks.begin(),tracks.end(),playing_item)) {
            track=playing_item;
        }
        return track;
    }
    bool format_group_labels(const std::vector<t_size>& tracks,t_size playing_playlist,t_size playing_item,
                             modern_playlist::viewport_group& group) const {
        if(tracks.empty() || grouping_.pattern>=grouping_.patterns.size()) return false;
        const auto& pattern=grouping_.patterns[grouping_.pattern];
        const std::string* sources[]={&pattern.l1,&pattern.r1,&pattern.l2,&pattern.r2,&pattern.l3,&pattern.r3};
        const t_size header_track=group_header_track(tracks,playing_playlist,playing_item);
        // The formats show the group's track count and length only
        // through %mp_group_track_count% and %mp_group_length%.
        double seconds=0; for(auto track:tracks) seconds+=std::max(0.0,items_[track]->get_length());
        modern_playlist::group_format_hook hook(tracks.size(),seconds);
        std::wstring* labels[]={&group.l1,&group.r1,&group.l2,&group.r2,&group.l3,&group.r3};
        const bool use_playlist_format=!pending_ && active_!=pfc::infinite_size &&
            playing_playlist==active_ && header_track==playing_item && header_track<items_.get_count();
        auto pm=use_playlist_format?playlist_manager::get():service_ptr_t<playlist_manager>();
        bool changed=false;
        for(int n=0;n<6;++n) {
            std::wstring formatted;
            if(n<(group.third_line?6:4) && !modern_playlist::is_group_line_placeholder(*sources[n])) {
                pfc::string8 text;
                if(use_playlist_format) {
                    pm->playlist_item_format_title(active_,header_track,&hook,text,group_labels_[n],nullptr,play_control::display_level_all);
                } else {
                    items_[header_track]->format_title(&hook,text,group_labels_[n],nullptr);
                }
                formatted=wide(text.c_str());
            }
            if(*labels[n]!=formatted) {
                *labels[n]=std::move(formatted);
                changed=true;
            }
        }
        return changed;
    }
    int find_group_for_item(t_size item) const {
        if(group_members_.empty()) return -1;
        auto it=std::upper_bound(group_members_.begin(),group_members_.end(),item,
            [](t_size target,const std::vector<t_size>& members) {
                return !members.empty() && target<members.front();
            });
        if(it==group_members_.begin()) return -1;
        const size_t g=size_t(std::prev(it)-group_members_.begin());
        return std::binary_search(group_members_[g].begin(),group_members_[g].end(),item)?int(g):-1;
    }
    void refresh_group_headers_for_mask(const bit_array& mask) {
        if(destroying_ || !list_ || pending_ || !grouping_.active() ||
           groups_.empty() || groups_.size()!=group_members_.size() ||
           grouping_.pattern>=grouping_.patterns.size()) return;
        t_size playing_playlist=pfc::infinite_size, playing_item=pfc::infinite_size;
        const bool located=playing_location(playing_playlist,playing_item);
        const t_size count=items_.get_count();
        std::set<size_t> affected;
        for(t_size idx=mask.find_first(true,0,count);idx<count;idx=mask.find_next(true,idx,count)) {
            const int g=find_group_for_item(idx);
            if(g>=0) affected.insert(size_t(g));
        }
        if(affected.empty()) return;
        bool changed=false;
        for(size_t g:affected) {
            if(format_group_labels(group_members_[g],located?playing_playlist:pfc::infinite_size,
                                   located?playing_item:pfc::infinite_size,groups_[g]))
                changed=true;
        }
        if(changed) modern_playlist::update_playlist_group_labels(list_,groups_);
    }
    void refresh_dynamic_playback() {
        dynamic_info_pending_=false;
        const int stopped=stopped_group_;
        stopped_group_=-1;
        if(destroying_ || !list_ || pending_) return;
        t_size playing_playlist=pfc::infinite_size, playing_item=pfc::infinite_size;
        const bool located=playing_location(playing_playlist,playing_item);
        if(located && playing_playlist==active_ && playing_item<items_.get_count()) {
            const auto row=std::lower_bound(rows_.begin(),rows_.end(),playing_item);
            if(row!=rows_.end() && *row==playing_item)
                modern_playlist::invalidate_playlist_row(list_,static_cast<int>(row-rows_.begin()));
        }
        if(!grouping_.active() || groups_.empty() || groups_.size()!=group_members_.size()) return;
        bool changed=false;
        if(stopped>=0 && size_t(stopped)<groups_.size()) {
            if(format_group_labels(group_members_[size_t(stopped)],located?playing_playlist:pfc::infinite_size,
                                   located?playing_item:pfc::infinite_size,groups_[size_t(stopped)]))
                changed=true;
        }
        if(located && playing_playlist==active_ && playing_item<items_.get_count()) {
            int g=playing_group_;
            if(g<0 || size_t(g)>=group_members_.size() || !std::binary_search(group_members_[size_t(g)].begin(),group_members_[size_t(g)].end(),playing_item))
                g=find_group_for_item(playing_item);
            if(g>=0 && g!=stopped && format_group_labels(group_members_[size_t(g)],playing_playlist,playing_item,groups_[size_t(g)]))
                changed=true;
        }
        if(changed) modern_playlist::update_playlist_group_labels(list_,groups_);
    }
    void build_rows() {
        clear_surface();
        rows_.clear(); row_data_.clear(); groups_.clear(); group_members_.clear(); group_ids_.clear();
        playing_group_=-1; playing_group_item_=pfc::infinite_size; stopped_group_=-1;
        modern_playlist::group_position position{}; std::string previous;
        std::vector<modern_playlist::group_position> positions(items_.get_count());
        std::vector<std::vector<t_size>> members; std::vector<std::string> ids;
        size_t visible=0;
        for(size_t i=0;i<items_.get_count();++i) {
            pfc::string8 key; items_[i]->format_title(nullptr,key,group_script_,nullptr);
            position=modern_playlist::next_group_position(previous,key.c_str(),position,i==0);
            if(i==0 || key.c_str()!=previous) { members.emplace_back(); ids.push_back(std::to_string(i)+":"+key.c_str()); }
            previous=key.c_str(); positions[i]=position;
            if(visible<filtered_rows_.size() && filtered_rows_[visible]==i) { members.back().push_back(i); ++visible; }
        }
        t_size playing_playlist=pfc::infinite_size, playing_item=pfc::infinite_size;
        const bool located=playing_location(playing_playlist,playing_item);
        const auto next_auto=auto_collapse_item(located,playing_playlist,playing_item);
        // Manual expansion/collapse overrides last until the playing occurrence
        // changes; they never turn off the saved auto-collapse preference.
        if(grouping_.autocollapse && next_auto!=auto_item_) collapsed_.clear();
        auto_item_=next_auto;
        bool cover=false,artist_art=false;
        for(const auto& col:columns_) if(col.visible) {
            if(col.ref=="Cover") cover=true;
            else if(col.ref=="ArtistArt") artist_art=true;
        }
        for(size_t g=0;g<members.size();++g) {
            if(members[g].empty()) continue;
            const auto& tracks=members[g];
            bool collapsed=grouping_.collapse_default;
            if(grouping_.autocollapse) collapsed=std::find(tracks.begin(),tracks.end(),auto_item_)==tracks.end();
            const auto saved=collapsed_.find(ids[g]); if(saved!=collapsed_.end()) collapsed=saved->second;
            if(std::find(tracks.begin(),tracks.end(),search_reveal_)!=tracks.end()) collapsed=false;
            if(grouping_.active()) {
                modern_playlist::viewport_group group;
                group.collapsed=collapsed; group.cover=cover; group.artist_art=artist_art; group.band.first=rows_.size();
                group.artwork_in_header=grouping_.artwork_in_header;
                for(size_t col=0;col<visible_columns_.size();++col) {
                    const auto& ref=columns_[visible_columns_[col]].ref;
                    if(ref=="Cover") group.cover_column=int(col);
                    else if(ref=="ArtistArt") group.artist_column=int(col);
                }
                const auto& pattern=grouping_.patterns[grouping_.pattern];
                const std::string* sources[]={&pattern.l1,&pattern.r1,&pattern.l2,&pattern.r2,&pattern.l3,&pattern.r3};
                for(int n=0;n<6;++n) {
                    group.fields[n]=modern_playlist::search_format_fields(*sources[n]);
                    group.searchable[n]=!modern_playlist::is_group_line_placeholder(*sources[n]) &&
                        !modern_playlist::quick_search_tag_for_column(*sources[n],"").empty();
                }
                group.band.count=collapsed?0:tracks.size();
                // The viewport adds only the padding needed by artwork columns,
                // using their current displayed widths.
                // Larger headers show the template's third line, if it has one;
                // without, their two lines are centered as in a Default header.
                const bool third=grouping_.header_rows>=3 && modern_playlist::has_group_third_line(pattern);
                group.third_line=third;
                format_group_labels(tracks,located?playing_playlist:pfc::infinite_size,located?playing_item:pfc::infinite_size,group);
                if(next_auto!=pfc::infinite_size && std::binary_search(tracks.begin(),tracks.end(),next_auto)) {
                    playing_group_=static_cast<int>(groups_.size());
                    playing_group_item_=next_auto;
                }
                groups_.push_back(std::move(group)); group_members_.push_back(tracks); group_ids_.push_back(ids[g]);
                if(collapsed) continue;
            }
            size_t in_group=0;
            for(auto i:tracks) {
                modern_playlist::playlist_row<metadb_handle_ptr> row;
                row.row_index=rows_.size(); row.track_index=i; row.metadb=items_[i];
                row.group_index=positions[i].group; row.track_index_in_group=in_group++;
                row.tracktype=is_stream_path(items_[i]->get_path())?modern_playlist::track_kind::stream:modern_playlist::track_kind::file;
                rows_.push_back(i); row_data_.push_back(std::move(row));
            }
        }
    }
    void update_state() {
        repaint_playing_tab();
        if (destroying_ || !list_ || pending_ || row_data_.size()!=rows_.size()) return;
        auto pm=playlist_manager::get(); pfc::list_t<t_playback_queue_item> queue; pm->queue_get_contents(queue);
        std::vector<const void*> handles; handles.reserve(items_.get_count());
        for(size_t i=0;i<items_.get_count();++i) handles.push_back(items_[i].get_ptr());
        std::vector<modern_playlist::queue_entry> entries; entries.reserve(queue.get_count());
        for(size_t i=0;i<queue.get_count();++i) entries.push_back({queue[i].m_playlist,queue[i].m_item,queue[i].m_handle.get_ptr()});
        const auto positions=modern_playlist::queue_positions(active_,handles,entries,modern_playlist::is_queue_playlist(active_));
        t_size playlist=pfc::infinite_size, item=pfc::infinite_size;
        const bool located=playing_location(playlist,item);
        const bool playing=located && playlist==active_ && item<items_.get_count();
        const t_size next_auto=auto_collapse_item(located,playlist,item);
        if(grouping_.active() && grouping_.autocollapse && next_auto!=auto_item_) { refresh(); return; }
        int playing_group=-1;
        for(size_t g=0;g<group_members_.size();++g)
            if(std::find(group_members_[g].begin(),group_members_[g].end(),next_auto)!=group_members_[g].end()) {
                playing_group=static_cast<int>(g); break;
            }
        const int previous_playing_group=playing_group_;
        const t_size previous_playing_item=playing_group_item_;
        playing_group_=playing_group;
        playing_group_item_=next_auto;
        if(grouping_.active() && (previous_playing_group!=playing_group || (playing_group>=0 && previous_playing_item!=next_auto)) &&
           groups_.size()==group_members_.size()) {
            bool header_changed=false;
            for(int g : {previous_playing_group,playing_group}) {
                if(g>=0 && size_t(g)<groups_.size() &&
                   format_group_labels(group_members_[size_t(g)],located?playlist:pfc::infinite_size,
                                       located?item:pfc::infinite_size,groups_[size_t(g)]))
                    header_changed=true;
            }
            if(header_changed) modern_playlist::update_playlist_group_labels(list_,groups_);
        }
        modern_playlist::set_playlist_playing_group(list_,playing_group);
        const bool paused=play_control::get()->is_paused(); int playing_row=-1;
        const std::vector<size_t> empty;
        for (size_t i=0;i<row_data_.size();++i) {
            auto& row=row_data_[i]; const auto found=positions.find(row.track_index);
            const auto& indices=found==positions.end()?empty:found->second;
            const bool now=playing && row.track_index==item;
            if (row.queue_positions!=indices || row.playing!=now || row.paused!=(now && paused)) {
                row.queue_positions=indices; row.playing=now; row.paused=now && paused;
                modern_playlist::invalidate_playlist_row(list_,static_cast<int>(i));
            }
            if(now) playing_row=static_cast<int>(i);
        }
        if (std::none_of(visible_columns_.begin(),visible_columns_.end(),[&](int col){return columns_[col].state;})) playing_row=-1;
        modern_playlist::set_playlist_playback(list_,playing_row,paused);
    }
    // While focus is in the panel, foobar2000's UI selection is this panel's
    // selection, as with Default UI's playlist view: selection viewers (such as
    // nowbar or the Properties dialog) and keyboard shortcuts that act on the
    // selected tracks follow it. The holder tracks the active playlist's
    // selection, which the list shows, and is released when focus moves to
    // another foobar2000 window, so the previous selection holder takes over
    // again. Focus moving between the panel's own windows, or to another
    // program, keeps the holder.
    bool in_panel(HWND window) const { return window && hwnd_ && (window==hwnd_ || IsChild(hwnd_,window)); }
    void clear_edit_context() noexcept {
        if(!has_edit_context_) return;
        try {
            if(auto mgr=ui_edit_context_manager::tryGet()) mgr->unset_context(edit_context_id_);
        } catch(...) {}
        has_edit_context_=false;
        edit_context_id_=0;
    }
    void hold_selection(HWND previous) {
        if(destroying_ || (selection_holder_.is_valid() && has_edit_context_ && in_panel(previous))) return;
        selection_holder_=ui_selection_manager::get()->acquire();
        selection_holder_->set_playlist_selection_tracking();
        clear_edit_context();
        if(auto mgr=ui_edit_context_manager::tryGet()) {
            edit_context_id_=mgr->set_context_active_playlist();
            has_edit_context_=true;
        }
    }
    void release_selection(HWND next) {
        const HWND root=hwnd_?GetAncestor(hwnd_,GA_ROOT):nullptr;
        if(next && next!=root && !in_panel(next) && GetWindowThreadProcessId(next,nullptr)==GetCurrentThreadId()) {
            selection_holder_.release();
            clear_edit_context();
        }
    }
    void show_now_playing(bool activate) {
        t_size playlist=pfc::infinite_size, item=pfc::infinite_size;
        auto pm=playlist_manager::get();
        if (!play_control::get()->is_playing() || !pm->get_playing_item_location(&playlist,&item)) return;
        if (activate) {
            if (pm->get_active_playlist()!=playlist) pm->set_active_playlist(playlist);
            // Activation queues a refresh; finish it before using playlist row indices.
            if (pending_ || active_!=playlist) refresh();
            if (active_!=playlist || item>=items_.get_count()) return;
            // Explicit navigation must also reveal a song hidden by a saved search.
            if (!std::binary_search(filtered_rows_.begin(),filtered_rows_.end(),item)) clear_search();
        }
        if (playlist!=active_ || pending_) return;
        for(size_t g=0;g<groups_.size();++g) if(groups_[g].collapsed &&
            std::find(group_members_[g].begin(),group_members_[g].end(),item)!=group_members_[g].end()) {
            collapsed_[group_ids_[g]]=false; refresh(); break;
        }
        const auto row=std::lower_bound(rows_.begin(),rows_.end(),item);
        if (row!=rows_.end() && *row==item) reveal_row(static_cast<int>(row-rows_.begin()));
    }
    // While foobar2000 is minimized or the panel is hidden, the list can have
    // no height. Scrolling just far enough to show a row then leaves it right
    // above the view, behind the column header, once the panel is shown again;
    // so playback that moves on in the background lost the playing track. The
    // track is remembered instead and revealed when the list has room again.
    bool list_has_room() const {
        RECT r{};
        return list_ && GetClientRect(list_,&r) && int(r.bottom)-(show_header_?header_pixels_:0)>=row_pixels_;
    }
    void reveal_row(int row) {
        if(row<0 || size_t(row)>=rows_.size()) return;
        if(!list_has_room()) { reveal_playlist_=active_; reveal_item_=rows_[size_t(row)]; return; }
        reveal_playlist_=reveal_item_=pfc::infinite_size;
        ListView_EnsureVisible(list_,row,TRUE);
    }
    void apply_pending_reveal() {
        if(reveal_item_==pfc::infinite_size || pending_ || !list_has_room()) return;
        const t_size item=reveal_item_;
        const bool same=reveal_playlist_==active_;
        reveal_playlist_=reveal_item_=pfc::infinite_size;
        if(!same) return;
        const auto row=std::lower_bound(rows_.begin(),rows_.end(),item);
        if(row!=rows_.end() && *row==item) ListView_EnsureVisible(list_,static_cast<int>(row-rows_.begin()),TRUE);
    }
    void default_action() {
        if (!core_.enqueue_on_double_click) { play(); return; }
        const int row=ListView_GetNextItem(list_,-1,LVNI_FOCUSED);
        if (!pending_ && row>=0 && static_cast<size_t>(row)<rows_.size()) playlist_manager::get()->queue_add_item_playlist(active_,rows_[row]);
    }
    // Opens Panel Settings on a page; the Columns page can preselect a column.
    void edit_core_settings(int page=0,int column=-1) {
        ui_element_instance::ptr keep_alive=this;
        save_playlist_columns();
        // Populate unlocked displayed columns' fixed-width field with their current actual logical width.
        for(size_t i=0;i<visible_columns_.size();++i) {
            auto& col=columns_[visible_columns_[i]];
            if(!col.lock_width && list_) {
                const int px=ListView_GetColumnWidth(list_,int(i));
                if(px>0) col.fixed_width=std::clamp(MulDiv(px,9600,int(dpi_)*zoom_percent_),1,4000);
            }
        }
        panel_settings_data edited;
        edited.state=current_state();
        edited.initial_page=page; edited.initial_column=column;
        edited.focus_border=current_palette().highlight;
        const int focused=ListView_GetNextItem(list_,-1,LVNI_FOCUSED);
        if(!pending_ && focused>=0 && size_t(focused)<rows_.size()) {
            edited.preview.index=rows_[focused]; edited.preview.total=items_.get_count();
            edited.preview.track=items_[rows_[focused]];
            edited.preview.playing=size_t(focused)<row_data_.size() && row_data_[focused].playing;
        }
        edited.serialize=[](const panel_state& state) {
            const auto config=write_state(state);
            return std::string(static_cast<const char*>(config->get_data()),config->get_data_size());
        };
        edited.parse=[](const std::string& record) {
            return read_state(ui_element_config::g_create(element_id,record.data(),record.size()));
        };
        edited.apply=[this](panel_settings_data& settings) {
            if(destroying_ || !hwnd_) return;
            const auto& state=settings.state;
            const auto& artwork=state.artwork;
            const bool reload=artwork_.enabled!=artwork.enabled || artwork_.source!=artwork.source || artwork_.path!=artwork.path || artwork_.blur!=artwork.blur;
            const bool clear_covers=artwork_.use_stub!=artwork.use_stub;
            // Reset, Import, and the Advanced page's Reset zoom stage a zoom.
            const bool zoomed=(settings.panel_changed || settings.zoom_changed) && state.zoom_percent!=zoom_percent_;
            const int sorted=sort_column_;
            cancel_header_drag(); cancel_tab_drag();
            core_=state.core; artwork_=artwork; manager_bottom_=state.manager_bottom;
            search_settings_.typing_field=state.search.typing_field; search_settings_.color=state.search.color;
            search_settings_.compact_search_bar=state.search.compact_search_bar; clear_incremental();
            if(search_settings_.compact_search_bar) {
                SendMessageW(search_field_,CB_SHOWDROPDOWN,FALSE,0);
                SendMessageW(search_scope_,CB_SHOWDROPDOWN,FALSE,0);
                hide_grouping_tooltip();
                if(GetFocus()==search_field_ || GetFocus()==search_scope_ ||
                   GetFocus()==ungrouped_view_ || GetFocus()==grouped_view_ || GetFocus()==sort_tracks_) SetFocus(list_);
            }
            if(settings.panel_changed) {
                // Reset and Import also replace settings that have no page.
                show_tabs_=state.show_tabs; show_header_=state.show_header;
                headers_follow_alignment_=state.headers_follow_alignment;
                header_bold_=state.header_bold;
                columns_view_grouped_=state.columns_view_grouped;
                show_scrollbar_=state.show_scrollbar; show_status_=state.show_status;
                search_settings_=state.search; clear_incremental();
            }
            if(zoomed) { zoom_percent_=state.zoom_percent; show_zoom_indicator(); }
            const bool columns=settings.columns_changed || settings.panel_changed;
            if(columns) { columns_=state.columns; sort_column_=-1; }
            if(settings.groups_changed) {
                grouping_=state.groups; group_base_pattern_=grouping_.pattern; collapsed_.clear(); apply_filter_next_=true;
                search_reveal_=pfc::infinite_size;
            } else if(settings.appearance_changed) {
                // Header height and fonts need neither re-filtering nor sorting.
                grouping_.header_rows=state.groups.header_rows; grouping_.fonts=state.groups.fonts;
            }
            bool broadcast_shared=false;
            if(columns || !settings.deleted_column_ids.empty()) {
                auto col_catalog=load_shared_columns();
                if(modern_playlist::publish_column_catalog(col_catalog,collect_shared_columns(columns_),settings.deleted_column_ids,true)) {
                    save_shared_columns(col_catalog);
                    broadcast_shared=true;
                }
                if(settings.panel_changed) {
                    bool dummy=false;
                    modern_playlist::apply_column_catalog(col_catalog,columns_,dummy);
                }
                settings.deleted_column_ids.clear();
            }
            if(settings.groups_changed || settings.panel_changed || !settings.deleted_group_ids.empty()) {
                auto grp_catalog=load_shared_groups();
                if(modern_playlist::publish_group_catalog(grp_catalog,collect_shared_groups(grouping_.patterns),settings.deleted_group_ids,true)) {
                    save_shared_groups(grp_catalog);
                    broadcast_shared=true;
                }
                if(settings.panel_changed) {
                    bool dummy=false;
                    modern_playlist::apply_group_catalog(grp_catalog,grouping_,group_base_pattern_,dummy);
                }
                settings.deleted_group_ids.clear();
            }
            compile_columns();
            if(reload || clear_covers) refresh_artwork(!reload,clear_covers);
            // Header items take their scaled widths again at a new zoom.
            if(columns || zoomed) { make_columns(); if(!columns) sort_column_=sorted; }
            theme();
            refresh(false);
            manager_.reveal(active_==pfc::infinite_size?-1:int(active_));
            update_arrows(); invalidate_all();
            if(settings.groups_changed && grouping_.active()) apply_group_sort();
            if(broadcast_shared) broadcast_shared_catalogs(this);
            // Keep the staged baseline aligned with the layout produced by Apply.
            settings.state.columns=columns_; settings.state.columns_view_grouped=columns_view_grouped_; settings.state.groups=grouping_;
        };
        DialogBoxParamW(core_api::get_my_instance(),MAKEINTRESOURCEW(IDD_PANEL_SETTINGS),hwnd_,panel_settings_dialog,reinterpret_cast<LPARAM>(&edited));
    }
    void sync_host_selection(t_size playlist, const bit_array* affected = nullptr, const bit_array* state = nullptr) {
        if (destroying_ || rebuilding_ || pending_ || playlist!=active_) return;
        ++content_epoch_;
        auto pm=playlist_manager::get();
        const auto focused=pm->playlist_get_focus_item(active_);
        const auto position=std::lower_bound(rows_.begin(),rows_.end(),focused);
        const int focus=position!=rows_.end() && *position==focused ? static_cast<int>(position-rows_.begin()) : -1;
        rebuilding_=true;
        if (affected && state) for (size_t row=0;row<rows_.size();++row) if ((*affected)[rows_[row]]) {
            ListView_SetItemState(list_,static_cast<int>(row),(*state)[rows_[row]]?LVIS_SELECTED:0,LVIS_SELECTED);
        }
        const int old=ListView_GetNextItem(list_,-1,LVNI_FOCUSED);
        if (old!=focus) {
            if (old>=0) ListView_SetItemState(list_,old,0,LVIS_FOCUSED);
            if (focus>=0) ListView_SetItemState(list_,focus,LVIS_FOCUSED,LVIS_FOCUSED);
        }
        rebuilding_=false;
        update_manager_status();
    }
    void invalidate_metadata(t_size playlist,const bit_array& mask) {
        if (destroying_ || !list_ || pending_ || playlist!=active_) return;
        modern_playlist::invalidate_playlist_rows(list_,[&](int row) { return mask[rows_[row]]; });
    }
    void on_items_added(t_size playlist,t_size,metadb_handle_list_cref,const bit_array&) override { if (playlist==active_) schedule(); }
    void on_items_reordered(t_size playlist,const t_size*,t_size) override { if (playlist==active_) schedule(); }
    void on_items_removed(t_size playlist,const bit_array&,t_size,t_size) override { if (playlist==active_) schedule(); }
    void on_items_selection_change(t_size playlist,const bit_array& affected,const bit_array& state) override { sync_host_selection(playlist,&affected,&state); }
    void on_item_focus_change(t_size playlist,t_size,t_size) override { sync_host_selection(playlist); }
    void on_item_ensure_visible(t_size playlist,t_size item) override {
        if(destroying_ || !list_) return;
        // A click on a collapsed group's header focuses its first track. A
        // request to show that track, in answer to the click, must not expand
        // the group: its header is already in view, and a double-click on it
        // would otherwise expand the group and then collapse it again.
        if(playlist==active_ && item==group_click_item_ && GetTickCount64()-group_click_time_<=GetDoubleClickTime()) return;
        auto pm=playlist_manager::get();
        if(playlist>=pm->get_playlist_count() || playlist!=pm->get_active_playlist() ||
            item>=pm->playlist_get_item_count(playlist)) return;
        // The host sends this separately from focus/selection (including when
        // Cursor follows playback is enabled). Focus alone must not force scrolling.
        // Construction registers a host callback, which is forbidden during
        // callback dispatch. Reuse the tracker created during panel construction.
        auto* position=&ensure_visible_position_;
        position->m_playlist=playlist; position->m_item=item;
        metadb_handle_ptr track; pm->playlist_get_item_handle(track,playlist,item);
        const auto request=++ensure_visible_request_;
        ui_element_instance::ptr keep_alive=this;
        // Playlist callbacks may only read host state. Finish any pending refresh
        // outside the callback, tracking the exact occurrence across intervening edits.
        fb2k::inMainThread([this,keep_alive,position,track,request] {
            if(destroying_ || !list_ || request!=ensure_visible_request_) return;
            try {
                auto pm=playlist_manager::get();
                auto current=[&] {
                    if(destroying_ || !list_ || request!=ensure_visible_request_ ||
                        position->m_playlist>=pm->get_playlist_count() ||
                        position->m_playlist!=pm->get_active_playlist() ||
                        position->m_item>=pm->playlist_get_item_count(position->m_playlist)) return false;
                    metadb_handle_ptr item; pm->playlist_get_item_handle(item,position->m_playlist,position->m_item);
                    return item==track;
                };
                // A playlist switch may apply a grouping sort and queue one
                // further rebuild; finish both before mapping the tracked index.
                for(int pass=0;pass<2 && (pending_ || active_!=position->m_playlist);++pass) {
                    if(!current()) return;
                    refresh(false);
                }
                if(pending_ || active_!=position->m_playlist || !current()) return;
                // Preserve search filtering; only expand a group containing the
                // requested visible occurrence, without changing host selection.
                for(size_t g=0;g<groups_.size();++g) if(groups_[g].collapsed &&
                    std::find(group_members_[g].begin(),group_members_[g].end(),position->m_item)!=group_members_[g].end()) {
                    collapsed_[group_ids_[g]]=false; refresh(false); break;
                }
                if(pending_ || active_!=position->m_playlist || !current()) return;
                const auto row=std::lower_bound(rows_.begin(),rows_.end(),position->m_item);
                if(row!=rows_.end() && *row==position->m_item)
                    reveal_row(static_cast<int>(row-rows_.begin()));
            } catch(const std::exception& e) { console::error(e.what()); }
        });
    }
    void on_items_modified(t_size playlist,const bit_array& mask) override {
        if (destroying_ || pending_ || playlist!=active_) return;
        for(t_size i=0;i<items_.get_count();++i) if(mask[i]) {
            const auto handle=items_[i];
            const auto key=std::string(handle->get_path())+"#"+std::to_string(handle->get_subsong_index());
            for(const char* suffix : {"@64","@128","@256"}) {
                covers_.mark_stale("cover:"+key+suffix);
                covers_.mark_stale("artist:"+key+suffix);
            }
        }
        refresh_artwork(true,false);
        // Tag changes can alter filter membership or contiguous album-group parity.
        if (grouping_.active() || !applied_query_.empty()) { schedule(); }
        else { build_rows(); update_state(); modern_playlist::invalidate_playlist_row(list_,-1); }
    }
    void on_items_modified_fromplayback(t_size playlist,const bit_array& mask,play_control::t_display_level) override {
        invalidate_metadata(playlist,mask);
        if(playlist==active_) refresh_group_headers_for_mask(mask);
    }
    void on_items_replaced(t_size playlist,const bit_array&,const pfc::list_base_const_t<t_on_items_replaced_entry>&) override { if (playlist==active_) schedule(); }
    void on_playlist_locked(t_size,bool) override { schedule(); InvalidateRect(tabs_,nullptr,FALSE); }
    void on_playlist_activate(t_size,t_size) override { schedule(); }
    void on_playlist_created(t_size index,const char*,t_size) override {
        ++playlist_epoch_;
        if(tab_list_popup_ && !tab_list_reordering_) cancel_tab_list_drag();
        tabs_dirty_=true;
        if (index<=queries_.size()) queries_.insert(queries_.begin()+index,L""); active_=pfc::infinite_size; schedule();
    }
    void on_playlists_reorder(const t_size* order,t_size count) override {
        ++playlist_epoch_;
        if(tab_list_popup_ && !tab_list_reordering_) cancel_tab_list_drag();
        tabs_dirty_=true;
        auto old=queries_; queries_.resize(count);
        // Reordering changes indices, not the displayed playlist's identity.
        // Remap the existing view so refresh() preserves scroll, search, groups
        // and column-sort state instead of treating this as playlist activation.
        const auto previous=active_;
        active_=pfc::infinite_size;
        for(t_size i=0;i<count;++i) {
            queries_[i]=order[i]<old.size()?old[order[i]]:L"";
            if(order[i]==previous) active_=i;
        }
        schedule();
    }
    void on_playlists_removed(const bit_array& mask,t_size old_count,t_size) override {
        ++playlist_epoch_;
        if(tab_list_popup_ && !tab_list_reordering_) cancel_tab_list_drag();
        tabs_dirty_=true;
        std::vector<std::wstring> remaining;
        for(t_size i=0;i<old_count;++i) if(!mask[i]) remaining.push_back(i<queries_.size()?queries_[i]:L"");
        queries_=std::move(remaining); active_=pfc::infinite_size; schedule();
    }
    void on_playlist_renamed(t_size,const char*,t_size) override {
        ++playlist_epoch_;
        if(tab_list_popup_ && !tab_list_reordering_) cancel_tab_list_drag();
        tabs_dirty_=true; apply_filter_next_=true; schedule();
    }
};

// Modern Playlist track context menu registration in Preferences -> Display -> Context Menu.
constexpr GUID guid_mp_ctx_group_view  = { 0x8b3a5f12, 0x4d91, 0x4c2e, { 0xa1, 0x73, 0x5c, 0x8e, 0x20, 0x4f, 0x91, 0x01 } };
constexpr GUID guid_mp_ctx_group_track = { 0x8b3a5f12, 0x4d91, 0x4c2e, { 0xa1, 0x73, 0x5c, 0x8e, 0x20, 0x4f, 0x91, 0x02 } };
constexpr GUID guid_mp_ctx_view        = { 0x8b3a5f12, 0x4d91, 0x4c2e, { 0xa1, 0x73, 0x5c, 0x8e, 0x20, 0x4f, 0x91, 0x10 } };
constexpr GUID guid_mp_ctx_queue       = { 0x8b3a5f12, 0x4d91, 0x4c2e, { 0xa1, 0x73, 0x5c, 0x8e, 0x20, 0x4f, 0x91, 0x11 } };
constexpr GUID guid_mp_ctx_play        = { 0x8b3a5f12, 0x4d91, 0x4c2e, { 0xa1, 0x73, 0x5c, 0x8e, 0x20, 0x4f, 0x91, 0x12 } };
constexpr GUID guid_mp_ctx_selection   = { 0x8b3a5f12, 0x4d91, 0x4c2e, { 0xa1, 0x73, 0x5c, 0x8e, 0x20, 0x4f, 0x91, 0x13 } };
constexpr GUID guid_mp_ctx_sort        = { 0x8b3a5f12, 0x4d91, 0x4c2e, { 0xa1, 0x73, 0x5c, 0x8e, 0x20, 0x4f, 0x91, 0x14 } };
constexpr GUID guid_mp_ctx_copy        = { 0x8b3a5f12, 0x4d91, 0x4c2e, { 0xa1, 0x73, 0x5c, 0x8e, 0x20, 0x4f, 0x91, 0x15 } };
constexpr GUID guid_mp_ctx_cut         = { 0x8b3a5f12, 0x4d91, 0x4c2e, { 0xa1, 0x73, 0x5c, 0x8e, 0x20, 0x4f, 0x91, 0x16 } };
constexpr GUID guid_mp_ctx_paste       = { 0x8b3a5f12, 0x4d91, 0x4c2e, { 0xa1, 0x73, 0x5c, 0x8e, 0x20, 0x4f, 0x91, 0x17 } };

static contextmenu_group_factory g_mp_ctx_group_view(guid_mp_ctx_group_view, contextmenu_groups::root, -210.0);
static contextmenu_group_factory g_mp_ctx_group_track(guid_mp_ctx_group_track, contextmenu_groups::root, -200.0);

class mp_ctx_node : public contextmenu_item_node {
public:
    virtual ~mp_ctx_node() = default;
};
class mp_ctx_leaf : public mp_ctx_node {
    std::string label_;
    unsigned flags_;
    std::function<void()> action_;
public:
    mp_ctx_leaf(std::string label,unsigned flags,std::function<void()> action)
        : label_(std::move(label)), flags_(flags), action_(std::move(action)) {}
    t_type get_type() override { return TYPE_COMMAND; }
    bool get_display_data(pfc::string_base& p_out,unsigned& p_displayflags,metadb_handle_list_cref,const GUID&) override {
        p_out=label_.c_str(); p_displayflags=flags_; return true;
    }
    void execute(metadb_handle_list_cref,const GUID&) override { if(action_) action_(); }
    t_size get_children_count() override { return 0; }
    contextmenu_item_node* get_child(t_size) override { return nullptr; }
    bool get_description(pfc::string_base&) override { return false; }
    GUID get_guid() override { return pfc::guid_null; }
    bool is_mappable_shortcut() override { return false; }
};
class mp_ctx_sep : public mp_ctx_node {
public:
    t_type get_type() override { return TYPE_SEPARATOR; }
    bool get_display_data(pfc::string_base& p_out,unsigned& p_displayflags,metadb_handle_list_cref,const GUID&) override {
        p_out="---"; p_displayflags=0; return true;
    }
    void execute(metadb_handle_list_cref,const GUID&) override {}
    t_size get_children_count() override { return 0; }
    contextmenu_item_node* get_child(t_size) override { return nullptr; }
    bool get_description(pfc::string_base&) override { return false; }
    GUID get_guid() override { return pfc::guid_null; }
    bool is_mappable_shortcut() override { return false; }
};
class mp_ctx_popup : public mp_ctx_node {
    std::string label_;
    unsigned flags_;
    std::vector<std::unique_ptr<mp_ctx_node>> children_;
public:
    mp_ctx_popup(std::string label,unsigned flags=0) : label_(std::move(label)), flags_(flags) {}
    void add(std::unique_ptr<mp_ctx_node> child) { children_.push_back(std::move(child)); }
    t_type get_type() override { return TYPE_POPUP; }
    bool get_display_data(pfc::string_base& p_out,unsigned& p_displayflags,metadb_handle_list_cref,const GUID&) override {
        p_out=label_.c_str(); p_displayflags=flags_; return true;
    }
    void execute(metadb_handle_list_cref,const GUID&) override {}
    t_size get_children_count() override { return children_.size(); }
    contextmenu_item_node* get_child(t_size idx) override { return idx<children_.size()?children_[idx].get():nullptr; }
    bool get_description(pfc::string_base&) override { return false; }
    GUID get_guid() override { return pfc::guid_null; }
    bool is_mappable_shortcut() override { return false; }
};
class mp_ctx_root_leaf : public contextmenu_item_node_root_leaf {
    std::string label_;
    unsigned flags_;
    std::function<void()> action_;
public:
    mp_ctx_root_leaf(std::string label,unsigned flags,std::function<void()> action)
        : label_(std::move(label)), flags_(flags), action_(std::move(action)) {}
    bool get_display_data(pfc::string_base& p_out,unsigned& p_displayflags,metadb_handle_list_cref,const GUID&) override {
        p_out=label_.c_str(); p_displayflags=flags_; return true;
    }
    void execute(metadb_handle_list_cref,const GUID&) override { if(action_) action_(); }
    bool get_description(pfc::string_base&) override { return false; }
    GUID get_guid() override { return pfc::guid_null; }
    bool is_mappable_shortcut() override { return false; }
};
class mp_ctx_root_popup : public contextmenu_item_node_root_popup {
    std::string label_;
    unsigned flags_;
    std::vector<std::unique_ptr<mp_ctx_node>> children_;
public:
    mp_ctx_root_popup(std::string label,unsigned flags=0) : label_(std::move(label)), flags_(flags) {}
    void add(std::unique_ptr<mp_ctx_node> child) { children_.push_back(std::move(child)); }
    bool get_display_data(pfc::string_base& p_out,unsigned& p_displayflags,metadb_handle_list_cref,const GUID&) override {
        p_out=label_.c_str(); p_displayflags=flags_; return true;
    }
    t_size get_children_count() override { return children_.size(); }
    contextmenu_item_node* get_child(t_size idx) override { return idx<children_.size()?children_[idx].get():nullptr; }
    GUID get_guid() override { return pfc::guid_null; }
    bool is_mappable_shortcut() override { return false; }
};

struct mp_contextmenu_helper {
    static std::string escape_menu_text(std::string text) {
        for(size_t at=0;(at=text.find('&',at))!=std::string::npos;at+=2) text.insert(at,1,'&');
        return text;
    }
    static unsigned checked_flag(bool on) { return on?contextmenu_item_node::FLAG_CHECKED:0U; }
    static unsigned enabled_flag(bool allowed) { return allowed?0U:contextmenu_item_node::FLAG_DISABLED_GRAYED; }
    static unsigned map_menu_flags(menu_flags_t mf) {
        unsigned out=0;
        if(mf&menu_flags::disabled) out|=contextmenu_item_node::FLAG_DISABLED_GRAYED;
        if(mf&menu_flags::radiochecked) out|=contextmenu_item_node::FLAG_RADIOCHECKED|contextmenu_item_node::FLAG_CHECKED;
        else if(mf&menu_flags::checked) out|=contextmenu_item_node::FLAG_CHECKED;
        return out;
    }
    template<typename Fn>
    static std::function<void()> guarded_action(const std::shared_ptr<mp_track_menu_state>& state,bool require_epoch,Fn&& fn) {
        return [state,require_epoch,fn=std::forward<Fn>(fn)]() {
            if(!state || !state->panel || state->panel->destroying_) return;
            if(require_epoch && (state->panel->pending_ || state->panel->content_epoch_!=state->epoch)) return;
            fn(*state->panel);
        };
    }
    static std::unique_ptr<mp_ctx_node> convert_sort_tree_node(const menu_tree_item::ptr& item,const std::shared_ptr<mp_track_menu_state>& state) {
        if(item.is_empty()) return nullptr;
        if(item->isSeparator()) return std::make_unique<mp_ctx_sep>();
        const char* raw_name=item->name();
        const std::string name=raw_name?raw_name:"";
        const unsigned flags=map_menu_flags(item->flags());
        if(item->isSubmenu()) {
            auto sub=std::make_unique<mp_ctx_popup>(name,flags);
            const size_t n=item->childCount();
            for(size_t i=0;i<n;++i) {
                if(auto child=convert_sort_tree_node(item->childAt(i),state)) sub->add(std::move(child));
            }
            return sub;
        }
        return std::make_unique<mp_ctx_leaf>(name,flags,guarded_action(state,true,[item](playlist_view&) {
            item->execute(nullptr);
        }));
    }
    static contextmenu_item_node_root* build_view_popup(const std::shared_ptr<mp_track_menu_state>& state) {
        auto& p=*state->panel;
        auto* root=new mp_ctx_root_popup("View");
        root->add(std::make_unique<mp_ctx_leaf>("Panel Settings\xE2\x80\xA6",0,guarded_action(state,true,[](playlist_view& v){ v.edit_core_settings(); })));
        root->add(std::make_unique<mp_ctx_leaf>("Show Row Extra-Line Infos",checked_flag(p.core_.extra_line),guarded_action(state,true,[](playlist_view& v){ v.core_.extra_line=!v.core_.extra_line; v.theme(); v.layout(); })));
        root->add(std::make_unique<mp_ctx_leaf>("Show scrollbar",checked_flag(p.show_scrollbar_),guarded_action(state,true,[](playlist_view& v){ v.show_scrollbar_=!v.show_scrollbar_; v.theme(); v.fit_columns(); })));
        root->add(std::make_unique<mp_ctx_leaf>("Show status bar",checked_flag(p.show_status_),guarded_action(state,true,[](playlist_view& v){ v.toggle_status(); })));
        root->add(std::make_unique<mp_ctx_leaf>("Enable cover background",checked_flag(p.artwork_.enabled),guarded_action(state,true,[](playlist_view& v){ v.toggle_background(); })));
        root->add(std::make_unique<mp_ctx_leaf>("Show column headers\tCtrl+T",checked_flag(p.show_header_),guarded_action(state,true,[](playlist_view& v){ v.toggle_header(); })));
        root->add(std::make_unique<mp_ctx_leaf>("Show search row",checked_flag(p.search_settings_.visible),guarded_action(state,false,[](playlist_view& v){ v.toggle_search(); v.update_search_visuals(); })));
        root->add(std::make_unique<mp_ctx_leaf>("Search mode",checked_flag(p.core_.search_mode),guarded_action(state,false,[](playlist_view& v){ v.toggle_search_mode(); })));
        auto groups=std::make_unique<mp_ctx_popup>("Groups");
        groups->add(std::make_unique<mp_ctx_leaf>("Enable Groups",checked_flag(p.grouping_.enabled),guarded_action(state,true,[](playlist_view& v){ v.group_command(300); })));
        groups->add(std::make_unique<mp_ctx_leaf>("Enable Playlist Filter",checked_flag(p.grouping_.playlist_filter),guarded_action(state,true,[](playlist_view& v){ v.group_command(301); })));
        groups->add(std::make_unique<mp_ctx_leaf>("Display artwork in group headers",checked_flag(p.grouping_.artwork_in_header),guarded_action(state,true,[](playlist_view& v){ v.group_command(312); })));
        auto patterns=std::make_unique<mp_ctx_popup>("Change Group Pattern");
        const bool assigned=p.group_pattern_locked();
        const auto order=group_list_order(p.grouping_.patterns);
        for(const auto idx:order) {
            unsigned pf=enabled_flag(!assigned);
            if(idx==p.grouping_.pattern) pf|=contextmenu_item_node::FLAG_RADIOCHECKED|contextmenu_item_node::FLAG_CHECKED;
            patterns->add(std::make_unique<mp_ctx_leaf>(escape_menu_text(p.grouping_.patterns[idx].label),pf,
                guarded_action(state,true,[idx](playlist_view& v){ v.group_command(400+int(idx)); })));
        }
        groups->add(std::move(patterns));
        const bool can_group_sort=p.grouping_.pattern<p.grouping_.patterns.size() &&
            p.grouping_.patterns[p.grouping_.pattern].show_headers &&
            p.playlist_allows(p.active_,playlist_lock::filter_reorder);
        groups->add(std::make_unique<mp_ctx_leaf>("Apply Group Sorting",enabled_flag(can_group_sort),guarded_action(state,true,[](playlist_view& v){ v.group_command(302); })));
        groups->add(std::make_unique<mp_ctx_leaf>("Collapse All",0,guarded_action(state,true,[](playlist_view& v){ v.group_command(303); })));
        groups->add(std::make_unique<mp_ctx_leaf>("Expand All",0,guarded_action(state,true,[](playlist_view& v){ v.group_command(304); })));
        groups->add(std::make_unique<mp_ctx_leaf>("Collapse groups by default",checked_flag(p.grouping_.collapse_default),guarded_action(state,true,[](playlist_view& v){ v.group_command(305); })));
        groups->add(std::make_unique<mp_ctx_leaf>("Auto-collapse non-playing groups",checked_flag(p.grouping_.autocollapse),guarded_action(state,true,[](playlist_view& v){ v.group_command(306); })));
        groups->add(std::make_unique<mp_ctx_sep>());
        groups->add(std::make_unique<mp_ctx_leaf>("More...",0,guarded_action(state,true,[](playlist_view& v){ v.edit_core_settings(2); })));
        root->add(std::move(groups));
        return root;
    }
    static contextmenu_item_node_root* build_selection_popup(const std::shared_ptr<mp_track_menu_state>& state) {
        auto& p=*state->panel;
        const bool can_remove=p.accepts_tracks(p.active_,playlist_lock::filter_remove);
        auto* root=new mp_ctx_root_popup("Selection\xE2\x80\xA6");
        root->add(std::make_unique<mp_ctx_leaf>("Crop",enabled_flag(can_remove),guarded_action(state,true,[](playlist_view& v){ v.crop_tracks(); })));
        root->add(std::make_unique<mp_ctx_leaf>("Remove\tDelete",enabled_flag(can_remove),guarded_action(state,true,[](playlist_view& v){ v.remove_tracks(); })));
        auto add=std::make_unique<mp_ctx_popup>("Add to\xE2\x80\xA6");
        auto send=std::make_unique<mp_ctx_popup>("Send to\xE2\x80\xA6");
        add->add(std::make_unique<mp_ctx_leaf>("New playlist",0,guarded_action(state,true,[](playlist_view& v){ v.transfer_selection(GUID{},false,true); })));
        send->add(std::make_unique<mp_ctx_leaf>("New playlist",0,guarded_action(state,true,[](playlist_view& v){ v.transfer_selection(GUID{},true,true); })));
        add->add(std::make_unique<mp_ctx_sep>());
        send->add(std::make_unique<mp_ctx_sep>());
        auto pm=playlist_manager_v5::get();
        const t_size count=std::min<t_size>(pm->get_playlist_count(),4096);
        for(t_size i=0;i<count;++i) {
            const GUID id=pm->playlist_get_guid(i);
            pfc::string8 name; pm->playlist_get_name(i,name);
            const std::string escaped=escape_menu_text(name.c_str());
            add->add(std::make_unique<mp_ctx_leaf>(escaped,enabled_flag(p.accepts_tracks(i)),
                guarded_action(state,true,[id](playlist_view& v){ v.transfer_selection(id,false,false); })));
            send->add(std::make_unique<mp_ctx_leaf>(escaped,enabled_flag(p.accepts_tracks(i,playlist_lock::filter_add|playlist_lock::filter_remove)),
                guarded_action(state,true,[id](playlist_view& v){ v.transfer_selection(id,true,false); })));
        }
        root->add(std::move(add));
        root->add(std::move(send));
        if(p.core_.chinese_tag_convert_menu) {
            root->add(std::make_unique<mp_ctx_sep>());
            root->add(std::make_unique<mp_ctx_leaf>("Tags T\xE2\x86\x92S",0,guarded_action(state,true,[](playlist_view& v){ v.convert_selected_tags_chinese(false); })));
            root->add(std::make_unique<mp_ctx_leaf>("Tags S\xE2\x86\x92T",0,guarded_action(state,true,[](playlist_view& v){ v.convert_selected_tags_chinese(true); })));
        }
        return root;
    }
    static contextmenu_item_node_root* build_sort_item(const std::shared_ptr<mp_track_menu_state>& state) {
        auto& p=*state->panel;
        if(state->selected.size()<=1 || !p.playlist_allows(p.active_,playlist_lock::filter_reorder) || state->sort_mm.is_empty()) {
            return new mp_ctx_root_leaf("Sort",contextmenu_item_node::FLAG_DISABLED_GRAYED,{});
        }
        auto tree=state->sort_mm->generate_menu(mainmenu_manager::flag_view_reduced|mainmenu_manager::flag_show_shortcuts);
        if(tree.is_empty() || tree->childCount()==0) {
            return new mp_ctx_root_leaf("Sort",contextmenu_item_node::FLAG_DISABLED_GRAYED,{});
        }
        auto* root=new mp_ctx_root_popup("Sort");
        const size_t n=tree->childCount();
        for(size_t i=0;i<n;++i) {
            if(auto child=convert_sort_tree_node(tree->childAt(i),state)) root->add(std::move(child));
        }
        return root;
    }
};

class mp_contextmenu_view_items : public contextmenu_item_v2 {
public:
    GUID get_parent() override { return guid_mp_ctx_group_view; }
    double get_sort_priority() override { return 0.0; }
    unsigned get_num_items() override { return 2; }
    GUID get_item_guid(unsigned idx) override { return idx==0?guid_mp_ctx_view:guid_mp_ctx_queue; }
    void get_item_name(unsigned idx,pfc::string_base& out) override {
        out=idx==0?"Modern Playlist: View":"Modern Playlist: Show playback queue";
    }
    bool get_item_description(unsigned idx,pfc::string_base& out) override {
        out=idx==0?"Modern Playlist view and layout options.":"Shows the playback queue.";
        return true;
    }
    t_enabled_state get_enabled_state(unsigned) override { return DEFAULT_ON; }
    contextmenu_item_node_root* instantiate_item(unsigned idx,metadb_handle_list_cref,const GUID&) override {
        auto state=g_mp_track_menu;
        if(!state || !state->panel || state->panel->destroying_) return nullptr;
        if(idx==0) return mp_contextmenu_helper::build_view_popup(state);
        return new mp_ctx_root_leaf("Show playback queue",0,
            mp_contextmenu_helper::guarded_action(state,true,[](playlist_view&){ modern_playlist::show_playback_queue(); }));
    }
    void item_execute_simple(unsigned idx,const GUID& node,metadb_handle_list_cref,const GUID&) override {
        auto state=g_mp_track_menu;
        if(node==pfc::guid_null && idx==1 && state && state->panel && !state->panel->destroying_)
            modern_playlist::show_playback_queue();
    }
};

class mp_contextmenu_track_items : public contextmenu_item_v2 {
public:
    GUID get_parent() override { return guid_mp_ctx_group_track; }
    double get_sort_priority() override { return 0.0; }
    unsigned get_num_items() override { return 6; }
    GUID get_item_guid(unsigned idx) override {
        switch(idx) {
        case 0: return guid_mp_ctx_play;
        case 1: return guid_mp_ctx_selection;
        case 2: return guid_mp_ctx_sort;
        case 3: return guid_mp_ctx_copy;
        case 4: return guid_mp_ctx_cut;
        default: return guid_mp_ctx_paste;
        }
    }
    void get_item_name(unsigned idx,pfc::string_base& out) override {
        static constexpr const char* names[]={
            "Modern Playlist: Play",
            "Modern Playlist: Selection",
            "Modern Playlist: Sort",
            "Modern Playlist: Copy",
            "Modern Playlist: Cut",
            "Modern Playlist: Paste"
        };
        out=idx<6?names[idx]:"";
    }
    bool get_item_description(unsigned idx,pfc::string_base& out) override {
        static constexpr const char* desc[]={
            "Plays the focused track.",
            "Actions on the selected tracks.",
            "Sorts the selected tracks.",
            "Copies the selected tracks.",
            "Cuts the selected tracks.",
            "Pastes tracks from the clipboard."
        };
        if(idx>=6) return false;
        out=desc[idx];
        return true;
    }
    t_enabled_state get_enabled_state(unsigned) override { return DEFAULT_ON; }
    contextmenu_item_node_root* instantiate_item(unsigned idx,metadb_handle_list_cref,const GUID&) override {
        auto state=g_mp_track_menu;
        if(!state || !state->panel || state->panel->destroying_) return nullptr;
        auto& p=*state->panel;
        const bool can_copy=p.playlist_allows(p.active_,0) && !autoplaylist_manager::get()->is_client_present(p.active_);
        switch(idx) {
        case 0:
            return new mp_ctx_root_leaf("Play\tEnter",0,
                mp_contextmenu_helper::guarded_action(state,true,[](playlist_view& v){ v.play(); }));
        case 1:
            return mp_contextmenu_helper::build_selection_popup(state);
        case 2:
            return mp_contextmenu_helper::build_sort_item(state);
        case 3:
            return new mp_ctx_root_leaf("Copy\tCtrl+C",mp_contextmenu_helper::enabled_flag(can_copy),
                mp_contextmenu_helper::guarded_action(state,true,[](playlist_view& v){ v.copy_tracks(false); }));
        case 4:
            return new mp_ctx_root_leaf("Cut\tCtrl+X",mp_contextmenu_helper::enabled_flag(can_copy && p.accepts_tracks(p.active_,playlist_lock::filter_remove)),
                mp_contextmenu_helper::guarded_action(state,true,[](playlist_view& v){ v.copy_tracks(true); }));
        case 5:
            return new mp_ctx_root_leaf("Paste\tCtrl+V",mp_contextmenu_helper::enabled_flag(p.accepts_tracks(p.active_)),
                mp_contextmenu_helper::guarded_action(state,true,[](playlist_view& v){ v.paste_tracks(); }));
        default:
            return nullptr;
        }
    }
    void item_execute_simple(unsigned idx,const GUID& node,metadb_handle_list_cref,const GUID&) override {
        auto state=g_mp_track_menu;
        if(node!=pfc::guid_null || !state || !state->panel || state->panel->destroying_) return;
        auto& v=*state->panel;
        if(v.pending_ || v.content_epoch_!=state->epoch) return;
        if(idx==0) v.play();
        else if(idx==3) v.copy_tracks(false);
        else if(idx==4) v.copy_tracks(true);
        else if(idx==5) v.paste_tracks();
    }
};

static contextmenu_item_factory_t<mp_contextmenu_view_items> g_mp_ctx_view_factory;
static contextmenu_item_factory_t<mp_contextmenu_track_items> g_mp_ctx_track_factory;

class playlist_element : public ui_element {
public:
    GUID get_guid() override { return element_id; }
    GUID get_subclass() override { return ui_element_subclass_playlist_renderers; }
    void get_name(pfc::string_base& out) override { out="Modern Playlist"; }
    bool get_description(pfc::string_base& out) override { out="Playlist tabs, search and configurable title-format columns."; return true; }
    ui_element_instance::ptr instantiate(HWND parent,ui_element_config::ptr cfg,ui_element_instance_callback_ptr cb) override {
        return new service_impl_t<playlist_view>(parent,cfg,cb);
    }
    ui_element_config::ptr get_default_configuration() override { return ui_element_config::g_create_empty(element_id); }
    ui_element_children_enumerator::ptr enumerate_children(ui_element_config::ptr) override { return nullptr; }
};
service_factory_single_t<playlist_element> element_factory;
} // namespace

namespace modern_playlist {
ui_element_instance::ptr create_columns_view(HWND parent, ui_element_config::ptr config) {
    return new service_impl_t<playlist_view>(parent, config, nullptr, false);
}
}
