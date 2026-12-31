// What the rules of one special-ability class (src/classes/) may ask and do. Internal to alamo_tactical_abilities: public only
// because AbilitySystem, which implements it, derives from it. The unit tests of the classes implement it over a plain
// CombatSystem and a list of objects (tests/fake_class_host.hpp).
#pragma once
#include <span>
#include <string_view>
#include <vector>

#include "alamo/tactical/abilities/ability_config.hpp"
#include "alamo/tactical/abilities/ability_events.hpp"
#include "alamo/tactical/abilities/ability_host.hpp"
#include "alamo/tactical/abilities/ability_state.hpp"
#include "alamo/tactical/abilities/special_ability.hpp"
#include "alamo/tactical/world_queries.hpp"

namespace alamo {
class SimRng;
}
namespace alamo::tactical::combat {
class CombatSystem;
}

namespace alamo::tactical::abilities {

struct AbilityData;        // ability_data.hpp
struct AbilityObjectDesc;
struct UnitAbilityRecord;

// What a class may start on another unit and leave to the ability system.
enum class UnitBehavior : uint8_t {
    Confuse,            // CONFUSE for `secs`, two synced draws; ends by itself
    AbilitiesDisabled,  // SAP_Disable_All, until ended by SAP_Enable_All
};

class ClassHost {
public:
    // ---- the battle ----
    virtual combat::CombatSystem& combat() const = 0;
    virtual const AbilityData& data() const = 0;
    virtual const AbilityConfig& config() const = 0;
    virtual const WorldQueries& world() const = 0;
    virtual const AbilityHost& host() const = 0;
    virtual SimRng* rng() const = 0;  // the bound synced stream; null: every draw answers its low end
    virtual AbilityObject* obj(ObjectId id) = 0;
    virtual const AbilityObject* obj(ObjectId id) const = 0;
    virtual std::span<AbilityObject> objects() = 0;  // ascending id
    virtual std::span<const AbilityObject> objects() const = 0;
    virtual bool direct_order() const = 0;  // the apply comes from a direct order, not from autofire
    virtual std::vector<PlayerEntry>& player_entries() = 0;
    virtual const std::vector<PlayerEntry>& player_entries() const = 0;
    virtual std::vector<SourceEntry>& source_entries() = 0;
    virtual std::vector<Mine>& mines() = 0;
    virtual std::vector<BuzzCloud>& buzz_clouds() = 0;  // request order
    virtual std::vector<RemoteBomb>& remote_bombs() = 0;
    virtual int32_t named_faction(const SpecialState& sp) const = 0;  // the resolved ClassRules::faction_name, -1 = none
    virtual std::vector<AbilityEvent>& event_log() = 0;
    virtual std::vector<ObjectId>& scratch() = 0;  // the units of one pass: a class fills it and reads it back in the same call
    virtual std::vector<AbilityAnimPlay>& clip_plays() = 0;  // clips waiting for the host's animation world

    // ---- what the ability system does for a class ----
    virtual void event(AbilityEventKind k, uint8_t type, ObjectId id, ObjectId target, uint32_t frame) = 0;
    // Ends the applied effect: the class's remove, then the Ended event.
    virtual void remove_special(AbilityObject& o, SpecialState& sp, uint32_t frame) = 0;

    virtual void visual(AbilityVisualKind k, uint32_t frame, ObjectId owner, ObjectId target, uint32_t special) = 0;
    virtual uint32_t request_spawn(SpawnRequest r) = 0;  // the request's serial
    virtual bool can(const AbilityObject& o, uint32_t t, bool check_recharge, bool check_nebula, uint32_t frame) const = 0;  // 0x39b480
    virtual bool set_active(AbilityObject& o, uint32_t t, bool on, uint32_t frame, ObjectId target) = 0;  // 0x38a350
    virtual void start_behavior(ObjectId unit, UnitBehavior b, float secs, uint32_t frame) = 0;
    virtual void end_behavior(ObjectId unit, UnitBehavior b, uint32_t frame) = 0;
    // The player's use of the named special ability (AbilitySystem::set_special_enabled).
    virtual void set_special_enabled(int32_t player, uint32_t ability_name_crc, bool enabled) = 0;

    // ---- objects ----
    const AbilityObjectDesc& desc(const AbilityObject& o) const;
    const SpecialAbilityDesc& desc(const SpecialState& sp) const;
    const UnitAbilityRecord* own_record(const AbilityObject& o, uint32_t t) const;
    const UnitAbilityRecord* record_of(const AbilityObject& o, uint32_t t) const;
    bool alive_unit(ObjectId id) const;
    Vec3 position(const AbilityObject& o) const;
    bool moving(const AbilityObject& o) const;
    float max_health_and_shield(ObjectId id) const;
    float own_recharge_bonus(const AbilityObject& o) const;  // list 9 of the object's own set only
    void start_recharge(AbilityObject& o, uint32_t t);
    void start_active(AbilityObject& o, uint32_t t);
    void deactivate_early(AbilityObject& o, uint32_t t, uint32_t frame);
    bool in_nebula_lockout(const AbilityObject& o, uint32_t frame) const;
    bool has(const AbilityObject& o, uint32_t t) const;
    bool active_state(const AbilityObject& o, uint32_t t) const;
    void sync_combat(const AbilityObject& o);  // hands the activity of the first two unit abilities to the combat system
    bool enemy(int32_t a, int32_t b) const;
    bool not_enemy(int32_t a, int32_t b) const;
    // the retail ally test (0x39a230 / 0x39a2c0 / 0x6f1130: relation == 0, own player included, a neutral
    // relation-2 player is not allied).
    bool friendly(int32_t a, int32_t b) const { return world().allied(a, b); }
    // Battlefield_Modifier player lists (max-then-sum over stacking categories, ascending; 0 when empty).
    float player_list(int32_t player, PlayerList l) const;
    void change_owner(AbilityObject& o, int32_t owner, uint32_t frame);
    void move_order(ObjectId id, Vec3 p, uint32_t frame, uint8_t type = 0);  // type: the ability issuing it (event)
    void stop_order(ObjectId id, uint32_t frame, int32_t hold = kStopPlain);  // AbilityEventKind::StopOrder
    void snap_face(AbilityObject& o, ObjectId target);  // 0x20acd0 + 0x3a8710 at a thrown ability's apply (LOB_SOLVER §3.5)
    void immobilize(AbilityObject& o, int32_t delta, uint32_t frame);
    void lock_pair(AbilityObject& o, uint8_t flag, bool lock, uint32_t frame);  // a 0x3a8e50 lock / unlock pair of one caller

    // ---- special abilities ----
    int32_t interval_of(const SpecialAbilityDesc& s) const;  // frames between updates, unless overridden per class (§1.4)
    bool applied(const AbilityObject& o, SpecialClass cls) const;  // a special ability of that class is applied on it
    // An applied effect of that class from any user but `except` is aimed at `target` (0x6331b0 / 0x63efa0: its EARTHQUAKE_TARGET
    // / TELEKINESIS_TARGET state is neither 0 nor 3). [port] The state lives on the user's SpecialState.
    bool target_affected(ObjectId target, SpecialClass cls, ObjectId except) const;
    // 0x39a350: OR of the user's abilities' tests (ClassRules::keeps_busy); the mode of the clip is ignored.
    bool anim_busy(const AbilityObject& o, uint32_t frame) const;

    // ---- targets ----
    bool target_filter(const SpecialAbilityDesc& s, ObjectId target) const;
    // s78m t08 (TACTICAL_COMBAT §5.4.2): Target_In_Range and not Must_Close_Range; `container` = the target's team
    // container for Tactical_Bribe's container-or-member rule (kNoObject: the target alone).
    bool in_range(const AbilityObject& o, const SpecialAbilityDesc& s, ObjectId target, ObjectId container = kNoObject) const;
    // in_range, true without a target unit and for the user itself.
    bool range_ok(const AbilityObject& o, const SpecialAbilityDesc& s, ObjectId target, bool with_container = false) const;

    // ---- synced draws ----
    float draw_unit();  // inline synced [0, 1] draw (0x5324d0)
    float draw_float(float lo, float hi);
    int32_t draw_int(int32_t lo, int32_t hi);

    // ---- clips (ABILITIES_HARDPOINTS §4.13 / §4.14) ----
    // Animation-driven timings [port]: the sim never reads a playing clock. A clip position is a pure function of the sim
    // frames n since the clip started: n x rate x speed, rate = clip fps / 30 (the sim animation's clock, anim_state.hpp).
    // "At animation frame N" (Damage_Frame_Number, Fire_Frame, ...) = the first update whose position >= N. "At the animation
    // end" = position >= max(count - 2, 0), where a one-shot finishes. Without a clip (no host, no model, no such clip) rate is
    // 1 and the class names its own end.
    ClipTiming clip_timing(ObjectId id, int32_t anim_type, std::string_view anim_name, uint32_t variant = 0) const;
    int32_t anim_type_of(std::string_view anim_name) const;
    uint32_t variant_count(ObjectId id, int32_t type) const;
    uint32_t resolve_variant(ObjectId id, int32_t type, uint32_t variant);  // kDrawVariant -> the draw; else as given
    // OI follow-up t01 (§4.14 [port]): start a clip in the owner's record (type < 0: resolve `anim_name`). Without clip
    // data nothing changes (as the original play returns 0 for a missing clip). Variant kDrawVariant = one synced
    // draw when the clip has >= 2 variants; the play is also queued for the host (AbilityAnimPlay) unless `then`
    // is kAnimWeaponShot. `direct`: ModelClass play called directly (no lock, no Berserker redirect).
    uint32_t play_anim(AbilityObject& o, int32_t type, std::string_view anim_name, uint32_t variant, bool loop, float speed,
                       uint8_t then, uint32_t frame, float blend = 0.0f, bool direct = false);
    // a play without a record (victims: FW_Attack, Eat's grab; Contaminate / Heal / Hack users ...): queued for the
    // host when `id`'s model has the clip, variant kDrawVariant drawn as play_anim does. True when queued.
    bool queue_play(ObjectId id, int32_t type, uint32_t variant, bool loop, float blend, float speed, uint32_t frame,
                    bool only_from_idle = false);
    AnimView anim_view(const AbilityObject& o, uint32_t frame) const;
    // Apply gates read the previous frame's advance (Object Service advances the model before the SAP update).
    AnimView anim_before(const AbilityObject& o, uint32_t frame) const { return anim_view(o, frame > 0 ? frame - 1 : 0); }

protected:
    ~ClassHost() = default;
};

}  // namespace alamo::tactical::abilities
