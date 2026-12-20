#include "i18n/string_table.hpp"

#include <cmath>
#include <fstream>
#include <sstream>
#include <unordered_set>

#include "i18n/json_mini.hpp"
#include "platform/fs.hpp"

namespace wach::i18n {

namespace {

bool read_optional_string(const Json& object, std::string_view key, std::optional<std::string>& out,
                          std::string& error) {
    const Json* value = object.find(key);
    if (value == nullptr || value->is_null()) {
        out.reset();
        return true;
    }
    if (!value->is_string()) {
        error = "field '" + std::string(key) + "' must be a string or null";
        return false;
    }
    out = value->as_string();
    return true;
}

bool read_optional_positive_int(const Json& object, std::string_view key, std::optional<int>& out,
                                std::string& error) {
    const Json* value = object.find(key);
    if (value == nullptr || value->is_null()) {
        out.reset();
        return true;
    }
    if (!value->is_number()) {
        error = "field '" + std::string(key) + "' must be a positive integer or null";
        return false;
    }
    const double number = value->as_number();
    if (!(number >= 1.0) || number > 1000000.0 || std::floor(number) != number) {
        error = "field '" + std::string(key) + "' must be a positive integer or null";
        return false;
    }
    out = static_cast<int>(number);
    return true;
}

bool valid_status(std::string_view status) {
    return status == "todo" || status == "draft" || status == "reviewed" || status == "approved" ||
           status == "skip";
}

bool parse_entry(const Json& item, StringEntry& entry, std::string& error) {
    if (!item.is_object()) {
        error = "entry must be a JSON object";
        return false;
    }
    const Json* id = item.find("id");
    if (id == nullptr || !id->is_string() || id->as_string().empty()) {
        error = "'id' must be a non-empty string";
        return false;
    }
    entry.id = id->as_string();

    const Json* context = item.find("context");
    if (context == nullptr || !context->is_string()) {
        error = "'context' must be a string";
        return false;
    }
    entry.context = context->as_string();

    const Json* status = item.find("status");
    if (status == nullptr || !status->is_string()) {
        error = "'status' must be a string";
        return false;
    }
    entry.status = status->as_string();
    if (!valid_status(entry.status)) {
        error = "unknown status '" + entry.status + "' (expected todo|draft|reviewed|approved|skip)";
        return false;
    }

    if (!read_optional_string(item, "speaker", entry.speaker, error) ||
        !read_optional_string(item, "original_jp", entry.original_jp, error) ||
        !read_optional_string(item, "ref_en", entry.ref_en, error) ||
        !read_optional_string(item, "target_pt_br", entry.target_pt_br, error)) {
        return false;
    }
    if (!read_optional_positive_int(item, "max_width", entry.max_width, error) ||
        !read_optional_positive_int(item, "max_lines", entry.max_lines, error)) {
        return false;
    }

    entry.control_codes.clear();
    if (const Json* codes = item.find("control_codes"); codes != nullptr && !codes->is_null()) {
        if (!codes->is_array()) {
            error = "'control_codes' must be an array of strings";
            return false;
        }
        for (const Json& code : codes->items()) {
            if (!code.is_string()) {
                error = "'control_codes' must be an array of strings";
                return false;
            }
            entry.control_codes.push_back(code.as_string());
        }
    }

    entry.preserve_linebreaks = false;
    if (const Json* preserve = item.find("preserve_linebreaks"); preserve != nullptr && !preserve->is_null()) {
        if (!preserve->is_bool()) {
            error = "'preserve_linebreaks' must be a boolean";
            return false;
        }
        entry.preserve_linebreaks = preserve->as_bool();
    }

    entry.notes.clear();
    if (const Json* notes = item.find("notes"); notes != nullptr && notes->is_string()) {
        entry.notes = notes->as_string();
    }
    entry.box.clear();
    if (const Json* box = item.find("box"); box != nullptr && box->is_string()) {
        entry.box = box->as_string();
    }
    return true;
}

}  // namespace

void StringTable::clear() {
    schema_.clear();
    locale_.clear();
    game_.clear();
    notes_.clear();
    revision_ = 0;
    entries_.clear();
}

bool StringTable::load_from_string(std::string_view json_text, std::string* error) {
    Json root;
    std::string parse_error;
    if (!parse_json(json_text, root, &parse_error)) {
        if (error != nullptr) {
            *error = "invalid JSON: " + parse_error;
        }
        return false;
    }
    if (!root.is_object()) {
        if (error != nullptr) {
            *error = "string table root must be a JSON object";
        }
        return false;
    }
    const Json* schema = root.find("schema");
    if (schema == nullptr || !schema->is_string() || std::string_view(schema->as_string()) != kStringTableSchema) {
        if (error != nullptr) {
            *error = "missing or unsupported 'schema' (expected wach.stringtable/1)";
        }
        return false;
    }
    const Json* locale = root.find("locale");
    if (locale == nullptr || !locale->is_string() || locale->as_string().empty()) {
        if (error != nullptr) {
            *error = "string table is missing a 'locale' string";
        }
        return false;
    }
    const Json* entries = root.find("entries");
    if (entries == nullptr || !entries->is_array()) {
        if (error != nullptr) {
            *error = "string table is missing an 'entries' array";
        }
        return false;
    }

    // Stage into a fresh table so a failed load leaves the current one untouched.
    StringTable staged;
    staged.schema_ = schema->as_string();
    staged.locale_ = locale->as_string();
    if (const Json* game = root.find("game"); game != nullptr && game->is_string()) {
        staged.game_ = game->as_string();
    }
    if (const Json* notes = root.find("notes"); notes != nullptr && notes->is_string()) {
        staged.notes_ = notes->as_string();
    }
    if (const Json* revision = root.find("revision"); revision != nullptr && revision->is_number()) {
        const double value = revision->as_number();
        if (value >= 0.0 && value <= 1000000000.0 && std::floor(value) == value) {
            staged.revision_ = static_cast<int>(value);
        }
    }

    std::unordered_set<std::string> seen_ids;
    const Json::Array& items = entries->items();
    staged.entries_.reserve(items.size());
    for (std::size_t i = 0; i < items.size(); ++i) {
        StringEntry entry;
        std::string entry_error;
        if (!parse_entry(items[i], entry, entry_error)) {
            if (error != nullptr) {
                *error = "entries[" + std::to_string(i) + "]: " + entry_error;
            }
            return false;
        }
        if (!seen_ids.insert(entry.id).second) {
            if (error != nullptr) {
                *error = "entries[" + std::to_string(i) + "]: duplicate id '" + entry.id + "'";
            }
            return false;
        }
        staged.entries_.push_back(std::move(entry));
    }

    *this = std::move(staged);
    return true;
}

bool StringTable::load_file(const std::string& path, std::string* error) {
    std::ifstream in(fs::path_from_utf8(path), std::ios::binary);
    if (!in) {
        if (error != nullptr) {
            *error = "cannot open string table: " + path;
        }
        return false;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (in.bad()) {
        if (error != nullptr) {
            *error = "failed while reading string table: " + path;
        }
        return false;
    }
    std::string detail;
    if (!load_from_string(buffer.str(), &detail)) {
        if (error != nullptr) {
            *error = path + ": " + detail;
        }
        return false;
    }
    return true;
}

const StringEntry* StringTable::find(std::string_view id) const {
    for (const StringEntry& entry : entries_) {
        if (entry.id == id) {
            return &entry;
        }
    }
    return nullptr;
}

const std::optional<std::string>& StringTable::display_text(const StringEntry& entry) {
    if (entry.target_pt_br.has_value()) {
        return entry.target_pt_br;
    }
    if (entry.ref_en.has_value()) {
        return entry.ref_en;
    }
    return entry.original_jp;
}

}  // namespace wach::i18n
