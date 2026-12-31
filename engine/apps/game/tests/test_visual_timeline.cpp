#include <utility>

#include "../app/visual_timeline.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/ui/picking.hpp"

using namespace alamo;
using test::g_fail;

ALAMO_TEST_MAIN("alamo_game_visual_timeline_tests") {
    visual_log::Log log{51, 55, {
        {51, 3, "target", "chose 7", true, {5, 6, 7}, {10, 20, 30}},
        {53, 3, "move", "ordered", true, {}, {30, 20, 10}},
        {53, 3, "target", "chose 8", true, {}, {42, 0, 0}},
        {53, 9, "target", "chose 4", true, {}, {3, 4, 5}},
        {55, 0, "plan", "attack", false, {}, {}},
    }};
    ui::View view;
    view.eye = {0, 0, -100};
    view.forward = {0, 0, 1};
    game::VisualTimeline timeline(std::move(log));
    CHECK(timeline.matches_save(0, 50));
    CHECK(!timeline.matches_save(42, 50));
    CHECK(!timeline.matches_save(0, 49));
    CHECK(timeline.tick() == 51);
    CHECK(timeline.notes().size() == 1 && timeline.notes()[0]->text == "chose 7");
    CHECK(timeline.shapes(view).lines.size() == 1 && timeline.shapes(view).lines.front().points.front().z == 7);
    // A long target line can end behind the camera. The visible part should still project.
    ui::View across = view;
    across.eye = {18, 0, 0};
    across.forward = {-1, 0, 0};
    const auto clipped = timeline.shapes(across);
    CHECK(clipped.lines.size() == 1 && clipped.lines.front().points.back().x <= 8);
    CHECK(clipped.lines.size() == 1 && clipped.lines.front().points.front().x == 5);
    timeline.step(1);
    CHECK(timeline.tick() == 52 && timeline.notes().empty() && timeline.shapes(view).lines.empty());
    timeline.step(-1);
    CHECK(timeline.tick() == 51);
    CHECK(!timeline.seek(50) && !timeline.seek(56) && timeline.tick() == 51);
    CHECK(timeline.seek(53) && timeline.notes().size() == 3);
    timeline.select(3);
    CHECK(timeline.notes().size() == 2 && timeline.shapes(view).lines.size() == 2);
    CHECK(timeline.channel("target"));
    CHECK(timeline.notes().size() == 1 && timeline.notes()[0]->text == "chose 8");
    CHECK(timeline.shapes(view).lines.size() == 1 && timeline.shapes(view).lines.front().points.back().x == 42);
    CHECK(timeline.shapes(view).labels.size() == 1 && timeline.shapes(view).labels.front().text == "#3");
    CHECK(timeline.marks() == std::vector<uint64_t>({51, 53}));
    ui::InputFrame frame;
    frame.keys_pressed.set(ui::vk::kUp);
    timeline.input(frame);
    CHECK(timeline.tick() == 51);
    frame.keys_pressed = {};
    frame.keys_pressed.set(ui::vk::kDown);
    timeline.input(frame);
    CHECK(timeline.tick() == 53);
    timeline.input(frame);
    CHECK(timeline.tick() == 53);  // no more notes for this object and channel
    frame.keys_pressed = {};
    frame.width = 832;
    frame.height = 600;
    frame.buttons_released = ui::button_bit(ui::Button::Left);
    frame.mouse_x = 216;
    frame.mouse_y = 42;
    CHECK(timeline.input(frame) && timeline.tick() == 52);
    frame.mouse_y = 300;
    CHECK(!timeline.input(frame));
    CHECK(timeline.seek(53));
    CHECK(!timeline.channel("bad") && timeline.notes().size() == 1);
    timeline.select(std::nullopt);
    CHECK(timeline.notes().size() == 2);
    CHECK(timeline.channel("all"));
    CHECK(timeline.seek(55) && timeline.notes().size() == 1 && timeline.shapes(view).lines.empty());
    timeline.step(1);
    CHECK(timeline.tick() == 55);
    return g_fail ? 1 : 0;
}
