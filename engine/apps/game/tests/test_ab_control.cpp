#include <winsock2.h>
#include <chrono>
#include <fstream>
#include <thread>
#include <vector>

#include "../app/ab_control.hpp"
#include "alamo/core/bytes.hpp"
#include "alamo/core/json.hpp"
#include "alamo/game/host_text.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
using namespace alamo_game_app;
using test::g_fail;

namespace {
namespace fs = std::filesystem;

std::vector<uint8_t> read_bytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::string request(AbControl& server, const std::string& command, const fs::path& dir) {
    const SOCKET client = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(server.port());
    CHECK(::connect(client, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == 0);
    CHECK(::send(client, command.data(), 2, 0) == 2);
    CHECK(server.poll().empty());
    const int remaining = static_cast<int>(command.size()) - 2;
    CHECK(::send(client, command.data() + 2, remaining, 0) == remaining);
    u_long mode = 1;
    CHECK(::ioctlsocket(client, static_cast<long>(FIONBIO), &mode) == 0);
    std::string reply;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto path = server.poll(); !path.empty()) {
            AbShot frame;
            frame.width = frame.height = 1;
            const uint8_t pixel[] = {64, 128, 192, 255};
            const bool within_dir = game::host_path(path).parent_path() == dir;
            CHECK(within_dir);
            server.finish(within_dir && frame.write(path, pixel, true));
        }
        char buffer[256];
        const int n = ::recv(client, buffer, sizeof buffer, 0);
        if (n > 0) reply.append(buffer, static_cast<size_t>(n));
        if (!n || reply.ends_with('\n')) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ::closesocket(client);
    return reply;
}

void loopback() {
    AbControl server;
    CHECK(server.poll().empty());
    const auto dir = fs::absolute(game::host_path(test::artifact_dir()) / "capture").lexically_normal();
    CHECK(server.open(0, game::host_utf8(dir)));
    CHECK(server.port() != 0);
    if (!server.port()) return;
    for (const char* bad : {"../shot.png", "sub/shot.png", "test.exe", "CON.png", "nul.png", "foo:bar.png"})
        CHECK(request(server, std::string("snap ") + bad + "\n", dir).starts_with("error "));
    CHECK(request(server, "exec shot.png\n", dir).starts_with("error "));
    const fs::path png = dir / "shot.png", meta = dir / "shot.meta.json";
    fs::remove(png);
    fs::remove(meta);
    CHECK(request(server, "snap shot.png\r\n", dir) == "ok shot.meta.json\n");
    CHECK(fs::exists(png) && fs::file_size(png) > 26);
    CHECK(read_bytes(png).at(25) == 2);  // 24-bit RGB IHDR color type
    CHECK(fs::exists(meta) && fs::file_size(meta) > 0);
    std::ofstream(png) << "keep";
    CHECK(request(server, "snap shot.png\n", dir).starts_with("error "));
    CHECK(fs::file_size(png) == 4);
    fs::remove(png);
    std::ofstream(meta) << "keep";
    CHECK(request(server, "snap shot.png\n", dir).starts_with("error "));
    CHECK(!fs::exists(png) && fs::file_size(meta) == 4);
    fs::remove(meta);
    CHECK(request(server, "snap " + game::host_utf8(png) + "\n", dir) == "ok shot.meta.json\n");
    for (const char* bad_settled : {"snap --settled\n", "snap --settled \n", "snap --settled ../bad.png\n"})
        CHECK(request(server, bad_settled, dir).starts_with("error "));

    auto send_async = [&](const std::string& cmd) {
        const SOCKET client = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(server.port());
        CHECK(::connect(client, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == 0);
        CHECK(::send(client, cmd.data(), static_cast<int>(cmd.size()), 0) == static_cast<int>(cmd.size()));
        u_long mode = 1;
        CHECK(::ioctlsocket(client, static_cast<long>(FIONBIO), &mode) == 0);
        return client;
    };
    auto recv_reply = [&](SOCKET client, bool settled_flag) {
        std::string reply;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline && !reply.ends_with('\n')) {
            server.poll(settled_flag);
            char buf[128];
            const int n = ::recv(client, buf, sizeof buf, 0);
            if (n > 0) reply.append(buf, static_cast<size_t>(n));
            if (n == 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ::closesocket(client);
        return reply;
    };

    // snap --settled waits until poll(true) is called.
    {
        const fs::path settled_png = dir / "settled.png", settled_meta = dir / "settled.meta.json";
        fs::remove(settled_png);
        fs::remove(settled_meta);
        const SOCKET client = send_async("snap --settled settled.png\n");
        CHECK(::shutdown(client, SD_SEND) == 0);  // half-closed peer still awaits reply while settling
        for (int i = 0; i < 10; ++i) {
            CHECK(server.poll(false).empty());
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        const std::string path = server.poll(true);
        CHECK(!path.empty() && game::host_path(path) == settled_png);
        AbShot frame;
        frame.width = frame.height = 1;
        frame.settled = true;
        const uint8_t pixel[] = {10, 20, 30, 255};
        server.finish(frame.write(path, pixel, true));
        CHECK(recv_reply(client, true) == "ok settled.meta.json\n");
        CHECK(fs::exists(settled_png) && fs::exists(settled_meta));
    }

    // snap --settled respects the settle timeout cap so an unsettled scene never hangs forever.
    {
        server.set_settle_timeout_ms(40);
        const fs::path timeout_png = dir / "timeout.png", timeout_meta = dir / "timeout.meta.json";
        fs::remove(timeout_png);
        fs::remove(timeout_meta);
        const SOCKET client = send_async("snap --settled timeout.png\n");
        std::string path;
        const auto cap_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < cap_deadline && path.empty()) {
            path = server.poll(false);
            if (path.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(!path.empty() && game::host_path(path) == timeout_png);
        AbShot frame;
        frame.width = frame.height = 1;
        frame.settled = false;
        frame.pending_pipelines = 2;
        const uint8_t pixel[] = {10, 20, 30, 255};
        server.finish(frame.write(path, pixel, true));
        CHECK(recv_reply(client, false) == "ok timeout.meta.json\n");
        std::string meta_text;
        CHECK(read_text_file(game::host_utf8(timeout_meta), meta_text));
        json::Json meta_doc;
        CHECK(json::Json::parse(meta_text, meta_doc));
        CHECK(meta_doc.at("settled") && !meta_doc.at("settled")->as_bool());
        CHECK(meta_doc.at("pending_pipelines") && meta_doc.at("pending_pipelines")->as_number() == 2);
    }
}

void deterministic_rgb_and_async_writer() {
    const auto dir = fs::absolute(game::host_path(test::artifact_dir()) / "async_shots").lexically_normal();
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    CHECK(!ec);

    // Deterministic 24-bit RGB encoding: identical RGB bytes with different alpha produce byte-identical PNGs.
    AbShot shot;
    shot.width = 4;
    shot.height = 2;
    shot.screen = "Battle";
    std::vector<uint8_t> rgba_a(4 * 2 * 4), rgba_b(4 * 2 * 4);
    for (size_t i = 0; i < 8; ++i) {
        const uint8_t r = static_cast<uint8_t>(i * 31);
        const uint8_t g = static_cast<uint8_t>(255 - i * 17);
        const uint8_t b = static_cast<uint8_t>(40 + i * 20);
        rgba_a[i * 4 + 0] = rgba_b[i * 4 + 0] = r;
        rgba_a[i * 4 + 1] = rgba_b[i * 4 + 1] = g;
        rgba_a[i * 4 + 2] = rgba_b[i * 4 + 2] = b;
        rgba_a[i * 4 + 3] = 255;
        rgba_b[i * 4 + 3] = 17;
    }
    const fs::path det_a = dir / "det_a.png", det_b = dir / "det_b.png";
    CHECK(shot.write(game::host_utf8(det_a), rgba_a, false));
    CHECK(shot.write(game::host_utf8(det_b), rgba_b, true));
    const auto bytes_a = read_bytes(det_a);
    const auto bytes_b = read_bytes(det_b);
    CHECK(bytes_a.size() > 26 && bytes_a == bytes_b);
    CHECK(bytes_a[25] == 2);  // color type 2 = RGB
    CHECK(!shot.write(game::host_utf8(det_b), rgba_b, true));  // exclusive refuses overwrite

    // Async writer: empty flush succeeds, bounded queue > 4 items drains cleanly in FIFO order.
    AbControl control;
    CHECK(control.flush_shots());
    for (int i = 0; i < 6; ++i) {
        PendingAbShot job;
        job.path = game::host_utf8(dir / ("batch_" + std::to_string(i) + ".png"));
        job.width = 4;
        job.height = 2;
        job.rgba = rgba_a;
        job.json = "{\"index\":" + std::to_string(i) + "}";
        control.enqueue_shot(std::move(job));
    }
    // Two queued writes to the same path must finish in strict FIFO order (second wins).
    const fs::path fifo_path = dir / "fifo.png";
    for (int pass = 0; pass < 2; ++pass) {
        PendingAbShot job;
        job.path = game::host_utf8(fifo_path);
        job.width = 4;
        job.height = 2;
        job.rgba = rgba_a;
        job.rgba[0] = static_cast<uint8_t>(pass == 0 ? 10 : 220);
        job.json = pass == 0 ? "{\"pass\":1}" : "{\"pass\":2}";
        control.enqueue_shot(std::move(job));
    }
    CHECK(control.flush_shots());
    for (int i = 0; i < 6; ++i) {
        const fs::path p = dir / ("batch_" + std::to_string(i) + ".png");
        CHECK(fs::exists(p) && read_bytes(p) == bytes_a);
        std::string meta_text;
        CHECK(read_text_file(game::host_utf8(fs::path(p).replace_extension(".meta.json")), meta_text));
        CHECK(meta_text == "{\"index\":" + std::to_string(i) + "}");
    }
    std::string fifo_meta;
    CHECK(read_text_file(game::host_utf8(fs::path(fifo_path).replace_extension(".meta.json")), fifo_meta));
    CHECK(fifo_meta == "{\"pass\":2}");

    // Error propagation: a failed write stays sticky even if a later queued write succeeds, then clears on flush.
    {
        PendingAbShot bad;
        bad.path = game::host_utf8(dir / "no_such_dir" / "fail.png");
        bad.width = 4;
        bad.height = 2;
        bad.rgba = rgba_a;
        bad.json = "{}";
        control.enqueue_shot(std::move(bad));

        PendingAbShot after;
        after.path = game::host_utf8(dir / "after_fail.png");
        after.width = 4;
        after.height = 2;
        after.rgba = rgba_a;
        after.json = "{\"ok\":true}";
        control.enqueue_shot(std::move(after));
    }
    CHECK(!control.flush_shots());
    CHECK(fs::exists(dir / "after_fail.png"));
    CHECK(control.flush_shots());  // cleared after reporting the failed batch
}
}  // namespace

ALAMO_TEST_MAIN("alamo_game_ab_control_tests") {
    loopback();
    deterministic_rgb_and_async_writer();
    terrain::Environment env;
    env.name = "Night \"blue\"";
    env.ambient[1] = 0.25f;
    env.weather_effect = "Storm";
    AbShot shot;
    shot.sim_tick = 231;
    shot.battle_frame = 17;
    shot.screen = "Battle";
    shot.sim_thread = "dedicated";
    shot.seed = 31;
    shot.environment = &env;
    shot.environment_index = 3;
    shot.camera.emplace().eye.z = 210;
    shot.active_dialogs = {"HUD"};
    shot.width = 1280;
    shot.video.gamma = 68;
    shot.instances = 73;
    shot.settled = false;
    shot.pending_pipelines = 4;
    shot.translation_pending = 2;
    shot.pending_assets = 7;
    json::Json doc;
    CHECK(json::Json::parse(shot.json(), doc));
    CHECK(doc.at("schema") && doc.at("schema")->as_string() == "alamo.ab_shot");
    CHECK(doc.at("version") && doc.at("version")->as_number() == 1);
    for (const char* key : {"sim_tick", "battle_frame", "screen", "sim_thread", "paused", "seed", "map", "campaign",
                            "environment.name", "environment.index", "environment.sun_rgb", "environment.sun_yaw",
                            "environment.ambient_rgb", "weather", "fog_of_war", "camera.position", "camera.target",
                            "camera.yaw", "camera.pitch", "camera.distance", "camera.fov", "resolution.width",
                            "resolution.height", "ui_scale", "active_dialogs", "selection_count", "draw_stats.draws",
                            "draw_stats.instances", "settled", "pending_pipelines", "translation_pending",
                            "pending_assets", "git_sha", "mods", "video_options.gamma"}) {
        CHECK(doc.at(key));
        if (!doc.at(key)) return 1;
    }
    CHECK(doc.at("sim_tick")->as_number() == 231 && doc.at("battle_frame")->as_number() == 17);
    CHECK(doc.at("environment.name")->as_string() == "Night \"blue\"" && doc.at("environment.index")->as_number() == 3);
    CHECK(doc.at("environment.ambient_rgb")->items().at(1).as_number() == 0.25);
    CHECK(doc.at("weather")->as_string() == "Storm");
    CHECK(doc.at("camera.position")->items().at(2).as_number() == 210);
    CHECK(doc.at("draw_stats.instances")->as_number() == 73);
    CHECK(!doc.at("settled")->as_bool());
    CHECK(doc.at("pending_pipelines")->as_number() == 4);
    CHECK(doc.at("translation_pending")->as_number() == 2);
    CHECK(doc.at("pending_assets")->as_number() == 7);
    CHECK(doc.at("video_options.gamma")->as_string() == "68");
    return g_fail ? 1 : 0;
}
