# Projectile spawn effects (#732)

Retail = FoC x64 `StarWarsG.exe`; addresses are image RVAs. Tiers: [H] read in the decompile or disassembly.

## Which `GameObjectType` projectile effect fields retail reads

Field offsets come from `docs/re/xml_field_tables.md`. To find every access, I searched the whole disassembly for `+ <offset>]` and mapped each hit to its function.

| Tag | Type offset | Accesses | Reader |
|---|---|---|---|
| `Projectile_Stun_Spawn_Effect` | +0x1e98 | 0x364d15 `MOV RBX,[RSI+0x1e98]` in 0x364b20, plus ctor / copy | yes (the port reads it: `render/src/ability_fx.cpp`) |
| `Projectile_Instant_Heal_Spawn_Effect` | +0x1ed8 | ctor 0x33a580, copy 0x368xxx / 0x36axxx / 0x36exxx only | none |
| `Projectile_Convert_Enemy_Spawn_Effect` | +0x1f18 | ctor 0x33c160, copy only | none |
| `Projectile_Cause_Invulnerability_Spawn_Effect` | +0x1f40 | ctor, copy, field registry 0x5b43d0 only | none |
| `Projectile_Weaken_Enemy_Spawn_Effect` | +0x1f68 | copy only | none |
| `Projectile_Combat_Mod_Effect` | +0x2440 | copy, field registry 0x5b43d0 only | none |
| `Projectile_Object_Creation_Particle` | +0x1a78 | copy only | none |

Notes on the hits:
- The dword write at 0x31bd7a (`[R11+0x1f18]`, in 0x31b590) is to another structure. It writes a dword where this field is a string.
- In the decompile, the only reads of these offsets outside the type ctor, copy and dtor are in the 0x607xxx type copy (`FUN_1404c4940(dst + off, src + off)`).
- So retail parses, copies and frees the six strings but never reads them for a spawn: they are **retail-unused** [H].
- `Projectile_Stun_Spawn_Effect`, by contrast, has a reader (0x364b20) and the port plays it.
