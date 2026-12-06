// #805: GameAudioHost::respond, a local order's unit response (legacy docs/re/AUDIO.md 3.3): the order's units, the
// speaking unit and the line it plays. Both builds (unit_response and structure_music are no-ops without engine/audio).
#include "alamo/game/game_audio_host.hpp"

#include <algorithm>

#include "alamo/commands/command.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::game {

namespace {

// A combat unit with kUnitStolenVehicle.
bool stolen_vehicle(const sim::BattleReadView& b, objects::ObjectId id) {
    return b.has_combat_unit(id) && (b.combat_flags(id) & tactical::combat::kUnitStolenVehicle) != 0;
}

// #685 row 2: Tactical_Bribe's apply 0x5b07c0 [H] swaps a converted object's type pointer in place for its
// Conversion_Ability_Changes_To_Enemy type (resolved at type +0x1ad0), each team member to its own. [port] The sim keeps
// the original type: all twelve FoC conversion types are Variant_Of_Existing_Type copies that change only the
// SFXEvent_* voice lines (and Death_SFXEvent_Start_Die), so the port reads the conversion type where those lines are
// read, the unit responses here. A mod whose conversion type changes stats or models does not get them. Deaths keep the
// original type's line.
// ledger: consumes GameObjectType.Conversion_Ability_Changes_To_Enemy
objects::TypeIndex conversion_type(const objects::GameObjectTypes& types, objects::TypeIndex t) {
    if (t == objects::kNone || t >= types.size()) return t;
    std::string_view name = types.get_string(t, "Conversion_Ability_Changes_To_Enemy");
    while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.remove_prefix(1);
    while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.remove_suffix(1);
    if (name.empty()) return t;
    const objects::TypeIndex c = types.resolve_name(name);
    return c == objects::kNone ? t : c;
}

}  // namespace

void GameAudioHost::set_command_rankings(std::string_view text) { command_rankings_ = command_rankings(text); }

void GameAudioHost::respond(const objects::GameObjectTypes& types, const commands::EventData& ev, const OrderWorld& world) {
    using T = commands::EventType;
    UnitResponse kind;
    std::vector<uint32_t> ids;
    const auto selection = [&world] { return std::vector<uint32_t>(world.selection.begin(), world.selection.end()); };
    switch (ev.type()) {
        case T::Select: kind = UnitResponse::Select; ids = ev.ids("ids"); break;
        case T::MoveToPosition: case T::MoveToObject: case T::MoveToRay: case T::MoveToPositionFacing: case T::MoveToRayFacing:
        case T::Facing:  // [port] a facing drag answers like a move
            kind = UnitResponse::Move;
            ids = (ev.type() == T::MoveToPositionFacing || ev.type() == T::Facing) && !ev.ids("units").empty() ? ev.ids("units")
                                                                                                                : selection();
            break;
        case T::Attack: kind = UnitResponse::Attack; ids = ev.ids("attackers").empty() ? selection() : ev.ids("attackers"); break;
        case T::Escort: kind = UnitResponse::Guard; ids = selection(); break;
        // #50 t02 [H]: no Stop response (its only reader 0x447a0 is never called).
        case T::MoveObjectToObject: kind = UnitResponse::FleetMove; ids = {ev.u("object")}; break;
        default: return;
    }
    if (ids.empty() || !world.store) return;
    const objects::ObjectStore& st = *world.store;
    const bool tactical = world.tactical;
    // #62 t07 (the selection add 0x3a1b0 -> 0x44890 [H]): only the object a click newly added to the selection
    // (OrderTranslator::take_click_added) may start its structure music (structure_music): the other selected objects, a
    // box select, a deselect and the HUD / hotkey selects never do. The original also returns early for an object in the
    // retreat set (0x3400c0); a structure never retreats, so that check is left out.
    if (kind == UnitResponse::Select && world.take_click_added)
        if (const uint32_t added = world.take_click_added(); added != 0 && std::find(ids.begin(), ids.end(), added) != ids.end()) {
            const objects::ObjectHandle ah = st.find(static_cast<objects::ObjectId>(added));
            if (st.active(ah) && st.owner(ah) == world.local_player) structure_music(types.name(st.type(ah)), world.alt, world.shift);
        }
    // mcx4 (MCX4_T11_T12_RE_ANSWERS §C3, 0x38290): the best-ranked unit of the selection by
    // Unit_Command_Rankings_By_Category speaks. [port] equal ranks: the lowest id (the port's order before).
    uint32_t id = *std::min_element(ids.begin(), ids.end());
    if (ids.size() > 1 && !command_rankings_.empty()) {
        size_t best = command_rankings_.size() + 1;
        for (const uint32_t c : ids) {
            const objects::ObjectHandle ch = st.find(static_cast<objects::ObjectId>(c));
            if (!st.active(ch)) continue;
            const size_t rank = command_rank(command_rankings_, types.get_string(st.type(ch), "CategoryMask"));
            if (rank < best || (rank == best && c < id)) {
                best = rank;
                id = c;
            }
        }
    }
    objects::ObjectHandle h = st.find(static_cast<objects::ObjectId>(id));
    if (!st.active(h)) return;
    if (kind == UnitResponse::FleetMove || (!tactical && kind == UnitResponse::Select)) {
        // A galactic fleet answers with its first member.
        if (world.galaxy)
            for (const galactic::FleetState& f : world.galaxy->fleets())
                if (f.alive && f.object == h && !f.contents.empty() && st.alive(f.contents.front())) {
                    h = f.contents.front();
                    break;
                }
    }
    const sim::BattleReadView* b = tactical ? world.battle : nullptr;
    // mcx4 t13 (MCX4_T13_RE_ANSWERS "GameObjectType.SFXEvent_Move_Into_Asteroid_Field family"): a local unit's space move
    // whose destination lies in an asteroid field / nebula. [port] point moves and object moves; ray moves read none.
    uint32_t fields = 0;
    if (kind == UnitResponse::Move && tactical && st.owner(h) == world.local_player)
        if (b && b->is_space()) {
            if (ev.type() == T::MoveToPosition || ev.type() == T::MoveToPositionFacing) {
                fields = b->field_kinds_at(ev.f("x"), ev.f("y"));
            } else if (ev.type() == T::MoveToObject) {
                const objects::ObjectHandle th = st.find(static_cast<objects::ObjectId>(ev.u("target")));
                if (st.alive(th)) fields = b->field_kinds_at(st.position(th).x, st.position(th).y);
            }
        }
    // an attack on a hard point (ref2 = 1 + HardPointType, legacy docs/re/COMMANDS.md 2) names its kind for the response.
    const uint32_t ref2 = ev.type() == T::Attack ? ev.u("ref2") : 0u;
    const int32_t hp_kind = ref2 > 0 && ref2 <= 13 ? static_cast<int32_t>(ref2) - 1 : -1;
    // #50 t02 (0x442f0 / 0x44590 [H]): Group_Move / Group_Attack when a tactical move or attack selection counts more than
    // one object that is not a TEAM / FLEET / TRANSPORT; the non-hero-ability variant when the speaker's team's first
    // member (a team speaker: its own first member) has its first or second unit ability active.
    // #327 t03 (0x373820, the resolvers 0x3739a0 / 0x373700 / 0x3738b0 [H]): the resolver's walk from the speaker
    // (resolve_speaker: its exits and the type whose plain line is read first) and an Attack's target type for the
    // SFXEvent_Attack_Override list. [port] retail's parent container (+0x2b0) is the garrison or vehicle-thief holder the
    // speaker is inside (TacticalBattle::contained_by), else the ability system's team container.
    const bool group = tactical && (kind == UnitResponse::Move || kind == UnitResponse::Attack) && group_count(st, ids) > 1;
    bool non_hero = false;
    ResponseResolve resolve;
    // #50 t02 (0x44547 / 0x44753 [H]): a tactical move or attack offers its whole selection to the assist pick; an id
    // that no longer names a live object is a null entry.
    std::vector<AssistCandidate> assist;
    if (b) {
        const objects::ObjectId sid = st.id(h);
        const objects::ObjectId team = b->container_of(sid);
        const std::span<const objects::ObjectId> members = b->members_of(team != tactical::abilities::kNoObject ? team : sid);
        const objects::ObjectId m = members.empty() ? sid : members.front();
        const objects::ObjectHandle mh = st.find(m);
        if (st.exists(mh)) non_hero = non_hero_variant_active(types, st.type(mh), [b, m](uint8_t t) { return b->ability_active(m, t); });
        // the parent container: the garrison / vehicle-thief holder the speaker is inside, else its team [port]
        const objects::ObjectId holder = b->contained_by(sid);
        const objects::ObjectId container_id = holder != objects::kNoObjectId ? holder : team;
        const bool has_container = container_id != objects::kNoObjectId && container_id != tactical::abilities::kNoObject;
        const bool stolen = has_container && stolen_vehicle(*b, container_id);
        resolve = resolve_speaker(st, h, has_container ? st.find(container_id) : objects::ObjectHandle{},
                                  b->members_of(has_container ? container_id : sid), stolen);
        if (ev.type() == T::Attack)
            if (const objects::ObjectHandle th = st.find(static_cast<objects::ObjectId>(ev.u("target"))); st.exists(th))
                resolve.attack_target = st.type(th);
        if (kind == UnitResponse::Move || kind == UnitResponse::Attack) {
            assist.reserve(ids.size());
            for (const uint32_t c : ids) {
                const objects::ObjectHandle ch = st.find(static_cast<objects::ObjectId>(c));
                if (!st.active(ch)) {
                    assist.emplace_back();
                    continue;
                }
                const objects::ObjectId cid = st.id(ch);
                assist.push_back({static_cast<uint64_t>(cid), st.type(ch), b->has_ability(cid, tactical::abilities::kEjectVehicleThief)});
            }
        }
    }
    objects::TypeIndex speaker_type = st.type(h);
    // #685 row 2: a bribed speaker (or one in a bribed team: its members are converted too) speaks its conversion type's lines
    if (b && b->unit_hud_status(st.id(h)).bribed) {
        speaker_type = conversion_type(types, speaker_type);
        resolve.plain_source_type = conversion_type(types, resolve.plain_source_type);
    }
    unit_response(types, speaker_type, static_cast<uint64_t>(st.id(h)), kind, group, tactical ? st.owner(h) : -1, fields, hp_kind,
                  non_hero, assist, resolve);
}

}  // namespace alamo::game
