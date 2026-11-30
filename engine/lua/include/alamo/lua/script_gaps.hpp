// L1/S4 wave 2b (legacy docs/re/SCRIPT_GAPS.md): the script bindings left open by wave 2a and the host contract they
// need (src/bind_script_gaps.cpp).
//
// Bound by the family (vm_internal.hpp impl_script_gaps):
//   GameObjectWrapper.Fire_Special_Weapon(target, player)        §1.1 (lobbing / special weapon / space station)
//   GameObjectWrapper.Fire_Tactical_Superweapon()                 §1.2   .Is_Tactical_Superweapon_Ready()
//   GameObjectWrapper.Get_Parent_Mode_Object()                    §5.1 (a wrapper on the parent mode's store)
//   GameObjectTypeWrapper.Is_Affected_By_Laser_Defense()          §1.7
//   Spawn_Special_Weapon(type, player)                            §1.3
//   Create_Cinematic_Transport(type, player_id, pos, z_angle, landing_mode, anim_delta, idle_time, persist [, hint])
//                                                                 §3.1 (+ CinematicTransports below: the landing machine)
//   Start_Cinematic_Space_Retreat(player_id [, delay_seconds])    §3.2
//   Apply_Markup(player, target, amount [, handle])               §5.2 (ScriptMarkupHost below; the AI wires it)
//   MarkupBlockStatus.IsFinished() (extra: the handle is a "BlockStatus"; true, nothing to wait for) [port]
// The task-force variants (§1.4 / §1.5) are bound by the tactical AI family (bind_ai_tactical.cpp, A1): its
// Land/SpaceTaskForceClass.Fire_Special_Weapon calls detail::task_force_fire_special_weapon (vm_internal.hpp)
// with the task force's unit list - see that declaration.
//
// Error discipline (legacy docs/re/SCRIPT_GAPS.md "Common conventions"): the original's script error / warning helpers do not
// unwind; the binding logs the message and returns nothing (nil), or carries on where the doc says so (argument
// defaults of Create_Cinematic_Transport). Logged lines: "SCRIPT ERROR: ..." / "SCRIPT WARNING: ..." in
// LuaVm::messages(). Argument-count errors of the dispatcher (dead receiver) still raise as before.
//
// Host contract: ObjectBridge::script_hooks (object_bridge.hpp) points at the mode's ScriptHooks (script_hooks.hpp, by
// domain); these bindings read its weapon, movement and environment hooks and its cinematic transports. Every hook
// is optional; without one the binding answers as a mode without that system would (no special-weapon data pack:
// "not ready" / error per the doc, TSW state unknown: not ready / false). The battle host (engine/apps/sim
// CampaignBattles) sets the ones its systems can answer.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "alamo/core/bytes.hpp"
#include "alamo/lua/script_hooks.hpp"  // #825: the hooks by domain
#include "alamo/objects/object_store.hpp"

namespace alamo {
class StateHasher;
}

namespace alamo::lua {

class LuaVm;
class CinematicTransports;
struct FogScriptHooks;  // fog_bridge.hpp (fog follow-up)

// ---- Create_Cinematic_Transport landing state machine (§3.1, TransportLandingBehaviorClass 0x643c30) ----
// Animation ids: Land 43, Takeoff 44 (the doc's anim numbers). Progress of a playing animation at frame f =
// (int((frames - 1) x start_fraction) + (f - started) x speed) / frames.
inline constexpr uint8_t kAnimLand = 43, kAnimTakeoff = 44;
inline constexpr uint32_t kDefaultLandingAnimFrames = 60;  // [port] when the host does not know the clip length

struct CinematicLanding {
    objects::ObjectId id = objects::kNoObjectId;
    int32_t landing_mode = 1;   // +0x50
    float anim_delta = 0.0f;    // +0xc0
    float idle_seconds = 2.0f;  // +0xc4
    bool persist = false;       // +0xc9
    bool initialised = false;   // +0xc8
    uint8_t state = 0;          // 0 none, 1 landing, 2 landed, 3 taking off
    uint8_t anim = 0;           // playing animation (kAnimLand / kAnimTakeoff), 0 none
    uint32_t anim_start = 0;    // frame the animation started
    int32_t anim_offset = 0;    // int((frames - 1) x start fraction)
    float anim_speed = 1.0f;
    uint32_t timer_end = 0;     // landed: take-off frame
    bool cargo_released = false;
};

// What the host has to do for one landing step (in service order).
struct CinematicStep {
    enum class Kind : uint8_t { PlayLand, PlayTakeoff, Landed, CargoReleased, Destroy };
    Kind kind = Kind::PlayLand;
    objects::ObjectId id = objects::kNoObjectId;
    float start_fraction = 0.0f;  // Play*: where the clip starts (0..1)
    float speed = 1.0f;           // Play*: playback speed (take-off from landed: 1.15)
};

class CinematicTransports {
public:
    // A transport created by Create_Cinematic_Transport (initialised on its first service).
    void add(objects::ObjectId id, int32_t landing_mode, float anim_delta, float idle_seconds, bool persist);
    // One service of every machine, ascending id (frame = the battle frame, 30 / s). `anim_frames(id, anim)` = the
    // clip length in frames (0 = unknown: kDefaultLandingAnimFrames). Steps for the host are appended to `out`;
    // destroyed transports leave the list. Ids the host no longer has should be removed with remove().
    void service(uint32_t frame, const std::function<uint32_t(objects::ObjectId, uint8_t anim)>& anim_frames,
                 std::vector<CinematicStep>& out);
    void remove(objects::ObjectId id);
    const std::vector<CinematicLanding>& entries() const { return list_; }
    const CinematicLanding* find(objects::ObjectId id) const;
    void hash(StateHasher& h) const;
    // N1 save / load (contract: alamo/core/save_file.hpp; saved by the tactical host that owns the machines): u32
    // version, u32 count, the machines in ascending id (every CinematicLanding field). False and unchanged on bad
    // data. Reads its own fields only (the owner checks done()).
    void write(ByteWriter& w) const;
    bool read(ByteReader& r);

private:
    std::vector<CinematicLanding> list_;  // ascending id
};

// ---- Apply_Markup (§5.2): the AI side ----
// The AI runtime implements this and attaches it to the VMs that call Apply_Markup (galactic AI plans:
// PathBonusForDistantTargets.lua). Target ids are AITargetLocationWrapper ids (ai_bridge.hpp).
class ScriptMarkupHost {
public:
    virtual ~ScriptMarkupHost() = default;
    // The AI target of a game object in `player`'s AI context for the current mode (planets: the planet's target;
    // other objects: looked up by name). -1 = none.
    virtual int32_t markup_target_of_object(int32_t player, objects::ObjectHandle object) = 0;
    // `player`'s own AI target (player +0x478) in `caller`'s target registry. -1 = none.
    virtual int32_t markup_target_of_player(int32_t caller, int32_t player) = 0;
    // The AI perception "Markup" value of the target (+0x80, a double) += delta.
    virtual void add_markup(int32_t target, double delta) = 0;
};
void attach_markup_host(LuaVm& vm, ScriptMarkupHost* host);  // nullptr detaches
ScriptMarkupHost* markup_host(LuaVm& vm);

}  // namespace alamo::lua
