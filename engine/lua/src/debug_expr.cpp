// Parses and evaluates the debugger's expressions (debug_expr.hpp) with the rules of Lua 5.0.2: llex.c, lparser.c, lvm.c.
#include "debug_expr.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <utility>

#include "vm_internal.hpp"

// Lua internals (the patched copies in the build dir). Included last, as in vm_persist.cpp.
#include "ldebug.h"
#include "lfunc.h"
#include "lobject.h"
#include "lstate.h"
#include "ltable.h"
#include "ltm.h"

namespace alamo::lua::debug {

namespace {

// limit: guard the C++ stack of the parser and the evaluator (Lua's own parser stops at 200 levels too)
constexpr int kMaxDepth = 200;
// limit: guard an endless chain of __index tables. lvm.c reads the first table, then up to MAXTAGLOOP + 1 more
constexpr int kMaxIndexChain = 102;

constexpr const char* kOnlyReads = "; the debugger only reads values";

[[noreturn]] void fail(const std::string& message) { throw std::runtime_error(message); }

std::string quote(std::string_view text) { return "`" + std::string(text) + "'"; }

const char* type_name(int type) { return luaT_typenames[type]; }

// The interned string with this text, or null. A string that is not interned is no key of any table.
TString* find_string(lua_State* L, std::string_view text) {
    auto h = static_cast<lu_hash>(text.size());  // as luaS_newlstr hashes
    const size_t step = (text.size() >> 5) + 1;
    for (size_t i = text.size(); i >= step; i -= step) h ^= (h << 5) + (h >> 2) + static_cast<unsigned char>(text[i - 1]);
    const stringtable& strings = G(L)->strt;
    for (GCObject* o = strings.hash[h & static_cast<lu_hash>(strings.size - 1)]; o; o = o->gch.next) {
        TString* s = gcotots(o);
        if (s->tsv.hash == h && std::string_view(getstr(s), s->tsv.len) == text) return s;
    }
    return nullptr;
}

const TObject* metamethod(lua_State* L, const Value& v, TMS event) {
    // Not fasttm: it notes a missing metamethod in the metatable's flags, which a save contains.
    return v.object ? luaT_gettmbyobj(L, v.object, event) : &luaO_nilobject;
}

[[noreturn]] void refuse_metamethod(lua_State* L, std::string_view text, TMS event) {
    fail(quote(text) + " would call the metamethod " + getstr(G(L)->tmname[event]) + kOnlyReads);
}

[[noreturn]] void type_error(const char* action, const std::string& what, int type) {
    fail(std::string("attempt to ") + action + " " + what + " (a " + type_name(type) + " value)");
}

// luaV_gettable. `text` is the whole expression, `owner` what it indexes; `key` null = a string that is no key.
const TObject* get_field(lua_State* L, const TObject* t, const TObject* key, std::string_view text, std::string_view owner) {
    for (int i = 0; i < kMaxIndexChain; ++i) {
        const TObject* index = luaT_gettmbyobj(L, t, TM_INDEX);
        if (ttistable(t)) {
            const TObject* v = key ? luaH_get(hvalue(t), key) : &luaO_nilobject;
            if (!ttisnil(v) || ttisnil(index)) return v;
        } else if (ttisnil(index)) {
            type_error("index", i == 0 ? quote(owner) : "the __index of " + quote(owner), ttype(t));
        }
        if (iscfunction(index) && ttisuserdata(t)) fail("cannot read " + quote(text) + ": it is an engine call" + kOnlyReads);
        if (ttisfunction(index)) refuse_metamethod(L, text, TM_INDEX);
        t = index;
    }
    fail("loop in the __index tables of " + quote(owner));
}

const detail::Ud* engine_userdata(const Value& v) {
    if (v.type() != LUA_TUSERDATA || uvalue(v.object)->uv.len != sizeof(detail::Ud)) return nullptr;
    return reinterpret_cast<const detail::Ud*>(uvalue(v.object) + 1);
}

std::optional<double> to_number(const Value& v) {
    double n = 0;
    if (v.type() == LUA_TNUMBER) return v.number();
    if (v.type() == LUA_TSTRING && luaO_str2d(v.string().data(), &n)) return n;  // both kinds of string end in a 0
    return std::nullopt;
}

std::optional<std::string> to_string(const Value& v) {
    if (v.type() == LUA_TSTRING) return std::string(v.string());
    if (v.type() != LUA_TNUMBER) return std::nullopt;
    return number_text(v.number());
}

}  // namespace

int current_pc(const CallInfo& call) {
    return pcRel((call.state & CI_HASFRAME) ? *call.u.l.pc : call.u.l.savedpc, ci_func(&call)->l.p);
}

std::string number_text(double v) {
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.14g", v);  // LUA_NUMBER_FMT
    return buf;
}

int Value::type() const {
    if (object) return ttype(object);
    constexpr int kTypes[] = {LUA_TNIL, LUA_TBOOLEAN, LUA_TNUMBER, LUA_TSTRING};
    return kTypes[computed.index()];
}

bool Value::truthy() const {
    if (object) return !l_isfalse(object);
    const bool* b = std::get_if<bool>(&computed);
    return b ? *b : computed.index() != 0;
}

double Value::number() const { return object ? nvalue(object) : std::get<double>(computed); }

std::string_view Value::string() const {
    if (object) return {svalue(object), tsvalue(object)->tsv.len};
    return std::get<std::string>(computed);
}

void Value::store(TObject& out) const {
    if (object) setobj(&out, object)
    else if (type() == LUA_TBOOLEAN) setbvalue(&out, truthy() ? 1 : 0)
    else if (type() == LUA_TNUMBER) setnvalue(&out, number())
    else setnilvalue(&out);
}

const TObject* Names::find(std::string_view name) const {
    const TObject* globals = gt(L);
    const CallInfo& call = L->base_ci[ci];
    if (ci > 0 && !ci_func(&call)->c.isC) {
        const LClosure& function = ci_func(&call)->l;
        const Proto* p = function.p;
        const int pc = current_pc(call);
        const TObject* found = nullptr;
        for (int n = 1; const char* local = luaF_getlocalname(p, n, pc); ++n)
            if (name == local) found = &call.base[n - 1];  // the last one hides the others
        if (found) return found;
        for (int i = 0; i < std::min<int>(p->sizeupvalues, function.nupvalues); ++i)  // no names in stripped bytecode
            if (name == getstr(p->upvalues[i])) return function.upvals[i]->v;
        globals = &function.g;
    }
    TObject key;
    TString* s = find_string(L, name);
    if (s) setsvalue(&key, s);
    return get_field(L, globals, s ? &key : nullptr, name, name);
}

// ---- parser ----

struct Expression::BinaryOperator {
    std::string_view text;
    Op op;
    int left, right;  // priorities (lparser.c)
};

class Expression::Parser {
public:
    explicit Parser(Expression& out) : out_(out), src_(out.source_) {}

    void parse() {
        next();
        if (token_.kind == Kind::End) fail("the expression is empty");
        out_.root_ = expression(0);
        if (token_.kind != Kind::End) unexpected();
    }

private:
    enum class Kind { End, Name, Number, String, Symbol };  // Symbol: operators, punctuation and reserved words
    struct Token {
        Kind kind = Kind::End;
        size_t begin = 0;
        std::string text = {};
        double number = 0;
    };
    static constexpr int kUnaryPriority = 8;

    // ---- tokens ----
    char at(size_t i) const { return i < src_.size() ? src_[i] : '\0'; }
    bool looking_at(std::string_view s) const { return src_.substr(at_).starts_with(s); }
    bool digit() const { return std::isdigit(static_cast<unsigned char>(at(at_))) != 0; }
    bool name_char() const { return std::isalnum(static_cast<unsigned char>(at(at_))) != 0 || at(at_) == '_'; }
    bool symbol(std::string_view s) const { return token_.kind == Kind::Symbol && token_.text == s; }

    void next() {
        end_ = at_;
        for (;;) {
            while (at_ < src_.size() && std::isspace(static_cast<unsigned char>(src_[at_]))) ++at_;
            if (!looking_at("--")) break;
            at_ += 2;
            if (looking_at("[[")) long_string();
            else at_ = std::min(src_.find('\n', at_), src_.size());
        }
        token_ = {Kind::End, at_};
        if (at_ == src_.size()) return;
        const char c = src_[at_];
        if (digit() || (c == '.' && std::isdigit(static_cast<unsigned char>(at(at_ + 1))))) {
            token_.kind = Kind::Number;
            token_.number = number();
        } else if (name_char()) {
            while (name_char()) ++at_;
            token_.text = src_.substr(token_.begin, at_ - token_.begin);
            token_.kind = reserved(token_.text) ? Kind::Symbol : Kind::Name;
        } else if (c == '"' || c == '\'') {
            token_.kind = Kind::String;
            token_.text = short_string();
        } else if (looking_at("[[")) {
            token_.kind = Kind::String;
            token_.text = long_string();
        } else {
            token_.kind = Kind::Symbol;
            token_.text = src_.substr(at_, symbol_size());
            at_ += token_.text.size();
        }
    }

    static bool reserved(std::string_view s) {
        static constexpr std::string_view kWords[] = {
            "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "if", "in",
            "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while"};
        return std::ranges::find(kWords, s) != std::end(kWords);
    }

    size_t symbol_size() const {
        // `//' and `!=' are not Lua 5.0; they are read whole so that the message can name them.
        for (const std::string_view s : {"...", "..", "==", "~=", "<=", ">=", "//", "!="})
            if (looking_at(s)) return s.size();
        size_t n = 1;
        if (static_cast<unsigned char>(src_[at_]) >= 0x80)  // not half a UTF-8 character
            while (static_cast<unsigned char>(at(at_ + n)) >= 0x80) ++n;
        return n;
    }

    double number() {
        const size_t begin = at_;
        while (digit()) ++at_;
        if (at(at_) == '.') ++at_;
        const bool two_dots = at(at_) == '.';  // 1..x
        while (digit()) ++at_;
        if (at(at_) == 'e' || at(at_) == 'E') {
            ++at_;
            if (at(at_) == '+' || at(at_) == '-') ++at_;
            while (digit()) ++at_;
        }
        const std::string text(src_.substr(begin, at_ - begin));
        double value = 0;
        if (two_dots) fail("malformed number near " + quote(text + ".") + " (put a space before ..)");
        if (!luaO_str2d(text.c_str(), &value)) fail("malformed number " + quote(text));
        return value;
    }

    std::string short_string() {
        const char quote_mark = src_[at_++];
        std::string out;
        for (;;) {
            if (at_ >= src_.size() || src_[at_] == '\n') fail("unfinished string");
            const char c = src_[at_++];
            if (c == quote_mark) return out;
            if (c != '\\') {
                out += c;
            } else if (digit()) {
                int code = 0;
                for (int i = 0; i < 3 && digit(); ++i) code = 10 * code + (src_[at_++] - '0');
                if (code > 255) fail("escape sequence too large in a string");
                out += static_cast<char>(code);
            } else if (at_ < src_.size()) {
                constexpr std::string_view kLetters = "abfnrtv", kCodes = "\a\b\f\n\r\t\v";
                const char escaped = src_[at_++];
                const size_t i = kLetters.find(escaped);
                out += i == std::string_view::npos ? escaped : kCodes[i];
            }
        }
    }

    // [[text]], in which brackets nest.
    std::string long_string() {
        at_ += 2;
        if (at(at_) == '\n') ++at_;
        const size_t begin = at_;
        for (int open = 1; at_ < src_.size();) {
            const bool opens = looking_at("[["), closes = looking_at("]]");
            at_ += opens || closes ? 2u : 1u;
            open += opens - closes;
            if (open == 0) return std::string(src_.substr(begin, at_ - 2 - begin));
        }
        fail("unfinished long string or comment");
    }

    // ---- messages ----
    [[noreturn]] void unexpected() const {
        static constexpr std::pair<std::string_view, std::string_view> kExplained[] = {
            {"=", "`=' would assign a variable; the debugger only reads values (use == to compare)"},
            {"{", "a table constructor would create a table; the debugger only reads values"},
            {"function", "a function literal would create a function; the debugger only reads values"},
            {"...", "`...' is not a value in Lua 5.0; the extra arguments are in the table `arg'"},
            {"%", "Lua 5.0 has no % operator"},
            {"#", "Lua 5.0 has no # operator"},
            {"//", "Lua 5.0 has no // operator"},
            {"!=", "Lua has no != operator (use ~=)"},
        };
        static constexpr std::string_view kStatements[] = {"break", "do",     "for",    "if",
                                                           "local", "repeat", "return", "while"};
        if (token_.kind == Kind::End) fail("the expression is incomplete");
        const std::string text = quote(src_.substr(token_.begin, at_ - token_.begin));
        if (token_.kind == Kind::Symbol) {
            for (const auto& [name, message] : kExplained)
                if (token_.text == name) fail(std::string(message));
            if (std::ranges::find(kStatements, token_.text) != std::end(kStatements))
                fail(text + " begins a statement; the debugger only evaluates expressions");
        }
        fail("unexpected " + text);
    }

    [[noreturn]] void refuse_call(size_t begin) const {
        fail(quote(std::string(src_.substr(begin, end_ - begin)) + "(...)") + " would call a function" + kOnlyReads);
    }

    void expect(std::string_view s) {
        if (!symbol(s)) unexpected();
        next();
    }

    // ---- tree ----
    // Its text runs from `begin` to the last token taken.
    int add(Op op, size_t begin, int left, int right = -1, Value value = {}) {
        int depth = 1;  // a long chain a.b.c... nests without recursion in the parser
        for (const int child : {left, right})
            if (child >= 0) depth = std::max(depth, out_.nodes_[static_cast<size_t>(child)].depth + 1);
        if (depth > kMaxDepth) too_deep();
        out_.nodes_.push_back({op, left, right, begin, end_, depth, std::move(value)});
        return static_cast<int>(out_.nodes_.size()) - 1;
    }

    [[noreturn]] static void too_deep() { fail("the expression is nested too deeply"); }

    int constant(Value value) {
        const size_t begin = token_.begin;
        next();
        return add(Op::Constant, begin, -1, -1, std::move(value));
    }

    const BinaryOperator* binary_operator() const {
        static constexpr BinaryOperator kOperators[] = {
            {"or", Op::Or, 1, 1},           {"and", Op::And, 2, 2},           {"==", Op::Equal, 3, 3},
            {"~=", Op::NotEqual, 3, 3},     {"<", Op::Less, 3, 3},            {"<=", Op::LessEqual, 3, 3},
            {">", Op::Greater, 3, 3},       {">=", Op::GreaterEqual, 3, 3},   {"..", Op::Concat, 5, 4},
            {"+", Op::Add, 6, 6},           {"-", Op::Subtract, 6, 6},        {"*", Op::Multiply, 7, 7},
            {"/", Op::Divide, 7, 7},
        };
        if (token_.kind != Kind::Symbol) return nullptr;
        // lvm.c calls it for numbers too. Only the optional math library sets it.
        if (token_.text == "^") fail(std::string("`^' would call the global function __pow") + kOnlyReads);
        const auto* found = std::ranges::find(kOperators, token_.text, &BinaryOperator::text);
        return found == std::end(kOperators) ? nullptr : found;
    }

    // Operators that bind tighter than `limit`.
    int expression(int limit) {
        if (++depth_ > kMaxDepth) too_deep();
        const size_t begin = token_.begin;
        int left;
        if (symbol("not")) {
            next();
            left = expression(kUnaryPriority);
            left = add(Op::Not, begin, left);
        } else if (symbol("-")) {
            next();
            left = expression(kUnaryPriority);
            Node& operand = out_.nodes_[static_cast<size_t>(left)];
            double* number = operand.op == Op::Constant ? std::get_if<double>(&operand.value.computed) : nullptr;
            if (number) {
                *number = *number == 0 ? 0 : -*number;  // Lua's compiler folds it, and finds 0 for -0 in its constants
                operand.begin = begin;
                operand.end = end_;
            } else {
                left = add(Op::Negate, begin, left);
            }
        } else {
            left = simple();
        }
        for (const BinaryOperator* op = binary_operator(); op && op->left > limit; op = binary_operator()) {
            next();
            const int right = expression(op->right);
            left = add(op->op, begin, left, right);
        }
        --depth_;
        return left;
    }

    int simple() {
        if (token_.kind == Kind::Number) return constant({nullptr, token_.number});
        if (token_.kind == Kind::String) return constant({nullptr, token_.text});
        if (symbol("nil")) return constant({});
        if (symbol("true") || symbol("false")) return constant({nullptr, token_.text == "true"});
        return prefixed();
    }

    int prefixed() {
        const size_t begin = token_.begin;
        int node;
        if (token_.kind == Kind::Name) {
            Value name{nullptr, token_.text};
            next();
            node = add(Op::Name, begin, -1, -1, std::move(name));
        } else {
            expect("(");
            node = expression(0);
            expect(")");
        }
        for (;;) {
            if (symbol(".")) {
                next();
                if (token_.kind != Kind::Name) fail("expected a field name after `.'");
                const int key = constant({nullptr, token_.text});
                node = add(Op::Index, begin, node, key);
            } else if (symbol("[")) {
                next();
                const int key = expression(0);
                expect("]");
                node = add(Op::Index, begin, node, key);
            } else if (symbol(":")) {
                next();
                if (token_.kind != Kind::Name) unexpected();
                next();
                refuse_call(begin);
            } else if (symbol("(") || symbol("{") || token_.kind == Kind::String) {
                refuse_call(begin);
            } else {
                return node;
            }
        }
    }

    Expression& out_;
    std::string_view src_;
    size_t at_ = 0;   // after token_
    size_t end_ = 0;  // of the token before it
    Token token_;
    int depth_ = 0;
};

Expression::Expression(std::string source) : source_(std::move(source)) { Parser(*this).parse(); }

// ---- evaluation ----

class Expression::Evaluator {
public:
    Evaluator(const Expression& e, const Names& names) : e_(e), names_(names), L_(names.L) {}

    Value run(int index) const {
        const Node& n = node(index);
        switch (n.op) {
        case Op::Constant: return n.value;
        case Op::Name: return {names_.find(n.value.string())};
        case Op::And:
        case Op::Or: {
            Value a = run(n.left);
            return a.truthy() == (n.op == Op::Or) ? a : run(n.right);
        }
        case Op::Not: return {nullptr, !run(n.left).truthy()};
        case Op::Negate: return {nullptr, negate(n, run(n.left))};
        default: break;
        }
        const Value a = run(n.left);
        const Value b = run(n.right);
        switch (n.op) {
        case Op::Index: return {index_value(n, a, b)};
        case Op::Concat: return {nullptr, concat(n, a, b)};
        case Op::Equal: return {nullptr, equal(n, a, b)};
        case Op::NotEqual: return {nullptr, !equal(n, a, b)};
        case Op::Less: return {nullptr, less(n, a, b)};
        case Op::LessEqual: return {nullptr, less_equal(n, a, b)};
        case Op::Greater: return {nullptr, less(n, b, a)};
        case Op::GreaterEqual: return {nullptr, less_equal(n, b, a)};
        default: return {nullptr, arithmetic(n, a, b)};
        }
    }

private:
    const Node& node(int index) const { return e_.nodes_[static_cast<size_t>(index)]; }
    std::string_view text(const Node& n) const { return std::string_view(e_.source_).substr(n.begin, n.end - n.begin); }
    std::string_view text(int index) const { return text(node(index)); }

    // The metamethod of the first operand that has one, for arithmetic and `..'.
    void refuse_if_called(const Node& n, const Value& a, const Value& b, TMS event) const {
        const TObject* f = metamethod(L_, a, event);
        if (ttisnil(f)) f = metamethod(L_, b, event);
        if (ttisfunction(f)) refuse_metamethod(L_, text(n), event);
    }

    // Comparisons only use a metamethod both operands share.
    void refuse_if_shared(const Node& n, const Value& a, const Value& b, TMS event) const {
        const TObject* f = metamethod(L_, a, event);
        if (!ttisnil(f) && luaO_rawequalObj(f, metamethod(L_, b, event))) refuse_metamethod(L_, text(n), event);
    }

    double negate(const Node& n, const Value& a) const {
        if (const auto x = to_number(a)) return -*x;
        refuse_if_called(n, a, {}, TM_UNM);
        type_error("perform arithmetic on", quote(text(n.left)), a.type());
    }

    double arithmetic(const Node& n, const Value& a, const Value& b) const {
        const auto x = to_number(a), y = to_number(b);
        if (!x || !y) {
            refuse_if_called(n, a, b,
                             n.op == Op::Add        ? TM_ADD
                             : n.op == Op::Subtract ? TM_SUB
                             : n.op == Op::Multiply ? TM_MUL
                                                    : TM_DIV);
            type_error("perform arithmetic on", quote(text(x ? n.right : n.left)), (x ? b : a).type());
        }
        switch (n.op) {
        case Op::Add: return *x + *y;
        case Op::Subtract: return *x - *y;
        case Op::Multiply: return *x * *y;
        default: return *x / *y;
        }
    }

    std::string concat(const Node& n, const Value& a, const Value& b) const {
        const auto x = to_string(a), y = to_string(b);
        if (x && y) return *x + *y;
        refuse_if_called(n, a, b, TM_CONCAT);
        type_error("concatenate", quote(text(x ? n.right : n.left)), (x ? b : a).type());
    }

    bool equal(const Node& n, const Value& a, const Value& b) const {
        if (a.type() != b.type()) return false;
        switch (a.type()) {
        case LUA_TNIL: return true;
        case LUA_TBOOLEAN: return a.truthy() == b.truthy();
        case LUA_TNUMBER: return a.number() == b.number();
        case LUA_TSTRING: return a.string() == b.string();
        default: break;
        }
        if (luaO_rawequalObj(a.object, b.object)) return true;
        if (const auto *x = engine_userdata(a), *y = engine_userdata(b); x && y) return detail::same_userdata(*x, *y);
        refuse_if_shared(n, a, b, TM_EQ);
        return false;
    }

    // Strings compare by bytes, as strcoll does in the "C" locale, which the engine never changes.
    bool less(const Node& n, const Value& a, const Value& b) const {
        if (a.type() == b.type()) {
            if (a.type() == LUA_TNUMBER) return a.number() < b.number();
            if (a.type() == LUA_TSTRING) return a.string() < b.string();
            refuse_if_shared(n, a, b, TM_LT);
        }
        order_error(n, a, b);
    }

    bool less_equal(const Node& n, const Value& a, const Value& b) const {
        if (a.type() == b.type()) {
            if (a.type() == LUA_TNUMBER) return a.number() <= b.number();
            if (a.type() == LUA_TSTRING) return a.string() <= b.string();
            refuse_if_shared(n, a, b, TM_LE);
            refuse_if_shared(n, b, a, TM_LT);  // a <= b as not (b < a)
        }
        order_error(n, a, b);
    }

    [[noreturn]] void order_error(const Node& n, const Value& a, const Value& b) const {
        const std::string x = type_name(a.type()), y = type_name(b.type());
        fail("attempt to compare " + (x == y ? "two " + x + " values" : x + " with " + y) + " in " + quote(text(n)));
    }

    const TObject* index_value(const Node& n, const Value& t, const Value& k) const {
        if (!t.object) type_error("index", quote(text(n.left)), t.type());
        TObject key;
        TString* s = nullptr;
        if (k.object || k.type() != LUA_TSTRING) k.store(key);
        else if ((s = find_string(L_, k.string()))) setsvalue(&key, s)
        else return get_field(L_, t.object, nullptr, text(n), text(n.left));
        return get_field(L_, t.object, &key, text(n), text(n.left));
    }

    const Expression& e_;
    const Names& names_;
    lua_State* L_;
};

Value Expression::evaluate(const Names& names) const { return Evaluator(*this, names).run(root_); }

}  // namespace alamo::lua::debug
