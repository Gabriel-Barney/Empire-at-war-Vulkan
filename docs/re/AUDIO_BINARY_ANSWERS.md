# Audio: conversation managers, the Miles 3D distance setup, planet destruction activation (#330)

Source: the Ghidra export of StarWarsG.exe (x64, RVAs below). Evidence tags as in the other docs/re files. Answers the
three open questions of #330, which were split out of #62 (legacy docs/re/AUDIO.md §1.7, §8).

## 1. The conversation managers

Neither manager is a general conversation system.

**TheSpeechConversationManager** (`0x140b2b3a8`, init `0x3226e0`) sequences only the Hero Clash dialogue [H]:

- **Name table:** `0x140a17260`, read in order: `Hero_Clash_Obiwan_Vader__Vader_01`, `..._Obiwan_01`, and so on up to `_04`, then
  NULL.
- **State:** the state is `0x140a17250`, with these values:

  | Value | Meaning |
  | --- | --- |
  | 0 | idle |
  | 1 | first line of a pair |
  | 2 | second line |
  | 3 | pair done, waiting for the next round |
  | 4 | table exhausted |
  | −1 | shut down |

  The table index is `0x140b2b398`, and the current SpeechEvent is `0x140b2b3a0`.
- **Start `0x3225a0`:**
  - Its only caller is a MeleeHeroClash step, `0x6ad230` [M].
  - It kills every playing and queued speech line (`0x321830(&SpeechEventManager, 1)`).
  - It then queues `table[index++]` (`0x320a50` name lookup, `0x321170` queue) and sets state 1. A name the lookup
    does not find resets the state and the index to 0 (here and in the callback).
- **No per-frame step:** a speech-done callback (`0x322400`, registered at init) moves the state on.
  - The end of the first line queues the next one (state 2).
  - The end of the second line moves to state 4 when the next table entry is NULL, and to state 3 otherwise. State 3
    waits for the next clash round, which calls `0x3225a0` again.
- **Queries:** `0x3223f0` is true while a pair plays (state 1 or 2). `0x3223c0` is true while lines remain; `0x6ac1b0`
  uses it to pick the talking clash mode.
- **Reset `0x322780`:** kills all speech and zeroes the state. It runs on mode changes and loads.
- **Pause / resume:** `0x320780` / `0x320790`, on WM_ACTIVATEAPP (`0x60c60`).
- **No queue rules:** there is no queue of conversations and no priority comparison. A start replaces everything
  [H for the code that exists, M that nothing else does it].

**TheSFXConversationManager** (`0x140b2b2f0`) is a stub [H]. It has only init (`0x320760`), pause / resume, shutdown
(`0x3207a0`) and reset (`0x3207c0`), and nothing starts a conversation on it.

The two "indirect step-14 managers" in the frame function `0x5d990` are these two. Both are called through guarded
indirect calls to an empty update [M].

**The port:** `audio::ConversationPlayer` keeps its [port] queue and priority rules. Retail has no such rules to follow,
and only `cancel_all` is called today. The hero-clash dialogue is not ported; it is a follow-up issue.

## 2. The Miles 3D distance setup

- **Per sample** (`0x22a500`, the 3D start) [H]:
  - `min = max(1, Volume_Saturation_Distance (SFXEvent +0xdc) × the mode scale (+0x1024))`;
  - then `AIL_set_sample_3D_distances(S, max = 15000.0, min)`.
- **Rolloff:** `0x21d0b0` calls `AIL_set_3D_rolloff_factor(driver, f)` [H]. The mode scales come from the Audio
  GameConstants [M]:

  | Mode | Setter | Min-distance scale | Rolloff factor |
  | --- | --- | --- | --- |
  | Land | `0x3b86c0` | `Audio_Land_3D_Saturation_Distance_Mod` | `Audio_Land_3D_Rolloff_Distance_Mod` |
  | Galactic | `0x4b2330` | `Audio_Galactic_3D_Saturation_Distance_Mod` | `Audio_Galactic_3D_Rolloff_Distance_Mod` |
  | Space | `0x4d7ce0` | `Audio_Space_3D_Saturation_Distance_Mod` | `Audio_Space_3D_Rolloff_Distance_Mod` |

  The mode exits (`0x3b7aa0`, `0x4b1fb0`, `0x4d7540`) set both back to 1.0 [H].
- **No distance factor:** `AIL_set_3D_distance_factor` is not imported [H].
- **Listener:** `0x21caf0` sets the listener position, forward and up vectors every frame [H].
- **The law:** Miles applies its own inverse distance law, `gain = min / (min + rolloff × (d − min))`, at full volume
  inside min [M: the binary only sets the inputs; a capture or the MSS documentation would confirm the curve]. What
  Miles does past the 15000 maximum is Miles behaviour, not in the binary [L].

**The port:** `AudioSystem::attenuation` already uses these inputs and this law. Past the maximum it is silent [L].

## 3. The planet destruction activation presentation

- `0x707b90` is PlanetIncomeBonusAbility's activate, not planet destruction [M]. It uses +0x178 / +0x17c / +0x180 /
  +0x188, the income-modifier fields.
- `0x707670` is the activate of Planet_Destruction_Ability [M].
  - When an object on the planet blocks the shot, it plays `SFXEvent_GUI_Negative_Feedback` 2D to the local player and
    refuses.
  - Otherwise it ends with `0x48e4d0(ability, user, planet)` [H].
- `0x48e4d0` reads its fields from the ability [H for the code, M for the field names]:
  - **The user:**
    - the owner light effect (+0xb0..), when the user runs none;
    - Owner_Particle_Effect (+0x100) on the first bone from +0x108 that exists, else `ROOT`;
    - **SFXEvent_Activate** (+0x148): 2D when Is_2D (`0x2d5290`), else 3D on the user (`0x2d5320`).
  - **The target:** the target light effect, the target particle (+0x128 on a bone from +0x130), and
    **SFXEvent_Target_Affected** (+0x158), 2D when Is_2D, else 3D on the planet.
- Before the presentation, 0x707670 destroys the planet (`0x3f76c0`) and, when the human-player gate
  (`(*0x140b15418)+0xf8`, `0x3464b0(.., 7, owner)`) passes, raises `0x343b90(.., {7, owner, 30})`: the victory claim 7
  with its 30-cycle countdown, which the port already has (`GalacticSim::super_weapon_destroy_planet`, claim 7) [M].

**The port:** a successful Planet_Destruction apply raises `GalacticEventKind::SpecialPresented`. This is
presentation only: no story event, since `0x707670` calls no `0x3284c0`. The game plays SFXEvent_Activate on the shooter
and SFXEvent_Target_Affected on the planet through the same `GameAudioHost::galactic_ability_effect` as the other
galactic abilities.

### 3.1 The rest of 0x48e4d0 (#331)

- **Is_2D** is the SFXEvent's own flag at +0x2a (`Is_2D`, field table: +0x29 is `Is_3D`) [H]. Set: `0x2d5290(event)`,
  2D with no object. Clear: `0x2d5320(event, object)`, on the object. Both sounds take the same branch.
- **The light effects** [H for the code]: `0x48e4d0` starts the owner's when the ability's type (+0xb0) is set and the user's
  colour-effect record (+0x1a8) is null or idle (`+8 == 0`); `0x48e880` does the same for the target with +0xd4..+0xf4.
  Each writes colour (+0xb4 / +0xd8), colour 2 (+0xc0 / +0xe4), duration (+0xcc / +0xf0) and pulse count (+0xd0 / +0xf4)
  through `0x3a8b70 / 0x3a8b40 / 0x3a8ba0 / 0x3a8bc0`, then starts it (`0x39f2a0`). These are the tactical object light
  pulses (`render::LightPulse`, MCX4_PRES_RE_ANSWERS_2 Q7): a pulse on the model's colour multiplier.
- **The particles** (`0x48e6b0(ability, object, particle type, bone list)`) [H for the code]: nothing without an object
  or a type. When the object has a model (+0x2a0), the first name in the list that the model has is the bone. Otherwise
  the bone is `"ROOT"` (0x544f4f52). `0x38d230` spawns the Particle object at the parent (`0x29f810`). It looks the bone
  up again (none: index 0) and attaches the particle there (`0x38d320`, zero offset).
- `0x38d320` sets the child's local scale to child Scale_Factor / parent Scale_Factor (+0x658 of each type, or +0x40 of
  an override record) [M]. So the attached particle keeps its own scale at the bone.
- The vanilla FoC data sets a galactic visual on two abilities only: `Death_Star_Planet_Destruction` and
  `IG88_Hack_Death_Star` both carry `Target_Particle_Effect` Planet_Explosion_Galactic (`p_explosion_empire_small00.alo`,
  `Particle_Lifetime_Frames` 30). The Death Star's ability also has an empty `Target_Particle_Bone_Name`. No galactic
  ability sets a light effect or an owner particle.

**The port** (#331, `game::galactic_ability_fx`, `GalacticView`):

- The Is_2D branch is ported for the galactic sounds. The tactical `ability_effect` keeps its [port] 2D-attached play.
- The target light pulses the planet model: `GalacticSceneBuilder::set_light_pulses`. A running pulse is kept
  (`render::start_light_pulse`, the "runs none" gate). The selected planet's colour cycle wins over a pulse [M].
- The target particle is a one-shot system at `planet_attach_transform`: the first listed bone the planet model has,
  else ROOT, in the particle's own scale. Its system is released after the particle type's `Particle_Lifetime_Frames`
  (30 Hz; [port] 30 when unset, the tactical default), so it stops spawning and its particles finish.
- [port] tier 3: the owner light pulses the hero, which the galactic map never draws (an orbiting hero is a HUD
  button), so nothing shows it. The owner particle plays at the planet's ROOT, where the port's hero sits; it has no
  galactic model to carry the bone.
- Not covered here: GameConstants `Sabotage_Particle_Effect` and `Hack_Super_Weapon_Particle_Effect`. Other functions
  read them, not `0x48e4d0`.

## 4. What ends a hero-clash talking exchange (#655)

Answers the one open question of #655: the end of a talking exchange (mode 4) follows **real audio playback**, polled
once per main-loop frame. It is not a fixed duration or a frame count [H].

**The dispatch.** The speech-done list `0x140b2b378` is the `DynamicVectorClass<void(*)(SpeechEventClass const*)>` at
SpeechEventManager (`0x140b2b300`) +0x78; the array is at +0x80 and the count at +0x88 (ctor `0x3207e0`) [H].

- Three callbacks are registered: `0x322400` (the clash dialogue, `0x3226e0`), then `0x32e230` and `0x107ed0` (the
  init chain right after "TheSFXConversationManager.System_Initialize") [H].
- The only code that walks the list is `0x321dc0`, SpeechEventManager System_Update [H]. It does two things to the
  queue's front entry (`{event, playing flag +8, language +0xc, stream handle +0x10, file index +0x14}`):
  1. **Playing:** it polls `0x22ccf0(&0x140a7dfe0, handle)`. That returns true only while
     `AIL_stream_status(stream) == 4` (SMP_PLAYING) [H for the code, M for the Miles constant]. While true, it returns.
     Otherwise it logs "Speech stream ended naturally (System_Update)", removes the entry and calls every callback with
     the event (re-entry guard `0x140b2b390`) [H].
  2. **Not started:** it picks one of the event's files with `0x1ffb40(&0x140a13e20, ..)` (the unsynced UI random,
     not the sim one `0x140a13e24` that `0x6ad230` uses), builds `Data\Audio\Speech\<language>\<file>` (the language
     table `0x140a14190` indexed by +0xc; a non-zero language localizes the name, `0x200240`) and starts it with
     `0x22ca30` (Miles `AIL_open_stream` / `AIL_start_stream`) [H].
- `0x321dc0` is called from the frame function `0x5d990` once per main-loop iteration, after the game-logic update
  (`0x2c2910` / `0x2c0c70`). It is not a sim-tick job. It runs only while `0x1409cf314` is set (cleared on
  WM_ACTIVATEAPP deactivate, `0x60c60`) and while the manager's pause count (+4) is 0 [H].
- The time stamp written into each stream (`timeGetTime()`, `0x22ca30`) is not read by the speech path [H for
  `0x321dc0`].

**So a talking exchange lasts** [H by the code, M for the frame order]:

- line 1's playback, plus one main-loop frame to start line 2 (the callback only queues it, `0x321170`), plus line 2's
  playback;
- and then until the next sim step of `0x6ad230` sees state 3 / 4 (`0x3223f0` false).
- The length depends on the machine's frame rate, the speech language, the file variant (unsynced random) and Miles
  stream timing.
- **The queue is FIFO and shared with all other speech** [H]. The start `0x3225a0` kills every other line first. A
  line queued while line 1 plays (an advisor line, for one) plays before line 2 does, and so lengthens the exchange.
  That other speech can be local to one player [M, not traced].

**When the line cannot play** [H unless marked]:

- `0x22ca30` returns -1 when the stream manager has no Miles driver (`*this == 0` or driver +0xff0 == 0), when its
  enable byte (+8) is 0, when the stream limit is full of higher-priority streams, or when `AIL_open_stream` fails (a
  missing file [M: the Miles behaviour]). `0x321dc0` then calls every callback at once and drops the entry.
- So with no sound device, audio off or a missing file, each line ends one main-loop frame after it is queued. The
  exchange ends after about two frames (one or two sim steps). **It does not hang.**
- A stream evicted by a higher-priority one is no longer found by `0x22ccf0`, so it counts as ended [H].
- When TheSpeechEventManager is not initialized, the name lookup `0x320a50` fails. `0x3225a0` then sets state 0 and
  the exchange ends on the next step. Talking then repeats every other exchange, one step each, which is what the
  port's stub does today [H].
- **It can stall** while the window is inactive: `0x5d990` skips `0x321dc0` and the manager's pause count is raised.
  The game-pause paths `0xa2fe0` / `0xa3b80` / `0x31f870` also raise it. If the sim keeps running (multiplayer), the
  talking exchange holds until the window is active again [H for the skip, M for the sim running on].
- A killed line (`0x321830`) never calls the callbacks. It goes to the story "killed name list" (`0x140b15418` +0xa0)
  instead [H].

**Multiplayer** [H for the references]: nothing treats the conversation state as sync state. Only `0x3223c0`,
`0x3223f0`, `0x322400`, `0x3225a0`, `0x3226e0`, `0x322730`, `0x322780`, `0x6ac1b0`, `0x6ad230` and the static init
`0x7ef6a0` read or write `0x140a17250` / `0x140b2b398` / `0x140b2b3a0`. No save, CRC or network code reads them.
Since the talk state gates a synced draw (`0x6ac1b0`) and the exchange timing, a flag-Yes mod in retail multiplayer
can desync [M, inferred; not observed].

**For the port** [port]: retail has no deterministic rule to copy. A port that keeps docs/SIMULATION.md's rules needs
the line state (state, index) in the sim, and a line length taken from data, not from the audio host. One such rule is
the length of the event's first file (sample frames / sample rate, read from game data at load) rounded up to 30 Hz
ticks, plus one tick between the two lines. A missing file or a failed read would give one tick per line.

## 5. The corruption talking head: the galactic "External Hologram" (#331)

Source: the FoC retail decompilation (`corruption__StarWarsG.exe`). Addresses are image offsets.

- `0x371650` returns the type's `Corruption_N_Success_Bink_Hologram_Name` for corruption kind N (+0x2530 / +0x26d0 /
  +0x2870 ...). `0x371370` returns `Corruption_N_Failure_Bink_Hologram_Name` (+0x2578 ...) [H].
- There are two callers. `0x28bf10` handles a corruption battle's end: the success pair when the local player is the
  corrupter, the failure pair when the local corrupter lost. `0x52bf50` handles direct corruption. Both test the planet
  behaviour's +0x2e4 flag first and then call `0x362510(galactic mode, speech, bink)` [H].
- `0x362510` stores the pair only if nothing is pending or running: +0x2d8 speech, +0x2e0/+0x2f0 the Bink name, +0x2d4
  the running speech id. Otherwise the pair is dropped [H].
- `0x3639d0`, the galactic mode's frame update, logs the "External Hologram" strings [H]:
  - While a pair is running and its speech is no longer pending (`0x320d50`), it stops the Bink (`0x30ac40`) and
    clears the state.
  - It acts on a pending pair only while `DAT_140a785a8` is 0. That is read as "no modal dialog open" [M].
  - If another speech is current (`0x320c80`), the pair is aborted.
  - Otherwise it queues the speech (`0x321170`) and plays the Bink looping with `0x2fc7a0(name, 1)` on
    `DAT_140b27f60`. That object is the command bar's advisor movie slot, the one the story's `*_Loop` talking heads
    and the tactical intro movie use [H].
  - It also shows a subtitle line [M], which the port does not show.
- The +0x2e4 flag is set by story reward `ENABLE_GALACTIC_CORRUPTION_HOLOGRAM` (0x8c): param1 is the planet and param2
  is passed through `atoi`, so 0 turns it off [H]. The planet behaviour's constructor `FUN_1404b54f0` sets it to 1 [M].
  The Underworld campaign turns it off and on again for Honoghr_Story, Shola, Mandalore_Story and Kuat.
- In the vanilla FoC `PLANETS.XML`, every corruption speech slot has a Bink: 144 slots, none without one.
- So the speech and the head are gated together by the hologram flag. Before #331 the port played the success and
  failure speech on its own, whatever the flag.

**The port** (`game::ExternalHologram`, `App::hologram_step`, `GameAudioHost::corruption_bink`):

- `offer` is `0x362510`. `update` is `0x3639d0`'s state machine, called on every galactic frame, story or not. The
  modal test is `ui_.gui.has_focus()`.
- The Start action queues the line (`GameAudioHost::hologram_speech`, a ticket) and opens the Bink looping on the
  advisor slot. The Stop action fires when the ticket is no longer pending, and it stops the slot only if it still
  plays the hologram's movie.
- [port] A pair with an empty Bink is refused. The vanilla data has none.
- [port] A story dialog's movie already on the slot keeps it. The line still plays.
- [port] The flag is kept in the story presenter's hologram set as "!PLANET" for a disabled planet, so the presenter's
  save version does not change. A planet with no reward is on, the constructor default.
- The Commencing line (`0x52bf50`'s other speech) is not a hologram pair and plays as before.
