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

#include "battle_test_fixture.hpp"
#include "alamo/sim/battle_hangar_glue.hpp"
#include "alamo/tactical/hangar/contents.hpp"

namespace {

struct FakeHost final : BattleHangarHost {
    const Data* d = nullptr;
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
    objects::ObjectId unit(const char* type, int32_t owner, bool live = true) {
        objects::SpawnParams sp;
        sp.type = ti(*d, type);
        sp.owner = owner;
        sp.facing = Vec3{1.0f, 0.0f, 0.0f};
        const objects::ObjectId id = store.id(store.create(sp));
        host.unit_list.emplace_back(id, live);
        return id;
    }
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
    // Build_Limit_Current_For_All_Allies 1: an S10_Base_Upgrade of the ally, or a queued one, reaches it (5)
    const auto upi = static_cast<int32_t>(up);
    w.host.prod->enqueue(2, ally_base, upi, 1.0f, 0, 0);
    CHECK(g.build_check(st, 2, ally_base, up) == 5);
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

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_temp_prefix = "alamo_sim_hangar_glue_tests";
    auto d = make_data(false, false, false, false, true);
    std::printf("#822 hangar glue: queues and tech\n");
    test_queues_and_tech(*d);
    std::printf("#822 hangar glue: the build check\n");
    test_build_check(*d);
    std::printf("#822 hangar glue: builders\n");
    test_builders(*d);
    std::printf("#327 t05: ring spots around a flyout point\n");
    test_ring_spot();
    if (g_fail) {
        std::printf("%d check(s) FAILED\n", g_fail);
        return 1;
    }
    std::printf("alamo_sim_hangar_glue_tests: all passed\n");
    return 0;
}
