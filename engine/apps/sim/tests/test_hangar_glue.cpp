// alamo_sim_hangar_glue_tests (#822): the battle's hangar and production rules (BattleHangarGlue,
// alamo/sim/battle_hangar_glue.hpp) against a fake BattleHangarHost. No battle, no campaign, no session: the host's
// answers are set by hand and the type data is the battle fixture's synthetic production data (make_data, prod).
//
//   * queue_of / queue_full: Tactical_Production_Queue and the human Max_Build_Queue cap;
//   * tech: galactic tech level + the battle's station-upgrade bonus;
//   * type_buildable / type_priced / build_check: the refusal order (1 not buildable here, 4 prerequisite missing, 5 build
//     limit), the builder owner's faction row, an ally's builder;
//   * builders: the one-pass builder lists equal build_check over every builder;
//   * ring_spot: a launched single ship's spot on the rings around the flyout point (#327 t05, 0x595650).
//
// #882: the glue that writes battle state (BattleHangarWorks, alamo/sim/battle_hangar_works.hpp) against the same fake,
// which now also takes the writes (BattleHangarWriteHost) and records each one:
//
//   * production_command: the charge, the refusals, the build time factors, the cancel and its refund;
//   * production: the finished builds (DUMMY_UPGRADE objects in their builder, the land pool record, the space spawn),
//     the tech raise of Tactical_Build_Increments_Tech_Level, a gone builder;
//   * unit_removed / remove_silently: a builder's orders refunded, a container's contents removed the next frame (the
//     skirmish tech decrement of Tactical_Destruction_Decrements_Tech_Level);
//   * station_upgrade: the new station, the contents move, tech +1 for the owner and its allies, the old one killed;
//   * spawn: a single ship on a free ring spot (none: nothing for a space launch), a company through the battle's
//     squadron spawn;
//   * adopt / engine_service: the engine mode enter and the per-unit loop services;
//   * saber_throw_service: the throw, SWORD_CONTROL, the catch and the end, a gone saber or thrower, a failed spawn.

#include "battle_test_fixture.hpp"
#include "alamo/sim/battle_hangar_glue.hpp"
#include "alamo/sim/battle_hangar_works.hpp"
#include "alamo/tactical/hangar/contents.hpp"
#include "alamo/test/runner.hpp"

namespace {

struct FakeHost final : BattleHangarWriteHost {
    const Data* d = nullptr;
    objects::ObjectStore* store = nullptr;
    struct Player {
        uint32_t faction = 0;
        bool human = false;
        int32_t tech = 1;
        std::vector<std::pair<uint32_t, int64_t>> built;  // galactic built counts
    };
    std::vector<Player> players;
    std::vector<int32_t> bonus;                    // station-upgrade tech bonus per player
    std::vector<uint32_t> tables;                  // the battle's types
    std::map<objects::TypeIndex, int32_t> prices;  // tactical_price (0 when absent)
    std::vector<std::pair<objects::ObjectId, bool>> unit_list;
    std::vector<std::pair<int32_t, int32_t>> alliances;  // allied pairs (besides a player with itself)
    std::map<std::pair<int32_t, uint32_t>, uint32_t> parts;
    HangarSkirmishOptions skirmish;
    std::unique_ptr<tactical::hangar::TacticalProduction> prod = std::make_unique<tactical::hangar::TacticalProduction>();
    float time_mult = 1.0f;
    int32_t max_queue = 2;

    const objects::GameObjectTypes& types() const override { return d->types; }
    const objects::ListTag& buildable_list_tag() const override {
        return skirmish.skirmish ? objects::tags::Tactical_Buildable_Objects_Multiplayer : objects::tags::Tactical_Buildable_Objects_Campaign;
    }
    bool in_battle_tables(uint32_t type) const override { return std::find(tables.begin(), tables.end(), type) != tables.end(); }
    HangarSkirmishOptions skirmish_options() const override { return skirmish; }
    int32_t tactical_price(objects::TypeIndex type) const override {
        const auto it = prices.find(type);
        return it == prices.end() ? 0 : it->second;
    }
    float build_time_multiplier() const override { return time_mult; }
    int32_t max_build_queue() const override { return max_queue; }
    std::string_view type_name(objects::TypeIndex type) const override {
        return type < d->rules.types.size() ? std::string_view(d->rules.types[type].name) : std::string_view();
    }
    size_t player_count() const override { return players.size(); }
    uint32_t faction(int32_t p) const override { return players[static_cast<size_t>(p)].faction; }
    std::string_view faction_name(uint32_t f) const override {
        return f < d->rules.factions.size() ? std::string_view(d->rules.factions[f].name) : std::string_view();
    }
    bool human(int32_t p) const override { return players[static_cast<size_t>(p)].human; }
    int32_t galactic_tech_level(int32_t p) const override { return players[static_cast<size_t>(p)].tech; }
    int64_t galactic_built(int32_t p, uint32_t type) const override {
        int64_t n = 0;
        for (const auto& [t, k] : players[static_cast<size_t>(p)].built)
            if (t == type) n += k;
        return n;
    }
    int32_t tech_bonus(int32_t p) const override {
        return p >= 0 && static_cast<size_t>(p) < bonus.size() ? bonus[static_cast<size_t>(p)] : 0;
    }
    uint32_t battle_players() const override { return static_cast<uint32_t>(players.size()); }
    bool allied(int32_t a, int32_t b) const override {
        if (a == b) return true;
        for (const auto& [x, y] : alliances)
            if ((x == a && y == b) || (x == b && y == a)) return true;
        return false;
    }
    bool friendly(int32_t a, int32_t b) const override { return allied(a, b); }
    void units(std::vector<std::pair<objects::ObjectId, bool>>& out) const override { out = unit_list; }
    bool unit_live(objects::ObjectId id) const override {
        bool live = false;
        for (const auto& [u, l] : unit_list)
            if (u == id) live = l;
        return live;
    }
    uint32_t participants(int32_t p, uint32_t type) const override {
        const auto it = parts.find({p, type});
        return it == parts.end() ? 0u : it->second;
    }
    bool production_enabled() const override { return prod != nullptr; }
    const tactical::hangar::TacticalProduction* production() const override { return prod.get(); }

    // --- the writes (#882): each one is recorded in `log` ---
    std::vector<std::string> log;
    std::map<objects::ObjectId, UnitRef> unit_refs;  // the battle unit records
    std::map<int32_t, float> credit;
    std::map<int32_t, float> ai_mult;
    float corruption = 0.0f;  // 0: no corruption factor (a skirmish)
    uint32_t now = 100;
    bool in_space = true;
    void note(const char* fmt, long long a = 0, long long b = 0, long long c = 0) {
        char buf[160];
        std::snprintf(buf, sizeof buf, fmt, a, b, c);
        log.emplace_back(buf);
    }
    uint32_t frame() const override { return now; }
    bool space() const override { return in_space; }
    float credits(int32_t p) const override {
        const auto it = credit.find(p);
        return it == credit.end() ? 0.0f : it->second;
    }
    void add_credits(int32_t p, float delta) override {
        credit[p] += delta;
        note("credits %lld %lld", p, static_cast<long long>(delta));
    }
    void refund_credits(int32_t p, float amount) override {
        credit[p] += amount;
        note("refund %lld %lld", p, static_cast<long long>(amount));
    }
    bool ai_build_time_multiplier(int32_t p, float& m) const override {
        const auto it = ai_mult.find(p);
        if (it == ai_mult.end()) return false;
        m = it->second;
        return true;
    }
    bool corruption_time_factor(int32_t, float& f) const override {
        if (corruption == 0.0f) return false;
        f = corruption;
        return true;
    }
    void present(PresentationEventKind kind, int32_t p, objects::ObjectId builder, int32_t type, uint32_t order) override {
        (void)builder;
        note("present %lld %lld %lld", static_cast<long long>(kind), p, type * 1000LL + order);
    }
    void production_done(int32_t p, uint32_t type, bool to_pool) override { note("done %lld %lld %lld", p, type, to_pool); }
    void track_upgrade(bool add, objects::ObjectHandle h, const objects::ObjectStore& st) override {
        note("track %lld %lld", add, st.id(h));
    }
    bool find_unit(objects::ObjectId id, UnitRef& out) const override {
        const auto it = unit_refs.find(id);
        if (it == unit_refs.end()) return false;
        out = it->second;
        return true;
    }
    objects::ObjectId add_unit(objects::TypeIndex type, int32_t owner, Vec3 pos, bool live) {
        objects::SpawnParams sp;
        sp.type = type;
        sp.owner = owner;
        sp.position = pos;
        sp.facing = Vec3{1.0f, 0.0f, 0.0f};
        const objects::ObjectHandle h = store->create(sp);
        const objects::ObjectId id = store->id(h);
        unit_list.emplace_back(id, live);
        unit_refs[id] = UnitRef{h, static_cast<uint32_t>(type), live};
        return id;
    }
    objects::ObjectId spawn_unit(int32_t type, Vec3 pos, Vec3, int32_t owner) override {
        const objects::ObjectId id = add_unit(static_cast<objects::TypeIndex>(type), owner, pos, true);
        note("spawn %lld %lld %lld", type, owner, id);
        return id;
    }
    void add_upgrade_abilities(objects::ObjectId id, objects::TypeIndex type, int32_t owner, SimRng&) override {
        note("abilities %lld %lld %lld", id, type, owner);
    }
    void forget_ability_object(objects::ObjectId id) override { note("forget %lld", id); }
    void kill_silently(objects::ObjectHandle h) override {
        const objects::ObjectId id = store->id(h);
        note("kill %lld", id);
        if (auto it = unit_refs.find(id); it != unit_refs.end()) it->second.live = false;
        store->destroy(h);
    }
    void complete_station_upgrade(objects::ObjectId old_station, objects::ObjectId new_station) override {
        note("upgrade %lld %lld", old_station, new_station);
    }

    // --- launches, engine loops, holsters, Saber_Throw (#882 part 2) ---
    std::map<int32_t, std::vector<int32_t>> companies;  // company_members
    std::map<objects::ObjectId, bool> movable;          // unit_movable (absent: true)
    std::map<objects::ObjectId, bool> moved;            // move_done (absent: false)
    std::map<objects::ObjectId, int> bones;             // model_bone per object id (absent: 0)
    std::map<objects::ObjectId, bool> engaged;          // holster_engaged
    std::map<uint32_t, Vec3> saber_at;                  // saber_position per serial (absent: gone)
    std::map<objects::ObjectId, Vec3> combat_at;
    uint32_t next_serial = 0;                           // 0: launch_saber fails
    bool off = false;
    std::vector<EngineInput> engine;
    bool hangar_stream(uint32_t&) const override { return false; }
    bool company_members(int32_t type, std::vector<int32_t>& members) const override {
        const auto it = companies.find(type);
        members = it == companies.end() ? std::vector<int32_t>{} : it->second;
        return it != companies.end();
    }
    objects::ObjectId spawn_squadron(int32_t type, std::span<const int32_t> members, int32_t owner, Vec3 origin, Vec3, bool launched, SimRng&,
                                     std::vector<objects::ObjectId>& ordered) override {
        objects::ObjectId first = objects::kNoObjectId;
        for (const int32_t m : members) {
            const objects::ObjectId id = add_unit(static_cast<objects::TypeIndex>(m), owner, origin, true);
            if (first == objects::kNoObjectId) first = id;
            ordered.push_back(id);
        }
        note("squadron %lld %lld %lld", type, owner, launched);
        return first;
    }
    void mark_hangar_spawned(objects::ObjectId id) override { note("spawned %lld", id); }
    bool unit_movable(objects::ObjectId id) const override {
        const auto it = movable.find(id);
        return unit_refs.count(id) && (it == movable.end() || it->second);
    }
    void unit_rows(std::vector<UnitRow>& out) const override {
        out.clear();
        for (const auto& [id, live] : unit_list) {
            const auto it = unit_refs.find(id);
            out.push_back(UnitRow{id, it == unit_refs.end() ? objects::ObjectHandle{} : it->second.h, live && it != unit_refs.end() && it->second.live});
        }
    }
    void order_move(std::span<const objects::ObjectId> ids, Vec3 to, SimRng&) override {
        note("move %lld %lld %lld", static_cast<long long>(ids.size()), static_cast<long long>(to.x), static_cast<long long>(to.y));
    }
    void order_guard(std::span<const objects::ObjectId> ids, Vec3, objects::ObjectId carrier, SimRng&) override {
        note("guard %lld %lld", static_cast<long long>(ids.size()), carrier);
    }
    bool move_done(objects::ObjectId id) const override {
        const auto it = moved.find(id);
        return it != moved.end() && it->second;
    }
    bool spawn_off() const override { return off; }
    void engine_inputs(std::vector<EngineInput>& out) const override { out = engine; }
    int model_bone(const objects::ObjectStore& st, objects::ObjectHandle h, std::string_view) const override {
        const auto it = bones.find(st.id(h));
        return it == bones.end() ? 0 : it->second;
    }
    bool holster_engaged(objects::ObjectId id) const override {
        const auto it = engaged.find(id);
        return it != engaged.end() && it->second;
    }
    bool in_combat(objects::ObjectId id) const override { return unit_refs.count(id) > 0; }
    void play_clip(objects::ObjectId id, int32_t anim, bool loop, float, float) override { note("clip %lld %lld %lld", id, anim, loop); }
    uint32_t launch_saber(const BattleHangarState::SaberThrow& s) override {
        note("saber %lld %lld", s.thrower, s.projectile);
        return next_serial;
    }
    bool saber_position(uint32_t serial, Vec3& out) const override {
        const auto it = saber_at.find(serial);
        if (it == saber_at.end()) return false;
        out = it->second;
        return true;
    }
    Vec3 combat_position(objects::ObjectId id) const override {
        const auto it = combat_at.find(id);
        return it == combat_at.end() ? Vec3{} : it->second;
    }
};

objects::TypeIndex ti(const Data& d, const char* name) { return static_cast<objects::TypeIndex>(type_of(d, name)); }

// An Empire human (0), an Underworld AI (1), an Empire AI ally of 0 (2); every production type in the battle tables.
struct World {
    const Data* d;
    FakeHost host;
    objects::IdCounter ids;
    objects::ObjectStore store;
    explicit World(const Data& data) : d(&data), store(objects::ModeKind::Space, objects::StoreKind::Primary, data.types, &ids) {
        host.d = &data;
        host.store = &store;
        const uint32_t empire = data.rules.find_faction("Empire"), underworld = data.rules.find_faction("Underworld");
        host.players = {{empire, true, 1, {}}, {underworld, false, 1, {}}, {empire, false, 1, {}}};
        host.alliances = {{0, 2}};
        for (const char* n : {"S10_Star_Base_1", "S10_Base_Upgrade", "S10_Tech_Upgrade", "S10_Free_Upgrade", "S10_Instant_Upgrade",
                              "S10_Land_Upgrade", "S10_No_Queue_Upgrade"})
            host.tables.push_back(type_of(data, n));
        host.prices = {{ti(data, "S10_Base_Upgrade"), 40}, {ti(data, "S10_Tech_Upgrade"), 10}, {ti(data, "S10_Instant_Upgrade"), 10},
                       {ti(data, "S10_Land_Upgrade"), 100}, {ti(data, "S10_No_Queue_Upgrade"), 10}};
    }
    // an object of `owner`, registered as a battle unit (live or not)
    objects::ObjectId unit(const char* type, int32_t owner, bool live = true) { return host.add_unit(ti(*d, type), owner, Vec3{}, live); }
};

void test_queues_and_tech(const Data& d) {
    World w(d);
    const BattleHangarGlue g(w.host);
    CHECK(g.queue_of(ti(d, "S10_Base_Upgrade")) == 0);      // Tactical_Units
    CHECK(g.queue_of(ti(d, "S10_Land_Upgrade")) == 1);      // Tactical_Upgrades
    CHECK(g.queue_of(ti(d, "S10_No_Queue_Upgrade")) == -1);  // default: never built in a battle
    // the human's upgrades queue takes Max_Build_Queue (2) entries; the AI player is not limited
    const objects::ObjectId base = w.unit("S10_Star_Base_1", 0);
    const auto land = static_cast<int32_t>(ti(d, "S10_Land_Upgrade"));
    CHECK(!g.queue_full(0, ti(d, "S10_Land_Upgrade")));
    for (int i = 0; i < 2; ++i) {
        w.host.prod->enqueue(0, base, land, 1.0f, 0, 1);
        w.host.prod->enqueue(2, base, land, 1.0f, 0, 1);
    }
    CHECK(g.queue_full(0, ti(d, "S10_Land_Upgrade")));
    CHECK(!g.queue_full(0, ti(d, "S10_Base_Upgrade")));  // the other queue
    CHECK(!g.queue_full(2, ti(d, "S10_Land_Upgrade")));  // an AI player
    CHECK(!g.queue_full(7, ti(d, "S10_Land_Upgrade")));  // no such player
    // tech: galactic level + the battle's bonus (a player outside the galaxy: the bonus alone)
    w.host.players[0].tech = 2;
    w.host.bonus = {1, 0, 0, 3};
    CHECK(g.tech(0) == 3 && g.tech(1) == 1 && g.tech(3) == 3 && g.tech(-1) == 0);
    CHECK(g.tech_bonus(0) == 1 && g.tech_bonus(9) == 0);
    std::printf("  queues and tech: ok\n");
}

void test_build_check(const Data& d) {
    World w(d);
    const BattleHangarGlue g(w.host);
    const objects::TypeIndex up = ti(d, "S10_Base_Upgrade"), tech = ti(d, "S10_Tech_Upgrade");
    const objects::ObjectId base = w.unit("S10_Star_Base_1", 0);
    const objects::ObjectStore& st = w.store;
    // the Empire row of the campaign list: S10_Base_Upgrade (prerequisite S10_Star_Base_1 owned, limit 1 for all allies)
    CHECK(g.build_check(st, 0, base, up) == 0 && g.buildable(st, 0, base, up));
    // not in the Empire row (S10_Tech_Upgrade is listed for Underworld), no price, no build time, no queue: 1
    CHECK(g.build_check(st, 0, base, tech) == 1);
    CHECK(g.build_check(st, 0, base, ti(d, "S10_Free_Upgrade")) == 1 && !g.type_priced(ti(d, "S10_Free_Upgrade")));
    CHECK(g.build_check(st, 0, base, ti(d, "S10_Instant_Upgrade")) == 1 && !g.type_priced(ti(d, "S10_Instant_Upgrade")));
    CHECK(g.build_check(st, 0, base, ti(d, "S10_No_Queue_Upgrade")) == 1 && !g.type_buildable(0, ti(d, "S10_No_Queue_Upgrade")));
    // the enemy's builder, a dead builder unit, a type outside the battle tables, production off: 1
    CHECK(g.build_check(st, 1, base, up) == 1);
    const objects::ObjectId dead = w.unit("S10_Star_Base_1", 0, false);
    CHECK(g.build_check(st, 0, dead, up) == 1);
    w.host.tables.erase(std::find(w.host.tables.begin(), w.host.tables.end(), static_cast<uint32_t>(up)));
    CHECK(g.build_check(st, 0, base, up) == 1 && !g.type_buildable(0, up));
    w.host.tables.push_back(static_cast<uint32_t>(up));
    // an ally's builder offers its own faction's row; the prerequisite is the ordering player's: 4 without a star base
    const objects::ObjectId ally_base = w.unit("S10_Star_Base_1", 2);
    for (const objects::ObjectId id : {base, dead}) w.store.destroy(w.store.find(id));
    w.host.unit_list[0].second = false;
    CHECK(g.build_check(st, 2, ally_base, up) == 0);
    CHECK(g.build_limits(st, 0, up) == 4 && g.build_check(st, 0, ally_base, up) == 4);
    // #697 (0x288b80): a missing prerequisite leaves the type off the bar
    CHECK(!g.bar_listed(st, 0, up) && g.bar_listed(st, 2, up));
    // Build_Limit_Current_For_All_Allies 1: an S10_Base_Upgrade of the ally, or a queued one, reaches it (5)
    const auto upi = static_cast<int32_t>(up);
    w.host.prod->enqueue(2, ally_base, upi, 1.0f, 0, 0);
    CHECK(g.build_check(st, 2, ally_base, up) == 5);
    // #697: reached through the queued order only, the type stays on the bar (disabled); a live one takes it off
    CHECK(g.build_limits(st, 2, up, nullptr, false) == 0 && g.bar_listed(st, 2, up));
    const objects::ObjectId live_up = w.unit("S10_Base_Upgrade", 2);
    CHECK(g.build_limits(st, 2, up, nullptr, false) == 5 && !g.bar_listed(st, 2, up));
    w.store.destroy(w.store.find(live_up));
    // #697: the Next_Upgrade_Level_Type chain - an owned later level takes the type off the bar (the owner's only)
    const objects::TypeIndex nq = ti(d, "S10_No_Queue_Upgrade");
    CHECK(g.bar_listed(st, 2, nq));
    const objects::ObjectId next_level = w.unit("S10_Land_Upgrade", 2);
    CHECK(!g.bar_listed(st, 2, nq) && g.bar_listed(st, 0, nq));
    w.store.destroy(w.store.find(next_level));
    CHECK(g.bar_listed(st, 2, nq));
    // Build_Limit_Lifetime_For_All_Allies 1 (S10_Tech_Upgrade, the Underworld row): the galactic built count reaches it
    const objects::ObjectId under_base = w.unit("S10_Star_Base_1", 1);
    CHECK(g.build_check(st, 1, under_base, tech) == 0);
    w.host.players[1].built = {{static_cast<uint32_t>(tech), 1}};
    CHECK(g.build_check(st, 1, under_base, tech) == 5);
    std::printf("  build check: ok\n");
}

void test_builders(const Data& d) {
    World w(d);
    const BattleHangarGlue g(w.host);
    for (int32_t p : {0, 1, 2}) w.unit("S10_Star_Base_1", p);
    w.unit("S10_Star_Base_1", 0, false);  // a dead unit record: never a builder
    w.unit("S10_Frigate", 0);             // lists nothing
    std::vector<objects::TypeIndex> all;
    for (size_t t = 0; t <= d.types.size(); ++t) all.push_back(static_cast<objects::TypeIndex>(t));
    BattleHangarGlue::RowCache rows;
    size_t listed = 0;
    for (int32_t p = -1; p < 3; ++p) {
        std::vector<std::vector<objects::ObjectId>> got;
        g.builders(w.store, p, all, got, &rows);
        CHECK(got.size() == all.size());
        const BattleHangarGlue::TypeCounts counts = BattleHangarGlue::type_counts(w.store);
        for (size_t i = 0; i < all.size() && i < got.size(); ++i) {
            std::vector<objects::ObjectId> want;
            if (p >= 0)
                for (const objects::ObjectHandle h : w.store.owned_by(p))
                    if (w.store.active(h) && g.build_check(w.store, p, w.store.id(h), all[i]) != 1) want.push_back(w.store.id(h));
            std::sort(want.begin(), want.end());
            CHECK(got[i] == want);
            for (const objects::ObjectId id : want) CHECK(g.build_limits(w.store, p, all[i], &counts) == g.build_check(w.store, p, id, all[i]));
            listed += want.size();
        }
    }
    std::printf("  builders: %zu (player, type, builder) listed\n", listed);
    CHECK(listed > 0);
}

// #327 t05 (0x595650 [H]): launches around one point fill the rings (at most 1 + 4 x 8 spots, 100 units apart); then no
// spot is free and nothing more is created there.
void test_ring_spot() {
    const Vec3 c{500.0f, -300.0f, 20.0f};
    std::vector<Vec3> occupied;
    Vec3 at;
    CHECK(BattleHangarGlue::ring_spot(c, occupied, at) && at.x == c.x && at.y == c.y && at.z == c.z);
    uint32_t created = 0;
    for (int i = 0; i < 60; ++i) {
        if (!BattleHangarGlue::ring_spot(c, occupied, at)) {
            CHECK(at.x == c.x && at.y == c.y);  // no spot: the flyout point itself
            continue;
        }
        occupied.push_back(at);
        ++created;
    }
    bool apart = true;
    for (size_t i = 0; i < occupied.size(); ++i)
        for (size_t j = i + 1; j < occupied.size(); ++j) {
            const float dx = occupied[i].x - occupied[j].x, dy = occupied[i].y - occupied[j].y;
            apart = apart && dx * dx + dy * dy >= 100.0f * 100.0f;
        }
    // a unit just off the centre blocks the r = 0 spot: the first spot of ring 1 (k = 0: +200 on x)
    const std::vector<Vec3> one{Vec3{c.x + 50.0f, c.y, c.z}};
    CHECK(BattleHangarGlue::ring_spot(c, one, at) && at.x == c.x + 200.0f && at.y == c.y);
    std::printf("  ring spot: %u ships placed around the flyout point (%d launches)\n", created, 60);
    CHECK(created == 33 && apart);
}

// ---- #882: BattleHangarWorks (the writes) ----

bool logged(const FakeHost& h, const std::string& want) { return std::find(h.log.begin(), h.log.end(), want) != h.log.end(); }
std::string line(const char* fmt, long long a = 0, long long b = 0, long long c = 0) {
    char buf[160];
    std::snprintf(buf, sizeof buf, fmt, a, b, c);
    return buf;
}
long long kind(PresentationEventKind k) { return static_cast<long long>(k); }

struct Works {
    BattleHangarState s;
    tactical::hangar::ContentsSystem contents;
    BattleHangarWorks w;
    explicit Works(World& world) : w(world.host, s, BattleHangarSystems{&contents, world.host.prod.get(), nullptr, nullptr}) {
        s.tech_bonus.assign(world.host.players.size(), 0);
    }
};

void test_production_command(const Data& d) {
    World w(d);
    Works k(w);
    using R = commands::RejectReason;
    using O = BattleHangarWorks::ProductionOrder;
    const objects::ObjectId base = w.unit("S10_Star_Base_1", 0), ally_base = w.unit("S10_Star_Base_1", 2);
    const auto up = static_cast<uint32_t>(ti(d, "S10_Base_Upgrade")), land = static_cast<uint32_t>(ti(d, "S10_Land_Upgrade"));
    const auto loc = static_cast<uint32_t>(base), ally_loc = static_cast<uint32_t>(ally_base);
    // a bad location, a type outside the builder's row, too few credits: refused, nothing charged or recorded
    CHECK(k.w.production_command(w.store, 0, O{commands::kNoObject, false, 0, up}, false) == R::InvalidTarget);
    CHECK(k.w.production_command(w.store, 0, O{loc, false, 0, static_cast<uint32_t>(ti(d, "S10_Tech_Upgrade"))}, false) == R::NotAllowed);
    w.host.credit[0] = 30.0f;
    CHECK(k.w.production_command(w.store, 0, O{loc, false, 0, up}, false) == R::CannotAfford);
    CHECK(w.host.log.empty() && k.s.order_cost.empty() && !k.s.used && !k.s.prod_used);
    // a human pays the price at the order; the build time is seconds x Tactical_Build_Time_Multiplier x the AI multiplier x
    // the corruption factor (1 s x 2 x 1.5 = 90 frames)
    w.host.credit[0] = 300.0f;
    w.host.time_mult = 2.0f;
    w.host.corruption = 1.5f;
    CHECK(k.w.production_command(w.store, 0, O{loc, false, 0, up}, false) == R::None);
    CHECK(w.host.credit[0] == 260.0f && logged(w.host, line("credits %lld %lld", 0, -40)));
    CHECK(k.s.order_cost.size() == 1 && k.s.order_cost[0].cost == 40.0f && !k.s.order_cost[0].ai && k.s.prod_used && k.s.used);
    const tactical::hangar::BuildOrder human = w.host.prod->queue(0)[0];
    CHECK(human.total_frames == 90 && human.builder == base && human.queue == 0);
    CHECK(logged(w.host, line("present %lld %lld %lld", kind(PresentationEventKind::ProductionBegin), 0, up * 1000LL + human.id)));
    // an AI order: no credit test and no charge (the plan's escrow paid); its multiplier applies (1 s x 2 x 3 x 1.5)
    w.host.ai_mult[2] = 3.0f;
    CHECK(k.w.production_command(w.store, 2, O{ally_loc, false, 0, land}, true) == R::None);
    const tactical::hangar::BuildOrder ai = w.host.prod->queue(2)[0];
    CHECK(ai.total_frames == 270 && w.host.credits(2) == 0.0f && k.s.order_cost.size() == 2 && k.s.order_cost[1].ai);
    // cancels: the index-th order of the player at that builder. The human gets the full price back; the AI the built
    // fraction (27 of 270 frames: 0.1 x 100)
    CHECK(k.w.production_command(w.store, 0, O{loc, true, 1, 0}, false) == R::InvalidTarget);
    CHECK(k.w.production_command(w.store, 0, O{loc, true, 0, 0}, false) == R::None);
    CHECK(w.host.credit[0] == 300.0f && logged(w.host, line("refund %lld %lld", 0, 40)) && w.host.prod->queue(0).empty());
    CHECK(logged(w.host, line("present %lld %lld %lld", kind(PresentationEventKind::ProductionCanceled), 0, up * 1000LL + human.id)));
    for (int i = 0; i < 27; ++i) w.host.prod->update(0);
    CHECK(k.w.production_command(w.store, 2, O{ally_loc, true, 0, 0}, false) == R::None);
    CHECK(std::fabs(w.host.credits(2) - 10.0f) < 0.01f && k.s.order_cost.empty());
    std::printf("  production commands: %zu writes\n", w.host.log.size());
}

void test_production_completion(const Data& d) {
    World w(d);
    Works k(w);
    SimRng rng(7);
    using O = BattleHangarWorks::ProductionOrder;
    const objects::ObjectId base0 = w.unit("S10_Star_Base_1", 0), base1 = w.unit("S10_Star_Base_1", 1);
    const auto tech = static_cast<uint32_t>(ti(d, "S10_Tech_Upgrade"));
    const auto frigate = static_cast<int32_t>(ti(d, "S10_Frigate"));
    // S10_Tech_Upgrade (the Underworld row, 2 s): a DUMMY_UPGRADE object of the player in the builder's contents, its
    // abilities, the planet's upgrade record; Tactical_Build_Increments_Tech_Level raises the owner's tech by one
    CHECK(k.w.production_command(w.store, 1, O{static_cast<uint32_t>(base1), false, 0, tech}, true) == commands::RejectReason::None);
    for (int i = 0; i < 59; ++i) k.w.production(w.store, rng);
    CHECK(k.s.upgrade_objs.empty() && k.s.order_cost.size() == 1);
    k.w.production(w.store, rng);
    CHECK(k.s.upgrade_objs.size() == 1 && k.s.order_cost.empty());
    const objects::ObjectId obj = k.s.upgrade_objs.empty() ? objects::kNoObjectId : k.s.upgrade_objs[0].id;
    CHECK(k.contents.container_of(obj) == base1 && w.store.owner(w.store.find(obj)) == 1);
    CHECK(logged(w.host, line("abilities %lld %lld %lld", obj, tech, 1)) && logged(w.host, line("track %lld %lld", 1, obj)));
    CHECK(!logged(w.host, line("done %lld %lld %lld", 1, tech, 0)));  // space: the AI claims the object
    CHECK(k.s.tech_bonus == std::vector<int32_t>({0, 1, 0}));
    // a space build of a unit: the battle's tactical spawn; in a land battle the pool record (a DUMMY_UPGRADE: the record
    // alone)
    w.host.prod->enqueue(0, base0, frigate, 0.0f, 0, 0);
    k.w.production(w.store, rng);
    CHECK(std::any_of(w.host.log.begin(), w.host.log.end(),
                      [&](const std::string& s) { return s.rfind(line("spawn %lld %lld ", frigate, 0), 0) == 0; }));
    // A space skirmish signals both completions, but only the frigate adds a reserve. Neither spawns at the station.
    w.host.log.clear();
    w.host.skirmish.skirmish = true;
    w.host.prod->enqueue(0, base0, frigate, 0.0f, 0, 0);
    w.host.prod->enqueue(1, base1, static_cast<int32_t>(tech), 0.0f, 0, 1);
    k.w.production(w.store, rng);
    CHECK(logged(w.host, line("done %lld %lld %lld", 0, frigate, 1)));
    CHECK(logged(w.host, line("done %lld %lld %lld", 1, tech, 0)));
    CHECK(std::none_of(w.host.log.begin(), w.host.log.end(), [](const std::string& s) { return s.rfind("spawn ", 0) == 0; }));
    w.host.log.clear();
    w.host.skirmish.skirmish = false;
    w.host.in_space = false;
    w.host.prod->enqueue(0, base0, frigate, 0.0f, 0, 0);
    w.host.prod->enqueue(2, base0, static_cast<int32_t>(ti(d, "S10_Land_Upgrade")), 0.0f, 0, 1);
    k.w.production(w.store, rng);
    CHECK(logged(w.host, line("done %lld %lld %lld", 0, frigate, 1)));
    CHECK(logged(w.host, line("done %lld %lld %lld", 2, ti(d, "S10_Land_Upgrade"), 0)));
    // a builder that is gone: the build is dropped (no completion event)
    const objects::ObjectId gone = w.unit("S10_Star_Base_1", 0, false);
    w.host.prod->enqueue(0, gone, frigate, 0.0f, 0, 0);
    const size_t before = w.host.log.size();
    k.w.production(w.store, rng);
    CHECK(w.host.log.size() == before);
    std::printf("  production completion: %zu writes\n", w.host.log.size());
}

void test_removal_and_orphans(const Data& d) {
    World w(d);
    Works k(w);
    SimRng rng(7);
    using O = BattleHangarWorks::ProductionOrder;
    const objects::ObjectId base1 = w.unit("S10_Star_Base_1", 1);
    const auto tech = static_cast<uint32_t>(ti(d, "S10_Tech_Upgrade"));
    CHECK(k.w.production_command(w.store, 1, O{static_cast<uint32_t>(base1), false, 0, tech}, true) == commands::RejectReason::None);
    for (int i = 0; i < 60; ++i) k.w.production(w.store, rng);
    CHECK(k.s.upgrade_objs.size() == 1 && k.s.tech_bonus[1] == 1);
    const objects::ObjectId obj = k.s.upgrade_objs.empty() ? objects::kNoObjectId : k.s.upgrade_objs[0].id;
    // the builder goes: its open orders are refunded, its contents are orphans (removed the next frame)
    w.host.credit[1] = 0.0f;
    const uint32_t order = w.host.prod->enqueue(1, base1, static_cast<int32_t>(tech), 1.0f, 0, 1);
    k.s.order_cost.push_back(BattleHangarState::OrderCost{order, 1, 10.0f, false});
    k.w.unit_removed(base1);
    CHECK(w.host.credit[1] == 10.0f && k.s.order_cost.empty() && w.host.prod->queue(1).empty());
    CHECK(k.s.orphans == std::vector<objects::ObjectId>({obj}) && k.contents.container_of(obj) == tactical::hangar::kNoObject);
    // a skirmish: an orphan with Tactical_Destruction_Decrements_Tech_Level lowers its owner's tech; it is removed silently
    // (abilities, upgrade record) and killed
    w.host.skirmish.skirmish = true;
    k.w.production(w.store, rng);
    CHECK(k.s.orphans.empty() && k.s.upgrade_objs.empty() && k.s.tech_bonus[1] == 0);
    CHECK(logged(w.host, line("forget %lld", obj)) && logged(w.host, line("track %lld %lld", 0, obj)) && logged(w.host, line("kill %lld", obj)));
    CHECK(!w.store.alive(w.store.find(obj)));
    // remove_silently of a battle unit: nothing beyond its contents entry (the battle's silent kill does the rest)
    const objects::ObjectId u = w.unit("S10_Frigate", 1);
    const size_t before = w.host.log.size();
    k.w.remove_silently(u, w.store);
    CHECK(w.host.log.size() == before);
    std::printf("  removal and orphans: ok\n");
}

void test_station_upgrade(const Data& d) {
    World w(d);
    Works k(w);
    SimRng rng(7);
    using O = BattleHangarWorks::ProductionOrder;
    const objects::ObjectId base = w.unit("S10_Star_Base_1", 0);
    w.host.credit[0] = 1000.0f;
    CHECK(k.w.production_command(w.store, 0, O{static_cast<uint32_t>(base), false, 0, static_cast<uint32_t>(ti(d, "S10_Base_Upgrade"))},
                                 false) == commands::RejectReason::None);
    for (int i = 0; i < 30; ++i) k.w.production(w.store, rng);
    CHECK(k.s.upgrade_objs.size() == 1);
    const objects::ObjectId up = k.s.upgrade_objs.empty() ? objects::kNoObjectId : k.s.upgrade_objs[0].id;
    // open orders of the owner and of its ally at the station follow it to the new one; the enemy's stay
    const auto land = static_cast<int32_t>(ti(d, "S10_Land_Upgrade"));
    for (const int32_t p : {0, 2, 1}) w.host.prod->enqueue(p, base, land, 1.0f, 0, 1);
    k.w.station_upgrade(w.store, base, up);
    CHECK(k.s.upgrades.size() == 1);
    const objects::ObjectId next = k.s.upgrades.empty() ? objects::kNoObjectId : k.s.upgrades[0].new_station;
    CHECK(!k.s.upgrades.empty() && k.s.upgrades[0].old_station == base && k.s.upgrades[0].owner == 0);
    CHECK(w.store.type(w.store.find(next)) == ti(d, "S10_Star_Base_2"));
    CHECK(logged(w.host, line("spawn %lld %lld %lld", ti(d, "S10_Star_Base_2"), 0, next)) && logged(w.host, line("upgrade %lld %lld", base, next)));
    CHECK(k.contents.container_of(up) == next);
    CHECK(k.s.tech_bonus == std::vector<int32_t>({1, 0, 1}));  // the owner and its ally, not the enemy
    CHECK(w.host.prod->queue(0)[0].builder == next && w.host.prod->queue(2)[0].builder == next && w.host.prod->queue(1)[0].builder == base);
    CHECK(logged(w.host, line("kill %lld", base)) && k.s.used);
    // the top level (no Next_Level_Base) and a dead station: nothing
    const size_t before = w.host.log.size();
    k.w.station_upgrade(w.store, next, up);
    k.w.station_upgrade(w.store, base, up);
    CHECK(w.host.log.size() == before && k.s.upgrades.size() == 1);
    std::printf("  station upgrade: ok\n");
}

// a Works with engine loops and the per-type tables (part 2)
struct Works2 {
    BattleHangarState s;
    tactical::hangar::ContentsSystem contents;
    tactical::hangar::EngineLoops loops;
    std::vector<int32_t> desc;
    std::vector<BattleHolsterType> holsters;
    BattleHangarWorks w;
    explicit Works2(World& world)
        : w(world.host, s, BattleHangarSystems{&contents, world.host.prod.get(), nullptr, &loops, &desc, &holsters}) {
        s.tech_bonus.assign(world.host.players.size(), 0);
    }
};

bool starts(const FakeHost& h, const std::string& prefix) {
    return std::any_of(h.log.begin(), h.log.end(), [&](const std::string& s) { return s.rfind(prefix, 0) == 0; });
}

void test_spawn(const Data& d) {
    World w(d);
    Works2 k(w);
    SimRng rng(7);
    const auto frigate = static_cast<int32_t>(ti(d, "S10_Frigate")), trooper = static_cast<int32_t>(ti(d, "S10_Trooper"));
    const Vec3 c{1000.0f, 0.0f, 0.0f}, face{1.0f, 0.0f, 0.0f};
    // a single ship: the first free ring spot (a live unit on the centre, so ring 1's first spot: +200 on x); movable
    // units are ordered
    w.host.add_unit(ti(d, "S10_Frigate"), 1, c, true);
    std::vector<objects::ObjectId> ordered;
    const objects::ObjectId ship = k.w.spawn(w.store, frigate, 0, c, face, c, true, rng, ordered, true);
    CHECK(ship != objects::kNoObjectId && ordered == std::vector<objects::ObjectId>({ship}));
    CHECK(w.store.position(w.store.find(ship)).x == c.x + 200.0f && w.store.owner(w.store.find(ship)) == 0);
    // a dead unit's position does not block a spot; an immobile ship is not ordered
    const objects::ObjectId dead = w.host.add_unit(ti(d, "S10_Frigate"), 1, Vec3{-5000.0f, 0.0f, 0.0f}, false);
    w.host.movable[dead + 1] = false;  // the next id: the ship spawned below
    ordered.clear();
    const objects::ObjectId at_dead = k.w.spawn(w.store, frigate, 0, Vec3{}, face, Vec3{-5000.0f, 0.0f, 0.0f}, true, rng, ordered, true);
    CHECK(at_dead == dead + 1 && w.store.position(w.store.find(at_dead)).x == -5000.0f && ordered.empty());
    // the rings full: a space launch creates nothing; any other spawn goes to the centre
    for (int i = 0; i < 40; ++i) {
        std::vector<objects::ObjectId> o;
        (void)k.w.spawn(w.store, frigate, 0, Vec3{}, face, Vec3{0.0f, 5000.0f, 0.0f}, true, rng, o, true);
    }
    const size_t before = w.host.log.size();
    ordered.clear();
    CHECK(k.w.spawn(w.store, frigate, 0, Vec3{}, face, Vec3{0.0f, 5000.0f, 0.0f}, true, rng, ordered, true) == objects::kNoObjectId);
    CHECK(w.host.log.size() == before);
    const objects::ObjectId centre = k.w.spawn(w.store, frigate, 0, Vec3{}, face, Vec3{0.0f, 5000.0f, 0.0f}, false, rng, ordered, false);
    CHECK(centre != objects::kNoObjectId && w.store.position(w.store.find(centre)).y == 5000.0f);
    // a company (not a space launch): the battle's squadron spawn with its members; a space launch reads Squadron_Units only
    w.host.companies[trooper] = {trooper, trooper};
    ordered.clear();
    const objects::ObjectId squad = k.w.spawn(w.store, trooper, 2, c, face, c, true, rng, ordered);
    CHECK(squad != objects::kNoObjectId && ordered.size() == 2 && logged(w.host, line("squadron %lld %lld %lld", trooper, 2, 1)));
    std::vector<int32_t> members;
    CHECK(!BattleHangarWorks::squadron_members(d.types, trooper, members) && members.empty());
    CHECK(!BattleHangarWorks::squadron_members(d.types, -1, members));
    std::printf("  spawns: %zu writes\n", w.host.log.size());
}

void test_adopt_and_engine_loops(const Data& d) {
    World w(d);
    Works2 k(w);
    SimRng rng(7);
    const objects::ObjectId a = w.unit("S10_Frigate", 0), b = w.unit("S10_Frigate", 1);
    // adopt: an engine-loop unit enters its mode (Idle on); a type without a hangar descriptor adds no carrier
    k.w.adopt(&w.store, w.host.unit_refs[a].h, a, static_cast<uint32_t>(ti(d, "S10_Frigate")), true, rng);
    k.w.adopt(nullptr, w.host.unit_refs[b].h, b, 0xFFFFFFFFu, false, rng);
    CHECK(!k.loops.requests().empty() && k.loops.requests().front().id == a && !k.s.used);
    for (const auto& r : k.loops.requests()) CHECK(r.id == a);
    k.loops.clear_requests();
    // the engine service: a fast SimpleSpace unit turns its moving loop on, a moving Walk unit too; kind 0 nothing
    w.host.engine = {{a, 1, false, 1000.0f}, {b, 0, false, 0.0f}};
    k.w.engine_service();
    const size_t moving = k.loops.requests().size();
    CHECK(moving > 0);
    for (const auto& r : k.loops.requests()) CHECK(r.id == a && r.frame == w.host.now);
    // in hyperspace: no service
    k.loops.clear_requests();
    w.host.engine = {{a, 1, true, 0.0f}};
    k.w.engine_service();
    CHECK(k.loops.requests().empty());
    std::printf("  adopt and engine loops: %zu requests\n", moving);
}

void test_saber_throw(const Data& d) {
    World w(d);
    Works2 k(w);
    const objects::ObjectId luke = w.unit("S10_Trooper", 0), gone = w.unit("S10_Trooper", 0, false);
    using S = BattleHangarState::SaberThrow;
    w.host.now = 50;
    // before the throw frame: waiting; a thrower that is gone drops its record; a projectile that fails ends the ability
    k.s.sabers = {S{luke, objects::kNoObjectId, Vec3{}, 52, 0, 3, 40.0f, 0}, S{gone, objects::kNoObjectId, Vec3{}, 50, 0, 3, 40.0f, 0},
                  S{luke, objects::kNoObjectId, Vec3{}, 50, 0, -1, 40.0f, 0}};
    k.w.saber_throw_service(w.store);
    CHECK(k.s.sabers.size() == 1 && k.s.sabers[0].serial == 0 && !starts(w.host, "saber"));
    // the throw: the projectile spawned (serial kept)
    w.host.now = 52;
    w.host.next_serial = 9;
    k.w.saber_throw_service(w.store);
    CHECK(k.s.sabers.size() == 1 && k.s.sabers[0].serial == 9 && logged(w.host, line("saber %lld %lld", luke, 3)));
    // throw + 5: SWORD_CONTROL loops; throw + 6 with the saber far: flying on
    w.host.saber_at[9] = Vec3{500.0f, 0.0f, 0.0f};
    w.host.now = 57;
    k.w.saber_throw_service(w.store);
    CHECK(logged(w.host, line("clip %lld %lld %lld", luke, 0x6d, 1)));
    w.host.now = 58;
    k.w.saber_throw_service(w.store);
    CHECK(k.s.sabers.size() == 1 && k.s.sabers[0].end_frame == 0);
    // within Catch_Dist: SWORD_CATCH and the end 11 frames later; the record goes on the end frame
    w.host.saber_at[9] = Vec3{30.0f, 0.0f, 10.0f};
    w.host.now = 60;
    k.w.saber_throw_service(w.store);
    CHECK(k.s.sabers.size() == 1 && k.s.sabers[0].end_frame == 71 && logged(w.host, line("clip %lld %lld %lld", luke, 0x6e, 0)));
    w.host.now = 70;
    k.w.saber_throw_service(w.store);
    CHECK(k.s.sabers.size() == 1);
    w.host.now = 71;
    k.w.saber_throw_service(w.store);
    CHECK(k.s.sabers.empty());
    // a saber that is gone: the ability ends at once
    k.s.sabers = {S{luke, objects::kNoObjectId, Vec3{}, 60, 4, 3, 40.0f, 0}};
    w.host.now = 80;
    k.w.saber_throw_service(w.store);
    CHECK(k.s.sabers.empty());
    std::printf("  Saber_Throw: ok\n");
}

}  // namespace

ALAMO_TEST_MAIN("alamo_sim_hangar_glue_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_temp_prefix = "alamo_sim_hangar_glue_tests";
    auto d = make_data({.prod = true});
    std::printf("#822 hangar glue: queues and tech\n");
    test_queues_and_tech(*d);
    std::printf("#822 hangar glue: the build check\n");
    test_build_check(*d);
    std::printf("#822 hangar glue: builders\n");
    test_builders(*d);
    std::printf("#327 t05: ring spots around a flyout point\n");
    test_ring_spot();
    std::printf("#882 hangar works: production commands\n");
    test_production_command(*d);
    std::printf("#882 hangar works: production completion\n");
    test_production_completion(*d);
    std::printf("#882 hangar works: removal and orphans\n");
    test_removal_and_orphans(*d);
    std::printf("#882 hangar works: station upgrade\n");
    test_station_upgrade(*d);
    std::printf("#882 hangar works: spawns\n");
    test_spawn(*d);
    std::printf("#882 hangar works: adopt and engine loops\n");
    test_adopt_and_engine_loops(*d);
    std::printf("#882 hangar works: Saber_Throw\n");
    test_saber_throw(*d);
    if (g_fail) {
        std::printf("%d check(s) FAILED\n", g_fail);
        return 1;
    }
    std::printf("alamo_sim_hangar_glue_tests: all passed\n");
    return 0;
}
