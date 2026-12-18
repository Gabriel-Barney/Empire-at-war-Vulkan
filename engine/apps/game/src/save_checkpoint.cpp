#include "alamo/game/save_checkpoint.hpp"

#include <utility>

#include "alamo/game/game_session.hpp"
#include "alamo/game/save_games.hpp"

namespace alamo::game {

bool patch_game_chunk_presentation(SaveFile& sf, const GamePresentationSaveData& pres, std::string* err) {
    const std::vector<uint8_t>* p = pres.has_presentation ? &pres.presentation : nullptr;
    const std::vector<uint8_t>* o = pres.has_overlay ? &pres.overlay : nullptr;
    return patch_game_chunk_v5_presentation(sf, p, pres.build_tab_space, o, err);
}

SaveCheckpointResult capture_save_checkpoint(GameSession& session, const SaveCheckpointRequest& req) {
    SaveCheckpointResult out;
    out.request_id = req.request_id;
    out.session_generation = req.session_generation;
    out.mode_instance = req.mode_instance;

    session.sync_ai_lane();
    const std::string why = session.check_save();
    if (!why.empty()) {
        out.ok = false;
        out.refused = true;
        out.err = why;
        return out;
    }

    SaveMeta meta = session.save_meta(sanitize_save_name(req.name), req.saved_at);
    meta.title = req.title;
    if (!session.save(out.file, meta, &out.err)) {
        out.ok = false;
        out.refused = true;
        return out;
    }

    out.save_tick = out.file.tick;
    out.pending_crc = session.snapshot_crc_record();
    out.has_pending_crc = !out.pending_crc.systems.empty();
    out.ok = true;
    out.refused = false;
    return out;
}

bool write_checkpoint_file(SaveCheckpointResult& cp, const GamePresentationSaveData& pres, const std::string& dir,
                           std::string_view name, std::string* path_out, std::string* err) {
    auto fail = [err](std::string msg) {
        if (err) *err = std::move(msg);
        return false;
    };
    if (!cp.ok) return fail(cp.err.empty() ? std::string("save checkpoint is not ready") : cp.err);
    const std::string path = save_path(dir, name);
    if (path.empty()) return fail("no save name");
    if (!patch_game_chunk_presentation(cp.file, pres, err)) return false;
    if (!write_save_file(cp.file, path, err)) return false;
    if (path_out) *path_out = path;
    return true;
}

}  // namespace alamo::game
