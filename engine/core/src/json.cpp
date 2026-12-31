// Ordered JSON values (json.hpp).
#include "alamo/core/json.hpp"
#include "alamo/core/utf8.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace alamo::json {

Json Json::boolean(bool v) {
    Json j;
    j.type_ = Type::Bool;
    j.b_ = v;
    return j;
}
Json Json::number(double v) {
    Json j;
    j.type_ = Type::Number;
    j.n_ = v;
    return j;
}
Json Json::string(std::string v) {
    Json j;
    j.type_ = Type::String;
    j.s_ = std::move(v);
    return j;
}
Json Json::array() {
    Json j;
    j.type_ = Type::Array;
    return j;
}
Json Json::object() {
    Json j;
    j.type_ = Type::Object;
    return j;
}

Json& Json::set(std::string key, Json v) {
    if (type_ != Type::Object) *this = object();
    for (auto& m : members_)
        if (m.first == key) {
            m.second = std::move(v);
            return m.second;
        }
    members_.emplace_back(std::move(key), std::move(v));
    return members_.back().second;
}

const Json* Json::find(std::string_view key) const {
    if (type_ != Type::Object) return nullptr;
    for (const auto& m : members_)
        if (m.first == key) return &m.second;
    return nullptr;
}

const Json* Json::at(std::string_view path) const {
    const Json* j = this;
    size_t i = 0;
    while (j && i <= path.size()) {
        const size_t e = std::min(path.find('.', i), path.size());
        j = j->find(path.substr(i, e - i));
        i = e + 1;
        if (e == path.size()) break;
    }
    return j;
}

Json& Json::push(Json v) {
    if (type_ != Type::Array) *this = array();
    items_.push_back(std::move(v));
    return items_.back();
}

namespace {

void write_string(std::string& out, const std::string& s) {
    out += '"';
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else {
                out += ch;
            }
        }
    }
    out += '"';
}

void write_number(std::string& out, double v) {
    if (!std::isfinite(v)) {
        out += "null";
        return;
    }
    char buf[40];
    if (v == std::floor(v) && std::fabs(v) < 9007199254740992.0) std::snprintf(buf, sizeof buf, "%.0f", v);
    else std::snprintf(buf, sizeof buf, "%.6g", v);
    out += buf;
}

class Parser {
public:
    explicit Parser(std::string_view t) : t_(t) {}
    bool parse(Json& out, std::string* err) {
        ws();
        if (!value(out, 0)) {
            if (err) *err = "JSON offset " + std::to_string(i_) + ": " + why_;
            return false;
        }
        ws();
        if (i_ != t_.size()) {
            if (err) *err = "JSON offset " + std::to_string(i_) + ": trailing text";
            return false;
        }
        return true;
    }

private:
    bool bad(const char* w) {
        why_ = w;
        return false;
    }
    void ws() {
        while (i_ < t_.size() && (t_[i_] == ' ' || t_[i_] == '\t' || t_[i_] == '\n' || t_[i_] == '\r')) ++i_;
    }
    bool lit(std::string_view w) {
        if (t_.substr(i_, w.size()) != w) return false;
        i_ += w.size();
        return true;
    }
    bool hex4(char32_t& cp) {
        if (i_ + 4 > t_.size()) return bad("short \\u escape");
        const char* end = t_.data() + i_ + 4;
        unsigned v = 0;
        if (std::from_chars(t_.data() + i_, end, v, 16).ptr != end) return bad("bad \\u escape");
        cp = v;
        i_ += 4;
        return true;
    }
    bool str(std::string& s) {
        if (i_ >= t_.size() || t_[i_] != '"') return bad("expected a string");
        ++i_;
        while (i_ < t_.size()) {
            const char c = t_[i_++];
            if (c == '"') return true;
            if (c != '\\') {
                s += c;
                continue;
            }
            if (i_ >= t_.size()) break;
            const char e = t_[i_++];
            switch (e) {
            case '"': s += '"'; break;
            case '\\': s += '\\'; break;
            case '/': s += '/'; break;
            case 'b': s += '\b'; break;
            case 'f': s += '\f'; break;
            case 'n': s += '\n'; break;
            case 'r': s += '\r'; break;
            case 't': s += '\t'; break;
            case 'u': {
                char32_t cp = 0;
                if (!hex4(cp)) return false;
                if (cp >= 0xD800 && cp < 0xDC00) {  // a code point above U+FFFF is two escapes
                    char32_t low = 0;
                    if (!lit("\\u") || !hex4(low) || low < 0xDC00 || low > 0xDFFF) return bad("bad surrogate pair");
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    return bad("bad surrogate pair");
                }
                append_utf8(s, cp);
                break;
            }
            default: return bad("bad escape");
            }
        }
        return bad("unterminated string");
    }
    bool value(Json& out, int depth) {
        if (depth > 64) return bad("nested too deep");
        if (i_ >= t_.size()) return bad("unexpected end");
        const char c = t_[i_];
        if (c == '{') {
            ++i_;
            out = Json::object();
            ws();
            if (i_ < t_.size() && t_[i_] == '}') {
                ++i_;
                return true;
            }
            for (;;) {
                ws();
                std::string key;
                if (!str(key)) return false;
                ws();
                if (i_ >= t_.size() || t_[i_] != ':') return bad("expected ':'");
                ++i_;
                ws();
                Json v;
                if (!value(v, depth + 1)) return false;
                out.set(std::move(key), std::move(v));
                ws();
                if (i_ < t_.size() && t_[i_] == ',') {
                    ++i_;
                    continue;
                }
                if (i_ < t_.size() && t_[i_] == '}') {
                    ++i_;
                    return true;
                }
                return bad("expected ',' or '}'");
            }
        }
        if (c == '[') {
            ++i_;
            out = Json::array();
            ws();
            if (i_ < t_.size() && t_[i_] == ']') {
                ++i_;
                return true;
            }
            for (;;) {
                ws();
                Json v;
                if (!value(v, depth + 1)) return false;
                out.push(std::move(v));
                ws();
                if (i_ < t_.size() && t_[i_] == ',') {
                    ++i_;
                    continue;
                }
                if (i_ < t_.size() && t_[i_] == ']') {
                    ++i_;
                    return true;
                }
                return bad("expected ',' or ']'");
            }
        }
        if (c == '"') {
            std::string s;
            if (!str(s)) return false;
            out = Json::string(std::move(s));
            return true;
        }
        if (lit("true")) {
            out = Json::boolean(true);
            return true;
        }
        if (lit("false")) {
            out = Json::boolean(false);
            return true;
        }
        if (lit("null")) {
            out = Json();
            return true;
        }
        const size_t start = i_;
        while (i_ < t_.size() && (std::isdigit(static_cast<unsigned char>(t_[i_])) || t_[i_] == '-' || t_[i_] == '+' || t_[i_] == '.' ||
                                  t_[i_] == 'e' || t_[i_] == 'E'))
            ++i_;
        if (i_ == start) return bad("unexpected character");
        const std::string num(t_.substr(start, i_ - start));
        char* end = nullptr;
        const double v = std::strtod(num.c_str(), &end);
        if (end != num.c_str() + num.size()) return bad("bad number");
        out = Json::number(v);
        return true;
    }

    std::string_view t_;
    size_t i_ = 0;
    std::string why_;
};

}  // namespace

void Json::write(std::string& out, int depth) const {
    const std::string pad(static_cast<size_t>(depth + 1) * 2, ' ');
    const std::string close(static_cast<size_t>(depth) * 2, ' ');
    switch (type_) {
    case Type::Null: out += "null"; break;
    case Type::Bool: out += b_ ? "true" : "false"; break;
    case Type::Number: write_number(out, n_); break;
    case Type::String: write_string(out, s_); break;
    case Type::Array: {
        if (items_.empty()) {
            out += "[]";
            break;
        }
        // Arrays of scalars stay on one line.
        bool flat = true;
        for (const Json& j : items_)
            if (j.type_ == Type::Array || j.type_ == Type::Object) flat = false;
        out += '[';
        for (size_t i = 0; i < items_.size(); ++i) {
            if (i) out += flat ? ", " : ",";
            if (!flat) out += "\n" + pad;
            items_[i].write(out, depth + 1);
        }
        if (!flat) out += "\n" + close;
        out += ']';
        break;
    }
    case Type::Object: {
        if (members_.empty()) {
            out += "{}";
            break;
        }
        out += '{';
        for (size_t i = 0; i < members_.size(); ++i) {
            if (i) out += ',';
            out += "\n" + pad;
            write_string(out, members_[i].first);
            out += ": ";
            members_[i].second.write(out, depth + 1);
        }
        out += "\n" + close + "}";
        break;
    }
    }
}

std::string Json::to_text() const {
    std::string out;
    write(out, 0);
    out += '\n';
    return out;
}

bool Json::parse(std::string_view text, Json& out, std::string* err) {
    out = Json();
    Parser p(text);
    return p.parse(out, err);
}

}  // namespace alamo::json
