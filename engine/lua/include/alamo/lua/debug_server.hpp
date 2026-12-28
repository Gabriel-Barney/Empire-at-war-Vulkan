// The Lua script debugger of development builds: a Debug Adapter Protocol server on 127.0.0.1 that VS Code attaches to
// (docs/DEVELOPMENT.md "Debug a Lua script"). It covers every LuaVm of the process, on whichever threads they run.
//
// A script that stops at a breakpoint blocks its own thread until the client continues it. The debugger only reads: a
// debugged run executes the same instructions, allocates the same Lua memory and saves the same bytes as any other.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace alamo::lua {

class DebugServer {
public:
    // Listens on 127.0.0.1:port (0 = any free port; port() names it). Null and *err when it cannot. One per process.
    static std::unique_ptr<DebugServer> listen(uint16_t port, std::string* err);
    // For a host's command line: listen() on the port the user typed and print the address. With `wait`, also returns
    // only once a client has attached and sent its breakpoints. Null after reporting why it could not.
    static std::unique_ptr<DebugServer> open(std::string_view port, bool wait);
    ~DebugServer();  // drops the client; a stopped script runs on

    uint16_t port() const;
    void wait_for_client();

private:
    struct Impl;
    explicit DebugServer(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace alamo::lua
