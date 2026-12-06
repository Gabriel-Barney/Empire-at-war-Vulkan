// alamo_render - tactical waypoint lines (waypoint_lines.hpp): dashes, pieces and the camera-facing quads.
#include "alamo/render/waypoint_lines.hpp"

#include <algorithm>
#include <cmath>

namespace alamo::render {

namespace {
Float3 sub(const Float3& a, const Float3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Float3 lerp(const Float3& a, const Float3& b, float t) { return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t}; }
float length(const Float3& a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
Float3 cross(const Float3& a, const Float3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
}  // namespace

std::vector<std::pair<float, float>> waypoint_segment_dashes(float length_in, float dash, float gap, float phase) {
    std::vector<std::pair<float, float>> out;
    if (!(dash > 0.0f) || !(gap > 0.0f) || !(length_in > 0.0f)) return out;
    const float period = dash + gap;
    // 0x428db0: a negative phase counts as 0, one past the period as the period, and the period itself as 0.
    float p = std::isfinite(phase) ? std::clamp(phase, 0.0f, period) : 0.0f;
    if (p == period) p = 0.0f;
    // the k-th dash starts at k x period - phase (k = 0 is cut by the start when the phase is inside the dash)
    float s = -p;
    for (size_t n = 0; s < length_in && n < kMaxWaypointLineDashes; s += period, ++n) {
        const float a = std::max(0.0f, s), b = std::min(length_in, s + dash);
        if (b > a) out.emplace_back(a, b);
    }
    return out;
}

void waypoint_flag_transforms(const WaypointLine& line, float drop, std::vector<Mat3x4>& out) {
    const std::vector<Float3>& pts = line.points;
    for (size_t i = pts.size(); i-- > 1;) {
        Mat3x4 t;
        t.m[0][3] = pts[i].x;
        t.m[1][3] = pts[i].y;
        t.m[2][3] = pts[i].z - drop;
        out.push_back(t);
    }
}

void waypoint_line_pieces(const WaypointLine& line, std::vector<std::pair<Float3, Float3>>& out) {
    const std::vector<Float3>& pts = line.points;
    if (pts.size() < 2) return;
    const bool dashed = line.dash > 0.0f && line.gap > 0.0f;
    const float period = line.dash + line.gap;
    float phase = line.phase;
    for (size_t i = pts.size() - 1; i > 0; --i) {
        const Float3& from = pts[i];
        const Float3& to = pts[i - 1];
        const float len = length(sub(to, from));
        if (!(len > 0.0f)) continue;
        if (!dashed) {
            out.emplace_back(from, to);
            continue;
        }
        if (phase > period) phase -= std::floor(phase / period) * period;  // 0x3e240 wraps the phase before each segment
        for (const auto& [a, b] : waypoint_segment_dashes(len, line.dash, line.gap, phase))
            out.emplace_back(lerp(from, to, a / len), lerp(from, to, b / len));
        phase += len;
    }
}

void WaypointLineGeometry::build(std::span<const WaypointLine> lines_in, const ViewMatrices& view, float pixels) {
    vertices.clear();
    indices.clear();
    lines = pieces = 0;
    // world size of one screen pixel at clip w: 2 w / (|proj[1][1]| x height) (the vertical scale of the projection).
    const float sy = std::fabs(view.proj.m[1][1]);
    const float h = static_cast<float>(std::max(view.height, 1u));
    if (!(sy > 0.0f)) return;
    const float px_world = 2.0f / (sy * h);
    std::vector<std::pair<Float3, Float3>> ps;
    for (const WaypointLine& l : lines_in) {
        ps.clear();
        waypoint_line_pieces(l, ps);
        if (ps.empty()) continue;
        ++lines;
        const uint32_t col = uint32_t{l.color[2]} | (uint32_t{l.color[1]} << 8) | (uint32_t{l.color[0]} << 16) | (uint32_t{l.color[3]} << 24);
        for (const auto& [a, b] : ps) {
            const Float3 d = sub(b, a);
            const auto base = static_cast<uint32_t>(vertices.size());
            bool ok = true;
            PrimVertex q[4];
            for (int e = 0; e < 2 && ok; ++e) {
                const Float3& p = e == 0 ? a : b;
                const Float4 c = view.view_proj * Float4{p.x, p.y, p.z, 1.0f};
                if (!(c.w > 0.0f)) {
                    ok = false;  // behind the eye: the whole piece is left out [port]
                    break;
                }
                Float3 side = cross(d, sub(p, view.eye));
                const float sl = length(side);
                if (!(sl > 0.0f)) {
                    ok = false;  // looking straight along the piece: nothing to see
                    break;
                }
                const float half = 0.5f * pixels * px_world * c.w / sl;
                side = {side.x * half, side.y * half, side.z * half};
                q[e * 2 + 0] = PrimVertex{{p.x + side.x, p.y + side.y, p.z + side.z}, col, {0.0f, 0.0f}};
                q[e * 2 + 1] = PrimVertex{{p.x - side.x, p.y - side.y, p.z - side.z}, col, {0.0f, 0.0f}};
            }
            if (!ok) continue;
            vertices.insert(vertices.end(), q, q + 4);
            for (const uint32_t j : {0u, 1u, 2u, 1u, 3u, 2u}) indices.push_back(base + j);
            ++pieces;
        }
    }
}

}  // namespace alamo::render
