#include "Core/Json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "Core/Storage.hpp"

namespace zephyr::core {
namespace {

const JsonValue& nullValue() {
    static const JsonValue kNull;
    return kNull;
}

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    Result<JsonValue> run() {
        skipWhitespace();
        Result<JsonValue> value = parseValue(0);
        if (value.hasError()) {
            return value;
        }
        skipWhitespace();
        if (pos_ != text_.size()) {
            return fail("trailing characters after JSON document");
        }
        return value;
    }

private:
    static constexpr int kMaxDepth = 64;

    Error fail(std::string_view message) const {
        return Error(ErrorCode::CONFIG_LOAD_FAILED,
                     std::string(message) + " at offset " + std::to_string(pos_))
            .with("offset", std::to_string(pos_));
    }

    void skipWhitespace() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else if (static_cast<unsigned char>(c) == 0xEF && pos_ + 2 < text_.size() &&
                       static_cast<unsigned char>(text_[pos_ + 1]) == 0xBB &&
                       static_cast<unsigned char>(text_[pos_ + 2]) == 0xBF) {
                // A UTF-8 byte order mark. A `config.json` the user is invited to
                // edit is exactly the file that arrives with one: several Windows
                // editors and PowerShell's own Set-Content write it by default.
                // Without this the parser meets U+FEFF where `{` should be and the
                // entire file is discarded for the defaults, with only a generic
                // load warning to show for it.
                pos_ += 3;
            } else if (c == '/' && pos_ + 1 < text_.size() && text_[pos_ + 1] == '/') {
                // Line comments are accepted so hand edited config files stay
                // comfortable to work with.
                while (pos_ < text_.size() && text_[pos_] != '\n') {
                    ++pos_;
                }
            } else {
                break;
            }
        }
    }

    bool consume(char expected) {
        if (pos_ < text_.size() && text_[pos_] == expected) {
            ++pos_;
            return true;
        }
        return false;
    }

    bool literal(std::string_view word) {
        if (text_.compare(pos_, word.size(), word) == 0) {
            pos_ += word.size();
            return true;
        }
        return false;
    }

    Result<JsonValue> parseValue(int depth) {
        if (depth > kMaxDepth) {
            return fail("maximum nesting depth exceeded");
        }
        if (pos_ >= text_.size()) {
            return fail("unexpected end of document");
        }
        switch (text_[pos_]) {
        case '{': return parseObject(depth);
        case '[': return parseArray(depth);
        case '"': {
            Result<std::string> text = parseString();
            if (text.hasError()) {
                return text.error();
            }
            return JsonValue(text.value());
        }
        case 't':
            if (literal("true")) return JsonValue(true);
            return fail("invalid literal");
        case 'f':
            if (literal("false")) return JsonValue(false);
            return fail("invalid literal");
        case 'n':
            if (literal("null")) return JsonValue();
            return fail("invalid literal");
        default:
            return parseNumber();
        }
    }

    Result<JsonValue> parseObject(int depth) {
        if (!consume('{')) {
            return fail("expected '{'");
        }
        JsonValue value = JsonValue::object();
        skipWhitespace();
        if (consume('}')) {
            return value;
        }
        for (;;) {
            skipWhitespace();
            Result<std::string> key = parseString();
            if (key.hasError()) {
                return key.error();
            }
            skipWhitespace();
            if (!consume(':')) {
                return fail("expected ':' after object key");
            }
            skipWhitespace();
            Result<JsonValue> member = parseValue(depth + 1);
            if (member.hasError()) {
                return member.error();
            }
            value.asObject()[key.value()] = member.value();
            skipWhitespace();
            if (consume(',')) {
                continue;
            }
            if (consume('}')) {
                return value;
            }
            return fail("expected ',' or '}' in object");
        }
    }

    Result<JsonValue> parseArray(int depth) {
        if (!consume('[')) {
            return fail("expected '['");
        }
        JsonValue value = JsonValue::array();
        skipWhitespace();
        if (consume(']')) {
            return value;
        }
        for (;;) {
            skipWhitespace();
            Result<JsonValue> element = parseValue(depth + 1);
            if (element.hasError()) {
                return element.error();
            }
            value.asArray().push_back(element.value());
            skipWhitespace();
            if (consume(',')) {
                continue;
            }
            if (consume(']')) {
                return value;
            }
            return fail("expected ',' or ']' in array");
        }
    }

    Result<std::string> parseString() {
        if (!consume('"')) {
            return fail("expected '\"'");
        }
        std::string out;
        while (pos_ < text_.size()) {
            const char c = text_[pos_++];
            if (c == '"') {
                return out;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= text_.size()) {
                break;
            }
            const char escape = text_[pos_++];
            switch (escape) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                if (pos_ + 4 > text_.size()) {
                    return fail("truncated \\u escape");
                }
                uint32_t code = 0;
                for (int i = 0; i < 4; ++i) {
                    const char digit = text_[pos_++];
                    code <<= 4;
                    if (digit >= '0' && digit <= '9') {
                        code |= static_cast<uint32_t>(digit - '0');
                    } else if (digit >= 'a' && digit <= 'f') {
                        code |= static_cast<uint32_t>(digit - 'a' + 10);
                    } else if (digit >= 'A' && digit <= 'F') {
                        code |= static_cast<uint32_t>(digit - 'A' + 10);
                    } else {
                        return fail("invalid hex digit in \\u escape");
                    }
                }
                appendUtf8(out, code);
                break;
            }
            default:
                return fail("unsupported escape sequence");
            }
        }
        return fail("unterminated string");
    }

    static void appendUtf8(std::string& out, uint32_t code) {
        if (code < 0x80) {
            out.push_back(static_cast<char>(code));
        } else if (code < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (code >> 6)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (code >> 12)));
            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        }
    }

    Result<JsonValue> parseNumber() {
        const size_t start = pos_;
        if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) {
            ++pos_;
        }
        bool isDouble = false;
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c >= '0' && c <= '9') {
                ++pos_;
            } else if (c == '.' || c == 'e' || c == 'E') {
                isDouble = true;
                ++pos_;
            } else if ((c == '-' || c == '+') && (text_[pos_ - 1] == 'e' || text_[pos_ - 1] == 'E')) {
                ++pos_;
            } else {
                break;
            }
        }
        if (pos_ == start) {
            return fail("expected a value");
        }
        const std::string token(text_.substr(start, pos_ - start));
        try {
            if (isDouble) {
                return JsonValue(std::stod(token));
            }
            return JsonValue(static_cast<int64_t>(std::stoll(token)));
        } catch (const std::exception&) {
            return fail("malformed number '" + token + "'");
        }
    }

    std::string_view text_;
    size_t pos_ = 0;
};

void escapeInto(std::string& out, const std::string& value) {
    out.push_back('"');
    for (const char c : value) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned char>(c));
                out += buffer;
            } else {
                out.push_back(c);
            }
            break;
        }
    }
    out.push_back('"');
}

std::string formatDouble(double value) {
    if (!std::isfinite(value)) {
        return "null";
    }
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%.10g", value);
    return buffer;
}

} // namespace

bool JsonValue::asBool(bool fallback) const noexcept {
    switch (type_) {
    case Type::Bool: return bool_;
    case Type::Int: return int_ != 0;
    case Type::Double: return double_ != 0.0;
    case Type::String: return !string_.empty() && string_ != "false" && string_ != "0";
    default: return fallback;
    }
}

int64_t JsonValue::asInt(int64_t fallback) const noexcept {
    switch (type_) {
    case Type::Bool: return bool_ ? 1 : 0;
    case Type::Int: return int_;
    case Type::Double: return static_cast<int64_t>(double_);
    case Type::String: {
        try {
            return static_cast<int64_t>(std::stoll(string_));
        } catch (const std::exception&) {
            return fallback;
        }
    }
    default: return fallback;
    }
}

double JsonValue::asDouble(double fallback) const noexcept {
    switch (type_) {
    case Type::Bool: return bool_ ? 1.0 : 0.0;
    case Type::Int: return static_cast<double>(int_);
    case Type::Double: return double_;
    case Type::String: {
        try {
            return std::stod(string_);
        } catch (const std::exception&) {
            return fallback;
        }
    }
    default: return fallback;
    }
}

std::string JsonValue::asString(std::string fallback) const {
    switch (type_) {
    case Type::String: return string_;
    case Type::Bool: return bool_ ? "true" : "false";
    case Type::Int: return std::to_string(int_);
    case Type::Double: return formatDouble(double_);
    default: return fallback;
    }
}

size_t JsonValue::size() const noexcept {
    switch (type_) {
    case Type::Array: return array_.size();
    case Type::Object: return object_.size();
    case Type::String: return string_.size();
    default: return 0;
    }
}

bool JsonValue::contains(std::string_view key) const {
    if (type_ != Type::Object) {
        return false;
    }
    return object_.find(std::string(key)) != object_.end();
}

const JsonValue& JsonValue::operator[](std::string_view key) const {
    if (type_ != Type::Object) {
        return nullValue();
    }
    const auto it = object_.find(std::string(key));
    return it == object_.end() ? nullValue() : it->second;
}

JsonValue& JsonValue::operator[](std::string_view key) {
    if (type_ != Type::Object) {
        type_ = Type::Object;
    }
    return object_[std::string(key)];
}

const JsonValue& JsonValue::at(size_t index) const {
    if (type_ != Type::Array || index >= array_.size()) {
        return nullValue();
    }
    return array_[index];
}

void JsonValue::push(JsonValue value) {
    if (type_ != Type::Array) {
        type_ = Type::Array;
    }
    array_.push_back(std::move(value));
}

void JsonValue::set(std::string key, JsonValue value) {
    if (type_ != Type::Object) {
        type_ = Type::Object;
    }
    object_[std::move(key)] = std::move(value);
}

bool JsonValue::erase(std::string_view key) {
    if (type_ != Type::Object) {
        return false;
    }
    const auto it = object_.find(std::string(key));
    if (it == object_.end()) {
        return false;
    }
    object_.erase(it);
    return true;
}

std::string JsonValue::getString(std::string_view key, std::string fallback) const {
    const JsonValue& value = (*this)[key];
    return value.isNull() ? std::move(fallback) : value.asString(std::move(fallback));
}

int64_t JsonValue::getInt(std::string_view key, int64_t fallback) const {
    const JsonValue& value = (*this)[key];
    return value.isNull() ? fallback : value.asInt(fallback);
}

double JsonValue::getDouble(std::string_view key, double fallback) const {
    const JsonValue& value = (*this)[key];
    return value.isNull() ? fallback : value.asDouble(fallback);
}

bool JsonValue::getBool(std::string_view key, bool fallback) const {
    const JsonValue& value = (*this)[key];
    return value.isNull() ? fallback : value.asBool(fallback);
}

void JsonValue::dumpTo(std::string& out, int indent, int depth) const {
    const bool pretty = indent > 0;
    const std::string pad = pretty ? std::string(static_cast<size_t>(indent * (depth + 1)), ' ') : std::string();
    const std::string padEnd = pretty ? std::string(static_cast<size_t>(indent * depth), ' ') : std::string();

    switch (type_) {
    case Type::Null: out += "null"; break;
    case Type::Bool: out += bool_ ? "true" : "false"; break;
    case Type::Int: out += std::to_string(int_); break;
    case Type::Double: out += formatDouble(double_); break;
    case Type::String: escapeInto(out, string_); break;
    case Type::Array: {
        if (array_.empty()) {
            out += "[]";
            break;
        }
        out += '[';
        for (size_t i = 0; i < array_.size(); ++i) {
            if (i > 0) {
                out += ',';
            }
            if (pretty) {
                out += '\n';
                out += pad;
            }
            array_[i].dumpTo(out, indent, depth + 1);
        }
        if (pretty) {
            out += '\n';
            out += padEnd;
        }
        out += ']';
        break;
    }
    case Type::Object: {
        if (object_.empty()) {
            out += "{}";
            break;
        }
        out += '{';
        bool first = true;
        for (const auto& [key, value] : object_) {
            if (!first) {
                out += ',';
            }
            first = false;
            if (pretty) {
                out += '\n';
                out += pad;
            }
            escapeInto(out, key);
            out += pretty ? ": " : ":";
            value.dumpTo(out, indent, depth + 1);
        }
        if (pretty) {
            out += '\n';
            out += padEnd;
        }
        out += '}';
        break;
    }
    }
}

std::string JsonValue::dump(int indent) const {
    std::string out;
    dumpTo(out, indent, 0);
    return out;
}

Result<JsonValue> JsonValue::parse(std::string_view text) {
    Parser parser(text);
    return parser.run();
}

Result<JsonValue> JsonValue::parseFile(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream.is_open()) {
        return Error(ErrorCode::CONFIG_LOAD_FAILED, "cannot open file: " + path).with("path", path);
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    const std::string text = buffer.str();
    Result<JsonValue> value = parse(text);
    if (value.hasError()) {
        return value.error().with("path", path);
    }
    return value;
}

} // namespace zephyr::core
