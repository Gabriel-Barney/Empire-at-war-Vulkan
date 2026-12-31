#include "alamo/game/battle_orders.hpp"

#include <algorithm>
#include <charconv>

#include "alamo/game/game_session.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/tactical_battle.hpp"

namespace alamo::game {

namespace cmd = alamo::commands;

// the orders go through TacticalBattle::apply_order, the battle's one validate-and-apply entry (the AI's orders
// it does not shape itself go there too); this layer keeps the human-only parts: which events the order hook routes, and
// the diagnostics counters.
cmd::RejectReason route_battle_order(sim::CampaignBattles& battles, sim::SimHost& host, uint8_t player, const cmd::EventData& ev,
                                     const std::vector<objects::ObjectId>& selection, BattleOrderStats* stats) {
    using R = cmd::RejectReason;
    using T = cmd::EventType;
    sim::TacticalBattle* battle = battles.battle();
    sim::TacticalMode* tm = host.tactical();
    if (!battle || !tm || battle->finished()) return R::Unhandled;
    const T t = ev.type();
    const bool move = t == T::MoveToPosition || t == T::MoveToPositionFacing || t == T::MoveToRay || t == T::MoveToRayFacing ||
                      t == T::Facing || t == T::MoveToObject || t == T::Escort;
    if (!move && t != T::Attack && t != T::StopMovement && t != T::Reinforce && t != T::Retreat) return R::Unhandled;
    const R r = battle->apply_order(*tm, player, ev, selection, host.random().synced());
    if (stats) {
        if (r == R::None) ++stats->routed;
        else ++stats->rejected;
        if (r == R::None) {
            if (move) ++stats->moves;
            else if (t == T::Attack) ++stats->attacks;
            else if (t == T::StopMovement) ++stats->stops;
            else if (t == T::Reinforce) ++stats->reinforcements;
        }
    }
    return r;
}

namespace {

// Wire format of the CH extension. The opcode is followed by the arguments in little endian.
enum class Cheat : uint8_t { Credits = 1, Spawn = 2, Invulnerable = 3, Win = 4, Lose = 5, Environment = 6 };

bool valid_type_name(std::string_view name) {
    return !name.empty() && name.size() <= 255 && std::ranges::none_of(name, [](unsigned char c) { return c <= ' '; });
}

bool spawn(const GameData& data, sim::TacticalBattle& battle, sim::TacticalMode& mode, int32_t player, std::string_view name) {
    objects::SpawnParams p;
    p.type = data.types.resolve_name(name);
    if (p.type >= data.crules.types.size() || !data.types.resolved(p.type)) return false;
    const auto& type = data.crules.type(p.type);
    if (type.members.empty() && !type.combatant) return false;
    p.owner = player;
    float mn[2], mx[2];
    if (sim::LiveBattleReadView(battle).map().playable_box(mn, mx))
        p.position = {(mn[0] + mx[0]) * 0.5f, (mn[1] + mx[1]) * 0.5f, 0.0f};
    if (!battle.is_space()) p.position.z = battle.ground_height(p.position.x, p.position.y);
    p.facing = {1.0f, 0.0f, 0.0f};
    const auto h = type.members.empty() ? battle.script_spawn(mode, p, true) : battle.script_spawn_company(mode, p);
    return static_cast<bool>(h);
}

}  // namespace

std::optional<commands::EventData> cheat_event(bool developer, std::string_view name, std::string_view args) {
    if (!developer) return std::nullopt;
    ByteWriter w;
    if (name == "credits" || name == "invulnerable") {
        int32_t value = 0;
        if (args.empty()) return std::nullopt;
        const auto [end, ec] = std::from_chars(args.data(), args.data() + args.size(), value);
        if (ec != std::errc{} || end != args.data() + args.size() || value <= 0) return std::nullopt;
        w.u8(static_cast<uint8_t>(name == "credits" ? Cheat::Credits : Cheat::Invulnerable)).i32(value);
    } else if (name == "spawn" && valid_type_name(args)) {
        w.u8(static_cast<uint8_t>(Cheat::Spawn)).str(args);
    } else if ((name == "win" || name == "lose") && args.empty()) {
        w.u8(static_cast<uint8_t>(name == "win" ? Cheat::Win : Cheat::Lose));
    } else return std::nullopt;
    return commands::ev::port_extension(commands::port_subtype::kCheat, w.bytes());
}

#ifdef ALAMO_DEV_TOOLS
commands::EventData environment_cheat(int32_t index) {
    ByteWriter w;
    w.u8(static_cast<uint8_t>(Cheat::Environment)).i32(index);
    return commands::ev::port_extension(commands::port_subtype::kCheat, w.bytes());
}
#endif

bool set_battle_environment(sim::TacticalBattle& battle, int32_t index) {
    return index >= 0 && static_cast<size_t>(index) < battle.map().environments.environments.size() && battle.set_environment(index);
}

bool GameSession::apply_cheat(std::span<const uint8_t> payload) {
    ByteReader r(payload);
    const auto op = static_cast<Cheat>(r.u8());
    if (op == Cheat::Credits) {
        const int32_t amount = r.i32();
        auto* mode = host_->galactic_mode();
        if (!r.ok() || !r.done() || amount <= 0 || !mode || !mode->sim()) return false;
        mode->sim()->add_credits(local_player_, static_cast<float>(amount));
        return true;
    }
    auto* battle = battles_ ? battles_->battle() : nullptr;
    auto* mode = host_->tactical();
    if (!battle || !mode || battle->finished() || battle->victory_declared()) return false;
    if (op == Cheat::Environment) {
        const int32_t index = r.i32();
        return r.ok() && r.done() && set_battle_environment(*battle, index);
    }
    if (op == Cheat::Spawn) {
        const auto type = r.str();
        return r.ok() && r.done() && valid_type_name(type) && spawn(*data_, *battle, *mode, local_player_, type);
    }
    if (op == Cheat::Invulnerable) {
        const auto id = r.i32();
        return r.ok() && r.done() && id > 0 && mode->primary().alive(mode->primary().find(id)) &&
               battle->script_invulnerable(id, true);
    }
    if (!r.ok() || !r.done()) return false;
    if (op == Cheat::Win) return battle->reward_victory(local_player_, false);
    if (op == Cheat::Lose) {
        const sim::LiveBattleReadView view(*battle);
        for (const auto& side : battle->request().forces)
            if (side.player >= 0 && view.is_enemy(local_player_, side.player))
                return battle->reward_victory(side.player, false);
    }
    return false;
}

}  // namespace alamo::game
