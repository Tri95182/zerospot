/*
 * SPDX-FileCopyrightText: 2026 ZeroTune contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace spotify::json {

// A small, dependency-free JSON DOM. It covers what the go-librespot API
// returns (objects, arrays, strings, numbers, booleans, null) and is tolerant:
// every accessor returns a neutral default instead of throwing, so a missing
// or renamed field degrades to an empty string / zero rather than a crash.
class Value {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    Value() = default;
    static Value make_bool(bool value);
    static Value make_number(double value);
    static Value make_string(std::string value);
    static Value make_array();
    static Value make_object();

    Type type() const { return type_; }
    bool is_null() const { return type_ == Type::Null; }
    bool is_object() const { return type_ == Type::Object; }
    bool is_array() const { return type_ == Type::Array; }
    bool is_string() const { return type_ == Type::String; }
    bool is_number() const { return type_ == Type::Number; }
    bool is_bool() const { return type_ == Type::Bool; }

    // Object access. Returns a shared null value when the key is absent.
    const Value& operator[](const std::string& key) const;
    bool has(const std::string& key) const;

    // Array access. Returns a shared null value when out of range.
    const Value& operator[](size_t index) const;
    size_t size() const;
    const std::vector<Value>& items() const;

    std::string str(const std::string& fallback = "") const;
    double num(double fallback = 0.0) const;
    int64_t i64(int64_t fallback = 0) const;
    int i32(int fallback = 0) const { return static_cast<int>(i64(fallback)); }
    bool boolean(bool fallback = false) const;

    // Builders (used for request bodies).
    Value& set(const std::string& key, Value value);
    Value& push(Value value);

    std::string dump() const;

private:
    void dump_into(std::string& out) const;

    Type type_{Type::Null};
    bool bool_{false};
    double number_{0.0};
    std::string string_;
    std::vector<Value> array_;
    std::vector<std::pair<std::string, Value>> object_;
};

// Parses text; on malformed input returns a Null value and fills error.
Value parse(const std::string& text, std::string* error = nullptr);

// Escapes a string for embedding inside JSON quotes.
std::string escape(const std::string& text);

} // namespace spotify::json
