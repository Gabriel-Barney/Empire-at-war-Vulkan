// S9 - unit-ability type enum, its static per-type info table and the special-ability enums
// (legacy docs/re/ABILITIES_HARDPOINTS.md 2.1, 3.1). Pure data, no state.
#pragma once
#include <cstdint>
#include <string_view>

#include "alamo/objects/activation_style.hpp"
#include "alamo/tactical/combat/formulas.hpp"

namespace alamo::tactical::abilities {

using combat::GameMode;

// Per-object arrays are indexed by type 0..0x4c (the info table has 0x4d entries; 0 and 76 unused).
// limit: retail ABILITIES_HARDPOINTS §2.1 (info table 0x4d entries)
inline constexpr uint32_t kAbilitySlots = 0x4d;
// limit: retail ABILITIES_HARDPOINTS §2.1 (UnitAbilityType 0x5dea20)
inline constexpr uint8_t kMaxAbilityType = 75;

// UnitAbilityType (0x5dea20) [H]; LURE = 10 and STUN = 49 per the icon strings (2.1).
enum AbilityType : uint8_t {
    kAbilityNone = 0,
    kDefend = 1,
    kDeploy = 2,
    kInterdict = 3,
    kHarass = 4,
    kBarrage = 5,
    kHunt = 6,
    kSpreadOut = 7,
    kAfterburner = 8,
    kTurbo = 9,
    kLure = 10,
    kRocketAttack = 11,
    kAvoidDanger = 12,
    kForceTelekinesis = 13,
    kForceWhirlwind = 14,
    kForceLightning = 15,
    kFlameThrower = 16,
    kJetPack = 17,
    kCaptureVehicle = 18,
    kTargetedInvulnerability = 19,
    kTargetedHack = 20,
    kTargetedRepair = 21,
    kStickyBomb = 22,
    kAreaEffectStun = 23,
    kAreaEffectHeal = 24,
    kAreaEffectConvert = 25,
    kDistract = 26,
    kCableAttack = 27,
    kFowRevealPing = 28,
    kPowerToWeapons = 29,
    kTractorBeam = 30,
    kEnergyWeapon = 31,
    kMissileShield = 32,
    kInvulnerability = 33,
    kLuckyShot = 34,
    kHarmonicBomb = 35,
    kUntargetedStickyBomb = 36,
    kConcentrateFire = 37,
    kDeployTroopers = 38,
    kSelfDestruct = 39,
    kSprint = 40,
    kIonCannonShot = 41,
    kWeakenEnemy = 42,
    kSpoilerLock = 43,
    kReplenishWingmen = 44,
    kMaximumFirepower = 45,
    kEjectVehicleThief = 46,
    kFireLobbingSuperweapon = 47,
    kStealth = 48,
    kStun = 49,
    kRadioactiveContaminate = 50,
    kBerserker = 51,
    kForceSight = 52,
    kSaberThrow = 53,
    kForceCloak = 54,
    kSuperLaser = 55,
    kLaserDefense = 56,
    kForceConfuse = 57,
    kLeechShields = 58,
    kTacticalBribe = 59,
    kSwapWeapons = 60,
    kClusterBomb = 61,
    kFullSalvo = 62,
    kSensorJamming = 63,
    kPlaceRemoteBomb = 64,
    kDetonateRemoteBomb = 65,
    kInfection = 66,
    kProximityMines = 67,
    kStimPack = 68,
    kDrainLife = 69,
    kBlast = 70,
    kBuzzDroids = 71,
    kShieldFlare = 72,
    kSummon = 73,
    kCorruptSystems = 74,
    kDeploySquad = 75,
};

// Behaviour type ids of column B (OBJECT_RUNTIME 4.3).
inline constexpr int16_t kBehaviorNone = -1;
inline constexpr int16_t kBehaviorDeployTroopers = 0x1c;
inline constexpr int16_t kBehaviorHunt = 0x21;
inline constexpr int16_t kBehaviorLure = 0x23;
inline constexpr int16_t kBehaviorSelfDestruct = 0x43;

// One row of the info table at 0x140b2f2e0 (filled by 0x43fab0) [H]; `defaulted` marks the rows
// that keep the entry constructor's defaults, assumed M1 B-1 X1 U0 F0 apart from the explicit
// fields [M] (open item 1).
struct AbilityTypeInfo {
    const char* name = "";
    uint8_t mode = 1;             // M (+0x20): the per-object active byte is written on (de)activation
    int16_t behavior = kBehaviorNone;  // B (+0x24): implementing behaviour
    uint8_t auto_deactivate = 1;  // X (+0x29): Set_Unit_Ability_Active(off) on expiry
    uint8_t per_unit = 0;         // U (+0x2a): a team container does not aggregate / forward it
    uint8_t force = 0;            // F (+0x2c): blocked while the Force-disable timer runs
    uint8_t defaulted = 0;
};
const AbilityTypeInfo& ability_type_info(uint32_t type);  // out of range -> the row of 0
// Case-insensitive name lookup ("power_to_weapons" is accepted); 0 if unknown.
uint8_t ability_type_from_name(std::string_view name);

using objects::ActivationStyle;
// SAP_Style_Allowed_In_Mode (0x37c270) [H]: 1 always; 2, 9, 10, 11 tactical; 3, 6, 7, 8 galactic;
// 4 space; 5 land; 12 skirmish only.
bool style_allowed(ActivationStyle style, GameMode mode, bool skirmish);
// Styles applied when the unit is added (auras / passive abilities, 3.1 "event triggers") [M].
bool style_automatic(ActivationStyle style);

// Special-ability classes this module implements (the XML element name selects the class).
enum class SpecialClass : uint8_t {
    Unsupported = 0,  // parsed but no behaviour: apply fails, reported in events
#define ALAMO_SPECIAL_CLASS(name, tag) name,
#define ALAMO_SPECIAL_CLASS_OLD(name, tag) name,
#include "alamo/tactical/abilities/special_classes.inc"
#undef ALAMO_SPECIAL_CLASS
#undef ALAMO_SPECIAL_CLASS_OLD
};
SpecialClass special_class_from_tag(std::string_view element_name);
const char* special_class_name(SpecialClass c);
// OI abilities: the class's SAP service interval (vfunc +0x18, TACTICAL_GAPS §1.4) [H]: 0 never updated, 1 every
// frame, FPS / 10 (integer divide) for Earthquake_Attack / Force_Telekinesis. Galactic / unknown classes: 0.
int32_t special_service_interval(SpecialClass c, uint32_t fps);

}  // namespace alamo::tactical::abilities
