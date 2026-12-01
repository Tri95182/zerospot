/*
 * SPDX-FileCopyrightText: 2026 ZeroTune contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include "json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace spotify::json {
namespace {

const Value& null_value() {
    static const Value value;
    return value;
}

class Parser {
public:
    explicit Parser(const std::string& text) : text_(text) {}

    Value parse_document(std::string* error) {
        Value value = parse_value(0);
        skip_ws();
        if (!failed_ && pos_ != text_.size()) {
            fail("trailing characters");
        }
        if (failed_) {
            if (error) {
                *error = error_ + " at offset " + std::to_string(pos_);
            }
            return Value();
        }
        return value;
    }

private:
    static constexpr int kMaxDepth = 64;

    void fail(const char* message) {
        if (!failed_) {
            failed_ = true;
            error_ = message;
        }
    }

    void skip_ws() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool consume_literal(const char* literal) {
        const size_t length = std::strlen(literal);
        if (text_.compare(pos_, length, literal) == 0) {
            pos_ += length;
            return true;
        }
        return false;
    }

    Value parse_value(int depth) {
        if (depth > kMaxDepth) {
            fail("nesting too deep");
            return Value();
        }
        skip_ws();
        if (pos_ >= text_.size()) {
            fail("unexpected end");
            return Value();
        }
        const char c = text_[pos_];
        switch (c) {
            case '{':
                return parse_object(depth);
            case '[':
                return parse_array(depth);
            case '"':
                return Value::make_string(parse_string());
            case 't':
                if (consume_literal("true")) return Value::make_bool(true);
                break;
            case 'f':
                if (consume_literal("false")) return Value::make_bool(false);
                break;
            case 'n':
                if (consume_literal("null")) return Value();
                break;
            default:
                if (c == '-' || (c >= '0' && c <= '9')) {
                    return parse_number();
                }
                break;
        }
        fail("unexpected character");
        return Value();
    }

    Value parse_object(int depth) {
        Value object = Value::make_object();
        ++pos_; // {
        skip_ws();
        if (pos_ < text_.size() && text_[pos_] == '}') {
            ++pos_;
            return object;
        }
        while (!failed_) {
            skip_ws();
            if (pos_ >= text_.size() || text_[pos_] != '"') {
                fail("expected key");
                break;
            }
            std::string key = parse_string();
            skip_ws();
            if (pos_ >= text_.size() || text_[pos_] != ':') {
                fail("expected ':'");
                break;
            }
            ++pos_;
            Value value = parse_value(depth + 1);
            object.set(key, std::move(value));
            skip_ws();
            if (pos_ < text_.size() && text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < text_.size() && text_[pos_] == '}') {
                ++pos_;
                break;
            }
            fail("expected ',' or '}'");
        }
        return object;
    }

    Value parse_array(int depth) {
        Value array = Value::make_array();
        ++pos_; // [
        skip_ws();
        if (pos_ < text_.size() && text_[pos_] == ']') {
            ++pos_;
            return array;
        }
        while (!failed_) {
            array.push(parse_value(depth + 1));
            skip_ws();
            if (pos_ < text_.size() && text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < text_.size() && text_[pos_] == ']') {
                ++pos_;
                break;
            }
            fail("expected ',' or ']'");
        }
        return array;
    }

    static void append_utf8(std::string& out, uint32_t cp) {
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool parse_hex4(uint32_t& out) {
        if (pos_ + 4 > text_.size()) {
            return false;
        }
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[pos_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        return true;
    }

    std::string parse_string() {
        std::string out;
        ++pos_; // opening quote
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
                    uint32_t cp = 0;
                    if (!parse_hex4(cp)) {
                        fail("bad \\u escape");
                        return out;
                    }
                    if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 6 <= text_.size() &&
                        text_[pos_] == '\\' && text_[pos_ + 1] == 'u') {
                        pos_ += 2;
                        uint32_t low = 0;
                        if (!parse_hex4(low)) {
                            fail("bad surrogate");
                            return out;
                        }
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    fail("bad escape");
                    return out;
            }
        }
        fail("unterminated string");
        return out;
    }

    Value parse_number() {
        const char* begin = text_.c_str() + pos_;
        char* end = nullptr;
        const double value = std::strtod(begin, &end);
        if (end == begin) {
            fail("bad number");
            return Value();
        }
        pos_ += static_cast<size_t>(end - begin);
        return Value::make_number(value);
    }

    const std::string& text_;
    size_t pos_{0};
    bool failed_{false};
    std::string error_;
};


} // namespace

Value Value::make_bool(bool value) {
    Value v;
    v.type_ = Type::Bool;
    v.bool_ = value;
    return v;
}

Value Value::make_number(double value) {
    Value v;
    v.type_ = Type::Number;
    v.number_ = value;
    return v;
}

Value Value::make_string(std::string value) {
    Value v;
    v.type_ = Type::String;
    v.string_ = std::move(value);
    return v;
}

Value Value::make_array() {
    Value v;
    v.type_ = Type::Array;
    return v;
}

Value Value::make_object() {
    Value v;
    v.type_ = Type::Object;
    return v;
}

const Value& Value::operator[](const std::string& key) const {
    if (type_ != Type::Object) {
        return null_value();
    }
    for (const auto& entry : object_) {
        if (entry.first == key) {
            return entry.second;
        }
    }
    return null_value();
}

bool Value::has(const std::string& key) const {
    if (type_ != Type::Object) {
        return false;
    }
    for (const auto& entry : object_) {
        if (entry.first == key) {
            return true;
        }
    }
    return false;
}

const Value& Value::operator[](size_t index) const {
    if (type_ != Type::Array || index >= array_.size()) {
        return null_value();
    }
    return array_[index];
}

size_t Value::size() const {
    if (type_ == Type::Array) return array_.size();
    if (type_ == Type::Object) return object_.size();
    return 0;
}

const std::vector<Value>& Value::items() const {
    static const std::vector<Value> empty;
    return type_ == Type::Array ? array_ : empty;
}

std::string Value::str(const std::string& fallback) const {
    if (type_ == Type::String) {
        return string_;
    }
    if (type_ == Type::Number) {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "%.0f", number_);
        return buffer;
    }
    return fallback;
}

double Value::num(double fallback) const {
    if (type_ == Type::Number) return number_;
    if (type_ == Type::String) {
        char* end = nullptr;
        const double parsed = std::strtod(string_.c_str(), &end);
        if (end != string_.c_str()) return parsed;
    }
    return fallback;
}

int64_t Value::i64(int64_t fallback) const {
    const double value = num(static_cast<double>(fallback));
    if (!std::isfinite(value)) return fallback;
    return static_cast<int64_t>(std::llround(value));
}

bool Value::boolean(bool fallback) const {
    if (type_ == Type::Bool) return bool_;
    if (type_ == Type::Number) return number_ != 0.0;
    return fallback;
}

Value& Value::set(const std::string& key, Value value) {
    if (type_ != Type::Object) {
        *this = make_object();
    }
    for (auto& entry : object_) {
        if (entry.first == key) {
            entry.second = std::move(value);
            return *this;
        }
    }
    object_.emplace_back(key, std::move(value));
    return *this;
}

Value& Value::push(Value value) {
    if (type_ != Type::Array) {
        *this = make_array();
    }
    array_.push_back(std::move(value));
    return *this;
}

std::string Value::dump() const {
    std::string out;
    dump_into(out);
    return out;
}

void Value::dump_into(std::string& out) const {
    switch (type_) {
        case Type::Null:
            out += "null";
            break;
        case Type::Bool:
            out += bool_ ? "true" : "false";
            break;
        case Type::Number: {
            char buffer[40];
            if (std::floor(number_) == number_ && std::fabs(number_) < 9.0e15) {
                std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(number_));
            } else {
                std::snprintf(buffer, sizeof(buffer), "%.17g", number_);
            }
            out += buffer;
            break;
        }
        case Type::String:
            out += '"';
            out += escape(string_);
            out += '"';
            break;
        case Type::Array: {
            out += '[';
            for (size_t i = 0; i < array_.size(); ++i) {
                if (i) out += ',';
                array_[i].dump_into(out);
            }
            out += ']';
            break;
        }
        case Type::Object: {
            out += '{';
            for (size_t i = 0; i < object_.size(); ++i) {
                if (i) out += ',';
                out += '"';
                out += escape(object_[i].first);
                out += "\":";
                object_[i].second.dump_into(out);
            }
            out += '}';
            break;
        }
    }
}

std::string escape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const unsigned char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                    out += buffer;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

Value parse(const std::string& text, std::string* error) {
    Parser parser(text);
    return parser.parse_document(error);
}

} // namespace spotify::json
