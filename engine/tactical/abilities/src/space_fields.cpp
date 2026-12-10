#include "alamo/tactical/abilities/space_fields.hpp"

#include <algorithm>
#include <cmath>

#include "alamo/core/sim_crc.hpp"

namespace alamo::tactical::abilities {

bool SpaceFieldIndex::remove(combat::ObjectId id) {
    const auto it = std::find_if(fields_.begin(), fields_.end(), [id](const SpaceField& f) { return f.id == id; });
    if (it == fields_.end()) return false;
    fields_.erase(it);
    rebuild_grid();
    return true;
}

namespace {
constexpr int32_t kFieldGridCells = 32;  // limit: dynamic cells per axis of kinds_at's grid (cell size grows with the extent)
// a point the float test puts inside has |dx| <= radius up to rounding: the boxes are grown past that
float field_reach(const SpaceField& f) { return std::fabs(f.radius) * 1.001f + 1.0f; }
}  // namespace

void SpaceFieldIndex::rebuild_grid() {
    cell_start_.clear();
    cell_items_.clear();
    gnx_ = gny_ = 0;
    if (fields_.size() < 8) return;  // the scan is as cheap
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    for (size_t i = 0; i < fields_.size(); ++i) {
        const SpaceField& f = fields_[i];
        if (!std::isfinite(f.x) || !std::isfinite(f.y) || !std::isfinite(f.radius)) return;
        const float m = field_reach(f);
        if (i == 0) {
            x0 = f.x - m, y0 = f.y - m, x1 = f.x + m, y1 = f.y + m;
        } else {
            x0 = std::min(x0, f.x - m), y0 = std::min(y0, f.y - m), x1 = std::max(x1, f.x + m), y1 = std::max(y1, f.y + m);
        }
    }
    const float cell = std::max(1.0f, std::max(x1 - x0, y1 - y0) / static_cast<float>(kFieldGridCells));
    gx0_ = x0;
    gy0_ = y0;
    ginv_ = 1.0f / cell;
    gnx_ = std::clamp(static_cast<int32_t>((x1 - x0) * ginv_) + 1, 1, kFieldGridCells + 1);
    gny_ = std::clamp(static_cast<int32_t>((y1 - y0) * ginv_) + 1, 1, kFieldGridCells + 1);
    const auto cells = static_cast<size_t>(gnx_) * static_cast<size_t>(gny_);
    auto span_of = [&](const SpaceField& f, int32_t& cx0, int32_t& cy0, int32_t& cx1, int32_t& cy1) {
        const float m = field_reach(f);
        cx0 = std::clamp(static_cast<int32_t>(std::floor((f.x - m - gx0_) * ginv_)), 0, gnx_ - 1);
        cy0 = std::clamp(static_cast<int32_t>(std::floor((f.y - m - gy0_) * ginv_)), 0, gny_ - 1);
        cx1 = std::clamp(static_cast<int32_t>(std::floor((f.x + m - gx0_) * ginv_)), 0, gnx_ - 1);
        cy1 = std::clamp(static_cast<int32_t>(std::floor((f.y + m - gy0_) * ginv_)), 0, gny_ - 1);
    };
    cell_start_.assign(cells + 1, 0);
    for (const SpaceField& f : fields_) {
        int32_t cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;
        span_of(f, cx0, cy0, cx1, cy1);
        for (int32_t y = cy0; y <= cy1; ++y)
            for (int32_t x = cx0; x <= cx1; ++x) ++cell_start_[static_cast<size_t>(y) * static_cast<size_t>(gnx_) + static_cast<size_t>(x) + 1];
    }
    for (size_t c = 0; c < cells; ++c) cell_start_[c + 1] += cell_start_[c];
    cell_items_.assign(cell_start_[cells], 0);
    std::vector<uint32_t> at(cell_start_.begin(), cell_start_.end() - 1);
    for (size_t i = 0; i < fields_.size(); ++i) {
        int32_t cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;
        span_of(fields_[i], cx0, cy0, cx1, cy1);
        for (int32_t y = cy0; y <= cy1; ++y)
            for (int32_t x = cx0; x <= cx1; ++x)
                cell_items_[at[static_cast<size_t>(y) * static_cast<size_t>(gnx_) + static_cast<size_t>(x)]++] = static_cast<uint32_t>(i);
    }
}

uint32_t SpaceFieldIndex::kinds_at(float x, float y) const {
    uint32_t k = 0;
    if (!cell_start_.empty() && std::isfinite(x) && std::isfinite(y)) {
        const float fx = std::floor((x - gx0_) * ginv_), fy = std::floor((y - gy0_) * ginv_);
        if (fx < 0.0f || fy < 0.0f || fx >= static_cast<float>(gnx_) || fy >= static_cast<float>(gny_)) return 0;
        const size_t c = static_cast<size_t>(fy) * static_cast<size_t>(gnx_) + static_cast<size_t>(fx);
        for (uint32_t j = cell_start_[c]; j < cell_start_[c + 1]; ++j) {
            const SpaceField& f = fields_[cell_items_[j]];
            const float dx = x - f.x, dy = y - f.y;
            if (dx * dx + dy * dy <= f.radius * f.radius) k |= f.kinds;
        }
        return k;
    }
    for (const SpaceField& f : fields_) {
        const float dx = x - f.x, dy = y - f.y;
        if (dx * dx + dy * dy <= f.radius * f.radius) k |= f.kinds;
    }
    return k;
}

int32_t SpaceFieldIndex::nearest(float x, float y, uint32_t mask) const {
    int32_t best = -1;
    float best_d2 = 0.0f;
    for (size_t i = 0; i < fields_.size(); ++i) {
        const SpaceField& f = fields_[i];
        if (!(f.kinds & mask)) continue;
        const float dx = x - f.x, dy = y - f.y, d2 = dx * dx + dy * dy;
        if (best < 0 || d2 < best_d2) {
            best = static_cast<int32_t>(i);
            best_d2 = d2;
        }
    }
    return best;
}

void SpaceFieldIndex::hash(StateHasher& h) const {
    h.u32(static_cast<uint32_t>(fields_.size()));
    for (const SpaceField& f : fields_) {
        h.i32(f.id);
        h.u32(f.kinds);
        h.f32(f.x);
        h.f32(f.y);
        h.f32(f.radius);
    }
}

}  // namespace alamo::tactical::abilities
