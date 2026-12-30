"use strict";

const fs = require("node:fs");
const path = require("node:path");
const { Readable, Writable } = require("node:stream");
const { pipeline } = require("node:stream/promises");
const zlib = require("node:zlib");

const HEX_OBJECT_RE = /^[0-9a-f]{16,128}$/;
const B32_OBJECT_RE = /^[0-9a-v]{15,127}[RM]$/;
const SHARD_ENTRY_RE = /(?:^|\/)([0-9a-f])\/([0-9a-f])\/([^/]+)$/;

function getInput(name, fallback = "") {
  const key = `INPUT_${name.toUpperCase()}`;
  const raw = process.env[key];
  if (raw !== undefined && raw.trim() !== "") return raw.trim();
  const alt = process.env[key.replace(/-/g, "_")];
  return alt !== undefined && alt.trim() !== "" ? alt.trim() : fallback;
}

function sleep(ms) {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

function isObjectName(name) {
  return HEX_OBJECT_RE.test(name) || B32_OBJECT_RE.test(name);
}

function parseTarNumber(buf, offset, length) {
  const first = buf[offset];
  if ((first & 0x80) !== 0) {
    let val = first & 0x7f;
    for (let i = 1; i < length; i++) {
      val = val * 256 + buf[offset + i];
    }
    return val;
  }
  const str = buf.subarray(offset, offset + length).toString("ascii").replace(/\0.*$/, "").trim();
  if (!str) return 0;
  if (!/^[0-7]+$/.test(str)) {
    throw new Error(`corrupt tar octal header field: ${JSON.stringify(str)}`);
  }
  const val = parseInt(str, 8);
  if (!Number.isSafeInteger(val) || val < 0) {
    throw new Error(`invalid tar size: ${str}`);
  }
  return val;
}

function readCString(buf, offset, length) {
  let end = offset;
  const max = offset + length;
  while (end < max && buf[end] !== 0) end++;
  return buf.subarray(offset, end).toString("utf8");
}

function parsePaxRecords(data) {
  const out = {};
  let pos = 0;
  while (pos < data.length) {
    const sp = data.indexOf(0x20, pos);
    if (sp < 0) break;
    const recLen = parseInt(data.subarray(pos, sp).toString("ascii"), 10);
    if (!Number.isFinite(recLen) || recLen <= 0 || pos + recLen > data.length) break;
    const line = data.subarray(sp + 1, pos + recLen).toString("utf8").replace(/\n$/, "");
    const eq = line.indexOf("=");
    if (eq > 0) out[line.slice(0, eq)] = line.slice(eq + 1);
    pos += recLen;
  }
  return out;
}

class HelperTarExtractor extends Writable {
  constructor(shardDir) {
    super();
    this.shardDir = shardDir;
    this.buf = Buffer.alloc(0);
    this.state = "header";
    this.remaining = 0;
    this.pad = 0;
    this.metaType = null;
    this.metaChunks = [];
    this.nextPax = null;
    this.nextLongName = null;
    this.fileFd = null;
    this.filesWritten = 0;
    this.bytesWritten = 0;
    this.madeDirs = new Set();
  }

  _ensureDir(dir) {
    if (this.madeDirs.has(dir)) return;
    fs.mkdirSync(dir, { recursive: true });
    this.madeDirs.add(dir);
  }

  _openTarget(entryPath) {
    const norm = entryPath.replace(/\\/g, "/");
    const m = SHARD_ENTRY_RE.exec(norm);
    if (!m) return null;
    const [, h0, h1, name] = m;
    if (!isObjectName(name)) return null;
    const dir = path.join(this.shardDir, h0, h1);
    this._ensureDir(dir);
    return fs.openSync(path.join(dir, name), "w");
  }

  _closeFile() {
    if (this.fileFd !== null) {
      fs.closeSync(this.fileFd);
      this.fileFd = null;
      this.filesWritten++;
    }
  }

  _process() {
    while (true) {
      if (this.state === "header") {
        if (this.buf.length < 512) return;
        const hdr = this.buf.subarray(0, 512);
        this.buf = this.buf.subarray(512);

        let allZero = true;
        for (let i = 0; i < 512; i++) {
          if (hdr[i] !== 0) {
            allZero = false;
            break;
          }
        }
        if (allZero) {
          this.nextPax = null;
          this.nextLongName = null;
          continue;
        }

        const typeflag = String.fromCharCode(hdr[156]);
        let size = parseTarNumber(hdr, 124, 12);
        const rawName = readCString(hdr, 0, 100);
        const prefix = readCString(hdr, 345, 155);
        let fullPath = prefix ? `${prefix}/${rawName}` : rawName;

        if (this.nextLongName !== null) {
          fullPath = this.nextLongName;
          this.nextLongName = null;
        }
        if (this.nextPax !== null) {
          if (this.nextPax.path) fullPath = this.nextPax.path;
          if (this.nextPax.size !== undefined) {
            const parsed = Number(this.nextPax.size);
            if (Number.isFinite(parsed) && parsed >= 0) size = parsed;
          }
          this.nextPax = null;
        }

        const pad = (512 - (size % 512)) % 512;
        if (typeflag === "x" || typeflag === "L") {
          this.metaType = typeflag;
          this.metaChunks = [];
          this.remaining = size;
          this.pad = pad;
          this.state = size > 0 ? "meta" : (pad > 0 ? "pad" : "header");
        } else if (typeflag === "0" || typeflag === "\0") {
          this.fileFd = this._openTarget(fullPath);
          this.remaining = size;
          this.pad = pad;
          if (size === 0) {
            this._closeFile();
            this.state = pad > 0 ? "pad" : "header";
          } else {
            this.state = "file";
          }
        } else {
          this.remaining = size + pad;
          this.pad = 0;
          this.state = this.remaining > 0 ? "skip" : "header";
        }
      } else if (this.state === "meta") {
        const take = Math.min(this.remaining, this.buf.length);
        if (take === 0) return;
        this.metaChunks.push(Buffer.from(this.buf.subarray(0, take)));
        this.buf = this.buf.subarray(take);
        this.remaining -= take;
        if (this.remaining === 0) {
          const payload = Buffer.concat(this.metaChunks);
          if (this.metaType === "x") {
            this.nextPax = parsePaxRecords(payload);
          } else if (this.metaType === "L") {
            this.nextLongName = payload.toString("utf8").replace(/\0+$/, "");
          }
          this.metaChunks = [];
          this.metaType = null;
          this.state = this.pad > 0 ? "pad" : "header";
        }
      } else if (this.state === "file") {
        const take = Math.min(this.remaining, this.buf.length);
        if (take === 0) return;
        const slice = this.buf.subarray(0, take);
        if (this.fileFd !== null) {
          fs.writeSync(this.fileFd, slice);
          this.bytesWritten += take;
        }
        this.buf = this.buf.subarray(take);
        this.remaining -= take;
        if (this.remaining === 0) {
          this._closeFile();
          this.state = this.pad > 0 ? "pad" : "header";
        }
      } else if (this.state === "pad") {
        const take = Math.min(this.pad, this.buf.length);
        if (take === 0) return;
        this.buf = this.buf.subarray(take);
        this.pad -= take;
        if (this.pad === 0) this.state = "header";
      } else if (this.state === "skip") {
        const take = Math.min(this.remaining, this.buf.length);
        if (take === 0) return;
        this.buf = this.buf.subarray(take);
        this.remaining -= take;
        if (this.remaining === 0) this.state = "header";
      }
    }
  }

  _write(chunk, _enc, cb) {
    try {
      this.buf = this.buf.length === 0 ? chunk : Buffer.concat([this.buf, chunk]);
      this._process();
      cb();
    } catch (err) {
      this._closeFile();
      cb(err);
    }
  }

  _final(cb) {
    try {
      this._process();
      this._closeFile();
      cb();
    } catch (err) {
      this._closeFile();
      cb(err);
    }
  }

  _destroy(err, cb) {
    try {
      this._closeFile();
    } catch (_) {
      // ignore close errors on abort
    }
    cb(err);
  }
}

async function extractResponseBody(body, shardDir) {
  const reader = body.getReader();
  const initialChunks = [];
  let initialLen = 0;
  let eof = false;
  while (initialLen < 4 && !eof) {
    const { done, value } = await reader.read();
    if (done) {
      eof = true;
    } else if (value && value.length > 0) {
      const buf = Buffer.from(value.buffer, value.byteOffset, value.byteLength);
      initialChunks.push(buf);
      initialLen += buf.length;
    }
  }
  const head = Buffer.concat(initialChunks);
  if (head.length === 0) return { filesWritten: 0, bytesWritten: 0 };

  const isZstd = head.length >= 4 && head[0] === 0x28 && head[1] === 0xb5 && head[2] === 0x2f && head[3] === 0xfd;
  const isGzip = head.length >= 2 && head[0] === 0x1f && head[1] === 0x8b;

  async function* chunks() {
    yield head;
    while (!eof) {
      const { done, value } = await reader.read();
      if (done) break;
      if (value && value.length > 0) {
        yield Buffer.from(value.buffer, value.byteOffset, value.byteLength);
      }
    }
  }

  const source = Readable.from(chunks());
  const extractor = new HelperTarExtractor(shardDir);
  if (isZstd) {
    const opts = zlib.constants && zlib.constants.ZSTD_d_windowLogMax !== undefined
      ? { params: { [zlib.constants.ZSTD_d_windowLogMax]: 30 } }
      : undefined;
    await pipeline(source, zlib.createZstdDecompress(opts), extractor);
  } else if (isGzip) {
    await pipeline(source, zlib.createGunzip(), extractor);
  } else {
    await pipeline(source, extractor);
  }
  return { filesWritten: extractor.filesWritten, bytesWritten: extractor.bytesWritten };
}

async function fetchJson(url, opts) {
  const resp = await fetch(url, opts);
  if (!resp.ok) {
    const text = await resp.text().catch(() => "");
    throw new Error(`HTTP ${resp.status} from ${url}: ${text.slice(0, 200)}`);
  }
  return resp.json();
}

async function getSignedDownloadUrl(resultsUrl, runtimeToken, key, version) {
  const url = `${resultsUrl}/twirp/github.actions.results.api.v1.CacheService/GetCacheEntryDownloadURL`;
  const data = await fetchJson(url, {
    method: "POST",
    headers: {
      Authorization: `Bearer ${runtimeToken}`,
      "Content-Type": "application/json",
      "User-Agent": "actions/cache",
    },
    body: JSON.stringify({ key, restore_keys: [], version }),
  });
  if (!data.ok) return "";
  return data.signed_download_url || data.signedDownloadUrl || "";
}

async function restoreShard(resultsUrl, runtimeToken, destRoot, shard, entry) {
  const t0 = Date.now();
  const shardDir = path.join(destRoot, `shard-${shard}`);
  const tmpDir = path.join(destRoot, `shard-${shard}.tmp`);
  let lastErr = null;
  for (let attempt = 1; attempt <= 2; attempt++) {
    try {
      fs.rmSync(tmpDir, { recursive: true, force: true });
      const signedUrl = await getSignedDownloadUrl(resultsUrl, runtimeToken, entry.key, entry.version);
      if (!signedUrl) {
        console.log(`Shard ${shard}: cache entry ${entry.key} not downloadable (miss).`);
        return { shard, ok: false, filesWritten: 0, bytesWritten: 0 };
      }
      const resp = await fetch(signedUrl);
      if (!resp.ok || !resp.body) {
        throw new Error(`blob download HTTP ${resp.status}`);
      }
      const stats = await extractResponseBody(resp.body, tmpDir);
      fs.rmSync(shardDir, { recursive: true, force: true });
      if (fs.existsSync(tmpDir)) {
        fs.mkdirSync(path.dirname(shardDir), { recursive: true });
        fs.renameSync(tmpDir, shardDir);
      }
      const sec = ((Date.now() - t0) / 1000).toFixed(2);
      const mib = (stats.bytesWritten / (1024 * 1024)).toFixed(2);
      console.log(`Shard ${shard}: restored ${stats.filesWritten} objects (${mib} MiB) in ${sec}s.`);
      return { shard, ok: true, ...stats };
    } catch (err) {
      fs.rmSync(tmpDir, { recursive: true, force: true });
      lastErr = err;
      if (attempt < 2) await sleep(500);
    }
  }
  console.log(`::warning::Shard ${shard} (${entry.key}) restore failed: ${lastErr && lastErr.message || lastErr}`);
  return { shard, ok: false, filesWritten: 0, bytesWritten: 0 };
}

async function listHelperCaches(apiUrl, repo, ref, keyPrefix, token) {
  const qs = new URLSearchParams({ ref, key: keyPrefix, per_page: "100" });
  const data = await fetchJson(`${apiUrl}/repos/${repo}/actions/caches?${qs.toString()}`, {
    headers: {
      Authorization: `Bearer ${token}`,
      Accept: "application/vnd.github+json",
      "X-GitHub-Api-Version": "2022-11-28",
      "User-Agent": "alamo-restore-helpers",
    },
  });
  return Array.isArray(data.actions_caches) ? data.actions_caches : [];
}

function peerShardFromJobName(name) {
  if (name === "engine-primary") return 0;
  const m = /(?:engine-helper|engine-test-shard)\s*\((\d+)\//.exec(name);
  return m ? parseInt(m[1], 10) : null;
}

function peerCompileDone(job) {
  if (job.status === "completed") return true;
  if (!Array.isArray(job.steps)) return false;
  // Test-shard and primary jobs stay in_progress while running restore-helpers and CTest.
  // Once their peer-object upload step has completed (success, skipped, or failure), they will not publish more objects.
  const uploadStepName = job.name === "engine-primary"
    ? "Send primary objects to peer test shards"
    : (job.name.includes("test-shard") ? "Send objects to peers" : null);
  if (!uploadStepName) return false;
  return job.steps.some((s) => s && s.name === uploadStepName && s.status === "completed");
}

function summarizePeerJobs(jobs, shards, excludeShard, startedShards) {
  let active = 0;
  let peerCount = 0;
  let classifyOk = false;
  for (const j of jobs) {
    if (!j || typeof j.name !== "string") continue;
    if (j.name === "classify") {
      if (j.status !== "completed") active++;
      if (j.conclusion === "success") classifyOk = true;
      continue;
    }
    const shard = peerShardFromJobName(j.name);
    if (shard === null || shard < 0 || shard >= shards || shard === excludeShard) continue;
    peerCount++;
    if (!startedShards.has(shard) && !peerCompileDone(j)) active++;
  }
  return { active, helperCount: peerCount, classifyOk };
}

async function pollHelperJobState(apiUrl, repo, runId, token, shards, excludeShard, startedShards) {
  const data = await fetchJson(`${apiUrl}/repos/${repo}/actions/runs/${runId}/jobs?per_page=100`, {
    headers: {
      Authorization: `Bearer ${token}`,
      Accept: "application/vnd.github+json",
      "X-GitHub-Api-Version": "2022-11-28",
      "User-Agent": "alamo-restore-helpers",
    },
  });
  const jobs = Array.isArray(data.jobs) ? data.jobs : [];
  return summarizePeerJobs(jobs, shards, excludeShard, startedShards);
}

async function run() {
  const shards = parseInt(getInput("shards", "1"), 10);
  const excludeShard = parseInt(getInput("exclude-shard", "0"), 10);
  const keyPrefix = getInput("key-prefix");
  const destRoot = getInput("dest-root");
  const timeoutMs = parseInt(getInput("timeout-seconds", "180"), 10) * 1000;
  const pollMs = Math.max(500, parseInt(getInput("poll-seconds", "2"), 10) * 1000);
  const token = getInput("token") || process.env.GITHUB_TOKEN || "";

  const expected = Math.max(0, shards - 1);
  if (expected === 0) {
    console.log("No peer shards configured; skipping helper restore.");
    return;
  }

  const resultsUrl = (process.env.ACTIONS_RESULTS_URL || "").replace(/\/+$/, "");
  const runtimeToken = process.env.ACTIONS_RUNTIME_TOKEN || "";
  if (!resultsUrl || !runtimeToken) {
    console.log("::warning::ACTIONS_RESULTS_URL or ACTIONS_RUNTIME_TOKEN unavailable; skipping helper restore.");
    return;
  }

  const apiUrl = (process.env.GITHUB_API_URL || "https://api.github.com").replace(/\/+$/, "");
  const repo = process.env.GITHUB_REPOSITORY || "";
  const ref = process.env.GITHUB_REF || "";
  const runId = process.env.GITHUB_RUN_ID || "";
  if (!token || !repo || !ref || !runId) {
    console.log("::warning::Missing GitHub API context (token/repo/ref/runId); skipping helper restore.");
    return;
  }

  const tStart = Date.now();
  const deadline = tStart + timeoutMs;
  const started = new Map();
  const startedShards = new Set();
  let finalCheckAfterDone = false;
  let classifyGraceUsed = false;

  const scheduleNew = (caches) => {
    for (const entry of caches) {
      if (!entry || typeof entry.key !== "string" || !entry.key.startsWith(keyPrefix)) continue;
      if (typeof entry.version !== "string" || !entry.version) continue;
      if (started.has(entry.key)) continue;
      const suffix = entry.key.slice(keyPrefix.length);
      if (!/^\d+$/.test(suffix)) continue;
      const shard = parseInt(suffix, 10);
      if (shard < 0 || shard >= shards || shard === excludeShard) continue;
      startedShards.add(shard);
      started.set(entry.key, restoreShard(resultsUrl, runtimeToken, destRoot, shard, entry));
    }
  };

  while (true) {
    try {
      const caches = await listHelperCaches(apiUrl, repo, ref, keyPrefix, token);
      scheduleNew(caches);
    } catch (err) {
      console.log(`::warning::Cache poll failed: ${err && err.message || err}`);
    }

    if (started.size >= expected) {
      console.log(`All ${started.size}/${expected} peer caches discovered; awaiting in-flight downloads.`);
      break;
    }

    let state = { active: 1, helperCount: 0, classifyOk: false };
    try {
      state = await pollHelperJobState(apiUrl, repo, runId, token, shards, excludeShard, startedShards);
    } catch (err) {
      console.log(`::warning::Job status poll failed: ${err && err.message || err}`);
    }

    if (state.active === 0) {
      if (state.helperCount < expected && state.classifyOk && !classifyGraceUsed) {
        classifyGraceUsed = true;
        console.log("classify just succeeded; waiting briefly for peer jobs to register...");
        await sleep(3000);
        continue;
      }
      if (finalCheckAfterDone) {
        console.log(`All peer compile jobs completed (${started.size}/${expected} caches discovered).`);
        break;
      }
      finalCheckAfterDone = true;
      await sleep(1000);
      continue;
    }

    if (Date.now() >= deadline) {
      console.log(`Wait limit reached (${started.size}/${expected} caches discovered, ${state.active} job(s) still running); continuing.`);
      break;
    }

    console.log(`Waiting for peers (${started.size}/${expected} caches downloading/ready, ${state.active} active)...`);
    await sleep(pollMs);
  }

  const settled = await Promise.all(started.values());
  const okCount = settled.filter((r) => r.ok).length;
  const totalFiles = settled.reduce((acc, r) => acc + r.filesWritten, 0);
  const totalMiB = (settled.reduce((acc, r) => acc + r.bytesWritten, 0) / (1024 * 1024)).toFixed(2);
  const totalSec = ((Date.now() - tStart) / 1000).toFixed(1);
  console.log(`Helper restore complete: ${okCount}/${expected} shards (${totalFiles} objects, ${totalMiB} MiB) in ${totalSec}s.`);
}

if (require.main === module) {
  run().catch((err) => {
    console.log(`::warning::Helper restore aborted: ${err && err.stack || err}`);
  });
}

module.exports = {
  HelperTarExtractor,
  extractResponseBody,
  isObjectName,
  parsePaxRecords,
  parseTarNumber,
  peerCompileDone,
  summarizePeerJobs,
};
