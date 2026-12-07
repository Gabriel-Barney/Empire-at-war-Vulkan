# Galactic goal pass: source order, target walk and the Commit sort

Issue #444 (parent #97 t08). Source: the Ghidra decompile of retail FoC StarWarsG.exe (sha256 07daeeaec9d1...),
regenerated 2026-12-07 with Ghidra 12.1.4. Earlier reads on the issue (lane-a, 2026-12-05) covered 0x60f6c0, 0x6cb120,
0x610580 / 0x60f840 / 0x60fd30 and 0x720eb0; this note adds the function-set container and fixes the whole order.

Tiers: **[H]** read directly in the code, **[M]** inferred from the code with a gap named, **[L]** a guess.

## 1. Source order: GoalProposalFunctionSets tokens, then each set's hash-map order

- 0x60fd30 tokenises `GoalProposalFunctionSets` (" \t\r\n,") and handles the sets in the order written. For each it
  walks the set's node list and pushes each function onto the list of its goal mode (0 -> +0xa0, 1 -> +0x40, 2 -> +0x70),
  so the source order is set by set, each set in its own list order [H].
- A set is an `AIGoalProposalFunctionSetClass`. Its builder 0x6b75a0 lays it out as the manager does (0x5e5c30): a hash
  container with list head +0x10, bucket vector +0x20, mask +0x38 = 7, bucket count +0x40 = 8 and max load +0xc = 1.0
  [H].
- 0x6b76a0 loads it: for each XML child it reads the element name (0x239bf0, the raw node name), looks it up, builds
  the function (0x724840) and inserts (name, function) with 0x32fd50. A name already present fails the load unless
  the load is a reload (param 4) [H]. The element name is used as written; nothing folds its case in the read [M: the
  XML parser itself was not read for case folding].
- **Hash 0x11f9c0** [H]: 32-bit FNV-1a over the bytes (basis 0x84222325, prime 0x1b3, i.e. the low half of the 64-bit
  FNV-1a), then one MINSTD step on the low 31 bits: `16807 * h mod (2^31 - 1)` (Schrage form, 127773 / 2836).
- **Insert 0x32fd50 with find 0x11f570** [H]: the bucket = hash & mask. An empty bucket appends the node at the end of
  the list. Otherwise the find walks back from the bucket's last node; the new node goes after the first node whose key
  is <= the new key (memcmp, then length), or before the bucket's first node. So each bucket's nodes are contiguous and
  sorted by key (the stdext::hash_map shape, not std::unordered_map's insertion order).
- **Growth** [H]: when (size + 1) / buckets > max load: want = max(8, ceil((size + 1) / load)); below 512 buckets the
  count grows x8 if that reaches want, else to want; rounded up to a power of two (0x145230).
- **Rehash 0x145230** [H]: walks the old list in order; a node whose new bucket is empty stays where it is, otherwise it
  is spliced into its bucket in key order. Buckets end up in order of their first node in the old list.

The vanilla sets have 4 to 18 entries, so sets of 9 or more grow to 64 buckets once. Examples (element names, iteration
order): AI_GoalSet_Underworld_Galactic = Corrupt_Planet, Black_Market_Purchase, **Build_Underworld_Barracks**,
Hack_Super_Weapon, Sabotage_Planet, Build_Underworld_Palace, ...; BasicOffensiveGalacticSet = **Build_Ground_Forces**,
Flush_MajorItem_Budget, Build_Space_Forces, Conquer_Pirate, Reclaim_Excess_MajorItem_Budget, ... This is BKG1 B.9 /
B.10's "not the function-set file order".

Port: `retail_function_set_order` (engine/ai/src/ai_definitions.cpp), applied when a set is parsed.

## 2. Target walk: the port keeps the forward rows [port]

0x6cb120's inner cursor (+0x180) walks the player's target list by index. BKG1 B.9 reads that list as GOM category-3
order, the planet rows in reverse (its probe: the Rebel's Enemy goals visit The_Maw, Tatooine, Shola, ...), and
FindTarget walks it so [H for FindTarget].

The port's goal walk still keeps the forward rows (`Impl::target_list_at`), because retail's own plan records disagree
with the reverse walk once sections 1 and 3 are in place. The HotM captures' Lua records (reader 2, 8 of 8 runs) start
the Underworld's first Deploy_Saboteur at **Corellia** on frame 103 (t 3.43 s) and the next at **Naboo** on frame 397
(t 13.23 s). The port with the forward walk does the same in every seed. With the reverse walk it starts at
MonCalimari [H data]. Why retail's walk and B.9's order disagree here is open [L]: B.9 logged evaluations, and a Commit
tie can still land differently if a desire term differs.

## 3. The Commit and Resolve sort: MSVC std::sort

- Commit 0x6c8710 and Resolve_Category 0x6c8970 sort every category vector through 0x7229d0 (and 0x721b60), which
  calls `0x720eb0(first, last, count, 0x7220c0)` [H].
- 0x7220c0: a before b iff value(b) < value(a), value = 0x6927f0 = the effective desire: desire (+0x50), plus
  `(1 - (d - 0.01) / (40 - 0.01)) * 1.6` when state (+0x74) > 0 and 0.01 < d < 40, all in float (SSE single) [H].
- 0x720eb0 is the MSVC STL introsort: insertion sort 0x720180 up to 32 entries (stable); heap sort when the depth budget
  is used up; else partition 0x720650 (median of three 0x720560, a ninther when count - 1 > 40 with step
  (count - 1 + 1) >> 3, then the fat partition), budget = budget/2 + budget/4, recurse into the smaller side [H]. Above
  32 entries, desire ties do not keep insertion order.
- Port: `retail_sort::sort` (engine/ai/include/alamo/ai/retail_sort.hpp), checked in alamo_ai_tests to give exactly
  MSVC std::sort's permutation, ties included.

## 4. Result on hotm_galactic (12 seeds, the 9 retail references, 2026-12-07)

All metrics (the harness's `total:` line):

| Variant | FAIL | PASS |
|---|---|---|
| main 22ae1758 | 16 | 119 |
| source order + sort, forward walk (landed) | 13 | 120 |
| all three, reverse walk | 20 | 111 |

The landed variant fixes econ.income_mean[Underworld], travel.hop_ticks[Underworld:NALHUTTA->KASHYYYK] and
build.ticks[REBEL_INFANTRY_SQUAD@NABOO/n2/c], and adds no FAIL. The reverse walk adds the Rebel Shola capture and four hop
FAILs.

Still to take: the gai3 goal-pass probe (legacy tools/probe_mod/gai3_goalpass) on retail, whose evals.tsv gives the
source cursor per evaluation and so checks section 1's order directly. The 2026-12-07 attempt could not start the game
(SteamAPI_Init failed).
