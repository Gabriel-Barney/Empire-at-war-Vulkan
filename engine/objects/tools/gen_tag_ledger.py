"""Tag ledger generator (docs/MODS.md "Tag ledger and value semantics").

One row per (class, tag) of retail's XML descriptor tables (docs/re/xml_field_tables.md, through the generated
engine/objects/src/field_schema_table.inc; class = the row's segment owner), with the port's state:

  unread    the port's loader for the class does not keep the tag, and no engine code reads it
  stored    the port keeps the value (a generic store: the typed object view, its sub-object fields, GameConstants,
            the campaign's raw list) but no engine code reads it
  consumed  engine code reads it: a string literal naming the tag in engine source outside the descriptor tables,
            tests, tools and the load report (every typed read goes through an accessor taking the tag name:
            GameObjectTypes::get_*(t, "Tag"), GameConstants::get*("Tag"), XmlNode::child*("Tag"), CampaignDef::raw_value) or
            a typed handle named in code (objects::tags::Tag, alamo/objects/type_tags.hpp),
            a name the code builds from such literals ("Corruption_" + n + "_Type": built_tag_reads),
            or an annotation "// ledger: consumes <Class>.<Tag>" next to an indirect read (a column filled from the
            tag, a struct member set by a loader)
  verified  consumed, and a test carries "// ledger: verifies <Class>.<Tag>" (a test that checks the tag's effect
            against a docs/re spec or a probe)
  retail_unused
            no engine code reads it, and an RE answer found no reader in retail either: the row is in RETAIL_UNUSED
            with the docs/re section that says so (roadmap mcx4). Not an honour gap; the lint counts it as settled.
            A RETAIL_UNUSED row that the code does read, or whose citation is not a docs/re page naming the tag, is
            an error.
  out_of_scope
            no engine code reads it, and the port leaves it out on purpose: the row is in OUT_OF_SCOPE with one of
            the scope reasons of docs/xml-scope.md "Out-of-scope tag-ledger rows" (multiplayer, hardware detection,
            graphic detail levels, debug keys, localised splash / credits). Not an honour gap; shown
            like retail_unused. A row a single-player or skirmish game reads in retail is never out of scope.
  misfiled  no engine code reads it under this class, because the row is a segment error of xml_field_tables.md:
            the descriptor belongs to another class (docs/re/XML_FIELD_TABLE_SEGMENTS.md names the real owner). The
            row is in MISFILED with an engine file that reads the real owner's field; it settles only while that file
            names the tag in a string literal. A misfiled row whose real owner the port does not read stays a gap.

A literal naming a tag that several classes list (72 of the 2,764 tag names) counts for the object type and sub-object
classes (the shared typed readers) and for the other classes the file names (literal_classes).

Other columns: code (parser type code), consumers (how many files read it), spec (a docs/re page that names the tag
in backticks, by a sticky rule: the page the committed ledger cites while it still names the tag, else the
alphabetically first, so a new docs/re page does not rewrite other rows: roadmap ref1 t01), base_uses (how often base
FoC's XML in extracted/foc_data_text.zip writes an element of that name, any class, outside XML comments), tier (1 for
every row until a row says otherwise: TIER_OVERRIDES). corpus_uses / corpus_mods are filled by the corpus runner
(mcx7), not here.

Outputs (both generated, never edited by hand):
  engine/objects/generated/tag_ledger.inc   rows compiled into alamo_objects (objects/tag_ledger.hpp): class, tag,
                                            code, state, spec, base uses, tier. No consumer column: moving
                                            a tag read between files leaves it unchanged
  build/tag-ledger.md                 the human view, with the consumer counts

    python engine/objects/tools/gen_tag_ledger.py            write both
    python engine/objects/tools/gen_tag_ledger.py --allow-regress Class.Tag ...
                                                             write although a row moves consumed -> stored / unread /
                                                             retail_unused / out_of_scope
tools/lint/check_tag_ledger.py imports this module and checks that the committed ledger matches the code.
"""
import argparse
import os
import re
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", "..", ".."))
_LINT_DIR = os.path.join(ROOT, "tools", "lint")
if _LINT_DIR not in sys.path:
    sys.path.insert(0, _LINT_DIR)
import repo_cache  # noqa: E402

ENGINE = os.path.join(ROOT, "engine")
SCHEMA = os.path.join(ENGINE, "objects", "src", "field_schema_table.inc")
OUT_INC = os.path.join(ENGINE, "objects", "generated", "tag_ledger.inc")
OUT_MD = os.path.join(ROOT, "build", "tag-ledger.md")
DOCS_RE = os.path.join(ROOT, "docs", "re")
FOC_ZIP = os.path.join(ROOT, "extracted", "foc_data_text.zip")

STATES = ("unread", "stored", "consumed", "verified", "retail_unused", "out_of_scope", "misfiled")
STATE_ENUM = {"unread": "Unread", "stored": "Stored", "consumed": "Consumed", "verified": "Verified",
              "retail_unused": "RetailUnused", "out_of_scope": "OutOfScope", "misfiled": "Misfiled"}
SETTLED_UNREAD = ("retail_unused", "out_of_scope", "misfiled")  # states of rows nothing reads that are not honour gaps

# Classes whose port loader keeps every tag of an entry, read or not (so an unread tag there is "stored"):
#   * the typed object view keeps every descriptor field of GameObjectType / SpaceProp / HeroUnit, and the raw store
#     keeps every element below a type, so the ability / action sub-object fields are kept too;
#   * data::GameConstants keeps every child of <GameConstants>; CampaignDef::raw every child of a campaign.
# Every other class has a loader that reads named tags only.
GENERIC_STORE = {"GameObjectType", "SpaceProp", "HeroUnit", "GameConstants", "Campaign", "Ability_Base"}
SUB_OBJECT_OWNER = re.compile(r"(_Ability|_Action)$|^(Unit_Ability|Hero_Clash|Destroy_Unit)$")

TIER_OVERRIDES = {}  # (class, tag) -> tier, for rows that are distribution-level only (tier 2)

# Rows retail parses but never reads (roadmap mcx4, Gabriel 2026-11-18): (class, tag) -> the docs/re section whose RE
# answer found no reader, as "docs/re/<FILE>.md <section>". The file must exist and name the tag. Class and tag are
# spelled as in docs/re/xml_field_tables.md (matched case-insensitively). Keep the list sorted by class, then tag.
RETAIL_UNUSED = {
    ("Arc_Sweep_Attack_Ability", "Aggressiveness"): "docs/re/xml_reference_index.md Arc_Sweep_Attack_Ability.Aggressiveness",
    ("Arc_Sweep_Attack_Ability", "Focus"): "docs/re/xml_reference_index.md Arc_Sweep_Attack_Ability.Focus",
    ("Attack_Action", "Attack_Accuracy_Modifier"): "docs/re/xml_reference_index.md Attack_Action.Attack_Accuracy_Modifier",
    ("Cable_Ability", "Cable_Fadeout_Time"): "docs/re/xml_reference_index.md Cable_Ability.Cable_Fadeout_Time",
    ("Campaign", "Camera_Distance"): "docs/re/xml_reference_index.md Campaign.Camera_Distance",
    ("Campaign", "Camera_Shift_X"): "docs/re/xml_reference_index.md Campaign.Camera_Shift_X",
    ("Campaign", "Camera_Shift_Y"): "docs/re/xml_reference_index.md Campaign.Camera_Shift_Y",
    ("Decal", "Category"): "docs/re/xml_reference_index.md Decal.Category",
    ("Decal", "Texture_Name"): "docs/re/xml_reference_index.md Decal.Texture_Name",
    ("Decal", "Z_Angle"): "docs/re/xml_reference_index.md Decal.Z_Angle",
    ("Eat_Attack_Ability", "Needs_To_Rotate"): "docs/re/xml_reference_index.md Eat_Attack_Ability.Needs_To_Rotate",
    ("Eat_Attack_Ability", "Rotation_Base_Bone_Name"): "docs/re/xml_reference_index.md Eat_Attack_Ability.Rotation_Base_Bone_Name",
    ("Faction", "Can_Win_By_Destroying_Super_Weapon"): "docs/re/xml_reference_index.md Faction.Can_Win_By_Destroying_Super_Weapon",
    ("Faction", "Carrier_Icon_Name"): "docs/re/xml_reference_index.md Faction.Carrier_Icon_Name",
    ("Faction", "Corruption_Tactical_Build_Pad_Time_Multipliers"): "docs/re/xml_reference_index.md Faction.Corruption_Tactical_Build_Pad_Time_Multipliers",
    ("Faction", "Corvette_Icon_Name"): "docs/re/xml_reference_index.md Faction.Corvette_Icon_Name",
    ("Faction", "Credits_Accumulation_Factor"): "docs/re/xml_reference_index.md Faction.Credits_Accumulation_Factor",
    ("Faction", "Fleet_Icon_Name"): "docs/re/xml_reference_index.md Faction.Fleet_Icon_Name",
    ("Faction", "Frigate_Icon_Name"): "docs/re/xml_reference_index.md Faction.Frigate_Icon_Name",
    ("Faction", "Ground_Base_Icon_Name"): "docs/re/xml_reference_index.md Faction.Ground_Base_Icon_Name",
    ("Faction", "Ground_Transport_Icon_Name"): "docs/re/xml_reference_index.md Faction.Ground_Transport_Icon_Name",
    ("Faction", "Land_Skirmish_Unit_Buy_Credits"): "docs/re/xml_reference_index.md Faction.Land_Skirmish_Unit_Buy_Credits",
    ("Faction", "Land_Surrender_SFXEvent"): "docs/re/xml_reference_index.md Faction.Land_Surrender_SFXEvent",
    ("Faction", "Music_Event_Strategic_Lose"): "docs/re/xml_reference_index.md Faction.Music_Event_Strategic_Lose",
    ("Faction", "Music_Event_Strategic_Win"): "docs/re/xml_reference_index.md Faction.Music_Event_Strategic_Win",
    ("Faction", "Planet_Icon_Offset"): "docs/re/xml_reference_index.md Faction.Planet_Icon_Offset",
    ("Faction", "Planet_Icon_Scale"): "docs/re/xml_reference_index.md Faction.Planet_Icon_Scale",
    ("Faction", "Reinforcements_Requesting_SFXEvent"): "docs/re/xml_reference_index.md Faction.Reinforcements_Requesting_SFXEvent",
    ("Faction", "SFXEvent_Build_Impossible_Location_Blockaded"): "docs/re/xml_reference_index.md Faction.SFXEvent_Build_Impossible_Location_Blockaded",
    ("Faction", "SFXEvent_HUD_Advisor_Urgent"): "docs/re/xml_reference_index.md Faction.SFXEvent_HUD_Advisor_Urgent",
    ("Faction", "SFXEvent_HUD_Base_Shield_Penetrated"): "docs/re/xml_reference_index.md Faction.SFXEvent_HUD_Base_Shield_Penetrated",
    ("Faction", "SFXEvent_HUD_Build_Pad_Captured"): "docs/re/xml_reference_index.md Faction.SFXEvent_HUD_Build_Pad_Captured",
    ("Faction", "SFXEvent_HUD_Build_Pad_Lost"): "docs/re/xml_reference_index.md Faction.SFXEvent_HUD_Build_Pad_Lost",
    ("Faction", "SFXEvent_HUD_Enemy_Base_Shield_Penetrated"): "docs/re/xml_reference_index.md Faction.SFXEvent_HUD_Enemy_Base_Shield_Penetrated",
    ("Faction", "SFXEvent_HUD_Enemy_Special_Weapon_Charging"): "docs/re/xml_reference_index.md Faction.SFXEvent_HUD_Enemy_Special_Weapon_Charging",
    ("Faction", "SFXEvent_HUD_Landing_Zone_Captured"): "docs/re/xml_reference_index.md Faction.SFXEvent_HUD_Landing_Zone_Captured",
    ("Faction", "SFXEvent_HUD_Landing_Zone_Lost"): "docs/re/xml_reference_index.md Faction.SFXEvent_HUD_Landing_Zone_Lost",
    ("Faction", "SFXEvent_HUD_Last_Landing_Zone_Lost"): "docs/re/xml_reference_index.md Faction.SFXEvent_HUD_Last_Landing_Zone_Lost",
    ("Faction", "SFXEvent_HUD_Special_Weapon_Charging"): "docs/re/xml_reference_index.md Faction.SFXEvent_HUD_Special_Weapon_Charging",
    ("Faction", "SFXEvent_Max_Credits_Limit_Reached"): "docs/re/xml_reference_index.md Faction.SFXEvent_Max_Credits_Limit_Reached",
    ("Faction", "Ship_Icon_Name"): "docs/re/xml_reference_index.md Faction.Ship_Icon_Name",
    ("Faction", "Space_Mode_Garrison_Selection_Blob_Material_Name"): "docs/re/xml_reference_index.md Faction.Space_Mode_Garrison_Selection_Blob_Material_Name",
    ("Faction", "Space_Skirmish_Unit_Buy_Credits"): "docs/re/xml_reference_index.md Faction.Space_Skirmish_Unit_Buy_Credits",
    ("Faction", "Space_Surrender_SFXEvent"): "docs/re/xml_reference_index.md Faction.Space_Surrender_SFXEvent",
    ("Faction", "SpeechEvent_Super_Weapon_Enemy_Moving_Into_Range"): "docs/re/xml_reference_index.md Faction.SpeechEvent_Super_Weapon_Enemy_Moving_Into_Range",
    ("Faction", "SpeechEvent_Super_Weapon_Moving_Into_Range"): "docs/re/xml_reference_index.md Faction.SpeechEvent_Super_Weapon_Moving_Into_Range",
    ("Faction", "Squadron_Icon_Name"): "docs/re/xml_reference_index.md Faction.Squadron_Icon_Name",
    ("Faction", "Star_Base_Icon_Name"): "docs/re/xml_reference_index.md Faction.Star_Base_Icon_Name",
    ("Faction", "Text_Nickname_ID"): "docs/re/xml_reference_index.md Faction.Text_Nickname_ID",
    ("Faction", "Vehicle_Icon_Name"): "docs/re/xml_reference_index.md Faction.Vehicle_Icon_Name",
    ("Force_Confuse_Ability", "Confuse_Effect"): "docs/re/xml_reference_index.md Force_Confuse_Ability.Confuse_Effect",
    ("GameConstants", "AI_LandThreatDistanceFactor"): "docs/re/xml_reference_index.md GameConstants.AI_LandThreatDistanceFactor",
    ("GameConstants", "AI_LandThreatTurnRateFactor"): "docs/re/xml_reference_index.md GameConstants.AI_LandThreatTurnRateFactor",
    ("GameConstants", "AI_SpaceThreatDistanceFactor"): "docs/re/xml_reference_index.md GameConstants.AI_SpaceThreatDistanceFactor",
    ("GameConstants", "AI_SpaceThreatTurnRateFactor"): "docs/re/xml_reference_index.md GameConstants.AI_SpaceThreatTurnRateFactor",
    ("GameConstants", "AutomaticAutoResolve"): "docs/re/xml_reference_index.md GameConstants.AutomaticAutoResolve",
    ("GameConstants", "Battle_Pending_Message_Pos_X"): "docs/re/xml_reference_index.md GameConstants.Battle_Pending_Message_Pos_X",
    ("GameConstants", "Battle_Pending_Message_Pos_Y"): "docs/re/xml_reference_index.md GameConstants.Battle_Pending_Message_Pos_Y",
    ("GameConstants", "Camera_Stop_Left"): "docs/re/unused_fields.md GameConstants.Camera_Stop_Left",
    ("GameConstants", "Camera_Stop_Right"): "docs/re/unused_fields.md GameConstants.Camera_Stop_Right",
    ("GameConstants", "Camera_Z_Position"): "docs/re/unused_fields.md GameConstants.Camera_Z_Position",
    ("GameConstants", "CB_Flash_Duration"): "docs/re/xml_reference_index.md GameConstants.CB_Flash_Duration",
    ("GameConstants", "CrouchMoveBlendTime"): "docs/re/xml_reference_index.md GameConstants.CrouchMoveBlendTime",
    ("GameConstants", "Default_Defense_Adjust"): "docs/re/xml_reference_index.md GameConstants.Default_Defense_Adjust",
    ("GameConstants", "Droid_Text_Color"): "docs/re/xml_reference_index.md GameConstants.Droid_Text_Color",
    ("GameConstants", "Event_Message_Default_Font_Name"): "docs/re/xml_reference_index.md GameConstants.Event_Message_Default_Font_Name",
    ("GameConstants", "Event_Message_Default_Font_Size"): "docs/re/xml_reference_index.md GameConstants.Event_Message_Default_Font_Size",
    ("GameConstants", "First_Strike_Extra_Damage_Percent"): "docs/re/xml_reference_index.md GameConstants.First_Strike_Extra_Damage_Percent",
    ("GameConstants", "First_Strike_Particle"): "docs/re/xml_reference_index.md GameConstants.First_Strike_Particle",
    ("GameConstants", "Fleet_Maintenance_Update_Delay_Seconds"): "docs/re/unused_fields.md GameConstants.Fleet_Maintenance_Update_Delay_Seconds",
    ("GameConstants", "Galactic_Zoom_Acceleration"): "docs/re/xml_reference_index.md GameConstants.Galactic_Zoom_Acceleration",
    ("GameConstants", "Galactic_Zoom_In_Station_Offset"): "docs/re/xml_reference_index.md GameConstants.Galactic_Zoom_In_Station_Offset",
    ("GameConstants", "GUI_Hilite_Level"): "docs/re/xml_reference_index.md GameConstants.GUI_Hilite_Level",
    ("GameConstants", "GUI_Planet_Flash_Level"): "docs/re/xml_reference_index.md GameConstants.GUI_Planet_Flash_Level",
    ("GameConstants", "GUI_Tactical_Countdown_Timers_Screen_Spacing"): "docs/re/xml_reference_index.md GameConstants.GUI_Tactical_Countdown_Timers_Screen_Spacing",
    ("GameConstants", "Health_Bar_Scale"): "docs/re/unused_fields.md GameConstants.Health_Bar_Scale",
    ("GameConstants", "In_Game_Message_Default_Font_Name"): "docs/re/xml_reference_index.md GameConstants.In_Game_Message_Default_Font_Name",
    ("GameConstants", "In_Game_Message_Default_Font_Size"): "docs/re/xml_reference_index.md GameConstants.In_Game_Message_Default_Font_Size",
    ("GameConstants", "Income_Redistribution"): "docs/re/GALACTIC_ECONOMY.md GameConstants.Income_Redistribution",
    ("GameConstants", "Land_Health_Bar_Scale"): "docs/re/unused_fields.md GameConstants.Land_Health_Bar_Scale",
    ("GameConstants", "Large_Coin_Stack_Size"): "docs/re/xml_reference_index.md GameConstants.Large_Coin_Stack_Size",
    ("GameConstants", "LoopWaypointLineTextureName"): "docs/re/xml_reference_index.md GameConstants.LoopWaypointLineTextureName",
    ("GameConstants", "Map_Preview_Image_Size"): "docs/re/xml_reference_index.md GameConstants.Map_Preview_Image_Size",
    ("GameConstants", "Max_Galactic_Zoom_Distance"): "docs/re/xml_reference_index.md GameConstants.Max_Galactic_Zoom_Distance",
    ("GameConstants", "Max_Galactic_Zoom_Speed"): "docs/re/xml_reference_index.md GameConstants.Max_Galactic_Zoom_Speed",
    ("GameConstants", "MaxCombatAccuracyAlignmentBonus"): "docs/re/xml_reference_index.md GameConstants.MaxCombatAccuracyAlignmentBonus",
    ("GameConstants", "MaxCombatDamageAlignmentBonus"): "docs/re/xml_reference_index.md GameConstants.MaxCombatDamageAlignmentBonus",
    ("GameConstants", "MaxCombatSensorRangeAlignmentBonus"): "docs/re/xml_reference_index.md GameConstants.MaxCombatSensorRangeAlignmentBonus",
    ("GameConstants", "MaximumSpecialStructuresLand"): "docs/re/xml_reference_index.md GameConstants.MaximumSpecialStructuresLand",
    ("GameConstants", "MaximumSpecialStructuresSpace"): "docs/re/xml_reference_index.md GameConstants.MaximumSpecialStructuresSpace",
    ("GameConstants", "MaxLandFormationFormupFrames"): "docs/re/xml_reference_index.md GameConstants.MaxLandFormationFormupFrames",
    ("GameConstants", "MaxObstacleCostLand"): "docs/re/xml_reference_index.md GameConstants.MaxObstacleCostLand",
    ("GameConstants", "MaxObstacleCostSpace"): "docs/re/xml_reference_index.md GameConstants.MaxObstacleCostSpace",
    ("GameConstants", "Medium_Coin_Stack_Size"): "docs/re/xml_reference_index.md GameConstants.Medium_Coin_Stack_Size",
    ("GameConstants", "Min_Galactic_Zoom_Speed"): "docs/re/xml_reference_index.md GameConstants.Min_Galactic_Zoom_Speed",
    ("GameConstants", "Min_Health_Bar_Scale"): "docs/re/unused_fields.md GameConstants.Min_Health_Bar_Scale",
    ("GameConstants", "MP_Default_Game_Timer"): "docs/re/unused_fields.md GameConstants.MP_Default_Game_Timer",
    ("GameConstants", "MP_Default_Win_Condition"): "docs/re/unused_fields.md GameConstants.MP_Default_Win_Condition",
    ("GameConstants", "MP_Default_Win_Condition_Float_Param"): "docs/re/unused_fields.md GameConstants.MP_Default_Win_Condition_Float_Param",
    ("GameConstants", "MP_Default_Win_Condition_Int_Param"): "docs/re/unused_fields.md GameConstants.MP_Default_Win_Condition_Int_Param",
    ("GameConstants", "ObstacleAreaOverlapForMaxSpace"): "docs/re/xml_reference_index.md GameConstants.ObstacleAreaOverlapForMaxSpace",
    ("GameConstants", "Progressive_Taxation"): "docs/re/GALACTIC_ECONOMY.md GameConstants.Progressive_Taxation",
    ("GameConstants", "RepushDistance"): "docs/re/xml_reference_index.md GameConstants.RepushDistance",
    ("GameConstants", "Skirmish_Buy_Credits"): "docs/re/xml_reference_index.md GameConstants.Skirmish_Buy_Credits",
    ("GameConstants", "SpaceIdlePathCullCoefficient"): "docs/re/xml_reference_index.md GameConstants.SpaceIdlePathCullCoefficient",
    ("GameConstants", "UseLinearCollisionChecks"): "docs/re/xml_reference_index.md GameConstants.UseLinearCollisionChecks",
    ("GameObjectType", "Air_Vehicle_Turret_Target"): "docs/re/xml_reference_index.md GameObjectType.Air_Vehicle_Turret_Target",
    ("GameObjectType", "Apply_Y_Turret_Rotate_To_Axis"): "docs/re/xml_reference_index.md GameObjectType.Apply_Y_Turret_Rotate_To_Axis",
    ("GameObjectType", "Apply_Z_Turret_Rotate_To_Axis"): "docs/re/xml_reference_index.md GameObjectType.Apply_Z_Turret_Rotate_To_Axis",
    ("GameObjectType", "Begin_Turn_Towards_Distance"): "docs/re/xml_reference_index.md GameObjectType.Begin_Turn_Towards_Distance",
    ("GameObjectType", "CanCellStack"): "docs/re/xml_reference_index.md GameObjectType.CanCellStack",
    ("GameObjectType", "Destroyed_Space_Tactical_Map"): "docs/re/unused_fields.md GameObjectType.Destroyed_Space_Tactical_Map",
    ("GameObjectType", "Disallows_Hyperspace_Retreat"): "docs/re/xml_reference_index.md GameObjectType.Disallows_Hyperspace_Retreat",
    ("GameObjectType", "Formation_Priority"): "docs/re/xml_reference_index.md GameObjectType.Formation_Priority",
    ("GameObjectType", "Ground_Infantry_Turret_Target"): "docs/re/xml_reference_index.md GameObjectType.Ground_Infantry_Turret_Target",
    ("GameObjectType", "Ground_Vehicle_Turret_Target"): "docs/re/xml_reference_index.md GameObjectType.Ground_Vehicle_Turret_Target",
    ("GameObjectType", "GUI_Angles"): "docs/re/xml_reference_index.md GameObjectType.GUI_Angles",
    ("GameObjectType", "GUI_Distance"): "docs/re/xml_reference_index.md GameObjectType.GUI_Distance",
    ("GameObjectType", "GUI_Model_Name"): "docs/re/xml_reference_index.md GameObjectType.GUI_Model_Name",
    ("GameObjectType", "GUI_Velocity"): "docs/re/xml_reference_index.md GameObjectType.GUI_Velocity",
    ("GameObjectType", "GUI_X_Rot"): "docs/re/xml_reference_index.md GameObjectType.GUI_X_Rot",
    ("GameObjectType", "Ignore_For_Reoptimization"): "docs/re/unused_fields.md GameObjectType.Ignore_For_Reoptimization",
    ("GameObjectType", "Include_In_UI_Map_Header"):"docs/re/xml_reference_index.md GameObjectType.Include_In_UI_Map_Header",
    ("GameObjectType", "Is_Escort"): "docs/re/xml_reference_index.md GameObjectType.Is_Escort",
    ("GameObjectType", "MinimumPushReturnDistance"): "docs/re/xml_reference_index.md GameObjectType.MinimumPushReturnDistance",
    ("GameObjectType", "Name_Adjust"): "docs/re/xml_reference_index.md GameObjectType.Name_Adjust",
    ("GameObjectType", "Planet_Ability_Name"): "docs/re/xml_reference_index.md GameObjectType.Planet_Ability_Name",
    ("GameObjectType", "Pre_Lit"): "docs/re/xml_reference_index.md GameObjectType.Pre_Lit",
    ("GameObjectType", "Projectile_Acceleration_Per_Frame"): "docs/re/xml_reference_index.md GameObjectType.Projectile_Acceleration_Per_Frame",
    ("GameObjectType", "Projectile_Cause_Invulnerability_Spawn_Effect"): "docs/re/PROJECTILE_SPAWN_EFFECTS.md Which `GameObjectType` projectile effect fields retail reads",
    ("GameObjectType", "Projectile_Combat_Mod_Effect"): "docs/re/PROJECTILE_SPAWN_EFFECTS.md Which `GameObjectType` projectile effect fields retail reads",
    ("GameObjectType", "Projectile_Convert_Enemy_Spawn_Effect"): "docs/re/PROJECTILE_SPAWN_EFFECTS.md Which `GameObjectType` projectile effect fields retail reads",
    ("GameObjectType", "Projectile_Instant_Heal_Spawn_Effect"): "docs/re/PROJECTILE_SPAWN_EFFECTS.md Which `GameObjectType` projectile effect fields retail reads",
    ("GameObjectType", "Projectile_Object_Creation_Particle"): "docs/re/PROJECTILE_SPAWN_EFFECTS.md Which `GameObjectType` projectile effect fields retail reads",
    ("GameObjectType", "Projectile_Weaken_Enemy_Spawn_Effect"): "docs/re/PROJECTILE_SPAWN_EFFECTS.md Which `GameObjectType` projectile effect fields retail reads",
    ("GameObjectType", "Required_Timeline"): "docs/re/xml_reference_index.md GameObjectType.Required_Timeline",
    ("GameObjectType", "SFXEvent_Bombard_Select_Target"): "docs/re/xml_reference_index.md GameObjectType.SFXEvent_Bombard_Select_Target",
    ("GameObjectType", "SFXEvent_Defend"): "docs/re/xml_reference_index.md GameObjectType.SFXEvent_Defend",
    ("GameObjectType", "SFXEvent_Deploy"): "docs/re/xml_reference_index.md GameObjectType.SFXEvent_Deploy",
    ("GameObjectType", "SFXEvent_Move_Opposite"): "docs/re/xml_reference_index.md GameObjectType.SFXEvent_Move_Opposite",
    ("GameObjectType", "SFXEvent_Stop"): "docs/re/xml_reference_index.md GameObjectType.SFXEvent_Stop",
    ("GameObjectType", "SFXEvent_Undeploy"): "docs/re/xml_reference_index.md GameObjectType.SFXEvent_Undeploy",
    ("GameObjectType", "SFXEvent_Unit_Under_Attack"): "docs/re/xml_reference_index.md GameObjectType.SFXEvent_Unit_Under_Attack",
    ("GameObjectType", "Show_Name"): "docs/re/unused_fields.md GameObjectType.Show_Name",
    ("GameObjectType", "Size_Value"): "docs/re/xml_reference_index.md GameObjectType.Size_Value",
    ("GameObjectType", "Space_Full_Stop_Command"): "docs/re/xml_reference_index.md GameObjectType.Space_Full_Stop_Command",
    ("GameObjectType", "SpaceAutoResolveStunRate"): "docs/re/xml_reference_index.md GameObjectType.SpaceAutoResolveStunRate",
    ("GameObjectType", "Tactical_Build_Start_Lower_Z"): "docs/re/xml_reference_index.md GameObjectType.Tactical_Build_Start_Lower_Z",
    ("GameObjectType", "TSW_Post_Music_Wait_Frames"): "docs/re/xml_reference_index.md GameObjectType.TSW_Post_Music_Wait_Frames",
    ("GameObjectType", "Turret_Targets_Air_Vehicles"): "docs/re/xml_reference_index.md GameObjectType.Turret_Targets_Air_Vehicles",
    ("GameObjectType", "Turret_Targets_Anything_Else"): "docs/re/xml_reference_index.md GameObjectType.Turret_Targets_Anything_Else",
    ("GameObjectType", "Turret_Targets_Ground_Infantry"): "docs/re/xml_reference_index.md GameObjectType.Turret_Targets_Ground_Infantry",
    ("GameObjectType", "Turret_Targets_Ground_Vehicles"): "docs/re/xml_reference_index.md GameObjectType.Turret_Targets_Ground_Vehicles",
    ("Infection_Ability", "Shoot_Anim"): "docs/re/xml_reference_index.md Infection_Ability.Shoot_Anim",
    ("Laser_Defense_Ability", "Lightning_Effect_Name"): "docs/re/xml_reference_index.md Laser_Defense_Ability.Lightning_Effect_Name",
    ("LightSource", "Blob_Color"): "docs/re/xml_reference_index.md LightSource.Blob_Color",
    ("LightSource", "Blob_Intensity"): "docs/re/xml_reference_index.md LightSource.Blob_Intensity",
    ("Spawn_Ability", "Self_Destruct_Radius"): "docs/re/xml_reference_index.md Spawn_Ability.Self_Destruct_Radius",
    ("Tractor_Beam_Attack_Ability", "Damage_Application_Time_In_Secs"): "docs/re/xml_reference_index.md Tractor_Beam_Attack_Ability.Damage_Application_Time_In_Secs",
}

# Rows the port leaves out on purpose (Gabriel 2026-11-18): (class, tag) -> scope reason. Each reason
# is a bold label in SCOPE_RECORD's SCOPE_SECTION, which ties it to the scope decision it follows from. Retail runs
# skirmish as a multiplayer game type, so an "_MP" row that a skirmish reads (bounties, extra players, the setup
# defaults) is not out of scope; neither is a row single player reads (Campaign.Is_Multiplayer filters the campaign
# lists). Keep the list sorted by class, then tag.
SCOPE_RECORD = "docs/xml-scope.md"
SCOPE_SECTION = "Out-of-scope tag-ledger rows"
SCOPE_REASONS = ("multiplayer", "hardware detection", "graphic detail levels", "debug keys", "localised splash / credits")
_MP, _HW, _GFX, _DBG, _LOC = SCOPE_REASONS
OUT_OF_SCOPE = {
    ("Campaign", "Is_Quickmatch_Allowed"): _MP,
    ("Faction", "Debug_Ground_Structures"): _DBG,
    ("Faction", "Multiplayer_Beacon_Type"): _MP,
    # MCX4_T13_RE_ANSWERS "SFXEvent_Beacon_Placed": only the R_ / E_Multiplayer_Beacon types (Faction.Multiplayer_Beacon_Type) carry it
    ("GameObjectType", "SFXEvent_Beacon_Placed"): _MP,
    # docs/re/stored_gameobject_rows.md (#726): only R_Multiplayer_Beacon carries them; read by place-beacon 0x436540
    ("GameObjectType", "Beacon_Lifetime_In_Secs"): _MP,
    ("GameObjectType", "Beacon_Radar_Map_Event_Name"): _MP,
    ("Faction", "SFXEvent_HUD_Tactical_Victory_Near"): _MP,  # MCX4_T13_RE_ANSWERS: overrun reveal, game types 1 / 2 / 4 only
    ("Faction", "Multiplayer_Campaign_Heroes"): _MP,
    # docs/re/CINEMATIC_ANIMATION_EVENT.md (#729): read only by command event 26, which FoC posts nowhere (replay /
    # network decode only); the story scripts use Lua Play_Animation("Cinematic", ...) instead
    ("GameObjectType", "Cinematic_Anim_Index"): _MP,
    ("GameObjectType", "Cinematic_Anim_Blend_Seconds"): _MP,
    ("GameObjectType", "Cinematic_Anim_Speed"): _MP,
    ("GameObjectType", "Pause_During_Cinematic_Anim"): _MP,
    ("Faction", "SFXEvent_Player_Taunt"): _MP,
    ("GameConstants", "Battle_Pending_Timeout_Seconds"): _MP,  # GALACTIC_DIALOGS §1.1: MP banner countdown only
    ("GameConstants", "Debug_Hot_Key_Load_Campaign"): _DBG,
    ("GameConstants", "Debug_Hot_Key_Load_Map"): _DBG,
    ("GameConstants", "Debug_Hot_Key_Load_Map_Script"): _DBG,
    ("GameConstants", "Display_Bink_Movie_Frames"): _DBG,  # MCX4_T14_RE_ANSWERS: debug Bink frame-counter overlay
    ("GameConstants", "Distribute_Credit_Quantum"): _MP,
    ("GameConstants", "Japanese_ST_Line_Percent"): _LOC,
    ("GameConstants", "Localized_Menu_Overlay"): _LOC,
    ("GameConstants", "Localized_Splash_Screen"): _LOC,
    ("GameConstants", "Localized_UK_English_Splash_Screen"): _LOC,
    ("GameConstants", "Message_Of_The_Day_URL"): _MP,
    ("GameConstants", "Quickmatch_Map_Exclusion_List"): _MP,
    ("GameConstants", "Radar_Colorize_Multiplayer_Enemy"): _MP,
    ("GameConstants", "Radar_Multiplayer_Enemy_Color"): _MP,
    ("GameConstants", "ShouldDisplayPotentialPath"): _DBG,
    ("GameConstants", "ShouldDisplayPredictionPaths"): _DBG,
    ("GameConstants", "ShouldDisplaySyncedPaths"): _DBG,
    ("GameConstants", "ShowUnitAIPlanAttachment"): _DBG,
    ("GameConstants", "SyncedFrameInterval"): _MP,
    ("GameObjectType", "No_Reflection_Below_Detail_Level"): _GFX,
    ("GameObjectType", "No_Refraction_Below_Detail_Level"): _GFX,
    ("GameObjectType", "SFXEvent_Debug_Test_Loop"): _DBG,
    ("GraphicDetailLevel", "DynamicLighting"): _GFX,
    ("GraphicDetailLevel", "EnvironmentDetail"): _GFX,
    ("GraphicDetailLevel", "HeatDistortions"): _GFX,
    ("GraphicDetailLevel", "MeshDetail"): _GFX,
    ("GraphicDetailLevel", "ParticleDetail"): _GFX,
    ("GraphicDetailLevel", "ScreenAALevel"): _GFX,
    ("GraphicDetailLevel", "ScreenResolutionHeight"): _GFX,
    ("GraphicDetailLevel", "ScreenResolutionWidth"): _GFX,
    ("GraphicDetailLevel", "ShaderDetailLevel"): _GFX,
    ("GraphicDetailLevel", "ShadowDetail"): _GFX,
    ("GraphicDetailLevel", "ShadowVolumes"): _GFX,
    ("GraphicDetailLevel", "SoftShadows"): _GFX,
    ("GraphicDetailLevel", "TextureMipLevel"): _GFX,
    ("GraphicDetailLevel", "WaterDetailLevel"): _GFX,
    ("HardwareConfiguration", "CPUSpeed"): _HW,
    ("HardwareConfiguration", "DefaultGraphicDetailLevel"): _HW,
    ("HardwareConfiguration", "DeviceIDListHEX"): _HW,
    ("HardwareConfiguration", "FillRateMpsPS13"): _HW,
    ("HardwareConfiguration", "FillRateMpsPS14"): _HW,
    ("HardwareConfiguration", "FillRateMpsPS20"): _HW,
    ("HardwareConfiguration", "GraphicDetailSettingName"): _HW,
    ("HardwareConfiguration", "PixelShaderVersionHEX"): _HW,
    ("HardwareConfiguration", "TextureMemory"): _HW,
    ("HardwareConfiguration", "VendorIDHEX"): _HW,
    ("HardwareConfiguration", "VertexRateMvsVS11"): _HW,
    ("HardwareConfiguration", "VertexShaderVersionHEX"): _HW,
}

# Source files that name tags without reading them for the game: the descriptor tables themselves, reports, tests,
# tools, generated tables, vendored code.
EXCLUDED_PARTS = ("/tests/", "/tools/", "/third_party/", "/generated/", "/test_support/")
EXCLUDED_FILES = {
    "engine/objects/src/field_schema_table.inc",
    "engine/objects/src/sub_object_names.inc",
    "engine/objects/src/behavior_classes.inc",
    "engine/objects/src/coverage.cpp",
    "engine/lua/src/binding_table.inc",
    "engine/apps/game/src/mod_check.cpp",
}
SOURCE_EXT = (".cpp", ".hpp", ".h", ".inc")
TAG_HANDLE = re.compile(r"(?<![A-Za-z0-9_])tags::([A-Za-z0-9_]+)")  # typed handle reads
ANNOTATION = re.compile(r"ledger:\s*(consumes|verifies)\s+([A-Za-z0-9_]+)\.([A-Za-z0-9_\-\.]+)")
ROW = re.compile(r'\{"([^"]+)", (0x[0-9a-fA-F]+), (0x[0-9a-fA-F]+), "([^"]*)", (\d+)')


def rel(path):
    return os.path.relpath(path, ROOT).replace("\\", "/")


def schema_rows():
    """[(class, tag, code)] in document order, first row of each (class, tag lower)."""
    out, seen = [], set()
    for line in repo_cache.read_text(SCHEMA, encoding="utf-8", errors="strict").splitlines():
        m = ROW.match(line)
        if not m:
            continue
        tag, code, owner = m.group(1), int(m.group(2), 16), m.group(4)
        key = (owner, tag.lower())
        if key in seen:
            continue
        seen.add(key)
        out.append((owner, tag, code))
    return out


_SCAN_TOKEN_RE = re.compile(
    r'//[^\n]*|/\*[\s\S]*?(?:\*/|\Z)|"(?:\\[\s\S]|[^"\\\n])*(?:"|(?=\n|\Z))|\'(?:\\[\s\S]|[^\'\\\n])*(?:\'|(?=\n|\Z))'
)
_CLASS_WORD_RE = {}


def _record_gap_lines(gap, line, code_lines):
    if not gap:
        return line
    if "\n" not in gap:
        if not gap.isspace():
            code_lines.add(line)
        return line
    parts = gap.split("\n")
    for idx, part in enumerate(parts):
        if part and not part.isspace():
            code_lines.add(line + idx)
    return line + len(parts) - 1


def _is_raw_string_quote(text, ms):
    if ms <= 0 or text[ms - 1] != "R":
        return False
    r_idx = ms - 1
    if r_idx == 0:
        return True
    prev = text[r_idx - 1]
    return not (prev.isalnum() or prev == "_") or text[max(0, r_idx - 2):r_idx] in ("u8", "8") or prev in "uUL"


def scan_source(text, concat=None, need_meta=True):
    """(literals, comments, code_lines): string literals (not raw strings), comment texts with their line, and the
    set of line numbers that hold code outside comments. `concat` (optional list) gets (literal, after '+', before '+')
    for every literal, for tag names the code builds by concatenation (built_tag_reads)."""
    lits, comments, code_lines = [], [], set()
    n = len(text)
    pos, line = 0, 1
    while True:
        m = _SCAN_TOKEN_RE.search(text, pos)
        if m is None:
            if need_meta and pos < n:
                _record_gap_lines(text[pos:], line, code_lines)
            return lits, comments, code_lines
        ms = m.start()
        if need_meta and ms > pos:
            line = _record_gap_lines(text[pos:ms], line, code_lines)
        c = text[ms]
        if c == "/":
            s = m.group(0)
            if need_meta:
                comments.append((line, s))
                if len(s) >= 2 and s[1] == "*":
                    line += s.count("\n")
            pos = m.end()
        elif c == '"':
            if _is_raw_string_quote(text, ms):
                k = text.find("(", ms + 1)
                delim = text[ms + 1:k] if k >= 0 else ""
                end = text.find(")" + delim + '"', k + 1) if k >= 0 else -1
                j = n if end < 0 else end + len(delim) + 2
                if need_meta:
                    code_lines.add(line)
                    line += text.count("\n", ms, j)
                pos = j
                continue
            s = m.group(0)
            lit = s[1:-1] if len(s) >= 2 and s.endswith('"') else s[1:]
            lits.append((line, lit))
            if concat is not None:
                k = ms - 1
                while k >= 0 and text[k] in " \t\r\n":
                    k -= 1
                r_idx = m.end()
                while r_idx < n and text[r_idx] in " \t\r\n":
                    r_idx += 1
                concat.append((lit, k >= 0 and text[k] == "+", r_idx < n and text[r_idx] == "+"))
            if need_meta:
                code_lines.add(line)
                line += s.count("\n")
            pos = m.end()
        else:  # "'"
            if ms > 0 and text[ms - 1].isdigit():
                if need_meta:
                    code_lines.add(line)
                pos = ms + 1
                continue
            if need_meta:
                code_lines.add(line)
                line += m.group(0).count("\n")
            pos = m.end()


def _build_tag_index(by_tag):
    by_prefix4, by_suffix4 = {}, {}
    for tag in by_tag:
        if len(tag) >= 4:
            by_prefix4.setdefault(tag[:4], []).append(tag)
            by_suffix4.setdefault(tag[-4:], []).append(tag)
    return by_prefix4, by_suffix4


def built_tag_reads(concat, by_tag, tag_index=None):
    """Tags (lower case) a file reads under a name it builds: "Corruption_" + n + "_Type", "Starting_Spawned_Units_Tech_"
    + n, faction + "_Victory_Conditions". A tag counts when it starts with a literal followed by '+' (4+ characters) and
    the rest is digits or ends with a literal of the file preceded by '+'; or ends with a literal preceded by '+' that
    starts with '_' and has 11+ characters; or is exactly a literal of the file followed by such a suffix literal
    (read("Tractor_Beam") ... p + "_Texture")."""
    prefixes = {s.lower() for s, _, after in concat if after and len(s) >= 4}
    suffixes = {s.lower() for s, before, _ in concat if before and len(s) >= 3}
    long_suffixes = {x for x in suffixes if x.startswith("_") and len(x) >= 11}
    if not prefixes and not suffixes:
        return set()
    out = set()
    words = {s.lower() for s, _, _ in concat if len(s) >= 4}
    for w in words:
        for x in suffixes:
            if x.startswith("_") and w + x in by_tag:
                out.add(w + x)
    if prefixes or long_suffixes:
        by_prefix4, by_suffix4 = _build_tag_index(by_tag) if tag_index is None else tag_index
        for p in prefixes:
            plen = len(p)
            for tag in by_prefix4.get(p[:4], ()):
                if tag.startswith(p) and len(tag) > plen:
                    if tag[plen:].isdigit() or any(tag.endswith(x) and len(tag) >= plen + len(x) for x in suffixes):
                        out.add(tag)
        for x in long_suffixes:
            xlen = len(x)
            for tag in by_suffix4.get(x[-4:], ()):
                if tag.endswith(x) and len(tag) > xlen:
                    out.add(tag)
    return out


def engine_sources():
    for path in repo_cache.walk_files(ROOT, "engine", (), SOURCE_EXT):
        yield os.fspath(path)


def shared_reader_class(cls):
    """The classes the shared typed readers serve: the object type view and its sub-objects (abilities, actions)."""
    return cls in GENERIC_STORE or bool(SUB_OBJECT_OWNER.search(cls))


def _class_word_re(cls):
    rx = _CLASS_WORD_RE.get(cls)
    if rx is None:
        rx = re.compile(r"(?<![A-Za-z0-9])" + re.escape(cls) + r"s?(?![A-Za-z0-9])", re.IGNORECASE)
        _CLASS_WORD_RE[cls] = rx
    return rx


def literal_classes(classes, text, file_cache=None):
    """The classes a literal naming a tag counts for. One class lists the tag: that class. Several do (Type, Radius,
    Damage_Amount, ...): the shared-reader classes, plus the others the file names, so a "Type" in a perception file
    does not make CommandBarComponent.Type consumed. A standalone class read under a shared name without its class name
    in the file needs a "// ledger: consumes" note."""
    if len(classes) <= 1:
        return classes
    out = []
    for c in classes:
        if shared_reader_class(c):
            out.append(c)
            continue
        if file_cache is not None and c in file_cache:
            matched = file_cache[c]
        else:
            matched = _class_word_re(c).search(text) is not None
            if file_cache is not None:
                file_cache[c] = matched
        if matched:
            out.append(c)
    return out


def engine_texts():
    """(path relative to the root, text) of every engine source file, in sorted order."""
    for path in engine_sources():
        yield rel(path), repo_cache.read_text(path, encoding="utf-8", errors="replace")


def find_consumers(rows, exact_only=frozenset(), sources=None, *, by_site=False):
    """Returns (consumers, verifiers, problems): consumers[(class, tag lower)] = set of files; verifiers likewise from
    test annotations. With by_site, consumers are (file, line) pairs, line zero for inferred concatenations.
    problems = annotation errors (unknown row, no code next to it). Rows in `exact_only` (the
    RETAIL_UNUSED keys) count only literals and annotations, not names guessed from concatenation (built_tag_reads):
    an RE answer outweighs that heuristic ("Music_Event_" + ... + "_Super_Weapon" is no read of
    Can_Win_By_Destroying_Super_Weapon). `sources` [(path, text)] replaces the engine tree (the lint selftest)."""
    by_tag = {}
    for cls, tag, _ in rows:
        by_tag.setdefault(tag.lower(), []).append(cls)
    tag_index = _build_tag_index(by_tag)
    known = {(cls, tag.lower()) for cls, tag, _ in rows}
    consumers, verifiers, problems = {}, {}, []
    for r, text in (engine_texts() if sources is None else sources):
        is_test = "/tests/" in r
        excluded = r in EXCLUDED_FILES or any(p in r for p in EXCLUDED_PARTS)
        has_ledger = "ledger:" in text
        if not has_ledger and excluded:
            continue
        has_tags_handle = "tags::" in text
        concat = []
        lits, comments, code_lines = scan_source(text, concat, need_meta=by_site or has_ledger or has_tags_handle)
        file_class_cache = {}
        if not excluded:
            for ln, s in lits:
                low = s.lower()
                cls_list = by_tag.get(low)
                if cls_list:
                    for cls in literal_classes(cls_list, text, file_class_cache):
                        consumers.setdefault((cls, low), set()).add((r, ln) if by_site else r)
            # a typed handle read (objects::tags::Name, alamo/objects/type_tags.hpp) in code names the tag too
            if has_tags_handle:
                for ln, line in enumerate(text.splitlines(), 1):
                    if ln not in code_lines or "tags::" not in line:
                        continue
                    for m in TAG_HANDLE.finditer(line.partition("//")[0]):
                        low = m.group(1).lower()
                        if low in by_tag:
                            for cls in literal_classes(by_tag[low], text, file_class_cache):
                                consumers.setdefault((cls, low), set()).add((r, ln) if by_site else r)
            for tag in built_tag_reads(concat, by_tag, tag_index):
                for cls in literal_classes(by_tag[tag], text, file_class_cache):
                    if (cls, tag) not in exact_only:
                        consumers.setdefault((cls, tag), set()).add((r, 0) if by_site else r)
        if not has_ledger:
            continue
        text_low = None
        for ln, body in comments:
            if "ledger:" not in body:
                continue
            for m in ANNOTATION.finditer(body):
                kind, cls, tag = m.group(1), m.group(2), m.group(3)
                key = (cls, tag.lower())
                where = f"{r}:{ln}"
                if key not in known:
                    problems.append(f"{where}: '{m.group(0)}' names no ledger row ({cls}.{tag})")
                    continue
                if kind == "consumes":
                    if excluded:
                        problems.append(f"{where}: a consumes annotation in a file the scan skips (tests, tools, tables)")
                        continue
                    site = next((i for i in range(ln, ln + 3) if i in code_lines), None)
                    if site is None:
                        problems.append(f"{where}: no code on the annotation's line or the two after it")
                        continue
                    consumers.setdefault(key, set()).add((r, site) if by_site else r)
                else:
                    if not is_test:
                        problems.append(f"{where}: a verifies annotation outside a tests/ folder")
                        continue
                    if text_low is None:
                        text_low = text.lower()
                    if tag.lower() not in text_low.replace(m.group(0).lower(), ""):
                        problems.append(f"{where}: the test names {tag} only in the annotation")
                        continue
                    verifiers.setdefault(key, set()).add(r)
    return consumers, verifiers, problems


# Segment errors of docs/re/xml_field_tables.md (mcx4, 2026-11-18): (listed class, tag) -> (real owner, engine file that
# reads the real owner's field). The page below must name "Class.Tag"; the file must name the tag in a literal.
SEGMENTS_PAGE = "docs/re/XML_FIELD_TABLE_SEGMENTS.md"
MISFILED = {
    ("HardwareConfiguration", "Apply_To_All_Allies"): ("Garrison_Upgrade_Ability and other abilities",
                                                       "engine/tactical/abilities/src/class_parse.cpp"),
    ("HardwareConfiguration", "Type"): ("the ability Type", "engine/tactical/abilities/src/ability_data.cpp"),
    ("MousePointer", "Ability_Name"): ("Enable_Ability / Special_Ability_Action", "engine/tactical/abilities/src/classes/enable_ability.cpp"),
    ("MousePointer", "Affects_All_Allies"): ("Enable_Radar_Ability / Enable_Ability", "engine/tactical/abilities/src/class_parse.cpp"),
    ("MousePointer", "Apply_To_All_Allies"): ("ability fields", "engine/tactical/abilities/src/class_parse.cpp"),
    ("MousePointer", "Icon_Name"): ("GameObjectType / Faction / special-ability Icon_Name", "engine/galactic/src/galactic_rules.cpp"),
    ("TacticalCamera", "Diffuse"): ("LightSource Diffuse", "engine/render/src/light_sources.cpp"),
    ("TacticalCamera", "Intensity"): ("LightSource Intensity", "engine/render/src/light_sources.cpp"),
    ("TacticalCamera", "Radius"): ("LightSource Radius", "engine/render/src/light_sources.cpp"),
}


def misfiled_keys(misfiled=None):
    """{(class, tag lower): spec column} of MISFILED (or the given table)."""
    table = MISFILED if misfiled is None else misfiled
    return {(cls, tag.lower()): f"{SEGMENTS_PAGE}: really {owner} (read in {path})" for (cls, tag), (owner, path) in table.items()}


def misfiled_problems(rows, consumers, misfiled=None, settled=frozenset(), page_text=None, read_file=None):
    """Errors in the MISFILED table (or the given one): no such row, the code reads the row under its listed class, the
    row is also RETAIL_UNUSED / OUT_OF_SCOPE (`settled`), SEGMENTS_PAGE does not name Class.Tag, or the reader file is
    missing or names no "Tag" literal."""
    table = MISFILED if misfiled is None else misfiled
    known = {(cls, tag.lower()) for cls, tag, _ in rows}
    if page_text is None:
        path = os.path.join(ROOT, *SEGMENTS_PAGE.split("/"))
        page_text = repo_cache.read_text(path, encoding="utf-8", errors="replace") if os.path.isfile(path) else ""
    if read_file is None:
        def read_file(rel_path):
            p = os.path.join(ROOT, *rel_path.split("/"))
            if not os.path.isfile(p):
                return None
            return repo_cache.read_text(p, encoding="utf-8", errors="replace")
    problems = []
    for (cls, tag), (_, reader) in sorted(table.items()):
        key = (cls, tag.lower())
        name = f"MISFILED {cls}.{tag}"
        if key not in known:
            problems.append(f"{name}: names no ledger row")
            continue
        if key in consumers:
            problems.append(f"{name}: engine code reads it as {cls} ({sorted(consumers[key])[0]}); drop the entry")
        if key in settled:
            problems.append(f"{name}: also in RETAIL_UNUSED / OUT_OF_SCOPE; keep one")
        if f"{cls}.{tag}" not in page_text:
            problems.append(f"{name}: {SEGMENTS_PAGE} does not name {cls}.{tag}")
        text = read_file(reader)
        if text is None:
            problems.append(f"{name}: reader {reader} does not exist")
        elif f'"{tag}"' not in text:
            problems.append(f'{name}: reader {reader} names no "{tag}" literal (the real owner is no longer read: drop the entry)')
    return problems


def retail_unused_keys(retail_unused=None):
    """{(class, tag lower): citation} of RETAIL_UNUSED (or the given table)."""
    table = RETAIL_UNUSED if retail_unused is None else retail_unused
    return {(cls, tag.lower()): cite for (cls, tag), cite in table.items()}


def retail_unused_problems(rows, consumers, retail_unused=None):
    """Errors in the RETAIL_UNUSED table (or the given one): no such row, the code reads the row, or the citation is
    not an existing docs/re page that names the tag."""
    table = RETAIL_UNUSED if retail_unused is None else retail_unused
    known = {(cls, tag.lower()) for cls, tag, _ in rows}
    problems = []
    page_lower = {}
    for (cls, tag), cite in sorted(table.items()):
        key = (cls, tag.lower())
        name = f"RETAIL_UNUSED {cls}.{tag}"
        if key not in known:
            problems.append(f"{name}: names no ledger row")
            continue
        if key in consumers:
            problems.append(f"{name}: engine code reads it ({sorted(consumers[key])[0]}); drop the entry or the reader")
        page = cite.split()[0] if cite.split() else ""
        path = os.path.join(ROOT, *page.split("/"))
        if not page.startswith("docs/re/") or not page.endswith(".md") or not os.path.isfile(path):
            problems.append(f"{name}: citation '{cite}' is not an existing docs/re/*.md page")
            continue
        low = page_lower.get(path)
        if low is None:
            low = repo_cache.read_text(path, encoding="utf-8", errors="replace").lower()
            page_lower[path] = low
        if tag.lower() not in low:
            problems.append(f"{name}: {page} does not name {tag}")
    return problems


def scope_citation(reason):
    """The spec column of an out_of_scope row: the record and the reason's label in it."""
    return f'{SCOPE_RECORD} "{SCOPE_SECTION}": {reason}'


def out_of_scope_keys(out_of_scope=None):
    """{(class, tag lower): citation} of OUT_OF_SCOPE (or the given table)."""
    table = OUT_OF_SCOPE if out_of_scope is None else out_of_scope
    return {(cls, tag.lower()): scope_citation(reason) for (cls, tag), reason in table.items()}


def out_of_scope_problems(rows, consumers, out_of_scope=None, retail_unused=None, record_text=None):
    """Errors in the OUT_OF_SCOPE table (or the given one): no such row, the code reads the row, the row is also in
    RETAIL_UNUSED, or its reason is not one of SCOPE_REASONS with a bold label in SCOPE_RECORD's SCOPE_SECTION."""
    table = OUT_OF_SCOPE if out_of_scope is None else out_of_scope
    unused = retail_unused_keys(retail_unused)
    known = {(cls, tag.lower()) for cls, tag, _ in rows}
    if record_text is None:
        path = os.path.join(ROOT, *SCOPE_RECORD.split("/"))
        record_text = repo_cache.read_text(path, encoding="utf-8", errors="replace") if os.path.isfile(path) else ""
    section = ""
    m = re.search(r"^## " + re.escape(SCOPE_SECTION) + r".*?$(.*?)(?=^## |\Z)", record_text, re.MULTILINE | re.DOTALL)
    if m:
        section = m.group(1)
    problems = []
    if table and not section:
        problems.append(f'OUT_OF_SCOPE: {SCOPE_RECORD} has no "## {SCOPE_SECTION}" section')
    for (cls, tag), reason in sorted(table.items()):
        key = (cls, tag.lower())
        name = f"OUT_OF_SCOPE {cls}.{tag}"
        if key not in known:
            problems.append(f"{name}: names no ledger row")
            continue
        if key in consumers:
            problems.append(f"{name}: engine code reads it ({sorted(consumers[key])[0]}); drop the entry or the reader")
        if key in unused:
            problems.append(f"{name}: also in RETAIL_UNUSED; keep one")
        if reason not in SCOPE_REASONS:
            problems.append(f"{name}: reason '{reason}' is not one of {', '.join(SCOPE_REASONS)}")
        elif section and f"**{reason}**" not in section:
            problems.append(f'{name}: {SCOPE_RECORD} "{SCOPE_SECTION}" has no **{reason}** label')
    return problems


def compute_states(rows, consumers, verifiers, retail_unused=None, out_of_scope=None, misfiled=None):
    unused = retail_unused_keys(retail_unused)
    scope = out_of_scope_keys(out_of_scope)
    mis = misfiled_keys(misfiled)
    out = {}
    for cls, tag, _ in rows:
        key = (cls, tag.lower())
        if key in consumers:
            st = "verified" if key in verifiers else "consumed"
        elif key in unused:
            st = "retail_unused"
        elif key in scope:
            st = "out_of_scope"
        elif key in mis:
            st = "misfiled"
        elif cls in GENERIC_STORE or SUB_OBJECT_OWNER.search(cls):
            st = "stored"
        else:
            st = "unread"
        out[key] = st
    return out


def spec_page(name):
    """A docs/re file that can be a spec: Markdown, not the descriptor tables, not a question batch (*_RE_QUESTIONS.md
    names tags without settling them)."""
    return name.endswith(".md") and name != "xml_field_tables.md" and not name.endswith("_RE_QUESTIONS.md")


def spec_index(pages=None):
    """{tag lower: docs/re pages naming it in backticks, sorted}. `pages` {name: text} replaces docs/re (the selftest)."""
    if pages is None:
        pages = {}
        if os.path.isdir(DOCS_RE):
            for name in filter(spec_page, os.listdir(DOCS_RE)):
                with open(os.path.join(DOCS_RE, name), encoding="utf-8", errors="replace") as f:
                    pages[name] = f.read()
    idx = {}
    tick = re.compile(r"`([A-Za-z][A-Za-z0-9_]*)`")
    for name in sorted(filter(spec_page, pages)):
        for tag in sorted({m.group(1).lower() for m in tick.finditer(pages[name])}):
            idx.setdefault(tag, []).append("docs/re/" + name)
    return idx


def pick_spec(pages, pinned=""):
    """A row's spec from the pages naming its tag (sorted): the committed one while it still names the tag, else the
    first. Sticky, so a new docs/re page that sorts first rewrites no rows (the alphabetical pick
    alone moved rows in 53 of 120 docs/re commits)."""
    if pinned and pinned in pages:
        return pinned
    return pages[0] if pages else ""


def base_uses():
    counts = {}
    if not os.path.isfile(FOC_ZIP):
        return counts
    el = re.compile(rb"<([A-Za-z_][A-Za-z0-9_]*)[\s>/]")
    comment = re.compile(rb"<!--.*?-->", re.DOTALL)
    with zipfile.ZipFile(FOC_ZIP) as z:
        for name in sorted(z.namelist()):
            if not name.lower().endswith(".xml"):
                continue
            # An element inside an XML comment is not a use (mcx4: RadarMap.xml's commented *_Position_LeftTop).
            for m in el.finditer(comment.sub(b"", z.read(name))):
                k = m.group(1).decode("ascii").lower()
                counts[k] = counts.get(k, 0) + 1
    return counts


def build(with_extras=True, committed=None):
    """(ledger rows, problems). `committed` (parse_inc of the written ledger) pins each row's spec page (pick_spec)."""
    rows = schema_rows()
    consumers, verifiers, problems = find_consumers(rows, frozenset(retail_unused_keys()) | frozenset(out_of_scope_keys()))
    problems += retail_unused_problems(rows, consumers)
    problems += out_of_scope_problems(rows, consumers)
    problems += misfiled_problems(rows, consumers, settled=frozenset(retail_unused_keys()) | frozenset(out_of_scope_keys()))
    states = compute_states(rows, consumers, verifiers)
    spec = spec_index() if with_extras else {}
    uses = base_uses() if with_extras else {}
    return assemble(rows, consumers, states, spec, uses, committed or {}), problems


def assemble(rows, consumers, states, spec, uses, committed):
    """The ledger rows from the scan: consumers {key: files}, states {key: state}, spec {tag lower: pages}
    (spec_index), uses {tag lower: count}, committed (parse_inc) for the sticky spec."""
    unused = {**retail_unused_keys(), **out_of_scope_keys(), **misfiled_keys()}
    ledger = []
    for cls, tag, code in rows:
        key = (cls, tag.lower())
        pinned = committed[key]["spec"] if key in committed else ""
        ledger.append({
            "class": cls, "tag": tag, "code": code, "state": states[key], "consumers": len(consumers.get(key, ())),
            "spec": unused[key] if states[key] in SETTLED_UNREAD else pick_spec(spec.get(tag.lower(), []), pinned),
            "base_uses": uses.get(tag.lower(), 0), "tier": TIER_OVERRIDES.get(key, 1),
        })
    return ledger


def c_str(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def render_inc(ledger):
    lines = [
        "// GENERATED by engine/objects/tools/gen_tag_ledger.py from docs/re/xml_field_tables.md and the engine source.",
        "// Do not edit; tools/lint/check_tag_ledger.py checks it. Row: {class, tag, code, state, spec, base FoC uses,",
        f"// tier}}. {len(ledger)} rows. No consumer column: the counts are in build/tag-ledger.md (ref1 t01).",
    ]
    for r in ledger:
        lines.append("{%s, %s, 0x%x, LedgerState::%s, %s, %d, %d}," % (
            c_str(r["class"]), c_str(r["tag"]), r["code"], STATE_ENUM[r["state"]], c_str(r["spec"]), r["base_uses"],
            r["tier"]))
    return "\n".join(lines) + "\n"


INC_FIELD = re.compile(r'"(?:[^"\\]|\\.)*"|0x[0-9a-f]+|LedgerState::\w+|\d+')


def c_unstr(s):
    return re.sub(r"\\(.)", r"\1", s[1:-1])


def parse_inc(text):
    """{(class, tag lower): {"class", "tag", "code", "state", "spec", "base_uses", "tier"}} of a written
    tag_ledger.inc. Also reads the nine-column rows written before ref1 t01 ({..., state, consumer files, first
    consumer, spec, base uses, tier})."""
    inv = {v: k for k, v in STATE_ENUM.items()}
    out = {}
    for line in text.splitlines():
        if not line.startswith("{"):
            continue
        f = INC_FIELD.findall(line)
        if len(f) not in (7, 9) or not f[3].startswith("LedgerState::"):
            continue
        cls, tag, spec, uses, tier = c_unstr(f[0]), c_unstr(f[1]), c_unstr(f[-3]), int(f[-2]), int(f[-1])
        state = f[3][len("LedgerState::"):]
        out[(cls, tag.lower())] = {"class": cls, "tag": tag, "code": int(f[2], 16), "state": inv.get(state, state),
                                   "spec": spec, "base_uses": uses, "tier": tier}
    return out


def render_md(ledger):
    classes = {}
    for r in ledger:
        c = classes.setdefault(r["class"], {s: 0 for s in STATES})
        c[r["state"]] += 1
    tot = {s: sum(c[s] for c in classes.values()) for s in STATES}
    out = [
        "# Tag ledger",
        "",
        "Generated by `engine/objects/tools/gen_tag_ledger.py` (roadmap mcx0 t02); do not edit. Design:",
        "`docs/MODS.md` 'Tag ledger and value semantics'. One row per (class, tag) of retail's descriptor tables",
        "(`docs/re/xml_field_tables.md`; class = segment owner). The compiled copy is",
        "`engine/objects/generated/tag_ledger.inc` (class, tag, code, state, spec, base uses, tier); the consumer counts",
        "are only here, so moving a read between files leaves it unchanged. `tools/lint/check_tag_ledger.py` keeps both in",
        "step with the code. Spec: the `docs/re` page the ledger already cites while that page still names the tag, else",
        "the alphabetically first page naming it in backticks.",
        "",
        "States: **unread** (the port does not keep it), **stored** (kept, nothing reads it), **consumed** (engine code",
        "reads it), **verified** (consumed, and a test checks its effect), **retail-unused** (retail never reads it",
        "either, by an RE answer cited below), **out-of-scope** (the port leaves it out on purpose, by a scope reason",
        "of `docs/xml-scope.md` \"Out-of-scope tag-ledger rows\"), **misfiled** (a segment error of the descriptor tables:",
        "the field belongs to another class that the port reads, `docs/re/XML_FIELD_TABLE_SEGMENTS.md`). An `unread` or",
        "`stored` tag that a mod sets is an",
        "honour gap in `alamo_mod_check` report v4. Work order (§7.2): tier 1 with the most corpus mods, then base FoC uses.",
        "",
        f"Totals: {len(ledger)} rows; unread {tot['unread']}, stored {tot['stored']}, consumed {tot['consumed']}, "
        f"verified {tot['verified']}, retail-unused {tot['retail_unused']}, out-of-scope {tot['out_of_scope']}, "
        f"misfiled {tot['misfiled']}.",
        "",
        "## Per class",
        "",
        "| Class | Rows | Unread | Stored | Consumed | Verified | Retail-unused | Out-of-scope | Misfiled |",
        "|---|---:|---:|---:|---:|---:|---:|---:|---:|",
    ]
    for cls in sorted(classes, key=lambda c: (-sum(classes[c].values()), c)):
        c = classes[cls]
        out.append(f"| {cls} | {sum(c.values())} | {c['unread']} | {c['stored']} | {c['consumed']} | {c['verified']} "
                   f"| {c['retail_unused']} | {c['out_of_scope']} | {c['misfiled']} |")
    gaps = [r for r in ledger if r["state"] in ("unread", "stored") and r["base_uses"] > 0]
    gaps.sort(key=lambda r: (-r["base_uses"], r["class"], r["tag"].lower()))
    out += [
        "",
        "## Honour gaps base FoC uses",
        "",
        "Rows not consumed whose tag base FoC's XML writes (base uses count the element name in any class). These are",
        "base-FoC parity gaps as well as mod gaps (`mcx4`).",
        "",
        "| Class | Tag | Code | State | Base uses | Spec |",
        "|---|---|---|---|---:|---|",
    ]
    for r in gaps:
        out.append(f"| {r['class']} | {r['tag']} | 0x{r['code']:x} | {r['state']} | {r['base_uses']} | {r['spec'] or '-'} |")
    unused_rows = sorted((r for r in ledger if r["state"] == "retail_unused"), key=lambda r: (r["class"], r["tag"].lower()))
    out += [
        "",
        "## Retail-unused rows",
        "",
        "Rows retail parses but never reads, by an RE answer (`RETAIL_UNUSED` in the generator, roadmap mcx4). The port",
        "ignores them too.",
        "",
    ]
    if unused_rows:
        out += ["| Class | Tag | Base uses | RE answer |", "|---|---|---:|---|"]
        out += [f"| {r['class']} | {r['tag']} | {r['base_uses']} | {r['spec']} |" for r in unused_rows]
    else:
        out.append("None yet.")
    scope_rows = sorted((r for r in ledger if r["state"] == "out_of_scope"), key=lambda r: (r["class"], r["tag"].lower()))
    out += [
        "",
        "## Out-of-scope rows",
        "",
        "Rows the port leaves out on purpose (`OUT_OF_SCOPE` in the generator, roadmap mcx4 t16): each cites its reason in",
        "`docs/xml-scope.md` \"Out-of-scope tag-ledger rows\". Not honour gaps.",
        "",
    ]
    if scope_rows:
        out += ["| Class | Tag | Base uses | Reason |", "|---|---|---:|---|"]
        out += [f"| {r['class']} | {r['tag']} | {r['base_uses']} | {r['spec'].rsplit(': ', 1)[-1]} |" for r in scope_rows]
    else:
        out.append("None yet.")
    mis_rows = sorted((r for r in ledger if r["state"] == "misfiled"), key=lambda r: (r["class"], r["tag"].lower()))
    out += [
        "",
        "## Misfiled rows",
        "",
        "Segment errors of `docs/re/xml_field_tables.md` (`MISFILED` in the generator): the field belongs to another",
        "class, which the port reads in the file named. Not honour gaps.",
        "",
    ]
    if mis_rows:
        out += ["| Class | Tag | Base uses | Real owner |", "|---|---|---:|---|"]
        out += [f"| {r['class']} | {r['tag']} | {r['base_uses']} | {r['spec'].split(': ', 1)[-1]} |" for r in mis_rows]
    else:
        out.append("None yet.")
    out += ["", "## Every row", "",
            "Per class: `Tag` (state, consumer files; x = retail-unused, o = out-of-scope, f = misfiled).", ""]
    for cls in sorted(classes):
        items = [f"`{r['tag']}` ({ {'retail_unused': 'x', 'out_of_scope': 'o', 'misfiled': 'f'}.get(r['state'], r['state'][0])}"
                 f"{'' if not r['consumers'] else ' ' + str(r['consumers'])})"
                 for r in ledger if r["class"] == cls]
        out.append(f"- **{cls}**: " + ", ".join(items))
    return "\n".join(out) + "\n"


def regressions(old, ledger, allowed):
    bad = []
    for r in ledger:
        key = (r["class"], r["tag"].lower())
        prev = old.get(key)
        if prev and prev["state"] in ("consumed", "verified") and r["state"] in ("stored", "unread") + SETTLED_UNREAD:
            if f"{r['class']}.{r['tag']}".lower() not in allowed:
                bad.append(f"{r['class']}.{r['tag']}: {prev['state']} -> {r['state']} (no engine file reads it now)")
    return bad


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--allow-regress", nargs="*", default=[], metavar="CLASS.TAG",
                    help="rows allowed to move from consumed / verified to stored / unread")
    a = ap.parse_args(argv)
    if not os.path.isfile(FOC_ZIP):
        print(f"refused: {rel(FOC_ZIP)} is missing, so every base_uses would be written as 0")
        return 1
    old = {}
    if os.path.isfile(OUT_INC):
        with open(OUT_INC, encoding="utf-8") as f:
            old = parse_inc(f.read())
    ledger, problems = build(committed=old)
    for p in problems:
        print("annotation:", p)
    bad = regressions(old, ledger, {x.lower() for x in a.allow_regress})
    if bad:
        print("refused: these rows lose their consumer (pass --allow-regress Class.Tag if that is intended):")
        for b in bad:
            print("  " + b)
        return 1
    if problems:
        return 1
    os.makedirs(os.path.dirname(OUT_INC), exist_ok=True)
    with open(OUT_INC, "w", encoding="utf-8", newline="\n") as f:
        f.write(render_inc(ledger))
    os.makedirs(os.path.dirname(OUT_MD), exist_ok=True)
    with open(OUT_MD, "w", encoding="utf-8", newline="\n") as f:
        f.write(render_md(ledger))
    counts = {s: sum(1 for r in ledger if r["state"] == s) for s in STATES}
    print(f"wrote {rel(OUT_INC)} and {rel(OUT_MD)}: {len(ledger)} rows, " + ", ".join(f"{k} {v}" for k, v in counts.items()))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
