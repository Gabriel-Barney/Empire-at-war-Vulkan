# Galactic sell and the paid cost (#191)

Retail FoC x64 `StarWarsG.exe` (v1.121.859328), read in the Ghidra export and the disassembly (reference only, not
copied) on 2026-11-25. Tiers: **[H]** read directly in the code, **[M]** inferred from the code with a gap named, **[L]**
a guess. Follows legacy docs/re/COMMANDS.md §2.3 (command 46) and GALACTIC_ECONOMY.md §2.5 (the paid cost +0x32c).

## The executor: GalacticSellEventClass::Execute 0x5327a0 [H]

GalacticSellEventClass (vtable 0x890f70): slot 4 0x5327a0 executes, slot 5 0x532740 packs the id (not packed when it
is 0x3FFFFF).

1. The event's object id (+0x48) is 0x3FFFFF, or there is no galactic object manager: nothing happens.
2. The object is found by id in the galactic object manager (0x2aca60). Not found: nothing happens. There is **no
   owner check** and no test of the object's kind.
3. An object with a TRANSPORT slot (+0x337 != -1) first removes every object it carries (the list 0x397bf0, +0xC8).
4. The objects attached to it (the list at +0xC0, collected recursively by 0x3965f0) are removed.
5. The refund is read: `paid` = the object's +0x32c (float), and `half` = Build_Cost_Credits (0x3711c0 with no player:
   the type's +0x86c) of the type 0x3973b0 derives from the object, halved as an int (`cdq; sub; sar`, toward zero).
6. The object is removed. Every removal in this executor is 0x391310(object, 1), not the death handler.
7. The amount:
   - `paid > 1.0`: round(paid / 2.0), 0x22f9c0 rounding half away from zero in float;
   - `0.0 < paid <= 1.0`: nothing;
   - `paid <= 0.0`: `half`.
8. When the amount is above 0 and the event's player (+0x24, the issuer) exists, 0x27f370(player, amount, 0) adds
   the credits with no notification. The owner is never asked: the issuer is paid.

## The paid cost +0x32c [H]

- The production service 0x402840 writes it when the queue head completes and an object was created. A created fleet
  (+0x336 != -1) passes it to its first member (0x3965f0); any other object takes it itself.
- The value is 0x499000(entry): the entry's cost (+0x28) for an up-front payer; for a pay-as-you-go payer (0x289050)
  cost x clamp(1 - remaining (+0x1c) / build time (+0x10), 0, 1), the comparisons written so that a NaN reads as 1.
  At completion the remaining time is 0, so both give the full cost. It is the same function as the failed-creation
  refund (the port's `econ::refund_amount`).
- The other writers are constructors (0) and object copies (the source's value). An object that was never produced
  (starting forces, story spawns, reinforcements) keeps 0, and its sale refunds half its build cost.

## Port (#191)

- `GalacticSim::paid_cost` / `set_paid_cost`: an ascending (ObjectId, credits) list holding the non-zero values,
  written by `complete_build` (`econ::refund_amount`), dropped when the object is destroyed (`destroy_object`, and a
  starbase replaced by an upgrade or `replace_starbase`), hashed ("PDC1", once non-empty) and saved (galactic save v16;
  older saves read none).
- `GalacticSim::sell` and the `GalacticSell` case of `GalacticSim::execute`: the rule above.
- [port] The removal is `destroy_object`: a fleet's members go with it, and the port's galactic objects carry and
  attach nothing else, a company being one object (tier 1). Whether 0x391310 raises the score's destroyed signal and
  ObjectDestroyed as `destroy_object` does was not traced [L] (tier 2: the end-of-game statistics).
- [port] The type is the object's own, not 0x3973b0's derivation from behaviours 4 / 5 / 0x16 [M]. This is tier 1 for
  the shipped structures, which derive their own type.
- [port] The score's read of +0x32c is not modelled (tier 3: nothing reads it yet).

## The sell button (g_ground_sell, #1840)

Read in the Ghidra export on 2026-12-25 and compared with live retail (Thrawn's Revenge 3.5.1) the same day.

**Opening.** A right click on a pad (0x347170) of the galactic HUD opens the button for the pad's object when it is the
local player's: 0x2e8fb0 [H]. The right click does nothing else, so it selects nobody. The pads are a fleet's units, the garrison and the planet's structures. Component 0x73
(`g_ground_sell`) is cloned at HUD +0x20d0.

**What is not for sale [H].** `Is_Sellable` (type +0x2948) is 0 `Sellable_Default`, 1 `Sellable_Always` or 2
`Sellable_Never`. No button opens for:
- an object that is, carries or has attached a type with `Sellable_Never`;
- the same for a `Sellable_Default` type with `Is_Named_Hero` (+0x13);
- a `Sellable_Default` object of the category `Super` (0x375270).

**Caption [H].** `L" %s %s ($ %d) "`: TEXT_BUTTON_SELL, the type's name and the refund of the executor above. When a queued
item of the planet requires the structure (0x401a20), it reads `L" %s "` with TEXT_PRODUCTION_IN_PROGRESS01 in grey 0x80,
and the button is disabled. The usual text is white (255 255 255 255): the function sets the colour itself, so the
component's `Text_Color`, whose alpha is 0 in the shipped data, is not used.

**Place and closing [H].** 0x2f6c30 puts its centre at the cursor + (8 + w / 2, -(18 + h / 2)). It closes when:
- the cursor is further from the centre than sqrt(5 w h);
- its object is gone (0x305890);
- it is clicked.

**Selling [H].** A left click on it (0x3471d0) plays GUI_Structure_Sold and sends GalacticSellEvent (46). There is no
confirmation. The executor does not test the pause: live, a sale while paused pays and removes the unit within a second.
A pad that shows several units sells one. Selling a fleet's last unit removes the fleet and its map marker.

**Cursor [H].** Over the structure pads (0x6a..0x72) the cursor is TacticalSell (0x1d) while the button is open for that
structure (0x2f5c80).

**Port.** `GalacticSim::sell_offer` holds the rule and `GalacticPanelSnapshot::sales` carries the offers. The button is
`GalacticHud::build_sell` / `sell_click` (galactic_sell.cpp).
- [port] It is kept on the screen at the edges, so that it can be read there. The sale is the same (tier 1 holds).
- [port] No tick runs while the session is paused, so the order waits for the resume. `game::paused_sales` shows its result
  at once: unit, refund and population.
- The type's own sale sound (+0x1480 SFXEvent_Sold_Tactical) is not played yet: a tier 1 gap, not a port choice.
