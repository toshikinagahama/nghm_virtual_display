// Minimal JSON reader/writer, enough for the QVD control messages.
#pragma once
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace json {

struct Value {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<Value> arr;
    std::map<std::string, Value> obj;

    const Value& operator[](const std::string& k) const {
        static const Value kNull;
        auto it = obj.find(k);
        return it == obj.end() ? kNull : it->second;
    }
    double number(double def = 0) const { return type == Number ? num : def; }
    bool boolean(bool def = false) const { return type == Bool ? b : def; }
    std::string string(const std::string& def = "") const { return type == String ? str : def; }
};

class Parser {
public:
    explicit Parser(const std::string& s) : s_(s) {}
    bool parse(Value& out) {
        ws();
        if (!value(out)) return false;
        ws();
        return i_ == s_.size();
    }

private:
    const std::string& s_;
    size_t i_ = 0;

    void ws() { while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\n' || s_[i_] == '\r' || s_[i_] == '\t')) i_++; }
    bool lit(const char* w) {
        size_t n = strlen(w);
        if (s_.compare(i_, n, w) != 0) return false;
        i_ += n;
        return true;
    }
    bool value(Value& v) {
        if (i_ >= s_.size()) return false;
        char c = s_[i_];
        if (c == '{') return object(v);
        if (c == '[') return array(v);
        if (c == '"') { v.type = Value::String; return string(v.str); }
        if (lit("true")) { v.type = Value::Bool; v.b = true; return true; }
        if (lit("false")) { v.type = Value::Bool; v.b = false; return true; }
        if (lit("null")) { v.type = Value::Null; return true; }
        char* end = nullptr;
        v.num = strtod(s_.c_str() + i_, &end);
        if (end == s_.c_str() + i_) return false;
        i_ = end - s_.c_str();
        v.type = Value::Number;
        return true;
    }
    bool string(std::string& out) {
        i_++;  // opening quote
        while (i_ < s_.size()) {
            char c = s_[i_++];
            if (c == '"') return true;
            if (c != '\\') { out += c; continue; }
            if (i_ >= s_.size()) return false;
            char e = s_[i_++];
            switch (e) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': {
                    if (i_ + 4 > s_.size()) return false;
                    unsigned cp = std::stoul(s_.substr(i_, 4), nullptr, 16);
                    i_ += 4;
                    if (cp < 0x80) out += char(cp);
                    else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 0x3F)); }
                    else { out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F)); }
                    break;
                }
                default: out += e;
            }
        }
        return false;
    }
    bool array(Value& v) {
        v.type = Value::Array;
        i_++;
        ws();
        if (i_ < s_.size() && s_[i_] == ']') { i_++; return true; }
        while (true) {
            Value item;
            ws();
            if (!value(item)) return false;
            v.arr.push_back(std::move(item));
            ws();
            if (i_ >= s_.size()) return false;
            if (s_[i_] == ',') { i_++; continue; }
            if (s_[i_] == ']') { i_++; return true; }
            return false;
        }
    }
    bool object(Value& v) {
        v.type = Value::Object;
        i_++;
        ws();
        if (i_ < s_.size() && s_[i_] == '}') { i_++; return true; }
        while (true) {
            ws();
            if (i_ >= s_.size() || s_[i_] != '"') return false;
            std::string key;
            if (!string(key)) return false;
            ws();
            if (i_ >= s_.size() || s_[i_] != ':') return false;
            i_++;
            ws();
            Value item;
            if (!value(item)) return false;
            v.obj[key] = std::move(item);
            ws();
            if (i_ >= s_.size()) return false;
            if (s_[i_] == ',') { i_++; continue; }
            if (s_[i_] == '}') { i_++; return true; }
            return false;
        }
    }
};

inline bool parse(const std::string& s, Value& out) { return Parser(s).parse(out); }

}  // namespace json

// ---------------------------------------------------------------- writer

namespace json {

inline std::string escape(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
                else o += char(c);
        }
    }
    return o + "\"";
}

inline std::string write(const Value& v) {
    switch (v.type) {
        case Value::Null: return "null";
        case Value::Bool: return v.b ? "true" : "false";
        case Value::Number: {
            char b[32];
            if (v.num == double((long long)v.num) && std::abs(v.num) < 1e15) snprintf(b, sizeof(b), "%lld", (long long)v.num);
            else snprintf(b, sizeof(b), "%.6g", v.num);
            return b;
        }
        case Value::String: return escape(v.str);
        case Value::Array: {
            std::string o = "[";
            for (size_t i = 0; i < v.arr.size(); i++) o += (i ? "," : "") + write(v.arr[i]);
            return o + "]";
        }
        case Value::Object: {
            std::string o = "{";
            bool first = true;
            for (auto& [k, x] : v.obj) { o += (first ? "" : ",") + escape(k) + ":" + write(x); first = false; }
            return o + "}";
        }
    }
    return "null";
}

inline Value num(double d) { Value v; v.type = Value::Number; v.num = d; return v; }
inline Value str(const std::string& s) { Value v; v.type = Value::String; v.str = s; return v; }
inline Value flag(bool b) { Value v; v.type = Value::Bool; v.b = b; return v; }
inline Value object() { Value v; v.type = Value::Object; return v; }
inline Value array() { Value v; v.type = Value::Array; return v; }

}  // namespace json
