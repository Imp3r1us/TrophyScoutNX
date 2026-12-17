#pragma once

// A small JSON tree, enough to edit TrophyNX lists in place: objects keep their key order and numbers keep
// their text, so whatever TrophyScout doesn't touch is written back the same. No exceptions (the Switch build
// has none). Portable: the tests use it on a PC.
#include <string>
#include <utility>
#include <vector>

namespace json {

struct Value {
    enum Type { Null, Bool, Number, String, Array, Object };
    Type type = Null;
    bool b = false;
    std::string s;                                        // String's text, Number's literal
    std::vector<Value> items;                             // Array
    std::vector<std::pair<std::string, Value>> members;   // Object, in file order

    static Value str(const std::string& v);
    static Value num(const std::string& literal);
    static Value boolean(bool v);
    static Value object();
    static Value array();

    bool isObject() const { return type == Object; }
    bool isArray() const { return type == Array; }
    bool isString() const { return type == String; }

    const Value* get(const std::string& key) const;      // Object member, or nullptr
    Value* get(const std::string& key);
    Value& set(const std::string& key, const Value& v);   // replaces or appends
    bool erase(const std::string& key);
    std::string text(const std::string& key) const;       // a String member's text, else ""
};

bool parse(const std::string& in, Value& out, std::string& why);
// Two-space indentation; arrays of numbers and small objects stay on one line.
std::string write(const Value& v);

} // namespace json
