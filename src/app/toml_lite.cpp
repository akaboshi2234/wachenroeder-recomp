#include "app/toml_lite.hpp"

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "i18n/encoding.hpp"
#include "platform/fs.hpp"

namespace wach::toml {

namespace {

bool is_key_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-';
}

bool is_section_char(char c) { return is_key_char(c) || c == '.'; }

std::string trim_spaces(std::string_view text) {
    std::size_t start = 0;
    std::size_t end = text.size();
    while (start < end && (text[start] == ' ' || text[start] == '\t')) {
        ++start;
    }
    while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t')) {
        --end;
    }
    return std::string(text.substr(start, end - start));
}

bool line_error(std::string* error, int line, const std::string& message) {
    if (error != nullptr) {
        *error = "line " + std::to_string(line) + ": " + message;
    }
    return false;
}

struct Cursor {
    const std::string& line;
    std::size_t pos = 0;

    void skip_ws() {
        while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) {
            ++pos;
        }
    }
    bool at_end() const { return pos >= line.size(); }
    char peek() const { return pos < line.size() ? line[pos] : '\0'; }
};

bool parse_hex_digits(Cursor& c, std::size_t count, char32_t& out) {
    if (c.pos + count > c.line.size()) {
        return false;
    }
    char32_t value = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const char ch = c.line[c.pos + i];
        int digit = -1;
        if (ch >= '0' && ch <= '9') {
            digit = ch - '0';
        } else if (ch >= 'a' && ch <= 'f') {
            digit = ch - 'a' + 10;
        } else if (ch >= 'A' && ch <= 'F') {
            digit = ch - 'A' + 10;
        }
        if (digit < 0) {
            return false;
        }
        value = (value << 4) | static_cast<char32_t>(digit);
    }
    c.pos += count;
    out = value;
    return true;
}

bool parse_basic_string(Cursor& c, std::string& out, std::string& message) {
    if (c.peek() != '"') {
        message = "expected string";
        return false;
    }
    ++c.pos;
    out.clear();
    while (c.pos < c.line.size()) {
        const char ch = c.line[c.pos++];
        if (ch == '"') {
            return true;
        }
        if (ch != '\\') {
            out.push_back(ch);
            continue;
        }
        if (c.pos >= c.line.size()) {
            message = "unterminated escape sequence in string";
            return false;
        }
        const char esc = c.line[c.pos++];
        switch (esc) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u':
            case 'U': {
                char32_t cp = 0;
                const std::size_t count = (esc == 'u') ? 4u : 8u;
                if (!parse_hex_digits(c, count, cp) || cp > 0x10FFFFu) {
                    message = "invalid unicode escape in string";
                    return false;
                }
                i18n::append_utf8(out, cp);
                break;
            }
            default:
                message = "unsupported escape sequence in string";
                return false;
        }
    }
    message = "unterminated string";
    return false;
}

bool parse_array(Cursor& c, std::vector<std::string>& out, std::string& message) {
    ++c.pos;  // consume '['
    out.clear();
    c.skip_ws();
    if (c.peek() == ']') {
        ++c.pos;
        return true;
    }
    while (true) {
        c.skip_ws();
        if (c.peek() != '"') {
            message = "array elements must be strings (multi-line arrays are not supported)";
            return false;
        }
        std::string element;
        if (!parse_basic_string(c, element, message)) {
            return false;
        }
        out.push_back(std::move(element));
        c.skip_ws();
        const char next = c.peek();
        if (next == ',') {
            ++c.pos;
            c.skip_ws();
            if (c.peek() == ']') {
                ++c.pos;
                return true;
            }
            continue;
        }
        if (next == ']') {
            ++c.pos;
            return true;
        }
        message = "expected ',' or ']' in array";
        return false;
    }
}

bool parse_integer_token(const std::string& token, std::int64_t& out) {
    if (token.empty()) {
        return false;
    }
    std::string cleaned;
    cleaned.reserve(token.size());
    for (char ch : token) {
        if (ch != '_') {
            cleaned.push_back(ch);
        }
    }
    if (cleaned.empty()) {
        return false;
    }
    std::size_t start = 0;
    bool negative = false;
    if (cleaned[0] == '+' || cleaned[0] == '-') {
        negative = cleaned[0] == '-';
        start = 1;
    }
    int base = 10;
    if (cleaned.size() >= start + 2 && cleaned[start] == '0' &&
        (cleaned[start + 1] == 'x' || cleaned[start + 1] == 'X')) {
        base = 16;
        start += 2;
    }
    if (start >= cleaned.size()) {
        return false;
    }
    const std::string digits = cleaned.substr(start);
    errno = 0;
    char* end = nullptr;
    const unsigned long long magnitude = std::strtoull(digits.c_str(), &end, base);
    if (errno == ERANGE || end == nullptr || *end != '\0') {
        return false;
    }
    if (negative) {
        if (magnitude > 9223372036854775808ull) {
            return false;
        }
        out = magnitude == 9223372036854775808ull ? INT64_MIN : -static_cast<std::int64_t>(magnitude);
    } else {
        if (magnitude > 9223372036854775807ull) {
            return false;
        }
        out = static_cast<std::int64_t>(magnitude);
    }
    return true;
}

bool parse_value(Cursor& c, Value& out, std::string& message) {
    const char first = c.peek();
    if (first == '"') {
        std::string text;
        if (!parse_basic_string(c, text, message)) {
            return false;
        }
        out = Value::make_string(std::move(text));
        return true;
    }
    if (first == '[') {
        std::vector<std::string> items;
        if (!parse_array(c, items, message)) {
            return false;
        }
        out = Value::make_array(std::move(items));
        return true;
    }
    // Bare token: boolean or integer.
    const std::size_t start = c.pos;
    while (c.pos < c.line.size() && c.line[c.pos] != ' ' && c.line[c.pos] != '\t' && c.line[c.pos] != '#') {
        ++c.pos;
    }
    const std::string token = c.line.substr(start, c.pos - start);
    if (token == "true" || token == "false") {
        out = Value::make_boolean(token == "true");
        return true;
    }
    std::int64_t number = 0;
    if (parse_integer_token(token, number)) {
        out = Value::make_integer(number);
        return true;
    }
    message = "unsupported value '" + token + "' (expected string, integer, boolean or string array)";
    return false;
}

}  // namespace

Value Value::make_string(std::string value) {
    Value v;
    v.type = Type::String;
    v.string_value = std::move(value);
    return v;
}

Value Value::make_integer(std::int64_t value) {
    Value v;
    v.type = Type::Integer;
    v.int_value = value;
    return v;
}

Value Value::make_boolean(bool value) {
    Value v;
    v.type = Type::Boolean;
    v.bool_value = value;
    return v;
}

Value Value::make_array(std::vector<std::string> values) {
    Value v;
    v.type = Type::Array;
    v.array_value = std::move(values);
    return v;
}

std::string Value::to_string() const {
    switch (type) {
        case Type::String: {
            std::string out = "\"";
            for (char ch : string_value) {
                switch (ch) {
                    case '"': out += "\\\""; break;
                    case '\\': out += "\\\\"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default: out.push_back(ch); break;
                }
            }
            out += '"';
            return out;
        }
        case Type::Integer: return std::to_string(int_value);
        case Type::Boolean: return bool_value ? "true" : "false";
        case Type::Array: {
            std::string out = "[";
            for (std::size_t i = 0; i < array_value.size(); ++i) {
                if (i != 0) {
                    out += ", ";
                }
                Value element = make_string(array_value[i]);
                out += element.to_string();
            }
            out += ']';
            return out;
        }
    }
    return {};
}

const Value* Table::find(std::string_view full_key) const {
    for (const Entry& entry : entries_) {
        if (entry.full_key() == full_key) {
            return &entry.value;
        }
    }
    return nullptr;
}

std::string Table::get_string(std::string_view full_key, const std::string& fallback) const {
    const Value* value = find(full_key);
    return (value != nullptr && value->type == Value::Type::String) ? value->string_value : fallback;
}

std::int64_t Table::get_int(std::string_view full_key, std::int64_t fallback) const {
    const Value* value = find(full_key);
    return (value != nullptr && value->type == Value::Type::Integer) ? value->int_value : fallback;
}

bool Table::get_bool(std::string_view full_key, bool fallback) const {
    const Value* value = find(full_key);
    return (value != nullptr && value->type == Value::Type::Boolean) ? value->bool_value : fallback;
}

std::vector<std::string> Table::get_string_array(std::string_view full_key) const {
    const Value* value = find(full_key);
    return (value != nullptr && value->type == Value::Type::Array) ? value->array_value : std::vector<std::string>{};
}

void Table::set(std::string section, std::string key, Value value) {
    for (Entry& entry : entries_) {
        if (entry.section == section && entry.key == key) {
            entry.value = std::move(value);
            return;
        }
    }
    entries_.push_back(Entry{std::move(section), std::move(key), std::move(value)});
}

bool parse(std::string_view text, Table& out, std::string* error) {
    Table result;
    std::string section;
    std::size_t pos = 0;
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
        pos = 3;  // UTF-8 BOM
    }
    int line_no = 0;
    while (pos <= text.size()) {
        const std::size_t newline = text.find('\n', pos);
        std::string line;
        if (newline == std::string_view::npos) {
            line = std::string(text.substr(pos));
        } else {
            line = std::string(text.substr(pos, newline - pos));
        }
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        ++line_no;

        Cursor c{line, 0};
        c.skip_ws();
        if (!c.at_end() && c.peek() != '#') {
            if (c.peek() == '[') {
                ++c.pos;
                if (c.peek() == '[') {
                    return line_error(error, line_no, "array-of-tables ([[...]]) is not supported");
                }
                const std::size_t start = c.pos;
                while (c.pos < c.line.size() && c.line[c.pos] != ']') {
                    if (!is_section_char(c.line[c.pos])) {
                        return line_error(error, line_no, "invalid character in section name");
                    }
                    ++c.pos;
                }
                if (c.peek() != ']') {
                    return line_error(error, line_no, "unterminated section header");
                }
                const std::string name = trim_spaces(std::string_view(c.line).substr(start, c.pos - start));
                if (name.empty()) {
                    return line_error(error, line_no, "empty section name");
                }
                ++c.pos;
                c.skip_ws();
                if (!c.at_end() && c.peek() != '#') {
                    return line_error(error, line_no, "unexpected characters after section header");
                }
                section = name;
            } else {
                const std::size_t key_start = c.pos;
                while (c.pos < c.line.size() && is_key_char(c.line[c.pos])) {
                    ++c.pos;
                }
                if (c.pos == key_start) {
                    return line_error(error, line_no, "expected a key or [section]");
                }
                const std::string key = c.line.substr(key_start, c.pos - key_start);
                c.skip_ws();
                if (c.peek() != '=') {
                    return line_error(error, line_no, "expected '=' after key '" + key + "'");
                }
                ++c.pos;
                c.skip_ws();
                if (c.at_end() || c.peek() == '#') {
                    return line_error(error, line_no, "missing value for key '" + key + "'");
                }
                Value value;
                std::string message;
                if (!parse_value(c, value, message)) {
                    return line_error(error, line_no, message);
                }
                c.skip_ws();
                if (!c.at_end() && c.peek() != '#') {
                    return line_error(error, line_no, "unexpected characters after value for key '" + key + "'");
                }
                const std::string full = section.empty() ? key : section + "." + key;
                if (result.has(full)) {
                    return line_error(error, line_no, "duplicate key '" + full + "'");
                }
                result.entries_.push_back(Table::Entry{section, key, std::move(value)});
            }
        }

        if (newline == std::string_view::npos) {
            break;
        }
        pos = newline + 1;
    }
    out = std::move(result);
    return true;
}

bool parse_file(const std::string& path, Table& out, std::string* error) {
    std::ifstream in(fs::path_from_utf8(path), std::ios::binary);
    if (!in) {
        if (error != nullptr) {
            *error = "cannot open TOML file: " + path;
        }
        return false;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (in.bad()) {
        if (error != nullptr) {
            *error = "failed while reading TOML file: " + path;
        }
        return false;
    }
    std::string detail;
    if (!parse(buffer.str(), out, &detail)) {
        if (error != nullptr) {
            *error = path + ": " + detail;
        }
        return false;
    }
    return true;
}

}  // namespace wach::toml
