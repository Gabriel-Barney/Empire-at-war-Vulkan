// The ability classes' tests: a ClassHost over a plain CombatSystem and a list of objects, without the ability system. The
// test drives one class's rules directly and reads the events, clips and combat state they leave.
#pragma once
#include <algorithm>
#include <map>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/core/hash.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/test/fake_world.hpp"
#include "class_rules.hpp"

namespace alamo::tactical::abilities {

class FakeClassHost final : public ClassHost {
public:
    combat::CombatData units;
    AbilityData abilities;
    AbilityConfig cfg;
    AbilityHost app;
    test::FakeWorld battle;
    SimRng stream{777u};
    std::vector<AbilityEvent> events;
    std::vector<AbilityAnimPlay> plays;
    uint32_t frame = 1;

    // A type with the unit ability `type` that forwards to `special` (no abilities: type 0). Returns its index.
    uint32_t add_type(combat::UnitDesc u, uint8_t type = 0, const SpecialAbilityDesc& special = {}) {
        AbilityObjectDesc d;
        d.name = u.name;
        d.name_crc = name_crc(u.name);
        d.category_mask = u.category_mask;
        if (type != 0) {
            UnitAbilityRecord r;
            r.type = type;
            r.combat.ability_type = type;
            r.recharge_seconds = 60.0f;
            r.gui_name_crc = special.name_crc;
            d.unit_abilities.push_back(r);
            d.specials.push_back(static_cast<uint32_t>(abilities.specials.size()));
            abilities.specials.push_back(special);
        }
        units.units.push_back(std::move(u));
        abilities.objects.push_back(std::move(d));
        return static_cast<uint32_t>(abilities.objects.size() - 1);
    }
    // After the last add_type.
    void start(combat::GameMode mode) {
        combat::CombatConfig c;
        c.mode = cfg.mode = mode;
        c.object_max_health_multiplier = 1.0f;
        system_ = std::make_unique<combat::CombatSystem>(units, c, std::vector<combat::PlayerInfo>(3));
        system_->bind_rng(&stream);
    }
    AbilityObject& add(ObjectId id, uint32_t type, int32_t owner, Vec3 at) {
        combat::UnitSpawn u;
        u.id = id;
        u.desc = type;
        u.owner = owner;
        u.position = at;
        system_->add_unit(u, frame, stream);
        AbilityObject& o = objects_[id];
        o.id = id;
        o.desc = type;
        o.owner = owner;
        o.combat_unit = 1;
        o.record.fill(-1);
        const AbilityObjectDesc& d = desc(o);
        for (size_t i = 0; i < d.unit_abilities.size(); ++i) o.record[d.unit_abilities[i].type] = static_cast<int16_t>(i);
        for (const uint32_t i : d.specials) o.specials.emplace_back().desc = i;
        return o;
    }

    // ---- the calls the ability system makes, on the object's first special ability ----
    SpecialState& special(ObjectId user) { return objects_.at(user).specials.front(); }
    bool accepts(ObjectId user, ObjectId target) {
        const SpecialAbilityDesc& s = desc(special(user));
        const ClassRules& r = *class_rules(s.cls);
        return !r.accepts || r.accepts(*this, objects_.at(user), s, target, frame);
    }
    bool apply(ObjectId user, ObjectId target, int32_t hardpoint = -1) {
        SpecialState& sp = special(user);
        ClassCall c{*this, objects_.at(user), sp, desc(sp), frame};
        const ClassRules& r = *class_rules(c.s.cls);
        return r.apply && r.apply(c, target, hardpoint);
    }
    // One frame: the update of an applied special ability at the class's interval of 1.
    void tick(ObjectId user) {
        SpecialState& sp = special(user);
        ClassCall c{*this, objects_.at(user), sp, desc(sp), ++frame};
        if (sp.applied) class_rules(c.s.cls)->update(c);
    }
    void remove_special(AbilityObject& o, SpecialState& sp, uint32_t at) override {
        ClassCall c{*this, o, sp, desc(sp), at};
        const ObjectId target = sp.target;
        sp.applied = 0;
        if (const auto remove = class_rules(c.s.cls)->remove) remove(c);
        else clear_effect(sp);
        sp.target = kNoObject;
        event(AbilityEventKind::Ended, sp.trigger, o.id, target, at);
    }
    size_t count(AbilityEventKind k) const {
        return static_cast<size_t>(std::count_if(events.begin(), events.end(), [k](const AbilityEvent& e) { return e.kind == k; }));
    }

    // ---- ClassHost ----
    combat::CombatSystem& combat() const override { return *system_; }
    const AbilityData& data() const override { return abilities; }
    const AbilityConfig& config() const override { return cfg; }
    const WorldQueries& world() const override { return battle; }
    const AbilityHost& host() const override { return app; }
    SimRng* rng() const override { return &const_cast<SimRng&>(stream); }
    AbilityObject* obj(ObjectId id) override {
        const auto it = objects_.find(id);
        return it == objects_.end() ? nullptr : &it->second;
    }
    const AbilityObject* obj(ObjectId id) const override { return const_cast<FakeClassHost&>(*this).obj(id); }
    std::vector<AbilityEvent>& event_log() override { return events; }
    std::vector<AbilityAnimPlay>& clip_plays() override { return plays; }
    void event(AbilityEventKind k, uint8_t type, ObjectId id, ObjectId target, uint32_t at) override {
        AbilityEvent e;
        e.kind = k;
        e.type = type;
        e.id = id;
        e.target = target;
        e.frame = at;
        events.push_back(e);
    }

private:
    std::unique_ptr<combat::CombatSystem> system_;
    std::map<ObjectId, AbilityObject> objects_;
};

// A plain unit of the tests: `health` points, no shield, no weapon.
inline combat::UnitDesc class_test_unit(const char* name, float health) {
    combat::UnitDesc u;
    u.name = name;
    u.tactical_health = health;
    u.radius = 5.0f;
    u.category_mask = 1;
    u.has_locomotor = true;
    return u;
}

// A special ability that any unit is a target of.
inline SpecialAbilityDesc class_test_special(SpecialClass cls, float max_range) {
    SpecialAbilityDesc s;
    s.name = "Test";
    s.name_crc = name_crc(s.name);
    s.cls = cls;
    s.applicable_categories = ~uint64_t{0};
    s.max_range = max_range;
    return s;
}

}  // namespace alamo::tactical::abilities
