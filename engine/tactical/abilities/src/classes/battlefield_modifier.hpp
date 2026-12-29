#pragma once
namespace alamo::tactical::abilities {

struct BattlefieldModifierFields {
    // <..._Multiplier>, 1 = no entry
    float fow_reveal = 1.0f, reinforcement_time = 1.0f, stealth_duration = 1.0f, capture_time = 1.0f, reinforcement_deploy = 1.0f;
    // tru1 t02 (TRU1_A_RE_ANSWERS A1 step 6): Base_Shield_Upgrade (+0x190) - apply 0x6f02c0 adds an entry keyed by the
    // source to each affected player's base-shield upgrade list (CombatSystem::add_base_shield_upgrade), remove 0x6f13b0
    // deletes it (EL_ / RL_Enhanced_Base_Shield_Upgrade).
    bool base_shield_upgrade = false;
    // Enable_Bombing_Runs (+0x191) / Enable_Special_Weapons (+0x192) / Enable_Planetary_Bombardment (+0x193)
    bool bombing_runs = false, special_weapons = false, bombardment = false;
    bool all_allies = false;  // Apply_To_All_Allies
    bool reverse = false;     // Reverse_Application_Logic: the apply takes the entries away, the remove gives them
};

}  // namespace alamo::tactical::abilities
