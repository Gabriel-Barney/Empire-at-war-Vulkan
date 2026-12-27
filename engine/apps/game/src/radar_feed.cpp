#include "alamo/game/radar_feed.hpp"
#include "alamo/objects/game_object_types.hpp"

#include <algorithm>

#include "alamo/core/ascii.hpp"
#include "alamo/data/values.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/battle_records.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/lua/story_model.hpp"
#endif

namespace alamo::game {

std::vector<ui::RadarField> radar_asteroid_fields(std::span<const tactical::abilities::SpaceField> fields, const RadarFieldBoxFn& box) {
    std::vector<ui::RadarField> out;
    for (const tactical::abilities::SpaceField& f : fields) {
        // #1021 (0x362580 [H]): Is_Asteroid_Field, Is_Nebula or Is_Ion_Storm; an Is_Impassable_Asteroid prop is not a field.
        constexpr uint32_t kKinds = tactical::abilities::kFieldAsteroid | tactical::abilities::kFieldNebula | tactical::abilities::kFieldIonStorm;
        if (!(f.kinds & kKinds)) continue;
        ui::RadarField r{f.x, f.y, f.radius};
        float x = 0, y = 0, hx = 0, hy = 0;
        if (box && box(static_cast<int32_t>(f.id), x, y, hx, hy) && hx > 0.0f && hy > 0.0f) {
            r = {x, y, f.radius, 0.5f * hx, 0.5f * hy};  // #1069 (0x268fb0 [H]): semi-axes 0.5 x the box's half extents
        } else if (!(f.radius > 0.0f)) {
            continue;
        }
        out.push_back(r);
    }
    return out;
}

std::vector<uint8_t> radar_land_terrain(const terrain::MapData& map, std::span<const uint32_t> effective, uint32_t gw, uint32_t gh,
                                        const ui::PassabilityPalette& palette, uint32_t size, float min_x, float min_y, float max_x,
                                        float max_y, const std::array<float, 4>* camera_box) {
    if ((!map.passability_present && map.legacy_passability.empty()) || effective.empty() || gw == 0 || gh == 0) return {};
    ui::RadarTerrainSource src;
    if (camera_box) {
        const std::array<float, 4>& b = *camera_box;
        src.has_box = true;
        src.box_cx = 0.5f * (b[0] + b[2]);
        src.box_cy = 0.5f * (b[1] + b[3]);
        src.box_hx = 0.5f * (b[2] - b[0]);
        src.box_hy = 0.5f * (b[3] - b[1]);
    }
    src.cells = effective;
    src.gw = gw;
    src.gh = gh;
    if (map.terrain.present && map.terrain.header.water_type != terrain::WaterType::None) {
        const terrain::Terrain* tr = &map.terrain;
        src.water = [tr](float x, float y) { return tr->header.water_height >= tr->sample_height(x, y); };
    }
    return ui::radar_terrain_rgba(src, palette, size, min_x, min_y, max_x, max_y);
}

std::vector<uint8_t> radar_land_terrain(const terrain::MapData& map, const tactical::movement::PassabilityGrid& grid,
                                        const ui::PassabilityPalette& palette, uint32_t size, float min_x, float min_y, float max_x,
                                        float max_y, const std::array<float, 4>* camera_box) {
    return radar_land_terrain(map, grid.effective_values(), grid.width(), grid.height(), palette, size, min_x, min_y, max_x, max_y,
                              camera_box);
}

size_t PublishedRadarTickBatch::retained_bytes() const {
    size_t n = sizeof(PublishedRadarTickBatch) + deaths.size() * sizeof(RadarDeathNote) +
               capture_points.size() * sizeof(RadarCapturePointNote) +
               capture_owners.size() * sizeof(RadarCaptureOwnerNote) +
               gravity.size() * sizeof(RadarGravityNote) + blips.size() * sizeof(RadarBlipNote);
    for (const RadarCapturePointNote& p : capture_points) n += p.begin_event.size();
    for (const RadarCaptureOwnerNote& o : capture_owners) n += o.end_event.size();
    for (const RadarBlipNote& b : blips) n += b.name.size();
    return n;
}

PublishedRadarTickBatch capture_radar_tick(const sim::BattleReadView& rv, const objects::ObjectStore& store,
                                           const objects::GameObjectTypes& types, std::span<const ui::HudTypeInfo> hud_types,
                                           int32_t local_player, const lua::StoryModel* story, bool& gravity_synced,
                                           std::vector<objects::ObjectId>& gravity_held) {
    PublishedRadarTickBatch out;
    for (const tactical::combat::DeathEvent& d : rv.deaths()) {
        const objects::ObjectHandle h = store.find(static_cast<objects::ObjectId>(d.id));
        if (!store.exists(h)) continue;
        const objects::TypeIndex t = store.type(h);
        RadarDeathNote n;
        n.x = store.position(h).x;
        n.y = store.position(h).y;
        n.visible = !rv.fog_object_hidden(local_player, static_cast<objects::ObjectId>(d.id), false);
        n.visible_on_radar = t >= hud_types.size() || hud_types[t].visible_on_radar;
        out.deaths.push_back(n);
    }

    const auto push_gravity = [&](objects::ObjectId id, bool on, float x, float y) {
        out.gravity.push_back({id, on, x, y});
        const auto it = std::find(gravity_held.begin(), gravity_held.end(), id);
        if (on) {
            if (it == gravity_held.end()) gravity_held.push_back(id);
        } else if (it != gravity_held.end()) {
            gravity_held.erase(it);
        }
    };
    if (!gravity_synced) {
        gravity_synced = true;
        for (uint32_t slot = 0; slot < store.capacity(); ++slot) {
            const objects::ObjectHandle h = store.handle_of_slot(slot);
            if (h && store.alive(h) && rv.gravity_field_on(store.id(h))) {
                const Vec3 pos = store.position(h);
                push_gravity(store.id(h), true, pos.x, pos.y);
            }
        }
    }
    if (const sim::BattleRecords* rec = rv.tick_records()) {
        for (const sim::BattleRecords::GravityPowerEvent& e : rec->gravity_power_changes()) {
            const objects::ObjectHandle h = store.find(e.generator);
            if (store.exists(h)) {
                const Vec3 pos = store.position(h);
                push_gravity(e.generator, e.on, pos.x, pos.y);
            } else if (!e.on) {
                push_gravity(e.generator, false, 0.0f, 0.0f);
            }
        }
    }
    for (size_t i = 0; i < gravity_held.size();) {
        const objects::ObjectId id = gravity_held[i];
        const objects::ObjectHandle h = store.find(id);
        if (!store.exists(h) || !store.alive(h)) {
            out.gravity.push_back({id, false, 0.0f, 0.0f});
            gravity_held.erase(gravity_held.begin() + static_cast<ptrdiff_t>(i));
        } else {
            ++i;
        }
    }

    out.capture_points_enabled = rv.capture_points_enabled();
    if (out.capture_points_enabled) {
        for (size_t i = 0; i < rv.capture_point_count(); ++i) {
            const objects::ObjectId id = rv.capture_point_at(i);
            const objects::ObjectHandle h = store.find(id);
            if (!store.exists(h)) continue;
            const Vec3 pos = store.position(h);
            const objects::TypeIndex t = store.type(h);
            const int32_t owner = rv.capture_owner(id);
            RadarCapturePointNote n;
            n.id = id;
            n.owner = owner;
            n.pending = rv.capture_pending(id);
            n.progress = rv.capture_progress(id);
            n.x = pos.x;
            n.y = pos.y;
            n.visible = !rv.fog_object_hidden(local_player, id, false);
            if (t < types.size()) n.begin_event = std::string(data::trim(types.get_string(t, "Begin_Control_Transition_Radar_Event")));
            out.capture_points.push_back(std::move(n));

            RadarCaptureOwnerNote co;
            co.id = id;
            co.owner = owner;
            co.x = pos.x;
            co.y = pos.y;
            if (t < types.size()) co.end_event = std::string(data::trim(types.get_string(t, "End_Control_Transition_Radar_Event")));
            out.capture_owners.push_back(std::move(co));
        }
    }
#ifdef ALAMO_SIM_HAVE_STORY
    if (story) {
        for (const lua::StoryBlip& b : story->blips()) {
            if (b.name.empty()) continue;
            RadarBlipNote n;
            n.name = b.name;
            if (b.object_id < 0) {
                n.valid = true;
                n.x = b.x;
                n.y = b.y;
                out.blips.push_back(std::move(n));
                continue;
            }
            const objects::ObjectHandle h = store.find(static_cast<objects::ObjectId>(b.object_id));
            n.valid = store.exists(h) && store.alive(h);
            if (n.valid) {
                n.x = store.position(h).x;
                n.y = store.position(h).y;
            }
            out.blips.push_back(std::move(n));
        }
    }
#else
    (void)story;
#endif
    return out;
}

void RadarFeed::reset() {
    progress_.clear();
    gravity_events_.clear();
    gravity_synced_ = false;
    death_pings_ = transition_pings_ = 0;
}

void RadarFeed::deaths(std::span<const RadarDeathNote> notes, const ui::RadarSettings& settings, ui::RadarEvents& events,
                       const std::string& event) {
    if (event.empty()) return;
    for (const RadarDeathNote& n : notes) {
        if (!n.visible || !n.visible_on_radar) continue;
        if (events.add(settings, event, n.x, n.y) != 0) ++death_pings_;  // 0: Use_Event_System off, nothing placed
    }
}

void RadarFeed::capture_points(std::span<const RadarCapturePointNote> points, const ui::RadarSettings& settings, ui::RadarEvents& events) {
    for (const RadarCapturePointNote& p : points) {
        const auto it = progress_.find(p.id);
        const float before = it == progress_.end() ? 0.0f : it->second;
        // Progress leaves 0 towards a controller other than the owner (0x501980: "from 0 play ... Begin_Control_Transition").
        if (before <= 0.0f && p.progress > 0.0f && p.pending >= 0 && p.pending != p.owner && p.visible && !p.begin_event.empty()) {
            if (events.add(settings, p.begin_event, p.x, p.y) != 0) ++transition_pings_;
        }
        progress_[p.id] = p.progress;
    }
}

void RadarFeed::blips(std::span<const RadarBlipNote> notes, ui::RadarEvents& events) {
    for (const RadarBlipNote& n : notes)
        if (n.valid) events.set_marker(n.name, n.x, n.y);
    for (const std::string& name : events.marker_names()) {
        const bool listed = std::any_of(notes.begin(), notes.end(), [&](const RadarBlipNote& n) { return ascii_iequals(n.name, name); });
        if (!listed) events.remove_marker(name);
    }
}

void RadarFeed::gravity(std::span<const RadarGravityNote> changes, const ui::RadarSettings& settings, ui::RadarEvents& events) {
    for (const RadarGravityNote& c : changes) {
        if (c.on) {
            gravity_events_[c.generator] = events.add(settings, "Interdict_Activated", c.x, c.y);
            continue;
        }
        const auto it = gravity_events_.find(c.generator);
        if (it == gravity_events_.end()) continue;
        events.remove(it->second);  // a no-op when a later single-instance event replaced it
        gravity_events_.erase(it);
    }
}

std::vector<RadarGravityNote> RadarFeed::gravity_notes(const sim::LiveBattleReadView& rv, const objects::ObjectStore& store) {
    std::vector<RadarGravityNote> notes;
    const auto at = [&](objects::ObjectHandle h, objects::ObjectId id, bool on) {
        return RadarGravityNote{id, on, store.position(h).x, store.position(h).y};
    };
    if (!gravity_synced_) {
        // [port] the first tick after reset() (a new battle, or a load): the generators already under power raise their
        // event, since the feed's held events are not saved and the battle's first tick is not fed (begin_battle).
        gravity_synced_ = true;
        for (uint32_t slot = 0; slot < store.capacity(); ++slot) {
            const objects::ObjectHandle h = store.handle_of_slot(slot);
            if (h && store.alive(h) && rv.gravity_field_on(store.id(h))) notes.push_back(at(h, store.id(h), true));
        }
    }
    for (const sim::BattleRecords::GravityPowerEvent& e : rv.tick_records()->gravity_power_changes()) {
        const objects::ObjectHandle h = store.find(e.generator);
        if (store.exists(h)) {
            notes.push_back(at(h, e.generator, e.on));
        } else if (!e.on) {
            notes.push_back({e.generator, false, 0.0f, 0.0f});
        }
    }
    for (const auto& held : gravity_events_) {  // [port] the generator is gone: its event goes too
        const objects::ObjectHandle h = store.find(held.first);
        if (!store.exists(h) || !store.alive(h)) notes.push_back({held.first, false, 0.0f, 0.0f});
    }
    return notes;
}

void RadarFeed::battle_tick(const sim::TacticalBattle& battle, const objects::ObjectStore& store, const objects::GameObjectTypes& types,
                            std::span<const ui::HudTypeInfo> hud_types, int32_t local_player, const lua::StoryModel* story,
                            const ui::RadarSettings& settings, ui::RadarEvents& events) {
    const sim::LiveBattleReadView rv(battle);  // #811
    std::vector<RadarDeathNote> deaths_now;
    for (const tactical::combat::DeathEvent& d : rv.deaths()) {
        const objects::ObjectHandle h = store.find(static_cast<objects::ObjectId>(d.id));
        if (!store.exists(h)) continue;
        const objects::TypeIndex t = store.type(h);
        RadarDeathNote n;
        n.x = store.position(h).x;
        n.y = store.position(h).y;
        n.visible = !rv.fog_object_hidden(local_player, static_cast<objects::ObjectId>(d.id), false);
        n.visible_on_radar = t >= hud_types.size() || hud_types[t].visible_on_radar;
        deaths_now.push_back(n);
    }
    deaths(deaths_now, settings, events);
    gravity(gravity_notes(rv, store), settings, events);
    if (rv.capture_points_enabled()) {
        std::vector<RadarCapturePointNote> pts;
        for (size_t i = 0; i < rv.capture_point_count(); ++i) {
            const objects::ObjectId id = rv.capture_point_at(i);
            const objects::ObjectHandle h = store.find(id);
            if (!store.exists(h)) continue;
            RadarCapturePointNote n;
            n.id = id;
            n.owner = rv.capture_owner(id);
            n.pending = rv.capture_pending(id);
            n.progress = rv.capture_progress(id);
            n.x = store.position(h).x;
            n.y = store.position(h).y;
            n.visible = !rv.fog_object_hidden(local_player, id, false);
            const objects::TypeIndex t = store.type(h);
            if (t < types.size()) n.begin_event = std::string(data::trim(types.get_string(t, "Begin_Control_Transition_Radar_Event")));
            pts.push_back(std::move(n));
        }
        capture_points(pts, settings, events);
    }
#ifdef ALAMO_SIM_HAVE_STORY
    std::vector<RadarBlipNote> notes;
    if (story) {
        for (const lua::StoryBlip& b : story->blips()) {
            if (b.name.empty()) continue;  // a galactic planet highlight (Add_Radar_Blip(planet)), not a radar blip
            RadarBlipNote n;
            n.name = b.name;
            if (b.object_id < 0) {  // a blip at a fixed position (AI target / task force / position argument)
                n.valid = true;
                n.x = b.x;
                n.y = b.y;
                notes.push_back(std::move(n));
                continue;
            }
            const objects::ObjectHandle h = store.find(static_cast<objects::ObjectId>(b.object_id));
            n.valid = store.exists(h) && store.alive(h);
            if (n.valid) {
                n.x = store.position(h).x;
                n.y = store.position(h).y;
            }
            notes.push_back(std::move(n));
        }
    }
    blips(notes, events);
#else
    (void)story;
#endif
}

void RadarFeed::battle_tick(const PublishedRadarTickBatch& batch, const ui::RadarSettings& settings, ui::RadarEvents& events) {
    deaths(batch.deaths, settings, events);
    gravity(batch.gravity, settings, events);
    if (batch.capture_points_enabled) capture_points(batch.capture_points, settings, events);
    blips(batch.blips, events);
}

bool BattleRadar::take_update(bool have_fog, uint64_t uploads) {
    if (!have_fog || uploads == fog_uploads_) return false;
    fog_uploads_ = uploads;
    return true;
}

void RadarDisplay::paint(BattleRadar& radar, ui::RadarFieldPaint box, std::span<const uint8_t> visibility,
                         uint32_t width, uint32_t height, bool space) {
    const uint32_t ts = radar.terrain.empty() ? 0u : terrain_size;
    image_.build(terrain_size, radar.terrain, ts, ts, visibility, width, height, space ? settings.space_fow : settings.land_fow, box);
    radar.painted = !image_.empty();
}

void RadarDisplay::paint_fields(BattleRadar& radar, ui::RadarFieldPaint box, uint32_t size) {
    if (radar.fields.empty() || radar.fields_size == size) return;
    box.fields = radar.fields;
    box.fill = settings.space_asteroid;
    box.border = settings.space_asteroid_border;
    fields_.build(size, {}, 0, 0, {}, 0, 0, {}, box);
    radar.fields_size = size;
}

}  // namespace alamo::game
