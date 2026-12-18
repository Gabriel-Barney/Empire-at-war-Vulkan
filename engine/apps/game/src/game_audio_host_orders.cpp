// #805 / #1914 (05c): GameAudioHost::respond, a local order's unit response (legacy docs/re/AUDIO.md 3.3): the order's
// units, the speaking unit and the line it plays. Tactical orders read from immutable CopiedOrderFacts captured at tick
// time (plus current local modifiers alt, shift, selection, take_click_added) so local feedback fires on the input frame
// without live simulation reads. Both builds (unit_response and structure_music are no-ops without engine/audio).
#include "alamo/game/game_audio_host.hpp"

#include <algorithm>
#include <optional>

#include "alamo/commands/command.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/render/galactic/galactic_panel_snapshot.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::game {

namespace {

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
    if (ids.empty()) return;

    const bool tactical = world.copied ? world.copied->tactical : world.tactical;
    if (tactical) {
        // #1914 (05c): tactical order feedback runs strictly on immutable CopiedOrderFacts + current local modifiers.
        // Legacy callers that still pass store/battle are adapted into CopiedOrderFacts once at entry.
        std::optional<CopiedOrderFacts> adapted;
        const CopiedOrderFacts* facts = world.copied;
        if (!facts) {
            if (!world.store) return;
            adapted.emplace(capture_order_facts(*world.store, world.battle, types, world.local_player));
            facts = &*adapted;
        }
        const int32_t local_player = world.local_player >= 0 ? world.local_player : facts->local_player;
        // #62 t07 (the selection add 0x3a1b0 -> 0x44890 [H]): only the object a click newly added to the selection
        // (OrderTranslator::take_click_added) may start its structure music (structure_music): the other selected
        // objects, a box select, a deselect and the HUD / hotkey selects never do.
        if (kind == UnitResponse::Select && world.take_click_added)
            if (const uint32_t added = world.take_click_added(); added != 0 && std::find(ids.begin(), ids.end(), added) != ids.end())
                if (const CopiedOrderUnit* au = facts->find(added); au && au->active && au->owner == local_player)
                    structure_music(types.name(au->type), world.alt, world.shift);

        // mcx4 (MCX4_T11_T12_RE_ANSWERS §C3, 0x38290): the best-ranked unit of the selection by
        // Unit_Command_Rankings_By_Category speaks. [port] equal ranks: the lowest id.
        uint32_t id = *std::min_element(ids.begin(), ids.end());
        if (ids.size() > 1 && !command_rankings_.empty()) {
            size_t best = command_rankings_.size() + 1;
            for (const uint32_t c : ids) {
                const CopiedOrderUnit* cu = facts->find(c);
                if (!cu || !cu->active) continue;
                const size_t rank = command_rank(command_rankings_, types.get_string(cu->type, "CategoryMask"));
                if (rank < best || (rank == best && c < id)) {
                    best = rank;
                    id = c;
                }
            }
        }
        const CopiedOrderUnit* speaker = facts->find(id);
        if (!speaker || !speaker->active) return;
        if (facts->retreating_player >= 0 && speaker->owner == facts->retreating_player) {
            ++stats_.excluded;
            return;
        }

        // mcx4 t13 (MCX4_T13_RE_ANSWERS "GameObjectType.SFXEvent_Move_Into_Asteroid_Field family"): a local unit's
        // space move whose destination lies in an asteroid field / nebula. [port] point moves and object moves; ray moves read none.
        uint32_t fields = 0;
        if (kind == UnitResponse::Move && speaker->owner == local_player && facts->space) {
            if (ev.type() == T::MoveToPosition || ev.type() == T::MoveToPositionFacing) {
                fields = facts->field_kinds_at(ev.f("x"), ev.f("y"));
            } else if (ev.type() == T::MoveToObject) {
                if (const CopiedOrderUnit* tu = facts->find(ev.u("target")); tu && tu->alive)
                    fields = facts->field_kinds_at(tu->position.x, tu->position.y);
            }
        }

        // an attack on a hard point (ref2 = 1 + HardPointType, legacy docs/re/COMMANDS.md 2) names its kind for the response.
        const uint32_t ref2 = ev.type() == T::Attack ? ev.u("ref2") : 0u;
        const int32_t hp_kind = ref2 > 0 && ref2 <= 13 ? static_cast<int32_t>(ref2) - 1 : -1;

        size_t group_n = 0;
        for (const uint32_t c : ids)
            if (const CopiedOrderUnit* cu = facts->find(c); cu && cu->counts_for_group) ++group_n;
        const bool group = (kind == UnitResponse::Move || kind == UnitResponse::Attack) && group_n > 1;
        const bool non_hero = speaker->non_hero_ability;

        ResponseResolve resolve;
        resolve.exit = static_cast<ResponseResolve::Exit>(speaker->resolve_exit);
        resolve.plain_source_type = speaker->resolve_plain_source_type;
        if (ev.type() == T::Attack)
            if (const CopiedOrderUnit* tu = facts->find(ev.u("target"))) resolve.attack_target = tu->type;

        std::vector<AssistCandidate> assist;
        if (kind == UnitResponse::Move || kind == UnitResponse::Attack) {
            assist.reserve(ids.size());
            for (const uint32_t c : ids) {
                const CopiedOrderUnit* cu = facts->find(c);
                if (!cu || !cu->active) {
                    assist.emplace_back();
                    continue;
                }
                assist.push_back({static_cast<uint64_t>(cu->id), cu->type, cu->vehicle_thief});
            }
        }

        objects::TypeIndex speaker_type = speaker->type;
        // #685 row 2: a bribed speaker (or one in a bribed team: its members are converted too) speaks its conversion type's lines.
        if (speaker->bribed) {
            speaker_type = conversion_type(types, speaker_type);
            resolve.plain_source_type = conversion_type(types, resolve.plain_source_type);
        }
        unit_response(types, speaker_type, static_cast<uint64_t>(speaker->id), kind, group, speaker->owner, fields, hp_kind,
                      non_hero, assist, resolve);
        return;
    }

    // #1936 (18b): Galactic order response path from immutable copied GalacticPanelSnapshot (zero live reads).
    if (world.galactic_panels) {
        const render::GalacticPanelSnapshot& gp = *world.galactic_panels;
        auto find_obj = [&](uint32_t oid, uint32_t& out_type, int32_t& out_owner) -> bool {
            if (oid == 0) return false;
            for (const auto& fl : gp.fleets.fleets) {
                if (fl.id == oid) {
                    out_type = fl.type;
                    out_owner = fl.owner;
                    return true;
                }
                for (const auto& m : fl.members) {
                    if (m.id == oid) {
                        out_type = m.type;
                        out_owner = m.owner;
                        return true;
                    }
                }
            }
            for (const auto& p : gp.planets.planets) {
                if (p.id == oid) {
                    out_type = p.type;
                    out_owner = p.owner;
                    return true;
                }
                for (const auto& s : p.structures) {
                    if (s.id == oid) {
                        out_type = s.type;
                        out_owner = s.owner;
                        return true;
                    }
                }
                for (const auto& u : p.surface) {
                    if (u.id == oid) {
                        out_type = u.type;
                        out_owner = u.owner;
                        return true;
                    }
                }
            }
            return false;
        };
        if (kind == UnitResponse::Select && world.take_click_added)
            if (const uint32_t added = world.take_click_added();
                added != 0 && std::find(ids.begin(), ids.end(), added) != ids.end()) {
                uint32_t atype = galactic::kNoIndex;
                int32_t aowner = -1;
                if (find_obj(added, atype, aowner) && aowner == world.local_player && atype < types.size())
                    structure_music(types.name(static_cast<objects::TypeIndex>(atype)), world.alt, world.shift);
            }
        uint32_t id = *std::min_element(ids.begin(), ids.end());
        if (ids.size() > 1 && !command_rankings_.empty()) {
            size_t best = command_rankings_.size() + 1;
            for (const uint32_t c : ids) {
                uint32_t ctype = galactic::kNoIndex;
                int32_t cowner = -1;
                if (!find_obj(c, ctype, cowner) || ctype >= types.size()) continue;
                const size_t rank = command_rank(command_rankings_, types.get_string(static_cast<objects::TypeIndex>(ctype), "CategoryMask"));
                if (rank < best || (rank == best && c < id)) {
                    best = rank;
                    id = c;
                }
            }
        }
        uint32_t speaker_id = id;
        uint32_t speaker_type = galactic::kNoIndex;
        int32_t speaker_owner = -1;
        if (!find_obj(id, speaker_type, speaker_owner)) return;
        if (kind == UnitResponse::FleetMove || kind == UnitResponse::Select) {
            if (const auto* fl = gp.fleets.find_fleet(id); fl && !fl->members.empty()) {
                speaker_id = fl->members.front().id;
                speaker_type = fl->members.front().type;
            }
        }
        if (speaker_type >= types.size()) return;
        unit_response(types, static_cast<objects::TypeIndex>(speaker_type), static_cast<uint64_t>(speaker_id), kind,
                      false, -1, 0u, -1, false, {}, {});
        return;
    }

    // Legacy galactic order response path (fallback for tests passing store/galaxy directly).
    if (!world.store) return;
    const objects::ObjectStore& st = *world.store;
    if (kind == UnitResponse::Select && world.take_click_added)
        if (const uint32_t added = world.take_click_added(); added != 0 && std::find(ids.begin(), ids.end(), added) != ids.end()) {
            const objects::ObjectHandle ah = st.find(static_cast<objects::ObjectId>(added));
            if (st.active(ah) && st.owner(ah) == world.local_player) structure_music(types.name(st.type(ah)), world.alt, world.shift);
        }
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
    if (kind == UnitResponse::FleetMove || kind == UnitResponse::Select) {
        // A galactic fleet answers with its first member.
        if (world.galaxy)
            for (const galactic::FleetState& f : world.galaxy->fleets())
                if (f.alive && f.object == h && !f.contents.empty() && st.alive(f.contents.front())) {
                    h = f.contents.front();
                    break;
                }
    }
    unit_response(types, st.type(h), static_cast<uint64_t>(st.id(h)), kind, false, -1, 0u, -1, false, {}, {});
}

}  // namespace alamo::game
