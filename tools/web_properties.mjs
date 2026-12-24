// Random cases for the website's own code (web/js), in Node, with nothing
// downloaded: made-up downloads, and made-up tools instead of the
// WebAssembly ones. Run by tools/test_web_properties.py, or:
//
//     node tools/web_properties.mjs
//
// Bugs these come from:
// - raw.githubusercontent.com answered HTTP 501: the build quietly lost its
//   3D banner, or the follower's sprites with nothing said (e96e6c8).
// - The worker ran a manifest it hadn't checked, and could get last
//   version's files from the browser's cache (cbf7f3e).
// - A file opened to be written again kept its old bytes, which showed
//   through where the tool skipped ahead; a crashing bannertool stopped the
//   whole build (ed6a180).
//
// Fixed seeds: a failure repeats, and names its case.
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import test from "node:test";
import { makeBanner } from "../web/js/cia.mjs";
import { runWasi } from "../web/js/wasi.mjs";

function random(seed) {                         // (mulberry32)
  const next = () => {
    seed = (seed + 0x6d2b79f5) | 0;
    let t = Math.imul(seed ^ (seed >>> 15), 1 | seed);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
  const int = (low, high) => low + Math.floor(next() * (high - low + 1));
  return { chance: (p) => next() < p, int, pick: (list) => list[int(0, list.length - 1)],
           bytes: (n) => Uint8Array.from({ length: n }, () => int(1, 255)) };   // (never 0: gaps show)
}
const utf8 = (text) => new TextEncoder().encode(text);
const sha256 = (data) => createHash("sha256").update(data).digest("hex");

// A tool is a function here: runWasi gives it the same calls it gives a
// WebAssembly one.
const realInstantiate = WebAssembly.instantiate;
const realCompile = WebAssembly.compile;
WebAssembly.instantiate = async (tool, imports) => {
  if (typeof tool !== "function") return realInstantiate(tool, imports);
  const memory = new WebAssembly.Memory({ initial: 2 });
  return { exports: { memory, _start: () => tool(imports.wasi_snapshot_preview1, memory) } };
};

const CREAT = 1, TRUNC = 8, APPEND = 1;
function calls(wasi, memory) {
  const view = new DataView(memory.buffer);
  const all = new Uint8Array(memory.buffer);
  const ok = (errno) => assert.equal(errno, 0);
  return {
    open(path, oflags = 0, fdflags = 0) {
      const name = utf8(path);
      all.set(name, 1024);
      ok(wasi.path_open(3, 0, 1024, name.length, oflags, 0n, 0n, fdflags, 0));
      return view.getUint32(0, true);
    },
    write(fd, data) {                           // (in two pieces, as printf's are)
      const half = data.length >> 1;
      all.set(data, 4096);
      [4096, half, 4096 + half, data.length - half].forEach((n, i) => view.setUint32(16 + 4 * i, n, true));
      ok(wasi.fd_write(fd, 16, 2, 0));
      assert.equal(view.getUint32(0, true), data.length);
    },
    read(fd, length) {
      view.setUint32(16, 4096, true);
      view.setUint32(20, length, true);
      ok(wasi.fd_read(fd, 16, 1, 0));
      return all.slice(4096, 4096 + view.getUint32(0, true));
    },
    seek(fd, offset, whence) {
      ok(wasi.fd_seek(fd, BigInt(offset), whence, 8));
      return Number(view.getBigUint64(8, true));
    },
    close: (fd) => ok(wasi.fd_close(fd)),
  };
}

test("a tool's files hold what a plain list of bytes would", async () => {
  const rng = random(0xed6a180);
  for (let n = 0; n < 400; n++) {
    const start = rng.bytes(rng.int(0, 60));
    let model = [...start];
    const log = [];
    const tool = (wasi, memory) => {
      const sys = calls(wasi, memory);
      for (let opens = rng.int(1, 4); opens > 0; opens--) {
        const truncate = rng.chance(0.5), append = rng.chance(0.2);
        log.push(`open truncate=${truncate} append=${append}`);
        const fd = sys.open("/f", CREAT | (truncate ? TRUNC : 0), append ? APPEND : 0);
        if (truncate) model = [];
        let at = 0;
        for (let steps = rng.int(1, 8); steps > 0; steps--) {
          const step = rng.pick(["write", "read", "seek"]);
          const size = rng.int(1, 50);
          log.push(`${step} ${size} at ${at}`);
          if (step === "write") {
            const data = rng.bytes(size);
            sys.write(fd, data);
            if (append) at = model.length;
            while (model.length < at) model.push(0);
            model.splice(at, size, ...data);
            at += size;
          } else if (step === "read") {
            const got = [...sys.read(fd, size)];
            assert.deepEqual(got, model.slice(at, at + size));
            at += got.length;
          } else {
            const target = rng.int(0, model.length + 40);
            const whence = rng.int(0, 2);
            at = sys.seek(fd, target - [0, at, model.length][whence], whence);
            assert.equal(at, target);
          }
        }
        sys.close(fd);
      }
    };
    try {
      const { files } = await runWasi(tool, ["tool"], { "/f": start });
      assert.deepEqual([...files.get("/f")], model);
    } catch (e) {
      e.message = `case ${n} (${log.join(", ")}): ${e.message}`;
      throw e;
    }
  }
});

test("a banner is always made: the flat one when the 3D one can't be", async () => {
  const rng = random(0xcafe);
  const chime = rng.bytes(8);
  for (let n = 0; n < 200; n++) {
    const behaviour = rng.pick(["works", "crashes", "fails", "writes nothing"]);
    const scene = rng.pick(["none", "good", "other file", "too short", "too long"]);
    const cgfx = scene === "none" ? null : new Uint8Array({ "too short": 0x13, "too long": 0x80001 }[scene] ?? rng.int(0x14, 300));
    if (cgfx) cgfx.set(utf8(scene === "other file" ? "NARC" : "CGFX"));
    let used3d = 0;
    // (makes a banner that says which picture it was given)
    const bannertool = (wasi, memory) => {
      const sys = calls(wasi, memory);
      let is3d = true;
      try { sys.close(sys.open("/banner.cgfx")); } catch { is3d = false; }
      if (is3d) {
        used3d++;
        if (behaviour === "crashes") throw new WebAssembly.RuntimeError("unreachable");
        if (behaviour === "fails") wasi.proc_exit(1);
        if (behaviour === "writes nothing") return;
      }
      sys.write(sys.open("/banner.bnr", CREAT | TRUNC), utf8(is3d ? "3d" : "flat"));
    };
    const { bnr, banner } = await makeBanner({ bannertool, chime, cgfx, flatBanner: rng.bytes(8) });
    const expected = scene === "good" && behaviour === "works" ? "3d" : "flat";
    const label = `case ${n}: scene ${scene}, bannertool ${behaviour}`;
    assert.equal(banner, expected, label);
    assert.equal(new TextDecoder().decode(bnr), expected, label);
    assert.equal(used3d, scene === "good" ? 1 : 0, label);
  }
});

// ---- The worker (web/js/worker.mjs), whole ----

const RELEASE = "https://site.test/release/";
const RAW = "https://raw.githubusercontent.com/";
const COPY = "https://cdn.jsdelivr.net/gh/";

// Pyodide's part: its files, and the two Python programs the worker runs
// (the payload's check, then the build).
const python = { files: new Map(), globals: new Map(), ran: 0 };
globalThis.madeUpPyodide = {
  FS: {
    mkdir() {},
    writeFile: (path, data) => python.files.set(path, data),
    readFile: (path) => python.files.get(path) ?? utf8(path),
    unlink(path) { if (!python.files.delete(path)) throw new Error("no such file"); },
    analyzePath: () => ({ exists: python.globals.get("pycgfx_dir") !== null }),
    lookupPath(path) {
      python.files.set(path, utf8(path));
      return { node: { contents: utf8(path), usedBytes: path.length } };
    },
  },
  globals: { set: (name, value) => python.globals.set(name, value) },
  runPython: (code) => (python.ran++, code.includes("outer_manifest") ? "" : '{"banner_error": null}'),
};
const PYODIDE = "data:text/javascript,export const loadPyodide = async () => globalThis.madeUpPyodide;//";

const messages = [];
const worker = { postMessage: (message) => messages.push(message) };
Object.defineProperty(globalThis, "self", { value: worker, configurable: true, writable: true });
await import("../web/js/worker.mjs");

// Both tools write the file their arguments name after "-o".
const outputTool = (wasi, memory) => {
  wasi.args_sizes_get(0, 4);
  wasi.args_get(8192, 9000);
  const size = new DataView(memory.buffer).getUint32(4, true);
  const args = new TextDecoder().decode(new Uint8Array(memory.buffer).slice(9000, 9000 + size)).split("\0");
  const sys = calls(wasi, memory);
  sys.write(sys.open(args[args.indexOf("-o") + 1], CREAT | TRUNC), utf8("made"));
};

// One made-up internet for every build, never taken away: when a follower's
// sprite fails, the worker's other downloads go on a little after the build.
// (Each repository's addresses and paths have its own commit in them.)
const internet = new Map();
const asked = new Set();
globalThis.fetch = async (url, options) => {
  asked.add(url);
  assert.equal(options?.cache, "no-cache", url);
  const answer = internet.get(url) ?? { status: 404 };
  if (answer.offline) throw new TypeError(answer.offline);
  const status = answer.status ?? 200;
  return { ok: status === 200, status, arrayBuffer: async () => new Uint8Array(answer.data).buffer };
};

async function build(site) {
  for (const [url, answer] of site) internet.set(url, answer);
  python.files.clear();
  python.globals.clear();
  python.ran = 0;
  messages.length = 0;
  const real = { warn: console.warn, error: console.error };
  console.warn = console.error = () => {};
  WebAssembly.compile = async () => outputTool;
  try {
    await worker.onmessage({ data: { type: "build", rom: new ArrayBuffer(16), wantCia: true,
                                     releaseUrl: RELEASE, pyodideUrl: PYODIDE } });
  } finally {
    Object.assign(console, real);
    WebAssembly.compile = realCompile;
  }
  return messages.at(-1);
}

// Some files of a repository, with what each of their two addresses answers.
function repository(rng, name) {
  const commit = Array.from({ length: 40 }, () => rng.pick([..."0123456789abcdef"])).join("");
  const trouble = rng.pick([0, 0.2, 0.6]);
  const files = Array.from({ length: rng.int(1, 12) }, (_, i) => {
    const data = rng.bytes(rng.int(1, 40));
    const path = `${rng.pick(["", "a/", "a/b-c/"])}${commit}/${name}${i}.bin`;
    const answers = [`${RAW}owner/${name}/${commit}/${path}`, `${COPY}owner/${name}@${commit}/${path}`].map((url) => {
      if (!rng.chance(trouble)) return { url, data };
      return rng.pick([{ url, status: rng.pick([403, 404, 429, 500, 501]) },
                       { url, offline: `made-up trouble ${rng.int(0, 99)}` },
                       { url, data: Uint8Array.from(data, (b, k) => (k ? b : b ^ 1)) }]);   // (other bytes)
    });
    const first = answers.find((a) => a.data);
    return { path, data, answers, good: first?.data === data,
             said: first ? "isn't the expected file"
                         : answers.map((a) => `${a.url}: ${a.offline ?? `HTTP ${a.status}`}`).join("; ") };
  });
  return { files, good: files.every((f) => f.good),
           manifest: { rawBase: `${RAW}owner/${name}/${commit}/`,
                       files: files.map((f) => ({ path: f.path, size: f.data.length, sha256: sha256(f.data) })) } };
}

function release(pycgfx, followers) {
  const manifest = utf8(JSON.stringify({
    releaseVersion: "1.2.3", pycgfx: pycgfx.manifest, followers: followers.manifest,
    entrypoint: { module: "web", function: "run_web_build", pythonPath: ["builder"],
                  outputs: { pak: "p.pak", manifest: "m.json", cgfx: "b.cgfx", flatBanner: "b.png" } },
    cia: { bannertool: "b.wasm", makerom: "m.wasm", elf: "f.elf", icon: "i.smdh", rsf: "r.rsf", chime: "c.wav" },
  }));
  const payload = utf8("made-up payload");
  const sums = utf8(`${sha256(manifest)}  web-manifest.json\n${sha256(payload)}  PokePlatinum3DS-WebPayload.zip\n`);
  const site = new Map([["SHA256SUMS.txt", sums], ["web-manifest.json", manifest],
                        ["PokePlatinum3DS-WebPayload.zip", payload]].map(([name, data]) => [RELEASE + name, { data }]));
  for (const file of [...pycgfx.files, ...followers.files]) for (const a of file.answers) site.set(a.url, a);
  return site;
}

test("a download falls back to the other address, or the build says what's missing", async () => {
  const rng = random(0xe96e6c8);
  const seen = { good: 0, lost: 0, fallback: 0 };
  // The scene's file made by the build, as pycgfx would write it.
  const readFile = madeUpPyodide.FS.readFile;
  madeUpPyodide.FS.readFile = (path) => (path === "/out/b.cgfx" ? utf8("CGFX".padEnd(0x20)) : readFile(path));
  for (let n = 0; n < 250; n++) {
    const pycgfx = repository(rng, "pycgfx"), followers = repository(rng, "followers");
    const result = await build(release(pycgfx, followers));
    const label = `case ${n}`;
    // Neither is needed: there's always a build.
    assert.equal(result.type, "done", `${label}: ${result.detail}`);

    assert.equal(result.banner, pycgfx.good ? "3d" : "flat", label);
    // (one after another: the first that fails is the reason)
    const why = pycgfx.files.find((f) => !f.good)?.said ?? "";
    assert.ok(why ? result.bannerWhy.includes(why) : result.bannerWhy === "", `${label}: ${result.bannerWhy}`);

    assert.equal(python.globals.get("followers_dir"), followers.good ? "/followers" : null, label);
    // (several at once: any that fails can be the reason)
    const whys = followers.files.filter((f) => !f.good).map((f) => f.said);
    assert.ok(whys.length ? whys.some((w) => result.followersWhy.includes(w)) : result.followersWhy === "",
              `${label}: ${result.followersWhy}`);

    for (const [folder, repo] of [["/pycgfx/", pycgfx], ["/followers/", followers]]) {
      for (const file of repo.files) {
        const kept = python.files.get(folder + file.path);
        if (repo.good) assert.ok(kept, `${label}: ${file.path} not kept`);
        if (kept) assert.deepEqual(kept, file.data, `${label}: ${file.path}`);
        // The second address only when the first didn't answer.
        const [first, second] = file.answers;
        if (asked.has(second.url)) {
          assert.ok(asked.has(first.url) && !first.data, `${label}: ${second.url}`);
          seen.fallback++;
        }
      }
      seen[repo.good ? "good" : "lost"]++;
    }
  }
  assert.ok(Math.min(...Object.values(seen)) > 50, JSON.stringify(seen));
});

test("no Python runs from a release that isn't what SHA256SUMS.txt says", async () => {
  const rng = random(0xcbf7f3e);
  for (let n = 0; n < 150; n++) {
    const site = release(repository(rng, "pycgfx"), repository(rng, "followers"));
    const name = rng.pick(["web-manifest.json", "PokePlatinum3DS-WebPayload.zip"]);
    const data = Uint8Array.from(site.get(RELEASE + name).data);
    if (rng.chance(0.2)) site.set(`${RELEASE}SHA256SUMS.txt`, { data: utf8("") });
    else data[rng.int(0, data.length - 1)] ^= 1 << rng.int(0, 7);
    site.set(RELEASE + name, { data });
    const result = await build(site);
    assert.equal(result.type, "error", `case ${n}`);
    assert.equal(result.key, "error.checksum", `case ${n}: ${result.detail}`);
    assert.equal(python.ran, 0, `case ${n}`);
  }
});
