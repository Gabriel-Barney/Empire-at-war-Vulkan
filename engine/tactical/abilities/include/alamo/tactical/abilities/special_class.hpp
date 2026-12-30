// S9 - special-ability class enum and its XML-tag / service-interval lookups. Pure data, no state.
#pragma once
#include <cstdint>
#include <string_view>

namespace alamo::tactical::abilities {

// Special-ability classes this module implements (the XML element name selects the class).
enum class SpecialClass : uint8_t {
    Unsupported = 0,  // parsed but no behaviour: apply fails, reported in events
#define ALAMO_SPECIAL_CLASS(name, tag) name,
#include "alamo/tactical/abilities/special_classes.inc"
#undef ALAMO_SPECIAL_CLASS
};
SpecialClass special_class_from_tag(std::string_view element_name);
const char* special_class_name(SpecialClass c);
// OI abilities: the class's SAP service interval (vfunc +0x18, TACTICAL_GAPS §1.4) [H]: 0 never updated, 1 every
// frame, FPS / 10 (integer divide) for Earthquake_Attack / Force_Telekinesis. Galactic / unknown classes: 0.
int32_t special_service_interval(SpecialClass c, uint32_t fps);

}  // namespace alamo::tactical::abilities
