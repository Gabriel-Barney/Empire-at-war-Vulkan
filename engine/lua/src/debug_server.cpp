// The Debug Adapter Protocol side of the Lua debugger (alamo/lua/debug_server.hpp): one client at a time over a
// loopback socket. https://microsoft.github.io/debug-adapter-protocol/specification
//
// The client sees one thread, "Lua". One stop is shown at a time; another script thread may still run (debugger.hpp).
#include "alamo/lua/debug_server.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/json.hpp"
#include "alamo/core/log.hpp"
#include "alamo/lua/script_loader.hpp"
#include "debug_expr.hpp"
#include "debug_inspect.hpp"
#include "debugger.hpp"
#include "vm_internal.hpp"

namespace alamo::lua {

namespace {

using json::Json;
using debug::Running;

constexpr int kThread = 1;
constexpr int kPollMs = 50;
// limit: guard a client message; a browser or a port scan that finds the socket is dropped
constexpr size_t kMaxMessage = size_t{1} << 20;

int integer(const Json& object, std::string_view path, int fallback = 0) {
    const Json* v = object.at(path);
    return v ? static_cast<int>(std::clamp(v->as_number(fallback), -1e9, 1e9)) : fallback;
}

std::string text(const Json& object, std::string_view path) {
    const Json* v = object.at(path);
    return v ? v->as_string() : std::string();
}

struct Reply {
    Json body = Json::object();
    std::function<void()> then;  // after the reply is sent: events the client must see second
};

// One attached client, served on the server's thread. on_stop() comes from script threads.
class Client {
public:
    Client(SOCKET socket, std::function<void()> ready) : socket_(socket), ready_(std::move(ready)) {}
    ~Client() { ::closesocket(socket_); }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    void serve() {
        Json request;
        while (!ending_ && read(request)) handle(request);
        debug::detach();
    }

    // The run is over. From another thread: serve() returns.
    void end() {
        event("terminated");
        ending_ = true;
    }

private:
    struct File {  // a script that is shown from the game's data
        std::string script;
        std::string text;
    };

    // ---- transport ----
    bool receive() {
        // Looks up between waits: no other thread can end a recv() that waits without resetting the connection.
        WSAPOLLFD arrived{socket_, POLLRDNORM, 0};
        while (!ending_ && ::WSAPoll(&arrived, 1, kPollMs) == 0) {}
        if (ending_) return false;
        char chunk[4096];
        const int n = ::recv(socket_, chunk, sizeof chunk, 0);
        if (n <= 0) return false;
        received_.append(chunk, static_cast<size_t>(n));
        return true;
    }

    bool read(Json& message) {
        constexpr std::string_view kHeader = "Content-Length: ";
        size_t end = 0;
        while ((end = received_.find("\r\n\r\n")) == std::string::npos)
            if (received_.size() > kMaxMessage || !receive()) return false;
        size_t size = 0;
        const char* const number = received_.data() + kHeader.size();
        if (!received_.starts_with(kHeader) || std::from_chars(number, received_.data() + end, size).ec != std::errc{} ||
            size > kMaxMessage)
            return false;
        end += 4;
        while (received_.size() < end + size)
            if (!receive()) return false;
        std::string error;
        const bool ok = Json::parse(std::string_view(received_).substr(end, size), message, &error);
        received_.erase(0, end + size);
        if (!ok) log::warnf("lua", "debugger: %s", error.c_str());
        return ok;
    }

    void send(Json message) {
        const std::lock_guard lock(send_);
        message.set("seq", Json::number(++sequence_));
        const std::string body = message.to_text();
        const std::string packet = "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
        for (size_t sent = 0; sent < packet.size();) {
            const int n = ::send(socket_, packet.data() + sent, static_cast<int>(packet.size() - sent), 0);
            if (n <= 0) {
                ending_ = true;
                return;
            }
            sent += static_cast<size_t>(n);
        }
    }

    void event(std::string name, Json body = Json::object()) {
        Json message = Json::object();
        message.set("type", Json::string("event"));
        message.set("event", Json::string(std::move(name)));
        message.set("body", std::move(body));
        send(std::move(message));
    }

    // ---- requests ----
    void handle(const Json& request) {
        const std::string command = text(request, "command");
        const Json* given = request.find("arguments");
        const Json arguments = given ? *given : Json::object();
        Json response = Json::object();
        response.set("type", Json::string("response"));
        response.set("request_seq", Json::number(integer(request, "seq")));
        response.set("command", Json::string(command));
        std::function<void()> then;
        try {
            Reply reply = run(command, arguments);
            response.set("success", Json::boolean(true));
            response.set("body", std::move(reply.body));
            then = std::move(reply.then);
        } catch (const std::exception& e) {
            response.set("success", Json::boolean(false));
            response.set("message", Json::string(e.what()));
        }
        send(std::move(response));
        if (then) then();
    }

    Reply run(const std::string& command, const Json& arguments) {
        if (command == "initialize") return initialize();
        if (command == "attach") return attach(arguments);
        if (command == "setBreakpoints") return set_breakpoints(arguments);
        if (command == "configurationDone") return configuration_done();
        if (command == "threads") return threads();
        if (command == "pause") return debug::pause(), Reply{};
        if (command == "continue") return resume(debug::Step::None);
        if (command == "next") return resume(debug::Step::Over);
        if (command == "stepIn") return resume(debug::Step::In);
        if (command == "stepOut") return resume(debug::Step::Out);
        if (command == "setExceptionBreakpoints") return set_exception_breakpoints(arguments);
        if (command == "evaluate") return evaluate(arguments);
        if (command == "stackTrace") return stack_trace(arguments);
        if (command == "scopes") return scopes(arguments);
        if (command == "variables") return variables(arguments);
        if (command == "source") return source(arguments);
        if (command == "disconnect") return ending_ = true, Reply{};
        if (command == "launch") throw std::runtime_error("start the game yourself, then use \"request\": \"attach\"");
        throw std::runtime_error("the Lua debugger does not support '" + command + "'");
    }

    Reply initialize() {
        Reply reply;
        for (const char* capability : {"supportsConfigurationDoneRequest", "supportsConditionalBreakpoints", "supportsEvaluateForHovers"})
            reply.body.set(capability, Json::boolean(true));
        Json& filters = reply.body.set("exceptionBreakpointFilters", Json::array());
        for (const auto& [filter, label] : {std::pair{"all", "All Script Errors"}, std::pair{"uncaught", "Uncaught Script Errors"}}) {
            Json& entry = filters.push(Json::object());
            entry.set("filter", Json::string(filter));
            entry.set("label", Json::string(label));
            entry.set("default", Json::boolean(filter == std::string_view("uncaught")));
        }
        reply.then = [this] { event("initialized"); };
        return reply;
    }

    Reply attach(const Json& arguments) {
        mod_path_ = text(arguments, "modPath");
        return {};
    }

    Reply configuration_done() {
        debug::attach([this](const debug::Stop& why, std::span<const Running> running) { on_stop(why, running); });
        ready_();
        return {};
    }

    Reply set_breakpoints(const Json& arguments) {
        const std::string path = text(arguments, "source.path");
        if (path.empty()) throw std::runtime_error("a breakpoint needs the path of its script");
        std::string script;
        bool found = false;
        if (integer(arguments, "source.sourceReference") > 0) {
            // A script shown from the game's data. The client keeps its breakpoints for later sessions, in which the
            // reference is unknown or another script's, so the path decides.
            const auto file = std::ranges::find(files_, path, [](const File& f) { return debug::to_utf8(f.script); });
            if (file != files_.end()) script = file->text;
            found = !script.empty();
        } else {
            if (std::ranges::find(client_paths_, path) == client_paths_.end()) client_paths_.push_back(path);
            std::vector<uint8_t> bytes;
            found = read_host_file(path_from_utf8(path), bytes);
            script.assign(bytes.begin(), bytes.end());
        }
        std::vector<int> lines;
        std::string error;
        const bool compiled = found && debug::code_lines(script, lines, error);

        Reply reply;
        std::vector<debug::Breakpoint> set;
        Json& results = reply.body.set("breakpoints", Json::array());
        const Json* wanted = arguments.find("breakpoints");
        for (const Json& b : wanted ? wanted->items() : std::vector<Json>{}) {
            int line = integer(b, "line");
            std::string problem = error;
            if (!found) {
                problem = "the script cannot be read here to check the line; the breakpoint is set on it as given";
            } else if (compiled) {
                const auto at = std::ranges::lower_bound(lines, line);  // the next line that has code
                if (at != lines.end()) line = *at;
                else problem = "no code on or after this line";
            }
            bool usable = problem.empty() || !found;
            std::shared_ptr<const debug::Expression> condition;
            if (const std::string wanted_when = text(b, "condition"); !wanted_when.empty()) {
                try {
                    condition = std::make_shared<const debug::Expression>(wanted_when);
                } catch (const std::runtime_error& e) {
                    problem = e.what();
                    usable = false;
                }
            }
            Json& result = results.push(Json::object());
            const int id = ++last_breakpoint_;
            result.set("id", Json::number(id));
            result.set("verified", Json::boolean(problem.empty()));
            result.set("line", Json::number(line));
            if (!problem.empty()) result.set("message", Json::string(debug::to_utf8(problem)));
            if (usable) set.push_back({id, line, std::move(condition)});
        }
        debug::set_breakpoints(path, std::move(set));
        return reply;
    }

    Reply threads() {
        std::string name = "Lua";
        debug::while_stopped([&](std::span<const Running> running) { name += ": " + running.back().vm->options.script_name; });
        Reply reply;
        Json& thread = reply.body.set("threads", Json::array()).push(Json::object());
        thread.set("id", Json::number(kThread));
        thread.set("name", Json::string(debug::to_utf8(name)));
        return reply;
    }

    Reply set_exception_breakpoints(const Json& arguments) {
        debug::StopOnError when = debug::StopOnError::Never;
        const Json* filters = arguments.find("filters");
        for (const Json& f : filters ? filters->items() : std::vector<Json>{}) {
            if (f.as_string() == "all") when = debug::StopOnError::Always;
            else if (when == debug::StopOnError::Never) when = debug::StopOnError::Uncaught;
        }
        debug::set_stop_on_error(when);
        return {};
    }

    Reply resume(debug::Step step) {
        if (!debug::stopped()) throw std::runtime_error("no script is stopped");
        Reply reply;
        reply.body.set("allThreadsContinued", Json::boolean(true));
        reply.then = [step] { debug::resume(step); };  // the next stop must not overtake this reply
        return reply;
    }

    Reply stack_trace(const Json& arguments) {
        Reply reply;
        Json& list = reply.body.set("stackFrames", Json::array());
        inspect([&](debug::Inspector& stopped) {
            const auto& frames = stopped.frames();
            const size_t first = static_cast<size_t>(std::max(0, integer(arguments, "startFrame")));
            const int levels = integer(arguments, "levels");
            const size_t end = levels > 0 ? std::min(frames.size(), first + static_cast<size_t>(levels)) : frames.size();
            for (size_t i = first; i < end; ++i) {
                Json& frame = list.push(Json::object());
                frame.set("id", Json::number(static_cast<double>(i + 1)));
                frame.set("name", Json::string(debug::to_utf8(frames[i].name)));
                frame.set("line", Json::number(frames[i].line));
                frame.set("column", Json::number(frames[i].line > 0 ? 1 : 0));
                if (!frames[i].script.empty()) frame.set("source", source_of(frames[i].script));
                else frame.set("presentationHint", Json::string("subtle"));
            }
            reply.body.set("totalFrames", Json::number(static_cast<double>(frames.size())));
        });
        return reply;
    }

    Reply scopes(const Json& arguments) {
        Reply reply;
        Json& list = reply.body.set("scopes", Json::array());
        inspect([&](debug::Inspector& stopped) {
            for (const debug::Scope& s : stopped.scopes(integer(arguments, "frameId") - 1)) {
                Json& scope = list.push(Json::object());
                scope.set("name", Json::string(s.name));
                scope.set("variablesReference", Json::number(s.children));
                scope.set("expensive", Json::boolean(std::string_view(s.name) == "Globals"));
            }
        });
        return reply;
    }

    Reply variables(const Json& arguments) {
        Reply reply;
        Json& list = reply.body.set("variables", Json::array());
        inspect([&](debug::Inspector& stopped) {
            for (const debug::Variable& v : stopped.variables(integer(arguments, "variablesReference"))) {
                Json& variable = list.push(Json::object());
                variable.set("name", Json::string(debug::to_utf8(v.name)));
                variable.set("value", Json::string(debug::to_utf8(v.value)));
                variable.set("type", Json::string(v.type));
                variable.set("variablesReference", Json::number(v.children));
            }
        });
        return reply;
    }

    Reply evaluate(const Json& arguments) {
        Reply reply;
        inspect([&](debug::Inspector& stopped) {
            const debug::Variable v = stopped.evaluate(integer(arguments, "frameId") - 1, text(arguments, "expression"));
            reply.body.set("result", Json::string(debug::to_utf8(v.value)));
            reply.body.set("type", Json::string(v.type));
            reply.body.set("variablesReference", Json::number(v.children));
        });
        return reply;
    }

    Reply source(const Json& arguments) {
        File& file = files_.at(static_cast<size_t>(integer(arguments, "sourceReference")) - 1);
        if (file.text.empty()) {
            std::vector<uint8_t> bytes;
            const bool stopped = debug::while_stopped([&](std::span<const Running> running) {
                const FileProvider* files = running.back().vm->host.files;
                if (files) files->read(file.script, bytes);
            });
            if (!stopped) throw std::runtime_error("the script runs again");
            if (bytes.empty()) throw std::runtime_error("cannot read " + file.script);
            if (is_bytecode(bytes)) throw std::runtime_error(file.script + " is compiled and has no source text");
            file.text.assign(bytes.begin(), bytes.end());
        }
        Reply reply;
        reply.body.set("content", Json::string(debug::to_utf8(file.text)));
        return reply;
    }

    // The client's own copy of a script when it has one: a file it set a breakpoint in, or one below modPath. Otherwise
    // a reference the client reads with a source request, so scripts inside a .meg archive open too.
    Json source_of(const std::string& script) {
        const std::string shown = debug::to_utf8(script);
        Json source = Json::object();
        source.set("name", Json::string(shown.substr(shown.find_last_of("\\/") + 1)));
        const debug::ScriptPath path(shown);
        for (const std::string& mine : client_paths_)
            if (debug::ScriptPath(mine).matches(path)) return source.set("path", Json::string(mine)), source;
        if (!mod_path_.empty()) {
            const std::filesystem::path file = path_from_utf8(mod_path_) / path_from_utf8(shown);
            std::error_code ec;
            if (std::filesystem::is_regular_file(file, ec)) return source.set("path", Json::string(path_to_utf8(file))), source;
        }
        size_t i = 0;
        while (i < files_.size() && files_[i].script != script) ++i;
        if (i == files_.size()) files_.push_back({script, {}});
        source.set("path", Json::string(shown));
        source.set("sourceReference", Json::number(static_cast<double>(i + 1)));
        return source;
    }

    void inspect(const std::function<void(debug::Inspector&)>& read) {
        if (!debug::while_stopped([&](std::span<const Running>) { read(*stopped_); }))
            throw std::runtime_error("no script is stopped");
    }

    void on_stop(const debug::Stop& why, std::span<const Running> running) {
        stopped_.emplace(running);
        Json body = Json::object();
        body.set("reason", Json::string(why.reason));
        body.set("threadId", Json::number(kThread));
        body.set("allThreadsStopped", Json::boolean(true));
        // VS Code shows the text of an exception, and of any other stop only the description.
        if (!why.text.empty()) body.set(why.reason == "exception" ? "text" : "description", Json::string(debug::to_utf8(why.text)));
        Json& ids = body.set("hitBreakpointIds", Json::array());
        for (const int id : why.breakpoints) ids.push(Json::number(id));
        event("stopped", std::move(body));
    }

    const SOCKET socket_;
    const std::function<void()> ready_;
    std::string received_;
    std::mutex send_;
    int sequence_ = 0;
    std::atomic<bool> ending_ = false;
    std::string mod_path_;                  // attach argument: the folder that holds Data\Scripts
    std::vector<std::string> client_paths_;  // files the client set breakpoints in
    std::vector<File> files_;               // sourceReference - 1
    int last_breakpoint_ = 0;
    std::optional<debug::Inspector> stopped_;  // read on the stopped script's thread
};

}  // namespace

struct DebugServer::Impl {
    SOCKET listener = INVALID_SOCKET;
    uint16_t port = 0;
    std::thread thread;
    std::mutex m;  // everything below
    std::condition_variable changed;
    Client* client = nullptr;
    bool ready = false;  // a client has sent its breakpoints
    bool closing = false;

    ~Impl() {
        {
            const std::lock_guard lock(m);
            closing = true;
            if (client) client->end();
        }
        ::closesocket(listener);  // ends accept()
        if (thread.joinable()) thread.join();
        ::WSACleanup();
    }

    void run() {
        for (;;) {
            const SOCKET s = ::accept(listener, nullptr, nullptr);
            if (s == INVALID_SOCKET) {
                if (::WSAGetLastError() == WSAECONNRESET) continue;  // a client that left while it was queued
                return;
            }
            // The game starts itself again for another mod; that process must not hold this port.
            ::SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0);
            const DWORD timeout_ms = 5000;  // a client that stops reading must not hold a script for ever
            ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof timeout_ms);
            Client served(s, [this] {
                const std::lock_guard lock(m);
                ready = true;
                changed.notify_all();
            });
            {
                const std::lock_guard lock(m);
                if (closing) return;
                client = &served;
            }
            served.serve();
            const std::lock_guard lock(m);
            client = nullptr;
        }
    }
};

DebugServer::DebugServer(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
DebugServer::~DebugServer() = default;

std::unique_ptr<DebugServer> DebugServer::listen(uint16_t port, std::string* err) {
    WSADATA data;
    if (::WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        if (err) *err = "Windows sockets are not available";
        return nullptr;
    }
    auto impl = std::make_unique<Impl>();
    impl->listener = ::WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    const BOOL exclusive = TRUE;
    ::setsockopt(impl->listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof exclusive);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    int size = sizeof address;
    if (::bind(impl->listener, reinterpret_cast<const sockaddr*>(&address), size) != 0 || ::listen(impl->listener, 1) != 0 ||
        ::getsockname(impl->listener, reinterpret_cast<sockaddr*>(&address), &size) != 0) {
        if (err) *err = "cannot listen on 127.0.0.1:" + std::to_string(port) + " (Windows error " + std::to_string(::WSAGetLastError()) + ")";
        return nullptr;
    }
    impl->port = ntohs(address.sin_port);
    impl->thread = std::thread([server = impl.get()] { server->run(); });
    return std::unique_ptr<DebugServer>(new DebugServer(std::move(impl)));
}

std::unique_ptr<DebugServer> DebugServer::open(std::string_view port, bool wait) {
    uint16_t number = 0;
    const auto [end, ec] = std::from_chars(port.data(), port.data() + port.size(), number);
    std::string err = "'" + std::string(port) + "' is not a port number";
    std::unique_ptr<DebugServer> server;
    if (ec == std::errc{} && end == port.data() + port.size()) server = listen(number, &err);
    if (!server) {
        log::errorf("lua", "debugger: %s", err.c_str());
        return nullptr;
    }
    std::printf("Lua debugger: listening on 127.0.0.1:%u%s\n", server->port(), wait ? ", waiting for a client" : "");
    std::fflush(stdout);
    if (wait) server->wait_for_client();
    return server;
}

uint16_t DebugServer::port() const { return impl_->port; }

void DebugServer::wait_for_client() {
    std::unique_lock lock(impl_->m);
    impl_->changed.wait(lock, [this] { return impl_->ready; });
}

}  // namespace alamo::lua
