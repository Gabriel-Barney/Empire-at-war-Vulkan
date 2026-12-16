// The allocation sizes of Lua 5.0.2's collectable objects (vm_persist.cpp). Include after the patched Lua internals
// (lobject.h, lstate.h), which define the types.
#pragma once
#include <cstdint>

namespace alamo::lua::detail {

// ltable.c / lfunc.c size formulas (sizeCclosure / sizeLclosure live in lfunc.c).
inline uint64_t table_bytes(int lsizenode, int64_t sizearray) {
    return sizeof(::Table) + (lsizenode > 0 ? (uint64_t{1} << lsizenode) * sizeof(::Node) : 0u) +
           static_cast<uint64_t>(sizearray) * sizeof(::TObject);
}
inline uint64_t cclosure_bytes(int n) {
    return static_cast<uint64_t>(static_cast<int64_t>(sizeof(::CClosure)) + static_cast<int64_t>(sizeof(::TObject)) * (n - 1));
}
inline uint64_t lclosure_bytes(int n) {
    return static_cast<uint64_t>(static_cast<int64_t>(sizeof(::LClosure)) + static_cast<int64_t>(sizeof(::TObject*)) * (n - 1));
}
inline uint64_t thread_bytes(int64_t stacksize, int64_t size_ci) {
    return sizeof(::lua_State) + static_cast<uint64_t>(stacksize) * sizeof(::TObject) +
           static_cast<uint64_t>(size_ci) * sizeof(::CallInfo);
}
inline uint64_t proto_bytes(const int64_t sizes[6]) {  // code, k, p, lineinfo, locvars, upvalues
    return sizeof(::Proto) + static_cast<uint64_t>(sizes[0]) * sizeof(::Instruction) +
           static_cast<uint64_t>(sizes[1]) * sizeof(::TObject) + static_cast<uint64_t>(sizes[2]) * sizeof(::Proto*) +
           static_cast<uint64_t>(sizes[3]) * sizeof(int) + static_cast<uint64_t>(sizes[4]) * sizeof(::LocVar) +
           static_cast<uint64_t>(sizes[5]) * sizeof(::TString*);
}

}  // namespace alamo::lua::detail
