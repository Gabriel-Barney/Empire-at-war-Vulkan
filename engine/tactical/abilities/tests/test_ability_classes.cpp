// The rules of the special-ability classes, one module at a time, on a fake host (fake_class_host.hpp): no ability system.
#include <cstdio>
#include <string_view>

#include "alamo/test/support.hpp"
#include "classes/berserker.hpp"
#include "fake_class_host.hpp"

using namespace alamo;
using namespace alamo::tactical;
using namespace alamo::tactical::abilities;
using combat::GameMode;

void test_class_parse();             // test_class_parse.cpp
void test_created_classes();         // test_created_classes.cpp
void test_weapon_classes();          // test_weapon_classes.cpp
void test_automatic_classes();       // test_automatic_classes.cpp
void test_force_and_melee_classes();  // test_force_and_melee_classes.cpp

namespace {

// Every class of the list has its tag, and the names read back.
void test_class_list() {
    int n = 0;
#define ALAMO_SPECIAL_CLASS(name, tag)                                             \
    ++n;                                                                           \
    CHECK(static_cast<int>(SpecialClass::name) == n);                              \
    CHECK(special_class_from_tag(tag) == SpecialClass::name);                      \
    CHECK(std::string_view(special_class_name(SpecialClass::name)) == tag);        \
    CHECK(class_rules(SpecialClass::name) == &k##name##Rules);
#define ALAMO_SPECIAL_CLASS_OLD(name, tag) \
    ++n;                                   \
    CHECK(static_cast<int>(SpecialClass::name) == n && special_class_from_tag(tag) == SpecialClass::name);
#include "alamo/tactical/abilities/special_classes.inc"
#undef ALAMO_SPECIAL_CLASS
#undef ALAMO_SPECIAL_CLASS_OLD
    CHECK(n == 58 && class_rules(SpecialClass::Unsupported) == nullptr);
}

void test_berserker() {
    // TACTICAL_GAPS §2.3.2: damage to every enemy within Berserker_Damage_Range when counter % 5 == 0 (no clip data: the
    // damage window is always open), until the duration runs out.
    FakeClassHost h;
    SpecialAbilityDesc s = class_test_special(SpecialClass::Berserker, 500.0f);
    s.fields = BerserkerFields{7.5f, 10.0f, 200.0f, 1.0f};  // 30 frames
    const uint32_t yoda = h.add_type(class_test_unit("Yoda", 1000.0f), kBerserker, s);
    const uint32_t foe = h.add_type(class_test_unit("Foe", 1000.0f));
    combat::UnitDesc turret = class_test_unit("Turret", 1000.0f);
    turret.has_locomotor = false;
    const uint32_t fixed = h.add_type(turret);
    h.start(GameMode::Land);
    h.add(1, yoda, 0, {0, 0, 0});
    h.add(2, foe, 1, {100, 0, 0});
    h.add(3, foe, 1, {0, 400, 0});
    h.add(4, fixed, 1, {50, 0, 0});
    h.add(5, foe, 0, {60, 0, 0});

    CHECK(h.accepts(1, 2) && !h.accepts(1, 4) && !h.accepts(1, 5) && !h.accepts(1, kNoObject));
    CHECK(!h.apply(1, kNoObject) && !h.special(1).applied);
    CHECK(h.apply(1, 2) && h.special(1).counter == 30 && h.obj(1)->cd.recharging(kBerserker));
    CHECK(kBerserkerRules.speed(s) == 7.5f);

    for (int i = 0; i < 5; ++i) h.tick(1);  // counter 29 .. 25
    CHECK(h.combat().health(2) == 990.0f && h.combat().health(3) == 1000.0f);
    CHECK(h.combat().health(4) == 1000.0f && h.combat().health(5) == 1000.0f);

    h.combat().set_position(2, {0, 900, 0});  // out of Berserker_Damage_Range while the user stands: the nearer enemy
    h.tick(1);
    CHECK(h.special(1).target == 3 && h.count(AbilityEventKind::MoveOrder) == 1);
    h.combat().set_position(3, {0, 900, 0});  // none within 1.3 x Activation_Max_Range
    h.tick(1);
    CHECK(!h.special(1).applied && h.special(1).target == kNoObject && h.count(AbilityEventKind::Ended) == 1);

    h.combat().set_position(2, {100, 0, 0});
    CHECK(h.apply(1, 2));
    for (int i = 0; i < 29; ++i) h.tick(1);
    CHECK(h.special(1).applied && h.combat().health(2) == 940.0f);  // passes at 25, 20, 15, 10, 5
    h.tick(1);
    CHECK(!h.special(1).applied && h.count(AbilityEventKind::Ended) == 2);
}

}  // namespace

int main() {
    test_class_list();
    test_berserker();
    test_class_parse();
    test_automatic_classes();
    test_created_classes();
    test_weapon_classes();
    test_force_and_melee_classes();
    return alamo::test::report("ability classes");
}
