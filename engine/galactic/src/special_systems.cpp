// P4 sim (owner: galactic agent): FoC galactic special systems (special_systems.hpp; legacy docs/re/P4_SIM_SYSTEMS.md = P4).
// Confidence markers follow the spec: [H] read, [M] inferred from strong evidence, [L] guess; [inferred] / [port] mark
// rules the port chose where the spec is [M] / [L] or the port's object model differs (galactic teams are single
// objects, no orbital special-structure list, no local-player notion: a human is treated as the local player, SP).
//
// Determinism: serial code only; every list in stored order (item table, ability list, planet rows, structure /
// surface / orbit lists, player index order); every random choice on the synced SimRng in the spec's draw order
// (P4 6.3); float32 arithmetic in the documented order, no transcendental CRT calls (powf replaced by repeated
// multiplication for an integer exponent).
#include <algorithm>
#include <climits>

#include "alamo/commands/event_types.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/bytes.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/galactic/campaign.hpp"

namespace alamo::galactic {

namespace {

// Special-ability payloads (legacy docs/re/COMMANDS.md, kind + "data" bytes): little-endian u32 fields, then a u8 flag where the kind
// has one; the exact size per kind is checked on read.
commands::EventData special_event(uint32_t kind, const ByteWriter& w) {
    commands::EventData e(commands::EventType::SpecialAbility);
    e.set("kind", kind).set_bytes("data", std::span<const uint8_t>(w.bytes()));
    return e;
}

constexpr int8_t kCorruptionBlackMarket = 6;  // Corruption_Black_Market (P4 1.2 accept)

}  // namespace

// ---- payloads ---------------------------------------------------------------------------------------------------------

uint32_t economy_mining_tag() { return special_name_crc("TEXT_ECONOMY_MINING_FACILITIES"); }

commands::EventData special_activate_event(uint32_t planet_id, uint32_t unit_id) {
    ByteWriter b;
    b.u32(planet_id);
    b.u32(unit_id);
    return special_event(kSpecialActivate, b);
}

commands::EventData black_market_purchase_event(uint32_t planet_id, uint32_t hero_id, uint32_t item_crc, float price,
                                                float respawn_seconds, bool only_one) {
    ByteWriter b;
    b.u32(planet_id);
    b.u32(hero_id);
    b.u32(item_crc);
    b.u32(commands::quantize(kQuantAmount, price));
    b.u32(commands::quantize(kQuantDuration, respawn_seconds));
    b.boolean(only_one);
    return special_event(kSpecialBlackMarket, b);
}

commands::EventData sabotage_structure_event(uint32_t planet_id, uint32_t saboteur_id, uint32_t structure_id, float cost,
                                             float respawn_seconds) {
    ByteWriter b;
    b.u32(planet_id);
    b.u32(saboteur_id);
    b.u32(structure_id);
    b.u32(commands::quantize(kQuantAmount, cost));
    b.u32(commands::quantize(kQuantDuration, respawn_seconds));
    return special_event(kSpecialSabotage, b);
}

commands::EventData slice_event(uint32_t planet_id, uint32_t slicer_id, uint32_t type, float price, float chance,
                                float respawn_seconds, bool only_one) {
    ByteWriter b;
    b.u32(planet_id);
    b.u32(slicer_id);
    b.u32(type);
    b.u32(commands::quantize(kQuantAmount, price));
    b.u32(commands::quantize(kQuantDuration, chance * 1000.0f));
    b.u32(commands::quantize(kQuantDuration, respawn_seconds));
    b.boolean(only_one);
    return special_event(kSpecialSlice, b);
}

commands::EventData hack_super_weapon_event(uint32_t planet_id, uint32_t hacker_id, float cost) {
    ByteWriter b;
    b.u32(planet_id);
    b.u32(hacker_id);
    b.u32(commands::quantize(kQuantAmount, cost));
    return special_event(kSpecialHack, b);
}

commands::EventData neutralize_hero_event(uint32_t planet_id, uint32_t neutralizer_id, const NeutralizeCandidate& c) {
    ByteWriter b;
    b.u32(planet_id);
    b.u32(neutralizer_id);
    b.u32(static_cast<uint32_t>(c.object));
    b.u32(c.type);
    b.u32(commands::quantize(kQuantAmount, c.price()));
    b.u32(commands::quantize(kQuantDuration, c.owner_respawn));
    b.u32(commands::quantize(kQuantDuration, c.target_respawn));
    b.u8(static_cast<uint8_t>((c.space ? 1u : 0u) | (c.eligible ? 2u : 0u) | (c.siphon ? 4u : 0u)));
    return special_event(kSpecialNeutralize, b);
}

bool read_special_payload(const commands::EventData& ev, SpecialPayload& out) {
    if (ev.type() != commands::EventType::SpecialAbility) return false;
    out = SpecialPayload{};
    out.kind = ev.u("kind");
    const std::span<const uint8_t> b = ev.bytes_view("data");
    size_t size = 0;  // exact payload size per kind
    switch (out.kind) {
    case kSpecialActivate: size = 8; break;
    case kSpecialSlice: size = 25; break;
    case kSpecialNeutralize: size = 29; break;
    case kSpecialBlackMarket: size = 21; break;
    case kSpecialSabotage: size = 20; break;
    case kSpecialHack: size = 12; break;
    default: return false;
    }
    if (b.size() != size) return false;
    ByteReader r(b);
    out.planet = r.u32();
    out.unit = r.u32();
    switch (out.kind) {
    case kSpecialSlice:
        out.type = r.u32();
        out.amount = commands::dequantize(kQuantAmount, r.u32());
        out.chance = commands::dequantize(kQuantDuration, r.u32()) / 1000.0f;  // unpack 0x4b4470 divides by 1000
        out.seconds = commands::dequantize(kQuantDuration, r.u32());
        out.only_one = r.u8() != 0;  // any non-zero byte, as before (not ByteReader::boolean)
        break;
    case kSpecialBlackMarket:
        out.item_crc = r.u32();
        out.amount = commands::dequantize(kQuantAmount, r.u32());
        out.seconds = commands::dequantize(kQuantDuration, r.u32());
        out.only_one = r.u8() != 0;
        break;
    case kSpecialSabotage:
        out.structure = r.u32();
        out.amount = commands::dequantize(kQuantAmount, r.u32());
        out.seconds = commands::dequantize(kQuantDuration, r.u32());
        break;
    case kSpecialHack: out.amount = commands::dequantize(kQuantAmount, r.u32()); break;
    case kSpecialNeutralize: {
        out.structure = r.u32();
        out.type = r.u32();
        out.amount = commands::dequantize(kQuantAmount, r.u32());
        out.seconds = commands::dequantize(kQuantDuration, r.u32());
        out.target_seconds = commands::dequantize(kQuantDuration, r.u32());
        const uint8_t fl = r.u8();
        out.space = (fl & 1u) != 0;
        out.eligible = (fl & 2u) != 0;
        out.siphon = (fl & 4u) != 0;
        break;
    }
    default: break;  // kSpecialActivate: planet and unit only
    }
    return r.ok() && r.done();  // always true after the size check
}

// ---- helpers ----------------------------------------------------------------------------------------------------------

const TypeSpecial& GalacticSim::special_type(ObjectHandle h) const {
    return special().type(store_->exists(h) ? static_cast<uint32_t>(store_->type(h)) : kNoIndex);
}

bool GalacticSim::is_hero_type(uint32_t type) const {
    const TypeSpecial& t = special().type(type);
    return t.named_hero || t.generic_hero;
}

// 0x48d900 [H]: by faction name; P Rebel -> owner Empire / Underworld, Empire -> Rebel / Underworld, Underworld ->
// Rebel / Empire; and the owner is another player.
bool GalacticSim::faction_pairing(int32_t player, int32_t owner) const {
    if (!valid_player(player) || !valid_player(owner) || player == owner) return false;
    const std::string& a = faction_of(player).name;
    const std::string& b = faction_of(owner).name;
    auto is = [](const std::string& n, const char* f) { return iequals(n, f); };
    // [name-ok-begin: retail by-name pairing in 0x48d900, legacy docs/re/P4_SIM_SYSTEMS.md §1.2 step 1]
    if (is(a, "Rebel")) return is(b, "Empire") || is(b, "Underworld");
    if (is(a, "Empire")) return is(b, "Rebel") || is(b, "Underworld");
    if (is(a, "Underworld")) return is(b, "Rebel") || is(b, "Empire");
    // [name-ok-end]
    return false;
}

void GalacticSim::emit_special(GalacticEventKind kind, int32_t player, PlanetIndex planet, ObjectHandle object, uint32_t type,
                               int32_t value, int32_t other) {
    if (!emit_events_) return;
    GalacticEvent ev;
    ev.kind = kind;
    ev.player = player;
    ev.planet = planet;
    ev.object = store_->exists(object) ? static_cast<int32_t>(store_->id(object)) : 0;
    ev.type = type;
    ev.value = value;
    ev.other_player = other;
    emit(ev);
}

void GalacticSim::despawn(ObjectHandle h) {
    // 0x48cf20: the hero and its team leave the map; not a death (no ObjectDestroyed / story DESTROY) [inferred].
    const bool e = emit_events_;
    emit_events_ = false;
    destroy_object(h);
    emit_events_ = e;
}

int32_t GalacticSim::player_tech(int32_t player) const {
    // 0x2813c0 [H]: P +0x84 plus the faction's Displayed_Tech_Level_Adjustment (not in skirmish: the port's galaxy is
    // always a campaign).
    if (!valid_player(player)) return 0;
    return players_[static_cast<size_t>(player)].tech_level + faction_of(player).displayed_tech_level_adjustment;
}

// ---- hero trigger and respawns (P4 6) ---------------------------------------------------------------------------------

bool GalacticSim::special_accepts(const SpecialAbilityDef& a, ObjectHandle unit, int32_t owner, PlanetIndex planet) const {
    if (!valid_planet(planet)) return false;
    const PlanetState& p = planets_[planet];
    switch (a.cls) {
    case SpecialAbilityClass::BlackMarket:
        // vf5 0x61aad0 [H]: a planet, the hero not allied with the owner [port: another player], a playable owner
        // faction, Corruption_Black_Market at the planet.
        return valid_player(p.owner) && p.owner != owner && faction_of(p.owner).is_playable &&
               p.corruption == kCorruptionBlackMarket;
    case SpecialAbilityClass::Sabotage:  // vf5 0x5b20c0 [H]
        return p.owner != owner && !sabotage_options_of(a, planet, owner).empty();
    case SpecialAbilityClass::Hack:  // vf5 0x61b9b0 [H]
        return store_->alive(hack_find_super_weapon(planet));
    case SpecialAbilityClass::Corruption:
        return corruption_accepts(planet, unit);
    case SpecialAbilityClass::Slicer:
        return slice_accepts(owner, planet);
    case SpecialAbilityClass::SystemSpy:  // GRC 2.3: no accept rule recovered [L]: any planet, a non-empty mask
        return a.spy_mask != 0;
    case SpecialAbilityClass::RemoveCorruption:  // galab §1: vf5 0x5b1770
        return remove_corruption_accepts(owner, planet);
    case SpecialAbilityClass::PlanetDestruction:  // galab §2: vf5 0x7079c0
        return planet_destruction_accepts(owner, planet);
    case SpecialAbilityClass::SiphonCredits:  // galab §3: vf5 0x70e8c0
        return siphon_accepts(owner, planet);
    case SpecialAbilityClass::NeutralizeHero:  // galab §7: vf5 0x6166d0
        return neutralize_accepts(planet);
    default: return false;  // income abilities are Galactic_Automatic (service_income_abilities)
    }
}

const SpecialAbilityDef& GalacticSim::special_def(uint32_t ref) const {
    return (ref & kGalabRef) != 0 ? special().galab[ref & ~kGalabRef] : special().abilities[ref];
}

bool GalacticSim::special_apply(uint32_t ability, ObjectHandle unit, int32_t owner, PlanetIndex planet) {
    const SpecialAbilityDef& a = special_def(ability);
    bool applied = false, story = true;
    switch (a.cls) {
    case SpecialAbilityClass::BlackMarket: applied = apply_black_market(a, unit, owner, planet); break;
    case SpecialAbilityClass::Sabotage: applied = apply_sabotage(a, unit, owner, planet, &story); break;
    case SpecialAbilityClass::Hack: applied = apply_hack(unit, owner, planet); break;
    case SpecialAbilityClass::Corruption: applied = apply_corruption(unit, owner, planet); break;
    case SpecialAbilityClass::Slicer: applied = apply_slicer(a, unit, owner, planet); break;
    case SpecialAbilityClass::SystemSpy: applied = apply_system_spy(a, unit, owner, planet); break;  // GRC 2.3
    case SpecialAbilityClass::RemoveCorruption: applied = apply_remove_corruption(a, unit, owner, planet); break;  // galab
    case SpecialAbilityClass::PlanetDestruction: applied = apply_planet_destruction(unit, owner, planet); break;
    case SpecialAbilityClass::SiphonCredits: applied = apply_siphon(a, unit, owner, planet); break;
    case SpecialAbilityClass::NeutralizeHero: applied = apply_neutralize(a, unit, owner, planet); break;
    default: break;
    }
    // Story LAND_ON (2) + DEPLOY (0xC) for every successful apply (0x3284c0) [H]; type = the unit's type. galab: the
    // planet destruction ability does not call it (0x707670); Neutralize_Hero calls it inside its executor (0x616740),
    // before the neutralizer leaves. #62: a sabotage caught by vigilance returns true but skips it (0x5b1920 [H]).
    // #330: 0x707670 ends with the activation presentation 0x48e4d0(ability, user, planet) [H], without the story event.
    const bool presented = a.cls == SpecialAbilityClass::PlanetDestruction;
    if (applied && (presented || (story && a.cls != SpecialAbilityClass::NeutralizeHero)))
        emit_special(presented ? GalacticEventKind::SpecialPresented : GalacticEventKind::SpecialApplied, owner, planet, unit,
                     static_cast<uint32_t>(store_->exists(unit) ? store_->type(unit) : kNoIndex), static_cast<int32_t>(ability), -1);
    return applied;
}

bool GalacticSim::ground_activated_trigger(ObjectHandle unit, PlanetIndex planet, bool* accepted) {
    if (accepted) *accepted = false;
    if (!store_->alive(unit) || !valid_planet(planet)) return false;
    const int32_t owner = store_->owner(unit);
    if (!valid_player(owner)) return false;
    const uint32_t type = static_cast<uint32_t>(store_->type(unit));
    // galab: both tables in <Abilities> list order (TypeSpecial::trigger_order).
    const std::vector<uint32_t> list = special().type(type).triggers();  // copy: the unit may leave during the walk
    bool any = false;
    for (const uint32_t ai : list) {
        if (!store_->alive(unit)) break;  // [inferred] a departed hero tries nothing more
        const SpecialAbilityDef& a = special_def(ai);
        if (a.style != ActivationStyle::GroundActivated || !ability_ready(a, owner, type)) continue;  // style + "ready" (0x37be10)
        if (!special_accepts(a, unit, owner, planet)) continue;
        if (!bm_allows_special_ability(owner, a.name_crc, a.must_be_bought)) continue;  // 0x39b0b0
        if (accepted) *accepted = true;
        if (!special_apply(ai, unit, owner, planet)) continue;
        any = true;
        if (a.causes_despawn) {
            // vf12 = Get_Float(Min_Respawn_Time, Max_Respawn_Time): one synced draw [H]. [L] P4 6.1 double departure: when
            // the apply already departed the hero (black-market AI, corruption, vigilance), the draw is still made and
            // nothing is scheduled again (in-game probe item 2 of P4 8).
            const float r = rng_->inline_range_float(a.min_respawn, a.max_respawn);
            if (store_->alive(unit)) hero_depart(unit, planet, r);
        }
    }
    return any;
}

bool GalacticSim::schedule_hero_respawn(ObjectHandle hero, PlanetIndex planet, float seconds) {
    if (!store_->exists(hero)) return false;
    if (!valid_planet(planet)) planet = location_of(hero);
    if (!valid_planet(planet)) return false;
    const uint32_t type = static_cast<uint32_t>(store_->type(hero));
    const int32_t owner = store_->owner(hero);
    if (type >= rules_->types.size() || !valid_player(owner)) return false;  // 0x396380: the type must resolve
    // mcx4 t05 (MCX4_T10_RE_ANSWERS §8, 0x48eb10 step 1) [H reader; M counts]: a structure-tied unit respawns only while
    // its owner has more live objects of the structure type than of its own type, the dying one not counted [M: the
    // spec's "one per structure"]; a company takes the tag of its first member that has one (retail tests the member).
    uint32_t tied = rules_->types[type].respawn_tied_to_structure;
    for (const uint32_t m : rules_->types[type].company_units)
        if (tied == kNoIndex && m < rules_->types.size()) tied = rules_->types[m].respawn_tied_to_structure;
    // #1412 (0x48eb10 prologue) [H]: a type with no tied structure (+0x2008) that is not Is_Named_Hero (+0x13) is never
    // queued: a generic hero (Underworld_Saboteur) that departs (corruption, sabotage, vigilance) does not come back. A
    // company counts as named when it or one of its units is (the member test, as for the tie above).
    if (tied == kNoIndex) {
        bool named = special().type(type).named_hero;
        for (const uint32_t m : rules_->types[type].company_units)
            named = named || (m < rules_->types.size() && special().type(m).named_hero);
        if (!named) return false;
    }
    if (tied != kNoIndex) {
        uint32_t structures = 0, units = 0;
        for (const ObjectHandle h : store_->all_objects()) {
            if (h == hero || !store_->alive(h) || store_->owner(h) != owner) continue;
            const auto ht = static_cast<uint32_t>(store_->type(h));
            structures += ht == tied ? 1u : 0u;
            units += ht == type ? 1u : 0u;
        }
        if (structures <= units) return false;
    }
    float t = seconds;
    if (t <= 0.0f) t = special().default_hero_respawn_time;
    // [H quirk, kept on purpose] 0x3fe0a0 tests 0 <= time: a negative time queues nothing, the caller still reports
    // success. Thrawn's Revenge sets Default_Hero_Respawn_Time = -360, so every default-time respawn is lost there.
    if (t < 0.0f) return true;
    if (special().type(type).named_hero)  // 0x3fa300: a named hero is not queued twice [inferred: same type]
        for (const PlanetState& p : planets_)
            for (const RespawnEntry& e : p.respawns)
                if (e.type == type) return true;
    RespawnEntry e;
    e.due = frame_ + frames_trunc(30.0f * t + 0.5f);
    e.type = type;
    e.owner = owner;
    planets_[planet].respawns.push_back(e);
    emit_special(GalacticEventKind::HeroRespawnScheduled, owner, planet, hero, type, e.due, -1);
    return true;
}

ActivatedAbilitySlot GalacticSim::activated_ability_slot(ObjectHandle unit, PlanetIndex planet) const {
    ActivatedAbilitySlot out;
    if (!store_->alive(unit) || !valid_planet(planet)) return out;
    if (planet < story_.gates.planet.size() && (story_.gates.planet[planet] & StoryGates::kNoAbilities) != 0) return out;
    // 0x2e6fe0 recurses into a fleet of exactly one unit; a larger fleet never matches.
    if (const uint32_t f = fleet_of(unit); f != kNoFleet) {
        if (fleets_[f].contents.size() != 1) return out;
        unit = fleets_[f].contents[0];
        if (!store_->alive(unit)) return out;
    }
    return activated_ability_slot_of(special(), static_cast<uint32_t>(store_->type(unit)));
}

ActivatedAbilitySlot activated_ability_slot_of(const SpecialRules& sp, uint32_t type) {
    ActivatedAbilitySlot out;
    const TypeSpecial& ts = sp.type(type);
    auto has = [&](const std::vector<std::string>& names) {
        auto listed = [&](const std::string& n) {
            for (const std::string& want : names)
                if (iequals(want, n)) return true;
            return false;
        };
        for (const std::string& n : ts.ability_entry_names)
            if (listed(n)) return true;
        return false;
    };
    struct Kind {
        int32_t kind;
        const std::vector<std::string>* names;
        const char* label;
    };
    const Kind order[] = {
        {6, &sp.activated_destroy_planet, "TEXT_TOOLTIP_ABILITY_DESTROY_PLANET_NAME"},
        {1, &sp.activated_slice, "TEXT_ABILITY_SLOT_SLICE"},
        {9, &sp.activated_black_market, "TEXT_ABILITY_SLOT_BLACK_MARKET"},
        {2, &sp.activated_sabotage, "TEXT_ABILITY_SLOT_SABOTAGE"},
        {3, &sp.activated_system_spy, "TEXT_ABILITY_SLOT_SPY"},
        {4, &sp.activated_neutralize_hero, "TEXT_ABILITY_SLOT_NEUTRALIZE_HERO"},
        {5, &sp.activated_siphon_credits, "TEXT_ABILITY_SLOT_SIPHON_CREDITS"},
        {7, &sp.activated_corrupt, "TEXT_ABILITY_SLOT_CORRUPT_PLANET"},
        {8, &sp.activated_remove_corruption, "TEXT_ABILITY_SLOT_REMOVE_CORRUPTION"},
        {10, &sp.activated_hack, "TEXT_ABILITY_SLOT_HACK_SUPER_WEAPON"},
    };
    for (const Kind& k : order)
        if (has(*k.names)) {
            out.kind = k.kind;
            out.label = k.label;
            return out;
        }
    return out;
}

bool GalacticSim::hero_defeated(ObjectHandle hero, PlanetIndex planet) {
    if (!store_->alive(hero) || !is_hero_type(static_cast<uint32_t>(store_->type(hero)))) return false;
    return schedule_hero_respawn(hero, planet, 0.0f);  // 0 -> Default_Hero_Respawn_Time
}

bool GalacticSim::hero_depart(ObjectHandle hero, PlanetIndex planet, float seconds) {
    if (!store_->exists(hero)) return false;
    const bool ok = schedule_hero_respawn(hero, planet, seconds);
    if (store_->alive(hero)) despawn(hero);
    return ok;
}

std::span<const RespawnEntry> GalacticSim::respawns_pending(PlanetIndex planet) const {
    if (!valid_planet(planet)) return {};
    return planets_[planet].respawns;
}

void GalacticSim::service_respawns() {
    for (PlanetIndex i = 0; i < planets_.size(); ++i) {
        if (planets_[i].respawns.empty()) continue;
        std::vector<RespawnEntry> due;
        auto& list = planets_[i].respawns;
        for (size_t k = 0; k < list.size();) {
            if (list[k].due <= frame_) {
                due.push_back(list[k]);
                list.erase(list.begin() + static_cast<std::ptrdiff_t>(k));
            } else {
                ++k;
            }
        }
        const Vec3 at = planets_[i].position;
        for (const RespawnEntry& e : due) {
            // The owner's planets ordered by 0x3fefc0 relative to the scheduling planet [M: nearest first]; the port
            // orders by squared distance, ties by row [inferred]. First that accepts (0x3f6650 [L]: any owned planet
            // where the type has a galactic role). No owned planet: dropped.
            std::vector<std::pair<float, PlanetIndex>> order;
            for (PlanetIndex r = 0; r < planets_.size(); ++r) {
                if (!planets_[r].is_planet || planets_[r].owner != e.owner) continue;
                const float dx = planets_[r].position.x - at.x, dy = planets_[r].position.y - at.y, dz = planets_[r].position.z - at.z;
                const float d2 = dx * dx + dy * dy + dz * dz;
                order.push_back({d2, r});
            }
            std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            for (const auto& [d2, r] : order) {
                (void)d2;
                last_spawn_ = {};
                if (!create_unit(e.owner, r, e.type)) continue;
                emit_special(GalacticEventKind::HeroRespawned, e.owner, r, last_spawn_, e.type, 0, -1);
                break;
            }
        }
    }
}

// ---- command (event 13) -----------------------------------------------------------------------------------------------

RejectReason GalacticSim::special_command(int32_t player, const commands::EventData& ev) {
    SpecialPayload pl;
    if (!read_special_payload(ev, pl)) return RejectReason::Unhandled;  // kind 6 / others: the host's hooks
    // Execute guard (0x4b4d70 prologue) [H]: skipped while a galactic battle is pending (the galactic pause).
    if (paused()) return RejectReason::NotAllowed;
    const ObjectHandle ph = pl.planet <= 0x7FFFFFFFu ? store_->find(static_cast<objects::ObjectId>(pl.planet)) : ObjectHandle{};
    const PlanetIndex planet = planet_of(ph);
    if (planet == kInvalidPlanet) return RejectReason::InvalidTarget;
    const ObjectHandle unit = pl.unit <= 0x7FFFFFFFu ? store_->find(static_cast<objects::ObjectId>(pl.unit)) : ObjectHandle{};
    switch (pl.kind) {
    case kSpecialActivate: {
        // Setter 0x4b5320; a fleet: its first member with an accepting Ground_Activated ability at X (0x398670).
        if (!store_->alive(unit) || store_->owner(unit) != player) return RejectReason::InvalidUnit;
        std::vector<ObjectHandle> users;
        const uint32_t f = fleet_of(unit);
        if (f != kNoFleet) {
            if (fleets_[f].planet != planet || fleets_[f].moving) return RejectReason::InvalidTarget;
            for (ObjectHandle m : fleets_[f].contents) {
                if (!store_->alive(m)) continue;
                for (uint32_t ai : special_type(m).triggers()) {
                    const SpecialAbilityDef& a = special_def(ai);
                    if (a.style == ActivationStyle::GroundActivated && ability_ready(a, player, static_cast<uint32_t>(store_->type(m))) && special_accepts(a, m, player, planet)) {
                        users.push_back(m);
                        break;
                    }
                }
                if (!users.empty()) break;
            }
        } else {
            if (location_of(unit) != planet) return RejectReason::InvalidTarget;  // [port] the unit must be there
            users.push_back(unit);
        }
        if (users.empty()) return RejectReason::NotAllowed;
        bool accepted = false;
        ground_activated_trigger(users.front(), planet, &accepted);
        return accepted ? RejectReason::None : RejectReason::NotAllowed;
    }
    case kSpecialBlackMarket: {
        const uint32_t item = special().find_item(pl.item_crc);
        if (item == kNoIndex) return RejectReason::Malformed;
        return bm_execute_purchase(player, planet, unit, item, pl.amount, pl.seconds);
    }
    case kSpecialSabotage: {
        const ObjectHandle s = pl.structure <= 0x7FFFFFFFu ? store_->find(static_cast<objects::ObjectId>(pl.structure)) : ObjectHandle{};
        return sabotage_execute_structure(player, planet, unit, s, pl.amount, pl.seconds);
    }
    case kSpecialHack: return hack_execute(player, planet, unit, pl.amount);
    case kSpecialNeutralize: {
        // 0x4b4d70 case 3: the candidate's cost list becomes one entry (the q8 price), the respawn times are re-read from
        // q5, then 0x616740 runs for a neutralizer that is at a planet.
        NeutralizeCandidate c;
        c.object = static_cast<int32_t>(pl.structure);
        c.type = pl.type;
        c.space = pl.space;
        c.eligible = pl.eligible;
        c.siphon = pl.siphon;
        c.owner_respawn = pl.seconds;
        c.target_respawn = pl.target_seconds;
        c.terms.emplace_back(NeutralizeTerm::Base, pl.amount);
        return neutralize_execute(player, planet, unit, c);
    }
    case kSpecialSlice: {
        // Execute 0x4b4d70 case 2: price q8, chance q5 (without the x1000) and R q5 re-quantized locally (COMMANDS 3.2).
        if (!valid_player(player)) return RejectReason::InvalidPlayer;
        if (!store_->alive(unit) || store_->owner(unit) != player) return RejectReason::InvalidUnit;
        if (pl.type >= rules_->types.size()) return RejectReason::Malformed;
        SliceEntry e;
        e.type = pl.type;
        e.price = commands::requantize(kQuantAmount, pl.amount);
        e.chance = commands::requantize(kQuantDuration, pl.chance);
        if (e.price > players_[static_cast<size_t>(player)].account.credits) return RejectReason::CannotAfford;
        slice_execute(player, planet, unit, e, commands::requantize(kQuantDuration, pl.seconds), pl.only_one);
        return RejectReason::None;
    }
    default: return RejectReason::Unhandled;
    }
}

// ---- CRC --------------------------------------------------------------------------------------------------------------

bool GalacticSim::special_state_default() const {
    for (const PlayerState& p : players_) {
        if (!p.bm_purchased.empty() || p.bm_tutorial || p.sabotage_tutorial || !p.locked_types.empty() ||
            !p.production_disabled.empty())
            return false;
        for (int32_t c : p.corruptions_completed)
            if (c != 0) return false;
    }
    for (const PlanetState& p : planets_)
        if (p.sabotage_count != 0 || !p.respawns.empty()) return false;
    return true;
}

void GalacticSim::hash_special(StateHasher& h) const {
    h.u32(0x50345331u);  // section marker "P4S1"
    for (const PlayerState& p : players_) {
        h.u32(static_cast<uint32_t>(p.bm_purchased.size()));
        for (uint32_t i : p.bm_purchased) h.u32(i < special().items.size() ? special().items[i].name_crc : i);
        h.boolean(p.bm_tutorial);
        h.boolean(p.sabotage_tutorial);
        for (int32_t c : p.corruptions_completed) h.i32(c);
        h.u32(static_cast<uint32_t>(p.locked_types.size()));
        for (uint32_t t : p.locked_types) h.u32(t);
        h.u32(static_cast<uint32_t>(p.production_disabled.size()));
        for (uint32_t t : p.production_disabled) h.u32(t);
    }
    for (const PlanetState& p : planets_) {
        if (!p.is_planet) continue;
        h.i32(p.sabotage_count);
        h.u32(static_cast<uint32_t>(p.respawns.size()));
        for (const RespawnEntry& e : p.respawns) {
            h.i32(e.due);
            h.u32(e.type);
            h.i32(e.owner);
            h.u8(e.flag);
        }
    }
}

}  // namespace alamo::galactic
