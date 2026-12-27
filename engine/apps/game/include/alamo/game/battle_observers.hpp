#pragma once

#include <algorithm>
#include <map>

#include "alamo/game/battle_fx.hpp"
#include "alamo/game/tactical_hud_feed.hpp"
#include "alamo/ui/camera.hpp"
#include "alamo/ui/hud_radar.hpp"
#include "alamo/ui/orders.hpp"

namespace alamo::audio {
struct FactionAudio;
}

namespace alamo::game {

struct PublishedPickView;
struct PublishedRadarTickBatch;

// One battle. The host drives tick, input and drawn-HUD clocks separately. HUD spans last until the next update.
class BattleObservers {
public:
    void seed_reserves(const sim::BattleReadView& view, int32_t player);
    bool new_frame(const sim::BattleReadView& view);  // false for the frame it was last asked about
    bool reserves_grew(const sim::BattleReadView& view, int32_t player);
    std::optional<bool> victory(const sim::BattleReadView& view, int32_t player);
    struct Intro {
        std::string speech, movie;  // "": none
    };
    // legacy docs/re/AUDIO.md §9.7 (0x364b20): the intro line of a campaign battle that no story links, for the local player's
    // `faction`, once and 10 s in, and its Tactical_Intro_Command_Bar_Movie_Name. GameAudioHost::say_intro has the other waits.
    Intro intro(const sim::BattleReadView& view, const galactic::GalacticSim& galaxy, const audio::FactionAudio* faction, int32_t player);
    std::vector<TswCue> tick_events(const sim::BattleReadView& view, const objects::ObjectStore& store, int32_t player,
                                    const std::function<float(objects::TypeIndex)>& height);
    struct FlyText {
        Vec3 at;
        uint32_t start;
        std::u32string text;
    };
    void bounty(const sim::BattleReadView& view, Vec3 at, int32_t amount, float z);
    std::span<const FlyText> live_texts(const sim::BattleReadView& view);

    ui::RadarEvents radar_events;
    void age_radar(float dt) { radar_events.update(dt); }
    void capture_changes(const sim::BattleReadView& view, std::span<const HudObject> objects, int32_t player,
                         const ui::RadarSettings& settings, const std::function<std::string(uint32_t)>& event);
    void capture_changes(const PublishedRadarTickBatch& batch, const std::function<bool(int32_t)>& is_enemy, int32_t player,
                         const ui::RadarSettings& settings);
    void sell(uint32_t id) { sell_object_ = id; }
    void palette(uint32_t id, ui::Vec2f pixel = {}) { palette_unit_ = id; palette_px_ = pixel; }
    void fill(const sim::BattleReadView* view, const objects::ObjectStore* store, int32_t player,
              const std::function<std::u32string(objects::TypeIndex)>& label, ui::TacticalHudFrame& frame);
    void fill_published(const PublishedPickView* pick_view, int32_t player,
                        const std::function<std::u32string(objects::TypeIndex)>& label, ui::TacticalHudFrame& frame);
    void preview(const sim::BattleReadView* view, const sim::TacticalMode& mode, int32_t player,
                 std::span<const uint32_t> selection, const std::optional<ui::MoveAim>& aim);
    void flash(uint32_t ship, uint32_t index, double now);
    double flash_start(uint32_t ship, uint32_t index) const;
    void toggle_tether(std::span<const uint32_t> selection);
    std::optional<ui::Vec3> tether(const std::function<std::optional<ui::Vec3>(uint32_t)>& find);
    void follow(std::span<const uint32_t> selection) { follow_ids_.assign(selection.begin(), selection.end()); }
    void clear_follow() { follow_ids_.clear(); }

    // Use the current snapshot without a renderer dependency or a second copy of every drawn object.
    template<class Snapshot, class Radius>
    static ui::BoundingSphere focus_sphere(std::span<const uint32_t> ids, const Snapshot& objects, Radius radius) {
        std::vector<ui::FocusUnit> alive;
        alive.reserve(ids.size());
        if (!ids.empty()) {
            for (const auto& o : objects) {
                if (!std::binary_search(ids.begin(), ids.end(), static_cast<uint32_t>(o.id))) continue;
                const float r = radius(o.type);
                alive.push_back({{o.position.x, o.position.y, o.position.z}, r > 1.0f ? r : 20.0f});
            }
        }
        return ui::selection_bounding_sphere(alive);
    }

    template<class Snapshot, class Radius>
    void update_follow(ui::TacticalCameraController& camera, const Snapshot& objects, Radius radius) {
        if (!camera.tactical360() || !camera.following()) {
            clear_follow();
            return;
        }
        const auto sphere = focus_sphere(follow_ids_, objects, radius);
        if (sphere.valid()) {
            camera.update_follow_target(sphere.center);
        } else {
            camera.stop_follow();
            clear_follow();
        }
    }

private:
    size_t reserve_seen_ = 0;
    uint32_t frame_ = ~0u;
    bool victory_seen_ = false;
    bool intro_decided_ = false;
    std::map<int64_t, int32_t> capture_owner_;
    std::vector<FlyText> texts_;
    std::vector<ui::HudFlyText> projected_;
    std::map<uint64_t, double> flashes_;
    uint32_t sell_object_ = 0;
    uint32_t palette_unit_ = 0;
    ui::Vec2f palette_px_{};
    std::vector<ui::HudFleetGoal> goals_;
    uint32_t tether_id_ = 0;
    std::vector<uint32_t> follow_ids_;
};

}  // namespace alamo::game
