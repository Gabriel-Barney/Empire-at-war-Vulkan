// #109: the process-wide cache of compiled chunks (detail::load_chunk). A chunk's source is parsed once; every later
// load of the same source under the same name undumps the saved bytecode instead and then leaves the heap exactly as
// the parse would have left it, so nothing a script, the collector or a save image (vm_persist.cpp) can see differs:
//   * the prototypes: the dump keeps every field the parser sets (5.0.2 always writes the debug information), and
//     luaU_undump creates them in the parser's order (pre-order: a function, then its nested ones by index);
//   * the parser's garbage: open_func makes one constant table per function (fs->h: constant -> its index; a nil
//     constant keyed by the table itself) that is unreachable after the parse. It is rebuilt here by the same
//     insertions in constant order, so its node layout, byte count and serial are the parse's;
//   * the creation serials and the collector list: the parse links proto, its table, (nested functions...), the
//     closure; the undump links the protos then the closure, and the tables come after. The serials and the list
//     order are set back to the parse's;
//   * the strings: the same set (the dump holds every string the parse interns: constants, local and upvalue names,
//     the source). No collection runs during a load (f_parser checks before it starts), so the byte count after the
//     load is the parse's.
// The cache test (test_lua.cpp test_chunk_cache) compares the save images of a parsed and an undumped load.
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "vm_internal.hpp"

// Lua internals (the patched copies in the build dir: alamo_serial). Included last, as in vm_persist.cpp.
#include "lfunc.h"
#include "lgc.h"
#include "lobject.h"
#include "lstate.h"
#include "ltable.h"

namespace alamo::lua {

namespace {

struct Entry {
    std::string source;    // the parsed text (a hit compares it in full)
    std::string bytecode;  // lua_dump of the parsed main function
};

struct StringHash {
    using is_transparent = void;
    size_t operator()(std::string_view s) const noexcept { return std::hash<std::string_view>{}(s); }
};
struct StringEqual {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const noexcept { return a == b; }
};

struct Cache {
    std::shared_mutex m;
    std::unordered_map<std::string, std::vector<std::shared_ptr<const Entry>>, StringHash, StringEqual> by_name;  // chunk name -> its sources
    size_t bytes = 0;
};

// limit: guard compiled-chunk cache bytes, past it new chunks are parsed every time (same heap either way)
constexpr size_t kCacheCap = size_t{256} << 20;

Cache& cache() {
    static Cache c;
    return c;
}

std::atomic<bool> g_enabled{true};

struct Reader {
    std::string_view data;
};

const char* read_all(lua_State*, void* ud, size_t* size) {
    auto* r = static_cast<Reader*>(ud);
    if (r->data.empty()) {
        *size = 0;
        return nullptr;
    }
    *size = r->data.size();
    const char* p = r->data.data();
    r->data = {};
    return p;
}

int write_dump(lua_State*, const void* p, size_t size, void* ud) {
    static_cast<std::string*>(ud)->append(static_cast<const char*>(p), size);
    return 1;
}

std::shared_ptr<const Entry> find(std::string_view source, const char* chunk_name) {
    Cache& c = cache();
    std::shared_lock lock(c.m);
    auto it = c.by_name.find(std::string_view(chunk_name));
    if (it == c.by_name.end()) return nullptr;
    for (const std::shared_ptr<const Entry>& e : it->second)
        if (e->source.size() == source.size() && std::memcmp(e->source.data(), source.data(), source.size()) == 0) return e;
    return nullptr;
}

void insert(std::string_view source, const char* chunk_name, std::string bytecode) {
    Cache& c = cache();
    std::unique_lock lock(c.m);
    if (c.bytes + source.size() + bytecode.size() > kCacheCap) return;
    auto it = c.by_name.find(std::string_view(chunk_name));
    if (it == c.by_name.end()) it = c.by_name.emplace(std::string(chunk_name), std::vector<std::shared_ptr<const Entry>>{}).first;
    std::vector<std::shared_ptr<const Entry>>& list = it->second;
    for (const std::shared_ptr<const Entry>& e : list)
        if (e->source == source) return;  // another thread parsed it first (the same bytes)
    auto e = std::make_shared<Entry>();
    e->source.assign(source);
    e->bytecode = std::move(bytecode);
    c.bytes += e->source.size() + e->bytecode.size();
    list.push_back(std::move(e));
}

void preorder(Proto* p, std::vector<Proto*>& out) {
    out.push_back(p);
    for (int i = 0; i < p->sizep; ++i) preorder(p->p[i], out);
}

// After a binary load of a cached chunk (the closure on top of the stack): the parse's constant tables, serials and
// collector order (header comment). The load linked the n protos then the closure, with consecutive serials, at the
// head of the collector list (a collection can only run before it starts, so they are read from the list after it).
void restore_parse_state(lua_State* L) {
    global_State* g = G(L);
    Closure* cl = clvalue(L->top - 1);
    std::vector<Proto*> protos;
    preorder(cl->l.p, protos);
    const size_t n = protos.size();
    GCObject* head0 = g->rootgc;
    for (size_t i = 0; i <= n; ++i) head0 = head0->gch.next;
    const unsigned int serial0 = cl->l.alamo_serial - static_cast<unsigned int>(n + 1);
    std::vector<Table*> tables(n);
    for (size_t i = 0; i < n; ++i) tables[i] = luaH_new(L, 0, 0);
    for (size_t i = 0; i < n; ++i) {
        protos[i]->alamo_serial = serial0 + static_cast<unsigned int>(2 * i + 1);
        tables[i]->alamo_serial = serial0 + static_cast<unsigned int>(2 * i + 2);
    }
    cl->l.alamo_serial = serial0 + static_cast<unsigned int>(2 * n + 1);
    g->alamo_serial = cl->l.alamo_serial;
    for (size_t i = 0; i < n; ++i) {  // lcode.c addk, in constant order
        Proto* p = protos[i];
        for (int k = 0; k < p->sizek; ++k) {
            TObject key;
            if (ttisnil(&p->k[k])) {
                sethvalue(&key, tables[i]);  // lcode.c nil_constant
            } else {
                setobj(&key, &p->k[k]);
            }
            setnvalue(luaH_set(L, tables[i], &key), static_cast<lua_Number>(k));
        }
    }
    // the parse's list: closure, table n-1, proto n-1, ..., table 0, proto 0, then what was there before
    GCObject* next = head0;
    for (size_t i = 0; i < n; ++i) {
        protos[i]->next = next;
        tables[i]->next = valtogco(protos[i]);
        next = valtogco(tables[i]);
    }
    cl->l.next = next;
    g->rootgc = valtogco(cl);
}

}  // namespace

namespace detail {

int load_chunk(lua_State* L, std::string_view source, const char* chunk_name) {
    Reader r{source};
    // a binary chunk (lua_load's own test: LUA_SIGNATURE's first byte) or the cache off: lua_load as it is
    if (!g_enabled.load(std::memory_order_relaxed) || source.empty() || source[0] == '\033')
        return lua_load(L, read_all, &r, chunk_name);
    if (std::shared_ptr<const Entry> e = find(source, chunk_name)) {
        Reader b{e->bytecode};
        const int st = lua_load(L, read_all, &b, chunk_name);
        if (st == 0) restore_parse_state(L);
        return st;
    }
    const int st = lua_load(L, read_all, &r, chunk_name);
    if (st == 0) {
        std::string bytecode;
        if (lua_dump(L, write_dump, &bytecode) != 0 && !bytecode.empty()) insert(source, chunk_name, std::move(bytecode));
    }
    return st;
}

}  // namespace detail

bool LuaVm::set_chunk_cache_enabled(bool on) { return g_enabled.exchange(on); }

}  // namespace alamo::lua
