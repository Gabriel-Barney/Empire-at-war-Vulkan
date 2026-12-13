#include "menu_dialogs.hpp"

#include "alamo/core/ascii.hpp"
#include "alamo/ui/hud_components.hpp"

namespace alamo::ui {
using namespace menu_detail;

// #160: the benchmark screen. The rows come from the host when the dialog opens; the selection is kept between openings.
// A runnable row shows the last run's results (set_bench_results), one that cannot run shows its note.
void FrontEnd::Benchmark::fill_bench(FrontEnd& host, GuiDialog& d) {
    bench_rows_ = host.p_.bench_scenes ? host.p_.bench_scenes() : std::vector<BenchMenuEntry>{};
    d.set_text("IDC_STATIC_MEDIUM", host.gui_->port_text(U"Benchmark"));
    d.set_text("IDC_PORT_BENCH_LIST_TEXT", host.gui_->port_text(U"Scenes"));
    d.set_text("IDC_PORT_BENCH_RESULTS_TEXT", host.gui_->port_text(U"Results"));
    d.set_text("IDC_PORT_BENCH_RUN", host.gui_->port_text(U"Run"));
    std::vector<std::u32string> rows;
    for (const BenchMenuEntry& r : bench_rows_) rows.push_back(r.label);
    if (bench_selected_ < 0 || static_cast<size_t>(bench_selected_) >= bench_rows_.size()) bench_selected_ = bench_rows_.empty() ? -1 : 0;
    d.set_items("IDC_PORT_BENCH_LIST", std::move(rows), bench_selected_);
    show_bench_results(host, d);
}

void FrontEnd::Benchmark::show_bench_results(FrontEnd& host, GuiDialog& d) {
    const BenchMenuEntry* row =
        bench_selected_ >= 0 && static_cast<size_t>(bench_selected_) < bench_rows_.size() ? &bench_rows_[static_cast<size_t>(bench_selected_)] : nullptr;
    std::vector<std::u32string> items;
    if (row && !row->runnable) items = row->note;
    else if (!bench_results_.empty()) items = bench_results_;
    else items.push_back(host.gui_->port_text(U"Choose a scene and press Run. Escape stops a run."));
    d.set_items("IDC_PORT_BENCH_RESULTS", std::move(items), -1);
    d.enable("IDC_PORT_BENCH_RUN", row && row->runnable);
}

void FrontEnd::Benchmark::set_bench_results(FrontEnd& host, std::vector<std::u32string> lines) {
    bench_results_ = std::move(lines);
    if (host.gui_)
        if (GuiDialog* d = host.gui_->find(kPortBenchDialog)) show_bench_results(host, *d);
}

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
