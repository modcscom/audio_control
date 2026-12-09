// ---------------------------------------------------------------------------
//  json.h - 轻量 JSON 解析 / 序列化（无第三方依赖，支持 UTF-8 与 \uXXXX）
// ---------------------------------------------------------------------------
#pragma once

#include <string>
#include <vector>
#include <map>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>

namespace tj {

enum class Type { Null, Bool, Number, String, Array, Object };

class Value {
public:
    Type type = Type::Null;

    bool          b   = false;
    double        num = 0.0;
    std::string   str;
    std::vector<Value>        arr;
    std::map<std::string, Value> obj;

    Value() = default;
    Value(bool v) : type(Type::Bool), b(v) {}
    Value(double v) : type(Type::Number), num(v) {}
    Value(int v) : type(Type::Number), num(static_cast<double>(v)) {}
    Value(const char* v) : type(Type::String), str(v ? v : "") {}
    Value(const std::string& v) : type(Type::String), str(v) {}

    static Value Object() { Value v; v.type = Type::Object; return v; }
    static Value Array()  { Value v; v.type = Type::Array;  return v; }

    bool IsNull()   const { return type == Type::Null; }
    bool IsObject() const { return type == Type::Object; }
    bool IsArray()  const { return type == Type::Array; }

    bool Has(const std::string& k) const {
        return type == Type::Object && obj.find(k) != obj.end();
    }

    const Value& operator[](const std::string& k) const {
        static const Value empty;
        if (type != Type::Object) return empty;
        auto it = obj.find(k);
        return it == obj.end() ? empty : it->second;
    }

    Value& operator[](const std::string& k) {
        if (type != Type::Object) { type = Type::Object; obj.clear(); }
        return obj[k];
    }

    void Set(const std::string& k, const Value& v) { (*this)[k] = v; }

    std::string AsString(const std::string& def = std::string()) const {
        if (type == Type::String) return str;
        if (type == Type::Number) { char buf[64]; std::snprintf(buf, sizeof(buf), "%g", num); return buf; }
        if (type == Type::Bool) return b ? "true" : "false";
        return def;
    }

    double AsNumber(double def = 0.0) const {
        if (type == Type::Number) return num;
        if (type == Type::String) { char* end = nullptr; double v = std::strtod(str.c_str(), &end); return (end && end != str.c_str()) ? v : def; }
        if (type == Type::Bool) return b ? 1.0 : 0.0;
        return def;
    }

    int AsInt(int def = 0) const { return static_cast<int>(std::lround(AsNumber(def))); }

    bool AsBool(bool def = false) const {
        if (type == Type::Bool) return b;
        if (type == Type::Number) return num != 0.0;
        if (type == Type::String) return str == "true" || str == "1" || str == "yes";
        return def;
    }

    // ---- 序列化 ----
    std::string Dump() const {
        std::string out;
        DumpTo(out);
        return out;
    }

    void DumpTo(std::string& out) const {
        switch (type) {
        case Type::Null:   out += "null"; break;
        case Type::Bool:   out += (b ? "true" : "false"); break;
        case Type::Number: out += FormatNumber(num); break;
        case Type::String: EscapeString(out, str); break;
        case Type::Array: {
            out += '[';
            for (size_t i = 0; i < arr.size(); ++i) {
                if (i) out += ',';
                arr[i].DumpTo(out);
            }
            out += ']';
            break;
        }
        case Type::Object: {
            out += '{';
            bool first = true;
            for (const auto& kv : obj) {
                if (!first) out += ',';
                first = false;
                EscapeString(out, kv.first);
                out += ':';
                kv.second.DumpTo(out);
            }
            out += '}';
            break;
        }
        }
    }

    // ---- 解析 ----
    static bool Parse(const std::string& text, Value& out, std::string* err = nullptr) {
        Parser p{ text, 0 };
        p.SkipWs();
        if (!p.ParseValue(out)) {
            if (err) *err = p.err.empty() ? "invalid json" : p.err;
            return false;
        }
        p.SkipWs();
        return true;
    }

private:
    static std::string FormatNumber(double v) {
        if (std::fabs(v - std::floor(v)) < 1e-9 && std::fabs(v) < 1e15) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(std::llround(v)));
            return buf;
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.10g", v);
        return buf;
    }

    static void EscapeString(std::string& out, const std::string& s) {
        out += '"';
        for (unsigned char c : s) {
            switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
            }
        }
        out += '"';
    }

    static void AppendUtf8(std::string& out, unsigned int cp) {
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }

    struct Parser {
        const std::string& s;
        size_t i;
        std::string err;

        void SkipWs() {
            while (i < s.size()) {
                char c = s[i];
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++i;
                else break;
            }
        }

        bool Fail(const char* m) { if (err.empty()) err = m; return false; }

        bool ParseValue(Value& v) {
            if (i >= s.size()) return Fail("unexpected end");
            char c = s[i];
            switch (c) {
            case '{': return ParseObject(v);
            case '[': return ParseArray(v);
            case '"': { v.type = Type::String; return ParseString(v.str); }
            case 't': if (s.compare(i, 4, "true") == 0)  { i += 4; v.type = Type::Bool; v.b = true;  return true; } return Fail("bad token");
            case 'f': if (s.compare(i, 5, "false") == 0) { i += 5; v.type = Type::Bool; v.b = false; return true; } return Fail("bad token");
            case 'n': if (s.compare(i, 4, "null") == 0)  { i += 4; v.type = Type::Null; return true; } return Fail("bad token");
            default:  return ParseNumber(v);
            }
        }

        bool ParseObject(Value& v) {
            v.type = Type::Object;
            v.obj.clear();
            ++i; // {
            SkipWs();
            if (i < s.size() && s[i] == '}') { ++i; return true; }
            while (i < s.size()) {
                SkipWs();
                if (i >= s.size() || s[i] != '"') return Fail("expected key");
                std::string key;
                if (!ParseString(key)) return false;
                SkipWs();
                if (i >= s.size() || s[i] != ':') return Fail("expected ':'");
                ++i;
                SkipWs();
                Value item;
                if (!ParseValue(item)) return false;
                v.obj[key] = item;
                SkipWs();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == '}') { ++i; return true; }
                return Fail("expected ',' or '}'");
            }
            return Fail("unterminated object");
        }

        bool ParseArray(Value& v) {
            v.type = Type::Array;
            v.arr.clear();
            ++i; // [
            SkipWs();
            if (i < s.size() && s[i] == ']') { ++i; return true; }
            while (i < s.size()) {
                SkipWs();
                Value item;
                if (!ParseValue(item)) return false;
                v.arr.push_back(item);
                SkipWs();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') { ++i; return true; }
                return Fail("expected ',' or ']'");
            }
            return Fail("unterminated array");
        }

        bool ParseHex4(unsigned int& cp) {
            if (i + 4 > s.size()) return false;
            unsigned int v = 0;
            for (int k = 0; k < 4; ++k) {
                char c = s[i + k];
                v <<= 4;
                if (c >= '0' && c <= '9') v |= static_cast<unsigned int>(c - '0');
                else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned int>(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned int>(c - 'A' + 10);
                else return false;
            }
            i += 4;
            cp = v;
            return true;
        }

        bool ParseString(std::string& out) {
            out.clear();
            if (i >= s.size() || s[i] != '"') return Fail("expected quote");
            ++i;
            while (i < s.size()) {
                unsigned char c = static_cast<unsigned char>(s[i]);
                if (c == '"') { ++i; return true; }
                if (c == '\\') {
                    ++i;
                    if (i >= s.size()) return Fail("bad escape");
                    char e = s[i++];
                    switch (e) {
                    case '"':  out += '"';  break;
                    case '\\': out += '\\'; break;
                    case '/':  out += '/';  break;
                    case 'b':  out += '\b'; break;
                    case 'f':  out += '\f'; break;
                    case 'n':  out += '\n'; break;
                    case 'r':  out += '\r'; break;
                    case 't':  out += '\t'; break;
                    case 'u': {
                        unsigned int cp = 0;
                        if (!ParseHex4(cp)) return Fail("bad \\u escape");
                        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                            i += 2;
                            unsigned int lo = 0;
                            if (!ParseHex4(lo)) return Fail("bad surrogate");
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        }
                        AppendUtf8(out, cp);
                        break;
                    }
                    default: return Fail("unknown escape");
                    }
                    continue;
                }
                out += static_cast<char>(c);
                ++i;
            }
            return Fail("unterminated string");
        }

        bool ParseNumber(Value& v) {
            size_t start = i;
            if (i < s.size() && (s[i] == '-' || s[i] == '+')) ++i;
            bool digits = false;
            while (i < s.size() && ((s[i] >= '0' && s[i] <= '9') || s[i] == '.' || s[i] == 'e' || s[i] == 'E' || s[i] == '-' || s[i] == '+')) {
                if (s[i] >= '0' && s[i] <= '9') digits = true;
                ++i;
            }
            if (!digits) return Fail("invalid number");
            v.type = Type::Number;
            v.num = std::strtod(s.substr(start, i - start).c_str(), nullptr);
            return true;
        }
    };
};

} // namespace tj
