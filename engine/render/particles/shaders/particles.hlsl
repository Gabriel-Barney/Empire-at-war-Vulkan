// alamo_render_particles (R4): GPU particle simulation + drawing. Clean-room, legacy docs/re/ANIM_PARTICLES.md B and
// legacy docs/formats/SPEC.md 3. Render particles are visual only (B.6): any RNG and float order is allowed here.
//
// Entry points: CSUpdate (age / death / forces / integration of every slot of the packet's emitters), CSSpawn (initial
// state of the CPU's spawn records), CSCompact / CSSort (#1957: the drawn slots of each emitter first in Order, in slot
// order / back-to-front, and their count as the instance count of its indirect draw; one group per emitter), VSMain /
// PSMain (camera-facing or 0x2E ground-aligned quads / triangles expanded from SV_VertexID, one instanced draw per emitter in file order).
// Compute entries are compiled with -D CS (read-write particle buffers); the graphics ones read only.

struct Particle {
    float4 pos_age;   // xyz position (world, or emitter space for object-space emitters), w age (s)
    float4 vel_life;  // xyz velocity, w lifetime (s)
    float4 rnd;       // random colour offsets 0..1 (rgb added, a subtracted)
    float4 misc;      // x rotation (rad), y spin scale (signed), z alive (0/1), w 1 = died on the ground (hidden, frozen)
    float4 ext;       // x spawn scale 1 + r, r uniform in [-R, R], R = chunk 0x12 (#1375, 0x164690 [H]); yzw unused
};

struct ShapeGpu {
    uint4 kind;   // x kind, y sphere on surface, z cylinder on rim
    float4 a;     // box min xyz, w cube half size
    float4 b;     // box max xyz, w sphere radius
    float4 c;     // point xyz, w cylinder radius
    float4 d;     // x cylinder height
};

struct DescGpu {
    float4 accel;      // xyz acceleration, w gravity
    float4 motion;     // x outward speed, y outward acceleration, z inherit factor (0 = off), w tail size
    uint4 flags;       // x bits (kF*), y blend mode, z texture cells, w columns
    float4 rcolor;     // 0x2C
    float4 rot;        // x random scale R (0x12, #1375), y random rotation speed, z weather cube size, w weather camera distance
    float4 weather;    // x fade start, y fade length, z bounciness (0x30), w tail bound D (#1375, particle_kite.hpp)
    ShapeGpu vel;
    ShapeGpu pos;
    uint4 interp[2];   // track interpolation modes 0..6
    float4 tracks[56]; // 7 tracks x 32 samples
};

struct EmitterGpu {
    uint4 info;        // x base, y pool, z desc, w flags (kE*)
    int4 link;         // x parent base (-1), y order base
    float4 prev[3];    // system transform rows at the start of the update
    float4 cur[3];     // rows at the end (draw: current)
    float4 vel_d;      // xyz system velocity, w d (update) / fade (draw)
    float4 color;      // draw: system colour multiplier (scalar setter index 4); update: line radius, length, fraction when info.w & kELineShape (#1215), else unused
};

struct SpawnRec {
    uint slot;
    uint emitter;
    float pre_age;
    float life;
    float lerp;
    uint seed;
    int parent_slot;
    uint flags;      // 1 from death, 2 mesh point
    float4 start;    // xyz: the start position when flags & 2 (emitter space)
};

struct FrameConsts {
    float4 view_proj[4];
    float4 right;     // camera right (world)
    float4 up;        // camera up
    float4 fwd;       // camera forward (looking direction)
    float4 eye;       // xyz eye, w sort range
    float4 wind;      // xyz wind, w d of the packet
    uint4 counts;     // x spawn count, y group count, z wind disturbance records (#733)
    float4 fog_color; // scene fog colour (rgb)
    float4 fog_vals;  // FOG_VALS x, y: f = saturate(x * camera depth + y) (1 = no fog)
    float4 ground;    // terrain grid width, height (vertices), spacing, enabled
    // Blend mode 11 (PrimParticleBumpAlpha, particle_bump.hpp): the scene's light 0 and fill.
    float4 light0_vec;    // DIR_LIGHT_VEC_0 (world, towards the light; zero = no sun)
    float4 light0_dif;    // DIR_LIGHT_DIFFUSE_0
    float4 light0_spec;   // DIR_LIGHT_SPECULAR_0
    float4 sph_fill[12];  // SPH_LIGHT_FILL register image (R rows 0..3, G 4..7, B 8..11)
};

static const uint kFObjectSpace = 1u;
static const uint kFObjectSpaceAccel = 2u;
static const uint kFWind = 4u;
static const uint kFRotationFixed = 8u;
static const uint kFRandomDirection = 16u;
static const uint kFColorUniform = 32u;
static const uint kFWeather = 64u;
static const uint kFTail = 128u;
static const uint kFAdditiveFade = 256u;   // modes 1 / 4: the alpha track fades RGB
static const uint kFTriangle = 512u;       // geometry 0x05 = 0 (3 vertices)
static const uint kFGroundKill = 1024u;    // ground behaviour 1 (dies on the terrain)
static const uint kFGroundBounce = 2048u;  // ground behaviour 2 (bounces)
static const uint kFWindDisturbance = 4096u;  // #733 0x31 and 0x44 (+0x1104 / +0x1105): pushed by the disturbance records
static const uint kFGroundAligned = 8192u; // #1328 0x2E (emitter +0x87d): corners in the world X/Y plane

static const uint kEParent = 1u;
static const uint kELineShape = 8u;   // #1215: the update record's colour = line radius, length, fraction
static const uint kEDeathParent = 4u;

#ifdef CS
[[vk::binding(0, 0)]] RWStructuredBuffer<Particle> Particles;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> Order;
[[vk::binding(2, 0)]] RWStructuredBuffer<float4> DeathPos;
#else
[[vk::binding(0, 0)]] StructuredBuffer<Particle> Particles;
[[vk::binding(1, 0)]] StructuredBuffer<uint> Order;
#endif
[[vk::binding(3, 0)]] StructuredBuffer<EmitterGpu> Emitters;
[[vk::binding(4, 0)]] StructuredBuffer<DescGpu> Descs;
#ifdef CS
[[vk::binding(5, 0)]] StructuredBuffer<SpawnRec> Spawns;
[[vk::binding(6, 0)]] StructuredBuffer<uint2> Groups;
[[vk::binding(8, 0)]] StructuredBuffer<float> Heights;  // terrain grid (row-major)
// #733 wind disturbance records (FC.counts.z), 3 float4 each: (position, radius), (velocity, strength), (alpha, 0, 0, 0).
[[vk::binding(9, 0)]] StructuredBuffer<float4> Disturbances;
[[vk::binding(10, 0)]] RWStructuredBuffer<uint4> DrawArgs;  // VkDrawIndirectCommand per entry of Emitters
#endif
[[vk::binding(7, 0)]] ConstantBuffer<FrameConsts> FC;

struct Push {
    uint emitter;  // draw: entry of Emitters; compact / sort: first entry of Groups
    uint mode;     // draw: 0 opaque, 1 additive, 2 alpha, 3 modulate, 4 bump (blend mode 11)
    uint fog;      // draw: 1 = scene fog on this draw (main scene buckets; never the heat pass)
    uint flags;    // draw: bit 0 = the bump draw's specular (technique t2, bump_spec_ps)
};
[[vk::push_constant]] Push PC;

float3 xform_point(float4 r[3], float3 p) {
    return float3(dot(r[0].xyz, p) + r[0].w, dot(r[1].xyz, p) + r[1].w, dot(r[2].xyz, p) + r[2].w);
}
float3 xform_dir(float4 r[3], float3 v) { return float3(dot(r[0].xyz, v), dot(r[1].xyz, v), dot(r[2].xyz, v)); }

float track(DescGpu d, uint t, float f) {
    const float x = saturate(f) * 31.0;
    const uint i = min((uint)x, 31u);
    const uint mode = t < 4 ? d.interp[0][t] : d.interp[1][t - 4];
    const uint k = t * 32u + i;
    const float a = d.tracks[k >> 2][k & 3u];
    if (i >= 31u || mode == 2u) return a;
    const uint k1 = k + 1u;
    const float b = d.tracks[k1 >> 2][k1 & 3u];
    return lerp(a, b, x - (float)i);
}

#ifdef CS
// PCG hash stream.
uint pcg(inout uint s) {
    s = s * 747796405u + 2891336453u;
    uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
    return (w >> 22u) ^ w;
}
float rnd01(inout uint s) { return (float)(pcg(s) >> 8) * (1.0 / 16777216.0); }

float3 sample_shape(ShapeGpu sh, inout uint s) {
    const uint kind = sh.kind.x;
    if (kind == 1u) return lerp(sh.a.xyz, sh.b.xyz, float3(rnd01(s), rnd01(s), rnd01(s)));
    if (kind == 2u) return (float3(rnd01(s), rnd01(s), rnd01(s)) * 2.0 - 1.0) * sh.a.w;
    if (kind == 3u) {
        const float z = rnd01(s) * 2.0 - 1.0;
        const float ph = rnd01(s) * 6.2831853;
        const float r = sqrt(max(0.0, 1.0 - z * z));
        const float3 dir = float3(r * cos(ph), r * sin(ph), z);
        const float rad = sh.kind.y != 0u ? sh.b.w : sh.b.w * pow(rnd01(s), 1.0 / 3.0);
        return dir * rad;
    }
    if (kind == 4u) {
        const float ph = rnd01(s) * 6.2831853;
        const float rad = sh.kind.z != 0u ? sh.c.w : sh.c.w * sqrt(rnd01(s));
        return float3(rad * cos(ph), rad * sin(ph), rnd01(s) * sh.d.x);
    }
    if (kind == 5u) {  // #1215 the corruption line (0x1a5260 case 5; particle_data.hpp shape_kind5_sample)
        const float ang = rnd01(s) * 6.2831853;
        float t = rnd01(s) * sh.c.x * 0.5;
        if (rnd01(s) < 0.5) t = 1.0 - t;
        const float rmax = (2.0 * t - 1.0) * (2.0 * t - 1.0) * sh.c.w;
        const float rad = sh.kind.z != 0u ? rmax : rnd01(s) * rmax;
        return float3(-rad * sin(ang), rad * cos(ang), t * sh.d.x);
    }
    return sh.c.xyz;
}

float3 accel_of(DescGpu d, EmitterGpu e, float3 p, bool local_space) {
    float3 a = d.accel.xyz;
    if ((d.flags.x & kFObjectSpaceAccel) != 0u && !local_space) a = xform_dir(e.cur, a);
    a.z -= d.accel.w;  // gravity (negative makes smoke rise)
    const float3 centre = local_space ? float3(0, 0, 0) : float3(e.cur[0].w, e.cur[1].w, e.cur[2].w);
    const float3 r = p - centre;
    const float rl = length(r);
    if (rl > 1e-6) a += r / rl * d.motion.y;
    return a;
}

// terrain height at world (x, y), linear over the mesh triangle like terrain::Terrain::sample_height.
float ground_height(float2 w) {
    const float maxx = FC.ground.x - 1.0, maxy = FC.ground.y - 1.0;
    const float gx = clamp(w.x / FC.ground.z, 0.0, maxx), gy = clamp(w.y / FC.ground.z, 0.0, maxy);
    const uint ix = min((uint)gx, (uint)FC.ground.x - 2u), iy = min((uint)gy, (uint)FC.ground.y - 2u);
    const float fx = gx - (float)ix, fy = gy - (float)iy;
    const uint W = (uint)FC.ground.x;
    const float h00 = Heights[iy * W + ix], h10 = Heights[iy * W + ix + 1u];
    const float h01 = Heights[(iy + 1u) * W + ix], h11 = Heights[(iy + 1u) * W + ix + 1u];
    if (fx >= fy) return h00 + fx * (h10 - h00) + fy * (h11 - h10);
    return h00 + fy * (h01 - h00) + fx * (h11 - h01);
}
// Segment a -> b against the height field (WEATHER_VISUALS §7, 0x167350): a hit when a is on or above the ground and b
// below it; t = the crossing by the heights above ground at both ends, n = the surface normal there (height gradient).
// [port] the ends of the segment are tested, not every triangle under it.
bool ground_hit(float3 a, float3 b, out float3 hit, out float3 n) {
    hit = b;
    n = float3(0, 0, 1);
    const float fa = a.z - ground_height(a.xy), fb = b.z - ground_height(b.xy);
    if (fa < 0.0 || fb >= 0.0) return false;
    hit = lerp(a, b, fa / (fa - fb));
    const float s = FC.ground.z;
    const float gx = (ground_height(hit.xy + float2(s, 0)) - ground_height(hit.xy - float2(s, 0))) / (2.0 * s);
    const float gy = (ground_height(hit.xy + float2(0, s)) - ground_height(hit.xy - float2(0, s))) / (2.0 * s);
    n = normalize(float3(-gx, -gy, 1.0));
    return true;
}

// #733 the push of the wind disturbance records on a particle at P (stored space), the particle update 0x1676a0 [H]; CPU
// reference: render::wind_disturbance_velocity (wind_disturbance.hpp). t = |P - pos| / R (t >= 1: nothing);
// c = dot(normalize(v), normalize(P - pos)); k = (c + 1) / 2, or -(c + 1) / 2 when alpha <= 0; alpha < k: nothing;
// else Strength x v x (1 - 2 |t - 0.5|).
float3 wind_disturbance(float3 P) {
    float3 sum = float3(0, 0, 0);
    for (uint i = 0; i < FC.counts.z; ++i) {
        const float4 a = Disturbances[i * 3u], b = Disturbances[i * 3u + 1u];
        const float alpha = Disturbances[i * 3u + 2u].x;
        if (!(a.w > 0.0)) continue;
        const float3 dp = P - a.xyz;
        const float dist = length(dp);
        const float t = dist * (1.0 / a.w);
        if (!(t < 1.0) || dist == 0.0) continue;
        const float vl = length(b.xyz);
        if (vl == 0.0) continue;
        const float c = dot(b.xyz, dp) / (vl * dist);
        const float k = alpha <= 0.0 ? (c + 1.0) * -0.5 : (c + 1.0) * 0.5;
        if (alpha < k) continue;
        sum += b.w * b.xyz * (1.0 - 2.0 * abs(t - 0.5));
    }
    return sum;
}

[numthreads(64, 1, 1)]
void CSUpdate(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID) {
    if (gid.x >= FC.counts.y) return;
    const uint2 g = Groups[gid.x];
    const EmitterGpu e = Emitters[g.x];
    const uint slot = g.y + lid.x;
    if (slot >= e.info.y) return;
    const uint idx = e.info.x + slot;
    Particle p = Particles[idx];
    if (p.misc.z == 0.0) return;
    const DescGpu d = Descs[e.info.z];
    const float dt = e.vel_d.w;
    const bool local_space = (d.flags.x & kFObjectSpace) != 0u;
    p.pos_age.w += dt;
    if ((d.flags.x & kFWeather) != 0u) {
        if (p.pos_age.w >= p.vel_life.w) p.pos_age.w = fmod(p.pos_age.w, p.vel_life.w);
        // Weather step (CU8G_T02_ENV_PICK_RE §6, 0x163a90): u = v (+ inherit factor x E) (+ wind x 5); position += u x dt;
        // the stored velocity v is not changed. E = the emitter's velocity (vel_d.xyz), refreshed per update.
        float3 v = p.vel_life.xyz;
        if (d.motion.z != 0.0) v = e.vel_d.xyz * d.motion.z + v;  // inherit velocity (0x43 / 0x28; off in vanilla)
        if ((d.flags.x & kFWind) != 0u) v += FC.wind.xyz * 5.0;  // weather: velocity + wind x 5 (B.4)
        p.pos_age.xyz += v * dt;
        Particles[idx] = p;
        return;
    }
    if (p.pos_age.w >= p.vel_life.w) {
        p.misc.z = 0.0;
        DeathPos[idx] = float4(local_space ? xform_point(e.cur, p.pos_age.xyz) : p.pos_age.xyz, 1.0);
        Particles[idx] = p;
        return;
    }
    if (p.misc.w != 0.0) {  // died on the ground: hidden and frozen until the CPU's death at its lifetime
        Particles[idx] = p;
        return;
    }
    // vis1 t05 ground behaviour (0x167350, before the integration): the step's segment p -> p + v dt 1.1 against the terrain;
    // 1 = the particle dies there [port: hidden and frozen at the hit, its death position kept for a spawn-on-death child
    // that starts at the lifetime's end], 2 = v -= n (v.n)(1 + bounciness), then the normal step. World-space emitters on a
    // land map only [port: object-space emitters skip the test].
    if ((d.flags.x & (kFGroundKill | kFGroundBounce)) != 0u && FC.ground.w > 0.5 && !local_space) {
        float3 hit, n;
        if (ground_hit(p.pos_age.xyz, p.pos_age.xyz + p.vel_life.xyz * dt * 1.1, hit, n)) {
            if ((d.flags.x & kFGroundKill) != 0u) {
                p.misc.w = 1.0;
                p.pos_age.xyz = hit;
                DeathPos[idx] = float4(hit, 1.0);
                Particles[idx] = p;
                return;
            }
            p.vel_life.xyz -= n * dot(p.vel_life.xyz, n) * (1.0 + d.weather.z);
        }
    }
    float3 v = p.vel_life.xyz + accel_of(d, e, p.pos_age.xyz, local_space) * dt;
    if ((d.flags.x & kFWind) != 0u) v += FC.wind.xyz * (0.5 * dt);
    p.vel_life.xyz = v;
    // #733: the disturbance push joins the step's velocity only (retail +0x18), not the stored one (+0xc).
    if ((d.flags.x & kFWindDisturbance) != 0u) v += wind_disturbance(p.pos_age.xyz);
    p.pos_age.xyz += v * dt;
    if ((d.flags.x & kFRotationFixed) == 0u) {
        const float f = p.pos_age.w / max(p.vel_life.w, 1e-6);
        // Track 6: revolutions over the life x 2 pi.
        p.misc.x += track(d, 6u, f) * 6.2831853 / max(p.vel_life.w, 1e-6) * p.misc.y * dt;
    }
    Particles[idx] = p;
}

// Newly allocated ranges: Groups[g] = (first particle, count <= 64); every slot dead and zeroed.
[numthreads(64, 1, 1)]
void CSClear(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID) {
    if (gid.x >= FC.counts.y) return;
    const uint2 g = Groups[gid.x];
    if (lid.x >= g.y) return;
    Particle p;
    p.pos_age = float4(0, 0, 0, 0);
    p.vel_life = float4(0, 0, 0, 0);
    p.rnd = float4(0, 0, 0, 0);
    p.misc = float4(0, 0, 0, 0);
    p.ext = float4(0, 0, 0, 0);
    Particles[g.x + lid.x] = p;
}

[numthreads(64, 1, 1)]
void CSSpawn(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= FC.counts.x) return;
    const SpawnRec r = Spawns[tid.x];
    const EmitterGpu e = Emitters[r.emitter];
    const DescGpu d = Descs[e.info.z];
    uint s = r.seed;
    const bool local_space = (d.flags.x & kFObjectSpace) != 0u;
    float4 m[3];
    [unroll] for (int i = 0; i < 3; ++i) m[i] = lerp(e.prev[i], e.cur[i], r.lerp);
    if (r.parent_slot >= 0 && e.link.x >= 0) {
        // Linked child: positioned at the parent particle (live position, or where it died).
        const uint pidx = (uint)e.link.x + (uint)r.parent_slot;
        float3 pp;
        if ((r.flags & 1u) != 0u) {
            pp = DeathPos[pidx].xyz;
        } else {
            pp = Particles[pidx].pos_age.xyz;
            if (local_space) pp = xform_point(e.cur, pp);
        }
        m[0].w = pp.x;
        m[1].w = pp.y;
        m[2].w = pp.z;
    }
    ShapeGpu pshape = d.pos;
    if ((e.info.w & kELineShape) != 0u) {  // #1215 (0x172df0): this system's private kind-5 copy
        pshape.kind.x = 5u;
        pshape.c.w = e.color.x;
        pshape.d.x = e.color.y;
        pshape.c.x = e.color.z;
    }
    float3 pos = sample_shape(pshape, s);
    float3 vel = sample_shape(d.vel, s);
    const float pl = length(pos);
    if (pl > 1e-6) vel += pos / pl * d.motion.x;  // outward speed
    if (!local_space) {
        pos = xform_point(m, pos);
        vel = xform_dir(m, vel);
        // Inherit velocity; weather particles add it per step instead (CSUpdate), never into the stored velocity.
        if (d.motion.z != 0.0 && (d.flags.x & kFWeather) == 0u) vel += e.vel_d.xyz * d.motion.z;
    }
    if ((r.flags & 2u) != 0u) pos = r.start.xyz;  // spawn source 1-3, a point on the parent mesh (CPU-placed)
    // Pre-age (back-filled event): closed-form constant-acceleration step.
    const float t = r.pre_age;
    const float3 a = accel_of(d, e, pos, local_space);
    pos += vel * t + 0.5 * a * t * t;
    vel += a * t;
    Particle p;
    p.pos_age = float4(pos, r.pre_age);
    p.vel_life = float4(vel, r.life);
    const float u = rnd01(s);
    p.rnd = (d.flags.x & kFColorUniform) != 0u ? float4(u, u, u, rnd01(s)) : float4(u, rnd01(s), rnd01(s), rnd01(s));
    // #1375 (0x164690 [H], particle_kite.hpp): chunk 0x12 is the random scale, 1 + r with r uniform in [-R, R]. The
    // rotation starts at 0; with 0x48 (rotation fixed at spawn) the one rotation step 0x16b830 runs at spawn: the rotation
    // track's first sample x 2 pi x the spin scale.
    p.ext = float4(1.0 + (rnd01(s) * 2.0 - 1.0) * d.rot.x, 0.0, 0.0, 0.0);
    float spin = 1.0 - rnd01(s) * d.rot.y;
    if ((d.flags.x & kFRandomDirection) != 0u && rnd01(s) < 0.5) spin = -spin;
    p.misc.x = (d.flags.x & kFRotationFixed) != 0u ? track(d, 6u, 0.0) * 6.2831853 * spin : 0.0;
    p.misc.y = spin;
    p.misc.z = 1.0;
    p.misc.w = 0.0;
    Particles[e.info.x + r.slot] = p;
}

// Alive and not dead on the ground (hidden until the CPU's death at its lifetime).
bool drawn(uint idx) {
    const float4 misc = Particles[idx].misc;
    return misc.z != 0.0 && misc.w == 0.0;
}

static const uint kMaxSlots = 8192u;  // 13 bits of a sort key; >= kPoolCap (asserted in particle_gpu.cpp)

// One group per unsorted emitter, Groups[PC.emitter + group].x = its entry: the drawn slots in slot order. Every thread
// places the slots of its own 32-slot words behind the count of the words before them: no append counter, whose order
// (and so the blended result) would depend on the GPU's scheduling.
groupshared uint g_drawn[kMaxSlots / 32u];
[numthreads(64, 1, 1)]
void CSCompact(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID) {
    const uint entry = Groups[PC.emitter + gid.x].x;
    const EmitterGpu e = Emitters[entry];
    const uint n = min(e.info.y, kMaxSlots);
    const uint words = (n + 31u) / 32u;
    for (uint w = lid.x; w < words; w += 64u) {
        uint bits = 0u;
        const uint count = min(n - w * 32u, 32u);
        for (uint b = 0u; b < count; ++b)
            if (drawn(e.info.x + w * 32u + b)) bits |= 1u << b;
        g_drawn[w] = bits;
    }
    GroupMemoryBarrierWithGroupSync();
    uint at = 0u, next = 0u;  // drawn slots in the words before `next`
    for (uint w2 = lid.x; w2 < words; w2 += 64u) {
        for (; next < w2; ++next) at += countbits(g_drawn[next]);
        uint k = at;
        for (uint bits2 = g_drawn[w2]; bits2 != 0u; bits2 &= bits2 - 1u) Order[(uint)e.link.y + k++] = w2 * 32u + firstbitlow(bits2);
    }
    if (lid.x == 0u) {
        for (; next < words; ++next) at += countbits(g_drawn[next]);
        DrawArgs[entry] = uint4(6u, at, 0u, 0u);
    }
}

// One group per sorted emitter, picked as in CSCompact: keys = (far-first 19-bit distance << 13) | slot, slots that are not
// drawn last; bitonic sort.
groupshared uint g_keys[kMaxSlots];
[numthreads(256, 1, 1)]
void CSSort(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID) {
    const uint entry = Groups[PC.emitter + gid.x].x;
    const EmitterGpu e = Emitters[entry];
    const uint n = min(e.info.y, kMaxSlots);
    uint size = 1u;
    while (size < n) size <<= 1u;
    const bool local_space = (Descs[e.info.z].flags.x & kFObjectSpace) != 0u;
    for (uint i = lid.x; i < size; i += 256u) {
        uint key = 0xFFFFFFFFu;
        if (i < n && drawn(e.info.x + i)) {
            const float3 pos = Particles[e.info.x + i].pos_age.xyz;
            const float3 wp = local_space ? xform_point(e.cur, pos) : pos;
            const float dist = length(wp - FC.eye.xyz);
            const uint q = (uint)(saturate(dist / max(FC.eye.w, 1.0)) * 524287.0);
            key = ((524287u - q) << 13) | i;
        }
        g_keys[i] = key;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint k = 2u; k <= size; k <<= 1u) {
        for (uint j = k >> 1u; j > 0u; j >>= 1u) {
            for (uint i = lid.x; i < size; i += 256u) {
                const uint l = i ^ j;
                if (l > i) {
                    const uint a = g_keys[i], b = g_keys[l];
                    const bool up = (i & k) == 0u;
                    if ((a > b) == up) {
                        g_keys[i] = b;
                        g_keys[l] = a;
                    }
                }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }
    for (uint i2 = lid.x; i2 < n && g_keys[i2] != 0xFFFFFFFFu; i2 += 256u) Order[(uint)e.link.y + i2] = g_keys[i2] & (kMaxSlots - 1u);
    if (lid.x == 0u) {
        uint lo = 0u, hi = n;  // the first key that is not drawn
        while (lo < hi) {
            const uint mid = (lo + hi) / 2u;
            if (g_keys[mid] != 0xFFFFFFFFu) lo = mid + 1u;
            else hi = mid;
        }
        DrawArgs[entry] = uint4(6u, lo, 0u, 0u);
    }
}
#else
// ------------------------------------------------------------------------------------------- draw
[[vk::combinedImageSampler]][[vk::binding(0, 1)]] Texture2D<float4> ColorTex;
[[vk::combinedImageSampler]][[vk::binding(0, 1)]] SamplerState ColorSmp;
[[vk::combinedImageSampler]][[vk::binding(1, 1)]] Texture2D<float4> BumpTex;  // mode 4: the emitter's 0x45 normal map
[[vk::combinedImageSampler]][[vk::binding(1, 1)]] SamplerState BumpSmp;

static const uint kDrawBump = 4u;

struct VSOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
    float4 col : COLOR0;     // mode 4: rgb = the fill at N, a = the particle alpha
    float fogf : TEXCOORD1;  // linear scene fog factor (1 = clear)
    float3 lt : TEXCOORD2;   // mode 4: light vector in the particle's tangent frame
    float3 ht : TEXCOORD3;   // mode 4: half vector in the particle's tangent frame
};

// normalize(v.T, v.B, v.N), zero for a zero vector (particle_bump.hpp bump_tangent).
float3 bump_tangent(float3 t, float3 b, float3 n, float3 v) {
    const float3 r = float3(dot(v, t), dot(v, b), dot(v, n));
    const float l = length(r);
    return l > 1e-6 ? r / l : float3(0, 0, 0);
}
// SPH_LIGHT_FILL at n (common.hlsli SphIrradiance).
float3 sph_fill(float3 n) {
    const float4 n1 = float4(n, 1.0);
    return float3(dot(n1, FC.sph_fill[0] * n.x + FC.sph_fill[1] * n.y + FC.sph_fill[2] * n.z + FC.sph_fill[3]),
                  dot(n1, FC.sph_fill[4] * n.x + FC.sph_fill[5] * n.y + FC.sph_fill[6] * n.z + FC.sph_fill[7]),
                  dot(n1, FC.sph_fill[8] * n.x + FC.sph_fill[9] * n.y + FC.sph_fill[10] * n.z + FC.sph_fill[11]));
}

float4 mul_vp(float3 p) {
    const float4 v = float4(p, 1.0);
    return float4(dot(FC.view_proj[0], v), dot(FC.view_proj[1], v), dot(FC.view_proj[2], v), dot(FC.view_proj[3], v));
}

VSOut VSMain(uint vid : SV_VertexID, uint inst : SV_InstanceID) {
    VSOut o;
    o.pos = float4(0, 0, -2, 1);  // unused vertices: degenerate, clipped
    o.uv = float2(0, 0);
    o.col = float4(0, 0, 0, 0);
    o.fogf = 1.0;
    o.lt = float3(0, 0, 0);
    o.ht = float3(0, 0, 0);
    const EmitterGpu e = Emitters[PC.emitter];
    const Particle p = Particles[e.info.x + Order[(uint)e.link.y + inst]];
    const DescGpu d = Descs[e.info.z];
    const float f = p.pos_age.w / max(p.vel_life.w, 1e-6);
    float4 col = float4(track(d, 0u, f), track(d, 1u, f), track(d, 2u, f), track(d, 3u, f));
    // Random colour (0x2C): offsets in [0, c x 100] on the 0..255 scale; alpha is subtracted.
    col.rgb += p.rnd.rgb * d.rcolor.rgb * (100.0 / 255.0);
    col.a -= p.rnd.a * d.rcolor.a * (100.0 / 255.0);
    col = saturate(col);
    col *= e.color;      // system colour scalar (corruption, SurfaceFX, Lure fades)
    col.a *= e.vel_d.w;  // parent model fade (LIGHT_SCALE.w)
    const float size = track(d, 4u, f);
    const bool local_space = (d.flags.x & kFObjectSpace) != 0u;
    float3 wp = local_space ? xform_point(e.cur, p.pos_age.xyz) : p.pos_age.xyz;
    float3 wv = local_space ? xform_dir(e.cur, p.vel_life.xyz) : p.vel_life.xyz;
    if ((d.flags.x & kFWeather) != 0u) {
        // Camera-relative weather cube (B.4): wrap into the cube around c, draw at c + w.
        const float cube = max(d.rot.z, 1.0);
        const float3 centre = FC.eye.xyz + FC.fwd.xyz * d.rot.w;
        const float3 w = (frac((wp - centre) / cube + 0.5) - 0.5) * cube;
        wp = centre + w;
        // #1098 fade (0x140168ac0 [H], particle_weather.hpp): distance |c - (w - c)| as retail codes it; 0 below the start,
        // the ramp up to start + length (length != 0), else 1; blend 1 / 4 fade RGB, 2 / 5 / 7 alpha, the rest nothing.
        const float dist = length(2.0 * centre - w);
        float fade = 1.0;
        if (dist < d.weather.x) fade = 0.0;
        else if (dist < d.weather.x + d.weather.y && d.weather.y != 0.0) fade = (dist - d.weather.x) / d.weather.y;
        if ((d.flags.x & kFAdditiveFade) != 0u) col.rgb *= fade;
        else if (d.flags.y == 2u || d.flags.y == 5u || d.flags.y == 7u) col.a *= fade;
    }
    // Corners (#1328, the vertex builder 0x168ac0 [H]). Quad: two triangles 0 1 2, 0 2 3 over (-1,-1) (1,-1) (1,1) (-1,1).
    // Triangle geometry (0x05 = 0): one triangle over retail's table 0x140a12588 (0,-1) (-1,1) (1,1); vertices 3..5 are
    // degenerate. The UV of a corner is (c.x / 2 + 1/2, 1/2 - c.y / 2) of the cell [M: retail's triangle UVs not traced].
    const bool tri = (d.flags.x & kFTriangle) != 0u;
    if (tri && vid % 6u >= 3u) return o;
    const uint corner_ids[6] = {0u, 1u, 2u, 0u, 2u, 3u};
    const uint cid = corner_ids[vid % 6u];
    float2 c = float2((cid == 1u || cid == 2u) ? 1.0 : -1.0, (cid >= 2u) ? 1.0 : -1.0);
    if (tri) c = cid == 0u ? float2(0.0, -1.0) : cid == 1u ? float2(-1.0, 1.0) : float2(1.0, 1.0);
    float3 offset;
    const float half_size = 0.5 * size * p.ext.x;  // #1375: s = 0.5 x (1 + r) x the scale track (0x168ac0 [H])
    const bool ground = (d.flags.x & kFGroundAligned) != 0u;
    if ((d.flags.x & kFTail) != 0u) {
        // #1328 / #1375 tail (0x168ac0's tail branch [H], CPU reference particle_kite.hpp tail_kite): a kite on the
        // screen-plane velocity dir - the sides +-perp x s, the tail -dir x s x stretch behind the particle, and for the
        // quad the front +dir x s; stretch = 1 + |v_view| x tail / max(|v_view|, D), D = the CPU's tail bound (weather.w),
        // so it shortens as the particle moves toward the camera. The triangle is tail, +perp, -perp: a base 2s wide
        // centred on the particle. Kite vertex k takes corner k's UV (quad: tail, +perp side, front, -perp side; triangle:
        // tail (0.5, 1), +perp (0, 0), -perp (1, 0), so the texture's centre column runs down the streak's axis).
        const float3 vp = wv - FC.fwd.xyz * dot(wv, FC.fwd.xyz);
        const float vl = length(vp);
        const float3 dir = vl > 1e-4 ? vp / vl : FC.right.xyz;
        const float3 perp = normalize(cross(FC.fwd.xyz, dir));
        const float bound = max(vl, d.weather.w);
        const float stretch = bound != 0.0 ? 1.0 + vl * d.motion.w / bound : 1.0;
        if (cid == 0u) offset = -dir * stretch;
        else if (cid == 1u) offset = perp;
        else if (cid == 2u) offset = tri ? -perp : dir;
        else offset = -perp;
        offset *= half_size;
    } else {
        const float sa = sin(p.misc.x), ca = cos(p.misc.x);
        const float2 r = float2(c.x * ca - c.y * sa, c.x * sa + c.y * ca);
        // #1328 0x2E set (0x169d30 [H]): the rotation table is not multiplied by the camera matrix, so the quad lies in the
        // world z = 0 plane (ground-aligned). [port] retail's +0x1106 variant (the emitter's own transform) is not mapped.
        offset = ground ? float3(r.x, r.y, 0.0) * half_size : (FC.right.xyz * r.x + FC.up.xyz * r.y) * half_size;
    }
    o.pos = mul_vp(wp + offset);
    o.fogf = saturate(FC.fog_vals.x * dot(wp - FC.eye.xyz, FC.fwd.xyz) + FC.fog_vals.y);
    // Atlas cell from track 5 (cell / columns, cell % columns).
    const uint cols = max(d.flags.w, 1u);
    const uint cells = max(d.flags.z, 1u);
    const uint cell = min((uint)max(track(d, 5u, f), 0.0), cells - 1u);
    const float2 uv01 = float2(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5);
    o.uv = (float2((float)(cell % cols), (float)(cell / cols)) + uv01) / (float)cols;
    if (PC.mode == kDrawBump) {
        // particle_bump_vs: T = the quad's rotated right axis (the 0x16b3d0 table colour), N = the view's z axis,
        // B = cross(N, T); L and H = normalize(normalize(eye - v) + L) into that frame; COLOR0.rgb = the fill at N.
        const float3 n = ground ? float3(0, 0, 1) : -FC.fwd.xyz;
        const float3 t = ground ? float3(cos(p.misc.x), sin(p.misc.x), 0) : FC.right.xyz * cos(p.misc.x) + FC.up.xyz * sin(p.misc.x);
        const float3 b = cross(n, t);
        const float3 l = FC.light0_vec.xyz;
        const float3 to_eye = FC.eye.xyz - (wp + offset);
        const float el = length(to_eye);
        o.lt = bump_tangent(t, b, n, l);
        o.ht = bump_tangent(t, b, n, (el > 1e-6 ? to_eye / el : float3(0, 0, 0)) + l);
        col.rgb = saturate(sph_fill(normalize(n)));
    }
    o.col = col;
    return o;
}

float4 PSMain(VSOut i) : SV_Target0 {
    const float4 t = ColorTex.Sample(ColorSmp, i.uv);
    float4 c = t * i.col;
    if (PC.mode == kDrawBump) {
        // bump_ps / bump_spec_ps (particle_bump.hpp bump_shade): 2 x base x (saturate(n.L) x light diffuse + fill),
        // + normal.a x saturate(n.H)^5 x light specular (t2); alpha base.a x vertex alpha, alpha test > 8.
        const float4 nm = BumpTex.Sample(BumpSmp, i.uv);
        const float3 n = nm.xyz * 2.0 - 1.0;
        float3 rgb = 2.0 * t.rgb * (saturate(dot(n, i.lt)) * FC.light0_dif.rgb + i.col.rgb);
        if ((PC.flags & 1u) != 0u) {
            const float h = saturate(dot(n, i.ht));
            const float h2 = h * h;
            rgb += nm.a * (h * h2 * h2) * FC.light0_spec.rgb;
        }
        c = float4(rgb, t.a * i.col.a);
        if (c.a <= 8.0 / 255.0) discard;
    }
    // Scene fog [port: the Prim* particle effects' fog state is untraced]: blended modes fade to the fog colour, additive
    // fades out (adding the fog colour would brighten fogged particles), modulate fades to white (no effect).
    if (PC.fog != 0u) {
        if (PC.mode == 1u) c.rgb *= i.fogf;
        else if (PC.mode == 3u) c.rgb = lerp(float3(1.0, 1.0, 1.0), c.rgb, i.fogf);
        else c.rgb = lerp(FC.fog_color.rgb, c.rgb, i.fogf);
    }
    if (PC.mode == 1u) c = float4(c.rgb * c.a, 1.0);  // additive: the alpha fades RGB (SPEC 3.1)
    if (PC.mode == 0u && c.a <= 0.0) discard;
    return c;
}

// [port] #1374 reactive mask (TAA / FSR / XeSS; SceneHook::draw_reactive): how much of the current frame this particle's
// pixel should take, into an R8 target blended with MAX. Additive: the light it adds (fogged as PSMain fogs it); the
// blended weather modes: its coverage. kReactiveGain: a particle adding a quarter of white or covering a quarter is fully
// reactive (a moving 1-2 px flake never builds up history, so anything visible should replace it).
static const float kReactiveGain = 4.0;
float4 PSReactive(VSOut i) : SV_Target0 {
    const float4 c = ColorTex.Sample(ColorSmp, i.uv) * i.col;
    float v;
    if (PC.mode == 1u) {
        v = max(c.r, max(c.g, c.b)) * c.a;  // additive: RGB x alpha is what PSMain adds
        if (PC.fog != 0u) v *= i.fogf;
    } else {
        v = c.a;
    }
    return float4(saturate(v * kReactiveGain), 0.0, 0.0, 0.0);
}
#endif
