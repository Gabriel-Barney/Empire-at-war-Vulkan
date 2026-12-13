#include "menu_dialogs.hpp"

#include "alamo/core/ascii.hpp"
#include "alamo/ui/hud_components.hpp"

namespace alamo::ui {
using namespace menu_detail;

bool FrontEnd::Benchmark::handles(std::string_view n) const {
    return ascii_iequals(n, kPortBenchDialog);
}

void FrontEnd::Benchmark::setup(FrontEnd& host, GuiDialog& d) {
    fill_bench(host, d);
}

void FrontEnd::Benchmark::event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) {
    if (e.kind == GuiEvent::Kind::Cancel) {
        host.go(kMain);
        return;
    }
    GuiDialog* d = host.gui_->find(e.dialog);
    if (!d) return;
    if (e.kind == GuiEvent::Kind::Clicked) {
        const std::string_view c = e.control;
        auto is = [&](std::string_view id) { return ascii_iequals(c, id); };
        const GuiControl* run = d->get("IDC_PORT_BENCH_RUN");
        if (is("IDC_CANCEL_BUTTON")) {
            host.go(kMain);
        } else if (is("IDC_PORT_BENCH_RUN") && run && run->enabled && bench_selected_ >= 0 &&
                   static_cast<size_t>(bench_selected_) < bench_rows_.size()) {
            MenuAction a = act(MenuAction::Kind::RunBenchmark);
            a.bench = bench_rows_[static_cast<size_t>(bench_selected_)].id;
            out.push_back(std::move(a));
        }
        return;
    }
    if (e.control == "IDC_PORT_BENCH_LIST" && e.kind == GuiEvent::Kind::SelectionChanged && e.value >= 0 &&
        static_cast<size_t>(e.value) < bench_rows_.size()) {
        bench_selected_ = e.value;
        show_bench_results(host, *d);
    }
}

}  // namespace alamo::ui
