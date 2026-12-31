#include "alamo/tactical/abilities/ability_system.hpp"

#include <algorithm>

#include "alamo/core/run_coverage.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "class_rules.hpp"

namespace alamo::tactical::abilities {

// ================================================================================================
// special abilities (3)
// ================================================================================================

SpecialState* AbilitySystem::special_by_crc(Obj& o, uint32_t crc) {
    if (crc == 0) return nullptr;
    for (SpecialState& sp : o.specials)
        if (data_->specials[sp.desc].name_crc == crc) return &sp;
    return nullptr;
}
const SpecialState* AbilitySystem::special_by_crc(const Obj& o, uint32_t crc) const {
    if (crc == 0) return nullptr;
    for (const SpecialState& sp : o.specials)
        if (data_->specials[sp.desc].name_crc == crc) return &sp;
    return nullptr;
}

bool AbilitySystem::allowed(const SpecialAbilityDesc& s) const {
    return cfg_.abilities_enabled && style_allowed(s.style, cfg_.mode, cfg_.skirmish);
}

bool AbilitySystem::bm_blocked(int32_t player, bool must_be_bought, uint32_t crc) const {
    // P4 tactical: the campaign Black Market gate (0x39bbd0 / 0x39b0b0); skirmish always passes.
    if (cfg_.skirmish || !must_be_bought || player < 0 || static_cast<size_t>(player) >= bm_blocked_.size()) return false;
    const std::vector<uint32_t>& v = bm_blocked_[static_cast<size_t>(player)];
    return std::binary_search(v.begin(), v.end(), crc);
}

bool AbilitySystem::bm_ok(const Obj& o, uint32_t t) const {
    // P4 tactical: slot t's record (team containers: the first live member's, 0x397d90).
    const UnitAbilityRecord* r = record_of(o, t);
    return !r || !bm_blocked(o.owner, r->must_be_bought_on_black_market, r->gui_name_crc);
}

bool AbilitySystem::enabled(const Obj& o, const SpecialAbilityDesc& s) const {
    if (bm_blocked(o.owner, s.must_be_bought_on_black_market, s.name_crc)) return false;
    for (const TypeOverride& t : type_overrides_)
        if (t.player == o.owner && t.desc == o.desc && t.crc == s.name_crc) return t.enabled != 0;
    return enabled(static_cast<int32_t>(o.owner), s);
}

bool AbilitySystem::enabled(int32_t player, const SpecialAbilityDesc& s) const {
    if (bm_blocked(player, s.must_be_bought_on_black_market, s.name_crc)) return false;  // P4 tactical (0x39b0b0)
    for (const PlayerOverride& p : overrides_)
        if (p.player == player && p.crc == s.name_crc) return p.enabled != 0;
    return s.initially_enabled;
}

bool AbilitySystem::activate_by_name(Obj& o, uint32_t crc, ObjectId target, int32_t hp, uint32_t frame, uint8_t trigger) {
    // SAP_Activate_By_Name (0x37b8a0): allowed in mode, enabled, apply. Nothing while SAP +0x28 is set.
    if (o.sap_disabled) return false;
    SpecialState* sp = special_by_crc(o, crc);
    if (!sp) return false;
    const SpecialAbilityDesc& s = data_->specials[sp->desc];
    if (!allowed(s) || !enabled(o, s)) return false;
    sp->trigger = trigger;
    return apply(o, *sp, target, hp, frame);
}

bool AbilitySystem::accepts(const Obj& o, const SpecialAbilityDesc& s, ObjectId target, uint32_t frame) const {
    const ClassRules* rules = class_rules(s.cls);
    return rules && (!rules->accepts || rules->accepts(*this, o, s, target, frame));
}

bool AbilitySystem::apply(Obj& o, SpecialState& sp, ObjectId target, int32_t hp, uint32_t frame) {
    const ClassRules* rules = class_rules(desc(sp).cls);
    if (!rules || !rules->apply) return false;
    ClassCall c{*this, o, sp, desc(sp), frame};
    if (!rules->apply(c, target, hp)) return false;
    // The XML class also covers automatic effects with no Unit_Abilities_Data entry.
    if (auto* rec = coverage::recorder(); rec && !c.s.class_tag.empty())
        rec->count(coverage::Table::Abilities, desc(o).name, c.s.class_tag, "EffectOn");
    return true;
}

void AbilitySystem::remove_special(Obj& o, SpecialState& sp, uint32_t frame) {
    const ObjectId target = sp.target;
    sp.applied = 0;
    ClassCall c{*this, o, sp, desc(sp), frame};
    end_effect(c);
    sp.target = kNoObject;
    sp.hp = -1;
    event(AbilityEventKind::Ended, sp.trigger, o.id, target, frame);
}

void AbilitySystem::update_special(Obj& o, SpecialState& sp, uint32_t frame) {
    const ClassRules* rules = class_rules(desc(sp).cls);
    if (!rules || !rules->update) return;
    ClassCall c{*this, o, sp, desc(sp), frame};
    rules->update(c);
}

void AbilitySystem::sap_update(Obj& o, uint32_t frame) {
    // 0x37da80: Abilities in list order; due ones updated, then rescheduled. Nothing while SAP +0x28 is set.
    if (o.sap_disabled) return;
    for (SpecialState& sp : o.specials) {
        if (o.dead) return;
        const SpecialAbilityDesc& s = data_->specials[sp.desc];
        if (interval_of(s) <= 0 || !enabled(o, s)) continue;
        if (sp.due > frame) continue;
        if (sp.applied) update_special(o, sp, frame);
        sp.due = frame + static_cast<uint32_t>(interval_of(s));
    }
}

void AbilitySystem::try_pending(Obj& o, uint32_t frame) {
    // Targeting_Try_Pending_Ability (0x565de0): retried every targeting service until it applies.
    if (o.pending_type < 0 || o.dead) return;
    if (!alive_unit(o.pending_target)) {  // [port] target gone: the order is finished
        o.pending_type = -1;
        o.pending_target = kNoObject;
        return;
    }
    direct_ctx_ = o.pending_direct;  // OI abilities: autofire-issued pendings run the auto-use pre-checks
    const bool fired = activate_by_name(o, o.pending_crc, o.pending_target, o.pending_hp, frame, static_cast<uint8_t>(o.pending_type));
    direct_ctx_ = 1;
    if (fired) {
        event(AbilityEventKind::PendingFired, static_cast<uint8_t>(o.pending_type), o.id, o.pending_target, frame);
        o.pending_type = -1;
        o.pending_target = kNoObject;
        o.pending_hp = -1;
        o.pending_crc = 0;
    }
}

void AbilitySystem::apply_automatic(Obj& o, uint32_t frame) {
    // Automatic styles on unit add (3.1 event triggers) [M]; target = self. None while SAP +0x28 is set.
    if (o.sap_disabled) return;
    for (SpecialState& sp : o.specials) {
        const SpecialAbilityDesc& s = data_->specials[sp.desc];
        if (!style_automatic(s.style) || !allowed(s) || !enabled(o, s)) continue;
        if (const ClassRules* rules = class_rules(s.cls); rules && rules->automatic) apply(o, sp, o.id, -1, frame);
    }
}

}  // namespace alamo::tactical::abilities
