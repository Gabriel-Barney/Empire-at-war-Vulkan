#pragma once

#include <optional>
#include <string_view>

#include "alamo/core/visual_log.hpp"
#include "alamo/ui/picking.hpp"
#include "debug_draw.hpp"

namespace alamo::game {

class VisualTimeline {
public:
    explicit VisualTimeline(visual_log::Log log);
    VisualTimeline(const VisualTimeline&) = delete;
    VisualTimeline& operator=(const VisualTimeline&) = delete;

    const visual_log::Settings& settings() const { return log_.settings; }
    bool matches_save(uint64_t digest, uint64_t tick) const {
        return log_.save_digest == digest && log_.first_tick == tick + 1;
    }
    uint64_t tick() const { return tick_; }
    bool seek(uint64_t tick);
    void step(int direction);
    void select(std::optional<int32_t> object);
    std::optional<int32_t> selected() const { return object_; }
    bool channel(std::string_view name);
    const std::vector<uint64_t>& marks() const { return marks_; }
    std::span<const visual_log::Entry* const> notes() const;
    DebugDraw shapes(const ui::View& view) const;

    bool input(const ui::InputFrame& frame);  // true when the timeline consumed the left release
    void draw(ui::HudDrawList& dl, const ui::HudCanvas& canvas, ui::FontCache& fonts) const;

private:
    void index();

    const visual_log::Log log_;
    uint64_t tick_;
    std::optional<int32_t> object_;
    std::string channel_ = "all";
    std::vector<const visual_log::Entry*> filtered_;
    std::vector<uint64_t> marks_;
    size_t scroll_ = 0;
};

}  // namespace alamo::game
