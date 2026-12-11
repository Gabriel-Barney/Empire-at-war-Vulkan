#include "alamo/ui/hud_abilities.hpp"

#include <algorithm>

#include "alamo/core/ascii.hpp"
#include "alamo/ui/targeting.hpp"

#ifdef ALAMO_UI_HAVE_ABILITIES
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#endif

namespace alamo::ui {

std::string ability_icon(uint8_t t) {
    if (t == 0) return {};
#ifdef ALAMO_UI_HAVE_ABILITIES
    using namespace tactical::abilities;
    // [inferred] The original's per-type table holds the icon names; only i_sa_lure / i_sa_stun are confirmed
    // (ABILITIES_HARDPOINTS 2.1). The rest pair each type with the closest i_sa_* name in MT_CommandBar.
    switch (t) {
        case kDefend: return "i_sa_defend_mode.tga";
        case kHarass: return "i_sa_strike.tga";
        case kBarrage: return "i_sa_barrage_area.tga";
        case kAfterburner:
        case kTurbo: return "i_sa_power_to_engines.tga";
        case kAvoidDanger: return "i_sa_evasive_maneuvers.tga";
        case kForceTelekinesis: return "i_sa_force_push.tga";
        case kForceWhirlwind: return "i_sa_force_crush.tga";
        case kForceLightning: return "i_sa_force_lighting.tga";  // spelled so in the atlas
        case kJetPack: return "i_sa_jetpack_jump.tga";
        case kCaptureVehicle: return "i_sa_capture_vehicles.tga";
        case kTargetedInvulnerability:
        case kInvulnerability: return "i_sa_force_protect.tga";
        case kTargetedHack: return "i_sa_hack_turret.tga";
        case kTargetedRepair: return "i_sa_repair_vehicle.tga";
        case kAreaEffectStun: return "i_sa_stun.tga";
        case kAreaEffectHeal: return "i_sa_area_heal.tga";
        case kAreaEffectConvert: return "i_sa_force_confuse.tga";
        case kDistract: return "i_sa_cover_me.tga";
        case kCableAttack: return "i_sa_tow_cable_attack.tga";
        case kFowRevealPing: return "i_sa_sensor_ping.tga";
        case kEnergyWeapon:
        case kSuperLaser: return "i_sa_fire_energy_weapon.tga";
        case kMissileShield: return "i_sa_missile_jamming.tga";
        case kUntargetedStickyBomb: return "i_sa_sticky_bomb.tga";
        case kConcentrateFire: return "i_sa_all_ships_concentrate_fire.tga";
        case kDeployTroopers: return "i_sa_deploy_stormtroopers.tga";
        case kSpoilerLock: return "i_sa_s_foil_mode.tga";
        case kReplenishWingmen: return "i_sa_join_me.tga";
        case kEjectVehicleThief: return "i_sa_undeploy.tga";
        case kFireLobbingSuperweapon: return "i_sa_ion_cannon_shot.tga";
        case kRadioactiveContaminate: return "i_sa_contaminate.tga";
        default: break;
    }
    std::string n = ability_type_info(t).name;
    if (n.empty()) return {};
    ascii_lower_in_place(n);
    return "i_sa_" + n + ".tga";
#else
    return {};
#endif
}

#ifdef ALAMO_UI_HAVE_ABILITIES
void group_abilities(const AbilityQuery& query, const SelectedGroup& g, std::vector<HudAbility>& out) {
    using tactical::abilities::kMaxAbilityType;
    for (uint32_t t = 1; t <= kMaxAbilityType; ++t) {
        const auto type = static_cast<uint8_t>(t);
        bool any = false;
        std::string alternate;  // t42: Alternate_Icon_Name of the first member's record (hud_abilities.hpp)
        std::string alt_name, alt_desc;  // that record's Alternate_Name_Text / Alternate_Description_Text
        bool have_record = false;
        HudAbility a;
        a.ability_type = type;
        a.recharge = 0.0f;
        a.enabled = false;
        for (const uint32_t uid : g.ids) {
            const auto state = query(static_cast<int32_t>(uid), type);
            if (!state) continue;
            any = true;
            if (alternate.empty()) alternate = state->icon;
            if (!have_record && state->has_record) {
                have_record = true;
                alt_name = state->name;
                alt_desc = state->description;
            }
            a.active = a.active || state->active;
            a.autofire = a.autofire || state->autofire;
            a.enabled = a.enabled || state->enabled;
            a.recharge = std::max(a.recharge, state->recharge);
        }
        if (!any) continue;
        const TargetKind k = ability_target_kind(type);
        a.targeted = k != TargetKind::None;
        a.target_kind = static_cast<uint8_t>(k);
        a.icon = alternate.empty() ? ability_icon(type) : std::move(alternate);
        // the MasterTextFile pair TEXT_TOOLTIP_ABILITY_<type>_NAME / _DESCRIPTION; mcx4 t14 (MCX4_PRES_RE_ANSWERS_2
        // Q5, tooltip 0x2f3e20): the first member's record's Alternate_Name_Text / Alternate_Description_Text replace each
        // key when set. Two keys: two lines.
        if (const std::string_view n = tactical::abilities::ability_type_info(type).name; !n.empty() && n != "NONE") {
            // ledger: consumes Unit_Ability.Alternate_Name_Text
            const std::string name_key = alt_name.empty() ? "TEXT_TOOLTIP_ABILITY_" + std::string(n) + "_NAME" : alt_name;
            // ledger: consumes Unit_Ability.Alternate_Description_Text
            const std::string desc_key = alt_desc.empty() ? "TEXT_TOOLTIP_ABILITY_" + std::string(n) + "_DESCRIPTION" : alt_desc;
            a.tooltip_key = name_key + " " + desc_key;
            a.name_key = name_key;
        }
        out.push_back(std::move(a));
    }
}

void overhead_ability_icons(const AbilityQuery& query, uint32_t unit, std::string (&out)[2]) {
    SelectedGroup g;
    g.ids = {unit};
    std::vector<HudAbility> abilities;
    group_abilities(query, g, abilities);
    for (size_t s = 0; s < 2; ++s) {
        const bool on = s < abilities.size() && abilities[s].active && abilities[s].recharge >= 1.0f;
        out[s] = on ? abilities[s].icon : std::string();
    }
}
#endif

}  // namespace alamo::ui
