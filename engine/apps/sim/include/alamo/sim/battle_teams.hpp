#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "alamo/objects/object_store.hpp"

namespace alamo::sim {

struct BattleTeams {
    struct Container {
        objects::ObjectId id = objects::kNoObjectId;
        objects::ObjectHandle h{};
        uint32_t alive = 0;
        bool removed = false;
        bool team = false;   // battle host: a Create_Team_Type TEAM object (follows its first live member)
        uint32_t type = 0;   // battle host: the container's type
        int32_t owner = -1;  // battle host
        uint32_t squad_type = 0xFFFFFFFFu;  // S7 fighters: the company / squadron type (Squadron_Formation_Error_Tolerance)
    };

    struct TeamAttack {
        objects::ObjectId attacker = objects::kNoObjectId;   // ascending
        objects::ObjectId container = objects::kNoObjectId;  // the ordered target
        objects::ObjectId member = objects::kNoObjectId;     // combat's ordered target (the current pick)
        bool goal = false;  // the order also set the formation attack goal (AI host: Attack_Target block, §2.8)
    };

    struct AttackBlock {
        objects::ObjectId mover = objects::kNoObjectId;   // ascending
        objects::ObjectId target = objects::kNoObjectId;  // the target unit, or a TEAM container (TeamAttack)
        uint8_t flags = 0;                                // block flags: mv::kMoveFlagAttackMove for an Attack_Move
        uint32_t next = 0;                                // next check frame (order frame + 30, then every 30)
        float gx = 0.0f, gy = 0.0f;                       // recorded goal: the target's position at the last plan
        // cmb1 t06 (BKR2 Q6 [H], 0x584750): the block's last-observed target point (+0x18), rewritten at every formation
        // step from 0x583150(block, lead): the target's position while seen, frozen while hidden for the lead's owner, the
        // lead's position while stealthed against its type. Every plan, re-path and C 3 test reads it. Saved (state 18).
        float ox = 0.0f, oy = 0.0f, oz = 0.0f;
        // cmb2 t03 (BKR2 Q7 item 6 [H]): after a failed plan (0x41c1a0: F +0x1dc := now, the block kept, state 0) the frame
        // at which the plan is tried again (the first step with 2 x FPS < now - F +0x1dc: failure frame + 61); 0 = none.
        // Until then the block's checks wait. Saved (state 19).
        uint32_t retry = 0;
        // cmb2 t04 (BKT1_ATTACK_RE §1.1 / §1.3 [H]): the hard point the block names (B +0x30; -1 none): Lua
        // Attack_Target(obj, hpType) and the auto attack Push of an object with hard points (0x394610). Its position is the
        // block's goal point C (0x396ce0) and the engagement range adds 0x397780(T) instead of min(hx, hy). Saved (state 19).
        int32_t hp = -1;
    };

    struct TeamBox {
        Vec3 lo{0.0f, 0.0f, 0.0f}, hi{0.0f, 0.0f, 0.0f};
        bool any = false;
    };

    std::vector<TeamAttack> team_attacks;
    std::vector<AttackBlock> attack_blocks;
    std::vector<objects::ObjectId> team_pos_ids;
    std::vector<Container> containers;
    std::vector<int32_t> container_by_id;
    size_t containers_noted = 0;  // containers.size() the table covers (else lookups scan)
    std::vector<TeamBox> team_pos_boxes;

    // containers index of the first container with each id in [0, kContainerIds); -1 none. Derived: noted at each
    // push_back (containers only grows) and rebuilt in finalize_load. A lookup checks the entry's id and scans on a miss.
    static constexpr objects::ObjectId kContainerIds = 1 << 22;  // limit: guard direct-table ids (larger ids are scanned)

    void add_container(const Container& container) {
        containers.push_back(container);
        note_container(containers.size() - 1);
    }

private:
    void note_container(size_t i) {
        const objects::ObjectId id = containers[i].id;
        if (i == containers_noted) containers_noted = i + 1;  // noted in order (a gap keeps the table off: lookups scan)
        if (id < 0 || id >= kContainerIds) return;
        const auto k = static_cast<size_t>(id);
        if (k >= container_by_id.size()) container_by_id.resize(k + 1 + container_by_id.size() / 2, -1);
        if (container_by_id[k] < 0) container_by_id[k] = static_cast<int32_t>(i);  // keeps the first
    }

public:
    void index_containers() {
        container_by_id.clear();
        containers_noted = 0;
        for (size_t i = 0; i < containers.size(); ++i) note_container(i);
    }

    const Container* find_container(objects::ObjectId id) const {
        if (id >= 0 && id < kContainerIds && containers_noted == containers.size()) {
            const auto k = static_cast<size_t>(id);
            const int32_t j = k < container_by_id.size() ? container_by_id[k] : -1;
            if (j >= 0 && static_cast<size_t>(j) < containers.size() && containers[static_cast<size_t>(j)].id == id)
                return &containers[static_cast<size_t>(j)];
            if (j < 0) return nullptr;  // noted: none
        }
        for (const Container& ct : containers)  // container order (an id outside the table)
            if (ct.id == id) return &ct;
        return nullptr;
    }
};

}  // namespace alamo::sim
