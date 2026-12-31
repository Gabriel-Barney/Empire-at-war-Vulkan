// Native pixel operations for dev.cmd ab. Session policy and manifests live in tools/ab.py.
#include "ab_capture.hpp"
#include "ab_diff.hpp"
#include "alamo/core/host_fs.hpp"

#include <cstdio>
#include <exception>
#include <span>
#include <string>

int main(int argc, char** argv) {
    try {
        const auto args = alamo::host_args_utf8(argc, argv);
        if (args.size() >= 2) {
            const auto options = std::span<const std::string>(args).subspan(2);
            if (args[1] == "capture") return ab_capture(options);
            if (args[1] == "diff") return ab_diff(options);
            if (args[1] == "diff-batch") return ab_diff_batch(options);
            if (args[1] == "sheet") return ab_sheet(options);
        }
        std::fprintf(stderr, "usage: ab_tool capture --hwnd N|--rect x,y,w,h --out DIR [options]\n"
                             "       ab_tool diff RETAIL.png PORT.png [--out DIR] [options]\n"
                             "       ab_tool diff-batch [--manifest FILE]\n"
                             "       ab_tool sheet OUTPUT.png INPUT.png...\n");
        return 2;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "ab_tool: %s\n", error.what());
        return 1;
    }
}
