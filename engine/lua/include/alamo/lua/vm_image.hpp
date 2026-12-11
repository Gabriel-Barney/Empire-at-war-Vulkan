#pragma once

#include "alamo/lua/lua_vm.hpp"

namespace alamo::lua {

// AI saves frame each VM independently. Defer restore until the owning AI has validated its records.
inline void write_vm_image(ByteWriter& w, const LuaVm& vm) {
    ByteWriter img;
    vm.write(img);
    w.u32(static_cast<uint32_t>(img.size()));
    w.raw(img.bytes());
}

inline std::span<const uint8_t> take_vm_image(ByteReader& r) {
    const uint32_t n = r.u32();
    if (!r.ok() || n > r.remaining()) {
        r.fail();
        return {};
    }
    return r.raw(n);
}

inline bool restore_vm_image(std::span<const uint8_t> img, LuaVm& vm) {
    ByteReader sub(img);
    return vm.read(sub) && sub.ok() && sub.done();
}

}  // namespace alamo::lua
