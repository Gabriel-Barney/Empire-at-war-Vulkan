#pragma once
// #144: the saved type-index remap (alamo/core/type_remap.hpp), named in alamo::objects for the object readers.

#include "alamo/core/type_remap.hpp"
#include "alamo/objects/object_types.hpp"

namespace alamo::objects {

static_assert(kNone == ::alamo::kTypeIndexNone);
using ::alamo::active_type_remap;
using ::alamo::build_type_remap;
using ::alamo::kRemapGone;
using ::alamo::read_type_index;
using ::alamo::read_type_index_i32;
using ::alamo::remap_type_index;
using ::alamo::TypeRemapScope;

}  // namespace alamo::objects
