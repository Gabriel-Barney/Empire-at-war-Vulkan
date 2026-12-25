#include "alamo/rhi/loss_report.hpp"

#include <algorithm>
#include <cinttypes>
#include <cstdio>

namespace alamo::rhi {

namespace {
std::string hex(uint64_t v) {
    char b[24];
    std::snprintf(b, sizeof b, "0x%016" PRIX64, v);
    return b;
}

void add_passes(std::string& out, const BreadcrumbFrame& f) {
    out += "  frame " + std::to_string(f.frame) + ":";
    if (std::none_of(f.passes.begin(), f.passes.end(), [](const Breadcrumb& p) { return p.begun; })) {
        out += " not begun, " + std::to_string(f.passes.size()) + " passes recorded\n";
        return;
    }
    for (const Breadcrumb& p : f.passes) out += (&p == f.passes.data() ? " " : ", ") + p.pass + (p.ended ? "" : p.begun ? " [OPEN]" : " [not begun]");
    out += "\n";
}

void add_fault(std::string& out, const LossReport& r) {
    const DeviceFault& f = r.fault;
    out += "\nfault details (VK_EXT_device_fault): ";
    switch (f.status) {
        case DeviceFault::Status::Unsupported: out += "the extension was not available\n"; return;
        case DeviceFault::Status::Injected: out += "none, the loss was injected by a test\n"; return;
        case DeviceFault::Status::Failed: out += "the driver did not answer\n"; return;
        case DeviceFault::Status::Read: break;
    }
    out += (f.description.empty() ? "no description" : f.description) + "\n";
    for (const DeviceFault::Address& a : f.addresses)
        out += "  address " + hex(a.address) + " (precision " + hex(a.precision) + "): " + a.type + "\n";
    for (const DeviceFault::Vendor& v : f.vendors) out += "  vendor code " + hex(v.code) + ", data " + hex(v.data) + ": " + v.description + "\n";
    if (!f.vendor_binary.empty())
        out += "  vendor binary: " + (r.vendor_binary_file.empty() ? "not written" : r.vendor_binary_file) + "\n";
}
}  // namespace

OpenPass open_pass(const std::vector<BreadcrumbFrame>& frames) {
    for (const BreadcrumbFrame& f : frames)
        for (auto p = f.passes.rbegin(); p != f.passes.rend(); ++p)
            if (p->begun && !p->ended) return {&f, &*p};
    return {};
}

std::string format_loss_report(const LossReport& r) {
    std::string out;
    for (const auto& [name, value] : r.facts) out += name + ": " + value + "\n";

    const OpenPass open = open_pass(r.frames);
    out += "\nlast GPU pass begun and not ended: ";
    if (r.frames.empty()) out += "unknown, no breadcrumbs\n";
    else if (!open.pass) out += "none, every pass that began had ended\n";
    else out += open.pass->pass + " (frame " + std::to_string(open.frame->frame) + "), or the pass recorded right after it\n";
    if (open.pass) {
        const std::vector<std::string>& effects = open.pass->effects;
        out += "effects it drew with: ";
        if (effects.empty()) out += "none recorded";
        for (const std::string& e : effects) out += (&e == effects.data() ? "" : ", ") + e;
        out += "\n";
    }
    if (!r.frames.empty()) out += "GPU passes of the frames in flight, oldest first:\n";
    for (const BreadcrumbFrame& f : r.frames) add_passes(out, f);

    add_fault(out, r);

    out += "\nlast " + std::to_string(r.log.size()) + " log lines:\n";
    for (const std::string& l : r.log) out += "  " + l + "\n";
    return out;
}

}  // namespace alamo::rhi
