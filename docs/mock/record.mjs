// Records real iyi 0.22.0 results for every program the mock ships.
// bun record.mjs   (needs ./iyi from the pinned installer, see README.md)
// Each program is compiled and run the way the runner does it (spec 3.3):
// the file is main.iyi in a fresh directory, `iyi build --no-color -o prog`,
// then ./prog with the stdin, a 10,000 ms wall clock for compile and run
// together, and 65,536-byte caps. Diagnostics come from `iyi check -f json`,
// formatting from `iyi tool format -`.
import { mkdtempSync, readdirSync, readFileSync, writeFileSync, rmSync, existsSync } from "node:fs";
import { join } from "node:path";
import { tmpdir } from "node:os";

const ROOT = import.meta.dir;
const IYI = join(ROOT, "iyi/bin/iyi");
const CAP = 65536;
const WALL = 10000;

const version = (await Bun.$`${IYI} version`.text()).trim();

function capped(bytes) {
  const truncated = bytes.length > CAP;
  return { text: new TextDecoder().decode(truncated ? bytes.subarray(0, CAP) : bytes), truncated };
}

async function exec(cmd, { cwd, stdin = "", timeout = 60000 } = {}) {
  const t0 = performance.now();
  const p = Bun.spawn(cmd, { cwd, stdin: new TextEncoder().encode(stdin), stdout: "pipe", stderr: "pipe" });
  let timedOut = false;
  const timer = setTimeout(() => { timedOut = true; p.kill("SIGKILL"); }, timeout);
  const [out, err] = await Promise.all([new Response(p.stdout).arrayBuffer(), new Response(p.stderr).arrayBuffer()]);
  const code = await p.exited;
  clearTimeout(timer);
  return { ms: Math.round(performance.now() - t0), out: new Uint8Array(out), err: new Uint8Array(err), code, signal: p.signalCode || null, timedOut };
}

function applyEdit(source, edit) {
  const lines = source.split("\n");
  const i = edit.line - 1;
  const l = lines[i];
  lines[i] = l.slice(0, edit.column - 1) + edit.replacement + l.slice(edit.column - 1 + edit.size);
  return lines.join("\n");
}

async function record(source, stdin = "") {
  const dir = mkdtempSync(join(tmpdir(), "iyi-rec-"));
  try {
    writeFileSync(join(dir, "main.iyi"), source);
    const chk = await exec([IYI, "check", "-f", "json", "main.iyi"], { cwd: dir });
    let diagnostics = null;
    // `iyi check -f json` writes its findings to stderr.
    const raw = new TextDecoder().decode(chk.out).trim() || new TextDecoder().decode(chk.err).trim();
    if (raw.startsWith("[")) diagnostics = JSON.parse(raw).map((d) => {
      const o = { ...d, file: "main.iyi" };
      if (o.suggested_edit) o.suggested_edit = { ...o.suggested_edit, file: "main.iyi" };
      return o;
    });
    if (diagnostics && diagnostics.length === 0) diagnostics = null;
    const fmt = await exec([IYI, "tool", "format", "-"], { cwd: dir, stdin: source });
    const formatted = fmt.code === 0 ? new TextDecoder().decode(fmt.out) : null;
    const build = await exec([IYI, "build", "--no-color", "-o", "prog", "main.iyi"], { cwd: dir });
    const r = { phase: "compile", exit_code: build.code, signal: null, timed_out: false, stdout: "", stderr: "", stdout_truncated: false, stderr_truncated: false, diagnostics, formatted, duration_ms: { compile: build.ms, run: 0, total: build.ms }, check_exit: chk.code };
    if (build.code !== 0) {
      const e = capped(build.err.length ? build.err : build.out);
      r.stderr = e.text; r.stderr_truncated = e.truncated;
      return r;
    }
    const run = await exec(["./prog"], { cwd: dir, stdin, timeout: Math.max(1, WALL - build.ms) });
    const o = capped(run.out), e = capped(run.err);
    Object.assign(r, {
      phase: "run", exit_code: run.timedOut ? null : run.code, signal: run.timedOut ? "SIGKILL" : run.signal,
      timed_out: run.timedOut, stdout: o.text, stderr: e.text, stdout_truncated: o.truncated, stderr_truncated: e.truncated,
      duration_ms: { compile: build.ms, run: run.ms, total: build.ms + run.ms },
    });
    return r;
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
}

const out = { compiler: version, recorded_at: new Date().toISOString(), host: `${process.platform}-${process.arch}`, programs: {} };
const P = join(ROOT, "programs");
for (const group of ["ex", "err", "tour"]) {
  for (const f of readdirSync(join(P, group)).filter((f) => f.endsWith(".iyi")).sort()) {
    const id = `${group}/${f.replace(/\.iyi$/, "")}`;
    const source = readFileSync(join(P, group, f), "utf8");
    const sin = join(P, group, f.replace(/\.iyi$/, ".stdin"));
    const stdin = existsSync(sin) ? readFileSync(sin, "utf8") : "";
    const r = await record(source, stdin);
    out.programs[id] = { source, stdin, ...r };
    console.log(id, r.phase, r.exit_code, r.timed_out ? "timed out" : "", r.stdout_truncated ? "truncated" : "", `${r.duration_ms.total} ms`);
    // A suggested edit gets its own recording, so Apply fix can be followed by a real Run.
    for (const d of r.diagnostics || []) {
      if (!d.suggested_edit) continue;
      const fixed = applyEdit(source, d.suggested_edit);
      const fr = await record(fixed, stdin);
      out.programs[`${id}.fixed`] = { source: fixed, stdin, ...fr };
      console.log(`${id}.fixed`, fr.phase, fr.exit_code, `${fr.duration_ms.total} ms`);
    }
    if (r.formatted && r.formatted !== source) {
      const fr = await record(r.formatted, stdin);
      out.programs[`${id}.formatted`] = { source: r.formatted, stdin, ...fr };
      console.log(`${id}.formatted`, fr.phase, fr.exit_code);
    }
  }
}
writeFileSync(join(ROOT, "records.json"), JSON.stringify(out, null, 1));
console.log(`wrote records.json, ${Object.keys(out.programs).length} programs, ${version}`);
