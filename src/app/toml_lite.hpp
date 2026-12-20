// toml_lite.hpp - minimal TOML subset reader for config.toml and game.cfg.
//
// Supported: comments, [section] and [section.sub] headers, key = value with
// basic strings (escapes incl. \uXXXX), decimal/hex integers, booleans and
// single-line arrays of strings. That is exactly what the project's own
// configuration files use; dates, tables/inline tables, multi-line strings
// and arrays of tables are rejected with a line-numbered error.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace wach::toml {

struct Value {
    enum class Type { String, Integer, Boolean, Array };

    Type type = Type::String;
    std::string string_value;
    std::int64_t int_value = 0;
    bool bool_value = false;
    std::vector<std::string> array_value;

    static Value make_string(std::string value);
    static Value make_integer(std::int64_t value);
    static Value make_boolean(bool value);
    static Value make_array(std::vector<std::string> values);

    // Rendering used by --print-config (valid TOML for the supported subset).
    std::string to_string() const;
};

class Table {
public:
    struct Entry {
        std::string section;  // "" for root keys, otherwise "paths", "localization.font", ...
        std::string key;
        Value value;

        std::string full_key() const { return section.empty() ? key : section + "." + key; }
    };

    bool has(std::string_view full_key) const { return find(full_key) != nullptr; }
    const Value* find(std::string_view full_key) const;

    std::string get_string(std::string_view full_key, const std::string& fallback = {}) const;
    std::int64_t get_int(std::string_view full_key, std::int64_t fallback = 0) const;
    bool get_bool(std::string_view full_key, bool fallback = false) const;
    // Returns an empty vector when the key is absent or is not an array.
    std::vector<std::string> get_string_array(std::string_view full_key) const;

    // Inserts or replaces a key (used for CLI overrides before --print-config).
    void set(std::string section, std::string key, Value value);

    const std::vector<Entry>& entries() const { return entries_; }
    void clear() { entries_.clear(); }

private:
    std::vector<Entry> entries_;
    friend bool parse(std::string_view text, Table& out, std::string* error);
};

bool parse(std::string_view text, Table& out, std::string* error = nullptr);
bool parse_file(const std::string& path, Table& out, std::string* error = nullptr);

}  // namespace wach::toml
