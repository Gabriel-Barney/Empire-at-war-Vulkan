// test_gui_screens: tests split from test_gui_screens.cpp.
#include "test_gui_screens_common.hpp"

namespace test_gui_screens_t {

// HUD_GAPS Â§2.2: Encyclopedia_Delay 750 ms (Long_Encyclopedia_Delay 4000 ms with IDC_DELAY_TOOLTIPS), fade in / out at
// Encyclopedia_Fade_Rate 4.0 / s, Encyclopedia_Min_Display_Time 1 s, anchored on the hint bone (not the cursor).
void test_encyclopedia_fade_anchor() {
    PanelEnv env;
    auto near = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
    // Delay.
    {
        EncyclopediaPanel enc;
        enc.init(env.table, env.atlas, env.fonts);
        enc.update(-1, 42, 0.0);
        enc.update(-1, 42, 0.74);
        CHECK(enc.stage() == EncyclopediaPanel::Stage::Hidden);
        enc.update(-1, 42, 0.75);
        CHECK(enc.stage() == EncyclopediaPanel::Stage::Shown && enc.shown_object() == 42 && near(enc.alpha(), 0.0f));
        TooltipConfig slow;
        slow.delay_tooltips = true;
        CHECK(slow.encyclopedia_wait() == 4.0 && TooltipConfig{}.encyclopedia_wait() == 0.75);
        EncyclopediaPanel e2;
        e2.init(env.table, env.atlas, env.fonts);
        e2.set_config(slow);
        e2.update(-1, 42, 0.0);
        e2.update(-1, 42, 3.99);
        CHECK(e2.stage() == EncyclopediaPanel::Stage::Hidden);
        e2.update(-1, 42, 4.0);
        CHECK(e2.stage() == EncyclopediaPanel::Stage::Shown);
        // The countdown restarts when the subject changes or is lost.
        e2.update(-1, 0, 4.1);
        e2.update(-1, 43, 4.2);
        e2.update(-1, 43, 8.1);
        CHECK(e2.shown_object() != 43);
        e2.update(-1, 43, 8.2);
        CHECK(e2.shown_object() == 43 && e2.stage() == EncyclopediaPanel::Stage::Shown);
    }
    // Fade in at 4 / s from the expiry instant, independent of the frame steps.
    {
        EncyclopediaPanel a, b;
        for (EncyclopediaPanel* p : {&a, &b}) {
            p->init(env.table, env.atlas, env.fonts);
            p->update(-1, 7, 0.0);
        }
        a.update(-1, 7, 0.8);
        CHECK(near(a.alpha(), 0.2f));
        a.update(-1, 7, 0.875);
        CHECK(near(a.alpha(), 0.5f));
        b.update(-1, 7, 0.875);  // one step over the expiry
        CHECK(near(b.alpha(), 0.5f));
        a.update(-1, 7, 1.0);
        CHECK(near(a.alpha(), 1.0f));
        a.update(-1, 7, 3.0);
        CHECK(near(a.alpha(), 1.0f));
    }
    // Minimum display time 1 s, then fade out at 4 / s and destroy.
    {
        EncyclopediaPanel a, b;
        for (EncyclopediaPanel* p : {&a, &b}) {
            p->init(env.table, env.atlas, env.fonts);
            p->update(-1, 7, 0.0);
            p->update(-1, 7, 0.9);  // shown at 0.75, alpha 0.6
        }
        CHECK(near(a.alpha(), 0.6f));
        a.update(-1, 0, 1.0);  // lost: still rising until 1.75
        CHECK(near(a.alpha(), 1.0f) && a.shown_object() == 7);
        a.update(-1, 0, 1.75);
        CHECK(near(a.alpha(), 1.0f) && a.stage() == EncyclopediaPanel::Stage::Shown);
        a.update(-1, 0, 1.875);
        CHECK(near(a.alpha(), 0.5f) && a.shown_object() == 7);
        a.update(-1, 0, 2.0);
        CHECK(a.stage() == EncyclopediaPanel::Stage::Hidden && a.alpha() == 0.0f && a.shown_object() == 0);
        b.update(-1, 0, 1.875);  // one step: up to the cap, hold, then down
        CHECK(near(b.alpha(), 0.5f));
        // Lost long after the minimum time: fades out at once.
        EncyclopediaPanel c;
        c.init(env.table, env.atlas, env.fonts);
        c.update(-1, 7, 0.0);
        c.update(-1, 7, 5.0);
        c.update(-1, 0, 5.0625);
        CHECK(near(c.alpha(), 0.75f));
        c.update(-1, 0, 5.25);
        CHECK(c.stage() == EncyclopediaPanel::Stage::Hidden);
    }
    // GameConstants Encyclopedia_Fade_Rate / Encyclopedia_Min_Display_Time.
    {
        const data::XmlDocument doc = data::XmlDocument::parse(
            std::string_view("<GameConstants><Encyclopedia_Delay>750</Encyclopedia_Delay><Long_Encyclopedia_Delay>4000</Long_Encyclopedia_Delay>"
                             "<Encyclopedia_Fade_Rate>2.0</Encyclopedia_Fade_Rate><Encyclopedia_Min_Display_Time>0.5</Encyclopedia_Min_Display_Time>"
                             "</GameConstants>"),
            "gc.xml");
        const TooltipConfig c = tooltip_config_from(doc.root());
        CHECK(near(c.encyclopedia_fade_rate, 2.0f) && std::fabs(c.encyclopedia_min_display - 0.5) < 1e-9 &&
              std::fabs(c.encyclopedia_wait() - 0.75) < 1e-9);
    }
    // Alpha scales every colour; anchor = hint bone (bottom-left corner), not the cursor.
    {
        EncyclopediaEntry e;
        e.header = U"X-wing";
        e.icon = "i_button_vader.tga";
        e.cost = U"350";
        const HudCanvas cv = HudCanvas::make(1024, 768);
        EncyclopediaPanel enc;
        enc.init(env.table, env.atlas, env.fonts);
        enc.update(-1, 9, 0.0);
        enc.update(-1, 9, 0.875);  // alpha 0.5
        HudDrawList dl;
        enc.build(dl, cv, e, {500, 400});
        CHECK(!dl.items(9, HudList::Alpha).empty() && dl.items(9, HudList::Alpha)[0].color.a == 128);  // 255 x 0.5
        enc.update(-1, 9, 2.0);  // alpha 1
        HudLayout layout;
        const auto good = static_cast<uint32_t>(env.table.find("good_hero_frame"));
        const auto evil = static_cast<uint32_t>(env.table.find("evil_hero_frame"));
        ShellBone hb;
        hb.name = "Text_galactic_help";
        hb.x = 65.0f;
        hb.y = 309.0f;
        layout.set_shell_bones(good, {hb});
        ShellBone ab = hb;
        ab.name = "text_adv_help";  // case-insensitive
        ab.x = 300.0f;
        ab.y = 100.0f;
        layout.set_shell_bones(evil, {ab});
        layout.set_shell_active(evil, false);  // advanced map closed
        layout.update(cv, env.table);
        const Vec2f g = layout.shell_offset(good);
        const Vec2f at = enc.hint_anchor(layout, cv);
        CHECK(near(at.x, 65.0f + g.x) && near(at.y, 309.0f + g.y));
        dl.clear();
        const Vec2f sz = enc.build(dl, cv, e, layout);
        CHECK(!dl.items(9, HudList::Alpha).empty());
        if (!dl.items(9, HudList::Alpha).empty()) {
            CHECK(dl.items(9, HudList::Alpha).size() >= 2);
            const HudQuad& frame = dl.items(9, HudList::Alpha)[0];
            const HudQuad& back = dl.items(9, HudList::Alpha)[1];  // over the larger faction frame (only its rim shows)
            CHECK(near(frame.max.x - frame.min.x, 262.0f + 2.0f * kTooltipFrameMargin) && frame.min.x < back.min.x && frame.max.y > back.max.y);
            std::printf("encyclopedia hint anchor (%.1f, %.1f), panel %.0f x %.0f\n", static_cast<double>(at.x),
                        static_cast<double>(at.y), static_cast<double>(sz.x), static_cast<double>(sz.y));
            CHECK(near(back.min.x, at.x) && near(back.min.y, at.y) && near(back.max.x - back.min.x, 262.0f) && back.color.a == 255);  // opaque: nothing of the world shows through
        }
        // #1780: an additive frame belongs behind the stats, with only a narrow alpha outline.
        ComponentTable glow = env.table;
        const auto doc = data::XmlDocument::parse(std::string_view(R"(<CommandBarComponents>
          <CommandBarComponent Name="encyclopedia_back"><Type>TextButton</Type><Size>340 14</Size>
            <Blank_Texture_Name>e_background.tga</Blank_Texture_Name>
            <Icon_Alternate_Texture_Name>i_tooltip_rebel_frame.tga</Icon_Alternate_Texture_Name>
            <Base_Layer>9</Base_Layer><Lower_Effect_Additive>True</Lower_Effect_Additive>
          </CommandBarComponent></CommandBarComponents>)"), "glow.xml");
        glow.parse(doc.root());
        EncyclopediaPanel card;
        card.init(glow, env.atlas, env.fonts);
        card.update(-1, 9, 0.0);
        card.update(-1, 9, 0.875);
        HudDrawList box;
        card.build(box, cv, e, layout);
        const auto& rim = box.items(8, HudList::Additive);
        const auto& body = box.items(9, HudList::Alpha);
        CHECK(rim.size() == 1 && body.size() >= 2);
        if (rim.size() == 1 && body.size() >= 2) {
            CHECK(near(rim[0].max.x - body[1].max.x, 4.0f) && rim[0].color.r == 17 && rim[0].color.a == 255);
            CHECK(near(body[0].max.x - body[1].max.x, 0.5f) && body[1].color.a == 128);
        }
        // #1841 (0x2eb890 [H]): the price ends Text_Offset further right; a unit without a population number starts at the left.
        ComponentTable price = env.table;
        const auto price_doc = data::XmlDocument::parse(std::string_view(R"(<CommandBarComponents>
          <CommandBarComponent Name="encyclopedia_back"><Type>TextButton</Type><Size>340 14</Size><Base_Layer>9</Base_Layer></CommandBarComponent>
          <CommandBarComponent Name="encyclopedia_cost_text"><Type>TextButton</Type><Text_Offset>82 0</Text_Offset>
            <Right_Justified>True</Right_Justified></CommandBarComponent></CommandBarComponents>)"), "price.xml");
        price.parse(price_doc.root());
        EncyclopediaPanel wide;
        wide.init(price, env.atlas, env.fonts);
        wide.update(-1, 9, 0.0);
        wide.update(-1, 9, 2.0);
        const auto text_span = [&](int32_t population) {
            EncyclopediaEntry of = e;
            of.population = population;
            HudDrawList out;
            wide.build(out, cv, of, layout);
            Vec2f span{1.0e9f, -1.0e9f};
            for (const HudQuad& q : out.items(9, HudList::Text)) span = {std::min(span.x, q.min.x - at.x), std::max(span.y, q.max.x - at.x)};
            return span;
        };
        const Vec2f bare = text_span(0);
        CHECK(bare.x > 55.0f && bare.x < 60.0f && bare.y > 330.0f && bare.y <= 336.0f);
        CHECK(std::fabs(text_span(3).x - 11.0f) < 5.0f);  // the population number
        // The cursor plays no part: the same frame twice is identical.
        HudDrawList dl2;
        enc.build(dl2, cv, e, layout);
        CHECK(dl2.digest() == dl.digest());
        // Advanced map open: its hint bone wins.
        layout.set_shell_active(evil, true);
        layout.update(cv, env.table);
        const Vec2f m = layout.shell_offset(evil);
        const Vec2f at2 = enc.hint_anchor(layout, cv);
        CHECK(near(at2.x, 300.0f + m.x) && near(at2.y, 100.0f + m.y));
        // No hint bone: [port] the galactic bone's base-canvas place.
        const Vec2f at3 = enc.hint_anchor(HudLayout{}, cv);
        CHECK(near(at3.x, -512.0f + 65.0f) && near(at3.y, -384.0f + 309.0f));
        // #727 Droid_Encyclopedia_Offset: with the Droid Log / a tech tree open the anchor moves by the offset.
        // ledger: verifies GameConstants.Droid_Encyclopedia_Offset
        TooltipConfig dc = enc.config();
        dc.droid_encyclopedia_offset = {24.0f, -179.0f};
        enc.set_config(dc);
        enc.set_holocron_open(true);
        const Vec2f at4 = enc.hint_anchor(HudLayout{}, cv);
        CHECK(near(at4.x, at3.x + 24.0f) && near(at4.y, at3.y - 179.0f));
        enc.set_holocron_open(false);
        CHECK(near(enc.hint_anchor(HudLayout{}, cv).x, at3.x));
    }
    // #1030 (0x308890 zoomed [H]): the close-up's pinned copy draws with no hover (the panel stays Hidden), at full alpha, in
    // the zoomed_back layer, its bottom-left at the planet_info anchor + zoomed_back Default_Offset (-132, 30).
    {
        EncyclopediaEntry e;
        e.header = U"Coruscant";
        e.description = U"This planet has a higher than average credit production rate.";
        const HudCanvas cv = HudCanvas::make(1024, 768);
        EncyclopediaPanel enc;
        enc.init(env.table, env.atlas, env.fonts);
        HudDrawList dl;
        const Vec2f anchor{300.0f, -150.0f};
        const Vec2f sz = enc.build_pinned(dl, cv, e, anchor);
        CHECK(enc.stage() == EncyclopediaPanel::Stage::Hidden && sz.x > 0.0f);
        CHECK(dl.items(9, HudList::Alpha).empty() && !dl.items(4, HudList::Alpha).empty());
        bool placed = false;
        for (const HudQuad& q : dl.items(4, HudList::Alpha))  // the 262-wide back (the frame art is not in this atlas)
            if (near(q.max.x - q.min.x, 262.0f))
                placed = near(q.min.x, anchor.x - 132.0f) && near(q.min.y, anchor.y + 30.0f) && q.color.a == 255;
        CHECK(placed);
        // The hover pop-up's state is not touched: a hover still counts down from scratch.
        enc.update(-1, 9, 0.0);
        CHECK(enc.stage() == EncyclopediaPanel::Stage::Hidden);
    }
    // #1030 (0x2eb890 / 0x2ec0b0 [H]): a planet's pop-up - the header number green (Additional_Population_Capacity), the
    // pip rows under the description at scale 1.5 from the left, the first `filled` in the owner colour, the rest at half
    // its RGB; no pip rows -> the panel is shorter by e_line2 and the rows.
    {
        env.atlas.add({"i_bar_icons_space.tga", 0, 0, 14, 14, true});
        env.atlas.add({"i_bar_icons_land.tga", 0, 0, 14, 12, true});
        EncyclopediaEntry e;
        e.header = U"Coruscant";
        e.icon = "i_button_vader.tga";
        e.population = 5;
        e.population_gain = true;
        e.description = U"This planet has a higher than average credit production rate.";
        const Rgba8 blue{40, 80, 200, 255};
        e.pip_color = blue;
        e.pip_rows = {{"i_bar_icons_space.tga", 2, 5}, {"i_bar_icons_land.tga", 0, 8}};
        const HudCanvas cv = HudCanvas::make(1024, 768);
        EncyclopediaPanel enc;
        enc.init(env.table, env.atlas, env.fonts);
        HudDrawList dl;
        const Vec2f anchor{300.0f, -150.0f};
        const Vec2f sz = enc.build_pinned(dl, cv, e, anchor);
        std::vector<HudQuad> space, land;
        for (const HudQuad& q : dl.items(4, HudList::Alpha)) {
            if (near(q.max.x - q.min.x, 21.0f) && near(q.max.y - q.min.y, 21.0f)) space.push_back(q);
            if (near(q.max.x - q.min.x, 21.0f) && near(q.max.y - q.min.y, 18.0f)) land.push_back(q);
        }
        CHECK(space.size() == 5 && land.size() == 8);
        if (space.size() == 5 && land.size() == 8) {
            const float left = anchor.x - 132.0f;
            CHECK(near(space[0].min.x, left + 5.0f) && near(space[1].min.x, space[0].max.x));  // contiguous from the left pad
            CHECK(space[0].color == blue && space[1].color == blue && space[2].color == (Rgba8{20, 40, 100, 255}));
            CHECK(land[0].color == (Rgba8{20, 40, 100, 255}) && near(land[0].max.y, space[0].min.y));  // land under space
        }
        bool green = false;
        for (const HudQuad& q : dl.items(4, HudList::Text)) green = green || q.color == (Rgba8{0, 255, 0, 255});
        CHECK(green);
        EncyclopediaEntry bare = e;
        bare.pip_rows.clear();
        HudDrawList dl2;
        const Vec2f sz2 = enc.build_pinned(dl2, cv, bare, anchor);
        CHECK(near(sz.y - sz2.y, 13.0f + 21.0f + 18.0f));  // e_line2 + the two rows
        // #724 (0x2e2910 [H]): a row with its own colour (the corrupted planet's subtitle) draws its text in it.
        EncyclopediaEntry sub = bare;
        EncyclopediaRow r;
        r.center = U"Piracy";
        r.color = Rgba8{200, 40, 220, 255};
        sub.rows.insert(sub.rows.begin(), r);
        HudDrawList dl3;
        enc.build_pinned(dl3, cv, sub, anchor);
        bool tinted = false;
        for (const HudQuad& q : dl3.items(4, HudList::Text)) tinted = tinted || q.color == (Rgba8{200, 40, 220, 255});
        CHECK(tinted);
        // #724 (0x2ed780 [H content, M layout]): the corruption requirements block - the header and backdrop textures,
        // the money icon at Left_Edge, the next item one Spacing further, the Complete arrow on a met row and the
        // Incomplete one (choice icon grey) on the other, the unmet text red. The fields hold Corruption_Encyclopedia_Header,
        // Corruption_Encyclopedia_Backdrop, Corruption_Encyclopedia_Complete, Corruption_Encyclopedia_Incomplete,
        // Corruption_Encyclopedia_Left_Edge and Corruption_Encyclopedia_Spacing (FoC's values).
        // ledger: verifies GameConstants.Corruption_Encyclopedia_Header
        // ledger: verifies GameConstants.Corruption_Encyclopedia_Backdrop
        // ledger: verifies GameConstants.Corruption_Encyclopedia_Complete
        // ledger: verifies GameConstants.Corruption_Encyclopedia_Incomplete
        // ledger: verifies GameConstants.Corruption_Encyclopedia_Left_Edge
        // ledger: verifies GameConstants.Corruption_Encyclopedia_Spacing
        env.atlas.add({"i_corruption_encyclopedia_header.tga", 0, 0, 200, 10, true});
        env.atlas.add({"i_corruption_encyclopedia_backdrop.tga", 0, 0, 250, 30, true});
        env.atlas.add({"i_encyclopedia_money.tga", 0, 0, 11, 11, true});
        env.atlas.add({"i_encyclopedia_arrow.tga", 0, 0, 9, 9, true});
        env.atlas.add({"i_encyclopedia_arrow_red.tga", 0, 0, 7, 7, true});
        env.atlas.add({"i_req_piracy.tga", 0, 0, 13, 13, true});
        EncyclopediaEntry q;
        q.header = U"Corruption";
        q.req_header = "i_corruption_encyclopedia_header.tga";
        q.req_backdrop = "i_corruption_encyclopedia_backdrop.tga";
        q.req_complete = "i_encyclopedia_arrow.tga";
        q.req_incomplete = "i_encyclopedia_arrow_red.tga";
        q.req_title = U"Requirements";
        q.req_footer = U"Click for more info";
        EncyclopediaEntry::ReqRow met_row;
        met_row.icon = "i_button_vader.tga";
        met_row.complete = true;
        met_row.items = {{"i_encyclopedia_money.tga", U"100", true, false}, {"i_req_piracy.tga", U"1/1", true, true}};
        EncyclopediaEntry::ReqRow open_row = met_row;
        open_row.complete = false;
        open_row.items[1] = {"i_req_piracy.tga", U"0/1", false, true};
        q.req_rows = {met_row, open_row};
        HudDrawList dl4;
        const Vec2f qs = enc.build_pinned(dl4, cv, q, anchor);
        const float left = anchor.x - 132.0f;  // the panel's left edge (as the pip rows above)
        int headers = 0, backdrops = 0, complete = 0, incomplete = 0, grey_req = 0;
        float money_x = 0.0f, req_x = 0.0f;
        for (const HudQuad& h : dl4.items(4, HudList::Alpha)) {
            const float w = h.max.x - h.min.x, hgt = h.max.y - h.min.y, cx = 0.5f * (h.min.x + h.max.x);
            headers += near(w, 200.0f) && near(hgt, 10.0f) ? 1 : 0;
            backdrops += near(w, 250.0f) && near(hgt, 30.0f) ? 1 : 0;
            complete += near(w, 9.0f) && near(cx, left + 64.0f) ? 1 : 0;
            incomplete += near(w, 7.0f) && near(cx, left + 64.0f) ? 1 : 0;
            if (near(w, 11.0f)) money_x = cx;
            if (near(w, 13.0f)) {
                req_x = cx;
                grey_req += h.color == (Rgba8{148, 148, 148, 255}) ? 1 : 0;
            }
        }
        CHECK(headers == 1 && backdrops == 2 && complete == 1 && incomplete == 1 && grey_req == 1);
        CHECK(near(money_x, left + 101.0f) && near(req_x, left + 151.0f));
        bool red = false;
        for (const HudQuad& h : dl4.items(4, HudList::Text)) red = red || h.color == (Rgba8{255, 0, 0, 255});
        CHECK(red && qs.y > 2.0f * 30.0f + 10.0f);
    }
}

void test_panels() {
    PanelEnv env;
    // Encyclopedia: hidden until Encyclopedia_Delay (0.75 s), then shown; subject change restarts (fade / anchor details:
    // test_encyclopedia_fade_anchor).
    EncyclopediaPanel enc;
    enc.init(env.table, env.atlas, env.fonts);
    enc.update(5, 0, 1.0);
    CHECK(enc.stage() == EncyclopediaPanel::Stage::Hidden);
    enc.update(5, 0, 1.76);
    CHECK(enc.stage() == EncyclopediaPanel::Stage::Shown && enc.shown_component() == 5);
    enc.update(-1, 77, 1.9);
    CHECK(enc.object() == 77 && enc.shown_component() == 5);  // the old pop-up stays / fades out, 77's countdown runs
    enc.update(-1, 77, 2.64);
    CHECK(enc.shown_component() == 5);  // min display until 2.75
    enc.update(-1, 0, 5.1);
    enc.update(-1, 0, 9.0);
    CHECK(enc.stage() == EncyclopediaPanel::Stage::Hidden);
    EncyclopediaEntry e;
    e.header = U"Darth Vader";
    e.icon = "i_button_vader.tga";
    e.cost = U"2500";
    e.rows = {{U"Health", U"3000", {}}, {U"Shields", U"0", {}}, {{}, {}, U"Hero"}};
    e.description = U"Dark Lord of the Sith. Force Crush, Force Push and Saber Throw make him deadly against infantry.";
    const HudCanvas cv = HudCanvas::make(1024, 768);
    HudDrawList dl;
    enc.update(3, 0, 10.0);
    CHECK(enc.build(dl, cv, e, {500, 400}).x == 0.0f && dl.total() == 0);  // hidden
    enc.update(3, 0, 10.8);
    const Vec2f s1 = enc.build(dl, cv, e, {500, 400});
    const size_t items1 = dl.total();
    CHECK(s1.x == 262.0f && s1.y > 3 * 14.0f && dl.items(9, HudList::Alpha).size() >= 3 && dl.items(9, HudList::Text).size() > 10);
    dl.clear();
    enc.update(3, 0, 14.5);
    const Vec2f s2 = enc.build(dl, cv, e, {1000, 10});  // near the top-right corner: kept inside the canvas
    CHECK(s2.y == s1.y && dl.total() == items1);
    for (const HudQuad& q : dl.items(9, HudList::Alpha)) CHECK(q.max.x <= 512.0f + 1e-3f && q.max.y <= 384.0f + 1e-3f);
    dl.clear();
    enc.build(dl, cv, e, {500, 400}, std::nullopt, 0, true);  // zoomed variant on layer 4
    CHECK(!dl.items(4, HudList::Alpha).empty() && dl.items(9, HudList::Alpha).empty());
    // #471: a fleet summary - the tinted stack art, a badge line and the unit grid (six per row, a stealth overlay, "x%d").
    {
        EncyclopediaEntry fs;
        fs.header = U"Imperial Fleet";
        fs.population = 8;
        fs.icon = "i_button_vader.tga";
        fs.icon_tint = Rgba8{200, 10, 10, 255};
        HudDrawList d0, d1;
        enc.update(3, 0, 20.0);
        enc.update(3, 0, 21.0);
        const Vec2f plain = enc.build(d0, cv, fs, {500, 400});
        bool tinted = false;
        for (const HudQuad& q : d0.items(9, HudList::Alpha))
            if (q.color.r == 200 && q.color.g == 10) tinted = true;
        CHECK(tinted);
        fs.badges = U"Raid Fleet, Stealth Fleet";
        for (int i = 0; i < 7; ++i) fs.cells.push_back({"i_button_vader.tga", i == 0 ? U"x3" : U"", i == 1});
        const Vec2f grid = enc.build(d1, cv, fs, {500, 400});
        CHECK(grid.x == plain.x && grid.y > plain.y + 2 * 32.0f);  // two rows of cells and the badge line
        CHECK(d1.items(9, HudList::Alpha).size() == d0.items(9, HudList::Alpha).size() + 7 + 1);  // 7 cells + 1 stealth overlay
        CHECK(d1.items(9, HudList::Text).size() > d0.items(9, HudList::Text).size() + 2);       // the badges and "x3"
        // #1600: a known fleet shows its representative in full colour above the stack.
        fs.representative_icon = "i_button_vader.tga";
        HudDrawList visible;
        const Vec2f fleet = enc.build(visible, cv, fs, {500, 400});
        CHECK(fleet.x == grid.x && fleet.y == grid.y + 4.0f);  // two 36-unit rows, no trailing gap
        const auto& quads = visible.items(9, HudList::Alpha);
        CHECK(quads.size() == d1.items(9, HudList::Alpha).size() + 1);
        bool overlay = false;
        for (size_t i = 1; i < quads.size(); ++i)
            if (quads[i - 1].color.r == 200 && quads[i - 1].color.g == 10) {
                CHECK(quads[i].color.r == 255 && quads[i].color.g == 255);
                CHECK(quads[i].max.y + quads[i].min.y > quads[i - 1].max.y + quads[i - 1].min.y);
                overlay = true;
            }
        CHECK(overlay);
    }

    // QA U4 (HUD_GAPS Â§2.1): a long "Good against" value wraps in its own column, right of its label, and every glyph stays
    // inside the box; a long name wraps left of the cost; the box grows with the lines. Also pseudo-localised (+40 %).
    {
        const HudCanvas wcv = HudCanvas::make(1024, 768);
        EncyclopediaPanel wenc;
        wenc.init(env.table, env.atlas, env.fonts);
        wenc.update(-1, 9, 0.0);
        wenc.update(-1, 9, 2.0);
        const std::u32string name = U"The Accuser - Captain Piett of the Imperial Fleet and Other Very Long Titles";
        const std::u32string value = U"Corellian Corvette, Corellian Gunship, Interceptor IV Frigate, Carrack Cruiser, Marauder Missile Cruiser";
        const std::u32string word(120, U'W');  // a lone word wider than the box
        EncyclopediaEntry shrt, lng;
        shrt.header = U"X";
        shrt.cost = U"5000";
        EncyclopediaRow r;
        r.left = U"Good against";
        r.right = U"X-wing";
        shrt.rows.push_back(r);
        lng = shrt;
        lng.header = name;
        lng.rows[0].right = value;
        EncyclopediaRow c;
        c.center = word;
        lng.rows.push_back(c);
        const Vec2f at{-200.0f, 200.0f};
        HudDrawList ds, wdl;
        const Vec2f one_line = wenc.build(ds, wcv, shrt, {0.0f, 0.0f}, at);
        const Vec2f big = wenc.build(wdl, wcv, lng, {0.0f, 0.0f}, at);
        CHECK(std::fabs(big.x - one_line.x) < 1e-4f && big.y > one_line.y + 14.0f);
        const float left = at.x, right = at.x + big.x;
        float label_right = -1e9f, value_left = 1e9f;
        const std::span<const HudQuad> text = wdl.items(9, HudList::Text);
        CHECK(!text.empty());
        for (const HudQuad& q : text) {
            CHECK(q.min.x >= left && q.max.x <= right);
            CHECK(q.max.y <= at.y && q.min.y >= at.y - big.y);
        }
        // The label's row: the glyphs left of the box centre sit clear of the value's, so the label stays readable.
        HudDrawList label_only;
        EncyclopediaEntry lb = lng;
        lb.rows[0].right.clear();
        lb.rows.pop_back();
        wenc.build(label_only, wcv, lb, {0.0f, 0.0f}, at);
        HudDrawList with_label;
        EncyclopediaEntry wl = lng;
        wl.rows.pop_back();
        wenc.build(with_label, wcv, wl, {0.0f, 0.0f}, at);
        const size_t header_glyphs = label_only.items(9, HudList::Text).size();
        const std::span<const HudQuad> lt = label_only.items(9, HudList::Text);
        size_t label_n = 0;
        for (char32_t ch : r.left)
            if (ch != U' ') ++label_n;
        CHECK(header_glyphs >= label_n);
        for (size_t i = header_glyphs - label_n; i < header_glyphs; ++i) label_right = std::max(label_right, lt[i].max.x);
        const std::span<const HudQuad> wt = with_label.items(9, HudList::Text);
        for (size_t i = header_glyphs; i < wt.size(); ++i) value_left = std::min(value_left, wt[i].min.x);
        CHECK(wt.size() > header_glyphs && label_right < value_left);
    }

    // t40 (HUD_GAPS sec. 2.2, captures C3_*tooltip*): class + ability icons + Strong / Weak rows. The name and class start at
    // Encyclopedia_Name_Offset, the frames sit flush on the panel's two sides, the box grows by them, the text stays inside.
    {
        const HudCanvas ucv = HudCanvas::make(1024, 768);
        EncyclopediaPanel uenc;
        uenc.init(env.table, env.atlas, env.fonts);
        uenc.update(-1, 9, 0.0);
        uenc.update(-1, 9, 2.0);
        EncyclopediaEntry plain;
        plain.header = U"The Accuser";
        plain.icon = "i_button_vader.tga";
        plain.unit_class = U"Class: Fleet Commander";
        plain.description = U"Imperial fleet commander.\nCommands enhanced\nStar Destroyer.";  // short lines: the test font's boxes are wide
        EncyclopediaEntry full = plain;
        full.population = 4;
        full.abilities = {"i_button_vader.tga", "i_button_vader.tga"};
        full.strong_label = U"Strong Against : ";
        full.weak_label = U"Weak Against :";
        full.strong = {"i_button_vader.tga", "i_button_vader.tga", "i_button_vader.tga", "i_button_vader.tga"};  // 3 cells
        full.weak = {"i_button_vader.tga"};
        const Vec2f at{-200.0f, 200.0f};
        HudDrawList pdl, fdl;
        const Vec2f ps = uenc.build(pdl, ucv, plain, {0.0f, 0.0f}, at);
        const Vec2f fs = uenc.build(fdl, ucv, full, {0.0f, 0.0f}, at);
        CHECK(ps.x == 262.0f && fs.x == 262.0f && fs.y >= ps.y + 43.0f && ps.y >= 47.0f);
        CHECK(pdl.items(9, HudList::Alpha).size() + 6 == fdl.items(9, HudList::Alpha).size());  // 2 abilities + 3 + 1 cells
        const std::span<const HudQuad> ft = fdl.items(9, HudList::Text);
        CHECK(!ft.empty());
        for (const HudQuad& q : ft) CHECK(q.min.x >= at.x && q.max.x <= at.x + fs.x && q.max.y <= at.y && q.min.y >= at.y - fs.y);
        float name_left = 1e9f;
        for (const HudQuad& q : pdl.items(9, HudList::Text)) name_left = std::min(name_left, q.min.x);
        CHECK(name_left >= at.x + 5.0f);  // the description starts at the padding
        const std::span<const HudQuad> fa = fdl.items(9, HudList::Alpha);
        float cell_right = -1e9f, cell_bottom = 1e9f;
        for (size_t i = fa.size() - 4; i < fa.size(); ++i) cell_bottom = std::min(cell_bottom, fa[i].min.y);
        for (size_t i = fa.size() - 4; i < fa.size() - 1; ++i) cell_right = std::max(cell_right, fa[i].max.x);
        CHECK(cell_bottom >= at.y - fs.y);
        CHECK(cell_right <= at.x + 129.0f + 1e-3f);  // the strong row's third cell ends with its frame
    }

    // FIXPASS_GALACTIC Â§2.4 / capture C3 (FoC 1.121, Clusters GC): rank ascending, ties by CRC-32 of the upper-case bar type
    // name, unsigned; ranking <= 0 compares equal (gathering order kept). Slot 00 = first entry = rightmost.
    {
        CHECK(hero_tie_key("Boba_Fett") == 0x31FC4F9Au && hero_tie_key("General_Veers") == 0x4B2003E7u &&
              hero_tie_key("Grand_Moff_Tarkin") == 0x8B291F16u && hero_tie_key("Accuser_Star_Destroyer") == 0x9E58A04Bu);
        CHECK(hero_tie_key("boba_fett") == hero_tie_key("BOBA_FETT"));
        struct Hero {
            const char* name;
            int32_t rank;
        };
        auto sorted = [](std::initializer_list<Hero> in) {
            std::vector<HeroEntry> v;
            for (const Hero& h : in) {
                HeroEntry e;
                e.type_name = h.name;
                e.ranking = h.rank;
                v.push_back(std::move(e));
            }
            sort_hero_entries(v);
            std::string out;
            for (const HeroEntry& e : v) out += e.type_name + " ";
            return out;
        };
        // The three bars seen in the captures, gathered in a scrambled order.
        CHECK(sorted({{"Grand_Moff_Tarkin", 3}, {"General_Veers", 3}, {"Emperor_Palpatine", 1}, {"Accuser_Star_Destroyer", 3}, {"Boba_Fett", 3}}) ==
              "Emperor_Palpatine Boba_Fett General_Veers Grand_Moff_Tarkin Accuser_Star_Destroyer ");
        CHECK(sorted({{"Droid_R2D2", 5}, {"Sundered_Heart", 3}, {"Millennium_Falcon", 2}, {"Obi_Wan_Kenobi", 2}, {"Mon_Mothma", 1}, {"Rogue_Squadron_Space", 0}}) ==
              "Mon_Mothma Obi_Wan_Kenobi Millennium_Falcon Sundered_Heart Droid_R2D2 Rogue_Squadron_Space ");
        CHECK(sorted({{"IG-2000", 3}, {"Silri", 3}, {"HoundsTooth", 3}, {"Urai_Fen", 2}, {"The_Peacebringer", 1}}) ==
              "The_Peacebringer Urai_Fen HoundsTooth Silri IG-2000 ");
        std::vector<HeroEntry> z(3);
        z[0].object = 1;
        z[1].object = 2;
        z[1].ranking = 1;
        z[2].object = 3;
        sort_hero_entries(z);
        CHECK(z[0].object == 1 && z[1].object == 2 && z[2].object == 3);  // ranking 0 -> unchanged
    }
    // Hero roster: two heroes on the good frame; click -> HeroSelect; bar hidden while respawning.
    HeroPanel heroes;
    CHECK(heroes.init(env.table, env.atlas, env.fonts));
    heroes.resize(1024, 768);
    CHECK(heroes.shells().size() == 2 && heroes.shells()[0] == env.table.find("good_hero_frame"));
    HeroEntry hs[2];
    hs[0].object = 4001;
    hs[0].icon = "i_button_vader.tga";
    hs[0].health = 0.5f;
    hs[0].planet = 7001;
    hs[1].object = 4002;
    hs[1].icon = "i_button_vader.tga";
    hs[1].health = 0.0f;
    hs[1].respawn = 0.3f;
    hs[1].selected = true;
    hs[1].planet = 7002;
    hs[1].container = 5002;
    HeroPanelFrame hf;
    hf.open = true;
    hf.good = true;
    hf.heroes = hs;
    heroes.build(hf);
    CHECK(heroes.open() && heroes.active_shell() == env.table.find("good_hero_frame") && heroes.hit_boxes().size() == 2 &&
          heroes.slots().size() == 4);
    std::vector<HudAction> acts;
    // FIXPASS_GALACTIC Â§2.2 galactic: left -> HeroFocusPlanet {hero, {planet}}; double -> + HeroZoomPlanet; right: nothing.
    env.click(heroes, "hero_slot_good01", acts, Button::Left, 1.0);
    CHECK(acts.size() == 1 && acts[0].kind() == HudAction::Kind::HeroFocusPlanet &&
          acts[0].as<hud_act::HeroFocusPlanet>()->hero == 4002 && acts[0].as<hud_act::HeroFocusPlanet>()->planet == 7002);
    acts.clear();
    env.click(heroes, "hero_slot_good01", acts, Button::Left, 1.3);
    CHECK(acts.size() == 2 && acts[0].kind() == HudAction::Kind::HeroFocusPlanet &&
          acts[1].kind() == HudAction::Kind::HeroZoomPlanet && acts[1].as<hud_act::HeroZoomPlanet>()->planet == 7002);
    acts.clear();
    env.click(heroes, "hero_slot_good01", acts, Button::Left, 1.5);  // third click: a new single
    CHECK(acts.size() == 1 && acts[0].kind() == HudAction::Kind::HeroFocusPlanet);
    acts.clear();
    env.click(heroes, "hero_slot_good00", acts, Button::Left, 3.0);
    env.click(heroes, "hero_slot_good00", acts, Button::Left, 3.7);  // too slow: two singles
    CHECK(acts.size() == 2 && acts[0].kind() == HudAction::Kind::HeroFocusPlanet && acts[1].kind() == HudAction::Kind::HeroFocusPlanet &&
          acts[1].as<hud_act::HeroFocusPlanet>()->hero == 4001);
    acts.clear();
    env.click(heroes, "hero_slot_good00", acts, Button::Right, 5.0);
    CHECK(acts.empty());
    hs[0].planet = commands::kNoObject;  // hyperspace
    hs[1].object = 0;                    // building / respawning
    heroes.build(hf);
    env.click(heroes, "hero_slot_good00", acts, Button::Left, 7.0);
    env.click(heroes, "hero_slot_good01", acts, Button::Left, 9.0);
    CHECK(acts.empty());
    // Â§2.3 tactical: left -> HeroSelect; double -> + HeroSelectGroup {container} / {} (by type).
    hs[0].planet = 7001;
    hs[1].object = 4002;
    hf.tactical = true;
    heroes.build(hf);
    env.click(heroes, "hero_slot_good01", acts, Button::Left, 11.0);
    CHECK(acts.size() == 1 && acts[0].kind() == HudAction::Kind::HeroSelect && acts[0].as<hud_act::HeroSelect>()->hero == 4002);
    acts.clear();
    env.click(heroes, "hero_slot_good01", acts, Button::Left, 11.2);
    CHECK(acts.size() == 2 && acts[1].kind() == HudAction::Kind::HeroSelectGroup &&
          acts[1].as<hud_act::HeroSelectGroup>()->hero == 4002 && acts[1].as<hud_act::HeroSelectGroup>()->container == 5002);
    acts.clear();
    env.click(heroes, "hero_slot_good00", acts, Button::Left, 13.0);
    env.click(heroes, "hero_slot_good00", acts, Button::Left, 13.2);
    CHECK(acts.size() == 3 && acts[2].kind() == HudAction::Kind::HeroSelectGroup &&
          acts[2].as<hud_act::HeroSelectGroup>()->hero == 4001 && acts[2].as<hud_act::HeroSelectGroup>()->container == 0);
    acts.clear();
    // Hover: the good slot's hero for the encyclopedia.
    {
        RoutedInput ri;
        ri.hover_component = env.table.find("hero_slot_good00");
        heroes.update_input(ri, false, false, 14.0, &acts);
        CHECK(heroes.hover_component() == ri.hover_component && heroes.hover_hero() == 4001 && acts.empty());
    }
    hf.tactical = false;
    hf.good = false;
    heroes.build(hf);
    CHECK(heroes.active_shell() == env.table.find("evil_hero_frame") && heroes.hit_boxes().size() == 1);  // only evil00 exists
    env.click(heroes, "hero_slot_evil00", acts, Button::Left, 20.0);
    env.click(heroes, "hero_slot_evil00", acts, Button::Left, 20.1);
    // #2282: the frame's width follows the count, and the glow lies behind the portrait it belongs to.
    CHECK(heroes.frame_alt() == 1);
    {
        const auto additive = [&] {
            std::vector<std::pair<uint32_t, HudQuad>> out;
            for (uint32_t layer = 0; layer < kHudLayers; ++layer)
                for (const HudQuad& q : heroes.draw_list().items(layer, HudList::Additive)) out.emplace_back(layer, q);
            return out;
        };
        HudQuad ring;
        ring.min = {-30.0f, -30.0f};
        ring.max = {30.0f, 30.0f};
        hf.glow = {&ring, 1};
        heroes.build(hf);
        CHECK(additive().empty());
        hs[0].glow = true;
        heroes.build(hf);
        const auto glow = additive();
        const auto slot = static_cast<uint32_t>(env.table.find("hero_slot_evil00"));
        const ComponentPlacement& p = heroes.layout().placement(slot);
        CHECK(glow.size() == 1 && glow[0].first + 1 == layer_of(env.table[slot], p) && glow[0].second.min.x == p.center.x - 30.0f &&
              glow[0].second.max.y == p.center.y + 30.0f);
        hf.heroes = std::span(hs, 1);
        heroes.build(hf);
        CHECK(heroes.frame_alt() == 0);
        const std::vector<HeroEntry> many(9);
        hf.heroes = many;
        heroes.build(hf);
        CHECK(heroes.frame_alt() == 5);
        hs[0].glow = false;
        hf.heroes = hs;
        hf.glow = {};
        heroes.build(hf);
    }
    CHECK(acts.empty() && heroes.hover_hero() == 0);  // Â§2.1: enemy slots have no callbacks
    hf.open = false;
    heroes.build(hf);
    CHECK(!heroes.open() && heroes.hit_boxes().empty() && heroes.draw_list().total() == 0 && heroes.hit_test(512, 384) == -1);

    // Black market: item click -> BlackMarketBuy{item, planet}; disabled item -> nothing; close / right click -> PanelClose.
    BlackMarketPanel bm;
    CHECK(bm.init(env.table, env.atlas, env.fonts));
    bm.resize(1920, 1080);
    const BlackMarketItem items[2] = {{301, "i_button_vader.tga", U"Ion cannon upgrade", U"Hits harder.", 1200, true, "i_button_e_tech_upgrade_"},
                                      {302, "i_button_vader.tga", U"Shield booster", U"", 900, false, ""}};
    BlackMarketFrame bf;
    bf.open = true;
    bf.planet = 555;
    bf.title = U"Black Market";
    bf.items = items;
    bm.build(bf);
    // the item's Tech_Level_Icon_Name prefix picks the market_tech_level alternate (i_button_e_ = index 1);
    // no prefix, no tech icon.
    int32_t tech_alt0 = -1, tech_slots = 0;
    for (const PanelSlot& s : bm.slots())
        if (s.component >= 0 && s.component == env.table.find("market_tech_level00")) {
            tech_alt0 = s.alt;
            ++tech_slots;
        }
    CHECK(tech_alt0 == 1 && tech_slots == 1);
    acts.clear();
    env.click(bm, "market_01", acts);  // disabled: swallowed
    env.click(bm, "market_00", acts);
    CHECK(acts.size() == 1 && acts[0].kind() == HudAction::Kind::BlackMarketBuy &&
          acts[0].as<hud_act::BlackMarketBuy>()->item == 301 && acts[0].as<hud_act::BlackMarketBuy>()->row == 0 &&
          acts[0].as<hud_act::BlackMarketBuy>()->planet == 555);
    acts.clear();
    // #318 (0x1403c6680 / 0x1403e5aa0): market_title01..03 hold the planet name, TEXT_TECH and TEXT_BLACK_MARKET_SLOTS,
    // not the hovered item; prices read "$ %d", grey (c0c0c0) with the name when unaffordable, and a bought item's price
    // slot shows TEXT_BLACK_MARKET_PURCHASED in red.
    BlackMarketItem items2[3] = {items[0], items[1], items[1]};
    items2[2].purchased = true;
    bf.items = items2;
    bf.subtitle = U"Ryloth";
    bf.tech_label = U"Tech";
    bf.slots_label = U"Slots";
    bf.purchased_label = U"Purchased";
    bm.build(bf);
    auto text_of = [&](const char* name) -> const PanelSlot* {
        for (const PanelSlot& s : bm.slots())
            if (s.component >= 0 && s.component == env.table.find(name)) return &s;
        return nullptr;
    };
    const PanelSlot* t1 = text_of("market_title01");
    const PanelSlot* t2 = text_of("market_title02");
    const PanelSlot* t3 = text_of("market_title03");
    CHECK(t1 && t1->text == U"Ryloth" && t2 && t2->text == U"Tech" && t3 && t3->text == U"Slots");
    const PanelSlot* p0 = text_of("market_title05");
    const PanelSlot* n1 = text_of("market_title06");
    const PanelSlot* p1 = text_of("market_title07");
    const PanelSlot* p2 = text_of("market_title09");
    CHECK(p0 && p0->text == U"$ 1200" && p0->text_color_set && p0->text_color.r == 255);
    CHECK(n1 && n1->text_color_set && n1->text_color.r == 0xc0 && p1 && p1->text == U"$ 900" && p1->text_color.g == 0xc0);
    CHECK(p2 && p2->text == U"Purchased" && p2->text_color.r == 0xff && p2->text_color.g == 0x10);
    bf.items = items;
    env.click(bm, "market_close", acts);
    env.click(bm, "market_00", acts, Button::Right);
    CHECK(acts.size() == 2 && acts[0].kind() == HudAction::Kind::PanelClose &&
          acts[0].as<hud_act::PanelClose>()->shell == "market_frame" && acts[1].kind() == HudAction::Kind::PanelClose);
    // Sabotage and corruption.
    SabotagePanel sab;
    CHECK(sab.init(env.table, env.atlas, env.fonts));
    const SabotageTarget tg[2] = {{8001, "i_button_vader.tga", U"Barracks", 300, true}, {8002, "i_button_vader.tga", U"Turbolaser", 500, true}};
    SabotageFrame sf;
    sf.open = true;
    sf.planet = 556;
    sf.targets = tg;
    sab.build(sf);
    // #318 (0x1403e6ff0): target k's price "$ %d" on bm_title_R0C, its name on bm_title_40(k + 2); unaffordable = c0c0c0
    // price and name, a raised cost = a red (f0,0,0) price.
    {
        SabotageTarget tg2[2] = {tg[0], tg[1]};
        tg2[0].raised = true;
        tg2[1].enabled = false;
        sf.targets = tg2;
        sf.subtitle = U"Sabotage a building";
        sab.build(sf);
        auto slot = [&](const char* name) -> const PanelSlot* {
            for (const PanelSlot& s : sab.slots())
                if (s.component >= 0 && s.component == env.table.find(name)) return &s;
            return nullptr;
        };
        const PanelSlot* sp0 = slot("bm_title_000");
        const PanelSlot* sp1 = slot("bm_title_001");
        const PanelSlot* sn0 = slot("bm_title_402");
        const PanelSlot* sn1 = slot("bm_title_403");
        CHECK(sp0 && sp0->text == U"$ 300" && sp0->text_color_set && sp0->text_color.r == 0xf0 && sp0->text_color.g == 0);
        CHECK(sn0 && sn0->text == U"Barracks" && sn0->text_color.g == 255);
        CHECK(sp1 && sp1->text == U"$ 500" && sp1->text_color.r == 0xc0 && sn1 && sn1->text_color.r == 0xc0);
        sf.targets = tg;
        sab.build(sf);
    }
    acts.clear();
    env.click(sab, "bm_0001", acts);
    CHECK(acts.size() == 1 && acts[0].kind() == HudAction::Kind::SabotageTarget &&
          acts[0].as<hud_act::SabotageTarget>()->target == 8002 && acts[0].as<hud_act::SabotageTarget>()->planet == 556);
    CorruptionPanel cor;
    CHECK(cor.init(env.table, env.atlas, env.fonts));
    CorruptionOption opts[2];
    opts[0].corruption_type = 1;
    opts[0].icon = "i_button_vader.tga";
    opts[0].title = U"Piracy";
    opts[0].requirements = {"i_button_vader.tga"};
    opts[1].corruption_type = 6;
    opts[1].icon = "i_button_vader.tga";
    opts[1].enabled = false;
    opts[0].cost = 1500;
    opts[0].lines = {U"l0", U"l1", U"l2", U"l3", U"l4"};
    CorruptionFrame cf;
    cf.open = true;
    cf.planet = 557;
    cf.options = opts;
    cf.requirement_label = U"Requirements";
    cor.build(cf);
    {  // #318 (0x1403c6eb0 [H]): "$ %d" cost, four description lines, the requirement label on corrupt_text04x.
        auto slot = [&](const char* name) -> const PanelSlot* {
            for (const PanelSlot& s : cor.slots())
                if (s.component >= 0 && s.component == env.table.find(name)) return &s;
            return nullptr;
        };
        const PanelSlot* cost = slot("corrupt_cost_a");
        const PanelSlot* l3 = slot("corrupt_text03a");
        const PanelSlot* req = slot("corrupt_text04a");
        CHECK(cost && cost->text == U"$ 1500");
        CHECK(l3 && l3->text == U"l3");
        CHECK(req && req->text == U"Requirements");
    }
    acts.clear();
    env.click(cor, "corrupt_button_icon_a", acts);
    env.click(cor, "corrupt_button_icon_b", acts);
    CHECK(acts.size() == 1 && acts[0].kind() == HudAction::Kind::CorruptionChoice &&
          acts[0].as<hud_act::CorruptionChoice>()->planet == 557 && acts[0].as<hud_act::CorruptionChoice>()->type == 1);
    {  // #724 (0x2e0c20 [H]): a hovered choice button names its option (disabled ones too) for the host's pop-up.
        acts.clear();
        RoutedInput ri;
        ri.hover_component = env.table.find("corrupt_button_icon_b");
        cor.update_input(ri, false, false, 30.0, &acts);
        CHECK(cor.hover_component() == ri.hover_component && cor.hover_option() == 1 && acts.empty());
        ri.hover_component = env.table.find("corrupt_icon_00a");  // a requirement icon: no pop-up
        cor.update_input(ri, false, false, 30.1, &acts);
        CHECK(cor.hover_component() == -1 && cor.hover_option() == -1);
    }
    // A component of another panel is not owned.
    CHECK(!cor.owns(env.table.find("market_00")));
}

// ---- P4 completion 2: remaining screens ---------------------------------------------------------------------------------
void test_info_screens() {
    Env env;
    InfoScreens is;
    is.init(env.gui);
    std::vector<ScreenAction> acts;
    // Skirmish buy units.
    BuyUnitsState bs;
    bs.credits = 1000;
    bs.units = {{"Rebel_Infantry_Squad", U"Infantry", 200, 0, "i_unit.tga", true}, {"T2B_Company", U"T2-B", 1200, 2, "i_tank.tga", true}};
    CHECK(is.show_buy_units(bs));
    GuiDialog* d = env.gui.find(dlg::kBuyUnits);
    CHECK(d && d->get("IDC_SKIRMISH_BUY_FORCES_LISTBOX")->items.size() == 2 &&
          d->get("IDC_SKIRMISH_BUY_FORCES_LISTBOX")->items[1] == U"T2-B  x2  1200" &&
          d->get("IDC_SKIRMISH_BUY_FORCES_LISTBOX")->items[0] == U"Infantry  200" && d->get("IDC_BUY_BUTTON")->enabled &&
          !d->get("IDC_SELL_BUTTON")->enabled && d->get("IDC_SELL_ALL_BUTTON")->enabled &&
          d->get("IDC_SKIRMISH_BUY_MENU_UNIT_IMAGE")->image == "i_unit.tga" &&
          d->get("IDC_SKIRMISH_BUY_UNITS_CREDITS_TEXT")->text == U"Credits: 1000");
    is.update(env.click(dlg::kBuyUnits, "IDC_BUY_BUTTON"), acts);
    CHECK(acts.size() == 1 && acts[0].kind == ScreenAction::Kind::BuyUnit && acts[0].map == "Rebel_Infantry_Squad");
    d->set_selected("IDC_SKIRMISH_BUY_FORCES_LISTBOX", 1);
    is.update(std::vector<GuiEvent>{event(GuiEvent::Kind::SelectionChanged, dlg::kBuyUnits, "IDC_SKIRMISH_BUY_FORCES_LISTBOX", 1)}, acts);
    CHECK(!d->get("IDC_BUY_BUTTON")->enabled && d->get("IDC_SELL_BUTTON")->enabled);  // 1200 > 1000 credits
    is.update(env.click(dlg::kBuyUnits, "IDC_SELL_BUTTON"), acts);
    is.update(env.click(dlg::kBuyUnits, "IDC_NEXT_BUTTON"), acts);
    CHECK(acts.size() == 3 && acts[1].kind == ScreenAction::Kind::SellUnit && acts[1].map == "T2B_Company" &&
          acts[2].kind == ScreenAction::Kind::BuyUnitsDone && env.gui.find(dlg::kBuyUnits) == nullptr);
    // Story dialog.
    acts.clear();
    StoryDialogInfo st;
    st.tag = "intro";
    st.title = U"A new hope";
    st.lines = {U"Line 1", U"Line 2"};
    st.cancel = true;
    CHECK(is.show_story(st));
    d = env.gui.find(dlg::kStory);
    CHECK(d && d->get("IDC_STORY_TEXT")->items.size() == 2 && d->get("IDC_STORY_DIALOG_CANCEL")->visible && !d->get("IDC_IMAGE")->visible &&
          d->get("IDC_IMAGE")->image_frame);
    is.update(env.click(dlg::kStory, "IDC_STORY_DIALOG_ACCEPT"), acts);
    CHECK(acts.size() == 1 && acts[0].kind == ScreenAction::Kind::StoryAccepted && acts[0].tag == "intro");
    // Story dialog script timing: coloured lines appear at their WAIT times, SFX / speech cues fire once each.
    {
        StoryDialogInfo sc;
        sc.tag = "timed";
        sc.lines = {U"Title", U"", U"Body", U"Objective"};
        sc.line_colors = {{128, 55, 136, 255}, {0, 0, 0, 0}, {255, 255, 255, 176}, {109, 247, 255, 255}};
        sc.line_at = {0.0, 0.0, 0.5, 1.5};
        sc.cues = {{0.5, StoryDialogCue::Kind::Sfx, "Button_Press"}, {0.5, StoryDialogCue::Kind::Speech, "MON_01"},
                   {1.5, StoryDialogCue::Kind::Sfx, "Button_Press"}};
        CHECK(is.show_story(sc));
        const GuiControl* tx = env.gui.find(dlg::kStory) ? env.gui.find(dlg::kStory)->get("IDC_STORY_TEXT") : nullptr;
        CHECK(tx && tx->items.size() == 2 && tx->item_text_colors.size() == 2 && tx->item_text_colors[0].r == 128);
        std::vector<StoryDialogCue> due;
        CHECK(is.update_story(10.0, &due) && due.empty() && is.story_lines_shown() == 2);  // the clock starts here
        CHECK(is.update_story(10.6, &due) && is.story_lines_shown() == 3 && due.size() == 2 && due[1].kind == StoryDialogCue::Kind::Speech &&
              due[1].event == "MON_01");
        CHECK(!is.update_story(11.6, &due) && is.story_lines_shown() == 4 && due.size() == 3);
        CHECK(!is.update_story(12.0, &due) && due.size() == 3);  // cues fire once
        CHECK(tx && tx->items.size() == 4 && tx->item_text_colors.size() == 4 && tx->item_text_colors[3].g == 247);
        acts.clear();
        is.update(env.click(dlg::kStory, "IDC_STORY_DIALOG_ACCEPT"), acts);
        CHECK(acts.size() == 1 && acts[0].tag == "timed" && !is.update_story(13.0, &due));
    }
    // IDD_TUTORIAL_DIALOG - text in the list, Continue only when asked, Continue / Quit / Esc actions, one instance.
    {
        acts.clear();
        CHECK(is.show_tutorial({U"Click the planet."}, true) && !is.show_tutorial({U"again"}, false) && is.tutorial_open());
        const GuiDialog* td = env.gui.find(dlg::kTutorial);
        CHECK(td && td->get("IDC_TUTORIAL_TEXT")->items.size() >= 1 && td->get("IDC_CONTINUE")->visible);
        is.update(env.click(dlg::kTutorial, "IDC_QUIT_TO_MAIN"), acts);
        CHECK(acts.size() == 1 && acts[0].kind == ScreenAction::Kind::TutorialQuit && is.tutorial_open());  // the host asks first
        is.update(env.click(dlg::kTutorial, "IDC_CONTINUE"), acts);
        CHECK(acts.size() == 2 && acts[1].kind == ScreenAction::Kind::TutorialContinue && !is.tutorial_open());
        CHECK(is.show_tutorial({U"No button"}, false) && !env.gui.find(dlg::kTutorial)->get("IDC_CONTINUE")->visible);
        is.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Cancel, dlg::kTutorial, "", 0)}, acts);
        CHECK(acts.size() == 3 && acts[2].kind == ScreenAction::Kind::TutorialClosed && !is.tutorial_open());
    }
    // A buttonless story prompt supplies a title, instructions and choices in script order.
    {
        Env popup;
        popup.script.merge(R"RC(
IDD_NEUTRALIZE_HERO_DIALOG DIALOGEX 0, 0, 414, 295
STYLE DS_CENTER | WS_POPUP
BEGIN
    LISTBOX IDC_NEUTRALIZE_HERO_LISTBOX,17,42,390,208,LBS_SORT | WS_VSCROLL | WS_TABSTOP
    LTEXT "",IDC_STATIC,17,15,390,20
    PUSHBUTTON "Cancel",IDC_NEUTRALIZE_HERO_CANCEL_BUTTON,17,260,80,22
END
)RC");
        InfoScreens prompt;
        prompt.init(popup.gui);
        std::vector<NeutralizeHeroRow> rows = {{0, U"Choose your starting year", 1, true}, {1, U"Year Selector", 1, true, {}, true},
            {2, U"22 BBY", 1, true}, {3, U"21 BBY", 1, true}, {4, U"20 BBY", 1, true}, {5, U"19 BBY", 1, true}};
        CHECK(prompt.show_neutralize(rows));
        prompt.set_neutralize(rows);
        GuiDialog* dialog = popup.gui.find(dlg::kNeutralizeHero);
        if (!dialog) return;
        const char* list = "IDC_NEUTRALIZE_HERO_LISTBOX";
        const GuiControl* choices = dialog->get(list);
        CHECK(choices && choices->selected == -1 && choices->items.size() == 4);
        CHECK(dialog->get("IDC_STATIC") && dialog->get("IDC_STATIC")->text == U"Year Selector");
        CHECK(choices && choices->text == U"Choose your starting year" && !choices->items.empty() &&
              choices->items.front().starts_with(U"22 BBY") && choices->items.back().starts_with(U"19 BBY"));
        Vec2f first{}, last{};
        CHECK(popup.gui.list_row_point(*dialog, list, 0, first) && popup.gui.list_row_point(*dialog, list, 3, last));
        CHECK(first.x < last.x && first.y > last.y);
        acts.clear();
        const std::vector<GuiEvent> escape{event(GuiEvent::Kind::Cancel, dlg::kNeutralizeHero, "", 0)};
        FrontEnd front;  // the host shows it every event first (#2272)
        front.init(popup.gui, {}, {});
        std::vector<MenuAction> menu;
        front.update(escape, InputFrame{}, menu);
        prompt.update(escape, acts);
        const auto cancel = event(GuiEvent::Kind::Clicked, dlg::kNeutralizeHero, "IDC_NEUTRALIZE_HERO_CANCEL_BUTTON", 0);
        prompt.update(std::vector<GuiEvent>{cancel}, acts);
        CHECK(acts.empty() && prompt.neutralize_open());
        prompt.update(popup.frame(popup.gui.canvas().canvas_to_pixel(last.x, last.y), true), acts);
        CHECK(acts.size() == 1 && acts.front().kind == ScreenAction::Kind::NeutralizeHero &&
              acts.front().button == 5 && !prompt.neutralize_open());
        acts.clear();
        for (auto& row : rows) row.enabled = false;
        CHECK(prompt.show_neutralize(rows));
        prompt.update(std::vector<GuiEvent>{cancel}, acts);
        CHECK(acts.size() == 1 && acts.front().kind == ScreenAction::Kind::NeutralizeHeroCancelled && !prompt.neutralize_open());
        rows[1].prompt_body = false;
        rows[0].enabled = true;
        CHECK(prompt.show_neutralize(rows));
        acts.clear();
        prompt.update(std::vector<GuiEvent>{event(GuiEvent::Kind::RowClicked, dlg::kNeutralizeHero, list, 0)}, acts);
        CHECK(acts.empty() && prompt.neutralize_open());
        prompt.close_neutralize();
    }
    // #71 t08: IDD_NEUTRALIZE_HERO_DIALOG (GUIDIALOGS.RC, legacy docs/re/GALAB_ABILITIES_RE.md §7.5) - the rows sorted by
    // name (LBS_SORT), [port] "name  price"; Neutralize only for a pickable row -> NeutralizeHero{button = candidate};
    // Cancel / Esc -> NeutralizeHeroCancelled; one instance.
    {
        acts.clear();
        const std::vector<NeutralizeHeroRow> rows = {{0, U"Zeb", 1200, true}, {1, U"ana", 900, false}};
        CHECK(is.show_neutralize(rows) && is.neutralize_open() && !is.show_neutralize(rows));
        GuiDialog* nd = env.gui.find(dlg::kNeutralizeHero);
        const GuiControl* l = nd ? nd->get("IDC_NEUTRALIZE_HERO_LISTBOX") : nullptr;
        CHECK((l && l->items == std::vector<std::u32string>{U"ana  900", U"Zeb  1200"} && l->selected == 0));  // LBS_SORT: no case
        CHECK(nd && !nd->get("IDC_NEUTRALIZE_HERO_BUTTON")->enabled);  // Ana cannot be picked
        is.update(env.click(dlg::kNeutralizeHero, "IDC_NEUTRALIZE_HERO_BUTTON"), acts);
        CHECK(acts.empty() && is.neutralize_open());
        if (nd) nd->set_selected("IDC_NEUTRALIZE_HERO_LISTBOX", 1);
        is.update(std::vector<GuiEvent>{event(GuiEvent::Kind::SelectionChanged, dlg::kNeutralizeHero, "IDC_NEUTRALIZE_HERO_LISTBOX", 1)}, acts);
        CHECK(nd && nd->get("IDC_NEUTRALIZE_HERO_BUTTON")->enabled);
        // The host's refresh (credits changed): Zeb no longer pickable, then pickable again; order and selection kept.
        const std::vector<NeutralizeHeroRow> poorer = {{0, U"Zeb", 1300, false}, {1, U"ana", 900, false}};
        is.set_neutralize(poorer);
        CHECK((l && l->selected == 1 && l->items[1] == U"Zeb  1300" && !nd->get("IDC_NEUTRALIZE_HERO_BUTTON")->enabled));
        is.set_neutralize(rows);
        CHECK(nd && nd->get("IDC_NEUTRALIZE_HERO_BUTTON")->enabled);
        is.update(env.click(dlg::kNeutralizeHero, "IDC_NEUTRALIZE_HERO_BUTTON"), acts);
        CHECK(acts.size() == 1 && acts[0].kind == ScreenAction::Kind::NeutralizeHero && acts[0].button == 0 && !is.neutralize_open());
        CHECK(is.show_neutralize(rows));
        is.update(env.click(dlg::kNeutralizeHero, "IDC_NEUTRALIZE_HERO_CANCEL_BUTTON"), acts);
        CHECK(acts.size() == 2 && acts[1].kind == ScreenAction::Kind::NeutralizeHeroCancelled && !is.neutralize_open());
        CHECK(is.show_neutralize(rows));
        is.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Cancel, dlg::kNeutralizeHero, "", 0)}, acts);
        CHECK(acts.size() == 3 && acts[2].kind == ScreenAction::Kind::NeutralizeHeroCancelled && !is.neutralize_open());
        CHECK(is.show_neutralize(rows));
        is.close_neutralize();  // the host closes it (the session's panel went away)
        CHECK(!is.neutralize_open() && acts.size() == 3);
        // #1536: double-clicking an enabled row picks it (mods may omit IDC_NEUTRALIZE_HERO_BUTTON from GUIDialogs.rc);
        // double-clicking a disabled row keeps the dialog open.
        CHECK(is.show_neutralize(rows));
        is.update(std::vector<GuiEvent>{event(GuiEvent::Kind::DoubleClicked, dlg::kNeutralizeHero, "IDC_NEUTRALIZE_HERO_LISTBOX", 0)}, acts);
        CHECK(acts.size() == 3 && is.neutralize_open());
        is.update(std::vector<GuiEvent>{event(GuiEvent::Kind::DoubleClicked, dlg::kNeutralizeHero, "IDC_NEUTRALIZE_HERO_LISTBOX", 1)}, acts);
        CHECK(acts.size() == 4 && acts[3].kind == ScreenAction::Kind::NeutralizeHero && acts[3].button == 0 && !is.neutralize_open());
    }
    // #71 t01: IDD_SLICE_DIALOG (GUIDIALOGS.RC, REMAINING_GAPS 1.3) - the slice entries sorted by name, [port] "name  price
    // n%"; Slice for an affordable row -> Slice{button = type}; Cancel / Esc -> SliceCancelled; the host's refresh.
    {
        acts.clear();
        const std::vector<SliceDialogRow> rows = {{500, U"X-wing", 1500, 1.0f, true}, {501, U"A-wing", 2000, 0.5f, false}};
        CHECK(is.show_slice(rows) && is.slice_open() && !is.show_slice(rows));
        GuiDialog* sd = env.gui.find(dlg::kSlice);
        const GuiControl* l = sd ? sd->get("IDC_SLICE_LISTBOX") : nullptr;
        CHECK((l && l->items == std::vector<std::u32string>{U"A-wing  2000  50%", U"X-wing  1500  100%"} && l->selected == 0));
        CHECK(sd && !sd->get("IDC_SLICE_BUTTON")->enabled);
        const std::vector<SliceDialogRow> richer = {{500, U"X-wing", 1500, 1.0f, true}, {501, U"A-wing", 2000, 0.5f, true}};
        is.set_slice(richer);
        CHECK(sd && sd->get("IDC_SLICE_BUTTON")->enabled);
        is.update(env.click(dlg::kSlice, "IDC_SLICE_BUTTON"), acts);
        CHECK(acts.size() == 1 && acts[0].kind == ScreenAction::Kind::Slice && acts[0].button == 501 && !is.slice_open());
        CHECK(is.show_slice(rows));
        is.update(env.click(dlg::kSlice, "IDC_SLICE_CANCEL_BUTTON"), acts);
        CHECK(acts.size() == 2 && acts[1].kind == ScreenAction::Kind::SliceCancelled && !is.slice_open());
        CHECK(is.show_slice(rows));
        is.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Cancel, dlg::kSlice, "", 0)}, acts);
        CHECK(acts.size() == 3 && acts[2].kind == ScreenAction::Kind::SliceCancelled && !is.slice_open());
    }
    // GALACTIC_DIALOGS Â§9 IDD_PLANET_INFO (GameScreens): name line in the owner colour, overlay, wrapped lists (tactical in
    // 50/200/255), icon-name rewrites, map icon off when missing; single instance; Close / Esc -> PlanetInfoClosed; host close.
    {
        CHECK(planet_info_weather_icon("i_pa_weather_rain.tga") == "load_weather_rain.tga" && planet_info_weather_icon("").empty());
        CHECK(planet_info_map_icon("_Space_Planet_Kuat.TED") == "_Space_Planet_Kuat.dds" && planet_info_map_icon("Kuat") == "Kuat.dds" &&
              planet_info_map_icon("").empty());
        GameScreens gs2;
        gs2.init(env.gui);
        PlanetInfoData pi;
        pi.planet = 88;
        pi.name = U"Kuat";
        pi.name_color = Rgba8{200, 30, 30, 255};
        pi.planet_icon = "planet_render_kuat";
        std::u32string longline;
        for (int k = 0; k < 40; ++k) longline += U"shipyards ";
        pi.tactical = {longline + U"\nSecond paragraph."};
        pi.advantages = {U"+25% space unit production"};
        pi.natives = U"Human";
        pi.wildlife = U"Banthas";
        pi.terrain = U"Urban";
        pi.weather = U"Clear";
        pi.weather_icon = planet_info_weather_icon("i_pa_weather_clear.tga");
        pi.native_icon = "load_urban.tga";
        pi.map_icon = "";  // the .dds is missing: control off
        CHECK(!gs2.planet_info_open() && gs2.show_planet_info(pi) && gs2.planet_info_open());
        const GuiDialog* pd2 = env.gui.find(dlg::kPlanetInfo);
        CHECK(pd2 != nullptr);
        if (pd2) {
            const GuiControl* nm = pd2->get("IDC_STATIC_PLANET_NAME");
            CHECK(nm && nm->text.size() > 5 && nm->text.substr(nm->text.size() - 5) == U" Kuat" && nm->tint.r == 200 && nm->tint.g == 30);
            const GuiControl* tac = pd2->get("IDC_LIST_TACTICAL");
            CHECK(tac && tac->items.size() >= 3 && tac->top == 0 && tac->item_text_colors.size() == tac->items.size() &&
                  tac->item_text_colors[0].g == 200 && tac->item_text_colors[0].b == 255 && tac->items.back() == U"Second paragraph.");
            const GuiControl* adv = pd2->get("IDC_LIST_ADVANTAGE");
            CHECK(adv && adv->items.size() == 1 && adv->item_text_colors.size() == 1 && adv->item_text_colors[0].a == 0);
            CHECK(pd2->get("IDC_LIST_REFERENCE")->items.empty());
            CHECK(pd2->get("IDC_PLANET_ICON")->image == "planet_render_kuat" && pd2->get("IDC_PLANET_OVERLAY")->image == "load_overlay.tga" &&
                  pd2->get("IDC_PLANET_OVERLAY")->visible);
            CHECK(pd2->get("IDC_WEATHER_ICON")->image == "load_weather_clear.tga" && pd2->get("IDC_NATIVE_ICON")->image == "load_urban.tga" &&
                  !pd2->get("IDC_MAP_ICON")->visible);
            // #726 Describe_Wildlife: IDC_STATIC_WILDLIFE is a mod-added control in this template (the shipped GUIDIALOGS.RC has none).
            // ledger: verifies GameObjectType.Describe_Wildlife
            CHECK(pd2->get("IDC_STATIC_WILDLIFE") && pd2->get("IDC_STATIC_WILDLIFE")->text == U"Banthas");
            CHECK(pd2->get("IDC_STATIC_NATIVE")->text == U"Human" && pd2->get("IDC_STATIC_TERRAIN")->text == U"Urban" &&
                  pd2->get("IDC_STATIC_WEATHER")->text == U"Clear");
        }
        PlanetInfoData other = pi;
        other.planet = 99;
        other.natives = U"Wookiee";
        CHECK(!gs2.show_planet_info(other));  // single instance: ignored, first planet kept
        CHECK(env.gui.find(dlg::kPlanetInfo)->get("IDC_STATIC_NATIVE")->text == U"Human");
        std::vector<ScreenAction> pa;
        std::vector<commands::EventData> pc;
        gs2.update(env.click(dlg::kPlanetInfo, "IDC_CLOSE_BUTTON"), pa, pc);
        CHECK(pa.size() == 1 && pa[0].kind == ScreenAction::Kind::PlanetInfoClosed && pa[0].object == 88 && !gs2.planet_info_open());
        other.map_icon = planet_info_map_icon("Kuat.ted");
        CHECK(gs2.show_planet_info(other) && env.gui.find(dlg::kPlanetInfo)->get("IDC_MAP_ICON")->image == "Kuat.dds" &&
              env.gui.find(dlg::kPlanetInfo)->get("IDC_MAP_ICON")->visible);
        pa.clear();
        gs2.update(env.frame({5, 5}, false, {vk::kEscape}), pa, pc);
        CHECK(pa.size() == 1 && pa[0].kind == ScreenAction::Kind::PlanetInfoClosed && pa[0].object == 99 && !gs2.planet_info_open());
        CHECK(gs2.show_planet_info(pi));
        gs2.close_planet_info();  // host: a battle load screen starts
        CHECK(!gs2.planet_info_open() && pc.empty());
    }
    // Holocron: data chart -> tech tree -> space variant -> summary (scroll) -> close.
    acts.clear();
    DataChartInfo dc;
    dc.economy = {{U"Empire", {200, 30, 30, 255}, {100, 300, 900, 1200}}, {U"Rebels", {40, 90, 220, 255}, {150, 200, 250, 400}}};
    dc.military = {{U"Empire", {200, 30, 30, 255}, {5, 9}}};
    dc.first_cycle = 3;
    is.set_data_chart(dc);
    TechTreeInfo tt;
    tt.dialog = "IDD_TECH_TREE_EMPIRE";
    tt.item = [](std::string_view type, TechTreeItem& out) {
        if (type == "Dark_Trooper_PhaseI") return false;
        out.icon = "i_tech.tga";
        out.state = type == "E_Ground_Barracks" ? TechState::Researched : TechState::Locked;
        return true;
    };
    is.set_tech_tree(tt);
    SummaryInfo sm;
    for (int i = 0; i < 9; ++i) {
        sm.production.push_back({"i_planet.tga", U"P" + std::u32string(1, static_cast<char32_t>(U'0' + static_cast<char32_t>(i))), "", "", U"", U"", {"i_hero.tga"}, U"5", {}});
        sm.production.back().sort[6] = static_cast<double>(i % 5);  // pop cap key: P4 / P3 ties broken by list order
    }
    is.set_summary(sm);
    {  // #724 (0x9db60 [H]): one legend row -> IDC_PA_ICON0 tinted, IDC_PA_TEXT0 set; row 1 hidden.
        DroidLogInfo dli;
        dli.legend = {{"i_pa_a.tga", U"Stealth"}};
        dli.legend_colors = {Rgba8{0, 255, 100, 255}};
        is.set_droid_log(dli);
        CHECK(is.show_info(InfoPage::DroidLog) && is.info_dialog() == dlg::kDroidLog);
        const GuiDialog* dd = env.gui.find(dlg::kDroidLog);
        CHECK(dd && dd->get("IDC_PA_ICON0")->visible && dd->get("IDC_PA_ICON0")->image == "i_pa_a.tga" &&
              dd->get("IDC_PA_ICON0")->tint == (Rgba8{0, 255, 100, 255}) && dd->get("IDC_PA_TEXT0")->text == U"Stealth" &&
              !dd->get("IDC_PA_ICON1")->visible && !dd->get("IDC_PA_TEXT1")->visible);
    }
    CHECK(is.show_info(InfoPage::DataChart) && is.info_dialog() == dlg::kDataChart);
    d = env.gui.find(dlg::kDataChart);
    CHECK(d->get("IDC_Y_MAX")->text == U"1200" && d->get("IDC_STATIC_END")->text == U"6" && d->get("IDC_DATA_CHART_RADIO")->checked);
    HudDrawList dl;
    env.gui.build(dl, env.now);
    const size_t dots = is.build_overlay(dl);
    CHECK(dots > 100);
    is.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Checked, dlg::kDataChart, "IDC_RADIO_MILITARY", 1)}, acts);
    CHECK(is.chart_mode() == 1 && d->get("IDC_Y_MAX")->text == U"9");
    is.update(env.click(dlg::kDataChart, "IDC_TECH_TREE_RADIO"), acts);
    CHECK(is.info_page() == InfoPage::TechTree && is.info_dialog() == "IDD_TECH_TREE_EMPIRE" && !acts.empty() &&
          acts.back().kind == ScreenAction::Kind::InfoPageChanged && acts.back().button == static_cast<int32_t>(InfoPage::TechTree));
    d = env.gui.find("IDD_TECH_TREE_EMPIRE");
    CHECK(d && env.gui.find(dlg::kDataChart) == nullptr && d->get("IDC_TECHTREE_E_Ground_Barracks")->tint == (Rgba8{255, 255, 255, 255}) &&
          d->get("IDC_TECHTREE_Imperial_Stormtrooper_Squad")->tint == (Rgba8{90, 90, 90, 255}) &&
          !d->get("IDC_TECHTREE_Dark_Trooper_PhaseI")->visible && d->get("IDC_TECH_TREE_LAND")->checked);
    is.update(std::vector<GuiEvent>{event(GuiEvent::Kind::Checked, "IDD_TECH_TREE_EMPIRE", "IDC_TECH_TREE_SPACE", 1)}, acts);
    CHECK(is.info_dialog() == "IDD_TECH_TREE_EMPIRE_SPACE" && env.gui.find("IDD_TECH_TREE_EMPIRE_SPACE")->get("IDC_TECHTREE_Star_Destroyer")->visible);
    CHECK(is.show_info(InfoPage::SummaryProduction));
    d = env.gui.find(dlg::kSummaryProduction);
    CHECK(d && d->get("IDC_PLANET_NAME0")->text == U"P0" && d->get("IDC_HERO0_ICON0")->visible && d->get("IDC_SUMMARY_SCREEN_RADIO")->checked);
    is.update(std::vector<GuiEvent>{event(GuiEvent::Kind::ValueChanged, dlg::kSummaryProduction, "IDC_SCROLLBAR_SLIDER", 100)}, acts);
    CHECK(is.summary_offset() == 3 && d->get("IDC_PLANET_NAME0")->text == U"P3");
    acts.clear();
    // ui4 t07 (HUD_GAPS §10.2): POP_CAP sorts largest first (stable: P4 P3 P8 P2 P7 P1 P6 P0 P5), the scroll position stays
    // (row 0 = list row 3); a second click reverses (stable from that order: P0 P5 P1 P6 ...); key 1 (PLANETARY) sorts by
    // name A to Z.
    is.update(env.click(dlg::kSummaryProduction, "IDC_BUTTON_POP_CAP"), acts);
    CHECK(is.summary_sort_key() == 6 && !is.summary_sort_reversed() && is.summary_offset() == 3 && d->get("IDC_PLANET_NAME0")->text == U"P2");
    is.update(env.click(dlg::kSummaryProduction, "IDC_BUTTON_POP_CAP"), acts);
    CHECK(is.summary_sort_reversed() && d->get("IDC_PLANET_NAME0")->text == U"P6");
    is.sort_summary(1);
    CHECK(is.summary_sort_key() == 1 && !is.summary_sort_reversed() && d->get("IDC_PLANET_NAME0")->text == U"P3");
    CHECK(summary_button_key("IDC_BUTTON_PLANETARY") == 1 && summary_button_key("idc_button_total_income") == 5 && summary_button_key("IDC_BUTTON_EXIT") == 0);
    is.update(env.click(dlg::kSummaryProduction, "IDC_BUTTON_EXIT"), acts);
    CHECK(acts.size() == 3 && acts[0].kind == ScreenAction::Kind::SummarySort && acts[0].tag == "IDC_BUTTON_POP_CAP" &&
          acts[2].kind == ScreenAction::Kind::InfoClosed && is.info_dialog().empty() && env.gui.open_count() == 0);
    // #429 (row build 0x10a4a0): every summary open resets the sort to A to Z by name, so the first PLANETARY click
    // gives Z to A.
    is.sort_summary(6);
    CHECK(is.summary_sort_key() == 6 && is.show_info(InfoPage::SummaryProduction));
    d = env.gui.find(dlg::kSummaryProduction);
    CHECK(d && is.summary_sort_key() == 1 && !is.summary_sort_reversed() && d->get("IDC_PLANET_NAME0")->text == U"P0");
    is.sort_summary(summary_button_key("IDC_BUTTON_PLANETARY"));  // the button's path (the fixture has no PLANETARY button)
    CHECK(d && is.summary_sort_key() == 1 && is.summary_sort_reversed() && d->get("IDC_PLANET_NAME0")->text == U"P8");
    is.update(env.click(dlg::kSummaryProduction, "IDC_BUTTON_EXIT"), acts);
    CHECK(is.info_dialog().empty());
    CHECK(tech_tree_dialog("IDD_TECH_TREE_BLACKMARKET", true) == "IDD_TECH_TREE_BLACKMARKET_SPACE");
    CHECK(tech_tree_dialog("", true).empty());  // a faction without Tech_Tree_Dialog_Name has no tech tree
}

}  // namespace test_gui_screens_t
