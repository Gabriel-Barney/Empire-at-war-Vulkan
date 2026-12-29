// The special-ability classes: ALAMO_SPECIAL_CLASS(name, XML element name), in SpecialClass order (records hold the number).
// A line makes the enum value SpecialClass::name, its element name and its row of the rules table, k<name>Rules, which the
// class's module under src/classes/ defines: a line without a module does not link.
// Sections: n.n is legacy docs/re/ABILITIES_HARDPOINTS.md, §n.n is legacy docs/re/TACTICAL_GAPS.md.
// ALAMO_SPECIAL_CLASS_OLD: the class's rules are still in the switches of ability_special.cpp and ability_classes*.cpp.
ALAMO_SPECIAL_CLASS_OLD(TractorBeam, "Tractor_Beam_Attack_Ability")  // 3.2
ALAMO_SPECIAL_CLASS_OLD(IonCannonShot, "Ion_Cannon_Shot_Attack_Ability")  // 3.3
ALAMO_SPECIAL_CLASS_OLD(LuckyShot, "Lucky_Shot_Attack_Ability")  // 3.4
ALAMO_SPECIAL_CLASS_OLD(ConcentrateFire, "Concentrate_Fire_Attack_Ability")  // 3.5
ALAMO_SPECIAL_CLASS_OLD(EnergyWeapon, "Energy_Weapon_Attack_Ability")  // 3.6
ALAMO_SPECIAL_CLASS_OLD(Stealth, "Stealth_Ability")  // 3.7
ALAMO_SPECIAL_CLASS_OLD(SensorJamming, "Sensor_Jamming_Ability")  // 3.8
ALAMO_SPECIAL_CLASS_OLD(LaserDefense, "Laser_Defense_Ability")  // 3.10
ALAMO_SPECIAL_CLASS_OLD(RedirectBlaster, "Redirect_Blaster_Ability")  // 4.6, TACTICAL_COMBAT 3.8
ALAMO_SPECIAL_CLASS_OLD(AbsorbBlaster, "Absorb_Blaster_Ability")  // 4.6 [L]
ALAMO_SPECIAL_CLASS_OLD(ForceSight, "Force_Sight_Ability")  // FOG_OF_WAR §3.3
ALAMO_SPECIAL_CLASS_OLD(CombatBonus, "Combat_Bonus_Ability")  // TACTICAL_COMBAT §4.3
ALAMO_SPECIAL_CLASS_OLD(EnhanceDefense, "Enhance_Defense_Ability")  // TACTICAL_COMBAT §5.4.4 3c
ALAMO_SPECIAL_CLASS_OLD(BattlefieldModifier, "Battlefield_Modifier_Ability")  // §2.3.11
ALAMO_SPECIAL_CLASS_OLD(ForceHealing, "Force_Healing_Ability")  // §2.3.1
ALAMO_SPECIAL_CLASS(Berserker, "Berserker_Ability")  // §2.3.2
ALAMO_SPECIAL_CLASS_OLD(ProximityMines, "Proximity_Mines_Ability")  // §2.3.3
ALAMO_SPECIAL_CLASS_OLD(Earthquake, "Earthquake_Attack_Ability")  // §2.3.4
ALAMO_SPECIAL_CLASS_OLD(Telekinesis, "Force_Telekinesis_Ability")  // §2.3.4
ALAMO_SPECIAL_CLASS_OLD(GrenadeAttack, "Grenade_Attack_Ability")  // §2.3.5
ALAMO_SPECIAL_CLASS_OLD(ForceLightning, "Force_Lightning_Ability")  // §2.3.6
ALAMO_SPECIAL_CLASS_OLD(ForceWhirlwind, "Force_Whirlwind_Ability")  // §2.3.7
ALAMO_SPECIAL_CLASS_OLD(StunWave, "Stun_Ability")  // §2.3.7
ALAMO_SPECIAL_CLASS_OLD(ForceConfuse, "Force_Confuse_Ability")  // §2.3.7
ALAMO_SPECIAL_CLASS_OLD(ArcSweep, "Arc_Sweep_Attack_Ability")  // §2.3.8
ALAMO_SPECIAL_CLASS_OLD(GenericAttack, "Generic_Attack_Ability")  // §2.3.8
ALAMO_SPECIAL_CLASS_OLD(EatAttack, "Eat_Attack_Ability")  // §2.3.8
ALAMO_SPECIAL_CLASS_OLD(SuperLaser, "Super_Laser_Ability")  // §2.3.9
ALAMO_SPECIAL_CLASS_OLD(DrainLife, "Drain_Life_Ability")  // §2.3.10
ALAMO_SPECIAL_CLASS_OLD(LeechShields, "Leech_Shields_Ability")
ALAMO_SPECIAL_CLASS_OLD(Blast, "Blast_Ability")
ALAMO_SPECIAL_CLASS_OLD(ForceCloak, "Force_Cloak_Ability")
ALAMO_SPECIAL_CLASS_OLD(Hack, "Hack_Ability")
ALAMO_SPECIAL_CLASS_OLD(Repair, "Repair_Ability")
ALAMO_SPECIAL_CLASS_OLD(VehicleThief, "Vehicle_Thief_Ability")
ALAMO_SPECIAL_CLASS_OLD(MaximumFirepower, "Maximum_Firepower_Attack_Ability")
ALAMO_SPECIAL_CLASS_OLD(EnableAbility, "Enable_Ability")
ALAMO_SPECIAL_CLASS_OLD(BasePower, "Base_Power_Ability")  // §7.3
ALAMO_SPECIAL_CLASS_OLD(RetreatPrevention, "Retreat_Prevention_Ability")  // §1.5 [M]
ALAMO_SPECIAL_CLASS_OLD(TacticalBribe, "Tactical_Bribe_Ability")  // §2.3.12
ALAMO_SPECIAL_CLASS_OLD(CorruptSystems, "Corrupt_Systems_Ability")
ALAMO_SPECIAL_CLASS_OLD(BuzzDroids, "Buzz_Droids_Ability")
ALAMO_SPECIAL_CLASS_OLD(Summon, "Summon_Ability")
ALAMO_SPECIAL_CLASS_OLD(Spawn, "Spawn_Ability")
ALAMO_SPECIAL_CLASS_OLD(ClusterBomb, "Cluster_Bomb_Ability")
ALAMO_SPECIAL_CLASS_OLD(RemoteBomb, "Remote_Bomb_Ability")
ALAMO_SPECIAL_CLASS_OLD(FlameThrower, "Personal_Flame_Thrower_Ability")
ALAMO_SPECIAL_CLASS_OLD(ShieldFlare, "Shield_Flare_Ability")
ALAMO_SPECIAL_CLASS_OLD(Infection, "Infection_Ability")
ALAMO_SPECIAL_CLASS_OLD(Radioactive, "Radioactive_Contaminate_Ability")
ALAMO_SPECIAL_CLASS_OLD(SaberThrow, "Saber_Throw_Ability")
ALAMO_SPECIAL_CLASS_OLD(WeaponSwap, "Permanent_Weapon_Swap_Ability")
ALAMO_SPECIAL_CLASS_OLD(Weatherproof, "Weatherproof_Ability")  // §7.4
ALAMO_SPECIAL_CLASS_OLD(CancelSpecial, "Cancel_Special_Ability")
ALAMO_SPECIAL_CLASS_OLD(Cable, "Cable_Ability")
// Starbase_Upgrade_Ability (legacy docs/re/STATION_HANGARS_SOUND.md §1.1, update 0x70ec20): the skirmish station upgrade. Service
// interval 2 (first due = synced Get_Int(now, now + 2) at the SAP init); on the first service it asks the host for
// the station's Next_Level_Base (SpawnPurpose::StationUpgrade) and then for the upgrade object's silent removal
// (AbilityEventKind::RemoveSilently), whether or not a station was found. One-shot.
ALAMO_SPECIAL_CLASS_OLD(StarbaseUpgrade, "Starbase_Upgrade_Ability")
// tru3 t05 (SKIRMISH_SETUP §2.4 "Garrison_Upgrade_Ability" [H]): apply 0x6ffc60 / remove 0x6ffe30, skirmish only
// (0x6ffdb0). Appends the Additional_Garrison_Units types to the owner's (Apply_To_All_Allies: every allied
// player's) skirmish garrison list, the list the start-force re-delivery copies; the remove erases one occurrence of
// each. An aura class (no service).
ALAMO_SPECIAL_CLASS_OLD(GarrisonUpgrade, "Garrison_Upgrade_Ability")
// #1343 (FindWeaknessAbilityClass, update 0x6fb360 [H]): automatic; while the ability has no live marked object it
// marks the enemy unit (applicable categories / types) with the largest type Damage (+0xdec): a permanent Defense
// (list 0) entry of -Damage_Bonus_Percentage set by source (the owner), so allied fire deals 1 + bonus there.
ALAMO_SPECIAL_CLASS_OLD(FindWeakness, "Find_Weakness_Ability")
