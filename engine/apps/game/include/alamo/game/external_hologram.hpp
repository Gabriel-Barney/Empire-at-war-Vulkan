// #331: the galactic mode's "External Hologram" (docs/re/AUDIO_BINARY_ANSWERS.md §5): a speech event with a Bink talking
// head on the command bar's advisor slot. Retail feeds it the corruption success / failure lines
// (Corruption_N_Success_Speech_Event + Corruption_N_Success_Bink_Hologram_Name, the _Failure_ pair).
//
//   offer   0x362510(mode, speech, bink) [H]: taken only while nothing is pending or running (+0x2d8 speech, +0x2e0 the
//           Bink name, +0x2d4 the running line); refused otherwise (dropped, not queued).
//   update  the galactic mode's frame update 0x3639d0 [H for the code]:
//           1. A running line no longer queued or playing (0x320d50): the Bink stops (0x30ac40) and all is cleared.
//           2. With a pending pair and no modal dialog (DAT_140a785a8, the dialog manager's open dialog [M]):
//              another speech event playing (0x320c80) drops the pair (Abort, "another speech event is active");
//              else, with no line running, the speech is queued (0x321170) and the Bink plays looping on the advisor
//              slot (0x2fc7a0(name, 1)): Start.
//           The pending pair stays set while its line runs, so a new offer waits for the end.
// Pure state; the host owns the speech queue and the movie slot. Presentation only.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace alamo::game {

class ExternalHologram {
public:
    // [port] An empty Bink name is refused. Retail takes it, then never plays it (step 2 needs a name) and refuses every
    // later offer while it stays pending; the vanilla data pairs every corruption line with a Bink.
    bool offer(std::string_view speech, std::string_view bink);

    struct Action {
        enum class Kind : uint8_t { None, Start, Stop, Abort };
        Kind kind = Kind::None;
        std::string speech, bink;  // Start: what to queue and play; Stop / Abort: what ends
    };
    // `current` = the speech event playing now ("" none); `running_alive` = the started line is still queued or
    // playing; `modal` = a modal dialog is open. [port] Start fires once per line: retail's branch also runs while the
    // started line waits in the queue (no line playing yet), read as re-queueing the same entry [M].
    Action update(std::string_view current, bool running_alive, bool modal);

    bool running() const { return !running_.empty(); }
    const std::string& pending_speech() const { return speech_; }
    void reset();

private:
    std::string speech_, bink_;  // the pending pair (+0x2d8 / +0x2e0)
    std::string running_;        // the started line (+0x2d4)
};

}  // namespace alamo::game
