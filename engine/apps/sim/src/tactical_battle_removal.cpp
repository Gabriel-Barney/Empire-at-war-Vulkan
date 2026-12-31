#include "tactical_battle_internal.hpp"
#include "alamo/sim/reinforcement.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/galactic/special_data.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"

namespace alamo::sim {

// ---- end human order API ---------------------------------------------------------------------------------------------

TacticalBattle::RemovalPolicy TacticalBattle::removal_policy(RemovalCause cause) const {
    // The table of #819 (alamo_sim_unit_removal_tests), cause by cause as the seven sites did it before #820.
    using D = RemovalDestroy;
    RemovalPolicy p;
    switch (cause) {
        case RemovalCause::Death:  // the store object goes before hover / movement; abilities: the combat tick removes the dead
            p.hangar = p.hover = p.movement = p.object_removed = p.damage_tracking = true;
            p.destroy = D::Early;
            break;
        case RemovalCause::Retreat:  // [port] with an end hold the map stays on screen: the ship is gone, not left frozen there
            p.retreat = p.hangar = p.abilities = p.movement = p.object_removed = p.damage_tracking = true;
            p.destroy = cfg_.end_hold_frames > 0 ? D::Last : D::None;
            break;
        case RemovalCause::SilentKill:
            p.hangar = p.abilities = p.hover = p.movement = p.object_removed = true;
            p.destroy = D::Last;
            break;
        case RemovalCause::PadSale:
            p.abilities = true;
            p.destroy = D::Last;
            break;
        case RemovalCause::GarrisonKill:
            p.movement = true;
            p.destroy = D::Early;
            break;
        case RemovalCause::HyperspaceDeath:
        case RemovalCause::HyperspaceRetreat:  // the mover went at the jump order (hyperspace_out)
            p.retreat = cause == RemovalCause::HyperspaceRetreat;
            p.abilities = p.damage_tracking = true;
            p.destroy = D::LastIfAlive;
            break;
        case RemovalCause::PadReplace:  // the site destroys the object after the finished one is spawned
            p.abilities = true;
            break;
    }
    return p;
}

void TacticalBattle::remove_unit(TacticalMode& mode, Unit& u, RemovalCause cause, const std::function<void()>& before_destroy,
                                 const std::function<void()>& before_container) {
    const RemovalPolicy p = removal_policy(cause);
    objects::ObjectStore& st = mode.primary();
    if (p.retreat) {
        u.retreated = true;
    } else {
        u.alive = false;
        --parts_[u.participant].alive;
    }
    const Vec3 at = p.hover ? st.position(u.h) : Vec3{}, face = p.hover ? st.facing(u.h) : Vec3{};  // before the store removal
    if (p.hangar) {
        rm_note(u.id, RemovalStep::Hangar);
        hg_unit_removed(u.id);  // hangars: carrier / launched ship / station contents; engine loops forgotten
    }
    if (p.abilities) {
        rm_note(u.id, RemovalStep::Abilities);
        abilities_->remove(u.id);  // the combat unit too
    }
    if (before_destroy) before_destroy();
    if (p.destroy == RemovalDestroy::Early) {
        rm_note(u.id, RemovalStep::Destroy);
        mode.destroy(u.h);
    }
    if (p.hover) {
        rm_note(u.id, RemovalStep::Hover);
        s4_hover_death(u.id, at, face);  // s78n t20 batch 2: before the mover (and its hover state) goes
    }
    if (p.movement) {
        rm_note(u.id, RemovalStep::Movement);
        (void)movement_->remove_unit(u.id);  // the mover; for a unit without one, a registered mine obstacle (s78n t23 step 0)
        if (!u.movable && p.object_removed) {
            rm_note(u.id, RemovalStep::ObjectRemoved);
            movement_->object_removed(u.id);  // s78f review: fighter formation blocks naming a station / structure
        }
    }
    if (p.damage_tracking && u.tracked) {
        rm_note(u.id, RemovalStep::DamageTracking);
        damage_tracking_.disable(u.id);
    }
    if (before_container) before_container();
    rm_note(u.id, RemovalStep::Container);
    unit_gone(mode, u);
    if (p.destroy == RemovalDestroy::Last || (p.destroy == RemovalDestroy::LastIfAlive && st.alive(u.h))) {
        rm_note(u.id, RemovalStep::Destroy);
        mode.destroy(u.h);
    }
}

void TacticalBattle::unit_gone(TacticalMode& mode, Unit& u) {
    if (u.container == kNoContainer) return;
    Container& c = teams_.containers[u.container];
    if (c.alive > 0) --c.alive;
    if (c.alive == 0 && !c.removed) {
        c.removed = true;
        if (movement_) (void)movement_->remove_unit(c.id);  // a squad container's own mover
        // battle host: the container leaves with its last member (ref2 t04 review: a Despawn is no loss)
        bt_.record_removal({c.owner, c.type, c.type, u.retreated || story_state_.despawning});
        hg_unit_removed(c.id);  // hangars: a launched squadron container is gone
        abilities_->remove(c.id);
        mode.primary().destroy(c.h);
    }
}

void TacticalBattle::service_damage_tracking() {
    // Behaviour service step of DAMAGE_TRACKING (object service order is irrelevant: per-object state only).
    for (Unit& u : units_) {
        if (!u.tracked || !u.alive || u.retreated || frame_ < u.dt_next) continue;
        damage_tracking_.service(u.id, catalog_->threat_decay_step());
        u.dt_next = frame_ + kDamageTrackingInterval;
    }
}

void TacticalBattle::finish(int32_t winner, uint8_t victory, int32_t retreated) {
    finished_ = true;
    result_.winner = winner;
    result_.victory = victory;
    result_.retreated = retreated;
    result_.destroyed.clear();
    result_.survivors.clear();
    result_.starbase_destroyed = false;
    result_.landed.clear();
    for (uint32_t pi = 0; pi < parts_.size(); ++pi) {
        const Participant& p = parts_[pi];
        if (p.built || !p.deployed || p.spawned == 0) continue;  // battle host: pad objects have no galactic object
        if (!space_ && p.owner == req_.info.attacker) result_.landed.push_back(p.galactic);
        if (p.alive > 0) {
            // mcx4 t05 (legacy docs/re/MCX4_RE_ANSWERS_TACTICAL.md §9 / §13): a company whose dead members include one with
            // Respawn_Whole_Team_When_Killed loses the whole team at the battle end (0x48eb10's TRANSPORT branch kills
            // every active content, then the company), so the galaxy removes it and schedules its respawn.
            if (p.starbase) continue;
            std::vector<uint32_t> dead;
            for (const Unit& u : units_)
                if (u.participant == pi && !u.alive && !u.retreated) dead.push_back(u.type);
            if (flies_as_transport(p)) {  // #2147: the members aboard the lost ships
                std::vector<uint32_t> aboard;
                for (const galactic::CompanyShip& ship : galactic::company_ships(*rules_, p.type, participant_members(p)))
                    if (const auto it = std::find(dead.begin(), dead.end(), ship.type); it != dead.end()) {
                        dead.erase(it);
                        aboard.insert(aboard.end(), ship.members.begin(), ship.members.end());
                    }
                dead = std::move(aboard);
            }
            if (galactic::company_team_lost(*rules_, p.type, dead)) {
                result_.destroyed.push_back(p.galactic);
            } else if (!dead.empty() && rules_->type(p.type).company) {
                // mcx4 t22 (§13, the battle end 0x2b5360 removes the members marked lost): the survivors are the spawned
                // member list less one entry per dead member. [port] a squadron (Squadron_Units) comes back whole: the
                // space end 0x2b4660 refills it unless its alive share is below Squadron_Refill_Threshold, whose default
                // was not read (MCX4_GAL2_RE_ANSWERS Q4).
                std::vector<uint32_t> left = participant_members(p);
                for (const uint32_t t : dead)
                    if (const auto it = std::find(left.begin(), left.end(), t); it != left.end()) left.erase(it);
                result_.survivors.emplace_back(p.galactic, std::move(left));
            }
            continue;
        }
        if (p.starbase) result_.starbase_destroyed = true;
        else result_.destroyed.push_back(p.galactic);
    }
    // #757: contents lost with a host that died after its side's retreat (a Pending one too: the battle ends before the
    // next release pass). Inside and Pending records otherwise keep their galactic unit; Released ones are participants.
    for (ContainedUnit& c : contained_) {
        if (c.state == ContainedState::Pending && contents_swept(c)) c.state = ContainedState::Lost;
        if (c.state != ContainedState::Lost) continue;
        const objects::ObjectHandle g = galaxy_->store().find(c.galactic);
        if (galaxy_->store().alive(g) && std::find(result_.destroyed.begin(), result_.destroyed.end(), g) == result_.destroyed.end())
            result_.destroyed.push_back(g);
    }
    bt_battle_end();  // battle host: lead object / super-weapon step 4 (TACTICAL_GAPS §4.8)
    // battle host: every unit / container still on the map (or retreated) leaves the mode alive, ascending id.
    for (const Unit& u : units_)
        if (u.alive) bt_.record_removal({parts_[u.participant].owner, u.type, recorded_type(u), true});
    for (const Container& c : teams_.containers)
        if (!c.removed) bt_.record_removal({c.owner, c.type, c.type, true});
}

// --- P4 sim (owner: galactic agent): tactical_battle.hpp stop_for_auto_resolve ---
bool TacticalBattle::stop_for_auto_resolve(int32_t player) {
    // Gate (P4_SIM_SYSTEMS §9.3 step 1): the retreat coordinator's "can retreat" check for the player = 0, i.e. the
    // checks of request_retreat: a side, not finished, retreat allowed (countdown), no retreat running.
    if (retreat_block(player) != 0) return false;
    finish(kNoPlayer, galactic::kVictoryAllDestroyed, kNoPlayer);
    return true;
}

// --- end P4 sim ---

// --- P4 tactical: tactical_battle.hpp black_market_blocked_abilities ---
std::vector<uint32_t> black_market_blocked_abilities(const ta::AbilityData& data, const galactic::GalacticSim& galaxy,
                                                     int32_t player) {
    // The galactic item lists hold special_name_crc (the name as written); the tactical side matches name_crc.
    std::vector<uint32_t> out;
    for (const ta::AbilityObjectDesc& o : data.objects)
        for (const ta::UnitAbilityRecord& r : o.unit_abilities)
            if (r.must_be_bought_on_black_market && !r.gui_activated_ability_name.empty() &&
                !galaxy.bm_allows_unit_ability(player, galactic::special_name_crc(r.gui_activated_ability_name), true))
                out.push_back(r.gui_name_crc);
    for (const ta::SpecialAbilityDesc& s : data.specials)
        if (s.must_be_bought_on_black_market && !s.name.empty() &&
            !galaxy.bm_allows_special_ability(player, galactic::special_name_crc(s.name), true))
            out.push_back(s.name_crc);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// --- end P4 tactical ---

std::vector<TacticalBattle::RemovalRecord> TacticalBattle::unit_losses() const {
    std::vector<RemovalRecord> out;
    for (const RemovalRecord& r : bt_.removal_records()) {
        if (r.survived) continue;
        const bool team = std::any_of(teams_.containers.begin(), teams_.containers.end(), [&r](const Container& c) { return c.type == r.object_type; });
        if (!team) out.push_back(r);
    }
    return out;
}

bool TacticalBattle::victory_relevant(uint32_t type) {
    const objects::GameObjectTypes& types = catalog_->types();
    if (type >= types.size()) return false;
    if (queries_.vr_cache.size() != types.size()) queries_.vr_cache.assign(types.size(), 0);
    uint8_t& c = queries_.vr_cache[type];
    if (c == 0) {
        const auto t = static_cast<objects::TypeIndex>(type);
        const bool r = types.get(t, objects::tags::Victory_Relevant) || types.get(t, space_ ? objects::tags::Space_Victory_Relevant : objects::tags::Land_Victory_Relevant);
        c = r ? 2 : 1;
    }
    return c == 2;
}

}  // namespace alamo::sim
