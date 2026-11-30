# Fleet-group HUD: UX research

**Question.** What does published UI/UX and accessibility guidance, and the way comparable strategy games present persistent groups and formation state, say about how fleet groups, fighter wings and fleet cohesion should appear in the space-battle HUD? The answer is checked against the v2 mockup: left-edge group roster, group badges on health bars, hero portraits and radar, grouped selection-bar runs with Merge / Split, capsule outline around a locked group, ghost-slot move preview, and a gold Loose / Tight / Locked cycle button.

**Date.** 2026-11-24. Research only: no code or mockups.

**Sourcing.** Each claim links the source it comes from. Tags used below:

- **[primary]**: the standard's own page, the publisher's manual, or the developer's patch notes.
- **[secondary]**: press or guide sites.
- **[community]**: fan wikis and forums.
- **[unverified]**: the primary page could not be fetched or does not state the claim.

---

## 1. General HUD and UX principles

### 1.1 Visibility of status, recognition over recall, consistency, minimalism

- Nielsen's heuristics ask for **visibility of system status** (timely feedback on what the system is doing), **recognition rather than recall** (options and information visible, not memorised), **consistency and standards** (same words and visuals for the same thing, follow conventions), **flexibility and efficiency** (accelerators such as hotkeys for experts that do not confuse novices) and **aesthetic and minimalist design** (irrelevant or rarely needed information competes with what matters). [primary] [NN/g, 10 Usability Heuristics](https://www.nngroup.com/articles/ten-usability-heuristics/)
- **Indicators vs notifications.** Indicators are passive and contextual: they belong to one element and sit next to it. Notifications describe system events and can be global. NN/g warns that indicators "introduce noise and clutter". Use them sparingly and only under specific conditions, so they keep their meaning. Passive notifications are easy to miss, so they should not carry key information alone. [primary] [NN/g, Indicators, Validations, and Notifications](https://www.nngroup.com/articles/indicators-validations-notifications/)

### 1.2 Glanceability and preattentive features

- Preattentive processing detects some visual properties in under about 200–250 ms, before an eye movement can start. Examples are hue, size, orientation, length, intensity, closure and motion/flicker. [primary] [Healey, Perception in Visualization (NCSU)](https://www.csc2.ncsu.edu/faculty/healey/PP/)
- **Conjunction limit.** A target defined by a combination of features that each also appear on distractors "normally cannot be detected preattentively". The viewer has to search serially. [primary] [Healey](https://www.csc2.ncsu.edu/faculty/healey/PP/) For the HUD, a state is glanceable only if it differs from every other state on at least one feature of its own (shape, icon or brightness), not only on a mix of colour and small text.

### 1.3 Fitts's law and screen-edge targets

- Movement time grows with distance and falls with target size; the relationship is logarithmic. With a mouse, **screen edges are effectively infinite targets** because the cursor stops at the edge, so the user does not have to slow down. The Windows bottom taskbar is the standard example. Padding helps only if users can see that a target is padded. [primary] [NN/g, Fitts's Law](https://www.nngroup.com/articles/fitts-law/)
- Put frequently used targets early in a list and close to where the action starts, for example a context menu next to its trigger. [primary] [NN/g, Fitts's Law](https://www.nngroup.com/articles/fitts-law/)

### 1.4 Hick's law

- Decision time rises with the number of choices (Hick–Hyman law). Grouping and structure can make long menus usable. [primary] [NN/g, Hick's Law video](https://www.nngroup.com/videos/hicks-law-long-menus/) Recent HCI work says the law is over-applied: when the UI supports scanning, choice time can be near-constant. [secondary] [IxDF](https://ixdf.org/literature/article/the-hick-hyman-law-an-argument-against-complexity-in-user-interface-design)

### 1.5 Gestalt grouping: common region, proximity, enclosure

- Items inside a shared boundary read as a group. A visible boundary is a "strong visual cue that can overpower" proximity and similarity. NN/g also warns that borders added "in an abundance of caution" make designs busy, and that spacing alone is often enough. Check whether the border is needed before adding it. [primary] [NN/g, Common Region](https://www.nngroup.com/articles/common-region/)

### 1.6 Progressive disclosure

- Show the few frequently needed options first and move rare ones to a secondary layer. The path to the secondary layer must be visible and clearly labelled. **Two levels is the practical maximum.** [primary] [NN/g, Progressive Disclosure](https://www.nngroup.com/articles/progressive-disclosure/)

### 1.7 Icons, labels and tooltips

- Very few icons are universally understood, so icons need **visible text labels**. Hover-only labels add interaction cost. [primary] [NN/g, Icon Usability](https://www.nngroup.com/articles/icon-usability/)
- A tooltip should explain what the control does, not repeat its name. Information needed to finish a task must not live **only** in a tooltip. [primary] [NN/g, Tooltip Guidelines](https://www.nngroup.com/articles/tooltip-guidelines/)

### 1.8 Attention, motion and peripheral alerts

- Motion pulls attention automatically through bottom-up processing, and **motion in the periphery is especially disruptive**. Overused motion leads to banner blindness. Use slow, subtle motion for background cues and fast motion only for things the user must act on. [primary] [NN/g, Animation for Attention](https://www.nngroup.com/articles/animation-usability/)
- Flashing content must not flash more than three times in any one-second period (WCAG 2.3.1). [primary] [W3C, Understanding 2.3.1](https://www.w3.org/WAI/WCAG22/Understanding/three-flashes-or-below-threshold.html)

### 1.9 Diegetic vs non-diegetic UI

- Fagerholt and Lorentzon's design space (Chalmers 2009) defines four categories:
  - **non-diegetic**: overlay elements, outside the fiction and outside the 3D space;
  - **geometric**: elements in the 3D space but not in the fiction, such as character outlines and beacons;
  - **meta-representation**: in the fiction but drawn as an overlay;
  - **diegetic**: in both the fiction and the 3D space.

  Later writers usually call the geometric category "spatial". [primary] [Fagerholt & Lorentzon, *Beyond the HUD*, §7.3](https://publications.lib.chalmers.se/records/fulltext/111921.pdf)
- The thesis concludes that for **skill-focused, competitive games** the UI "should first and foremost support decision-making". It says non-diegetic and geometric elements give "clear unambiguous information" that is hard to achieve diegetically. Its user tests found that players did not report non-diegetic elements as breaking the experience. [primary] [same, §7 and conclusions](https://publications.lib.chalmers.se/records/fulltext/111921.pdf) For an RTS, the capsule outline and ghost slots are geometric elements, and the roster and badges are non-diegetic. Both are appropriate choices.

---

## 2. Accessibility, with numbers

### 2.1 Never rely on colour alone

- Game Accessibility Guidelines (basic level): "Ensure no essential information is conveyed by a fixed colour alone". Pair colour with text, a symbol, a pattern or a distinct shape. Offer colour customisation where needed; presets for deuteranopia, protanopia and tritanopia plus a custom option are the most requested. Red/green difficulty affects about **8–10 % of males**. If only two categories must be distinguished, **orange vs blue** works for the three common deficiency types, and a light/dark difference adds margin. [primary] [GAG, colour alone](https://gameaccessibilityguidelines.com/ensure-no-essential-information-is-conveyed-by-a-fixed-colour-alone/)
- Xbox Accessibility Guideline (XAG) 103: "Color alone should never be used to represent information." Content expressed through colour needs at least one more signifier: shape, pattern, iconography or text label. If colour is the primary channel, players should be able to configure it. A greyed-out unavailable control also needs a second cue, such as a lock symbol or "Not available" text. [primary] [XAG 103](https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/103)
- WCAG 1.4.1 Use of Color states the same rule for the web. [primary] [W3C, Understanding 1.4.1](https://www.w3.org/WAI/WCAG22/Understanding/use-of-color.html)

### 2.2 Contrast ratios

| Element | Minimum ratio | Source |
| --- | --- | --- |
| Standard text and important visual elements | **4.5:1** | [XAG 102](https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/102) [primary]; [GAG contrast](https://gameaccessibilityguidelines.com/provide-high-contrast-between-text-ui-and-background/) [primary] |
| Large text and large visual elements (PC: ≥ 36 px at 1080p) | **3:1** | [XAG 102](https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/102) [primary] |
| Text on inactive elements | **3:1** | [XAG 102](https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/102) [primary] |
| UI components, **state indicators** (selected/focused) and meaningful graphics, against adjacent colours | **3:1** | [WCAG 1.4.11](https://www.w3.org/WAI/WCAG22/Understanding/non-text-contrast.html) [primary] |
| High-contrast mode, all UI elements | **7:1** | [XAG 102](https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/102) [primary] |

- **Busy 3D backgrounds.** When text sits on a non-solid background, XAG 102 measures contrast against the **lowest-contrast area** of that background. Its suggested fixes:
  - an optional solid or adjustable-opacity backplate;
  - player-chosen colours;
  - a high-contrast mode;
  - borders around elements.

  [primary] [XAG 102](https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/102)
- XAG 102 cites For Honor's team symbols as an example: a **black outline and then a white outline**, so the symbol holds up on both dark and light backgrounds. Fenyx and The Outer Worlds use outlines and opaque backplates on HUD meters. [primary] [XAG 102](https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/102) GAG advises a plain background behind text where possible, otherwise prominent outlines or shadows. [primary] [GAG contrast](https://gameaccessibilityguidelines.com/provide-high-contrast-between-text-ui-and-background/)
- Under WCAG 1.4.11, colours that distinguish two states do not need 3:1 against each other unless they sit next to each other. The state indicator must still reach 3:1 against its surroundings. [primary] [W3C, Understanding 1.4.11](https://www.w3.org/WAI/WCAG22/Understanding/non-text-contrast.html)

### 2.3 Text size and UI scaling

- XAG 101 minimum default text size, measured as body height from the top of the ascender to the bottom of the descender:
  - **PC: 18 px at 1080p, 36 px at 4K**
  - **console: 26 px at 1080p, 52 px at 4K**

  [primary] [XAG 101](https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/101)
- **Text inside icons and glyphs**, such as a hotkey number inside a badge, must also meet the minimum. Icons should scale with text **up to 200 %**. Players should be able to scale text **to 200 % without losing content**; scaling below the default is allowed at the player's choice. OS magnifiers are not an acceptable substitute. [primary] [XAG 101](https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/101)
- Short labels (one or two words) are exempt from the sentence-case rule. Provide at least one sans-serif option. [primary] [XAG 101](https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/101)
- GAG cites **28 px at 1080p as a floor, not a target**, taken from Amazon's 10-foot TV guidance. That figure is for TV viewing distance; for a desktop RTS the XAG PC figure of 18 px is the matching number. [primary] [GAG, readable default font size](https://gameaccessibilityguidelines.com/use-an-easily-readable-default-font-size/)
- GAG (intermediate): "Allow interfaces to be resized" and offer a contrast or text-colour choice. [primary] [GAG full list](https://gameaccessibilityguidelines.com/full-list/)

### 2.4 Pointer target size

- WCAG 2.5.8 (AA): targets at least **24 × 24 CSS px**. Smaller targets pass only if a 24 px circle centred on each target does not overlap a neighbouring target or its circle. WCAG 2.5.5 (AAA) uses **44 × 44** and is recommended for important controls. [primary] [W3C, Understanding 2.5.8](https://www.w3.org/WAI/WCAG22/Understanding/target-size-minimum.html) These are web figures. Applying CSS px to game pixels at 1080p and 100 % UI scale is our own mapping, not a game standard.

### 2.5 Hotkey discoverability and remapping

- GAG (intermediate): "Indicate / allow reminder of controls during gameplay", meaning controls can be checked during play, not only in the tutorial. [primary] [GAG, reminder of controls](https://gameaccessibilityguidelines.com/indicate-allow-reminder-of-controls-during-gameplay/)
- GAG (basic): "Allow controls to be remapped / reconfigured". [primary] [GAG full list](https://gameaccessibilityguidelines.com/full-list/) A printed hotkey label therefore has to show the **current** binding, not the default one.

---

## 3. How comparable games present groups and formation state

These descriptions cover mechanisms only. No art is reproduced.

### 3.1 StarCraft II

- Ctrl+number assigns a control group, Shift+number adds to it, and pressing the number twice centres the camera. Tab cycles subgroups inside a selection. [primary] [Blizzard, Simplified Controls](https://news.blizzard.com/en-us/article/6640645/game-guide-simplified-controls); [Blizzard, Special Control](https://news.blizzard.com/en-us/article/4552955/game-guide-special-control)
- The **idle-worker button** sits lower-left above the minimap. It **shows a count**, F1 cycles idle workers and Ctrl+F1 selects all of them, and the icon disappears when there are none. [primary] [Blizzard, Special Control](https://news.blizzard.com/en-us/article/4552955/game-guide-special-control) This is the closest precedent for one-key **wing** buttons (F2 / F3): a small labelled button with a live count that appears only when it applies.
- A **control group panel** sits against the unit selection UI. Patch 4.11.3 re-centred it on that UI for 16:10 and wider screens. [primary] [SC2 4.11.3 patch notes](https://news.blizzard.com/en-us/article/23230078/starcraft-ii-4-11-3-patch-notes) [unverified] What exactly the panel shows (the most numerous unit type's icon, a unit count and the group number) could not be confirmed at a Blizzard page.

### 3.2 Age of Empires IV

- The Season One update added an optional **Control Group Exclusivity** setting, which unbinds a unit from its other groups when it joins a new one. It also added hotkeys to add or remove selected units from a specific group and to clear all groups from a selection. [primary] [AoE IV Season One release notes](https://www.ageofempires.com/news/age-of-empires-iv-season-one-update-release-notes/)
- Formation catch-up: "When units in formation reposition they can get a speed bonus." The bonus is capped at 40 % for infantry and cavalry, and siege's cap was cut from 100 % to 40 %. [primary] [AoE IV patch 11009](https://ageofempires.com/news/age-of-empires-iv-patch-11009) This is the opposite of our approach: stragglers speed up, instead of leaders waiting.

### 3.3 Total War (Rome II manual; Warhammer III hotkeys)

- Grouped units' cards are shown **together under a numbered tab**, and selecting the tab orders the whole group. Grouped units "must be locked into a formation", which they then keep while moving. Formation options "slide out from the bottom of the screen when a group is selected". Double-clicking a group moves the camera to it. [primary] [Total War: Rome II manual, Groups](https://r2encv2.totalwar.com/en/manual/single-player/0082_enc_page_battle_play_phase_conflict_groups/index.html) This is a direct precedent for the v2 framed runs under labelled tabs.
- Warhammer III battle hotkeys: Ctrl+1–9 creates a selection group, 1–9 selects it, G soft-groups, and Ctrl+G is listed as both "Hard group" and "Lock/Unlock group formation". [primary, published on Xbox Wire] [Total War: Warhammer III Hot Keys](https://news.xbox.com/en-us/?p=164012)
- [community] In Warhammer III the lock is a **padlock icon on the group's unit-card row**, and players check the padlock to confirm the lock took. Players also report that only hard-locked groups move at a common speed. [Steam discussion](https://steamcommunity.com/app/1142710/discussions/0/6717729343890438532); [Steam discussion](https://steamcommunity.com/app/1142710/discussions/0/3827536762642191478)

### 3.4 Homeworld (Remastered, 3)

- [secondary] Ships in formation "advance towards their destination at the speed of the slowest ship" in their group, per a Destructoid tip for the Remastered Collection. [Destructoid](https://www.destructoid.com/very-quick-tips-homeworld-remastered-collection/) [unverified] The official manual could not be fetched (403).
- [unverified: Gearbox support page returned 403, wording taken from search excerpt] Remastered 2.0 made formations **break into combat groups when combat starts** and gave each formation a unit cap. Evasive strike craft break formation on entering combat. [Gearbox, HWRM update information](https://support.gearboxsoftware.com/hc/en-us/articles/205281840-Homeworld-Remastered-Collection-Update-Information)
- Homeworld 3 patch 1.1 fixed units stacking when a formation change "split" a group into smaller groups. [primary, cited via search excerpt] [Homeworld 3 Update 1.1](https://www.homeworlduniverse.com/homeworld-3-update-1-1/)

### 3.5 Sins of a Solar Empire II

- Fleets are created and listed in the **left-side empire window**:
  - a + button creates a fleet;
  - right-clicking a fleet with units selected adds them;
  - "Leave Fleet" removes a unit;
  - dragging a fleet out of the window removes the fleet;
  - rallied units join the fleet;
  - a formation row that has lost its ships compresses automatically.

  [primary] [Stardock, Titan Onslaught update](https://www.stardock.com/news/520155/news/)
- A later update added **narrow / wide formation** moves (Alt for wide) and showed this in the move button's UI. It renamed "move without formation" to **"move fast"** (Ctrl), which implies formation moves are the slower, cohesive default. It also added an engagement-range button on the bottom bar that cycles options, and in-world circles for engagement range. [primary] [Stardock, Echoes of the Past update](https://forums.stardock.com/523659/vasari-rebels-echoes-of-the-past-update-sins-of-a-solar-empire-ii) This is the closest precedent for our Loose / Tight setting: a cycling bottom-bar button, plus a per-order modifier key, plus an in-world indicator.

### 3.6 Company of Heroes 3

- [secondary/community] Update 1.1.0 added an optional **Exclusive Control Groups** setting, in which a squad belongs to one group only, as in earlier CoH games. By default a squad could be in several groups. [coh2.org thread](https://coh2.org/topic/110586/how-to-use-new-control-groups) [unverified] Relic's patch-note archive returned 403.

### 3.7 Supreme Commander and Beyond All Reason

- Supreme Commander: hold the right mouse button and click the left button to **cycle through formations**, then release. Ctrl+left-click moves in formation. Ctrl+0–9 makes up to 10 groups. Strategic zoom lets the player give orders from the zoomed-out view. [primary] [Supreme Commander PC manual, pp. 13–14](https://manuals.thqnordic.com/SupremeCommander/SupremeCommander_PC_Manual_EN.pdf) [unverified] The manual does not describe a ghost preview of destination slots.
- Beyond All Reason:
  - **Right-drag draws a line** and units get waypoints spread evenly along it. [primary] [BAR, Move Line Drag](https://beyondallreason.info/commands/move-line-drag)
  - Alt-move assumes a formation with each unit at "their own, highest speed", and Ctrl-move then preserves it. [primary] [BAR, Move and assume formation](https://www.beyondallreason.info/commands/move-and-assume-formation)
  - The older Commands 2.0 page says Ctrl-move makes "faster units … move at the speed of the slowest units in the group". [primary, possibly outdated] [BAR, Commands 2.0](https://beyondallreason.info/commands-20)

  Speed-matching is a per-order modifier there, not a persistent group state.

**Cross-game pattern.**

- **Group membership.** Every title shows it as a number tied to a hotkey and as grouped cards or portraits.
- **Lock or formation state.** Total War shows it as a padlock icon. Sins II shows it as a labelled button on the bottom bar with a modifier key. BAR and SupCom do not show a persistent state at all.
- **Global settings.** Exclusivity in AoE IV and CoH3 is a settings-menu option, not a HUD element.
- **No primary-source precedent** was found for a HUD alert about lagging ships.

---

## 4. Implications for the fleet-group HUD

These are listed in priority order. Each says whether to keep, change or drop the v2 element, and which principle and source it rests on.

1. **Change: give every state a shape or icon, not just a colour.** Use a padlock for LOCKED, a single "tight" glyph for TIGHT and a wing glyph for WING, each with its text label kept. Green / amber is the hardest pair for red–green deficiency (8–10 % of males). Each state must differ from the others on a single feature of its own, because combinations of features are not preattentive. Test with Color Oracle and offer colour presets (deuteranopia, protanopia, tritanopia, custom).
   - Sources: [GAG](https://gameaccessibilityguidelines.com/ensure-no-essential-information-is-conveyed-by-a-fixed-colour-alone/); [XAG 103](https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/103); [Healey](https://www.csc2.ncsu.edu/faculty/healey/PP/).
2. **Change: split the gold Loose / Tight / Locked cycle button into two controls.**
   - **Cohesion** (Loose / Tight, key O) is a player-wide setting. Make it a two-state toggle that always prints its current value as text, like Sins II's labelled bottom-bar button.
   - **Lock** is a per-group state. Make it a padlock toggle on the group's own tab or card, as in Total War, where Ctrl+G sits on the group's card row.

   One control that mixes a global setting with a per-group state breaks consistency. Three indicator lights force the player to remember which light means what.
   - Sources: [NN/g heuristics](https://www.nngroup.com/articles/ten-usability-heuristics/); [Rome II manual](https://r2encv2.totalwar.com/en/manual/single-player/0082_enc_page_battle_play_phase_conflict_groups/index.html); [Sins II](https://forums.stardock.com/523659/vasari-rebels-echoes-of-the-past-update-sins-of-a-solar-empire-ii).
3. **Change: size all HUD text, including the digits inside group badges and hotkey labels, to at least 18 px body height at 1080p (36 px at 4K).** Add a UI scale option up to 200 %, which icons and badges follow. The current small badges on health bars and the radar are the elements most likely to fail.
   - Source: [XAG 101](https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/101).
4. **Change: put a backplate or a dual (dark + light) outline behind every badge, chip and tag over the 3D scene.**
   - Text contrast must be ≥ 4.5:1, measured against the brightest or busiest part of the background behind it.
   - Badge shapes and the capsule outline must be ≥ 3:1 against adjacent colours.
   - Plan a high-contrast mode at 7:1.
   - Sources: [XAG 102](https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/102); [WCAG 1.4.11](https://www.w3.org/WAI/WCAG22/Understanding/non-text-contrast.html).
5. **Keep, with changes: the capsule outline around a selected locked group.** It is a geometric (spatial) element, which suits an RTS. Draw it thicker than a hairline, with a dark inner and light outer edge so it reaches 3:1 against both nebulae and black space. Put the padlock glyph on the label tag so the outline does not rely on green alone.
   - Sources: [Beyond the HUD](https://publications.lib.chalmers.se/records/fulltext/111921.pdf); [XAG 102 For Honor example](https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/102).
6. **Keep: selection-bar portraits grouped into framed runs under labelled tabs.** This is the Total War "cards under a numbered tab" pattern, and common region is the right Gestalt cue. Use one frame per run and spacing elsewhere, not nested borders.
   - Sources: [Rome II manual](https://r2encv2.totalwar.com/en/manual/single-player/0082_enc_page_battle_play_phase_conflict_groups/index.html); [NN/g common region](https://www.nngroup.com/articles/common-region/).
7. **Change: show Merge only when two or more groups are selected, and Split only when one group is selected.** Place them next to the tabs, close to the action. Make each at least 24 × 24 px, and 44 × 44 if space allows, since both act on the whole group.
   - Sources: [NN/g progressive disclosure](https://www.nngroup.com/articles/progressive-disclosure/); [NN/g Fitts](https://www.nngroup.com/articles/fitts-law/); [WCAG 2.5.8](https://www.w3.org/WAI/WCAG22/Understanding/target-size-minimum.html).
8. **Keep, with changes: the left-edge roster.**
   - Make the cards touch the screen edge so the edge acts as an infinite Fitts target.
   - List only groups that exist, never 20 empty slots.
   - Keep the order stable: by group number, never reordered by state.
   - Collapse to badge-only mode when there are many groups, with at most two levels of disclosure.
   - Check that it does not collide with the radar and planet panel below it.
   - Sources: [NN/g Fitts](https://www.nngroup.com/articles/fitts-law/); [NN/g progressive disclosure](https://www.nngroup.com/articles/progressive-disclosure/); [Sins II left empire window](https://www.stardock.com/news/520155/news/).
9. **Drop or reduce: group-number badges in four places (roster, health bars, hero portraits, radar).** Keep the roster and the in-world health-bar badge. Show health-bar badges only for selected or hovered groups, or behind a toggle. Drop the radar badges, or show them only for the selected group. The same information in four places is clutter and competes for attention.
   - Sources: [NN/g heuristics, aesthetic and minimalist design](https://www.nngroup.com/articles/ten-usability-heuristics/); [NN/g indicators](https://www.nngroup.com/articles/indicators-validations-notifications/).
10. **Keep, with changes: "1 lagging" in amber.** Text plus colour is already redundant. Add a small icon and also mark the straggler in the world, so the indicator sits next to its subject. Do not pulse it continuously, because peripheral motion distracts. If it ever flashes, keep it under 3 flashes per second, and animate it only when lagging starts.
    - Sources: [NN/g animation](https://www.nngroup.com/articles/animation-usability/); [NN/g indicators](https://www.nngroup.com/articles/indicators-validations-notifications/); [WCAG 2.3.1](https://www.w3.org/WAI/WCAG22/Understanding/three-flashes-or-below-threshold.html).
11. **Change: show the current hotkey on every group card, wing button and the cohesion toggle**, drawn from the live binding because controls must be remappable. Make the hotkeys checkable from an in-game controls reference. Tooltips should explain what a control does, for example "Locked: keeps formation, moves at slowest ship's speed", and must not be the only place that information exists.
    - Sources: [GAG reminder of controls](https://gameaccessibilityguidelines.com/indicate-allow-reminder-of-controls-during-gameplay/); [GAG remap](https://gameaccessibilityguidelines.com/full-list/); [NN/g tooltips](https://www.nngroup.com/articles/tooltip-guidelines/).
12. **Change: present the Fighters and Bombers wings as two small labelled buttons with a live squadron count, near the radar, like StarCraft II's idle-worker button.** Hide each button when its wing is empty. Keep the WING chip on the roster cards only if wings also appear there. Do not give wings a separate colour as their only distinguishing feature.
    - Source: [Blizzard, Special Control](https://news.blizzard.com/en-us/article/4552955/game-guide-special-control).
13. **Keep: the move preview with ghost destination slots.** It follows the BAR line-drag and SupCom formation-cycling precedents. Give the slots the same outline and contrast treatment as the capsule. Show the preview only while an order is being given.
    - Sources: [BAR](https://beyondallreason.info/commands/move-line-drag); [SupCom manual](https://manuals.thqnordic.com/SupremeCommander/SupremeCommander_PC_Manual_EN.pdf).
14. **Keep: overlay (non-diegetic) presentation for the roster and the bar.** Do not spend effort making these elements diegetic. In a competitive RTS, clear and unambiguous information matters more than immersion.
    - Source: [Beyond the HUD](https://publications.lib.chalmers.se/records/fulltext/111921.pdf).
15. **Open question for design.** AoE IV speeds stragglers up (up to +40 %), while Homeworld and our lock hold the group to the slowest ship's speed. If players find waiting leaders confusing, the "lagging" indicator is where to explain it. A tooltip line could read "leader waiting for 1 ship".
    - Sources: [AoE IV 11009](https://ageofempires.com/news/age-of-empires-iv-patch-11009); [Destructoid (secondary)](https://www.destructoid.com/very-quick-tips-homeworld-remastered-collection/).

**Not verified at a primary source:**

- what the StarCraft II control group panel shows;
- Warhammer III's padlock on the card row (community);
- Homeworld's slowest-ship speed (secondary);
- Homeworld Remastered 2.0 formation lines (Gearbox page 403);
- CoH3 exclusive control groups (Relic archive 403);
- whether SupCom shows a destination preview.
