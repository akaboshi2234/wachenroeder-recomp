// json_mini.hpp - dependency-free JSON reader for string tables and metrics maps.
//
// Supports the JSON value types needed by the project's data files (null,
// bool, number, string with \u escapes incl. surrogate pairs, array, object),
// rejects trailing garbage and limits nesting depth. Serialisation is not
// provided here: string tables are authored and validated offline by the
// Python tooling; the runtime only reads them.
#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "i18n/encoding.hpp"

namespace wach::i18n {

class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };
    using Array = std::vector<Json>;
    using Member = std::pair<std::string, Json>;
    using Object = std::vector<Member>;

    Json() = default;
    explicit Json(std::nullptr_t) {}
    explicit Json(bool value) : type_(Type::Bool), bool_(value) {}
    explicit Json(double value) : type_(Type::Number), number_(value) {}
    explicit Json(std::string value) : type_(Type::String), string_(std::move(value)) {}

    static Json make_array() {
        Json value;
        value.type_ = Type::Array;
        return value;
    }
    static Json make_object() {
        Json value;
        value.type_ = Type::Object;
        return value;
    }

    Type type() const { return type_; }
    bool is_null() const { return type_ == Type::Null; }
    bool is_bool() const { return type_ == Type::Bool; }
    bool is_number() const { return type_ == Type::Number; }
    bool is_string() const { return type_ == Type::String; }
    bool is_array() const { return type_ == Type::Array; }
    bool is_object() const { return type_ == Type::Object; }

    bool as_bool(bool fallback = false) const { return type_ == Type::Bool ? bool_ : fallback; }
    double as_number(double fallback = 0.0) const { return type_ == Type::Number ? number_ : fallback; }

    const std::string& as_string() const {
        static const std::string kEmpty;
        return type_ == Type::String ? string_ : kEmpty;
    }

    const Array& items() const {
        static const Array kEmpty;
        return type_ == Type::Array ? array_ : kEmpty;
    }
    Array& items() { return array_; }

    const Object& members() const {
        static const Object kEmpty;
        return type_ == Type::Object ? object_ : kEmpty;
    }
    Object& members() { return object_; }

    // Object member lookup; nullptr when absent or when this is not an object.
    const Json* find(std::string_view key) const {
        if (type_ != Type::Object) {
            return nullptr;
        }
        for (const Member& member : object_) {
            if (member.first == key) {
                return &member.second;
            }
        }
        return nullptr;
    }

    // Inserts or replaces a member on an object (turns a non-object into an empty object first).
    Json& set(std::string key, Json value) {
        if (type_ != Type::Object) {
            type_ = Type::Object;
            object_.clear();
        }
        for (Member& member : object_) {
            if (member.first == key) {
                member.second = std::move(value);
                return member.second;
            }
        }
        object_.emplace_back(std::move(key), std::move(value));
        return object_.back().second;
    }

    void push_back(Json value) {
        if (type_ != Type::Array) {
            type_ = Type::Array;
            array_.clear();
        }
        array_.push_back(std::move(value));
    }

private:
    Type type_ = Type::Null;
    bool bool_ = false;
    double number_ = 0.0;
    std::string string_;
    Array array_;
    Object object_;
};

namespace detail {

class JsonParser {
public:
    explicit JsonParser(std::string_view text) : text_(text) {}

    bool parse(Json& out, std::string* error) {
        // Tolerate a UTF-8 BOM at the start of the file.
        if (text_.size() >= 3 && static_cast<unsigned char>(text_[0]) == 0xEF &&
            static_cast<unsigned char>(text_[1]) == 0xBB && static_cast<unsigned char>(text_[2]) == 0xBF) {
            pos_ = 3;
        }
        skip_ws();
        Json value;
        if (!parse_value(value, 0)) {
            if (error != nullptr) {
                *error = error_;
            }
            return false;
        }
        skip_ws();
        if (pos_ != text_.size()) {
            fail("unexpected trailing characters after JSON value");
            if (error != nullptr) {
                *error = error_;
            }
            return false;
        }
        out = std::move(value);
        return true;
    }

private:
    static constexpr int kMaxDepth = 128;

    bool fail(const char* message) {
        if (error_.empty()) {
            std::size_t line = 1;
            std::size_t column = 1;
            for (std::size_t i = 0; i < pos_ && i < text_.size(); ++i) {
                if (text_[i] == '\n') {
                    ++line;
                    column = 1;
                } else {
                    ++column;
                }
            }
            error_ = "line " + std::to_string(line) + ", column " + std::to_string(column) + ": " + message;
        }
        return false;
    }

    void skip_ws() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool parse_value(Json& out, int depth) {
        if (depth > kMaxDepth) {
            return fail("maximum nesting depth exceeded");
        }
        if (pos_ >= text_.size()) {
            return fail("unexpected end of input");
        }
        const char c = text_[pos_];
        switch (c) {
            case '{': return parse_object(out, depth);
            case '[': return parse_array(out, depth);
            case '"': {
                std::string s;
                if (!parse_string(s)) {
                    return false;
                }
                out = Json(std::move(s));
                return true;
            }
            case 't': return parse_literal("true", Json(true), out);
            case 'f': return parse_literal("false", Json(false), out);
            case 'n': return parse_literal("null", Json(nullptr), out);
            default:
                if (c == '-' || (c >= '0' && c <= '9')) {
                    return parse_number(out);
                }
                return fail("unexpected character");
        }
    }

    bool parse_literal(std::string_view literal, Json value, Json& out) {
        if (text_.substr(pos_, literal.size()) != literal) {
            return fail("invalid literal");
        }
        pos_ += literal.size();
        out = std::move(value);
        return true;
    }

    bool parse_number(Json& out) {
        const std::size_t start = pos_;
        if (pos_ < text_.size() && text_[pos_] == '-') {
            ++pos_;
        }
        if (pos_ >= text_.size()) {
            return fail("invalid number");
        }
        if (text_[pos_] == '0') {
            ++pos_;
        } else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            return fail("invalid number");
        }
        if (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            const std::size_t digits = pos_;
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
                ++pos_;
            }
            if (pos_ == digits) {
                return fail("invalid number fraction");
            }
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) {
                ++pos_;
            }
            const std::size_t digits = pos_;
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
                ++pos_;
            }
            if (pos_ == digits) {
                return fail("invalid number exponent");
            }
        }
        const std::string token(text_.substr(start, pos_ - start));
        errno = 0;
        char* end = nullptr;
        const double value = std::strtod(token.c_str(), &end);
        if (end == nullptr || end != token.c_str() + token.size() || errno == ERANGE) {
            return fail("number out of range");
        }
        out = Json(value);
        return true;
    }

    static int hex_value(char c) {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
            return c - 'a' + 10;
        }
        if (c >= 'A' && c <= 'F') {
            return c - 'A' + 10;
        }
        return -1;
    }

    bool parse_hex4(char32_t& out) {
        if (pos_ + 4 > text_.size()) {
            return fail("truncated \\u escape");
        }
        char32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const int digit = hex_value(text_[pos_ + static_cast<std::size_t>(i)]);
            if (digit < 0) {
                return fail("invalid \\u escape");
            }
            value = (value << 4) | static_cast<char32_t>(digit);
        }
        pos_ += 4;
        out = value;
        return true;
    }

    bool parse_string(std::string& out) {
        if (pos_ >= text_.size() || text_[pos_] != '"') {
            return fail("expected string");
        }
        ++pos_;
        out.clear();
        while (pos_ < text_.size()) {
            const unsigned char c = static_cast<unsigned char>(text_[pos_]);
            if (c == '"') {
                ++pos_;
                return true;
            }
            if (c < 0x20u) {
                return fail("unescaped control character in string");
            }
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                ++pos_;
                continue;
            }
            ++pos_;
            if (pos_ >= text_.size()) {
                return fail("unterminated escape sequence");
            }
            const char esc = text_[pos_++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    char32_t cp = 0;
                    if (!parse_hex4(cp)) {
                        return false;
                    }
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        // High surrogate: must be followed by \uXXXX low surrogate.
                        if (pos_ + 2 > text_.size() || text_[pos_] != '\\' || text_[pos_ + 1] != 'u') {
                            return fail("unpaired high surrogate in \\u escape");
                        }
                        pos_ += 2;
                        char32_t low = 0;
                        if (!parse_hex4(low)) {
                            return false;
                        }
                        if (low < 0xDC00u || low > 0xDFFFu) {
                            return fail("invalid low surrogate in \\u escape");
                        }
                        cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        return fail("unpaired low surrogate in \\u escape");
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    return fail("invalid escape sequence");
            }
        }
        return fail("unterminated string");
    }

    bool parse_array(Json& out, int depth) {
        ++pos_;  // consume '['
        Json result = Json::make_array();
        skip_ws();
        if (pos_ < text_.size() && text_[pos_] == ']') {
            ++pos_;
            out = std::move(result);
            return true;
        }
        while (true) {
            skip_ws();
            Json item;
            if (!parse_value(item, depth + 1)) {
                return false;
            }
            result.push_back(std::move(item));
            skip_ws();
            if (pos_ >= text_.size()) {
                return fail("unterminated array");
            }
            if (text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (text_[pos_] == ']') {
                ++pos_;
                out = std::move(result);
                return true;
            }
            return fail("expected ',' or ']' in array");
        }
    }

    bool parse_object(Json& out, int depth) {
        ++pos_;  // consume '{'
        Json result = Json::make_object();
        skip_ws();
        if (pos_ < text_.size() && text_[pos_] == '}') {
            ++pos_;
            out = std::move(result);
            return true;
        }
        while (true) {
            skip_ws();
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_ws();
            if (pos_ >= text_.size() || text_[pos_] != ':') {
                return fail("expected ':' after object key");
            }
            ++pos_;
            skip_ws();
            Json value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            result.set(std::move(key), std::move(value));
            skip_ws();
            if (pos_ >= text_.size()) {
                return fail("unterminated object");
            }
            if (text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (text_[pos_] == '}') {
                ++pos_;
                out = std::move(result);
                return true;
            }
            return fail("expected ',' or '}' in object");
        }
    }

    std::string_view text_;
    std::size_t pos_ = 0;
    std::string error_;
};

}  // namespace detail

inline bool parse_json(std::string_view text, Json& out, std::string* error = nullptr) {
    detail::JsonParser parser(text);
    return parser.parse(out, error);
}

}  // namespace wach::i18n
