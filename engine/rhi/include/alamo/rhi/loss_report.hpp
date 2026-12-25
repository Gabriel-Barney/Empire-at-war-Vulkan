// The report a lost GPU device leaves (#1962): what the GPU was doing, as far as the breadcrumbs, the driver's fault
// details and the caller's own facts tell. Plain data and one pure function; nothing here touches Vulkan.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace alamo::rhi {

struct Breadcrumb {
    std::string pass;
    bool begun = false, ended = false;  // reached by the GPU, with everything recorded before it finished
    std::vector<std::string> effects;   // what it drew with (Breadcrumbs::note_effect)
};
struct BreadcrumbFrame {
    uint64_t frame = 0;
    std::vector<Breadcrumb> passes;  // in recording order
};

// VK_EXT_device_fault: what the driver says after a loss.
struct DeviceFault {
    enum class Status : uint8_t { Unsupported, Injected, Failed, Read };
    struct Address {
        std::string type;
        uint64_t address = 0, precision = 0;
    };
    struct Vendor {
        std::string description;
        uint64_t code = 0, data = 0;
    };
    Status status = Status::Unsupported;  // Injected: a test's loss, so there is nothing to ask
    std::string description;
    std::vector<Address> addresses;
    std::vector<Vendor> vendors;
    std::vector<uint8_t> vendor_binary;  // for the vendor's tools; empty = none
};

struct LossReport {
    using Line = std::pair<std::string, std::string>;  // "<first>: <second>"
    std::vector<Line> facts;                            // the head of the report, in this order
    std::vector<BreadcrumbFrame> frames;                // the frames in flight, oldest first
    DeviceFault fault;
    std::string vendor_binary_file;  // where the caller wrote fault.vendor_binary
    std::vector<std::string> log;    // the last log lines, oldest first
};

// The pass the GPU stopped in: the last one begun and not ended, in the oldest frame that has one. Null: none is open.
struct OpenPass {
    const BreadcrumbFrame* frame = nullptr;
    const Breadcrumb* pass = nullptr;
};
OpenPass open_pass(const std::vector<BreadcrumbFrame>& frames);

std::string format_loss_report(const LossReport& r);

}  // namespace alamo::rhi
