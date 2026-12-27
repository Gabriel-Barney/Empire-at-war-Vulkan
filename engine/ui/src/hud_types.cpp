// HudTypeInfo table from the typed object view (engine/objects). Compiled when alamo_objects is configured.
#include <algorithm>
#include <string>

#include "alamo/core/ascii.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/data/values.hpp"
#include "alamo/objects/behaviors.hpp"
#include "alamo/objects/game_object_types.hpp"
#ifdef ALAMO_UI_HAVE_ABILITIES
#include "alamo/tactical/abilities/ability_types.hpp"
#endif
#include "alamo/ui/hud_world.hpp"

namespace alamo::ui {

namespace {
void set_ability_slots([[maybe_unused]] const objects::GameObjectTypes& types, [[maybe_unused]] objects::TypeIndex t,
                       [[maybe_unused]] HudTypeInfo& h) {
#ifdef ALAMO_UI_HAVE_ABILITIES
    const objects::ObjectTypeDatabase& db = types.raw();
    const objects::FieldColumns& fields = db.fields();
    const auto abilities = types.get_sub_objects(t, "Unit_Abilities_Data");
    for (size_t k = 0; k < std::min<size_t>(abilities.size(), 2); ++k) {
        const objects::FieldIndex a = abilities[k];
        if (a >= fields.size()) continue;
        const objects::FieldIndex end = db.types().field_end[fields.type[a]];
        for (objects::FieldIndex f = a + 1; f < end && fields.depth[f] > fields.depth[a]; ++f)
            if (fields.parent[f] == a && ascii_iequals(db.tag_name(f), "Type"))
                h.ability_slots[k] = tactical::abilities::ability_type_from_name(ascii_trim(fields.text[f]));
    }
#endif
}

void set_hero_glow(const objects::GameObjectTypes& types, objects::TypeIndex t, HudTypeInfo& h) {
    const objects::ObjectTypeDatabase& db = types.raw();
    const objects::FieldColumns& fields = db.fields();
    for (const objects::FieldIndex ability : types.get_sub_objects(t, "Abilities")) {
        if (ability >= fields.size()) continue;
        std::string_view style;
        bool enabled = true;  // Initially_Enabled, as the tactical ability table reads it
        const objects::FieldIndex end = db.types().field_end[fields.type[ability]];
        for (objects::FieldIndex f = ability + 1; f < end && fields.depth[f] > fields.depth[ability]; ++f) {
            if (fields.parent[f] != ability) continue;
            if (ascii_iequals(db.tag_name(f), "Activation_Style")) style = ascii_trim(fields.text[f]);
            if (ascii_iequals(db.tag_name(f), "Initially_Enabled")) enabled = data::parse_bool_or(ascii_trim(fields.text[f]), enabled);
        }
        if (!enabled) continue;
        const bool both = ascii_iequals(style, "Combat_Automatic");
        h.space_glow = h.space_glow || both || ascii_iequals(style, "Space_Automatic");
        h.land_glow = h.land_glow || both || ascii_iequals(style, "Ground_Automatic");
    }
}
}  // namespace

std::vector<HudTypeInfo> build_hud_type_table(const objects::GameObjectTypes& types) {
    std::vector<HudTypeInfo> out(types.size());
    for (size_t i = 0; i < types.size(); ++i) {
        const auto t = static_cast<objects::TypeIndex>(i);
        HudTypeInfo& h = out[i];
        h.name = std::string(types.raw().types().name[i]);
        const std::string_view bracket = data::trim(types.get_string(t, "GUI_Bracket_Size"));
        h.gui_bracket_size = bracket.empty() ? -1 : data::parse_int_or(bracket, -1);
        h.hide_health_bar = types.get_bool(t, "GUI_Hide_Health_Bar");
        const std::string_view bounds = data::trim(types.get_string(t, "GUI_Bounds_Scale"));
        h.bounds_scale = bounds.empty() ? 1.0f : data::parse_float_or(bounds, 1.0f);
        h.select_box_scale = types.get_float(t, "Select_Box_Scale");
        h.select_box_z_adjust = types.get_float(t, "Select_Box_Z_Adjust");
        const std::string_view sc = data::trim(types.get_string(t, "Scale_Factor"));
        h.scale = sc.empty() ? 1.0f : data::parse_float_or(sc, 1.0f);
        h.selection_blob_material = std::string(data::trim(types.get_string(t, "Selection_Blob_Material_Name")));
        h.highlight_blob_material = std::string(data::trim(types.get_string(t, "Highlight_Blob_Material_Name")));
        h.has_shields = types.get_float(t, "Shield_Points") > 0.0f;
        h.is_hero = types.get_bool(t, "Is_Named_Hero");
        h.generic_hero = types.get_bool(t, "Is_Generic_Hero");
        h.show_hero_head = types.get_bool(t, "Show_Hero_Head");  // #1548: command ships / flagships
        if (h.is_hero || h.show_hero_head) set_hero_glow(types, t, h);
        h.squadron_member = types.squadron_member(t);
        h.homogeneous = types.get_bool(t, "Is_Homogeneous");  // ledger: consumes GameObjectType.Is_Homogeneous
        set_ability_slots(types, t, h);
        h.icon_name = std::string(data::trim(types.get_string(t, "Icon_Name")));
        // The GameObjectType constructor (0x368459 / 0x368b7e): an unset Radar_Icon_Name is i_radar_default_blip.tga and an
        // unset Radar_Icon_Size 0.05 0.05. [port] an empty <Radar_Icon_Name/> reads as unset (TR sets it only on squadron
        // containers, which have no blip); retail's empty name would take the dot path (0x35b4d0 checks the length).
        static const uint32_t kIconField = objects::find_type_field("Radar_Icon_Name");
        const bool icon_set = kIconField != 0xFFFFFFFFu && types.value(t, kIconField) != nullptr;
        h.radar_icon = icon_set ? std::string(data::trim(types.get_string(t, "Radar_Icon_Name"))) : std::string("i_radar_default_blip.tga");
        float rs[2] = {0.0f, 0.0f};
        h.radar_icon_size = data::parse_floats(types.get_string(t, "Radar_Icon_Size"), rs, 2) == 2 ? Vec2f{rs[0], rs[1]} : Vec2f{0.05f, 0.05f};
        // ledger: consumes GameObjectType.Radar_Icon_Scale_Land
        h.radar_scale_land = data::parse_float_or(data::trim(types.get_string(t, "Radar_Icon_Scale_Land")), 1.0f);
        // ledger: consumes GameObjectType.Radar_Icon_Scale_Space
        h.radar_scale_space = data::parse_float_or(data::trim(types.get_string(t, "Radar_Icon_Scale_Space")), 1.0f);
        // ledger: consumes GameObjectType.Radar_Clip_To_Visible_Region
        h.radar_clip = types.get_bool(t, "Radar_Clip_To_Visible_Region");
        // ledger: consumes GameObjectType.Not_Really_Selectable
        h.not_really_selectable = types.get_bool(t, "Not_Really_Selectable");
        h.radar_foreground = types.get_bool(t, "Radar_Register_As_Foreground_Object");  // ledger: consumes GameObjectType.Radar_Register_As_Foreground_Object
        auto flag = [&](std::string_view tag, bool absent = true) {  // absent = `absent`; an unreadable value = Yes [port]
            const std::string_view v = data::trim(types.get_string(t, tag));
            if (v.empty()) return absent;
            const auto b = data::parse_bool(v);
            return b ? *b : true;
        };
        // #1021 (the GameObjectType ctor 0x367100 writes 0x1000000 at type +0x50 [H]): Is_Visible_On_Radar defaults to No,
        // Is_Visible_On_Enemy_Radar to Yes - props such as FoC's "Asteroid Small" have no blip.
        h.visible_on_radar = flag("Is_Visible_On_Radar", false);
        h.visible_on_enemy_radar = flag("Is_Visible_On_Enemy_Radar");
        // #1021 (0x35b4d0 [H]): fields never have a blip.
        h.radar_field = types.get_bool(t, "Is_Asteroid_Field") || types.get_bool(t, "Is_Nebula") || types.get_bool(t, "Is_Ion_Storm");
        h.radar_show_facing = flag("Radar_Show_Facing");  // mcx4 t14 (MCX4_PRES_RE_ANSWERS_3 Q12, default Yes)
        // #1238 (0x35b4d0 [H]): the range disc and the radii it uses.
        h.radar_range_icon = std::string(data::trim(types.get_string(t, "Radar_Range_Icon_Name")));  // ledger: consumes GameObjectType.Radar_Range_Icon_Name
        static const objects::BehaviorTypeId kShield = objects::behavior_type_id("BASE_SHIELD");
        static const objects::BehaviorTypeId kPoint = objects::behavior_type_id("REINFORCEMENT_POINT");
        static const objects::BehaviorTypeId kObstacle = objects::behavior_type_id("SPACE_OBSTACLE");
        if (types.has_behavior(t, objects::BehaviorSet::Union, kShield)) h.base_shield_range = types.get_float(t, "Base_Shield_Radius");
        if (types.has_behavior(t, objects::BehaviorSet::Union, kPoint))
            h.reinforce_range = types.get_float(t, "Reinforcement_Enabling_Radius");
        h.radar_model_blip = types.has_behavior(t, objects::BehaviorSet::Union, kObstacle);
        h.radar_rotate = types.get_bool(t, "Radar_Rotate_Icon");  // ledger: consumes GameObjectType.Radar_Rotate_Icon
        h.visible_on_radar_when_fogged = types.get_bool(t, "Visible_On_Radar_When_Fogged");  // q6 t19 (absent = No)
        const std::span<const std::string_view> cats = types.get_list(t, "CategoryMask");
        // GUI_Bracket_Size -1: class from the category (derive_bracket_classes).
        const BracketClasses bc = derive_bracket_classes(cats);
        h.land_class = bc.land;
        h.space_class = bc.space;
    }
    return out;
}

}  // namespace alamo::ui
