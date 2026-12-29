// the save ledger of CampaignMissions. Every data member is listed once, by the kinds campaign_battles_ledger.hpp describes.
// tools/lint/check_battle_ledger.py (ctest alamo_sim_battle_ledger_lint) checks it against campaign_missions.hpp and the
// bodies of write_* / read_* / hash in campaign_missions.cpp.
// Order: the declaration order in campaign_missions.hpp. Read by the lint only (not compiled).
#pragma once

#define ALAMO_CAMPAIGN_MISSIONS_LEDGER(SAVED, REBUILT, DERIVED, CHECKED) \
    REBUILT(sim_, "the galaxy handed to the constructor") \
    REBUILT(cm_, "the conflict manager handed to the constructor") \
    REBUILT(rules_, "the conflict rules handed to the constructor") \
    REBUILT(log_, "CampaignBattles' log, which saves it") \
    REBUILT(battle_busy_, "CampaignBattles' answer, handed to the constructor") \
    SAVED(record_, hashed) \
    SAVED(source_, unhashed) \
    SAVED(banner_up_, hashed) \
    SAVED(resolution_, hashed) \
    SAVED(presentation_, hashed) \
    SAVED(last_invade_, unhashed) \
    SAVED(triggers_seen_, unhashed) \
    SAVED(links_seen_, unhashed) \
    SAVED(queued_, unhashed) \
    SAVED(running_, unhashed) \
    SAVED(last_corruption_, unhashed) \
    DERIVED(speech_, "#62 t05: presentation records of the corruption speech moments for the host; not kept over a load")
