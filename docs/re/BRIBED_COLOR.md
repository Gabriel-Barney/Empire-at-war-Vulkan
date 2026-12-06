# Bribed object colour (#732)

Retail = FoC x64 `StarWarsG.exe`; addresses are image RVAs. Tiers: [H] read in the decompile or disassembly, [M] strong inference.

## Faction.Bribed_Color

- Storage [H]: four floats at faction +0x3088. The faction ctor writes them as one xmmword (`MOVUPS [RBX+0x3088]`, 0x33bbf1). FoC has the tag only on Underworld (`EXPANSION_FACTIONS.XML`): `155, 153, 119, 255`.
- Reader [H]: there is only one, the model colour callback 0x3a0c20 (decompile around 0x3a1080). Its steps run in this order:
  1. The stealth tint (the stealth object's +0x290 > 0.01: the colour from +0x2a8).
  2. If the object's bribed byte +0x3cc is set, the object's owner player (`DAT_140a16fd0` lookup by obj +0x58) gives its faction (player +0x68). The colour multiplier is then multiplied component-wise by that faction's `Bribed_Color` (copied by 0x1f9320).
  3. The +0x240 override colour, the light effects, and the rest follow.
- The owner after a bribe is the briber (Tactical_Bribe converts the object), so a bribed unit takes the briber faction's colour: Underworld's in FoC.
- [M] The scale is 0..255 to 0..1, the same convention as the port's `Stealth_Color`. A multiplier of 155 would saturate the model, so retail must normalise somewhere between the parse and the multiply. Where it does so is not read.

## Port

- `SnapshotObject::bribed` comes from `AbilitySystem::bribed` (apply_battle_state).
- `SimInstanceBuilder::set_bribed_colors` multiplies `light_scale` after the stealth tint and before the light pulses.
- BattleView::start fills the colours per player from the galactic players' factions. A battle without a galactic sim has no table and no tint.
