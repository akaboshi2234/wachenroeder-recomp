// string_table.hpp - runtime loader for external wach.stringtable/1 JSON tables.
//
// The same schema is validated offline by tools/i18n/validate_strings.py.
// Entries keep original_jp and ref_en separate from target_pt_br: ref_en is a
// read-only local reference and must never be shipped in release builds.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "runtime/types.hpp"

namespace wach::i18n {

inline constexpr std::string_view kStringTableSchema = "wach.stringtable/1";

struct StringEntry {
    std::string id;
    std::string context;
    std::optional<std::string> speaker;       // null for narration/UI
    std::optional<std::string> original_jp;   // extracted from the user's dump
    std::optional<std::string> ref_en;        // read-only fan-translation reference
    std::optional<std::string> target_pt_br;  // our translation (may be null for todo/skip)
    std::optional<int> max_width;             // columns; null until textbox geometry is reversed
    std::optional<int> max_lines;
    std::vector<std::string> control_codes;   // schema escape notation, e.g. "\\n", "{PLAYER}"
    bool preserve_linebreaks = false;
    std::string status;                       // todo | draft | reviewed | approved | skip
    std::string notes;
    std::string box;
};

class StringTable {
public:
    // Parses a wach.stringtable/1 document. Returns false and fills *error* on
    // malformed JSON, wrong schema or wrong field types.
    bool load_from_string(std::string_view json_text, std::string* error = nullptr);
    bool load_file(const std::string& path, std::string* error = nullptr);
    void clear();

    const std::string& schema() const { return schema_; }
    const std::string& locale() const { return locale_; }
    const std::string& game() const { return game_; }
    const std::string& notes() const { return notes_; }
    int revision() const { return revision_; }
    const std::vector<StringEntry>& entries() const { return entries_; }

    const StringEntry* find(std::string_view id) const;

    // Display text for an entry: target_pt_br when present, otherwise ref_en,
    // otherwise original_jp (nullopt when all are null).
    static const std::optional<std::string>& display_text(const StringEntry& entry);

private:
    std::string schema_;
    std::string locale_;
    std::string game_;
    std::string notes_;
    int revision_ = 0;
    std::vector<StringEntry> entries_;
};

}  // namespace wach::i18n
