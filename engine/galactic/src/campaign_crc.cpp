#include "alamo/galactic/campaign.hpp"
#include "alamo/core/sim_crc.hpp"
#include "galactic_records.hpp"

namespace alamo::galactic {

// ---- CRC ----------------------------------------------------------------------------------------------------

void GalacticSim::hash_state(StateHasher& h) const {
    h.i32(frame_);
    h.i32(pause_);
    h.i32(last_cycle_frame_);
    h.i32(next_cycle_frame_);
    h.i32(cycle_counter_);
    records::Hasher rec(h, *store_, &fleets_);
    for (const auto& p : records_.particles) {
        if (!store_->alive(store_->find(p.parent))) continue;
        h.u32(0x50525431u);  // PRT1
        records::visit(rec, p);
    }
    // the records' CRC fields from the save's field lists (galactic_records.hpp), in the CRC's historical order.
    h.u32(static_cast<uint32_t>(players_.size()));
    for (const PlayerState& p : players_) records::visit(rec, p);
    h.u32(static_cast<uint32_t>(planets_.size()));
    for (const PlanetState& p : planets_) records::visit(rec, p);  // a scenery row: its is_planet byte only
    uint32_t live = 0;
    for (const FleetState& f : fleets_) live += f.alive ? 1u : 0u;
    h.u32(live);
    for (const FleetState& f : fleets_)
        if (f.alive) records::visit(rec, f);
    if (!records_.paid_costs.empty()) {  // #191: hashed only once an object has a paid cost
        h.u32(0x50444331u);  // "PDC1"
        h.u32(static_cast<uint32_t>(records_.paid_costs.size()));
        for (const auto& [id, credits] : records_.paid_costs) {
            h.i32(id);
            h.f32(credits);
        }
    }
    if (!records_.company_survivors.empty()) {  // hashed only once a company lost members
        h.u32(0x43535631u);  // "CSV1"
        h.u32(static_cast<uint32_t>(records_.company_survivors.size()));
        for (const auto& [id, members] : records_.company_survivors) {
            h.i32(id);
            h.u32(static_cast<uint32_t>(members.size()));
            for (const uint32_t m : members) h.u32(m);
        }
    }
    {  // #68: the per-planet tactical upgrade lists, hashed only once a player has an entry
        bool any = false;
        for (const PlayerState& p : players_) any = any || !p.planet_upgrades.empty();
        if (any) {
            h.u32(0x50545531u);  // "PTU1"
            for (const PlayerState& p : players_) {
                h.u32(static_cast<uint32_t>(p.planet_upgrades.size()));
                for (const auto& [planet, t] : p.planet_upgrades) {
                    h.u32(planet);
                    h.u32(t);
                }
            }
        }
    }
    for (size_t pl = 0; pl < planets_.size(); ++pl) {  // #459: only planets with upgrade records (none: no bytes)
        const std::vector<PersistedUpgradeObject>& v = planets_[pl].upgrade_objects;
        if (v.empty()) continue;
        h.u32(0x55504731u);  // "UPG1"
        h.u32(static_cast<uint32_t>(pl));
        h.u32(static_cast<uint32_t>(v.size()));
        for (const PersistedUpgradeObject& r : v) {
            h.u32(r.type);
            h.i32(r.owner);
            h.i32(r.frame);
        }
    }
    if (!special_state_default()) hash_special(h);  // P4 sim (order: special_systems.hpp "CRC")
    if (!diplomacy_state_default()) hash_diplomacy(h);  // relation table + unlocked lists, once touched
    if (!slot_state_default()) hash_slots(h);  // Playtest 3 t07: orbit slots once a command chose one
    if (!oi_state_default()) hash_oi(h);  // OI galactic: stealth bytes, victory claims, max tech, build counts
    if (!reveal_state_default()) hash_reveal(h);  // GRC: local player, auto-reveal, revealed bytes, transitions
    if (!visibility_state_default()) hash_visibility(h);  // GRC 2: stored visibility modifier entries
    if (!galab_state_default()) hash_galab(h);  // galab: planet bonus holders, siphon sources, neutralized counts
    // structure marker memory of live objects only (the save keeps only those, so a loaded session hashes alike)
    uint32_t live_slots = 0;
    for (const StructureSlot& e : records_.structure_slots) live_slots += store_->alive(store_->find(e.object)) ? 1u : 0u;
    if (live_slots != 0) {
        h.u32(0x314C534Du);  // section marker "MSL1"
        h.u32(live_slots);
        for (const StructureSlot& e : records_.structure_slots) {
            if (!store_->alive(store_->find(e.object))) continue;
            h.i32(e.object);
            h.i32(e.slot);
            h.i32(e.marker);
        }
    }
    // #515 fleet-lead flags of live objects only (as the save), absent until a lead is set
    uint32_t live_leads = 0;
    for (const int32_t id : records_.pathfinders) live_leads += store_->alive(store_->find(static_cast<objects::ObjectId>(id))) ? 1u : 0u;
    if (live_leads != 0) {
        h.u32(0x314C4650u);  // section marker "PFL1"
        h.u32(live_leads);
        for (const int32_t id : records_.pathfinders)
            if (store_->alive(store_->find(static_cast<objects::ObjectId>(id)))) h.i32(id);
    }
}

void GalacticSim::register_crc(CrcRegistry& registry, const std::string& prefix, bool include_store) const {
    registry.add(prefix + ".state", [this](StateHasher& h) { hash_state(h); });
    if (include_store) store_->register_crc(registry, prefix + ".objects");
}

}  // namespace alamo::galactic
