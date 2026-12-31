// The ability classes' tests: a ClassHost over a plain CombatSystem and a list of objects, without the ability system. The
// test drives one class's rules directly and reads the events, clips and combat state they leave.
#pragma once
#include <algorithm>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/core/hash.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/test/fake_world.hpp"
#include "class_rules.hpp"

namespace alamo::tactical::abilities {

// A plain unit of the tests: `health` points, no shield, no weapon.
inline combat::UnitDesc class_test_unit(const char* name, float health) {
    combat::UnitDesc u;
    u.name = name;
    u.tactical_health = health;
    u.radius = 5.0f;
    u.category_mask = 1;
    u.has_locomotor = true;
    u.stunnable = true;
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

class FakeClassHost : public ClassHost {
public:
    virtual ~FakeClassHost() = default;
    combat::CombatData units;
    AbilityData abilities;
    AbilityConfig cfg;
    AbilityHost app;
    test::FakeWorld battle;
    SimRng stream{777u};
    std::vector<AbilityEvent> events;
    std::vector<AbilityAnimPlay> plays;
    std::vector<ObjectId> visuals;  // the target of each
    std::vector<SpawnRequest> spawns;
    std::vector<PlayerEntry> player_lists;
    std::vector<SourceEntry> sources;
    std::vector<std::pair<int32_t, bool>> enabled;  // set_special_enabled: player, on
    std::vector<std::pair<ObjectId, UnitBehavior>> started, ended;  // start_behavior, end_behavior
    std::vector<Mine> mine_list;
    std::vector<BuzzCloud> clouds;
    std::vector<RemoteBomb> bombs;
    int32_t faction = -1;                           // named_faction
    bool direct = true;                             // direct_order
    bool able = true;                               // can
    uint32_t frame = 1;
    uint32_t plain = 0;  // the short form's type without abilities

    FakeClassHost() = default;
    // The short form: a land battle where object 1 of player 0, at the origin, has the ability `s`.
    explicit FakeClassHost(const SpecialAbilityDesc& s, uint8_t type = kHunt) {
        const uint32_t user = add_type(class_test_unit("User", 1000.0f), type, s);
        plain = add_type(class_test_unit("Plain", 1000.0f));
        start(combat::GameMode::Land);
        add(1, user, 0, {0, 0, 0});
    }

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
        // player 0 owns the users, 2 is its ally, 1 the enemy of both
        battle.allied_fn = [](int32_t a, int32_t b) { return a % 2 == b % 2; };
        system_->set_enemy(0, 2, false);
        system_->set_enemy(2, 0, false);
    }
    // Ids in ascending order. The reference holds until the next add.
    AbilityObject& add(ObjectId id, uint32_t type, int32_t owner, Vec3 at) {
        combat::UnitSpawn u;
        u.id = id;
        u.desc = type;
        u.owner = owner;
        u.position = at;
        system_->add_unit(u, frame, stream);
        AbilityObject& o = objects_.emplace_back();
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
    SpecialState& special(ObjectId user) { return obj(user)->specials.front(); }
    bool accepts(ObjectId user, ObjectId target) {
        const SpecialAbilityDesc& s = desc(special(user));
        const ClassRules& r = *class_rules(s.cls);
        return !r.accepts || r.accepts(*this, *obj(user), s, target, frame);
    }
    bool apply(ObjectId user, ObjectId target, int32_t hardpoint = -1) {
        SpecialState& sp = special(user);
        ClassCall c{*this, *obj(user), sp, desc(sp), frame};
        const ClassRules& r = *class_rules(c.s.cls);
        return r.apply && r.apply(c, target, hardpoint);
    }
    void remove(ObjectId user) { remove_special(*obj(user), special(user), frame); }
    // Another combat unit arrives while the effect is applied.
    void announce(ObjectId user, ObjectId added) {
        ClassCall c{*this, *obj(user), special(user), desc(special(user)), frame};
        class_rules(c.s.cls)->unit_added(c, *obj(added));
    }
    // One frame: the update of an applied special ability at the class's interval of 1.
    void tick(ObjectId user) {
        SpecialState& sp = special(user);
        ClassCall c{*this, *obj(user), sp, desc(sp), ++frame};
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
    void ticks(ObjectId user, int n) {
        for (int i = 0; i < n; ++i) tick(user);
    }
    // `n` frames of what the classes keep in the battle, without the special ability itself.
    void serve(int n) {
        for (int i = 0; i < n; ++i) service_classes(*this, ++frame);
    }
    // Every type's model has every clip: `frames` long at 30 per second, one variant. Names resolve to `named`.
    void give_clips(uint32_t frames, int32_t named) {
        battle.clip_fn = [frames](int32_t, int32_t, std::string_view, uint32_t, uint32_t& count, float& fps) {
            count = frames;
            fps = 30.0f;
            return true;
        };
        battle.clip_variants_fn = [](int32_t, int32_t) { return 1u; };
        app.anim_type = [named](std::string_view) { return named; };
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
        const auto it = std::find_if(objects_.begin(), objects_.end(), [id](const AbilityObject& o) { return o.id == id; });
        return it == objects_.end() ? nullptr : &*it;
    }
    const AbilityObject* obj(ObjectId id) const override { return const_cast<FakeClassHost&>(*this).obj(id); }
    std::span<AbilityObject> objects() override { return objects_; }
    std::span<const AbilityObject> objects() const override { return objects_; }
    bool direct_order() const override { return direct; }
    std::vector<PlayerEntry>& player_entries() override { return player_lists; }
    const std::vector<PlayerEntry>& player_entries() const override { return player_lists; }
    std::vector<SourceEntry>& source_entries() override { return sources; }
    std::vector<Mine>& mines() override { return mine_list; }
    std::vector<BuzzCloud>& buzz_clouds() override { return clouds; }
    std::vector<RemoteBomb>& remote_bombs() override { return bombs; }
    int32_t named_faction(const SpecialState&) const override { return faction; }
    std::vector<AbilityEvent>& event_log() override { return events; }
    std::vector<AbilityAnimPlay>& clip_plays() override { return plays; }
    std::vector<ObjectId>& scratch() override { return units_of_pass_; }
    void event(AbilityEventKind k, uint8_t type, ObjectId id, ObjectId target, uint32_t at) override {
        AbilityEvent e;
        e.kind = k;
        e.type = type;
        e.id = id;
        e.target = target;
        e.frame = at;
        events.push_back(e);
    }
    void visual(AbilityVisualKind, uint32_t, ObjectId, ObjectId target, uint32_t) override { visuals.push_back(target); }
    uint32_t request_spawn(SpawnRequest r) override {
        spawns.push_back(std::move(r));
        return static_cast<uint32_t>(spawns.size());
    }
    bool can(const AbilityObject&, uint32_t, bool, bool, uint32_t) const override { return able; }
    bool set_active(AbilityObject& o, uint32_t t, bool on, uint32_t, ObjectId) override {
        o.active[t] = on;
        return true;
    }
    void start_behavior(ObjectId id, UnitBehavior b, float, uint32_t) override { started.emplace_back(id, b); }
    void end_behavior(ObjectId id, UnitBehavior b, uint32_t) override { ended.emplace_back(id, b); }
    void set_special_enabled(int32_t player, uint32_t, bool on) override { enabled.emplace_back(player, on); }

private:
    std::unique_ptr<combat::CombatSystem> system_;
    std::vector<AbilityObject> objects_;
    std::vector<ObjectId> units_of_pass_;
};

}  // namespace alamo::tactical::abilities
