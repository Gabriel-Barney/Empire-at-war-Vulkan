# L1 - Lua bridge, stage 1: the original's VM (Lua 5.0.2, approved by Gabriel 2026-10-27) plus the
# engine bindings (legacy docs/re/LUA_API.md, docs/re/lua_api.json).
#
# Vendored VM: the pristine lua.org tarball unpacked by toolchain\7_lua.cmd into toolchain\lua-5.0.2
# (SHA-256 pinned there). It is NOT copied into engine/: at configure time the sources are copied into
# the build dir, the determinism patches below are applied to the copies (each one verified), and the
# copies are compiled AS C++ with the same compiler as the engine:
#   * one language/ABI: no C compiler needed by the build scripts, no extern "C" seams;
#   * the global floating-point flags, like every engine target (rule 3);
#   * third-party warnings are silenced for this target only (/W0); the include dir is SYSTEM.
# Built: core VM + lauxlib + base (incl. coroutine), string and table libs - what the original's
# scripts can reach. NOT built: lmathlib (the original exposes no math table; an optional dmath-backed
# one lives in src/math_lib.cpp), liolib, ldblib, loadlib (no io/os/debug/dynamic loading for scripts).
# require/dofile/loadfile/print are replaced by VFS/log bindings (src/lua_vm.cpp).
set(ALAMO_LUA_DIR "${PROJECT_SOURCE_DIR}/toolchain/lua-5.0.2" CACHE PATH "Lua 5.0.2 source tree (toolchain\\7_lua.cmd)")
if(NOT EXISTS "${ALAMO_LUA_DIR}/src/lvm.c")
  message(WARNING "engine/lua skipped: Lua 5.0.2 not found in ${ALAMO_LUA_DIR} (run toolchain\\7_lua.cmd)")
  return()
endif()

set(_lua_core lapi lcode ldebug ldo ldump lfunc lgc llex lmem lobject lopcodes lparser lstate lstring
              ltable ltm lundump lvm lzio)
set(_lua_libs lauxlib lbaselib lstrlib ltablib)
set(_lua_out "${CMAKE_CURRENT_BINARY_DIR}/lua_src")
file(MAKE_DIRECTORY "${_lua_out}")

# Determinism patch: deterministic hashing of table/function/userdata/thread keys. Stock 5.0 hashes
# them by ADDRESS, so pairs()/next() order over such keys differs between machines and runs (a
# lockstep desync). Each collectable object gets a creation serial (global counter, deterministic
# for a deterministic script run) and ltable.c hashes that instead. Light userdata still hash by
# address; the engine never puts light userdata in script-visible tables.
set(_lua_patches "")
function(alamo_lua_patch file old new)
  list(LENGTH _lua_patches n)
  set(_lua_patches ${_lua_patches} ${n} PARENT_SCOPE)
  set(_lp_${n}_file "${file}" PARENT_SCOPE)
  set(_lp_${n}_old "${old}" PARENT_SCOPE)
  set(_lp_${n}_new "${new}" PARENT_SCOPE)
endfunction()
alamo_lua_patch(lobject.h
  "#define CommonHeader\tGCObject *next; lu_byte tt; lu_byte marked\n"
  "#define CommonHeader\tGCObject *next; lu_byte tt; lu_byte marked; unsigned int alamo_serial\n")
alamo_lua_patch(lstate.h
  "  GCObject *rootgc;  /* list of (almost) all collectable objects */\n"
  "  GCObject *rootgc;  /* list of (almost) all collectable objects */\n  unsigned int alamo_serial;  /* alamo: last creation serial */\n")
alamo_lua_patch(lstate.c "  g->rootgc = NULL;\n" "  g->rootgc = NULL;\n  g->alamo_serial = 0;\n")
alamo_lua_patch(lstate.c "    L->marked = 0;\n" "    L->marked = 0;\n    L->alamo_serial = 0;\n")
alamo_lua_patch(lgc.c "  o->gch.tt = tt;\n" "  o->gch.tt = tt;\n  o->gch.alamo_serial = ++G(L)->alamo_serial;\n")
alamo_lua_patch(lstring.c
  "  u->uv.tt = LUA_TUSERDATA;\n"
  "  u->uv.tt = LUA_TUSERDATA;\n  u->uv.alamo_serial = ++G(L)->alamo_serial;\n")
alamo_lua_patch(lstring.c "  ts->tsv.marked = 0;\n" "  ts->tsv.marked = 0;\n  ts->tsv.alamo_serial = 0;\n")
# Portability (same value): C++ forbids a direct pointer -> 32-bit integer cast on 64-bit targets.
alamo_lua_patch(llimits.h "#define IntPoint(p)  ((lu_hash)(p))\n" "#define IntPoint(p)  ((lu_hash)(size_t)(p))\n")
alamo_lua_patch(ltable.c
  "      return hashpointer(t, gcvalue(key));\n"
  "      return hashmod(t, cast(lu_hash, gcvalue(key)->gch.alamo_serial));  /* alamo: serial, not address */\n")
# Robustness (found by alamo_fuzz_smoke; not a semantic change for any chunk stock 5.0.2 loads safely): a
# precompiled chunk (.lc in a mod) is read without bounds. lu_mem is 32-bit on Win64, so a string length or vector count
# from the file whose byte size passes 4 GB wraps the allocation, and the read then writes past it (stock 5.0.2 and so
# retail's Lua crash on such a file). Lengths above MAX_INT and counts whose vector does not fit lu_mem or an int read
# are refused with a load error, like every other malformed chunk.
alamo_lua_patch(lundump.c
  " size_t size=LoadSize(S);\n if (size==0)\n"
  " size_t size=LoadSize(S);\n if (size>(size_t)MAX_INT) luaG_runerror(S->L,\"bad string size in %s\",S->name);  /* alamo */\n if (size==0)\n")
alamo_lua_patch(lundump.c
  "static void LoadCode (LoadState* S, Proto* f)\n{\n int size=LoadInt(S);\n"
  "/* alamo: a count whose vector fits lu_mem and one int-sized read */\nstatic int LoadCount (LoadState* S, size_t elem)\n{\n int n=LoadInt(S);\n if ((lu_mem)n > MAX_LUMEM/elem || (size_t)n > (size_t)MAX_INT/elem)\n  luaG_runerror(S->L,\"bad count in %s\",S->name);\n return n;\n}\n\nstatic void LoadCode (LoadState* S, Proto* f)\n{\n int size=LoadCount(S,sizeof(Instruction));\n")
alamo_lua_patch(lundump.c " n=LoadInt(S);\n f->locvars=" " n=LoadCount(S,sizeof(LocVar));\n f->locvars=")
alamo_lua_patch(lundump.c " int size=LoadInt(S);\n f->lineinfo=" " int size=LoadCount(S,sizeof(int));\n f->lineinfo=")
alamo_lua_patch(lundump.c " n=LoadInt(S);\n f->k=" " n=LoadCount(S,sizeof(TObject));\n f->k=")
# The header's test number is compared as (long)x: a NaN or out-of-range number from the file makes that cast undefined
# (UBSan in alamo_fuzz_smoke, nightly gate 2026-11-20). Such a number is refused first. Same outcome as retail:
# on x86 the cast gives LONG_MIN there, which never equals (long)TEST_NUMBER, so stock 5.0.2 refuses the chunk too.
# long is 32-bit (Windows x64 only).
alamo_lua_patch(lundump.c
  " x=LoadNumber(S);\n if ((long)x!=(long)tx)"
  " x=LoadNumber(S);\n if (!(x>-2147483649.0 && x<2147483648.0) || (long)x!=(long)tx)  /* alamo: no undefined cast */")
alamo_lua_patch(lundump.c " n=LoadInt(S);\n f->p=" " n=LoadCount(S,sizeof(Proto*));\n f->p=")
# OI lua (L1 determinism, [port]): tostring() of a table / function / full userdata / thread prints the value's
# creation serial (8 hex digits) instead of its address, so printed / concatenated / compared names are the same
# on every run, worker count and compiler. alamo_lua_serial is the C API for the serial (0 for non-collectables).
# Light userdata keeps the address (never script-visible: the engine only uses it for binding upvalues).
alamo_lua_patch(lapi.c
  "LUA_API const void *lua_topointer (lua_State *L, int idx) {\n"
  "/* alamo: creation serial of a collectable value, 0 otherwise */\nLUA_API unsigned int alamo_lua_serial (lua_State *L, int idx) {\n  StkId o = luaA_indexAcceptable(L, idx);\n  return (o == NULL || !iscollectable(o)) ? 0u : gcvalue(o)->gch.alamo_serial;\n}\n\n\nLUA_API const void *lua_topointer (lua_State *L, int idx) {\n")
alamo_lua_patch(lapi.c
  "LUA_API void lua_newtable (lua_State *L) {\n"
  "/* alamo: pre-sized table creation (same luaH_new as lua_newtable); nrec = number of hash keys */\nLUA_API void alamo_lua_createtable (lua_State *L, int narray, int nrec) {\n  int lnhash = 0;\n  while (lnhash < 24 && (1 << lnhash) < nrec) lnhash++;  /* luaH_new takes the log2, at most MAXBITS (24) */\n  lua_lock(L);\n  luaC_checkGC(L);\n  sethvalue(L->top, luaH_new(L, narray, lnhash));\n  api_incr_top(L);\n  lua_unlock(L);\n}\n\n/* alamo: fast-path luaL_getn / luaL_setn (exact semantics, GC points, and weak-sizes creation) */\nLUA_API int alamo_lua_fast_getn (lua_State *L, int idx) {\n  StkId o;\n  Table *h;\n  const TObject *sizes;\n  const TObject *v;\n  int n;\n  lua_lock(L);\n  o = luaA_indexAcceptable(L, idx);\n  if (o == NULL || !ttistable(o)) { lua_unlock(L); return -1; }\n  sizes = luaH_getnum(hvalue(registry(L)), 2);  /* ARRAYSIZE_REF == 2 */\n  if (!ttistable(sizes)) { lua_unlock(L); return -1; }\n  luaC_checkGC(L);\n  /* the collection can move the stack, and a finalizer the registry's slots */\n  o = luaA_indexAcceptable(L, idx);\n  sizes = luaH_getnum(hvalue(registry(L)), 2);\n  h = hvalue(o);\n  v = luaH_getstr(h, luaS_newlstr(L, \"n\", 1));\n  if (ttisnumber(v)) {\n    lua_Number dv = nvalue(v);\n    if (dv >= 0.0 && dv < 2147483648.0) { lua_unlock(L); return cast(int, dv); }\n    if (dv >= 2147483648.0) { lua_unlock(L); return -1; }\n  } else if (ttisstring(v)) { lua_unlock(L); return -1; }\n  v = luaH_get(hvalue(sizes), o);\n  if (ttisnumber(v)) {\n    lua_Number dv = nvalue(v);\n    if (dv >= 0.0 && dv < 2147483648.0) { lua_unlock(L); return cast(int, dv); }\n    if (dv >= 2147483648.0) { lua_unlock(L); return -1; }\n  } else if (ttisstring(v)) { lua_unlock(L); return -1; }\n  n = 0;\n  while (n < h->sizearray && !ttisnil(&h->array[n])) n++;\n  if (n == h->sizearray) {\n    while (!ttisnil(luaH_getnum(h, n + 1))) n++;\n  }\n  lua_unlock(L);\n  return n;\n}\n\nLUA_API int alamo_lua_fast_setn (lua_State *L, int idx, int n) {\n  StkId o;\n  Table *h;\n  const TObject *sizes;\n  const TObject *v;\n  lua_lock(L);\n  o = luaA_indexAcceptable(L, idx);\n  if (o == NULL || !ttistable(o)) { lua_unlock(L); return 0; }\n  sizes = luaH_getnum(hvalue(registry(L)), 2);\n  if (!ttistable(sizes)) { lua_unlock(L); return 0; }\n  luaC_checkGC(L);\n  /* the collection can move the stack, and a finalizer the registry's slots */\n  o = luaA_indexAcceptable(L, idx);\n  sizes = luaH_getnum(hvalue(registry(L)), 2);\n  h = hvalue(o);\n  v = luaH_getstr(h, luaS_newlstr(L, \"n\", 1));\n  if (ttisnumber(v)) {\n    lua_Number dv = nvalue(v);\n    if (dv >= 0.0 && dv < 2147483648.0) {\n      luaC_checkGC(L);\n      h->flags = 0;\n      setnvalue(cast(TObject *, v), cast(lua_Number, n));\n      lua_unlock(L);\n      return 1;\n    }\n    if (dv >= 2147483648.0) { lua_unlock(L); return 0; }\n  } else if (ttisstring(v)) { lua_unlock(L); return 0; }\n  setnvalue(luaH_set(L, hvalue(sizes), o), cast(lua_Number, n));\n  lua_unlock(L);\n  return 1;\n}\n\nLUA_API int alamo_lua_tinsert_fast (lua_State *L, int idx, int pos, int n, int val_idx) {\n  StkId o, vo;\n  Table *h;\n  lua_lock(L);\n  o = luaA_indexAcceptable(L, idx);\n  vo = luaA_indexAcceptable(L, val_idx);\n  if (o == NULL || !ttistable(o)) { lua_unlock(L); return 0; }\n  h = hvalue(o);\n  if (pos < 1 || pos > n || n > h->sizearray) { lua_unlock(L); return 0; }\n  if (pos < n) {\n    memmove(&h->array[pos], &h->array[pos - 1], cast(size_t, n - pos) * sizeof(TObject));\n  }\n  if (vo == NULL) setnilvalue(&h->array[pos - 1]);\n  else setobj2t(&h->array[pos - 1], vo);\n  lua_unlock(L);\n  return 1;\n}\n\nLUA_API int alamo_lua_tremove_fast (lua_State *L, int idx, int pos, int n) {\n  StkId o;\n  Table *h;\n  lua_lock(L);\n  o = luaA_indexAcceptable(L, idx);\n  if (o == NULL || !ttistable(o) || L->top >= L->ci->top) { lua_unlock(L); return 0; }\n  h = hvalue(o);\n  if (pos < 1 || pos > n || n > h->sizearray) { lua_unlock(L); return 0; }\n  setobj2s(L->top, &h->array[pos - 1]);\n  api_incr_top(L);\n  if (pos < n) {\n    memmove(&h->array[pos - 1], &h->array[pos], cast(size_t, n - pos) * sizeof(TObject));\n  }\n  setnilvalue(&h->array[n - 1]);\n  lua_unlock(L);\n  return 1;\n}\n\nLUA_API int alamo_lua_unpack_fast (lua_State *L, int idx, int n) {\n  StkId o;\n  Table *h;\n  int i;\n  lua_lock(L);\n  o = luaA_indexAcceptable(L, idx);\n  if (o == NULL || !ttistable(o) || n < 0) { lua_unlock(L); return 0; }\n  h = hvalue(o);\n  if (n > h->sizearray || (L->ci->top - L->top) < n) { lua_unlock(L); return 0; }\n  for (i = 0; i < n; i++) {\n    setobj2s(L->top, &h->array[i]);\n    api_incr_top(L);\n  }\n  lua_unlock(L);\n  return 1;\n}\n\n\nLUA_API void lua_newtable (lua_State *L) {\n")
alamo_lua_patch(lauxlib.c
  "#include \"lauxlib.h\"\n"
  "#include \"lauxlib.h\"\n\nLUA_API int alamo_lua_fast_getn (lua_State *L, int idx);  /* alamo: lapi.c */\nLUA_API int alamo_lua_fast_setn (lua_State *L, int idx, int n);  /* alamo: lapi.c */\n")
alamo_lua_patch(lauxlib.c
  "void luaL_setn (lua_State *L, int t, int n) {\n  t = abs_index(L, t);\n"
  "void luaL_setn (lua_State *L, int t, int n) {\n  t = abs_index(L, t);\n  if (alamo_lua_fast_setn(L, t, n)) return;  /* alamo: direct table/sizes update */\n")
alamo_lua_patch(lauxlib.c
  "int luaL_getn (lua_State *L, int t) {\n  int n;\n  t = abs_index(L, t);\n"
  "int luaL_getn (lua_State *L, int t) {\n  int n;\n  t = abs_index(L, t);\n  if ((n = alamo_lua_fast_getn(L, t)) >= 0) return n;  /* alamo: direct array scan */\n")
alamo_lua_patch(lauxlib.c
  "LUALIB_API void luaL_addlstring (luaL_Buffer *B, const char *s, size_t l) {\n  while (l--)\n    luaL_putchar(B, *s++);\n}\n"
  "LUALIB_API void luaL_addlstring (luaL_Buffer *B, const char *s, size_t l) {  /* alamo: chunked memcpy */\n  while (l > 0) {\n    size_t avail = (size_t)((B->buffer + LUAL_BUFFERSIZE) - B->p);\n    if (avail == 0) {\n      luaL_prepbuffer(B);\n      avail = LUAL_BUFFERSIZE;\n    }\n    if (l < avail) avail = l;\n    memcpy(B->p, s, avail);\n    B->p += avail;\n    s += avail;\n    l -= avail;\n  }\n}\n")
alamo_lua_patch(lbaselib.c "#include \"lualib.h\"\n"
  "#include \"lualib.h\"\n\nLUA_API unsigned int alamo_lua_serial (lua_State *L, int idx);  /* alamo: lapi.c */\nLUA_API int alamo_lua_unpack_fast (lua_State *L, int idx, int n);  /* alamo: lapi.c */\n")
alamo_lua_patch(lbaselib.c "      sprintf(buff, \"table: %p\", lua_topointer(L, 1));\n"
  "      sprintf(buff, \"table: %08X\", alamo_lua_serial(L, 1));  /* alamo: serial, not address */\n")
alamo_lua_patch(lbaselib.c "      sprintf(buff, \"function: %p\", lua_topointer(L, 1));\n"
  "      sprintf(buff, \"function: %08X\", alamo_lua_serial(L, 1));  /* alamo: serial, not address */\n")
alamo_lua_patch(lbaselib.c "      sprintf(buff, \"userdata: %p\", lua_touserdata(L, 1));\n"
  "      if (lua_type(L, 1) == LUA_TUSERDATA) sprintf(buff, \"userdata: %08X\", alamo_lua_serial(L, 1));  /* alamo */\n      else sprintf(buff, \"userdata: %p\", lua_touserdata(L, 1));\n")
alamo_lua_patch(lbaselib.c "      sprintf(buff, \"thread: %p\", (void *)lua_tothread(L, 1));\n"
  "      sprintf(buff, \"thread: %08X\", alamo_lua_serial(L, 1));  /* alamo: serial, not address */\n")
# gcinfo / collectgarbage / weak tables ([port], no patch needed): the collector runs when Lua's own byte count
# (requested sizes, lstate.h nblocks) reaches the threshold, so collection points - and therefore weak-table
# clearing and gcinfo() - are a function of the VM's allocation history only: identical across runs and worker
# counts. Tested against a golden in test_lua.cpp.
# end OI lua
# OI lua (UB fixes, clang ASan/UBSan 2026-10-28; upstream 5.0.2 UB, not our patches or C API use). Each one keeps the
# value the shipped x64 code already computes, so behaviour, results and CRCs are unchanged:
#   * luaH_new reads the default metatable before f_luaopen has created it (lstate.c: tt = LUA_TTABLE, value.gc
#     uninitialised -> hvalue() member access through a garbage pointer; the result is overwritten right after). The
#     value is now NULL until set and luaH_new stores NULL for that first table (then closed to itself as before).
#   * ngcotouv(NULL) computes &NULL->uv (lfunc.c luaF_findupval / luaF_close loop ends): NULL stays NULL explicitly.
#   * lua_number2int on a double outside int range (ltable.c arrayindex / luaH_get, e.g. a 1e18 key or constant) is a
#     float-cast overflow: range-checked, out of range / NaN -> INT_MIN = x64 cvttsd2si's result; the callers then see
#     (lua_Number)k != n exactly as before.
alamo_lua_patch(lstate.c "  setnilvalue(defaultmeta(L));\n"
  "  setnilvalue(defaultmeta(L));\n  defaultmeta(L)->value.gc = NULL;  /* alamo: luaH_new reads it before it exists */\n")
alamo_lua_patch(ltable.c "  t->metatable = hvalue(defaultmeta(L));\n"
  "  t->metatable = (gcvalue(defaultmeta(L)) == NULL) ? NULL : hvalue(defaultmeta(L));  /* alamo: no UB at open */\n")
alamo_lua_patch(lstate.h
  "\tcheck_exp((o) == NULL || (o)->gch.tt == LUA_TUPVAL, &((o)->uv))\n"
  "\tcheck_exp((o) == NULL || (o)->gch.tt == LUA_TUPVAL, ((o) == NULL ? NULL : &((o)->uv)))  /* alamo: no &NULL->uv */\n")
alamo_lua_patch(ltable.c "#define lua_number2int(i,n)\t((i)=(int)(n))\n"
  "#define lua_number2int(i,n)\t((i)=(((n) >= -2147483648.0 && (n) < 2147483648.0) ? (int)(n) : (-2147483647-1)))  /* alamo: no float-cast UB */\n")
# end OI lua (UB fixes)
# PAF t03 (ASan, 2026-10-30): luaG_symbexec (luaG_checkcode, run on every function loaded from a save) indexes luaP_opmodes
# with the raw 6-bit opcode, so a corrupt save holding an opcode >= NUM_OPCODES read past the table (ASan
# global-buffer-overflow in alamo_lua_save_tests test_corruption). The check rejects it like any other malformed code;
# valid code is unchanged.
alamo_lua_patch(ldebug.c "    OpCode op = GET_OPCODE(i);\n    int a = GETARG_A(i);\n"
  "    OpCode op = GET_OPCODE(i);\n    check(op < NUM_OPCODES);  /* alamo: opcode past the opmodes table */\n    int a = GETARG_A(i);\n")
# N1 lua (memory safety, found by the save tests): a closure keeps a coroutine's local through an OPEN upvalue; when
# that coroutine becomes garbage, stock 5.0.2 marks neither (traverseclosure skips open upvalues, the dead thread is not
# traversed), sweeps the value, then frees the thread, whose luaF_close copies the now dangling value into the closed
# upvalue the live closure still uses (use after free; e.g. a coroutine's dynamic string read by a global closure). As
# in 5.1 (remarkupvals) the value of an open upvalue reached through a live closure is now marked. Only objects that
# were freed while still referenced are affected.
alamo_lua_patch(lgc.c
  "      if (!u->marked) {\n        markobject(st, &u->value);\n        u->marked = 1;\n      }\n"
  "      if (!u->marked) {\n        markobject(st, &u->value);\n        u->marked = 1;\n      }\n      else if (u->v != &u->value)  /* alamo: open upvalue - its value, even when its thread is dead */\n        markobject(st, u->v);\n")
# N1 lua (determinism, found by twin-VM save images): a table node whose value is nil keeps its key ("dead key"), and
# stock 5.0.2 compares keys by address. Once the key's object is freed, a later object allocated at the same address
# (an equal string re-created, a new table ...) MATCHES that node, so lookups, insertions and pairs() order depended on
# allocator address reuse. Each collection now retires the dead keys whose objects it is about to free (key type
# LUA_TNONE, exactly as lgc.c removekey does for weak tables) before the sweep. Keys of live objects are untouched, so
# every address-independent behaviour (and every result that did not hinge on an address coincidence) is unchanged.
alamo_lua_patch(lgc.c
  "  global_State *g;\n} GCState;\n"
  "  global_State *g;\n  Table *deadkey_buf[512];  /* alamo: bit-5 tables recorded during mark */\n  int deadkey_n;\n  int deadkey_overflow;\n} GCState;\n")
alamo_lua_patch(lgc.c
  "  markvalue(st, h->metatable);\n  lua_assert(h->lsizenode || h->node == st->g->dummynode);\n  mode = gfasttm(st->g, h->metatable, TM_MODE);\n"
  "  if (h->metatable != hvalue(&st->g->_defaultmeta)) {  /* alamo: defaultmeta is marked in markroot and has no __mode */\n    markvalue(st, h->metatable);\n    mode = gfasttm(st->g, h->metatable, TM_MODE);\n  } else {\n    mode = NULL;\n  }\n  lua_assert(h->lsizenode || h->node == st->g->dummynode);\n")
alamo_lua_patch(lgc.c
  "  if (!weakvalue) {\n    i = h->sizearray;\n    while (i--)\n      markobject(st, &h->array[i]);\n  }\n  i = sizenode(h);\n  while (i--) {\n    Node *n = gnode(h, i);\n    if (!ttisnil(gval(n))) {\n      lua_assert(!ttisnil(gkey(n)));\n      condmarkobject(st, gkey(n), !weakkey);\n      condmarkobject(st, gval(n), !weakvalue);\n    }\n  }\n"
  "  if (!weakvalue && h->sizearray > 0) {  /* alamo: pointer walk, skip non-collectables inline */\n    TObject *o = h->array;\n    TObject *lim = o + h->sizearray;\n    for (; o < lim; o++) {\n      if (iscollectable(o)) markobject(st, o);\n    }\n  }\n  if (h->node != st->g->dummynode) {  /* alamo: skip empty hash parts; split common non-weak case */\n    Node *n = gnode(h, 0);\n    Node *lim = n + sizenode(h);\n    if (!weakkey && !weakvalue) {\n      for (; n < lim; n++) {\n        if (!ttisnil(gval(n))) {\n          lua_assert(!ttisnil(gkey(n)));\n          if (iscollectable(gkey(n))) markobject(st, gkey(n));\n          if (iscollectable(gval(n))) markobject(st, gval(n));\n        }\n        else if (iscollectable(gkey(n)) && !testbit(h->marked, 5)) {\n          setbit(h->marked, 5);\n          if (st->deadkey_n < 512) st->deadkey_buf[st->deadkey_n++] = h;\n          else st->deadkey_overflow = 1;\n        }\n      }\n    } else {\n      for (; n < lim; n++) {\n        if (!ttisnil(gval(n))) {\n          lua_assert(!ttisnil(gkey(n)));\n          condmarkobject(st, gkey(n), !weakkey);\n          condmarkobject(st, gval(n), !weakvalue);\n        }\n        else if (iscollectable(gkey(n)) && !testbit(h->marked, 5)) {\n          setbit(h->marked, 5);\n          if (st->deadkey_n < 512) st->deadkey_buf[st->deadkey_n++] = h;\n          else st->deadkey_overflow = 1;\n        }\n      }\n    }\n  }\n")
alamo_lua_patch(lgc.c
  "  for (i=0; i<G(L)->strt.size; i++) {  /* for each list */\n    G(L)->strt.nuse -= sweeplist(L, &G(L)->strt.hash[i], all);\n  }\n"
  "  {  /* alamo: inline string-bucket sweep (every entry is LUA_TSTRING; skips empty buckets & freeobj switch) */\n    int freed = 0;\n    GCObject **hash = G(L)->strt.hash;\n    int sz = G(L)->strt.size;\n    for (i = 0; i < sz; i++) {\n      GCObject **p = &hash[i];\n      GCObject *curr;\n      while ((curr = *p) != NULL) {\n        if (curr->gch.marked > all) {\n          unmark(curr);\n          p = &curr->gch.next;\n        } else {\n          freed++;\n          *p = curr->gch.next;\n          luaM_free(L, curr, sizestring(gcotots(curr)->tsv.len));\n        }\n      }\n    }\n    G(L)->strt.nuse -= freed;\n  }\n")
alamo_lua_patch(lgc.c
  "static size_t mark (lua_State *L) {\n  size_t deadmem;\n  GCState st;\n  GCObject *wkv;\n  st.g = G(L);\n  st.tmark = NULL;\n  st.wkv = st.wk = st.wv = NULL;\n"
  "static void alamo_retire_dead_keys (lua_State *L) {  /* alamo: fallback when >512 tables have dead keys */\n  GCObject *o;\n  for (o = G(L)->rootgc; o != NULL; o = o->gch.next) {\n    if (o->gch.tt == LUA_TTABLE && testbit(o->gch.marked, 5)) {\n      Table *h = gcotoh(o);\n      int i = sizenode(h);\n      resetbit(o->gch.marked, 5);\n      while (i--) {\n        Node *n = gnode(h, i);\n        if (ttisnil(gval(n)) && iscollectable(gkey(n)) && !ismarked(gcvalue(gkey(n))))\n          setttype(gkey(n), LUA_TNONE);\n      }\n    }\n  }\n}\n\nstatic size_t mark (lua_State *L) {\n  size_t deadmem;\n  GCState st;\n  GCObject *wkv;\n  st.g = G(L);\n  st.tmark = NULL;\n  st.wkv = st.wk = st.wv = NULL;\n  st.deadkey_n = 0;\n  st.deadkey_overflow = 0;\n")
alamo_lua_patch(lgc.c
  "  cleartablevalues(st.wkv);\n  return deadmem;\n}\n"
  "  cleartablevalues(st.wkv);\n  if (st.deadkey_overflow) {\n    alamo_retire_dead_keys(L);\n  } else {\n    int dk;\n    for (dk = 0; dk < st.deadkey_n; dk++) {\n      Table *h = st.deadkey_buf[dk];\n      int di = sizenode(h);\n      resetbit(h->marked, 5);\n      while (di--) {\n        Node *n = gnode(h, di);\n        if (ttisnil(gval(n)) && iscollectable(gkey(n)) && !ismarked(gcvalue(gkey(n))))\n          setttype(gkey(n), LUA_TNONE);\n      }\n    }\n  }\n  return deadmem;\n}\n")
# OPT2 t04 (Lua GC without spikes): the collection is split in two - alamo_luaC_collect(L, 0) marks, sweeps and sets the
# new threshold, touching nothing but L's own global_State; the finalizers (__gc, which run Lua code and so may call
# engine bindings) stay in luaC_callGCTM. luaC_collectgarbage = alamo_luaC_collect(L, 1), the stock order, so automatic
# collections are unchanged. That split is what lets collect_scheduled (src/gc_schedule.cpp) collect independent VMs on
# job workers and run any finalizers afterwards on the sim thread. alamo_lua_gc_hook (null = off) brackets the mark /
# sweep part of every collection (never the finalizers, so it cannot nest); lua_vm.cpp points it at the "lua.gc"
# profiler zone. It is written once, before the first VM exists, and only read afterwards.
alamo_lua_patch(lgc.c
  "void luaC_collectgarbage (lua_State *L) {\n  size_t deadmem = mark(L);\n  luaC_sweep(L, 0);\n  checkSizes(L, deadmem);\n  luaC_callGCTM(L);\n}\n"
  "void (*alamo_lua_gc_hook) (lua_State *L, int end) = NULL;  /* alamo: OPT2 t04, see engine/lua/CMakeLists.txt */\n\nvoid alamo_luaC_collect (lua_State *L, int finalize) {  /* alamo: OPT2 t04 */\n  size_t deadmem;\n  if (alamo_lua_gc_hook) alamo_lua_gc_hook(L, 0);\n  deadmem = mark(L);\n  luaC_sweep(L, 0);\n  checkSizes(L, deadmem);\n  if (alamo_lua_gc_hook) alamo_lua_gc_hook(L, 1);\n  if (finalize) luaC_callGCTM(L);\n}\n\nvoid luaC_collectgarbage (lua_State *L) {\n  alamo_luaC_collect(L, 1);\n}\n")
alamo_lua_patch(lgc.h "void luaC_collectgarbage (lua_State *L);\n"
  "void luaC_collectgarbage (lua_State *L);\nvoid alamo_luaC_collect (lua_State *L, int finalize);  /* alamo: OPT2 t04 */\nextern void (*alamo_lua_gc_hook) (lua_State *L, int end);  /* alamo: OPT2 t04 */\n")
# VM hot-path inlining (pure speedup, bit-identical semantics / GC / serials): inline string-key & array table lookup
# and fast-path hook/compare/forloop ops in lvm.c to eliminate cross-TU calls on every global/field/loop step.
alamo_lua_patch(lbaselib.c
  "    lua_rawgeti(L, 1, (int)i);\n    return (lua_isnil(L, -1)) ? 0 : 2;\n  }\n}\n"
  "    lua_rawgeti(L, 1, (int)i);\n    return (lua_isnil(L, -1)) ? 0 : 2;\n  }\n}\n\nextern const lua_CFunction alamo_luaB_next_ptr = luaB_next;  /* alamo: OP_TFORLOOP fast path */\nextern const lua_CFunction alamo_luaB_ipairs_ptr = luaB_ipairs;\n")
alamo_lua_patch(lbaselib.c
  "  luaL_checkstack(L, n, \"table too big to unpack\");\n  for (i=1; i<=n; i++)  /* push arg[1...n] */\n"
  "  luaL_checkstack(L, n, \"table too big to unpack\");\n  if (alamo_lua_unpack_fast(L, 1, n)) return n;  /* alamo: direct array copy */\n  for (i=1; i<=n; i++)  /* push arg[1...n] */\n")
alamo_lua_patch(lvm.c
  "StkId luaV_execute (lua_State *L) {\n  LClosure *cl;\n  TObject *k;\n  const Instruction *pc;\n"
  "extern const lua_CFunction alamo_luaB_next_ptr;  /* alamo: lbaselib.c */\nextern const lua_CFunction alamo_luaB_ipairs_ptr;\n\nstatic inline const TObject *alamo_getstr (Table *t, TString *key) {  /* alamo: single-probe inline luaH_getstr */\n  Node *n = gnode(t, lmod(key->tsv.hash, sizenode(t)));\n  if (ttisstring(gkey(n)) && tsvalue(gkey(n)) == key)\n    return gval(n);\n  n = n->next;\n  while (n) {\n    if (ttisstring(gkey(n)) && tsvalue(gkey(n)) == key)\n      return gval(n);\n    n = n->next;\n  }\n  return &luaO_nilobject;\n}\n\n#define ALAMO_SYNC_HC(stmt) do { if (count_only) L->hookcount = hc; stmt; hc = L->hookcount; count_only = (L->hookmask == LUA_MASKCOUNT); } while (0)\n#define ALAMO_CHECKGC() do { if (G(L)->nblocks >= G(L)->GCthreshold) { ALAMO_SYNC_HC(luaC_collectgarbage(L)); } } while (0)\n\nStkId luaV_execute (lua_State *L) {\n  LClosure *cl;\n  TObject *k;\n  const Instruction *pc;\n  Table *defaultmeta = hvalue(&G(L)->_defaultmeta);\n  int hc = L->hookcount;\n  int count_only = (L->hookmask == LUA_MASKCOUNT);\n")
alamo_lua_patch(lvm.c
  "  if (L->hookmask & LUA_MASKCALL) {\n    L->ci->u.l.pc = &pc;\n    luaD_callhook(L, LUA_HOOKCALL, -1);\n  }\n"
  "  if (L->hookmask & LUA_MASKCALL) {\n    L->ci->u.l.pc = &pc;\n    ALAMO_SYNC_HC(luaD_callhook(L, LUA_HOOKCALL, -1));\n  }\n")
alamo_lua_patch(lvm.c
  "    if ((L->hookmask & (LUA_MASKLINE | LUA_MASKCOUNT)) &&\n        (--L->hookcount == 0 || L->hookmask & LUA_MASKLINE)) {\n      traceexec(L);\n      if (L->ci->state & CI_YIELD) {  /* did hook yield? */\n        L->ci->u.l.savedpc = pc - 1;\n        L->ci->state = CI_YIELD | CI_SAVEDPC;\n        return NULL;\n      }\n    }\n"
  "    if (count_only) {  /* alamo: register-hoisted count-only script budget */\n      if (--hc == 0) {\n        L->hookcount = 0;\n        traceexec(L);\n        hc = L->hookcount;\n        count_only = (L->hookmask == LUA_MASKCOUNT);\n        if (L->ci->state & CI_YIELD) {\n          L->ci->u.l.savedpc = pc - 1;\n          L->ci->state = CI_YIELD | CI_SAVEDPC;\n          return NULL;\n        }\n      }\n    } else if ((L->hookmask & (LUA_MASKLINE | LUA_MASKCOUNT)) &&\n               (--L->hookcount == 0 || (L->hookmask & LUA_MASKLINE))) {\n      traceexec(L);\n      hc = L->hookcount;\n      count_only = (L->hookmask == LUA_MASKCOUNT);\n      if (L->ci->state & CI_YIELD) {  /* did hook yield? */\n        L->ci->u.l.savedpc = pc - 1;\n        L->ci->state = CI_YIELD | CI_SAVEDPC;\n        return NULL;\n      }\n    }\n")
alamo_lua_patch(lvm.c
  "      case OP_GETGLOBAL: {\n        TObject *rb = KBx(i);\n        const TObject *v;\n        lua_assert(ttisstring(rb) && ttistable(&cl->g));\n        v = luaH_getstr(hvalue(&cl->g), tsvalue(rb));\n        if (!ttisnil(v)) { setobj2s(ra, v); }\n        else\n          setobj2s(XRA(i), luaV_index(L, &cl->g, rb, 0));\n        break;\n      }\n      case OP_GETTABLE: {\n        StkId rb = RB(i);\n        TObject *rc = RKC(i);\n        if (ttistable(rb)) {\n          const TObject *v = luaH_get(hvalue(rb), rc);\n          if (!ttisnil(v)) { setobj2s(ra, v); }\n          else\n            setobj2s(XRA(i), luaV_index(L, rb, rc, 0));\n        }\n        else\n          setobj2s(XRA(i), luaV_getnotable(L, rb, rc, 0));\n        break;\n      }\n      case OP_SETGLOBAL: {\n        lua_assert(ttisstring(KBx(i)) && ttistable(&cl->g));\n        luaV_settable(L, &cl->g, KBx(i), ra);\n        break;\n      }\n      case OP_SETUPVAL: {\n        int b = GETARG_B(i);\n        setobj(cl->upvals[b]->v, ra);  /* write barrier */\n        break;\n      }\n      case OP_SETTABLE: {\n        luaV_settable(L, ra, RKB(i), RKC(i));\n        break;\n      }\n"
  "      case OP_GETGLOBAL: {\n        TObject *rb = KBx(i);\n        Table *gh = hvalue(&cl->g);\n        const TObject *v;\n        lua_assert(ttisstring(rb) && ttistable(&cl->g));\n        v = alamo_getstr(gh, tsvalue(rb));\n        if (!ttisnil(v)) { setobj2s(ra, v); }\n        else if (gh->metatable == defaultmeta) { setnilvalue(ra); }\n        else {\n          const TObject *res;\n          ALAMO_SYNC_HC(res = luaV_index(L, &cl->g, rb, 0));\n          setobj2s(XRA(i), res);\n        }\n        break;\n      }\n      case OP_GETTABLE: {\n        StkId rb = RB(i);\n        TObject *rc = RKC(i);\n        if (ttistable(rb)) {\n          Table *h = hvalue(rb);\n          const TObject *v;\n          if (ttisstring(rc)) v = alamo_getstr(h, tsvalue(rc));\n          else if (ttisnumber(rc)) {\n            lua_Number nv = nvalue(rc);\n            if (nv >= 1.0 && nv <= cast(lua_Number, h->sizearray)) {\n              int idx = cast(int, nv);\n              v = (cast(lua_Number, idx) == nv) ? &h->array[idx - 1] : luaH_get(h, rc);\n            } else v = luaH_get(h, rc);\n          } else v = luaH_get(h, rc);\n          if (!ttisnil(v)) { setobj2s(ra, v); }\n          else if (h->metatable == defaultmeta) { setnilvalue(ra); }\n          else {\n            const TObject *tm = fasttm(L, h->metatable, TM_INDEX);\n            if (tm == NULL) { setnilvalue(ra); }\n            else if (ttistable(tm) && ttisstring(rc)) {\n              Table *mh = hvalue(tm);\n              const TObject *mv = alamo_getstr(mh, tsvalue(rc));\n              if (!ttisnil(mv)) { setobj2s(ra, mv); }\n              else if (mh->metatable == defaultmeta) { setnilvalue(ra); }\n              else {\n                const TObject *tm2 = fasttm(L, mh->metatable, TM_INDEX);\n                if (tm2 == NULL) { setnilvalue(ra); }\n                else if (ttistable(tm2)) {\n                  Table *mh2 = hvalue(tm2);\n                  const TObject *mv2 = alamo_getstr(mh2, tsvalue(rc));\n                  if (!ttisnil(mv2)) { setobj2s(ra, mv2); }\n                  else if (mh2->metatable == defaultmeta || fasttm(L, mh2->metatable, TM_INDEX) == NULL) { setnilvalue(ra); }\n                  else { const TObject *res; ALAMO_SYNC_HC(res = luaV_index(L, rb, rc, 0)); setobj2s(XRA(i), res); }\n                }\n                else { const TObject *res; ALAMO_SYNC_HC(res = luaV_index(L, rb, rc, 0)); setobj2s(XRA(i), res); }\n              }\n            }\n            else { const TObject *res; ALAMO_SYNC_HC(res = luaV_index(L, rb, rc, 0)); setobj2s(XRA(i), res); }\n          }\n        }\n        else if (ttisuserdata(rb) && ttisstring(rc)) {\n          const TObject *tm = fasttm(L, uvalue(rb)->uv.metatable, TM_INDEX);\n          if (tm != NULL && ttistable(tm)) {\n            const TObject *mv = alamo_getstr(hvalue(tm), tsvalue(rc));\n            if (!ttisnil(mv)) { setobj2s(ra, mv); break; }\n          }\n          { const TObject *res; ALAMO_SYNC_HC(res = luaV_getnotable(L, rb, rc, 0)); setobj2s(XRA(i), res); }\n        }\n        else {\n          const TObject *res;\n          ALAMO_SYNC_HC(res = luaV_getnotable(L, rb, rc, 0));\n          setobj2s(XRA(i), res);\n        }\n        break;\n      }\n      case OP_SETGLOBAL: {\n        TObject *rb = KBx(i);\n        Table *h = hvalue(&cl->g);\n        const TObject *v;\n        lua_assert(ttisstring(rb) && ttistable(&cl->g));\n        v = alamo_getstr(h, tsvalue(rb));\n        if (!ttisnil(v)) {\n          h->flags = 0;\n          setobj2t(cast(TObject *, v), ra);\n        }\n        else\n          ALAMO_SYNC_HC(luaV_settable(L, &cl->g, rb, ra));\n        break;\n      }\n      case OP_SETUPVAL: {\n        int b = GETARG_B(i);\n        setobj(cl->upvals[b]->v, ra);  /* write barrier */\n        break;\n      }\n      case OP_SETTABLE: {\n        TObject *rb = RKB(i);\n        TObject *rc = RKC(i);\n        if (ttistable(ra)) {\n          Table *h = hvalue(ra);\n          if (ttisstring(rb)) {\n            const TObject *v = alamo_getstr(h, tsvalue(rb));\n            if (!ttisnil(v)) {\n              h->flags = 0;\n              setobj2t(cast(TObject *, v), rc);\n              break;\n            }\n          } else if (ttisnumber(rb)) {\n            lua_Number nv = nvalue(rb);\n            if (nv >= 1.0 && nv <= cast(lua_Number, h->sizearray)) {\n              int idx = cast(int, nv);\n              if (cast(lua_Number, idx) == nv) {\n                TObject *v = &h->array[idx - 1];\n                if (!ttisnil(v) || h->metatable == defaultmeta) {\n                  h->flags = 0;\n                  setobj2t(v, rc);\n                  break;\n                }\n              }\n            }\n          }\n        }\n        ALAMO_SYNC_HC(luaV_settable(L, ra, rb, rc));\n        break;\n      }\n")
alamo_lua_patch(lvm.c
  "      case OP_NEWTABLE: {\n        int b = GETARG_B(i);\n        b = fb2int(b);\n        sethvalue(ra, luaH_new(L, b, GETARG_C(i)));\n        luaC_checkGC(L);\n        break;\n      }\n"
  "      case OP_NEWTABLE: {\n        int b = GETARG_B(i);\n        b = fb2int(b);\n        sethvalue(ra, luaH_new(L, b, GETARG_C(i)));\n        ALAMO_CHECKGC();\n        break;\n      }\n")
alamo_lua_patch(lvm.c
  "        if (ttistable(rb)) {\n          const TObject *v = luaH_getstr(hvalue(rb), tsvalue(rc));\n          if (!ttisnil(v)) { setobj2s(ra, v); }\n          else\n            setobj2s(XRA(i), luaV_index(L, rb, rc, 0));\n        }\n        else\n          setobj2s(XRA(i), luaV_getnotable(L, rb, rc, 0));\n"
  "        if (ttistable(rb)) {\n          Table *h = hvalue(rb);\n          const TObject *v = alamo_getstr(h, tsvalue(rc));\n          if (!ttisnil(v)) { setobj2s(ra, v); }\n          else if (h->metatable == defaultmeta) { setnilvalue(ra); }\n          else {\n            const TObject *tm = fasttm(L, h->metatable, TM_INDEX);\n            if (tm == NULL) { setnilvalue(ra); }\n            else if (ttistable(tm)) {\n              Table *mh = hvalue(tm);\n              const TObject *mv = alamo_getstr(mh, tsvalue(rc));\n              if (!ttisnil(mv)) { setobj2s(ra, mv); }\n              else if (mh->metatable == defaultmeta) { setnilvalue(ra); }\n              else {\n                const TObject *tm2 = fasttm(L, mh->metatable, TM_INDEX);\n                if (tm2 == NULL) { setnilvalue(ra); }\n                else if (ttistable(tm2)) {\n                  Table *mh2 = hvalue(tm2);\n                  const TObject *mv2 = alamo_getstr(mh2, tsvalue(rc));\n                  if (!ttisnil(mv2)) { setobj2s(ra, mv2); }\n                  else if (mh2->metatable == defaultmeta || fasttm(L, mh2->metatable, TM_INDEX) == NULL) { setnilvalue(ra); }\n                  else { const TObject *res; ALAMO_SYNC_HC(res = luaV_index(L, rb, rc, 0)); setobj2s(XRA(i), res); }\n                }\n                else { const TObject *res; ALAMO_SYNC_HC(res = luaV_index(L, rb, rc, 0)); setobj2s(XRA(i), res); }\n              }\n            }\n            else { const TObject *res; ALAMO_SYNC_HC(res = luaV_index(L, rb, rc, 0)); setobj2s(XRA(i), res); }\n          }\n        }\n        else if (ttisuserdata(rb)) {\n          const TObject *tm = fasttm(L, uvalue(rb)->uv.metatable, TM_INDEX);\n          if (tm != NULL && ttistable(tm)) {\n            const TObject *mv = alamo_getstr(hvalue(tm), tsvalue(rc));\n            if (!ttisnil(mv)) { setobj2s(ra, mv); break; }\n          }\n          { const TObject *res; ALAMO_SYNC_HC(res = luaV_getnotable(L, rb, rc, 0)); setobj2s(XRA(i), res); }\n        }\n        else {\n          const TObject *res;\n          ALAMO_SYNC_HC(res = luaV_getnotable(L, rb, rc, 0));\n          setobj2s(XRA(i), res);\n        }\n")
alamo_lua_patch(lvm.c
  "      case OP_ADD: {\n        TObject *rb = RKB(i);\n        TObject *rc = RKC(i);\n        if (ttisnumber(rb) && ttisnumber(rc)) {\n          setnvalue(ra, nvalue(rb) + nvalue(rc));\n        }\n        else\n          Arith(L, ra, rb, rc, TM_ADD);\n        break;\n      }\n      case OP_SUB: {\n        TObject *rb = RKB(i);\n        TObject *rc = RKC(i);\n        if (ttisnumber(rb) && ttisnumber(rc)) {\n          setnvalue(ra, nvalue(rb) - nvalue(rc));\n        }\n        else\n          Arith(L, ra, rb, rc, TM_SUB);\n        break;\n      }\n      case OP_MUL: {\n        TObject *rb = RKB(i);\n        TObject *rc = RKC(i);\n        if (ttisnumber(rb) && ttisnumber(rc)) {\n          setnvalue(ra, nvalue(rb) * nvalue(rc));\n        }\n        else\n          Arith(L, ra, rb, rc, TM_MUL);\n        break;\n      }\n      case OP_DIV: {\n        TObject *rb = RKB(i);\n        TObject *rc = RKC(i);\n        if (ttisnumber(rb) && ttisnumber(rc)) {\n          setnvalue(ra, nvalue(rb) / nvalue(rc));\n        }\n        else\n          Arith(L, ra, rb, rc, TM_DIV);\n        break;\n      }\n      case OP_POW: {\n        Arith(L, ra, RKB(i), RKC(i), TM_POW);\n        break;\n      }\n      case OP_UNM: {\n        const TObject *rb = RB(i);\n        TObject temp;\n        if (tonumber(rb, &temp)) {\n          setnvalue(ra, -nvalue(rb));\n        }\n        else {\n          setnilvalue(&temp);\n          if (!call_binTM(L, RB(i), &temp, ra, TM_UNM))\n            luaG_aritherror(L, RB(i), &temp);\n        }\n        break;\n      }\n"
  "      case OP_ADD: {\n        TObject *rb = RKB(i);\n        TObject *rc = RKC(i);\n        if (ttisnumber(rb) && ttisnumber(rc)) {\n          setnvalue(ra, nvalue(rb) + nvalue(rc));\n        }\n        else\n          ALAMO_SYNC_HC(Arith(L, ra, rb, rc, TM_ADD));\n        break;\n      }\n      case OP_SUB: {\n        TObject *rb = RKB(i);\n        TObject *rc = RKC(i);\n        if (ttisnumber(rb) && ttisnumber(rc)) {\n          setnvalue(ra, nvalue(rb) - nvalue(rc));\n        }\n        else\n          ALAMO_SYNC_HC(Arith(L, ra, rb, rc, TM_SUB));\n        break;\n      }\n      case OP_MUL: {\n        TObject *rb = RKB(i);\n        TObject *rc = RKC(i);\n        if (ttisnumber(rb) && ttisnumber(rc)) {\n          setnvalue(ra, nvalue(rb) * nvalue(rc));\n        }\n        else\n          ALAMO_SYNC_HC(Arith(L, ra, rb, rc, TM_MUL));\n        break;\n      }\n      case OP_DIV: {\n        TObject *rb = RKB(i);\n        TObject *rc = RKC(i);\n        if (ttisnumber(rb) && ttisnumber(rc)) {\n          setnvalue(ra, nvalue(rb) / nvalue(rc));\n        }\n        else\n          ALAMO_SYNC_HC(Arith(L, ra, rb, rc, TM_DIV));\n        break;\n      }\n      case OP_POW: {\n        ALAMO_SYNC_HC(Arith(L, ra, RKB(i), RKC(i), TM_POW));\n        break;\n      }\n      case OP_UNM: {\n        const TObject *rb = RB(i);\n        TObject temp;\n        if (ttisnumber(rb)) {\n          setnvalue(ra, -nvalue(rb));\n        }\n        else if (tonumber(rb, &temp)) {\n          setnvalue(ra, -nvalue(rb));\n        }\n        else {\n          setnilvalue(&temp);\n          ALAMO_SYNC_HC(if (!call_binTM(L, RB(i), &temp, ra, TM_UNM)) luaG_aritherror(L, RB(i), &temp));\n        }\n        break;\n      }\n")
alamo_lua_patch(lvm.c
  "      case OP_EQ: {\n        if (equalobj(L, RKB(i), RKC(i)) != GETARG_A(i)) pc++;\n        else dojump(pc, GETARG_sBx(*pc) + 1);\n        break;\n      }\n      case OP_LT: {\n        if (luaV_lessthan(L, RKB(i), RKC(i)) != GETARG_A(i)) pc++;\n        else dojump(pc, GETARG_sBx(*pc) + 1);\n        break;\n      }\n      case OP_LE: {\n        if (luaV_lessequal(L, RKB(i), RKC(i)) != GETARG_A(i)) pc++;\n        else dojump(pc, GETARG_sBx(*pc) + 1);\n        break;\n      }\n"
  "      case OP_EQ: {\n        const TObject *rb = RKB(i);\n        const TObject *rc = RKC(i);\n        int eq;\n        if (ttype(rb) != ttype(rc)) eq = 0;\n        else if (ttisnumber(rb)) eq = (nvalue(rb) == nvalue(rc));\n        else if (ttisstring(rb)) eq = (tsvalue(rb) == tsvalue(rc));\n        else if (ttisnil(rb)) eq = 1;\n        else if (ttisboolean(rb)) eq = (bvalue(rb) == bvalue(rc));\n        else ALAMO_SYNC_HC(eq = equalobj(L, rb, rc));\n        if (eq != GETARG_A(i)) pc++;\n        else dojump(pc, GETARG_sBx(*pc) + 1);\n        break;\n      }\n      case OP_LT: {\n        const TObject *rb = RKB(i);\n        const TObject *rc = RKC(i);\n        int lt;\n        if (ttisnumber(rb) && ttisnumber(rc)) lt = (nvalue(rb) < nvalue(rc));\n        else ALAMO_SYNC_HC(lt = luaV_lessthan(L, rb, rc));\n        if (lt != GETARG_A(i)) pc++;\n        else dojump(pc, GETARG_sBx(*pc) + 1);\n        break;\n      }\n      case OP_LE: {\n        const TObject *rb = RKB(i);\n        const TObject *rc = RKC(i);\n        int le;\n        if (ttisnumber(rb) && ttisnumber(rc)) le = (nvalue(rb) <= nvalue(rc));\n        else ALAMO_SYNC_HC(le = luaV_lessequal(L, rb, rc));\n        if (le != GETARG_A(i)) pc++;\n        else dojump(pc, GETARG_sBx(*pc) + 1);\n        break;\n      }\n")
alamo_lua_patch(lvm.c
  "      case OP_FORLOOP: {\n        lua_Number step, idx, limit;\n        const TObject *plimit = ra+1;\n        const TObject *pstep = ra+2;\n        if (!ttisnumber(ra))\n          luaG_runerror(L, \"`for' initial value must be a number\");\n        if (!tonumber(plimit, ra+1))\n          luaG_runerror(L, \"`for' limit must be a number\");\n        if (!tonumber(pstep, ra+2))\n          luaG_runerror(L, \"`for' step must be a number\");\n"
  "      case OP_FORLOOP: {\n        lua_Number step, idx, limit;\n        const TObject *plimit = ra+1;\n        const TObject *pstep = ra+2;\n        if (!(ttisnumber(ra) && ttisnumber(plimit) && ttisnumber(pstep))) {\n          if (count_only) L->hookcount = hc;\n          if (!ttisnumber(ra))\n            luaG_runerror(L, \"`for' initial value must be a number\");\n          if (!tonumber(plimit, ra+1))\n            luaG_runerror(L, \"`for' limit must be a number\");\n          if (!tonumber(pstep, ra+2))\n            luaG_runerror(L, \"`for' step must be a number\");\n        }\n")
alamo_lua_patch(lvm.c
  "      case OP_CALL:\n      case OP_TAILCALL: {\n        StkId firstResult;\n        int b = GETARG_B(i);\n        int nresults;\n        if (b != 0) L->top = ra+b;  /* else previous instruction set top */\n        nresults = GETARG_C(i) - 1;\n        firstResult = luaD_precall(L, ra);\n        if (firstResult) {\n          if (firstResult > L->top) {  /* yield? */\n            lua_assert(L->ci->state == (CI_C | CI_YIELD));\n            (L->ci - 1)->u.l.savedpc = pc;\n            (L->ci - 1)->state = CI_SAVEDPC;\n            return NULL;\n          }\n          /* it was a C function (`precall' called it); adjust results */\n          luaD_poscall(L, nresults, firstResult);\n          if (nresults >= 0) L->top = L->ci->top;\n        }\n"
  "      case OP_CALL:\n      case OP_TAILCALL: {\n        StkId firstResult;\n        int b = GETARG_B(i);\n        int nresults;\n        if (b != 0) L->top = ra+b;  /* else previous instruction set top */\n        nresults = GETARG_C(i) - 1;\n        if (ttisfunction(ra) && !(L->hookmask & (LUA_MASKCALL | LUA_MASKRET)) && (L->ci + 1 < L->end_ci)) {  /* alamo: inline C/Lua call & tailcall */\n          Closure *fcl = clvalue(ra);\n          if (fcl->c.isC) {\n            if (L->stack_last - L->top > LUA_MINSTACK) {\n              CallInfo *ci = ++L->ci;\n              int n;\n              L->base = ci->base = ra + 1;\n              ci->top = L->top + LUA_MINSTACK;\n              ci->state = CI_C;\n              if (count_only) L->hookcount = hc;\n              n = (*fcl->c.f)(L);\n              hc = L->hookcount;\n              count_only = (L->hookmask == LUA_MASKCOUNT);\n              firstResult = L->top - n;\n              if (firstResult > L->top) {\n                lua_assert(L->ci->state == (CI_C | CI_YIELD));\n                (L->ci - 1)->u.l.savedpc = pc;\n                (L->ci - 1)->state = CI_SAVEDPC;\n                return NULL;\n              }\n              {\n                StkId res = L->base - 1;\n                int w = nresults;\n                L->ci--;\n                L->base = L->ci->base;\n                while (w != 0 && firstResult < L->top) {\n                  setobjs2s(res++, firstResult++);\n                  w--;\n                }\n                while (w-- > 0) setnilvalue(res++);\n                L->top = (nresults >= 0) ? L->ci->top : res;\n              }\n              break;\n            }\n          } else {\n            Proto *p = fcl->l.p;\n            if (!p->is_vararg && (L->stack_last - L->top > p->maxstacksize)) {\n              if (GET_OPCODE(i) == OP_CALL) {\n                CallInfo *ci;\n                L->ci->u.l.savedpc = pc;\n                L->ci->state = (CI_SAVEDPC | CI_CALLING);\n                ci = ++L->ci;\n                L->base = ci->base = ra + 1;\n                ci->top = L->base + p->maxstacksize;\n                ci->u.l.savedpc = p->code;\n                ci->u.l.tailcalls = 0;\n                ci->state = CI_SAVEDPC;\n                while (L->top < ci->top) setnilvalue(L->top++);\n                L->top = ci->top;\n                goto retentry;\n              } else {\n                StkId tbase = L->ci->base;\n                int aux;\n                int limit = p->maxstacksize + 1;\n                int count = cast(int, L->top - ra);\n                if (count > limit) count = limit;\n                if (L->openupval) luaF_close(L, tbase);\n                for (aux = 0; aux < count; aux++)\n                  setobjs2s(tbase + aux - 1, ra + aux);\n                for (; aux < limit; aux++)\n                  setnilvalue(tbase + aux - 1);\n                L->ci->top = L->top = tbase + p->maxstacksize;\n                L->ci->u.l.savedpc = p->code;\n                L->ci->u.l.tailcalls++;\n                L->ci->state = CI_SAVEDPC;\n                L->base = tbase;\n                goto retentry;\n              }\n            }\n          }\n        }\n        ALAMO_SYNC_HC(firstResult = luaD_precall(L, ra));\n        if (firstResult) {\n          if (firstResult > L->top) {  /* yield? */\n            lua_assert(L->ci->state == (CI_C | CI_YIELD));\n            (L->ci - 1)->u.l.savedpc = pc;\n            (L->ci - 1)->state = CI_SAVEDPC;\n            return NULL;\n          }\n          /* it was a C function (`precall' called it); adjust results */\n          ALAMO_SYNC_HC(luaD_poscall(L, nresults, firstResult));\n          if (nresults >= 0) L->top = L->ci->top;\n        }\n")
alamo_lua_patch(lvm.c
  "      case OP_CONCAT: {\n        int b = GETARG_B(i);\n        int c = GETARG_C(i);\n        luaV_concat(L, c-b+1, c);  /* may change `base' (and `ra') */\n        base = L->base;\n        setobjs2s(RA(i), base+b);\n        luaC_checkGC(L);\n        break;\n      }\n"
  "      case OP_CONCAT: {\n        int b = GETARG_B(i);\n        int c = GETARG_C(i);\n        if (ttisstring(base + c)) {  /* alamo: 2..N-string concat fast path */\n          size_t lc = tsvalue(base + c)->tsv.len;\n          if (c == b + 1 && ttisstring(base + b)) {\n            size_t l1 = tsvalue(base + b)->tsv.len;\n            if (lc == 0) {\n              setobjs2s(ra, base + b);\n              ALAMO_CHECKGC();\n              break;\n            } else if (l1 == 0 && lc <= G(L)->buff.buffsize) {\n              setobjs2s(base + b, base + c);\n              setobjs2s(ra, base + c);\n              ALAMO_CHECKGC();\n              break;\n            } else if (l1 <= MAX_SIZET - lc) {\n              size_t tl = l1 + lc;\n              char *buf = (tl <= G(L)->buff.buffsize) ? G(L)->buff.buffer : luaZ_openspace(L, &G(L)->buff, tl);\n              memcpy(buf, svalue(base + b), l1);\n              memcpy(buf + l1, svalue(base + c), lc);\n              setsvalue2s(base + b, luaS_newlstr(L, buf, tl));\n              setobjs2s(ra, base + b);\n              ALAMO_CHECKGC();\n              break;\n            }\n          } else if (c > b + 1 && lc > 0) {\n            size_t tl = lc;\n            int idx = c - 1;\n            int ok = 1;\n            for (; idx >= b; idx--) {\n              if (!ttisstring(base + idx)) { ok = 0; break; }\n              size_t li = tsvalue(base + idx)->tsv.len;\n              if (li > MAX_SIZET - tl) { ok = 0; break; }\n              tl += li;\n            }\n            if (ok) {\n              char *buf = (tl <= G(L)->buff.buffsize) ? G(L)->buff.buffer : luaZ_openspace(L, &G(L)->buff, tl);\n              size_t off = 0;\n              for (idx = b; idx <= c; idx++) {\n                size_t li = tsvalue(base + idx)->tsv.len;\n                memcpy(buf + off, svalue(base + idx), li);\n                off += li;\n              }\n              setsvalue2s(base + b, luaS_newlstr(L, buf, tl));\n              setobjs2s(ra, base + b);\n              ALAMO_CHECKGC();\n              break;\n            }\n          }\n        }\n        ALAMO_SYNC_HC(luaV_concat(L, c-b+1, c));  /* may change `base' (and `ra') */\n        base = L->base;\n        setobjs2s(RA(i), base+b);\n        ALAMO_CHECKGC();\n        break;\n      }\n")
alamo_lua_patch(lvm.c
  "        bc &= ~(LFIELDS_PER_FLUSH-1);  /* bc = bc - bc%FPF */\n        for (; n > 0; n--)\n          setobj2t(luaH_setnum(L, h, bc+n), ra+n);  /* write barrier */\n        break;\n"
  "        bc &= ~(LFIELDS_PER_FLUSH-1);  /* bc = bc - bc%FPF */\n        if (bc + n <= h->sizearray) {  /* alamo: direct array populate */\n          TObject *arr = h->array + bc - 1;\n          for (; n > 0; n--)\n            setobj2t(arr + n, ra + n);\n        } else {\n          for (; n > 0; n--)\n            setobj2t(luaH_setnum(L, h, bc+n), ra+n);  /* write barrier */\n        }\n        break;\n")
alamo_lua_patch(lstring.c
  "    if (ts->tsv.len == l && (memcmp(str, getstr(ts), l) == 0))\n"
  "    if (ts->tsv.hash == h && ts->tsv.len == l && (memcmp(str, getstr(ts), l) == 0))  /* alamo: hash before memcmp */\n")
alamo_lua_patch(ltablib.c
  "#include \"lualib.h\"\n"
  "#include \"lualib.h\"\n\nLUA_API int alamo_lua_tinsert_fast (lua_State *L, int idx, int pos, int n, int val_idx);  /* alamo: lapi.c */\nLUA_API int alamo_lua_tremove_fast (lua_State *L, int idx, int pos, int n);  /* alamo: lapi.c */\n")
alamo_lua_patch(ltablib.c
  "  luaL_setn(L, 1, n);  /* new size */\n  while (--n >= pos) {  /* move up elements */\n"
  "  luaL_setn(L, 1, n);  /* new size */\n  if (alamo_lua_tinsert_fast(L, 1, pos, n, v)) return 0;  /* alamo: direct array shift */\n  while (--n >= pos) {  /* move up elements */\n")
alamo_lua_patch(ltablib.c
  "  luaL_setn(L, 1, n-1);  /* t.n = n-1 */\n  lua_rawgeti(L, 1, pos);  /* result = t[pos] */\n"
  "  luaL_setn(L, 1, n-1);  /* t.n = n-1 */\n  if (alamo_lua_tremove_fast(L, 1, pos, n)) return 1;  /* alamo: direct array shift */\n  lua_rawgeti(L, 1, pos);  /* result = t[pos] */\n")
alamo_lua_patch(lstrlib.c
  "static int str_lower (lua_State *L) {\n  size_t l;\n  size_t i;\n  luaL_Buffer b;\n  const char *s = luaL_checklstring(L, 1, &l);\n  luaL_buffinit(L, &b);\n"
  "static int str_lower (lua_State *L) {\n  size_t l;\n  size_t i;\n  luaL_Buffer b;\n  const char *s = luaL_checklstring(L, 1, &l);\n  if (l <= 256) {  /* alamo: fast ASCII lowercase */\n    char tmp[256];\n    for (i = 0; i < l; i++) {\n      unsigned char c = uchar(s[i]);\n      tmp[i] = (char)((c >= 'A' && c <= 'Z') ? (c + ('a' - 'A')) : c);\n    }\n    lua_pushlstring(L, tmp, l);\n    return 1;\n  }\n  luaL_buffinit(L, &b);\n")
alamo_lua_patch(lstrlib.c
  "static int str_upper (lua_State *L) {\n  size_t l;\n  size_t i;\n  luaL_Buffer b;\n  const char *s = luaL_checklstring(L, 1, &l);\n  luaL_buffinit(L, &b);\n"
  "static int str_upper (lua_State *L) {\n  size_t l;\n  size_t i;\n  luaL_Buffer b;\n  const char *s = luaL_checklstring(L, 1, &l);\n  if (l <= 256) {  /* alamo: fast ASCII uppercase */\n    char tmp[256];\n    for (i = 0; i < l; i++) {\n      unsigned char c = uchar(s[i]);\n      tmp[i] = (char)((c >= 'a' && c <= 'z') ? (c - ('a' - 'A')) : c);\n    }\n    lua_pushlstring(L, tmp, l);\n    return 1;\n  }\n  luaL_buffinit(L, &b);\n")
alamo_lua_patch(lstrlib.c
  "  luaL_Buffer b;\n  luaL_buffinit(L, &b);\n  while (strfrmt < strfrmt_end) {\n    if (*strfrmt != '%')\n      luaL_putchar(&b, *strfrmt++);\n    else if (*++strfrmt == '%')\n      luaL_putchar(&b, *strfrmt++);  /* %% */\n    else { /* format item */\n"
  "  luaL_Buffer b;\n  if (sfl <= LUAL_BUFFERSIZE && memchr(strfrmt, '%', sfl) == NULL) {  /* alamo: literal-only format fast path */\n    lua_pushlstring(L, strfrmt, sfl);\n    return 1;\n  }\n  luaL_buffinit(L, &b);\n  while (strfrmt < strfrmt_end) {\n    if (*strfrmt != '%') {\n      const char *pct = (const char *)memchr(strfrmt, '%', (size_t)(strfrmt_end - strfrmt));\n      size_t lit_len = pct ? (size_t)(pct - strfrmt) : (size_t)(strfrmt_end - strfrmt);\n      luaL_addlstring(&b, strfrmt, lit_len);\n      strfrmt += lit_len;\n    }\n    else if (*++strfrmt == '%')\n      luaL_putchar(&b, *strfrmt++);  /* %% */\n    else if (*strfrmt == 's') {  /* alamo: plain %s fast path */\n      size_t l;\n      const char *s;\n      strfrmt++;\n      arg++;\n      s = luaL_checklstring(L, arg, &l);\n      if (l >= 100) {\n        lua_pushvalue(L, arg);\n        luaL_addvalue(&b);\n      } else {\n        const char *nul = (const char *)memchr(s, 0, l);\n        luaL_addlstring(&b, s, nul ? (size_t)(nul - s) : l);\n      }\n    }\n    else { /* format item */\n")
alamo_lua_patch(lvm.c
  "        if (!(ci->state & CI_CALLING)) {\n          lua_assert((ci->state & CI_C) || ci->u.l.pc != &pc);\n          return ra;  /* no: return */\n        }\n        else {  /* yes: continue its execution */\n          int nresults;\n          lua_assert(ttisfunction(ci->base - 1) && (ci->state & CI_SAVEDPC));\n          lua_assert(GET_OPCODE(*(ci->u.l.savedpc - 1)) == OP_CALL);\n          nresults = GETARG_C(*(ci->u.l.savedpc - 1)) - 1;\n          luaD_poscall(L, nresults, ra);\n          if (nresults >= 0) L->top = L->ci->top;\n          goto retentry;\n        }\n"
  "        if (!(ci->state & CI_CALLING)) {\n          lua_assert((ci->state & CI_C) || ci->u.l.pc != &pc);\n          if (count_only) L->hookcount = hc;\n          return ra;  /* no: return */\n        }\n        else {  /* yes: continue its execution */\n          int nresults;\n          lua_assert(ttisfunction(ci->base - 1) && (ci->state & CI_SAVEDPC));\n          lua_assert(GET_OPCODE(*(ci->u.l.savedpc - 1)) == OP_CALL);\n          nresults = GETARG_C(*(ci->u.l.savedpc - 1)) - 1;\n          if (!(L->hookmask & LUA_MASKRET)) {  /* alamo: inline Lua return poscall */\n            StkId res = L->base - 1;\n            StkId firstResult = ra;\n            int w = nresults;\n            L->ci--;\n            L->base = L->ci->base;\n            while (w != 0 && firstResult < L->top) {\n              setobjs2s(res++, firstResult++);\n              w--;\n            }\n            while (w-- > 0) setnilvalue(res++);\n            L->top = (nresults >= 0) ? L->ci->top : res;\n          } else {\n            ALAMO_SYNC_HC(luaD_poscall(L, nresults, ra));\n            if (nresults >= 0) L->top = L->ci->top;\n          }\n          goto retentry;\n        }\n")
alamo_lua_patch(lvm.c
  "      case OP_TFORLOOP: {\n        int nvar = GETARG_C(i) + 1;\n        StkId cb = ra + nvar + 2;  /* call base */\n        setobjs2s(cb, ra);\n        setobjs2s(cb+1, ra+1);\n        setobjs2s(cb+2, ra+2);\n        L->top = cb+3;  /* func. + 2 args (state and index) */\n        luaD_call(L, cb, nvar);\n"
  "      case OP_TFORLOOP: {\n        int nvar = GETARG_C(i) + 1;\n        StkId cb;\n        if (ttisfunction(ra) && clvalue(ra)->c.isC && ttistable(ra + 1) &&\n            !(L->hookmask & (LUA_MASKCALL | LUA_MASKRET))) {  /* alamo: inline pairs/ipairs */\n          lua_CFunction f = clvalue(ra)->c.f;\n          if (f == alamo_luaB_ipairs_ptr && ttisnumber(ra + 2)) {\n            lua_Number idx = nvalue(ra + 2) + 1;\n            if (idx >= 1.0 && idx <= 2147483647.0 && cast(lua_Number, cast(int, idx)) == idx) {\n              int k = cast(int, idx);\n              Table *h = hvalue(ra + 1);\n              const TObject *v = (cast(unsigned int, k - 1) < cast(unsigned int, h->sizearray))\n                                   ? &h->array[k - 1]\n                                   : luaH_getnum(h, k);\n              int j;\n              if (ttisnil(v)) {\n                for (j = 0; j < nvar; j++) setnilvalue(ra + 2 + j);\n                ALAMO_CHECKGC();\n                pc++;\n              } else {\n                setnvalue(ra + 2, idx);\n                if (nvar >= 2) setobj2s(ra + 3, v);\n                for (j = 2; j < nvar; j++) setnilvalue(ra + 2 + j);\n                ALAMO_CHECKGC();\n                dojump(pc, GETARG_sBx(*pc) + 1);\n              }\n              break;\n            }\n          } else if (f == alamo_luaB_next_ptr) {\n            int j;\n            if (count_only) L->hookcount = hc;\n            if (luaH_next(L, hvalue(ra + 1), ra + 2)) {\n              for (j = 2; j < nvar; j++) setnilvalue(ra + 2 + j);\n              ALAMO_CHECKGC();\n              dojump(pc, GETARG_sBx(*pc) + 1);\n            } else {\n              for (j = 0; j < nvar; j++) setnilvalue(ra + 2 + j);\n              ALAMO_CHECKGC();\n              pc++;\n            }\n            break;\n          }\n        }\n        cb = ra + nvar + 2;  /* call base */\n        setobjs2s(cb, ra);\n        setobjs2s(cb+1, ra+1);\n        setobjs2s(cb+2, ra+2);\n        L->top = cb+3;  /* func. + 2 args (state and index) */\n        ALAMO_SYNC_HC(luaD_call(L, cb, nvar));\n")
alamo_lua_patch(lvm.c
  "        setclvalue(ra, ncl);\n        luaC_checkGC(L);\n        break;\n"
  "        setclvalue(ra, ncl);\n        ALAMO_CHECKGC();\n        break;\n")

# The Lua debugger (src/debugger.cpp), development builds only:
#   * a line hook gets no stack room of its own. It pushes nothing, and growing the stack would change Lua's byte count
#     and so the moment of the next collection: a debugged run must stay the same run;
#   * coroutine.resume and coroutine.wrap go through alamo_lua_coresume, since a coroutine a script makes has no hook;
#   * alamo_lua_raised hears of an error before it unwinds. alamo_lua_catches knows pcall and xpcall, and
#     alamo_lua_rethrows the function coroutine.wrap returns.
if(ALAMO_DEV_TOOLS)
  alamo_lua_patch(ldo.c
    "    luaD_checkstack(L, LUA_MINSTACK);  /* ensure minimum stack size */\n    L->ci->top = L->top + LUA_MINSTACK;\n    L->allowhook = 0;"
    "    if (event != LUA_HOOKLINE) luaD_checkstack(L, LUA_MINSTACK);  /* ensure minimum stack size */\n    L->ci->top = L->top + LUA_MINSTACK;\n    L->allowhook = 0;")
  alamo_lua_patch(lbaselib.c "static int auxresume (lua_State *L, lua_State *co, int narg) {\n"
    "int (*alamo_lua_coresume) (lua_State *co, int narg) = lua_resume;\n\nstatic int auxresume (lua_State *L, lua_State *co, int narg) {\n")
  alamo_lua_patch(lbaselib.c "  status = lua_resume(co, narg);\n" "  status = alamo_lua_coresume(co, narg);\n")
  alamo_lua_patch(ldebug.c "void luaG_errormsg (lua_State *L) {\n"
    "void (*alamo_lua_raised) (lua_State *L) = NULL;\n\nvoid luaG_errormsg (lua_State *L) {\n  if (alamo_lua_raised) alamo_lua_raised(L);\n")
  alamo_lua_patch(lbaselib.c "static const luaL_reg co_funcs[] = {\n"
    "int alamo_lua_catches (lua_CFunction f) { return f == luaB_pcall || f == luaB_xpcall; }\nint alamo_lua_rethrows (lua_CFunction f) { return f == luaB_auxwrap; }\n\nstatic const luaL_reg co_funcs[] = {\n")
endif()

file(GLOB _lua_all_src RELATIVE "${ALAMO_LUA_DIR}/src" "${ALAMO_LUA_DIR}/src/*.c" "${ALAMO_LUA_DIR}/src/*.h")
file(GLOB _lua_all_lib RELATIVE "${ALAMO_LUA_DIR}/src/lib" "${ALAMO_LUA_DIR}/src/lib/*.c")
set(_lua_sources "")
set(_lua_applied 0)
foreach(f IN LISTS _lua_all_src _lua_all_lib)
  if(EXISTS "${ALAMO_LUA_DIR}/src/${f}")
    set(_in "${ALAMO_LUA_DIR}/src/${f}")
  else()
    set(_in "${ALAMO_LUA_DIR}/src/lib/${f}")
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_in}")
  file(READ "${_in}" _text)
  string(REPLACE "\r\n" "\n" _text "${_text}")
  foreach(p IN LISTS _lua_patches)
    if(_lp_${p}_file STREQUAL f)
      string(FIND "${_text}" "${_lp_${p}_old}" _pos)
      if(_pos EQUAL -1)
        message(FATAL_ERROR "engine/lua: determinism patch ${p} for ${f} does not apply (unexpected Lua source?)")
      endif()
      string(REPLACE "${_lp_${p}_old}" "${_lp_${p}_new}" _text "${_text}")
      math(EXPR _lua_applied "${_lua_applied} + 1")
    endif()
  endforeach()
  set(_out "${_lua_out}/${f}")
  set(_old_text "")
  if(EXISTS "${_out}")
    file(READ "${_out}" _old_text)
  endif()
  if(NOT _old_text STREQUAL _text)
    file(WRITE "${_out}" "${_text}")
  endif()
  get_filename_component(_stem "${f}" NAME_WE)
  get_filename_component(_ext "${f}" EXT)
  if(_ext STREQUAL ".c" AND (_stem IN_LIST _lua_core OR _stem IN_LIST _lua_libs))
    list(APPEND _lua_sources "${_out}")
  endif()
endforeach()
list(LENGTH _lua_patches _lua_npatches)
if(NOT _lua_applied EQUAL _lua_npatches)
  message(FATAL_ERROR "engine/lua: ${_lua_applied} of ${_lua_npatches} determinism patches applied")
endif()
set_source_files_properties(${_lua_sources} PROPERTIES LANGUAGE CXX)

add_library(alamo_lua_vm STATIC ${_lua_sources})
set_property(TARGET alamo_lua_vm PROPERTY PRECOMPILE_HEADERS_REUSE_FROM)
set_property(TARGET alamo_lua_vm PROPERTY DISABLE_PRECOMPILE_HEADERS ON)  # 'register=' define
target_include_directories(alamo_lua_vm SYSTEM PUBLIC "${ALAMO_LUA_DIR}/include")
target_compile_features(alamo_lua_vm PRIVATE cxx_std_20)
# 'register' is gone in C++17; Lua 5.0 still spells it.
target_compile_definitions(alamo_lua_vm PRIVATE register=)
target_compile_options(alamo_lua_vm PRIVATE /W0 /TP)

add_library(alamo_lua STATIC
  src/lua_vm.cpp
  src/gc_schedule.cpp
  src/bindings.cpp
  src/bridge_hooks.cpp  # the hook table (generated bridge_hooks.inc) and the wiring check
  src/bind_engine.cpp
  src/bind_registry.cpp
  src/bind_objects.cpp
  src/bind_objects_abilities.cpp
  src/bind_objects_animation.cpp
  src/bind_objects_containment.cpp
  src/bind_objects_globals.cpp
  src/bind_objects_orders.cpp
  src/bind_objects_proximity.cpp
  src/bind_objects_queries.cpp
  src/bind_objects_reinforcements.cpp
  src/bind_objects_spawn.cpp
  src/bind_objects_state.cpp
  src/bind_players.cpp
  src/player_world.cpp
  src/bind_story.cpp
  src/bind_presentation.cpp
  src/math_lib.cpp
  src/script_loader.cpp
  src/static_scan.cpp
)
add_library(alamo::lua ALIAS alamo_lua)
# --- L1 stage 2, family PRESENTATION (owner: presentation agent) ------------------------------
# PresentationLog / PresentationState (include/alamo/lua/presentation.hpp): the deterministic event
# log and state model the presentation bindings (src/bind_presentation.cpp) write into.
target_sources(alamo_lua PRIVATE src/presentation.cpp)
# --- end PRESENTATION ----------------------------------------------------------------------------
# --- AI family (A2, owner: A2 agent): plan / free-store bindings, include/alamo/lua/ai_bridge.hpp ---
target_sources(alamo_lua PRIVATE src/bind_ai.cpp)
# --- end AI family ---
# --- tactical AI family (A1, owner: A1 agent): land/space task-force orders, tactical queries,
#     include/alamo/lua/ai_tactical_bridge.hpp ---
target_sources(alamo_lua PRIVATE src/bind_ai_tactical.cpp)
# --- end tactical AI family ---
# --- story family (L1 stage 2 / S4): story plot model, include/alamo/lua/story_model.hpp, and event types, story_events.hpp ---
target_sources(alamo_lua PRIVATE src/story_model.cpp src/story_events.cpp src/story_state.cpp)
# --- end story family ---
# --- L1/S4 wave 2b (owner: L1/S4 agent): script gaps (special weapons, TSW, cinematics, markup, parent mode),
#     include/alamo/lua/script_gaps.hpp; test exe alamo_lua_script_gaps_tests (family loop below) ---
target_sources(alamo_lua PRIVATE src/bind_script_gaps.cpp)
# --- end L1/S4 wave 2b ---
# --- fog follow-up (owner: fog follow-up agent): FogOfWar.* / LuaFOWCellsClass.Undo_Reveal, include/alamo/lua/fog_bridge.hpp
#     (legacy docs/re/FOG_OF_WAR.md §6) on engine/tactical/fog (configured before lua); without it the bindings answer as
#     outside a tactical mode. Test exe alamo_lua_fog_tests (family loop below). ---
target_sources(alamo_lua PRIVATE src/bind_fog.cpp)
if(TARGET alamo_tactical_fog)
  target_link_libraries(alamo_lua PUBLIC alamo_tactical_fog)
  target_compile_definitions(alamo_lua PUBLIC ALAMO_LUA_HAVE_FOG=1)
endif()
# --- end fog follow-up ---
# --- L1 final (owner: L1 bindings agent): the last unbound globals / methods, include/alamo/lua/script_remaining.hpp;
#     test exe alamo_lua_script_remaining_tests (family loop below) ---
target_sources(alamo_lua PRIVATE src/bind_script_remaining.cpp src/bind_script_remaining_wrappers.cpp)
# --- end L1 final ---
# --- L1 stage 2, family PLAYERS (owner: players agent) -------------------------------------------
# src/bind_players.cpp + include/alamo/lua/players.hpp read credits/players from the S3 galactic sim
# (alamo_galactic_sim) and evaluate perception equations with engine/ai (alamo_ai, configured after
# lua, so tested by module list, not TARGET). Without both the players family table is empty.
if(TARGET alamo_galactic_sim AND "ai" IN_LIST ALAMO_ENGINE_MODULES AND EXISTS ${PROJECT_SOURCE_DIR}/engine/ai/CMakeLists.txt)
  target_link_libraries(alamo_lua PUBLIC alamo_galactic_sim alamo_ai)
  target_compile_definitions(alamo_lua PUBLIC ALAMO_LUA_PLAYERS=1)
endif()
# --- end PLAYERS ---------------------------------------------------------------------------------
# --- N1 save / load (owner: n1-lua): LuaVm::write / read persist the whole Lua heap (src/vm_persist.cpp). That file
#     reads Lua's internal structures, so it includes the PATCHED internal headers of lua_src (SYSTEM: their macros
#     and declarations are third-party code). Test exe alamo_lua_save_tests (family loop below). ---
target_sources(alamo_lua PRIVATE src/vm_persist.cpp src/chunk_cache.cpp)  # chunk_cache: #109, Lua internals too
target_include_directories(alamo_lua SYSTEM PRIVATE "${_lua_out}")
# q6 t19 (legacy docs/re/LUA_SAVE.md): the per-owner script block (include/alamo/lua/script_save.hpp) on top of LuaVm::write /
# read, shared by the story, GameScoring and object-script saves. Test exe alamo_lua_script_save_tests (family loop).
target_sources(alamo_lua PRIVATE src/script_save.cpp)
# The Lua debugger (docs/DEVELOPMENT.md "Debug a Lua script"). All but debug_server.cpp read Lua's internal structures.
# Test exes alamo_lua_debug_tests, alamo_lua_debug_expr_tests and alamo_lua_debug_step_tests (family loop).
if(ALAMO_DEV_TOOLS)
  target_sources(alamo_lua PRIVATE src/debugger.cpp src/debug_expr.cpp src/debug_inspect.cpp src/debug_server.cpp)
  target_link_libraries(alamo_lua PRIVATE ws2_32)
endif()
# --- end N1 save / load ---
# --- L1 stage 2, family OBJECTS (owner: objects agent) -------------------------------------------
# src/bind_objects.cpp + include/alamo/lua/object_bridge.hpp: Lua orders are EventData run through
# engine/commands' CommandPipeline::execute_direct (legacy docs/re/COMMANDS.md §5). Without engine/commands the
# object bindings still work; orders are then not issued (ALAMO_LUA_HAVE_COMMANDS unset).
if(TARGET alamo_commands)
  target_link_libraries(alamo_lua PUBLIC alamo_commands)
  target_compile_definitions(alamo_lua PUBLIC ALAMO_LUA_HAVE_COMMANDS=1)
endif()
# L1/S4 wave 2a: ability bindings on the S9 AbilitySystem (engine/tactical/abilities, also the single
# UnitAbilityType name table) and Play_Animation / Get_Bone_Position on the R3 AnimWorld (engine/anim). Both
# are configured before lua; without them the bindings keep their stage-2 behaviour (object_bridge.hpp).
if(TARGET alamo_tactical_abilities)
  target_link_libraries(alamo_lua PUBLIC alamo_tactical_abilities)
  target_compile_definitions(alamo_lua PUBLIC ALAMO_LUA_HAVE_ABILITIES=1)
endif()
if(TARGET alamo_anim)
  target_link_libraries(alamo_lua PUBLIC alamo_anim)
  target_compile_definitions(alamo_lua PUBLIC ALAMO_LUA_HAVE_ANIM=1)
endif()
# --- end OBJECTS ---------------------------------------------------------------------------------
target_include_directories(alamo_lua PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(alamo_lua PUBLIC alamo_objects alamo_core alamo_engine_flags PRIVATE alamo_lua_vm)

add_executable(alamo_lua_tests tests/test_lua.cpp)
target_link_libraries(alamo_lua_tests PRIVATE alamo_lua alamo_lua_vm Threads::Threads alamo_test_support alamo_test_heap_count)
if(TARGET alamo_vfs)
  target_link_libraries(alamo_lua_tests PRIVATE alamo_vfs)
  target_compile_definitions(alamo_lua_tests PRIVATE ALAMO_LUA_HAVE_VFS=1)
endif()
add_test(NAME alamo_lua_tests COMMAND alamo_lua_tests)
set_tests_properties(alamo_lua_tests PROPERTIES TIMEOUT 120)

# Consolidated runner for the Lua binding-family tests (L1 stage 2): tests/test_lua_<family>.cpp.
set(_lua_families
  objects players story presentation tactical script_gaps fog script_remaining
  save gc script_save binding_effects binding_args binding_arity runaway)
if(ALAMO_DEV_TOOLS)
  list(APPEND _lua_families debug debug_expr debug_step)
endif()
set(_lua_family_sources "")
foreach(_fam IN LISTS _lua_families)
  list(APPEND _lua_family_sources tests/test_lua_${_fam}.cpp)
endforeach()
add_executable(alamo_lua_family_tests ${_lua_family_sources})
target_link_libraries(alamo_lua_family_tests PRIVATE alamo_lua alamo_lua_vm Threads::Threads alamo_test_runner)
target_include_directories(alamo_lua_family_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(TARGET alamo_vfs)
  target_link_libraries(alamo_lua_family_tests PRIVATE alamo_vfs)
  target_compile_definitions(alamo_lua_family_tests PRIVATE ALAMO_LUA_HAVE_VFS=1)
endif()
# the GC schedule test checks 0 / 1 / 4 / 16 workers on engine/jobs (configured before lua) when it is built.
if(TARGET alamo_jobs)
  target_link_libraries(alamo_lua_family_tests PRIVATE alamo_jobs)
  target_compile_definitions(alamo_lua_family_tests PRIVATE ALAMO_LUA_HAVE_JOBS=1)
endif()
foreach(_fam IN LISTS _lua_families)
  alamo_add_test_case(alamo_lua_family_tests alamo_lua_${_fam}_tests)
  set_tests_properties(alamo_lua_${_fam}_tests PROPERTIES TIMEOUT 120)
endforeach()

# retail return counts of the bindings (docs/re/lua_api.json `returns`, read from the Ghidra decompile by
# tools/gen_retail_returns.py; docs/MODS.md "Binding effect ledger"): the rules on a hand-made decompile. The table and the binding
# ledger stay in step through gen_bindings.py's render (alamo_objects_tag_ledger_lint).
find_program(ALAMO_LINT_PYTHON NAMES python PATHS ${PROJECT_SOURCE_DIR}/toolchain/venv/Scripts NO_DEFAULT_PATH)
find_program(ALAMO_LINT_PYTHON NAMES python python3)
if(ALAMO_LINT_PYTHON)
  add_test(NAME alamo_lua_retail_returns_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_retail_returns.py --selftest)
  set_tests_properties(alamo_lua_retail_returns_selftest PROPERTIES TIMEOUT 60)
endif()
