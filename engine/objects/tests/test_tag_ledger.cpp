// the compiled tag ledger (objects/tag_ledger.hpp) - lookup, states, and agreement with field_schema().
#include <string_view>

#include "alamo/objects/field_schema.hpp"
#include "alamo/objects/tag_ledger.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo::objects;
using ::alamo::test::g_fail;

ALAMO_TEST_MAIN("alamo_objects_tag_ledger_tests") {
    const auto rows = tag_ledger();
    CHECK(rows.size() > 2000);
    // Every ledger row is a descriptor row of its class.
    size_t missing = 0;
    for (const TagLedgerRow& r : rows) {
        bool found = false;
        for (const FieldSchema& f : field_schema())
            if (f.owner == r.cls && f.tag == r.tag) {
                found = r.code == f.code;
                break;
            }
        if (!found) ++missing;
        CHECK(find_tag_ledger(r.cls, r.tag) != nullptr);
        // Consumer counts are not compiled; the lint checks them against the code.
        CHECK(r.spec.empty() || r.spec.starts_with("docs/"));
        if (r.state == LedgerState::RetailUnused) CHECK(r.spec.starts_with("docs/re/"));
        if (r.state == LedgerState::OutOfScope) CHECK(r.spec.starts_with("docs/xml-scope.md"));
        if (r.state == LedgerState::Misfiled) CHECK(r.spec.starts_with("docs/re/XML_FIELD_TABLE_SEGMENTS.md"));
    }
    CHECK(missing == 0);
    // Case-insensitive lookup; class matters.
    const TagLedgerRow* speed = find_tag_ledger("gameobjecttype", "MAX_SPEED");
    CHECK(speed != nullptr && speed->tag == "Max_Speed" && speed->state != LedgerState::Unread);
    CHECK(find_tag_ledger("Faction", "Max_Speed") == nullptr);
    CHECK(find_tag_ledger("GameObjectType", "No_Such_Tag") == nullptr);
    CHECK(is_honour_gap(LedgerState::Stored) && is_honour_gap(LedgerState::Unread) && !is_honour_gap(LedgerState::Consumed));
    CHECK(std::string_view(to_string(LedgerState::Verified)) == "verified");
    CHECK(std::string_view(to_string(LedgerState::RetailUnused)) == "retail_unused" &&
          !is_honour_gap(LedgerState::RetailUnused));
    // #1709: the structure lookup reads the hit rate. The emitter's +0x898 belongs to a different type.
    const auto* rate = find_tag_ledger("GameObjectType", "SpaceAutoResolveHitRate");
    CHECK(rate && is_honour_gap(rate->state));
    const auto* size = find_tag_ledger("GameObjectType", "Size_Value");
    CHECK(size && size->state == LedgerState::RetailUnused);
    const auto* dest = find_tag_ledger("Faction", "Space_Retreat_Off_Map_Dest_Pos");
    CHECK(dest && is_honour_gap(dest->state));
    for (const char* tag : {"Battle_Pending_Message_Font", "Battle_Pending_Message_Font_Size"}) {
        const auto* font = find_tag_ledger("GameConstants", tag);
        CHECK(font && is_honour_gap(font->state));
    }
    const auto* position = find_tag_ledger("GameConstants", "Battle_Pending_Message_Pos_Y");
    CHECK(position && position->state == LedgerState::RetailUnused);
    // out-of-scope rows (hardware detection here) are settled, not honour gaps.
    const TagLedgerRow* cpu = find_tag_ledger("HardwareConfiguration", "CPUSpeed");
    CHECK(cpu != nullptr && cpu->state == LedgerState::OutOfScope && !is_honour_gap(cpu->state));
    CHECK(std::string_view(to_string(LedgerState::OutOfScope)) == "out_of_scope");
    // a segment error of the descriptor tables (MousePointer.Icon_Name is the object types' Icon_Name) is settled.
    const TagLedgerRow* icon = find_tag_ledger("MousePointer", "Icon_Name");
    CHECK(icon != nullptr && icon->state == LedgerState::Misfiled && !is_honour_gap(icon->state));
    CHECK(std::string_view(to_string(LedgerState::Misfiled)) == "misfiled");
    return ::alamo::test::report("alamo_objects_tag_ledger_tests");
}
