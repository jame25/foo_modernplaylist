#pragma once
#include "grouping.h"
#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace modern_playlist {

inline constexpr size_t shared_catalog_entry_limit = 64;
inline constexpr size_t shared_catalog_tombstone_limit = 256;
inline constexpr size_t shared_catalog_field_limit = 16384;
inline constexpr size_t shared_catalog_id_limit = 64;

struct shared_column_entry {
    std::string id;
    std::string title, pattern, secondary_pattern, sort_pattern, ref = "Text";
    int width = 150, align = 0, percent = 1000;
    bool lock_width = false;
    int fixed_width = 0;

    bool same_definition(const shared_column_entry& other) const {
        return id == other.id && title == other.title && pattern == other.pattern &&
               secondary_pattern == other.secondary_pattern && sort_pattern == other.sort_pattern &&
               ref == other.ref && align == other.align;
    }
};

struct shared_column_catalog {
    std::vector<shared_column_entry> entries;
    std::vector<std::string> tombstones;
};

struct shared_group_entry {
    std::string id;
    std::string label, key, l1, r1, l2, r2, l3, r3, sort_order;
    bool show_headers = true;

    bool same_definition(const shared_group_entry& other) const {
        return id == other.id && label == other.label && key == other.key &&
               l1 == other.l1 && r1 == other.r1 && l2 == other.l2 && r2 == other.r2 &&
               l3 == other.l3 && r3 == other.r3 && sort_order == other.sort_order &&
               show_headers == other.show_headers;
    }
};

struct shared_group_catalog {
    std::vector<shared_group_entry> entries;
    std::vector<std::string> tombstones;
};

inline std::string shared_hash_hex(const std::string& input) {
    uint64_t h1 = 14695981039346656037ULL, h2 = 0x9e3779b97f4a7c15ULL;
    for (unsigned char c : input) {
        h1 ^= c;
        h1 *= 1099511628211ULL;
        h2 ^= uint64_t(c) + 0x9e3779b97f4a7c15ULL + (h2 << 6) + (h2 >> 2);
        h2 *= 1099511628211ULL;
    }
    static constexpr char hex[] = "0123456789abcdef";
    std::string out(32, '0');
    for (int i = 0; i < 16; ++i) {
        out[size_t(i)] = hex[(h1 >> (60 - 4 * i)) & 0xFU];
        out[size_t(16 + i)] = hex[(h2 >> (60 - 4 * i)) & 0xFU];
    }
    return out;
}

inline std::string make_shared_id(char prefix, uint64_t seed_a, uint64_t seed_b) {
    std::string raw;
    raw.reserve(17);
    raw.push_back(prefix);
    for (int i = 0; i < 8; ++i) raw.push_back(static_cast<char>((seed_a >> (8 * i)) & 0xFFU));
    for (int i = 0; i < 8; ++i) raw.push_back(static_cast<char>((seed_b >> (8 * i)) & 0xFFU));
    std::string id;
    id.reserve(34);
    id.push_back(prefix);
    id.push_back(':');
    id += shared_hash_hex(raw);
    return id;
}

inline std::string legacy_column_shared_id(const shared_column_entry& e) {
    std::string raw = e.title;
    raw.push_back('\x1f'); raw += e.ref;
    raw.push_back('\x1f'); raw += e.pattern;
    raw.push_back('\x1f'); raw += e.secondary_pattern;
    raw.push_back('\x1f'); raw += e.sort_pattern;
    return "c:" + shared_hash_hex(raw);
}

inline std::string legacy_group_shared_id(const shared_group_entry& e) {
    std::string raw = e.label;
    raw.push_back('\x1f'); raw += e.key;
    raw.push_back('\x1f'); raw += e.l1;
    raw.push_back('\x1f'); raw += e.r1;
    raw.push_back('\x1f'); raw += e.l2;
    raw.push_back('\x1f'); raw += e.r2;
    raw.push_back('\x1f'); raw += e.l3;
    raw.push_back('\x1f'); raw += e.r3;
    raw.push_back('\x1f'); raw += e.sort_order;
    raw.push_back('\x1f'); raw.push_back(e.show_headers ? '1' : '0');
    return "g:" + shared_hash_hex(raw);
}

inline bool valid_shared_id(const std::string& id) {
    if (id.empty() || id.size() > shared_catalog_id_limit) return false;
    for (unsigned char c : id) {
        if (c < 0x21 || c > 0x7E) return false;
    }
    return true;
}

inline std::string escape_catalog_field(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (char c : in) {
        if (c == '\\') out += "\\\\";
        else if (c == '\t') out += "\\t";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else out.push_back(c);
    }
    return out;
}

inline bool unescape_catalog_field(const std::string& in, std::string& out) {
    out.clear();
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] != '\\') { out.push_back(in[i]); continue; }
        if (i + 1 >= in.size()) return false;
        const char next = in[++i];
        if (next == '\\') out.push_back('\\');
        else if (next == 't') out.push_back('\t');
        else if (next == 'n') out.push_back('\n');
        else if (next == 'r') out.push_back('\r');
        else return false;
    }
    return true;
}

inline std::vector<std::string> split_catalog_tabs(const std::string& line) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        const size_t tab = line.find('\t', start);
        if (tab == std::string::npos) {
            parts.push_back(line.substr(start));
            break;
        }
        parts.push_back(line.substr(start, tab - start));
        start = tab + 1;
    }
    return parts;
}

inline bool parse_catalog_int(const std::string& s, int min_v, int max_v, int& out) {
    if (s.empty() || s.size() > 10) return false;
    int value = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + (c - '0');
        if (value > max_v) return false;
    }
    if (value < min_v) return false;
    out = value;
    return true;
}

inline void add_tombstone(std::vector<std::string>& tombstones, const std::string& id) {
    if (!valid_shared_id(id)) return;
    tombstones.erase(std::remove(tombstones.begin(), tombstones.end(), id), tombstones.end());
    tombstones.push_back(id);
    if (tombstones.size() > shared_catalog_tombstone_limit)
        tombstones.erase(tombstones.begin(), tombstones.begin() + ptrdiff_t(tombstones.size() - shared_catalog_tombstone_limit));
}

inline bool has_tombstone(const std::vector<std::string>& tombstones, const std::string& id) {
    return !id.empty() && std::find(tombstones.begin(), tombstones.end(), id) != tombstones.end();
}

inline std::string serialize_shared_columns(const shared_column_catalog& catalog) {
    std::string out = "MP_SHARED_COLS_V1\n";
    for (const auto& e : catalog.entries) {
        if (!valid_shared_id(e.id) || e.title.empty()) continue;
        out += "E\t" + escape_catalog_field(e.id) + "\t" + escape_catalog_field(e.title) + "\t" +
               escape_catalog_field(e.pattern) + "\t" + escape_catalog_field(e.secondary_pattern) + "\t" +
               escape_catalog_field(e.sort_pattern) + "\t" + escape_catalog_field(e.ref) + "\t" +
               std::to_string(std::clamp(e.width, 20, 4000)) + "\t" +
               std::to_string(std::clamp(e.align, 0, 2)) + "\t" +
               std::to_string(std::clamp(e.percent, 0, 100000)) + "\t" +
               std::to_string(e.lock_width ? 1 : 0) + "\t" +
               std::to_string(std::clamp(e.fixed_width, 0, 4000)) + "\n";
    }
    for (const auto& id : catalog.tombstones) {
        if (!valid_shared_id(id)) continue;
        out += "D\t" + escape_catalog_field(id) + "\n";
    }
    return out;
}

inline shared_column_catalog deserialize_shared_columns(const std::string& raw) {
    shared_column_catalog catalog;
    if (raw.empty()) return catalog;
    size_t pos = 0;
    auto next_line = [&](std::string& line) -> bool {
        if (pos >= raw.size()) return false;
        size_t end = raw.find('\n', pos);
        if (end == std::string::npos) end = raw.size();
        line = raw.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        pos = end < raw.size() ? end + 1 : raw.size();
        return true;
    };
    std::string line;
    if (!next_line(line) || line != "MP_SHARED_COLS_V1") return catalog;
    std::set<std::string> seen;
    while (next_line(line)) {
        if (line.empty()) continue;
        const auto parts = split_catalog_tabs(line);
        if (parts[0] == "D" && parts.size() == 2) {
            std::string id;
            if (unescape_catalog_field(parts[1], id) && valid_shared_id(id))
                add_tombstone(catalog.tombstones, id);
            continue;
        }
        if (parts[0] != "E" || parts.size() != 12 || catalog.entries.size() >= shared_catalog_entry_limit) continue;
        shared_column_entry e;
        int lock_flag = 0;
        if (!unescape_catalog_field(parts[1], e.id) || !unescape_catalog_field(parts[2], e.title) ||
            !unescape_catalog_field(parts[3], e.pattern) || !unescape_catalog_field(parts[4], e.secondary_pattern) ||
            !unescape_catalog_field(parts[5], e.sort_pattern) || !unescape_catalog_field(parts[6], e.ref) ||
            !parse_catalog_int(parts[7], 20, 4000, e.width) || !parse_catalog_int(parts[8], 0, 2, e.align) ||
            !parse_catalog_int(parts[9], 0, 100000, e.percent) || !parse_catalog_int(parts[10], 0, 1, lock_flag) ||
            !parse_catalog_int(parts[11], 0, 4000, e.fixed_width))
            continue;
        if (!valid_shared_id(e.id) || e.title.empty() || e.title.size() > shared_catalog_field_limit ||
            e.pattern.size() > shared_catalog_field_limit || e.secondary_pattern.size() > shared_catalog_field_limit ||
            e.sort_pattern.size() > shared_catalog_field_limit || e.ref.size() > shared_catalog_id_limit)
            continue;
        if (e.ref.empty()) e.ref = "Text";
        e.lock_width = lock_flag != 0;
        if (seen.insert(e.id).second) catalog.entries.push_back(std::move(e));
    }
    return catalog;
}

inline std::string serialize_shared_groups(const shared_group_catalog& catalog) {
    std::string out = "MP_SHARED_GROUPS_V1\n";
    for (const auto& e : catalog.entries) {
        if (!valid_shared_id(e.id) || e.label.empty()) continue;
        out += "E\t" + escape_catalog_field(e.id) + "\t" + escape_catalog_field(e.label) + "\t" +
               escape_catalog_field(e.key) + "\t" + escape_catalog_field(e.l1) + "\t" +
               escape_catalog_field(e.r1) + "\t" + escape_catalog_field(e.l2) + "\t" +
               escape_catalog_field(e.r2) + "\t" + escape_catalog_field(e.l3) + "\t" +
               escape_catalog_field(e.r3) + "\t" + escape_catalog_field(e.sort_order) + "\t" +
               std::to_string(e.show_headers ? 1 : 0) + "\n";
    }
    for (const auto& id : catalog.tombstones) {
        if (!valid_shared_id(id)) continue;
        out += "D\t" + escape_catalog_field(id) + "\n";
    }
    return out;
}

inline shared_group_catalog deserialize_shared_groups(const std::string& raw) {
    shared_group_catalog catalog;
    if (raw.empty()) return catalog;
    size_t pos = 0;
    auto next_line = [&](std::string& line) -> bool {
        if (pos >= raw.size()) return false;
        size_t end = raw.find('\n', pos);
        if (end == std::string::npos) end = raw.size();
        line = raw.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        pos = end < raw.size() ? end + 1 : raw.size();
        return true;
    };
    std::string line;
    if (!next_line(line) || line != "MP_SHARED_GROUPS_V1") return catalog;
    std::set<std::string> seen;
    while (next_line(line)) {
        if (line.empty()) continue;
        const auto parts = split_catalog_tabs(line);
        if (parts[0] == "D" && parts.size() == 2) {
            std::string id;
            if (unescape_catalog_field(parts[1], id) && valid_shared_id(id))
                add_tombstone(catalog.tombstones, id);
            continue;
        }
        if (parts[0] != "E" || parts.size() != 12 || catalog.entries.size() >= shared_catalog_entry_limit) continue;
        shared_group_entry e;
        int show_flag = 1;
        if (!unescape_catalog_field(parts[1], e.id) || !unescape_catalog_field(parts[2], e.label) ||
            !unescape_catalog_field(parts[3], e.key) || !unescape_catalog_field(parts[4], e.l1) ||
            !unescape_catalog_field(parts[5], e.r1) || !unescape_catalog_field(parts[6], e.l2) ||
            !unescape_catalog_field(parts[7], e.r2) || !unescape_catalog_field(parts[8], e.l3) ||
            !unescape_catalog_field(parts[9], e.r3) || !unescape_catalog_field(parts[10], e.sort_order) ||
            !parse_catalog_int(parts[11], 0, 1, show_flag))
            continue;
        e.show_headers = show_flag != 0;
        if (!valid_shared_id(e.id) || e.label.empty() || (e.show_headers && e.key.empty())) continue;
        if (e.label.size() > shared_catalog_field_limit || e.key.size() > shared_catalog_field_limit ||
            e.l1.size() > shared_catalog_field_limit || e.r1.size() > shared_catalog_field_limit ||
            e.l2.size() > shared_catalog_field_limit || e.r2.size() > shared_catalog_field_limit ||
            e.l3.size() > shared_catalog_field_limit || e.r3.size() > shared_catalog_field_limit ||
            e.sort_order.size() > shared_catalog_field_limit)
            continue;
        if (seen.insert(e.id).second) catalog.entries.push_back(std::move(e));
    }
    return catalog;
}

// Identify which columns in a panel are user-created custom columns rather than
// the shipped built-in slots. Any column with an explicit shared_id, any column
// whose ref is not built-in, or any duplicate copy of a built-in ref is custom.
template<class Column>
inline std::vector<bool> detect_custom_columns(const std::vector<Column>& columns, const std::vector<std::string>& builtin_refs) {
    std::vector<bool> custom(columns.size(), false);
    std::set<std::string> builtin_set(builtin_refs.begin(), builtin_refs.end());
    std::set<std::string> claimed;
    for (size_t i = 0; i < columns.size(); ++i) {
        const auto& c = columns[i];
        if (!c.shared_id.empty()) { custom[i] = true; continue; }
        if (builtin_set.count(c.ref) && claimed.insert(c.ref).second) continue;
        custom[i] = true;
    }
    return custom;
}

inline bool publish_column_catalog(shared_column_catalog& catalog,
                                   const std::vector<shared_column_entry>& panel_custom,
                                   const std::vector<std::string>& deleted_ids,
                                   bool explicit_edit) {
    bool changed = false;
    for (const auto& id : deleted_ids) {
        if (!valid_shared_id(id)) continue;
        const size_t before = catalog.entries.size();
        catalog.entries.erase(std::remove_if(catalog.entries.begin(), catalog.entries.end(),
            [&](const shared_column_entry& e) { return e.id == id; }), catalog.entries.end());
        if (catalog.entries.size() != before) changed = true;
        if (!has_tombstone(catalog.tombstones, id)) {
            add_tombstone(catalog.tombstones, id);
            changed = true;
        }
    }
    for (const auto& item : panel_custom) {
        if (!valid_shared_id(item.id) || item.title.empty()) continue;
        if (explicit_edit) {
            const size_t before = catalog.tombstones.size();
            catalog.tombstones.erase(std::remove(catalog.tombstones.begin(), catalog.tombstones.end(), item.id), catalog.tombstones.end());
            if (catalog.tombstones.size() != before) changed = true;
        } else if (has_tombstone(catalog.tombstones, item.id)) {
            continue;
        }
        auto existing = std::find_if(catalog.entries.begin(), catalog.entries.end(),
            [&](const shared_column_entry& e) { return e.id == item.id; });
        if (existing != catalog.entries.end()) {
            if (!existing->same_definition(item)) {
                existing->title = item.title;
                existing->pattern = item.pattern;
                existing->secondary_pattern = item.secondary_pattern;
                existing->sort_pattern = item.sort_pattern;
                existing->ref = item.ref;
                existing->align = item.align;
                if (explicit_edit) {
                    existing->width = item.width;
                    existing->percent = item.percent;
                    existing->lock_width = item.lock_width;
                    existing->fixed_width = item.fixed_width;
                }
                changed = true;
            }
        } else if (catalog.entries.size() < shared_catalog_entry_limit) {
            catalog.entries.push_back(item);
            changed = true;
        }
    }
    return changed;
}

template<class Column>
inline bool apply_column_catalog(const shared_column_catalog& catalog,
                                 std::vector<Column>& columns,
                                 bool& visible_changed) {
    bool changed = false;
    visible_changed = false;
    // Drop custom columns explicitly deleted from the shared catalog.
    for (auto it = columns.begin(); it != columns.end();) {
        if (!it->shared_id.empty() && has_tombstone(catalog.tombstones, it->shared_id)) {
            if (it->visible) visible_changed = true;
            it = columns.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    // Sync definitions of existing shared columns (preserving panel visibility,
    // display order, width, percent, and lock settings) and append new ones hidden.
    for (const auto& entry : catalog.entries) {
        auto existing = std::find_if(columns.begin(), columns.end(),
            [&](const Column& c) { return !c.shared_id.empty() && c.shared_id == entry.id; });
        if (existing != columns.end()) {
            if (existing->title != entry.title || existing->pattern != entry.pattern ||
                existing->secondary_pattern != entry.secondary_pattern || existing->sort_pattern != entry.sort_pattern ||
                existing->ref != entry.ref || existing->align != entry.align) {
                existing->title = entry.title;
                existing->pattern = entry.pattern;
                existing->secondary_pattern = entry.secondary_pattern;
                existing->sort_pattern = entry.sort_pattern;
                existing->ref = entry.ref;
                existing->state = (entry.ref == "State");
                existing->align = entry.align;
                changed = true;
                if (existing->visible) visible_changed = true;
            }
        } else if (columns.size() < shared_catalog_entry_limit) {
            Column added{};
            added.title = entry.title;
            added.pattern = entry.pattern;
            added.secondary_pattern = entry.secondary_pattern;
            added.sort_pattern = entry.sort_pattern;
            added.ref = entry.ref;
            added.state = (entry.ref == "State");
            added.width = std::clamp(entry.width, 20, 4000);
            added.align = std::clamp(entry.align, 0, 2);
            added.percent = std::clamp(entry.percent, 0, 100000);
            added.lock_width = entry.lock_width;
            added.fixed_width = std::clamp(entry.fixed_width, 0, 4000);
            added.visible = false; // New shared columns never disrupt another panel's visible layout.
            added.shared_id = entry.id;
            columns.push_back(std::move(added));
            changed = true;
        }
    }
    if (!columns.empty() && std::none_of(columns.begin(), columns.end(), [](const Column& c) { return c.visible; })) {
        columns.front().visible = true;
        changed = true;
        visible_changed = true;
    }
    return changed;
}

inline bool publish_group_catalog(shared_group_catalog& catalog,
                                  const std::vector<shared_group_entry>& panel_custom,
                                  const std::vector<std::string>& deleted_ids,
                                  bool explicit_edit) {
    bool changed = false;
    for (const auto& id : deleted_ids) {
        if (!valid_shared_id(id)) continue;
        const size_t before = catalog.entries.size();
        catalog.entries.erase(std::remove_if(catalog.entries.begin(), catalog.entries.end(),
            [&](const shared_group_entry& e) { return e.id == id; }), catalog.entries.end());
        if (catalog.entries.size() != before) changed = true;
        if (!has_tombstone(catalog.tombstones, id)) {
            add_tombstone(catalog.tombstones, id);
            changed = true;
        }
    }
    for (const auto& item : panel_custom) {
        if (!valid_shared_id(item.id) || item.label.empty() || (item.show_headers && item.key.empty())) continue;
        if (explicit_edit) {
            const size_t before = catalog.tombstones.size();
            catalog.tombstones.erase(std::remove(catalog.tombstones.begin(), catalog.tombstones.end(), item.id), catalog.tombstones.end());
            if (catalog.tombstones.size() != before) changed = true;
        } else if (has_tombstone(catalog.tombstones, item.id)) {
            continue;
        }
        auto existing = std::find_if(catalog.entries.begin(), catalog.entries.end(),
            [&](const shared_group_entry& e) { return e.id == item.id; });
        if (existing != catalog.entries.end()) {
            if (!existing->same_definition(item)) {
                *existing = item;
                changed = true;
            }
        } else if (catalog.entries.size() < shared_catalog_entry_limit) {
            catalog.entries.push_back(item);
            changed = true;
        }
    }
    return changed;
}

inline bool apply_group_catalog(const shared_group_catalog& catalog,
                                grouping_settings& groups,
                                unsigned& base_pattern,
                                bool& active_changed) {
    bool changed = false;
    active_changed = false;
    auto remember = [&](unsigned idx) -> std::pair<std::string, unsigned> {
        if (idx < groups.patterns.size() && !groups.patterns[idx].builtin && !groups.patterns[idx].shared_id.empty())
            return {groups.patterns[idx].shared_id, idx};
        return {{}, idx};
    };
    const auto active_ref = remember(groups.pattern);
    const auto base_ref = remember(base_pattern);

    // Drop custom templates explicitly deleted from the shared catalog.
    for (size_t i = 0; i < groups.patterns.size();) {
        const auto& p = groups.patterns[i];
        if (!p.builtin && !p.shared_id.empty() && has_tombstone(catalog.tombstones, p.shared_id) && groups.patterns.size() > 1) {
            if (i == groups.pattern) active_changed = true;
            groups.patterns.erase(groups.patterns.begin() + ptrdiff_t(i));
            if (groups.pattern > i) --groups.pattern;
            else if (groups.pattern >= groups.patterns.size()) groups.pattern = 0;
            if (base_pattern > i) --base_pattern;
            else if (base_pattern >= groups.patterns.size()) base_pattern = 0;
            changed = true;
        } else {
            ++i;
        }
    }

    // Update definitions of existing custom templates (preserving each panel's
    // own playlist_filter) and append newly created shared templates.
    for (const auto& entry : catalog.entries) {
        auto existing = std::find_if(groups.patterns.begin(), groups.patterns.end(),
            [&](const group_pattern& p) { return !p.builtin && !p.shared_id.empty() && p.shared_id == entry.id; });
        if (existing != groups.patterns.end()) {
            const size_t idx = size_t(existing - groups.patterns.begin());
            if (existing->label != entry.label || existing->key != entry.key ||
                existing->l1 != entry.l1 || existing->r1 != entry.r1 ||
                existing->l2 != entry.l2 || existing->r2 != entry.r2 ||
                existing->l3 != entry.l3 || existing->r3 != entry.r3 ||
                existing->sort_order != entry.sort_order || existing->show_headers != entry.show_headers) {
                existing->label = entry.label;
                existing->key = entry.key;
                existing->l1 = entry.l1; existing->r1 = entry.r1;
                existing->l2 = entry.l2; existing->r2 = entry.r2;
                existing->l3 = entry.l3; existing->r3 = entry.r3;
                existing->sort_order = entry.sort_order;
                existing->show_headers = entry.show_headers;
                changed = true;
                if (idx == groups.pattern) active_changed = true;
            }
        } else if (groups.patterns.size() < shared_catalog_entry_limit) {
            group_pattern added;
            added.label = entry.label;
            added.key = entry.key;
            added.l1 = entry.l1; added.r1 = entry.r1;
            added.l2 = entry.l2; added.r2 = entry.r2;
            added.l3 = entry.l3; added.r3 = entry.r3;
            added.sort_order = entry.sort_order;
            added.playlist_filter.clear(); // Playlist filtering stays strictly per-panel.
            added.show_headers = entry.show_headers;
            added.builtin = false;
            added.shared_id = entry.id;
            groups.patterns.push_back(std::move(added));
            changed = true;
        }
    }

    auto restore = [&](const std::pair<std::string, unsigned>& ref, unsigned current) -> unsigned {
        if (groups.patterns.empty()) return 0;
        if (!ref.first.empty()) {
            for (size_t i = 0; i < groups.patterns.size(); ++i) {
                if (!groups.patterns[i].builtin && groups.patterns[i].shared_id == ref.first)
                    return static_cast<unsigned>(i);
            }
            return 0;
        }
        return std::min<unsigned>(current, static_cast<unsigned>(groups.patterns.size() - 1));
    };
    const unsigned restored_active = restore(active_ref, groups.pattern);
    if (restored_active != groups.pattern) {
        groups.pattern = restored_active;
        active_changed = true;
        changed = true;
    }
    base_pattern = restore(base_ref, base_pattern);
    return changed;
}

} // namespace modern_playlist
