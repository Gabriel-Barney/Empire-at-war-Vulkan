#include "alamo/ai/tactical/threat_grid.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>

#include "alamo/core/sim_crc.hpp"
#include "alamo/core/sim_rng.hpp"

namespace alamo::ai::tactical {

namespace {

// Truncation toward 0 of a float that may be far out of int range (clamped).
int32_t trunc_i(float v) {
    if (!(v > -2.0e9f)) return -2000000000;
    if (v >= 2.0e9f) return 2000000000;
    return static_cast<int32_t>(v);
}

// 0x22f9f0: rounds away from zero (ceil for x >= 0, floor below) [H].
float round_away_from_zero(float x) { return x >= 0.0f ? std::ceil(x) : std::floor(x); }

// Stamp <= frame on wrapping u32 frames (signed difference).
bool stamp_due(uint32_t stamp, uint32_t frame) { return static_cast<int32_t>(frame - stamp) >= 0; }

bool is_grid_hard_point(const PerceptionHardPoint& hp) {
    return hp.type >= kFirstGridHardPointType && hp.type <= kLastGridHardPointType && hp.grid_flag;
}

float hard_point_power(const PerceptionWorld& w, const PerceptionObject& o, int32_t index) {
    if (index < 0) return o.combat_power;
    if (!w.hard_points) {
        if (static_cast<size_t>(index) < o.hard_points.size()) return o.hard_points[static_cast<size_t>(index)].power;
        return 0.0f;
    }
    thread_local std::vector<PerceptionHardPoint> tmp;
    w.object_hard_points(o, tmp);
    if (static_cast<size_t>(index) < tmp.size()) return tmp[static_cast<size_t>(index)].power;
    return 0.0f;
}

// hard_point_power over one walk in which nothing changes: an object's hard points are read once for all its entries
// (they are listed next to each other), not once per entry.
struct HardPointPowers {
    int32_t id = -1;
    std::vector<PerceptionHardPoint> hps;
    float operator()(const PerceptionWorld& w, const PerceptionObject& o, int32_t index) {
        if (index < 0 || !w.hard_points) return hard_point_power(w, o, index);
        if (o.id != id) {
            w.object_hard_points(o, hps);
            id = o.id;
        }
        return static_cast<size_t>(index) < hps.size() ? hps[static_cast<size_t>(index)].power : 0.0f;
    }
};

}  // namespace

UnitAiStamps draw_unit_ai_stamps(SimRng& rng, uint32_t frame) {
    const auto f = static_cast<int32_t>(frame);
    UnitAiStamps s;
    s.reprojection_check = f + rng.range_int(0, kUnitAiCheckSpread) - kUnitAiCheckSpread;  // first draw (+0x20)
    s.second = f + rng.range_int(0, kUnitAiSecondSpread) - kUnitAiSecondSpread;            // second draw (+0x34)
    return s;
}

AttackSquare attack_position_square(const TacticalPerceptionGrid& g, const PerceptionWorld& w, int32_t self, const Vec3f& t, float d) {
    GridQuery q;
    q.self = self;
    q.ally = false;
    const float cx[4] = {t.x, t.x - d, t.x - d, t.x};
    const float cy[4] = {t.y, t.y, t.y - d, t.y - d};
    std::vector<uint32_t> cells;
    AttackSquare best;
    for (int k = 0; k < 4; ++k) {
        g.rect_cells({cx[k], cy[k], cx[k] + d, cy[k] + d}, cells);
        const float threat = g.cells_force(w, cells, q);
        if (k == 0 || threat < best.threat) {
            best.index = k;
            best.threat = threat;
        }
    }
    best.centre = Vec3f{cx[best.index] + 0.5f * d, cy[best.index] + 0.5f * d, 0.0f};
    return best;
}

ThreatGridConfig threat_grid_config(TacticalMode mode, const TacticalAiConstants& c) {
    ThreatGridConfig g;
    g.fog_cells_per_threat_cell = c.fog_cells_per_threat_cell;
    const bool space = mode == TacticalMode::Space;
    g.desired_fow_cell_size = space ? c.desired_space_fow_cell_size : c.desired_land_fow_cell_size;
    g.threat_range_cap = space ? c.space_threat_range_cap : c.land_threat_range_cap;
    g.threat_look_ahead_time = space ? c.space_threat_look_ahead_time : c.land_threat_look_ahead_time;
    g.ai_uses_fog_of_war = space ? c.ai_uses_fow_space : c.ai_uses_fow_land;
    return g;
}

void TacticalPerceptionGrid::init(TacticalMode mode, const Rect2& map, uint32_t players, const ThreatGridConfig& cfg) {
    *this = TacticalPerceptionGrid();
    mode_ = mode;
    cfg_ = cfg;
    players_ = players;
    left_ = map.min_x;
    right_ = map.max_x;
    top_ = map.max_y;
    bottom_ = map.min_y;
    const float ex = right_ - left_, ey = top_ - bottom_;
    auto fow_cells = [&](float extent) {
        if (!(cfg.desired_fow_cell_size > 0.0f) || !(extent > 0.0f)) return 0;
        const float n = round_away_from_zero(extent / cfg.desired_fow_cell_size);  // 0x22f9f0 [H]
        if (!(n > 0.0f)) return 0;
        return n >= static_cast<float>(kMaxFowCellsPerAxis) ? kMaxFowCellsPerAxis : static_cast<int32_t>(n);
    };
    fow_x_ = fow_cells(ex);
    fow_y_ = fow_cells(ey);
    const int32_t k = std::max(1, cfg.fog_cells_per_threat_cell);
    nx_ = (fow_x_ + k - 1) / k;
    ny_ = (fow_y_ + k - 1) / k;
    if (nx_ <= 0 || ny_ <= 0) {
        nx_ = ny_ = 0;
        return;
    }
    cell_w_ = ex / static_cast<float>(nx_);
    cell_h_ = ey / static_cast<float>(ny_);
    half_diag_ = std::sqrt(cell_w_ * cell_w_ + cell_h_ * cell_h_) / 2.0f;
    const uint32_t cells = cell_count();
    live_.assign(cells, {});
    threat_.assign(players, std::vector<float>(cells, 0.0f));
    snapshot_.assign(players, std::vector<float>(cells, 0.0f));
    last_seen_.assign(players, std::vector<int32_t>(cells, 0));
    memory_.assign(players, std::vector<std::vector<uint32_t>>(cells));
    player_objects_.assign(players, {});
}

int32_t TacticalPerceptionGrid::cell_clamped(float x, float y) const {
    if (!valid()) return -1;
    const int32_t col = std::clamp(trunc_i((x - left_) / cell_w_), 0, nx_ - 1);
    const int32_t row = std::clamp(trunc_i((top_ - y) / cell_h_), 0, ny_ - 1);
    return row * nx_ + col;
}

int32_t TacticalPerceptionGrid::cell_strict(float x, float y) const {
    if (!valid()) return -1;
    if (!(x >= left_ && x <= right_ && y >= bottom_ && y <= top_)) return -1;
    return cell_clamped(x, y);
}

Vec3f TacticalPerceptionGrid::cell_center(int32_t col, int32_t row) const {
    return {left_ + (static_cast<float>(col) + 0.5f) * cell_w_, top_ - (static_cast<float>(row) + 0.5f) * cell_h_, 0.0f};
}

void TacticalPerceptionGrid::footprint(float gx, float gy, float r, int32_t& c0, int32_t& c1, int32_t& r0, int32_t& r1) const {
    c0 = std::max(0, trunc_i((gx - r) / cell_w_));
    c1 = std::min(nx_ - 1, trunc_i((gx + r) / cell_w_));
    r0 = std::max(0, trunc_i((gy - r) / cell_h_));
    r1 = std::min(ny_ - 1, trunc_i((gy + r) / cell_h_));
}

void TacticalPerceptionGrid::rect_cells(const Rect2& r, std::vector<uint32_t>& out) const {
    out.clear();
    if (!valid()) return;
    const int32_t c0 = std::max(0, trunc_i((r.min_x - left_) / cell_w_));
    const int32_t c1 = std::min(nx_ - 1, trunc_i((r.max_x - left_) / cell_w_));
    const int32_t r0 = std::max(0, trunc_i((top_ - r.max_y) / cell_h_));
    const int32_t r1 = std::min(ny_ - 1, trunc_i((top_ - r.min_y) / cell_h_));
    if (r1 >= r0 && c1 >= c0) out.reserve(static_cast<size_t>(r1 - r0 + 1) * static_cast<size_t>(c1 - c0 + 1));
    for (int32_t row = r0; row <= r1; ++row)
        for (int32_t col = c0; col <= c1; ++col) out.push_back(static_cast<uint32_t>(row * nx_ + col));
}

void TacticalPerceptionGrid::zone_cells(const HintZone& z, std::vector<uint32_t>& out) const {
    out.clear();
    if (!valid()) return;
    for (const uint32_t packed : z.cells) {
        const auto x = static_cast<int32_t>(packed & 0xFFFFu), y = static_cast<int32_t>(packed >> 16);
        if (x < nx_ && y < ny_) out.push_back(static_cast<uint32_t>(y * nx_ + x));
    }
}

uint32_t TacticalPerceptionGrid::alloc_entry() {
    if (!free_entries_.empty()) {
        const uint32_t i = free_entries_.back();
        free_entries_.pop_back();
        entries_[i] = Entry();
        entries_[i].in_use = true;
        return i;
    }
    entries_.emplace_back();
    entries_.back().in_use = true;
    return static_cast<uint32_t>(entries_.size() - 1);
}

void TacticalPerceptionGrid::refresh_entry(const PerceptionWorld&, const PerceptionObject& o, Entry& e,
                                           std::span<const PerceptionHardPoint> hps) const {
    float r = 0.0f;
    Vec3f p = o.position;
    bool destroyed = false;
    if (e.hard_point < 0) {
        r = o.max_attack_range;
    } else if (static_cast<size_t>(e.hard_point) < hps.size()) {
        const PerceptionHardPoint& hp = hps[static_cast<size_t>(e.hard_point)];
        if (hp.destroyable && hp.destroyed) {
            destroyed = true;
        } else {
            r = hp.weapon_range;
            if (hp.turret) p = hp.world_position;
        }
    } else {
        destroyed = true;  // hard point vanished [port]
    }
    if (destroyed) {
        r = -1.0f;
    } else {
        if (o.mobile) r = r + o.speed * cfg_.threat_look_ahead_time;
        r = std::max(r, half_diag_);
        r = std::min(r, cfg_.threat_range_cap);
    }
    e.radius = r;
    e.gx = p.x - left_;
    e.gy = top_ - p.y;
    e.area = 4.0f * r * r;
    e.center_cell = cell_clamped(p.x, p.y);
}

float TacticalPerceptionGrid::entry_power(const PerceptionObject& o, const Entry& e, std::span<const PerceptionHardPoint> hps) const {
    if (e.hard_point < 0) return o.combat_power;
    if (static_cast<size_t>(e.hard_point) < hps.size()) return hps[static_cast<size_t>(e.hard_point)].power;
    return 0.0f;
}

void TacticalPerceptionGrid::add_entry(const PerceptionWorld& w, const PerceptionObject& o, uint32_t ei,
                                       std::span<const PerceptionHardPoint> hps) {
    Entry& e = entries_[ei];
    e.projected = false;
    if (e.radius < 0.0f) return;  // destroyed hard point: not projected
    footprint(e.gx, e.gy, e.radius, e.c0, e.c1, e.r0, e.r1);
    const float power = entry_power(o, e, hps);
    e.v = power * cell_w_ * cell_h_ / e.area;
    const auto git = objects_.find(e.object);
    e.affects_snapshot = git != objects_.end() && !git->second.team_or_hide;
    const int32_t owner = git != objects_.end() ? git->second.owner : kNoPlayerIndex;
    e.hostile.assign(players_, 0);
    for (uint32_t p = 0; p < players_; ++p)
        e.hostile[p] = (owner != kNoPlayerIndex && w.rel(owner, static_cast<int32_t>(p)) == 1) ? 1 : 0;
    for (int32_t row = e.r0; row <= e.r1; ++row) {
        for (int32_t col = e.c0; col <= e.c1; ++col) {
            const auto cell = static_cast<uint32_t>(row * nx_ + col);
            for (uint32_t p = 0; p < players_; ++p) {
                if (!e.hostile[p]) continue;
                threat_[p][cell] += e.v;
                if (e.affects_snapshot) snapshot_[p][cell] -= e.v;
            }
            live_[cell].push_back(ei);
        }
    }
    e.projected = true;
}

void TacticalPerceptionGrid::erase_value(std::vector<uint32_t>& v, uint32_t x) {
    v.erase(std::remove(v.begin(), v.end(), x), v.end());
}

void TacticalPerceptionGrid::remove_entry(uint32_t ei) {
    Entry& e = entries_[ei];
    if (!e.projected) return;
    for (int32_t row = e.r0; row <= e.r1; ++row) {
        for (int32_t col = e.c0; col <= e.c1; ++col) {
            const auto cell = static_cast<uint32_t>(row * nx_ + col);
            for (uint32_t p = 0; p < players_ && p < e.hostile.size(); ++p) {
                if (!e.hostile[p]) continue;
                threat_[p][cell] = std::max(0.0f, threat_[p][cell] - e.v);
                if (e.affects_snapshot) snapshot_[p][cell] = std::max(0.0f, snapshot_[p][cell] - e.v);
            }
            erase_value(live_[cell], ei);
        }
    }
    e.projected = false;
}

bool TacticalPerceptionGrid::register_object(const PerceptionWorld& w, int32_t id, int32_t check_stamp) {
    if (!valid() || objects_.count(id)) return false;
    const PerceptionObject* o = w.object(id);
    if (!o || !o->has_unit_ai) return false;
    std::vector<PerceptionHardPoint> hps;
    w.object_hard_points(*o, hps);
    GridObject g;
    g.owner = w.is_player(o->owner) ? o->owner : kNoPlayerIndex;
    std::memcpy(g.transform, o->transform, sizeof g.transform);
    g.next_check = static_cast<uint32_t>(check_stamp);
    g.fogged.assign(players_, 0);
    g.team_or_hide = o->team_or_hide_when_fogged;
    std::vector<int32_t> hp_index;
    for (size_t i = 0; i < hps.size(); ++i)
        if (is_grid_hard_point(hps[i])) hp_index.push_back(static_cast<int32_t>(i));
    if (hp_index.empty()) hp_index.push_back(-1);
    // #65 t03 (SKAI_T22_SPACE_AI_RE Part 3.2 / 3.3 [H]): a start structure / start station (no_owner_list) reaches this
    // grid only through its first service, which ORs no category into +0xc8; its entries are projected as usual below.
    if (!o->no_owner_list)
        if (const PerceptionType* t = w.type_of(*o)) category_union_ |= t->category;
    auto& rec = objects_.emplace(id, std::move(g)).first->second;
    for (const int32_t hi : hp_index) {
        const uint32_t ei = alloc_entry();
        rec.entries.push_back(ei);
        Entry& e = entries_[ei];
        e.object = id;
        e.hard_point = hi;
        e.snap.assign(players_, EntrySnap());
        refresh_entry(w, *o, e, hps);
        add_entry(w, *o, ei, hps);
    }
    // skai t15 (SKAI_T15_TARGET_CHOICE Q5 [H]): a structure pre-built at the skirmish start was registered in the grid
    // the start deleted; its cells come back at its first service [M], its owner-list entry never does.
    if (rec.owner != kNoPlayerIndex && !o->no_owner_list) player_objects_[static_cast<size_t>(rec.owner)].push_back(id);
    registration_order_.push_back(id);
    return true;
}

bool TacticalPerceptionGrid::fog_test(const PerceptionWorld& w, int32_t player, int32_t id) const {
    if (!w.is_player(player)) return false;
    if (!w.players[static_cast<size_t>(player)].is_human && !cfg_.ai_uses_fog_of_war) return false;
    return w.object_fogged ? w.object_fogged(player, id) : false;
}

void TacticalPerceptionGrid::remove_from_memory(int32_t player, uint32_t ei, int32_t c0, int32_t c1, int32_t r0, int32_t r1) {
    auto& mem = memory_[static_cast<size_t>(player)];
    for (int32_t row = r0; row <= r1; ++row)
        for (int32_t col = c0; col <= c1; ++col) erase_value(mem[static_cast<size_t>(row * nx_ + col)], ei);
}

bool TacticalPerceptionGrid::service_object(const PerceptionWorld& w, int32_t id, uint32_t frame) {
    const auto it = objects_.find(id);
    if (it == objects_.end()) return false;
    const PerceptionObject* o = w.object(id);
    if (!o) return false;
    GridObject& g = it->second;
    // fog bytes (every service)
    for (uint32_t p = 0; p < players_; ++p) {
        const uint8_t now = (w.fow_active && g.team_or_hide && fog_test(w, static_cast<int32_t>(p), id)) ? 1 : 0;
        if (now == g.fogged[p]) continue;
        for (const uint32_t ei : g.entries) {
            Entry& e = entries_[ei];
            EntrySnap& s = e.snap[p];
            if (now) {
                s = {e.radius, e.gx, e.gy, e.area, e.center_cell, true};
            } else if (s.valid) {
                int32_t c0, c1, r0, r1;
                footprint(s.gx, s.gy, s.radius, c0, c1, r0, r1);
                remove_from_memory(static_cast<int32_t>(p), ei, c0, c1, r0, r1);
            }
        }
        g.fogged[p] = now;
    }
    // re-projection gate
    if (!stamp_due(g.next_check, frame)) return false;
    g.next_check += cfg_.reprojection_frames;  // no re-base on F: a stamp that is behind catches up per service
    if (std::memcmp(g.transform, o->transform, sizeof g.transform) == 0) return false;
    std::memcpy(g.transform, o->transform, sizeof g.transform);
    std::vector<PerceptionHardPoint> hps;
    w.object_hard_points(*o, hps);
    for (const uint32_t ei : g.entries) {
        remove_entry(ei);
        refresh_entry(w, *o, entries_[ei], hps);
        add_entry(w, *o, ei, hps);
    }
    return true;
}

void TacticalPerceptionGrid::service_all(const PerceptionWorld& w, uint32_t frame) {
    const std::vector<int32_t> order = registration_order_;
    for (const int32_t id : order) service_object(w, id, frame);
}

bool TacticalPerceptionGrid::on_object_destroyed(int32_t id) {
    const auto it = objects_.find(id);
    if (it == objects_.end()) return false;
    GridObject& g = it->second;
    for (const uint32_t ei : g.entries) {
        remove_entry(ei);
        // [port] every player's memory lists (the original: only players that see it fogged, A1_READINGS 15).
        for (auto& per_player : memory_)
            for (auto& cell : per_player) erase_value(cell, ei);
        entries_[ei] = Entry();
        free_entries_.push_back(ei);
    }
    if (g.owner != kNoPlayerIndex) {
        auto& v = player_objects_[static_cast<size_t>(g.owner)];
        v.erase(std::remove(v.begin(), v.end(), id), v.end());
    }
    registration_order_.erase(std::remove(registration_order_.begin(), registration_order_.end(), id), registration_order_.end());
    objects_.erase(it);
    return true;
}

bool TacticalPerceptionGrid::on_owner_changed(const PerceptionWorld& w, int32_t id) {
    const auto it = objects_.find(id);
    const PerceptionObject* o = w.object(id);
    if (it == objects_.end() || !o) return false;
    GridObject& g = it->second;
    const int32_t owner = w.is_player(o->owner) ? o->owner : kNoPlayerIndex;
    if (owner == g.owner) return false;
    for (const uint32_t ei : g.entries) remove_entry(ei);
    if (g.owner != kNoPlayerIndex) {
        auto& v = player_objects_[static_cast<size_t>(g.owner)];
        v.erase(std::remove(v.begin(), v.end(), id), v.end());
    }
    g.owner = owner;
    if (owner != kNoPlayerIndex && !o->no_owner_list) player_objects_[static_cast<size_t>(owner)].push_back(id);
    std::vector<PerceptionHardPoint> hps;
    w.object_hard_points(*o, hps);
    for (const uint32_t ei : g.entries) add_entry(w, *o, ei, hps);
    return true;
}

void TacticalPerceptionGrid::refog(int32_t player, uint32_t cell, uint32_t frame) {
    if (player < 0 || static_cast<uint32_t>(player) >= players_ || cell >= cell_count()) return;
    const auto p = static_cast<size_t>(player);
    last_seen_[p][cell] = static_cast<int32_t>(frame);
    memory_[p][cell] = live_[cell];
    snapshot_[p][cell] = threat_[p][cell];
}

void TacticalPerceptionGrid::refog_at(int32_t player, float x, float y, uint32_t frame) {
    const int32_t c = cell_strict(x, y);
    if (c >= 0) refog(player, static_cast<uint32_t>(c), frame);
}

bool TacticalPerceptionGrid::fogged_for(int32_t id, int32_t player) const {
    const auto it = objects_.find(id);
    if (it == objects_.end() || player < 0 || static_cast<size_t>(player) >= it->second.fogged.size()) return false;
    return it->second.fogged[static_cast<size_t>(player)] != 0;
}

float TacticalPerceptionGrid::threat(int32_t player, uint32_t cell) const {
    if (player < 0 || static_cast<uint32_t>(player) >= players_ || cell >= cell_count()) return 0.0f;
    return threat_[static_cast<size_t>(player)][cell];
}

float TacticalPerceptionGrid::snapshot(int32_t player, uint32_t cell) const {
    if (player < 0 || static_cast<uint32_t>(player) >= players_ || cell >= cell_count()) return 0.0f;
    return snapshot_[static_cast<size_t>(player)][cell];
}

int32_t TacticalPerceptionGrid::last_seen(int32_t player, uint32_t cell) const {
    if (player < 0 || static_cast<uint32_t>(player) >= players_ || cell >= cell_count()) return 0;
    return last_seen_[static_cast<size_t>(player)][cell];
}

std::span<const int32_t> TacticalPerceptionGrid::player_objects(int32_t player) const {
    if (player < 0 || static_cast<size_t>(player) >= player_objects_.size()) return {};
    return player_objects_[static_cast<size_t>(player)];
}

std::vector<std::pair<int32_t, int32_t>> TacticalPerceptionGrid::live_entries(uint32_t cell) const {
    std::vector<std::pair<int32_t, int32_t>> out;
    if (cell >= cell_count()) return out;
    for (const uint32_t ei : live_[cell]) out.emplace_back(entries_[ei].object, entries_[ei].hard_point);
    return out;
}

std::vector<std::pair<int32_t, int32_t>> TacticalPerceptionGrid::memory_entries(int32_t player, uint32_t cell) const {
    std::vector<std::pair<int32_t, int32_t>> out;
    if (player < 0 || static_cast<uint32_t>(player) >= players_ || cell >= cell_count()) return out;
    for (const uint32_t ei : memory_[static_cast<size_t>(player)][cell]) out.emplace_back(entries_[ei].object, entries_[ei].hard_point);
    return out;
}

uint32_t TacticalPerceptionGrid::entry_count() const {
    uint32_t n = 0;
    for (const Entry& e : entries_) n += e.in_use ? 1u : 0u;
    return n;
}

bool TacticalPerceptionGrid::owner_passes(const PerceptionWorld& w, const PerceptionObject& o, const GridQuery& q) const {
    if (o.id == q.exclude) return false;
    const PerceptionType* t = w.type_of(o);
    if (!t || (t->category & q.category) == 0) return false;
    if (!w.is_player(o.owner)) return false;
    const PerceptionPlayerInfo& owner = w.players[static_cast<size_t>(o.owner)];
    if (owner.neutral_faction) return false;
    if (!q.faction.empty() && !iequal(owner.faction, q.faction)) return false;
    const bool allied = w.rel(o.owner, q.self) == 0;
    return q.ally ? allied : !allied;
}

template <class Fn>
void TacticalPerceptionGrid::visit_cell_entries(uint32_t cell, int32_t self, bool memory_while_fogged, Fn&& fn) const {
    for (const uint32_t ei : live_[cell])
        if (!fogged_for(entries_[ei].object, self)) fn(entries_[ei]);
    if (self < 0 || static_cast<uint32_t>(self) >= players_) return;
    for (const uint32_t ei : memory_[static_cast<size_t>(self)][cell])
        if (fogged_for(entries_[ei].object, self) == memory_while_fogged) fn(entries_[ei]);
}

void TacticalPerceptionGrid::begin_force_memo() const {
    force_memos_.clear();
    sum_memos_.clear();
    force_memo_thread_ = std::this_thread::get_id();
}

void TacticalPerceptionGrid::end_force_memo() const {
    force_memos_.clear();
    sum_memos_.clear();
    force_memo_thread_ = std::thread::id{};
}

bool TacticalPerceptionGrid::memo_sum(const SumKey& key, float& out) const {
    if (!in_memo_scope()) return false;
    for (const auto& [k, v] : sum_memos_)
        if (k == key) {
            out = v;
            return true;
        }
    return false;
}

void TacticalPerceptionGrid::memo_sum_store(const SumKey& key, float value) const {
    if (!in_memo_scope()) return;
    sum_memos_.emplace_back(key, value);
}

TacticalPerceptionGrid::ForceMemo& TacticalPerceptionGrid::force_memo(const GridQuery& q) const {
    for (ForceMemo& m : force_memos_)
        if (m.category == q.category && m.self == q.self && m.ally == q.ally && m.attenuator == q.attenuator && m.faction == q.faction)
            return m;
    ForceMemo& m = force_memos_.emplace_back();
    m.category = q.category;
    m.self = q.self;
    m.ally = q.ally;
    m.attenuator = q.attenuator;
    m.faction = std::string(q.faction);
    m.terms.resize(entries_.size());
    m.cells.resize(cell_count());
    return m;
}

void TacticalPerceptionGrid::fill_force_memo(const PerceptionWorld& w, ForceMemo& m, uint32_t cell, const GridQuery& q) const {
    GridQuery all = q;
    all.exclude = -1;
    HardPointPowers powers;
    ForceMemo::Cell& c = m.cells[cell];
    c.begin = static_cast<uint32_t>(m.ids.size());
    // visit_cell_entries' walk (memory entries counted while not fogged, so both lists take the same test)
    const auto add = [&](const std::vector<uint32_t>& listed) {
        using State = ForceMemo::Term::State;
        for (const uint32_t ei : listed) {
            ForceMemo::Term& term = m.terms[ei];
            if (term.state == State::Unknown) {
                const Entry& e = entries_[ei];
                const PerceptionObject* o = fogged_for(e.object, q.self) ? nullptr : w.object(e.object);
                term.state = o && owner_passes(w, *o, all) ? State::Counts : State::Rejected;
                term.object = e.object;
                if (term.state == State::Counts)
                    term.value = powers(w, *o, e.hard_point) / e.area * cell_w_ * cell_h_ * (1.0f - (1.0f - o->health) * q.attenuator);
            }
            if (term.state != State::Counts) continue;
            m.ids.push_back(term.object);
            m.values.push_back(term.value);
            c.sum += term.value;
        }
    };
    add(live_[cell]);
    if (q.self >= 0 && static_cast<uint32_t>(q.self) < players_) add(memory_[static_cast<size_t>(q.self)][cell]);
    c.end = static_cast<uint32_t>(m.ids.size());
    c.filled = true;
}

float TacticalPerceptionGrid::memo_cell_force(const PerceptionWorld& w, ForceMemo& m, uint32_t cell, const GridQuery& q) const {
    const ForceMemo::Cell& c = m.cells[cell];
    if (!c.filled) fill_force_memo(w, m, cell, q);
    bool listed = false;
    for (uint32_t i = c.begin; i < c.end; ++i) listed |= m.ids[i] == q.exclude;  // no early exit: the compiler vectorizes it
    if (!listed) return c.sum;
    float sum = 0.0f;
    for (uint32_t i = c.begin; i < c.end; ++i)
        if (m.ids[i] != q.exclude) sum += m.values[i];
    return sum;
}

float TacticalPerceptionGrid::cell_force(const PerceptionWorld& w, uint32_t cell, const GridQuery& q) const {
    if (!valid() || cell >= cell_count() || (q.category & category_union_) == 0) return 0.0f;
    if (in_memo_scope()) return memo_cell_force(w, force_memo(q), cell, q);
    float sum = 0.0f;
    HardPointPowers powers;
    // Memory entries [H] quirk (open item 3a): counted again while NOT fogged (the live entries' test).
    visit_cell_entries(cell, q.self, false, [&](const Entry& e) {
        const PerceptionObject* o = w.object(e.object);
        if (!o || !owner_passes(w, *o, q)) return;
        const float power = powers(w, *o, e.hard_point);
        sum += power / e.area * cell_w_ * cell_h_ * (1.0f - (1.0f - o->health) * q.attenuator);
    });
    return sum;
}

float TacticalPerceptionGrid::cells_force(const PerceptionWorld& w, std::span<const uint32_t> cells, const GridQuery& q) const {
    if (!valid() || (q.category & category_union_) == 0) return 0.0f;
    float sum = 0.0f;
    if (in_memo_scope()) {
        ForceMemo& m = force_memo(q);
        for (const uint32_t c : cells) sum += c < cell_count() ? memo_cell_force(w, m, c, q) : 0.0f;
        return sum;
    }
    for (const uint32_t c : cells) sum += cell_force(w, c, q);
    return sum;
}

// A1_READINGS §16 (0x656800) [H]: each counted entry adds AI_Combat_Power of the object's type (0x396380), not the
// hard-point value; the location's own unit is not excluded.
float TacticalPerceptionGrid::cell_concentration(const PerceptionWorld& w, uint32_t cell, const GridQuery& q) const {
    if (!valid() || cell >= cell_count() || (q.category & category_union_) == 0) return 0.0f;
    GridQuery all = q;
    all.exclude = -1;
    auto power = [&w](const PerceptionObject& o) {
        const PerceptionType* t = w.type_of(o);
        return t ? t->combat_power : 0.0f;
    };
    float sum = 0.0f;
    visit_cell_entries(cell, q.self, true, [&](const Entry& e) {  // memory only while fogged
        if (e.center_cell != static_cast<int32_t>(cell)) return;
        const PerceptionObject* o = w.object(e.object);
        if (o && owner_passes(w, *o, all)) sum += power(*o);
    });
    return sum;
}

float TacticalPerceptionGrid::cells_concentration(const PerceptionWorld& w, std::span<const uint32_t> cells, const GridQuery& q) const {
    float sum = 0.0f;
    for (const uint32_t c : cells) sum += cell_concentration(w, c, q);
    return sum;
}

uint64_t TacticalPerceptionGrid::cells_bitfield(const PerceptionWorld& w, std::span<const uint32_t> cells, const GridQuery& q,
                                                std::span<const BitfieldMatcher> matchers) const {
    uint64_t bits = 0;
    if (!valid()) return 0;
    auto test = [&](const Entry& e) {
        const PerceptionObject* o = w.object(e.object);
        if (!o || !owner_passes(w, *o, q)) return;
        const PerceptionType* t = w.type_of(*o);
        for (size_t i = 0; i < matchers.size() && i < 64; ++i) {
            const BitfieldMatcher& m = matchers[i];
            const bool hit = m.type_name.empty() ? (t && (t->category & m.category) != 0) : (t && iequal(t->name, m.type_name));
            if (hit) bits |= uint64_t{1} << i;
        }
    };
    for (const uint32_t cell : cells) {
        if (cell >= cell_count()) continue;
        visit_cell_entries(cell, q.self, true, test);  // memory only while fogged
    }
    return bits;
}

bool TacticalPerceptionGrid::cell_visible(const PerceptionWorld& w, int32_t player, uint32_t cell) const {
    if (w.is_player(player) && !w.players[static_cast<size_t>(player)].is_human && !cfg_.ai_uses_fog_of_war) return true;
    if (cell >= cell_count()) return false;
    for (const uint32_t ei : live_[cell])
        if (!fogged_for(entries_[ei].object, player)) return true;
    return false;
}

float TacticalPerceptionGrid::point_danger(const PerceptionWorld& w, int32_t player, float x, float y) const {
    if (player < 0 || static_cast<uint32_t>(player) >= players_) return 0.0f;
    const int32_t c = cell_strict(x, y);
    if (c < 0) return 0.0f;
    const auto cell = static_cast<uint32_t>(c);
    const float layer = cell_visible(w, player, cell) ? threat_[static_cast<size_t>(player)][cell] : snapshot_[static_cast<size_t>(player)][cell];
    const float s = mode_ == TacticalMode::Space ? kSpacePointDangerArea : kLandPointDangerArea;
    return layer * s / (cell_w_ * cell_h_);
}

void TacticalPerceptionGrid::danger_layers(const PerceptionWorld& w, std::vector<std::pair<uint32_t, float>>& out) const {
    out.clear();
    const uint32_t cells = cell_count();
    for (uint32_t p = 0; p < players_; ++p)
        for (uint32_t c = 0; c < cells; ++c) {
            const float t = threat_[p][c], s = snapshot_[p][c];
            // the visibility test only where it picks between two different values (most cells: both 0)
            const bool same = std::bit_cast<uint32_t>(t) == std::bit_cast<uint32_t>(s);
            const float layer = same || cell_visible(w, static_cast<int32_t>(p), c) ? t : s;
            if (std::bit_cast<uint32_t>(layer) != 0) out.emplace_back(p * cells + c, layer);
        }
}

float TacticalPerceptionGrid::point_danger_from(std::span<const std::pair<uint32_t, float>> layers, int32_t player, float x,
                                                float y) const {
    if (player < 0 || static_cast<uint32_t>(player) >= players_) return 0.0f;
    const int32_t c = cell_strict(x, y);
    if (c < 0) return 0.0f;
    const uint32_t key = static_cast<uint32_t>(player) * cell_count() + static_cast<uint32_t>(c);
    const auto it = std::lower_bound(layers.begin(), layers.end(), key, [](const std::pair<uint32_t, float>& e, uint32_t k) { return e.first < k; });
    const float layer = it != layers.end() && it->first == key ? it->second : 0.0f;
    const float s = mode_ == TacticalMode::Space ? kSpacePointDangerArea : kLandPointDangerArea;
    return layer * s / (cell_w_ * cell_h_);
}

float TacticalPerceptionGrid::cells_danger(const PerceptionWorld& w, int32_t player, std::span<const uint32_t> cells) const {
    if (player < 0 || static_cast<uint32_t>(player) >= players_) return 0.0f;
    float sum = 0.0f;
    for (const uint32_t cell : cells) {
        if (cell >= cell_count()) continue;
        sum += cell_visible(w, player, cell) ? threat_[static_cast<size_t>(player)][cell] : snapshot_[static_cast<size_t>(player)][cell];
    }
    return sum;
}

void TacticalPerceptionGrid::hash(StateHasher& h) const {
    // #631: a tree hash (docs/SIMULATION.md "Tree hash of per-item loops"): the header, then the per-cell lists and each
    // player's per-cell layers and the per-object records through hash_blocks, so the capture spreads them over its workers;
    // the digest is the same for every worker count. Each block gathers its fields' little-endian bytes into one buffer
    // and hashes it with one bytes() call (a feed per field is slower).
    static_assert(std::endian::native == std::endian::little);
    using Buf = std::vector<unsigned char>;
    const auto put = [](Buf& buf, auto v) {
        const size_t at = buf.size();
        buf.resize(at + sizeof v);
        std::memcpy(buf.data() + at, &v, sizeof v);
    };
    const auto put_entries = [this](Buf& buf, const std::vector<uint32_t>& list) {
        const size_t at = buf.size();
        buf.resize(at + 4 + 8 * list.size());
        unsigned char* o = buf.data() + at;
        const auto n = static_cast<uint32_t>(list.size());
        std::memcpy(o, &n, 4);
        o += 4;
        for (const uint32_t ei : list) {
            const int32_t v[2] = {entries_[ei].object, entries_[ei].hard_point};
            std::memcpy(o, v, 8);
            o += 8;
        }
    };
    // a block's buffer: one per thread, filled and hashed inside one block call (a block never waits)
    const auto block = [](StateHasher& bh, auto&& fill) {
        thread_local Buf buf;
        buf.clear();
        fill(buf);
        bh.bytes(buf.data(), buf.size());
    };
    Buf head;
    put(head, static_cast<uint8_t>(mode_));
    put(head, fow_x_);
    put(head, fow_y_);
    put(head, nx_);
    put(head, ny_);
    put(head, left_);
    put(head, top_);
    put(head, cell_w_);
    put(head, cell_h_);
    put(head, half_diag_);
    put(head, category_union_);
    put(head, players_);
    h.bytes(head.data(), head.size());
    const uint32_t cells = cell_count();
    hash_blocks(h, cells, [&](StateHasher& bh, uint32_t b, uint32_t e) {
        block(bh, [&](Buf& buf) {
            for (uint32_t c = b; c < e; ++c) put_entries(buf, live_[c]);
        });
    });
    bool zero_digests_ready = false;
    uint64_t zero_full_digest = 0;
    uint64_t zero_tail_digest = 0;
    const uint32_t cell_blocks = (cells + kCrcBlockItems - 1) / kCrcBlockItems;
    const uint32_t cell_tail = cells % kCrcBlockItems;
    auto ensure_zero_digests = [&] {
        if (zero_digests_ready) return;
        constexpr size_t kZeroCellBytes = 16;  // 4B threat + 4B snapshot + 4B last_seen + 4B memory count (0)
        std::array<unsigned char, kCrcBlockItems * kZeroCellBytes> zeros{};
        {
            StateHasher bh;
            bh.bytes(zeros.data(), zeros.size());
            zero_full_digest = bh.digest();
        }
        if (cell_tail != 0) {
            StateHasher bh;
            bh.bytes(zeros.data(), static_cast<size_t>(cell_tail) * kZeroCellBytes);
            zero_tail_digest = bh.digest();
        }
        zero_digests_ready = true;
    };
    for (uint32_t p = 0; p < players_; ++p) {
        const std::vector<float>& threat = threat_[p];
        const std::vector<float>& snapshot = snapshot_[p];
        const std::vector<int32_t>& last_seen = last_seen_[p];
        const std::vector<std::vector<uint32_t>>& memory = memory_[p];
        bool all_zero = true;
        for (uint32_t c = 0; c < cells; ++c) {
            if (std::bit_cast<uint32_t>(threat[c]) != 0u || std::bit_cast<uint32_t>(snapshot[c]) != 0u ||
                last_seen[c] != 0 || !memory[c].empty()) {
                all_zero = false;
                break;
            }
        }
        if (all_zero) {
            // 100% bit-identical to hash_blocks(h, cells, ...) when every cell has (+0.0f, +0.0f, 0, empty).
            h.u32(cells);
            if (cell_blocks > 0) {
                ensure_zero_digests();
                for (uint32_t blk = 0; blk + 1 < cell_blocks; ++blk) h.u64(zero_full_digest);
                h.u64(cell_tail != 0 ? zero_tail_digest : zero_full_digest);
            }
        } else {
            hash_blocks(h, cells, [&](StateHasher& bh, uint32_t b, uint32_t e) {
                block(bh, [&](Buf& buf) {
                    for (uint32_t c = b; c < e; ++c) {
                        const size_t at = buf.size();
                        buf.resize(at + 12);
                        std::memcpy(buf.data() + at, &threat[c], 4);
                        std::memcpy(buf.data() + at + 4, &snapshot[c], 4);
                        std::memcpy(buf.data() + at + 8, &last_seen[c], 4);
                        put_entries(buf, memory[c]);
                    }
                });
            });
        }
        h.u32(static_cast<uint32_t>(player_objects_[p].size()));
        h.bytes(player_objects_[p].data(), player_objects_[p].size() * sizeof(int32_t));
    }
    std::vector<const std::pair<const int32_t, GridObject>*> objects;  // id order
    objects.reserve(objects_.size());
    for (const auto& kv : objects_) objects.push_back(&kv);
    hash_blocks(h, static_cast<uint32_t>(objects.size()), [&](StateHasher& bh, uint32_t b, uint32_t e) {
        block(bh, [&](Buf& buf) {
            for (uint32_t i = b; i < e; ++i) {
                const auto& [id, g] = *objects[i];
                constexpr size_t kEntryBytes = sizeof(Entry::hard_point) + sizeof(Entry::radius) + sizeof(Entry::gx) +
                                               sizeof(Entry::gy) + sizeof(Entry::area) + sizeof(Entry::center_cell) + 1 +
                                               sizeof(Entry::v);
                static_assert(sizeof(GridObject::owner) + sizeof(GridObject::next_check) + sizeof(id) == 12);
                const size_t at = buf.size();
                buf.resize(at + 12 + g.fogged.size() + kEntryBytes * g.entries.size());
                unsigned char* o = buf.data() + at;
                const auto out = [&o](const auto& v) {
                    std::memcpy(o, &v, sizeof v);
                    o += sizeof v;
                };
                out(id);
                out(g.owner);
                out(g.next_check);
                if (!g.fogged.empty()) std::memcpy(o, g.fogged.data(), g.fogged.size());
                o += g.fogged.size();
                for (const uint32_t ei : g.entries) {
                    const Entry& en = entries_[ei];
                    out(en.hard_point);
                    out(en.radius);
                    out(en.gx);
                    out(en.gy);
                    out(en.area);
                    out(en.center_cell);
                    out(static_cast<uint8_t>(en.projected ? 1 : 0));
                    out(en.v);
                }
            }
        });
    });
    h.u32(static_cast<uint32_t>(registration_order_.size()));
    h.bytes(registration_order_.data(), registration_order_.size() * sizeof(int32_t));
}

}  // namespace alamo::ai::tactical
