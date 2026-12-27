#include "alamo/game/battle_observers.hpp"

#include <cstdio>
#include <cstring>
#include <utility>

#include "alamo/audio/game_audio_data.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/game/game_audio_host.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/game/radar_feed.hpp"
#include "alamo/game/world_pick.hpp"
#include "alamo/sim/battle_records.hpp"
#include "alamo/ui/hotkeys.hpp"

namespace alamo::game {

void BattleObservers::seed_reserves(const sim::BattleReadView& view, int32_t player) {
    reserve_seen_ = player >= 0 ? view.reserves(player).size() : 0;
}

bool BattleObservers::new_frame(const sim::BattleReadView& view) {
    return std::exchange(frame_, view.frame()) != view.frame();
}

bool BattleObservers::reserves_grew(const sim::BattleReadView& view, int32_t player) {
    const size_t previous = reserve_seen_;
    seed_reserves(view, player);
    return reserve_seen_ > previous;
}

// 0x343b90: consume the first declaration, including a silent one.
std::optional<bool> BattleObservers::victory(const sim::BattleReadView& view, int32_t player) {
    if (victory_seen_) return std::nullopt;
    const auto result = view.victory();
    if (!result) return std::nullopt;
    victory_seen_ = true;
    if (player < 0 || result->player < 0 || !GameAudioHost::battle_result_gate(result->type, result->silent)) return std::nullopt;
    return result->player == player || !view.is_enemy(player, result->player);
}

BattleObservers::Intro BattleObservers::intro(const sim::BattleReadView& view, const galactic::GalacticSim& g,
                                              const audio::FactionAudio* faction, int32_t me) {
    constexpr uint32_t kIntroDelayFrames = 10u * 30u;  // 10 s x FPS (0x140b0a340 = 30) of mode frames
    if (intro_decided_ || view.frame() < kIntroDelayFrames) return {};
    intro_decided_ = true;  // step 3: set before the side test, so a battle without a local side stays silent
    const auto* request = view.battle_request();
    if (!request || request->linked || !faction || me < 0) return {};
    const auto& rq = *request;
    if (me != rq.info.attacker && me != rq.info.defender) return {};
    const PlanetIndex pi = rq.info.planet;
    GameAudioHost::IntroSpeechFacts f;
    f.land = rq.info.kind == galactic::ConflictKind::Land;
    f.attacker = me == rq.info.attacker;
    int32_t owned = 0;  // 0x4b2080: planets the local player owns
    for (const galactic::PlanetState& p : g.planets())
        if (p.is_planet && p.owner == me) ++owned;
    f.last_location = owned < 2;
    f.raid = view.land_raid();  // [M] the land force split's raid test stands for conflict record +0x50
    f.defender_playable = false;
    if (rq.info.defender >= 0 && static_cast<size_t>(rq.info.defender) < g.players().size()) {
        const uint32_t df = g.players()[static_cast<size_t>(rq.info.defender)].faction;
        f.defender_playable = df < g.rules().factions.size() && g.rules().factions[df].is_playable;
    }
    // 0x35d930 / 0x35d800: an object of the type at the battle's planet (orbit fleets and their contents,
    // then the surface), any owner. [M] walked through GalacticSim::contents_of, three levels deep.
    const auto present = [&](std::string_view name) {
        const objects::ObjectStore& gst = g.store();
        const objects::TypeIndex t = gst.object_types().resolve_name(name);
        if (t == objects::kNone || pi == kInvalidPlanet || static_cast<size_t>(pi) >= g.planets().size()) return false;
        std::vector<objects::ObjectHandle> level = g.contents_of(g.planets()[pi].object);
        for (int depth = 0; depth < 3 && !level.empty(); ++depth) {
            std::vector<objects::ObjectHandle> next;
            for (const objects::ObjectHandle h : level) {
                if (!gst.alive(h)) continue;
                if (gst.type(h) == t) return true;
                for (const objects::ObjectHandle c : g.contents_of(h)) next.push_back(c);
            }
            level = std::move(next);
        }
        return false;
    };
    Intro line{GameAudioHost::intro_speech_pick(faction->fields, f, present), {}};
    // ledger: consumes Faction.Tactical_Intro_Command_Bar_Movie_Name
    if (const uint32_t mine = g.players()[static_cast<size_t>(me)].faction; !line.speech.empty() && mine < g.rules().factions.size())
        line.movie = ascii_trim(g.rules().factions[mine].xml_text("Tactical_Intro_Command_Bar_Movie_Name"));
    return line;
}

std::vector<TswCue> BattleObservers::tick_events(const sim::BattleReadView& view, const objects::ObjectStore& store,
                                                  int32_t player, const std::function<float(objects::TypeIndex)>& height) {
    const auto* records = view.tick_records();
    if (!records) return {};
    for (const auto& e : records->bounties_paid()) {
        if (e.player != player) continue;
        bounty(view, e.at, e.amount, e.type >= 0 ? height(static_cast<objects::TypeIndex>(e.type)) : 0.0f);
    }
    return tsw_cues(records->special_weapon_events(), store);
}

void BattleObservers::bounty(const sim::BattleReadView& view, Vec3 at, int32_t amount, float z) {
    char n[16];
    std::snprintf(n, sizeof n, "%+d", amount);  // DAT_14085ceb0 L"%+d"
    at.z += z;
    texts_.push_back({at, view.frame(), std::u32string(n, n + std::strlen(n))});
}

std::span<const BattleObservers::FlyText> BattleObservers::live_texts(const sim::BattleReadView& view) {
    const int64_t now = view.frame();
    std::erase_if(texts_, [now](const FlyText& r) {
        return !ui::fly_text_look(static_cast<int32_t>(std::clamp<int64_t>(now - r.start, -1, ui::kFlyTextFrames + 1))).alive;
    });
    return texts_;
}

// End_Control_Transition_Radar_Event: friendly to either owner. The first sighting only seeds the detector.
void BattleObservers::capture_changes(const sim::BattleReadView& rv, std::span<const HudObject> drawn, int32_t me,
                                      const ui::RadarSettings& settings, const std::function<std::string(uint32_t)>& event) {
    if (!rv.capture_points_enabled()) return;
    const auto friendly = [&rv, me](int32_t o) { return me >= 0 && o >= 0 && (o == me || !rv.is_enemy(me, o)); };
    for (size_t i = 0; i < rv.capture_point_count(); ++i) {
        const auto pid = rv.capture_point_at(i);
        const int32_t now = rv.capture_owner(pid);
        const auto [it, fresh] = capture_owner_.try_emplace(static_cast<int64_t>(pid), now);
        const int32_t was = it->second;
        it->second = now;
        if (fresh || !control_transition_ping(was, now, friendly(was), friendly(now))) continue;
        const auto id = static_cast<uint32_t>(pid);
        const auto o = std::lower_bound(drawn.begin(), drawn.end(), id, [](const HudObject& x, uint32_t v) { return x.id < v; });
        if (o == drawn.end() || o->id != id) continue;
        const std::string name = event(o->type);
        if (!name.empty()) radar_events.add(settings, name, o->position.x, o->position.y);
    }
}

void BattleObservers::capture_changes(const PublishedRadarTickBatch& batch, const std::function<bool(int32_t)>& is_enemy,
                                      int32_t me, const ui::RadarSettings& settings) {
    if (!batch.capture_points_enabled) return;
    const auto friendly = [&](int32_t o) { return me >= 0 && o >= 0 && (o == me || !(is_enemy && is_enemy(o))); };
    for (const RadarCaptureOwnerNote& note : batch.capture_owners) {
        const auto [it, fresh] = capture_owner_.try_emplace(static_cast<int64_t>(note.id), note.owner);
        const int32_t was = it->second;
        it->second = note.owner;
        if (fresh || !control_transition_ping(was, note.owner, friendly(was), friendly(note.owner))) continue;
        if (!note.end_event.empty()) radar_events.add(settings, note.end_event, note.x, note.y);
    }
}

void BattleObservers::fill(const sim::BattleReadView* view, const objects::ObjectStore* store, int32_t me,
                           const std::function<std::u32string(objects::TypeIndex)>& label, ui::TacticalHudFrame& hf) {
    hf.radar_events = &radar_events;
    hf.fleet_preview = goals_;
    // A valid offer behind the camera stays open.
    if (view && store && sell_object_ != 0) {
        const auto& st = *store;
        const auto id = static_cast<objects::ObjectId>(sell_object_);
        const std::optional<int32_t> refund =
            me >= 0 ? view->sell_refund(st, static_cast<uint8_t>(me), id) : std::nullopt;
        if (!refund) {
            sell_object_ = 0;
        } else {
            const objects::ObjectHandle sh = st.find(id);
            const Vec3 p = st.position(sh);
            float sx = 0.0f, sy = 0.0f;
            if (ui::project(hf.world.view, {p.x, p.y, p.z}, sx, sy)) {
                hf.sell.object = sell_object_;
                hf.sell.anchor_px = {sx, sy};
                hf.sell.name = label(st.type(sh));
                hf.sell.refund = *refund;
            }
        }
    }
    projected_.clear();
    if (view) {
        const int64_t now = view->frame();
        for (const FlyText& r : live_texts(*view)) {
            const ui::FlyTextLook l = ui::fly_text_look(static_cast<int32_t>(now - r.start));
            float sx = 0.0f, sy = 0.0f;
            if (!ui::project(hf.world.view, {r.at.x, r.at.y, r.at.z}, sx, sy)) continue;
            projected_.push_back({{sx, sy}, l.rise, l.alpha, r.text});
        }
        hf.fly_texts = projected_;
    } else {
        texts_.clear();
    }
    if (palette_unit_ != 0) {
        const auto h = store ? store->find(static_cast<objects::ObjectId>(palette_unit_)) : objects::ObjectHandle{};
        if (view && store && store->alive(h) && store->owner(h) == me) {
            hf.palette.unit = palette_unit_;
            hf.palette.click_px = palette_px_;
        } else {
            palette_unit_ = 0;
        }
    }
}

void BattleObservers::fill_published(const PublishedPickView* pv, int32_t me,
                                     const std::function<std::u32string(objects::TypeIndex)>& label, ui::TacticalHudFrame& hf) {
    hf.radar_events = &radar_events;
    hf.fleet_preview = goals_;
    if (pv && sell_object_ != 0) {
        const PublishedPickObject* po = pv->find(sell_object_);
        if (!po || !po->sellable || po->sell_refund < 0) {
            sell_object_ = 0;
        } else {
            float sx = 0.0f, sy = 0.0f;
            if (ui::project(hf.world.view, {po->position.x, po->position.y, po->position.z}, sx, sy)) {
                hf.sell.object = sell_object_;
                hf.sell.anchor_px = {sx, sy};
                hf.sell.name = label ? label(po->type) : std::u32string{};
                hf.sell.refund = po->sell_refund;
            }
        }
    }
    projected_.clear();
    texts_.clear();
    if (palette_unit_ != 0) {
        const PublishedPickObject* po = pv ? pv->find(palette_unit_) : nullptr;
        if (po && po->alive && po->owner == me) {
            hf.palette.unit = palette_unit_;
            hf.palette.click_px = palette_px_;
        } else {
            palette_unit_ = 0;
        }
    }
}

void BattleObservers::preview(const sim::BattleReadView* view, const sim::TacticalMode& mode, int32_t player,
                              std::span<const uint32_t> selection, const std::optional<ui::MoveAim>& aim) {
    goals_.clear();
    if (!view || !aim) return;
    std::vector<objects::ObjectId> sel;
    for (const uint32_t id : selection) sel.push_back(static_cast<objects::ObjectId>(id));
    const float facing = aim->has_facing ? aim->facing_deg : tactical::movement::kNoFacing;
    for (const sim::FleetGroups::LockedMove& m :
         view->fleet_move_preview(mode, static_cast<uint8_t>(player), sel, aim->anchor.x, aim->anchor.y, facing))
        for (const sim::FleetGroups::MemberGoal& g : m.goals)
            goals_.push_back(ui::HudFleetGoal{static_cast<uint32_t>(g.id), g.goal.x, g.goal.y});
}

void BattleObservers::flash(uint32_t ship, uint32_t index, double now) {
    flashes_[(static_cast<uint64_t>(ship) << 8) | index] = now;
}

double BattleObservers::flash_start(uint32_t ship, uint32_t index) const {
    const auto it = flashes_.find((static_cast<uint64_t>(ship) << 8) | index);
    return it == flashes_.end() ? -1.0 : it->second;
}

void BattleObservers::toggle_tether(std::span<const uint32_t> selection) {
    tether_id_ = ui::tether_toggle(tether_id_, selection);
}

std::optional<ui::Vec3> BattleObservers::tether(const std::function<std::optional<ui::Vec3>(uint32_t)>& find) {
    if (!tether_id_) return std::nullopt;
    auto center = find(tether_id_);
    if (!center) tether_id_ = 0;
    return center;
}

}  // namespace alamo::game
