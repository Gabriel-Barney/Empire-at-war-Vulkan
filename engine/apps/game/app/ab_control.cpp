#include "ab_control.hpp"
#include "ab_revision.hpp"

#include <winsock2.h>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <thread>

#include "alamo/core/ascii.hpp"
#include "alamo/core/bytes.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/json.hpp"
#include "alamo/core/log.hpp"
#include "alamo/game/host_text.hpp"
#include "alamo/render/png.hpp"

namespace alamo_game_app {
namespace {
using alamo::json::Json;

Json triple(float x, float y, float z) {
    Json out = Json::array();
    for (float v : {x, y, z}) out.push(Json::number(v));
    return out;
}

Json lighting(const alamo::terrain::Environment& env, uint32_t index) {
    const auto& sun = env.light_color[0];
    Json out = Json::object();
    out.set("name", Json::string(env.name));
    out.set("index", Json::number(index));
    out.set("sun_rgb", triple(sun[0], sun[1], sun[2]));
    out.set("sun_intensity", Json::number(env.intensity[0]));
    out.set("sun_yaw", Json::number(env.yaw[0]));
    out.set("ambient_rgb", triple(env.ambient[0], env.ambient[1], env.ambient[2]));
    return out;
}

Json pose(const alamo::ui::CameraParams& cp) {
    Json out = Json::object();
    out.set("position", triple(cp.eye.x, cp.eye.y, cp.eye.z));
    out.set("target", triple(cp.target.x, cp.target.y, cp.target.z));
    out.set("yaw", Json::number(cp.orbit_yaw));
    out.set("pitch", Json::number(cp.orbit_pitch));
    out.set("roll", Json::number(cp.roll));
    out.set("distance", Json::number(cp.distance));
    out.set("fov", Json::number(cp.fov_x));
    return out;
}
}  // namespace

std::string AbShot::json() const {
    Json doc = Json::object();
    doc.set("schema", Json::string("alamo.ab_shot"));
    doc.set("version", Json::number(1));
    doc.set("sim_tick", Json::number(static_cast<double>(sim_tick)));
    doc.set("battle_frame", Json::number(static_cast<double>(battle_frame)));
    doc.set("screen", Json::string(screen));
    doc.set("sim_thread", Json::string(sim_thread));
    doc.set("paused", Json::boolean(paused));
    doc.set("seed", seed ? Json::number(*seed) : Json());
    doc.set("map", Json::string(map));
    doc.set("campaign", Json::string(campaign));
    doc.set("environment", environment ? lighting(*environment, environment_index) : Json());
    doc.set("weather", environment ? Json::string(environment->weather_effect) : Json());
    doc.set("fog_of_war", Json::boolean(fog_of_war));
    doc.set("camera", camera ? pose(*camera) : Json());
    Json resolution = Json::object();
    resolution.set("width", Json::number(width));
    resolution.set("height", Json::number(height));
    doc.set("resolution", std::move(resolution));
    doc.set("ui_scale", Json::number(ui_scale));
    Json dialogs = Json::array();
    for (const auto& name : active_dialogs) dialogs.push(Json::string(name));
    doc.set("active_dialogs", std::move(dialogs));
    doc.set("selection_count", Json::number(static_cast<double>(selection_count)));
    Json draw_stats = Json::object();
    draw_stats.set("draws", Json::number(draws));
    draw_stats.set("instances", Json::number(instances));
    doc.set("draw_stats", std::move(draw_stats));
    doc.set("settled", Json::boolean(settled));
    doc.set("pending_pipelines", Json::number(pending_pipelines));
    doc.set("translation_pending", Json::number(translation_pending));
    doc.set("pending_assets", Json::number(pending_assets));
    doc.set("git_sha", Json::string(ALAMO_AB_GIT_SHA));
    Json stack = Json::array();
    for (const auto& mod : mods) {
        Json item = Json::object();
        item.set("id", Json::string(mod.id));
        item.set("variant", Json::string(mod.variant));
        item.set("name", Json::string(mod.name));
        item.set("version", Json::string(mod.version));
        stack.push(std::move(item));
    }
    doc.set("mods", std::move(stack));
    doc.set("video_options", alamo::game::video_profile_json(video));
    doc.set("detail_options", Json::boolean(detail_options));
    return doc.to_text();
}

namespace {
namespace fs = std::filesystem;
using alamo::game::host_path;
using alamo::game::host_utf8;
using Clock = std::chrono::steady_clock;

struct SnapCommand {
    std::string leaf;
    bool wait_settled = false;
};

// Never query the filesystem for the request's directory. Even stat() on an arbitrary UNC
// path could make a network request. Only append a checked leaf to the configured directory.
SnapCommand parse_snap_command(std::string_view line, const fs::path& dir) {
    if (!line.starts_with("snap ") || line.find('\0') != line.npos) return {};
    std::string_view rest = line.substr(5);
    bool wait_settled = false;
    if (rest.starts_with("--settled ")) {
        wait_settled = true;
        rest.remove_prefix(10);
    }
    if (rest.empty()) return {};
    const auto path = host_path(rest);
    if (path.has_parent_path() && (!path.is_absolute() || path.parent_path() != dir)) return {};
    const auto leaf = host_utf8(path.filename());
    if (!leaf.ends_with(".png") || leaf.size() <= 4 || leaf.size() > 132) return {};
    const auto stem = alamo::ascii_upper(std::string_view(leaf).substr(0, leaf.size() - 4));
    if (stem.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != stem.npos) return {};
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL") return {};
    if (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) &&
        stem[3] >= '0' && stem[3] <= '9') return {};
    return {leaf, wait_settled};
}

// CREATE_NEW protects both names against collisions and links, even if created between
// receipt and readback. On failure discard only the files we created, through their handles.
struct NewFile {
    explicit NewFile(const fs::path& path)
        : handle(::CreateFileW(alamo::long_path(path).c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr)) {}
    ~NewFile() {
        if (handle == INVALID_HANDLE_VALUE) return;
        if (!keep) {
            FILE_DISPOSITION_INFO disposition{TRUE};
            ::SetFileInformationByHandle(handle, FileDispositionInfo, &disposition, sizeof disposition);
        }
        ::CloseHandle(handle);
    }
    NewFile(const NewFile&) = delete;
    NewFile& operator=(const NewFile&) = delete;

    bool write(const void* data, size_t size) const {
        DWORD n = 0;
        return size <= MAXDWORD && ::WriteFile(handle, data, static_cast<DWORD>(size), &n, nullptr) && n == size;
    }
    HANDLE handle;
    bool keep = false;
};
bool write_ab_shot(const std::string& path, uint32_t width, uint32_t height, std::span<const uint8_t> rgba,
                   std::string_view state, bool exclusive) {
    const auto meta = host_path(path).replace_extension(".meta.json");
    if (!exclusive)
        return alamo::render::write_png_rgb_from_rgba(path, width, height, rgba) && alamo::write_text_file(host_utf8(meta), state);
    NewFile png(host_path(path));
    if (png.handle == INVALID_HANDLE_VALUE) return false;
    NewFile sidecar(meta);
    if (sidecar.handle == INVALID_HANDLE_VALUE) return false;
    const auto image = alamo::render::encode_png_rgb_from_rgba(width, height, rgba);
    if (image.empty() || !png.write(image.data(), image.size()) || !sidecar.write(state.data(), state.size())) return false;
    png.keep = sidecar.keep = true;
    return true;
}
}  // namespace

bool AbShot::write(const std::string& path, std::span<const uint8_t> rgba, bool exclusive) const {
    return write_ab_shot(path, width, height, rgba, json(), exclusive);
}

struct AbControl::Writer {
    static constexpr size_t kMaxPending = 4;
    std::thread::id owner = std::this_thread::get_id();
    std::mutex mutex;
    std::condition_variable cv_work;
    std::condition_variable cv_space;
    std::condition_variable cv_idle;
    std::deque<PendingAbShot> queue;
    bool active = false;
    bool stop = false;
    bool failed = false;
    std::thread worker;

    Writer() : worker([this] { run(); }) {}
    ~Writer() {
        assert(std::this_thread::get_id() == owner);
        {
            std::lock_guard lock(mutex);
            stop = true;
        }
        cv_work.notify_one();
        if (worker.joinable()) worker.join();
    }

    void enqueue(PendingAbShot shot) {
        assert(std::this_thread::get_id() == owner);
        {
            std::unique_lock lock(mutex);
            cv_space.wait(lock, [&] { return queue.size() < kMaxPending; });
            queue.push_back(std::move(shot));
        }
        cv_work.notify_one();
    }

    bool flush() {
        assert(std::this_thread::get_id() == owner);
        std::unique_lock lock(mutex);
        cv_idle.wait(lock, [&] { return queue.empty() && !active; });
        const bool ok = !failed;
        failed = false;
        return ok;
    }

    void run() {
        for (;;) {
            PendingAbShot job;
            {
                std::unique_lock lock(mutex);
                cv_work.wait(lock, [&] { return stop || !queue.empty(); });
                if (queue.empty()) return;
                job = std::move(queue.front());
                queue.pop_front();
                active = true;
            }
            cv_space.notify_one();
            const bool wrote = write_ab_shot(job.path, job.width, job.height, job.rgba, job.json, false);
            if (!job.screen.empty()) {
                std::printf("%s %s (%s: %u draws, %u instances)\n", wrote ? "wrote" : "FAILED", job.path.c_str(),
                            job.screen.c_str(), job.draws, job.instances);
            }
            {
                std::lock_guard lock(mutex);
                if (!wrote) failed = true;
                active = false;
            }
            cv_idle.notify_all();
        }
    }
};

struct AbControl::Server {
    SOCKET listener = INVALID_SOCKET, client = INVALID_SOCKET;
    uint16_t port = 0;
    fs::path dir;
    Clock::time_point deadline;
    bool waiting_settled = false;
    std::string request, leaf, reply;

    ~Server() {
        disconnect();
        if (listener != INVALID_SOCKET) ::closesocket(listener);
        ::WSACleanup();
    }
    void disconnect() {
        if (client != INVALID_SOCKET) ::closesocket(client);
        client = INVALID_SOCKET;
        waiting_settled = false;
        request.clear();
        leaf.clear();
        reply.clear();
    }
    void flush() {
        const int n = ::send(client, reply.data(), static_cast<int>(reply.size()), 0);
        if (n == SOCKET_ERROR && ::WSAGetLastError() == WSAEWOULDBLOCK) return;
        if (n > 0) reply.erase(0, static_cast<size_t>(n));
        if (n <= 0 || reply.empty()) disconnect();
    }
};

AbControl::AbControl() = default;
AbControl::~AbControl() = default;
uint16_t AbControl::port() const { return server_ ? server_->port : 0; }
void AbControl::set_settle_timeout_ms(uint32_t ms) { settle_timeout_ms_ = ms; }

bool AbControl::open(uint16_t number, const std::string& png_dir) {
    std::error_code ec;
    auto dir = fs::absolute(host_path(png_dir), ec).lexically_normal();
    if (!dir.has_filename() && dir != dir.root_path()) dir = dir.parent_path();
    if (!ec) fs::create_directories(dir, ec);
    if (png_dir.empty() || ec) {
        alamo::log::errorf("game", "ab-control: cannot create --png-dir '%s'", png_dir.c_str());
        return false;
    }
    WSADATA data;
    if (::WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        alamo::log::errorf("game", "ab-control: Windows sockets unavailable");
        return false;
    }
    auto server = std::make_unique<Server>();
    server->dir = dir;
    const SOCKET s = server->listener = ::WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0,
                                                    WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(number);
    int len = sizeof addr;
    const BOOL exclusive = TRUE;
    u_long nonblocking = 1;
    if (s == INVALID_SOCKET ||
        ::setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof exclusive) != 0 ||
        ::ioctlsocket(s, static_cast<long>(FIONBIO), &nonblocking) != 0 ||
        ::bind(s, reinterpret_cast<const sockaddr*>(&addr), len) != 0 || ::listen(s, 1) != 0 ||
        ::getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        alamo::log::errorf("game", "ab-control: cannot listen on 127.0.0.1:%u (Windows error %d)", number, ::WSAGetLastError());
        return false;
    }
    server->port = ntohs(addr.sin_port);
    server_ = std::move(server);
    std::printf("ab-control: listening on 127.0.0.1:%u\n", port());
    std::fflush(stdout);
    return true;
}

std::string AbControl::poll(bool settled) {
    if (!server_) return {};
    Server& s = *server_;
    if (s.client == INVALID_SOCKET) {
        s.client = ::accept(s.listener, nullptr, nullptr);  // inherits nonblocking mode
        if (s.client == INVALID_SOCKET) return {};
        s.deadline = Clock::now() + std::chrono::seconds(5);
    }
    if (s.waiting_settled) {
        if (settled || Clock::now() >= s.deadline) {
            s.waiting_settled = false;
            return host_utf8(s.dir / host_path(s.leaf));
        }
        return {};
    }
    if (Clock::now() >= s.deadline) {
        s.disconnect();
        return {};
    }
    if (!s.reply.empty()) {
        s.flush();
        return {};
    }
    char buffer[1024];
    const int n = ::recv(s.client, buffer, sizeof buffer, 0);
    if (n == SOCKET_ERROR && ::WSAGetLastError() == WSAEWOULDBLOCK) return {};
    if (n <= 0) {
        s.disconnect();
        return {};
    }
    s.request.append(buffer, static_cast<size_t>(n));
    const auto eol = s.request.find('\n');
    if (eol == s.request.npos && s.request.size() < 4096) return {};
    if (eol < 4096 && eol + 1 == s.request.size()) {
        s.request.resize(eol);
        if (s.request.ends_with('\r')) s.request.pop_back();
        auto cmd = parse_snap_command(s.request, s.dir);
        if (!cmd.leaf.empty()) {
            s.leaf = std::move(cmd.leaf);
            if (cmd.wait_settled && !settled) {
                s.waiting_settled = true;
                s.deadline = Clock::now() + std::chrono::milliseconds(settle_timeout_ms_);
                return {};
            }
            return host_utf8(s.dir / host_path(s.leaf));
        }
    }
    s.reply = "error expected snap [--settled] <name>.png under --png-dir\n";
    s.flush();
    return {};
}

void AbControl::finish(bool success) {
    Server& s = *server_;
    s.deadline = Clock::now() + std::chrono::seconds(5);
    s.reply = success ? "ok " + s.leaf.substr(0, s.leaf.size() - 4) + ".meta.json\n" : "error capture failed or file exists\n";
    s.flush();
}

void AbControl::enqueue_shot(PendingAbShot shot) {
    if (!writer_) writer_ = std::make_unique<Writer>();
    writer_->enqueue(std::move(shot));
}

bool AbControl::flush_shots() {
    return writer_ ? writer_->flush() : true;
}
}  // namespace alamo_game_app
