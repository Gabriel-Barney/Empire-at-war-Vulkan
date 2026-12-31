// A scripted Debug Adapter Protocol client for the Lua debugger tests. It talks over the socket VS Code uses.
// A server that does not answer within ten seconds fails the test instead of hanging it.
#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdint>
#include <cstdlib>
#include <deque>
#include <functional>
#include <initializer_list>
#include <latch>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "alamo/core/json.hpp"
#include "alamo/lua/debug_server.hpp"
#include "alamo/test/support.hpp"

namespace alamo::test {

using json::Json;

inline Json object(std::initializer_list<std::pair<const char*, Json>> members) {
    Json o = Json::object();
    for (const auto& [name, value] : members) o.set(name, value);
    return o;
}

class DapClient {
public:
    explicit DapClient(uint16_t port, uint32_t address = INADDR_LOOPBACK) {
        WSADATA data;
        (void)::WSAStartup(MAKEWORD(2, 2), &data);
        socket_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        const DWORD timeout_ms = 10'000;
        ::setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof timeout_ms);
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = htonl(address);
        to.sin_port = htons(port);
        connected_ = ::connect(socket_, reinterpret_cast<const sockaddr*>(&to), sizeof to) == 0;
    }
    ~DapClient() {
        ::closesocket(socket_);
        ::WSACleanup();
    }
    DapClient(const DapClient&) = delete;
    DapClient& operator=(const DapClient&) = delete;

    // start() is done: scripts stop from now on. Shared, because the client may be gone before the waiting thread wakes.
    std::shared_ptr<std::latch> started = std::make_shared<std::latch>(1);

    bool connected() const { return connected_; }

    void send_text(const std::string& text) {
        CHECK(::send(socket_, text.data(), static_cast<int>(text.size()), 0) == static_cast<int>(text.size()));
    }

    // True when the server closed the connection.
    bool dropped() {
        char c = 0;
        const int n = ::recv(socket_, &c, 1, 0);
        return n == 0 || (n < 0 && ::WSAGetLastError() == WSAECONNRESET);
    }

    // The response, successful or not.
    Json send(const std::string& command, Json arguments = Json::object()) {
        const Json request = object({{"seq", Json::number(++sequence_)},
                                     {"type", Json::string("request")},
                                     {"command", Json::string(command)},
                                     {"arguments", std::move(arguments)}});
        const std::string body = request.to_text();
        send_text("Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
        for (;;) {
            Json message = read();
            if (message.find("type")->as_string() == "event") {
                events_.push_back(std::move(message));
                continue;
            }
            CHECK(message.find("request_seq")->as_number() == sequence_);
            return message;
        }
    }

    // The body of a request that has to succeed.
    Json ask(const std::string& command, Json arguments = Json::object()) {
        const Json response = send(command, std::move(arguments));
        CHECK(response.find("success")->as_bool());
        if (!response.find("success")->as_bool()) std::printf("  %s\n", response.to_text().c_str());
        const Json* body = response.find("body");
        return body ? *body : Json::object();
    }

    // The body of the next event, which has to be `name`.
    Json event(std::string_view name) {
        if (events_.empty()) events_.push_back(read());
        const Json message = std::move(events_.front());
        events_.pop_front();
        CHECK(message.find("event") && message.find("event")->as_string() == name);
        return *message.find("body");
    }

    // ---- the steps every session shares ----
    Json set_breakpoints(const std::string& path, std::initializer_list<int> lines, int source_reference = 0) {
        Json list = Json::array();
        for (const int line : lines) list.push(object({{"line", Json::number(line)}}));
        const Json source = object({{"path", Json::string(path)}, {"sourceReference", Json::number(source_reference)}});
        return ask("setBreakpoints", object({{"source", source}, {"breakpoints", list}}));
    }
    void start(const std::string& path, std::initializer_list<int> lines, int source_reference = 0) {
        ask("initialize");
        event("initialized");
        ask("attach");
        set_breakpoints(path, lines, source_reference);
        ask("configurationDone");
        started->count_down();
    }
    Json stack() { return *ask("stackTrace", object({{"threadId", Json::number(1)}})).find("stackFrames"); }
    // "function:line" of each frame, innermost first
    std::string stack_text() {
        const Json frames = stack();
        std::string out;
        for (const Json& frame : frames.items())
            out += (out.empty() ? "" : " ") + frame.find("name")->as_string() + ":" +
                   std::to_string(static_cast<int>(frame.find("line")->as_number()));
        return out;
    }
    Json variables(int reference) {
        return *ask("variables", object({{"variablesReference", Json::number(reference)}})).find("variables");
    }
    // The entry `name` of the scope ("Locals", "Upvalues", "Globals") of a frame (1 = innermost); null when absent.
    Json variable(int frame, std::string_view scope, std::string_view name) {
        const Json scopes = ask("scopes", object({{"frameId", Json::number(frame)}}));
        for (const Json& s : scopes.find("scopes")->items())
            if (s.find("name")->as_string() == scope) return entry(variables(reference(s)), name);
        return {};
    }
    std::string value(int frame, std::string_view scope, std::string_view name) {
        const Json v = variable(frame, scope, name);
        return v.is_null() ? "(absent)" : v.find("value")->as_string();
    }
    static Json entry(const Json& list, std::string_view name) {
        for (const Json& v : list.items())
            if (v.find("name")->as_string() == name) return v;
        return {};
    }
    static int reference(const Json& v) { return static_cast<int>(v.find("variablesReference")->as_number()); }
    void resume() { ask("continue", object({{"threadId", Json::number(1)}})); }
    // "next", "stepIn" or "stepOut": the frame it ends in, as stack_text shows it.
    std::string step(const std::string& how) {
        ask(how, object({{"threadId", Json::number(1)}}));
        CHECK(event("stopped").find("reason")->as_string() == "step");
        const std::string all = stack_text();
        return all.substr(0, all.find(' ', all.find(':')));
    }
    // The result of a watch in the innermost frame, or why it has none.
    std::string evaluate(const std::string& expression) {
        const Json response = send("evaluate", object({{"expression", Json::string(expression)}, {"frameId", Json::number(1)}}));
        if (!response.find("success")->as_bool()) return "refused: " + response.find("message")->as_string();
        return response.at("body.result")->as_string();
    }

private:
    void receive() {
        char chunk[4096];
        const int n = ::recv(socket_, chunk, sizeof chunk, 0);
        if (n <= 0) {
            std::printf("FAIL: the debugger did not answer\n");
            std::fflush(stdout);
            std::_Exit(1);
        }
        received_.append(chunk, static_cast<size_t>(n));
    }
    Json read() {
        size_t end = 0;
        while ((end = received_.find("\r\n\r\n")) == std::string::npos) receive();
        const size_t size = std::strtoul(received_.c_str() + std::string_view("Content-Length: ").size(), nullptr, 10);
        while (received_.size() < end + 4 + size) receive();
        Json message;
        std::string error;
        CHECK(Json::parse(std::string_view(received_).substr(end + 4, size), message, &error));
        received_.erase(0, end + 4 + size);
        return message;
    }

    SOCKET socket_ = INVALID_SOCKET;
    bool connected_ = false;
    int sequence_ = 0;
    std::string received_;
    std::deque<Json> events_;
};


// Runs `client`, which begins with DapClient::start, beside `script`, which blocks at the stops.
inline void debugged(lua::DebugServer& server, const std::function<void(DapClient&)>& client, const std::function<void()>& script) {
    auto c = std::make_unique<DapClient>(server.port());
    const std::shared_ptr<std::latch> started = c->started;
    std::thread other([&] {
        client(*c);
        c.reset();  // the connection ends here, with the script perhaps still stopped
    });
    started->wait();
    script();
    other.join();
}

inline std::unique_ptr<lua::DebugServer> listen() {
    std::string err;
    std::unique_ptr<lua::DebugServer> server = lua::DebugServer::listen(0, &err);
    CHECK(server != nullptr && err.empty());
    if (!server) std::exit(report("alamo_lua_debug_tests"));
    return server;
}

inline void expect(const std::string& actual, const std::string& wanted) {
    CHECK(actual == wanted);
    if (actual != wanted) std::printf("  '%s', not '%s'\n", actual.c_str(), wanted.c_str());
}

}  // namespace alamo::test
