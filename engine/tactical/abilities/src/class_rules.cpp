#include "class_rules.hpp"

#include <iterator>

namespace alamo::tactical::abilities {

const ClassRules* class_rules(SpecialClass cls) {
    static constexpr const ClassRules* kRules[] = {
        nullptr,  // Unsupported
#define ALAMO_SPECIAL_CLASS(name, tag) &k##name##Rules,
#define ALAMO_SPECIAL_CLASS_OLD(name, tag) nullptr,
#include "alamo/tactical/abilities/special_classes.inc"
#undef ALAMO_SPECIAL_CLASS
#undef ALAMO_SPECIAL_CLASS_OLD
    };
    const auto i = static_cast<size_t>(cls);
    return i < std::size(kRules) ? kRules[i] : nullptr;
}

}  // namespace alamo::tactical::abilities
