// try.iyi.dev mock. Hash-routed, state in memory, no fetch, no storage,
// no frames, so it works inside a Relic's sandboxed frame. Every result
// shown is a recording of iyi 0.22.0 (records.json); the mock never pretends
// to run a program it has no recording for.
(function () {
  "use strict";
  const D = JSON.parse(document.getElementById("data").textContent);
  const R = D.records;
  const $ = (s, el = document) => el.querySelector(s);
  const $$ = (s, el = document) => Array.from(el.querySelectorAll(s));
  const esc = (s) => String(s).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;");
  const reduced = () => matchMedia("(prefers-reduced-motion: reduce)").matches;
  const first = (s) => s.split(". ")[0].replace(/\.$/, "") + ".";
  const nokta = `<span class="dot" aria-hidden="true"></span>`;
  // Trailing whitespace changes nothing a program prints, so it does not
  // change which recording answers.
  const norm = (s) => (s || "").replace(/[ \t]+$/gm, "").replace(/\s+$/, "");

  // ------------------------------------------------------------------ state
  const S = {
    theme: "dark", // dark by default, as on iyi.dev
    ws: null, // the playground's editor state, kept across routes
    tours: {}, // per step editor state
    passed: {},
    cache: new Map(), // key -> ran_at
    tokens: D.limits.bucket,
    lastRefill: Date.now(),
    inFlight: false,
    simulate: "",
    navOpen: false,
    lastHash: "",
    consumedShare: "",
  };
  const keyOf = (src, stdin) => norm(src) + "\u0000" + (stdin || "").replace(/\n+$/, "");
  const byKey = new Map();
  for (const [id, r] of Object.entries(R)) if (!byKey.has(keyOf(r.source, r.stdin))) byKey.set(keyOf(r.source, r.stdin), id);
  const recordFor = (src, stdin) => byKey.get(keyOf(src, stdin)) || null;
  const exBySlug = Object.fromEntries(D.examples.map((e) => [e.slug, e]));
  const exByProgram = Object.fromEntries(D.examples.map((e) => [e.program, e]));

  function newEditor(programId, origin = "recorded") {
    const r = R[programId];
    return { source: r.source, stdin: r.stdin || "", origin, programId, result: origin === "recorded" ? recordedResult(programId) : null, explain: null, problem: null, status: "", showInput: !!r.stdin, showCurl: false, check: null };
  }

  // ----------------------------------------------------------- highlighting
  // A stand-in tokenizer for the mock. The real site paints tokens from the
  // compiler's own lexer (POST /api/v1/highlight), classes k t m s n o c i.
  const KW = new Set(("abstract alias annotation as asm begin break case class def do else elsif end ensure enum extend for fun if in include " +
    "lib macro module next of out pointerof private protected require rescue return select self sizeof struct super then type typeof " +
    "uninitialized union unless until when while with yield import using pub trait impl forall derive").split(" "));
  const LIT = new Set(["true", "false", "nil"]);
  const RULE = new Set(D.ruleWords);
  const span = (c, s) => `<span class="t-${c}">${esc(s)}</span>`;
  function lex(src) {
    let out = "", i = 0;
    const n = src.length;
    let prevSig = "";
    while (i < n) {
      const ch = src[i];
      if (ch === " " || ch === "\t" || ch === "\n" || ch === "\r") { out += ch; i++; continue; }
      if (ch === "#" && src[i + 1] !== "{") {
        let j = src.indexOf("\n", i); if (j < 0) j = n;
        out += span("c", src.slice(i, j)); i = j; continue;
      }
      if (ch === '"') {
        let j = i + 1, buf = '"';
        let acc = "";
        while (j < n && src[j] !== '"') {
          if (src[j] === "\\") { buf += src.slice(j, j + 2); j += 2; continue; }
          if (src[j] === "#" && src[j + 1] === "{") {
            acc += span("s", buf); buf = "";
            let depth = 1, k = j + 2;
            while (k < n && depth) { if (src[k] === "{") depth++; else if (src[k] === "}") depth--; if (depth) k++; }
            acc += span("i", "#{") + lex(src.slice(j + 2, k)) + (k < n ? span("i", "}") : "");
            j = k + 1; continue;
          }
          buf += src[j]; j++;
        }
        buf += j < n ? '"' : "";
        out += acc + span("s", buf); i = j + 1; prevSig = "s"; continue;
      }
      if (ch === "'") {
        const m = /^'(\\.|[^'\\])'/.exec(src.slice(i));
        if (m) { out += span("s", m[0]); i += m[0].length; prevSig = "s"; continue; }
      }
      if (/[0-9]/.test(ch)) {
        const m = /^[0-9][0-9_]*(\.[0-9][0-9_]*)?([eE][+-]?[0-9]+)?(_?[iuf](8|16|32|64|128))?/.exec(src.slice(i));
        out += span("n", m[0]); i += m[0].length; prevSig = "n"; continue;
      }
      if (ch === ":" && /[a-z_]/.test(src[i + 1] || "") && src[i - 1] !== ":" && prevSig !== "id") {
        const m = /^:[a-z_]\w*[?!]?/.exec(src.slice(i));
        out += span("n", m[0]); i += m[0].length; prevSig = "n"; continue;
      }
      if (ch === "@") {
        const m = /^@@?[A-Za-z_]\w*/.exec(src.slice(i));
        if (m) { out += esc(m[0]); i += m[0].length; prevSig = "id"; continue; }
      }
      if (/[A-Za-z_]/.test(ch)) {
        const m = /^[A-Za-z_]\w*[?!]?/.exec(src.slice(i));
        let w = m[0];
        if (/[?!]$/.test(w) && src[i + w.length] === "=" && src[i + w.length + 1] !== "=") w = w.slice(0, -1);
        if (LIT.has(w)) out += span("n", w);
        else if (KW.has(w) && prevSig !== ".") out += `<span class="t-k${RULE.has(w) ? " tok-rule" : ""}">${esc(w)}</span>`;
        else if (/^[A-Z]/.test(w)) out += span("t", w);
        else out += span("m", w);
        i += w.length; prevSig = "id"; continue;
      }
      const m = /^(::|\*\*|<<|>>|<=|>=|==|!=|=>|->|&&|\|\||\+=|-=|\*=|\.\.\.?|[-+*\/%=<>!&|^~?:;,.(){}\[\]])/.exec(src.slice(i));
      if (m) { out += span("o", m[0]); i += m[0].length; prevSig = m[0]; continue; }
      out += esc(ch); i++;
    }
    return out;
  }

  // ------------------------------------------------------------- results
  function recordedResult(id) {
    return { programId: id, mode: "run", kind: "recorded", r: R[id], ran_at: null, cached: false };
  }
  // A run that takes a few milliseconds says so; "0.00 s" would read as nothing.
  function fmtS(ms) { return ms >= 1000 ? (ms / 1000).toFixed(1) + " s" : ms >= 100 ? (ms / 1000).toFixed(2) + " s" : ms + " ms"; }
  function plural(n, w) { return `${n} ${w}${n === 1 ? "" : "s"}`; }
  function errorCount(r) {
    const real = (r.diagnostics || []).filter((x) => !/^instantiating /.test(x.message));
    return Math.max(1, real.length);
  }
  function statusFor(res) {
    if (!res) return "";
    if (res.kind === "notrecorded") return "Not recorded in this mock";
    const r = res.r;
    if (res.mode === "check" || res.mode === "explain") return r.diagnostics ? `Did not compile: ${plural(errorCount(r), "error")}` : res.mode === "check" ? "Checked: no errors" : "Nothing to explain";
    if (res.mode === "format") return res.changed ? "Formatted with iyi tool format" : "Already formatted";
    if (r.phase === "compile" && r.exit_code !== 0) return `Did not compile: ${plural(errorCount(r), "error")}`;
    if (r.timed_out) return `Timed out at ${D.limits.wall_ms / 1000} s`;
    let s = `Ran in ${fmtS(r.duration_ms.total)}, exit ${r.exit_code}`;
    if (r.stdout_truncated || r.stderr_truncated) s += ", output truncated";
    return s;
  }
  function stateWord(ed) {
    if (S.inFlight && ed.running) return "Running";
    const res = ed.result;
    if (ed.problem) return ({ "daily-budget-exhausted": "Budget spent", busy: "Busy", "rate-limited": "Rate limited", "concurrent-run": "Already running", "runner-unavailable": "Runner unavailable", "runner-failed": "Runner failed" })[ed.problem.code] || ed.problem.title;
    if (!res) return ed.origin === "shared" ? "Shared, not run" : ed.origin === "recorded" ? "Not run yet" : "Edited";
    if (res.kind === "notrecorded") return "Edited";
    if (res.kind === "recorded") return "Recorded";
    if (res.mode === "run") {
      if (res.r.phase === "compile" && res.r.exit_code !== 0) return "Did not compile";
      if (res.r.timed_out) return "Timed out";
      if (res.r.stdout_truncated) return "Output truncated";
      return res.cached ? "Cached" : "Ran just now";
    }
    if (res.mode === "explain") return res.r.diagnostics ? "Did not compile" : "Checked";
    return res.mode === "check" ? "Checked" : "Formatted";
  }

  // ------------------------------------------------------------ the bucket
  function refill() {
    const now = Date.now();
    const back = Math.floor((now - S.lastRefill) / (D.limits.refill_s * 1000));
    if (back > 0) { S.tokens = Math.min(D.limits.bucket, S.tokens + back); S.lastRefill += back * D.limits.refill_s * 1000; }
    if (S.tokens === D.limits.bucket) S.lastRefill = now;
  }
  function untilNextToken() { return Math.max(1, Math.ceil((S.lastRefill + D.limits.refill_s * 1000 - Date.now()) / 1000)); }
  function untilMidnight() {
    const now = new Date();
    const m = Date.UTC(now.getUTCFullYear(), now.getUTCMonth(), now.getUTCDate() + 1);
    return Math.ceil((m - now.getTime()) / 1000);
  }
  function problem(code, retry) {
    const p = D.problems.find((x) => x.code === code);
    return { ...p, retry_after: retry ?? null, at: Date.now() };
  }

  // ---------------------------------------------------------------- run
  async function act(ed, mode, opts = {}) {
    const root = opts.root;
    if (S.inFlight) {
      ed.problem = problem("concurrent-run", 1);
      ed.result = null; paint(root, ed, { announce: true }); return;
    }
    ed.problem = null;
    if (S.simulate) {
      const sim = D.simulate.find((x) => x.id === S.simulate);
      ed.problem = problem(sim.id, sim.retry === "midnight" ? untilMidnight() : sim.retry);
      ed.result = null; paint(root, ed, { announce: true }); return;
    }
    refill();
    if (S.tokens <= 0) {
      ed.problem = problem("rate-limited", untilNextToken());
      ed.result = null; paint(root, ed, { announce: true }); return;
    }
    S.tokens--;
    paintBucket();
    const id = recordFor(ed.source, ed.stdin);
    if (!id) {
      ed.result = { kind: "notrecorded", mode };
      ed.explain = null;
      paint(root, ed, { announce: true });
      return;
    }
    const r = R[id];
    if (mode === "format") {
      const changed = r.formatted != null && r.formatted !== r.source;
      if (changed) { ed.source = r.formatted; ed.origin = "edited"; }
      ed.result = { kind: "live", mode, r, changed, programId: id };
      paint(root, ed, { announce: true, rebuildEditor: changed });
      return;
    }
    if (mode === "check") {
      ed.result = { kind: "live", mode, r, programId: id };
      paint(root, ed, { announce: true });
      return;
    }
    // run and explain go to the runner (explain checks; run compiles and runs).
    const key = mode + "\u0000" + keyOf(ed.source, ed.stdin);
    const hit = S.cache.get(key);
    if (hit && mode === "run" && !opts.fresh) {
      ed.result = { kind: "live", mode, r, programId: id, cached: true, ran_at: hit };
      if (opts.expect) ed.check = checkOf(r, opts.expect);
      paint(root, ed, { announce: true });
      return;
    }
    S.inFlight = true; ed.running = true;
    const t0 = Date.now();
    const wait = mode === "explain" ? Math.max(120, r.duration_ms.compile) : Math.max(300, r.duration_ms.total);
    paint(root, ed, { running: true });
    const tick = setInterval(() => paintRunning(root, ed, Date.now() - t0), 500);
    await new Promise((res) => setTimeout(res, wait));
    clearInterval(tick);
    S.inFlight = false; ed.running = false;
    const ran_at = new Date().toISOString().replace(/\.\d+Z$/, "Z");
    if (mode === "run") S.cache.set(key, ran_at);
    ed.result = { kind: "live", mode, r, programId: id, cached: false, ran_at };
    if (mode === "explain") ed.explain = explainOf(id);
    if (opts.expect) ed.check = checkOf(r, opts.expect);
    paint(root, ed, { announce: true });
    if (mode === "explain") { const h = $(".explain h3", root); if (h) h.focus(); }
  }

  function checkOf(r, expect) {
    if (r.phase !== "run") return { passed: false, stdout_matches: false, exit_code_matches: null, firstDiff: null };
    const ok = r.stdout === expect.stdout;
    let firstDiff = null;
    if (!ok) {
      const a = r.stdout.split("\n"), b = expect.stdout.split("\n");
      for (let i = 0; i < Math.max(a.length, b.length); i++) if (a[i] !== b[i]) { firstDiff = { line: i + 1, got: a[i] ?? "(nothing)", want: b[i] ?? "(nothing)" }; break; }
    }
    return { passed: ok, stdout_matches: ok, exit_code_matches: null, firstDiff };
  }

  function explainOf(id) {
    const r = R[id];
    if (!r.diagnostics) return { clean: true, diagnostics: [] };
    return {
      clean: false,
      diagnostics: r.diagnostics.map((d) => ({
        ...d,
        spec_sections: (d.spec || []).map((s) => D.spec[s]).filter(Boolean),
        fixed_source: d.suggested_edit && R[id + ".fixed"] ? R[id + ".fixed"].source : null,
        guides: [],
      })),
    };
  }

  // -------------------------------------------------------------- editor
  // One card, as iyi.dev's playground draws it: the source head, the bar of
  // actions, then the editor beside its output.
  const RUN_ICON = `<svg viewBox="0 0 10 10" aria-hidden="true" focusable="false"><path d="M1 0l9 5-9 5z"/></svg>`;
  function editorHTML(ed, idp, { path = "main.iyi", toolbar = "full", tour = false } = {}) {
    const lines = ed.source.split("\n");
    const run = (label) => `<button type="button" class="button run" data-act="run" aria-keyshortcuts="Control+Enter Meta+Enter">${RUN_ICON}${label} <span class="chord">Ctrl + Enter</span></button>`;
    const ghost = (act, label, extra = "") => `<button type="button" class="button button--ghost" data-act="${act}"${extra}>${label}</button>`;
    const tools = toolbar === "full"
      ? run("Run") + ghost("check", "Check") + ghost("format", "Format") + ghost("explain", "Explain") + ghost("share", "Share") +
        ghost("input", "Input", ` aria-expanded="${ed.showInput}" aria-controls="${idp}-stdin-wrap"`)
      : run("Run and check") + ghost("explain", "Explain") + ghost("reset", "Start over") + ghost("solution", "Show a solution");
    return `
    <div class="pg-card ed-sheet" data-ed="${idp}">
      <div class="source-head">
        <span class="path"><span id="${idp}-cap">${esc(path)}</span> · iyi ${esc(D.version)} · <span class="state" data-slot="state">${esc(stateWord(ed))}</span></span>
        <a href="#/about">runs on our server, in a sandbox</a>
      </div>
      <div class="bar"><div class="bar-actions toolbar" role="toolbar" aria-label="Program" aria-controls="${idp}-ta">${tools}</div></div>
      <div class="panes">
        <div class="pane-listing">
          <div class="ed-scroll">
            <div class="ed" style="--lines:${lines.length}">
              <div class="gutter" aria-hidden="true" data-slot="gutter"></div>
              <div class="ed-body">
                <pre class="ed-hl" aria-hidden="true" data-slot="hl"></pre>
                <pre class="ed-marks" aria-hidden="true" data-slot="marks"></pre>
                <textarea id="${idp}-ta" class="ed-ta" aria-labelledby="${idp}-cap" aria-describedby="${idp}-keys" spellcheck="false" autocapitalize="off" autocomplete="off" autocorrect="off" wrap="off" aria-keyshortcuts="Control+Enter Meta+Enter Control+BracketRight Control+BracketLeft Escape"></textarea>
              </div>
            </div>
          </div>
          ${toolbar === "full" ? `<div class="stdin-wrap" id="${idp}-stdin-wrap" ${ed.showInput ? "" : "hidden"}>
            <label for="${idp}-stdin">input, read by STDIN.gets</label>
            <textarea id="${idp}-stdin" class="stdin" rows="3" spellcheck="false" wrap="off">${esc(ed.stdin)}</textarea>
          </div>` : ""}
        </div>
        <section class="pane-output out" aria-labelledby="${idp}-out-h" data-out="${idp}">
          <div class="out-head"><h2 id="${idp}-out-h">output</h2><p class="status" role="status" aria-live="polite" data-slot="status"></p></div>
          <div class="out-body" data-slot="body"></div>
          ${tour ? `<div data-slot="check"></div>` : ""}
          <div data-slot="explain"></div>
        </section>
      </div>
    </div>
    <p class="small keys" id="${idp}-keys">Ctrl or Cmd with Enter runs. Ctrl ] indents, Ctrl [ outdents. Tab leaves the editor; Escape goes to the buttons. <button type="button" class="linkish" data-act="keymap">All keys</button></p>`;
  }

  function streamHTML(label, text, truncated, idp, which) {
    const empty = !text;
    return `<div class="stream ${which}">
      <h3 id="${idp}-${which}">${label}${truncated ? ` <span class="flag">truncated at ${D.limits.output_bytes.toLocaleString("en")} bytes</span>` : ""}</h3>
      ${empty ? `<p class="none">Nothing on ${label.toLowerCase()}.</p>` : `<pre tabindex="0" aria-labelledby="${idp}-${which}">${esc(text)}${truncated ? `<span class="cut">\n[the runner stopped reading here]</span>` : ""}</pre>`}
    </div>`;
  }

  function diagList(r, idp) {
    if (!r.diagnostics) return "";
    return `<div class="diags"><h3 id="${idp}-dg">Diagnostics</h3><ol aria-labelledby="${idp}-dg">` + r.diagnostics.map((d) => {
      const [line1, ...rest] = d.message.split("\n");
      return `<li>${nokta}<div><p class="msg">${esc(line1)}</p>${rest.join("\n").trim() ? `<pre class="more">${esc(rest.join("\n").trim())}</pre>` : ""}
        <button type="button" class="loc" data-act="goto" data-line="${d.line}" data-col="${d.column}">main.iyi:${d.line}:${d.column}</button>
        ${(d.spec || []).length ? `<span class="spec-ref">SPEC ${d.spec.map(esc).join(", ")}</span>` : ""}</div></li>`;
    }).join("") + `</ol></div>`;
  }

  function bodyHTML(ed, idp) {
    if (ed.problem) {
      const p = ed.problem;
      const retry = p.retry_after != null ? (p.code === "daily-budget-exhausted"
        ? `<p class="retry">Retry-After: ${p.retry_after} seconds. Runs come back at 00:00 UTC.</p>`
        : `<p class="retry">Retry-After: ${p.retry_after} ${p.retry_after === 1 ? "second" : "seconds"}. <span data-slot="countdown"></span></p>`) : "";
      return `<div class="problem" data-code="${p.code}">
        <p class="p-code"><span class="p-status">${p.status}</span> <a href="#/problems/${p.code}">${p.code}</a></p>
        <h3>${esc(p.title)}</h3>
        <p>${esc(p.meaning)}</p>${retry}
        <p class="p-fix">${esc(p.fix)}</p>
        ${p.code === "rate-limited" ? `<p class="bucket-note">Runs in hand: <span data-slot="tokens"></span> of ${D.limits.bucket}.</p>` : ""}
        <details class="raw"><summary>The answer as JSON</summary><pre tabindex="0">${esc(JSON.stringify({ type: `${D.base}/problems/${p.code}`, title: p.title, status: p.status, detail: p.meaning, ...(p.retry_after != null ? { retry_after: p.retry_after } : {}) }, null, 2))}</pre></details>
      </div>`;
    }
    const res = ed.result;
    if (!res) {
      if (ed.origin === "shared") return `<p class="quiet">Loaded from a shared link. Nothing has run: read it, then press Run.</p>`;
      if (ed.origin === "recorded") return `<p class="quiet">Not run yet. Press Run, or Ctrl Enter in the editor.</p>`;
      return `<p class="quiet">Edited since the last run. Press Run, or Ctrl Enter in the editor.</p>`;
    }
    if (res.kind === "notrecorded") {
      return `<div class="notrec"><h3>Not recorded in this mock</h3>
        <p>The real page sends this program to the runner and shows what it prints. This mock only holds programs it recorded from iyi ${esc(D.version)}: the examples, the tour steps and their fixes.</p>
        <p>The request it would send:</p><pre tabindex="0" class="curl">${esc(curlFor(ed, res.mode))}</pre>
        <p><button type="button" data-act="restore">Put back the last recorded program</button></p></div>`;
    }
    const r = res.r;
    if (res.mode === "format") {
      return `<p class="quiet">${res.changed ? "The editor now holds the formatted program. Run it to see it still prints the same." : "iyi tool format had nothing to change."}</p>`;
    }
    const meta = [];
    if (res.mode === "check" || res.mode === "explain") {
      meta.push(["Mode", res.mode], ["Exit", r.check_exit]);
    } else {
      meta.push(["Phase", r.phase], ["Exit", r.exit_code == null ? "none" : r.exit_code]);
      if (r.signal) meta.push(["Signal", r.signal]);
      meta.push(["Compile", fmtS(r.duration_ms.compile)]);
      if (r.phase === "run") meta.push(["Run", fmtS(r.duration_ms.run)]);
    }
    let provenance;
    if (res.kind === "recorded") provenance = `Recorded with ${esc(D.compiler)}`;
    else if (res.cached) provenance = `Cached: this exact program ran at ${esc(res.ran_at)}. <button type="button" class="linkish" data-act="fresh">Run it fresh</button>`;
    else provenance = res.mode === "run" ? `Ran just now, at ${esc(res.ran_at)}` : res.mode === "explain" ? "Checked and explained just now. Explain never runs the program." : "Checked just now. Check never runs the program.";
    const showStreams = res.mode === "run";
    return `<dl class="meta">${meta.map(([k, v]) => `<div><dt>${k}</dt><dd>${esc(v)}</dd></div>`).join("")}</dl>
      <p class="prov">${provenance}</p>
      ${showStreams && r.timed_out ? `<p class="limit-note">The runner killed the program when the ${D.limits.wall_ms / 1000} second wall clock ran out. Everything it printed before then is below.</p>` : ""}
      ${showStreams && r.stdout_truncated ? `<p class="limit-note">The program printed more than ${D.limits.output_bytes.toLocaleString("en")} bytes. The runner kept the first ${D.limits.output_bytes.toLocaleString("en")} and stopped the program.</p>` : ""}
      ${showStreams ? streamHTML("Stdout", r.stdout, r.stdout_truncated, idp, "stdout") : ""}
      ${showStreams && (r.stderr || r.phase === "run") ? streamHTML("Stderr", r.stderr, r.stderr_truncated, idp, "stderr") : ""}
      ${ed.explain ? "" : diagList(r, idp)}
      ${res.mode !== "run" && !r.diagnostics ? `<p class="quiet">The type check found nothing to say.</p>` : ""}`;
  }

  function explainHTML(ed) {
    const x = ed.explain;
    if (!x) return "";
    if (x.clean) return `<div class="explain"><h3 tabindex="-1">Explained</h3><p>The compiler has nothing to correct in this program.</p></div>`;
    return `<div class="explain"><h3 tabindex="-1">Explained</h3>` + x.diagnostics.map((d, i) => {
      const [line1, ...rest] = d.message.split("\n");
      const ctx = /^instantiating /.test(line1);
      const src = ed.source.split("\n");
      const line = src[d.line - 1] ?? "";
      let fix = "";
      if (d.suggested_edit) {
        const e = d.suggested_edit;
        const after = (line.slice(0, e.column - 1) + e.replacement + line.slice(e.column - 1 + e.size)).split("\n");
        fix = `<div class="fix"><p class="fix-h">The compiler suggests</p>
          <pre class="diff" tabindex="0" aria-label="Suggested edit at line ${d.line}"><span class="del">- ${esc(line)}</span>\n${after.map((l) => `<span class="add">+ ${esc(l)}</span>`).join("\n")}</pre>
          ${d.fixed_source ? `<button type="button" class="b-apply" data-act="apply" data-i="${i}">Apply the fix</button>` : ""}</div>`;
      }
      const specs = d.spec_sections.length
        ? d.spec_sections.map((s) => `<div class="spec"><p class="spec-h">SPEC ${esc(s.id)}, ${esc(s.title)}</p><blockquote>${esc(s.excerpt)}</blockquote><a href="${esc(s.url)}">Read ${esc(s.id)} in SPEC.md at v${esc(D.version)}</a></div>`).join("")
        : ctx ? "" : `<p class="spec-none">The compiler cites no SPEC section for this one.</p>`;
      const guides = d.spec_sections.length ? `<p class="spec-none">No guide chapter lists ${esc(d.spec_sections.map((s) => s.id).join(", "))} yet.</p>` : "";
      return `<article class="ex-item${ctx ? " ctx" : ""}">
        <p class="where"><button type="button" class="loc" data-act="goto" data-line="${d.line}" data-col="${d.column}">main.iyi:${d.line}:${d.column}</button>${ctx ? " the call that led here" : ""}</p>
        <p class="msg">${esc(line1)}</p>${rest.join("\n").trim() ? `<pre class="more">${esc(rest.join("\n").trim())}</pre>` : ""}
        ${fix}${specs}${guides}</article>`;
    }).join("") + `</div>`;
  }

  function checkHTML(ed, step) {
    const c = ed.check;
    if (!c) return `<p class="goal-wait">The check runs when you press Run and check.</p>`;
    if (c.passed) return `<div class="verdict pass">${nokta}<div><p class="v-h">Passed</p><p>The output matches the goal exactly.</p>${step.next ? `<p><a href="#/tour/${step.next}">Next step</a></p>` : `<p><a href="#/tour">Back to the tour</a>: that was the last step.</p>`}</div></div>`;
    if (!c.firstDiff) return `<div class="verdict"><div><p class="v-h">Not yet</p><p>The program has to compile and run before the output can match.</p></div></div>`;
    return `<div class="verdict"><div><p class="v-h">Not yet</p><p>Line ${c.firstDiff.line} of the output differs.</p>
      <dl class="cmp"><div><dt>Wanted</dt><dd><code>${esc(c.firstDiff.want)}</code></dd></div><div><dt>Got</dt><dd><code>${esc(c.firstDiff.got)}</code></dd></div></dl></div></div>`;
  }

  // Paint everything that depends on the editor state.
  function paint(root, ed, o = {}) {
    if (!root) return;
    const idp = root.dataset.idp;
    const sheet = $(".ed-sheet", root);
    const ta = $(".ed-ta", root);
    if (o.rebuildEditor && ta.value !== ed.source) ta.value = ed.source;
    paintEditor(root, ed);
    $("[data-slot=state]", sheet).textContent = o.running ? "Running" : stateWord(ed);
    const out = $(".out", root);
    const status = $("[data-slot=status]", out);
    const body = $("[data-slot=body]", out);
    if (o.running) {
      body.innerHTML = `<p class="running">Running...</p>`;
      status.textContent = "Running";
    } else {
      body.innerHTML = bodyHTML(ed, idp);
      const p = ed.problem;
      status.textContent = p ? (p.code === "daily-budget-exhausted" ? "Budget spent. Runs come back at 00:00 UTC."
        : `${p.title}. ${p.retry_after != null ? `Try again in ${p.retry_after} ${p.retry_after === 1 ? "second" : "seconds"}.` : ""}`) : statusFor(ed.result);
    }
    $("[data-slot=explain]", out).innerHTML = o.running ? "" : explainHTML(ed);
    const ck = $("[data-slot=check]", out);
    if (ck && root.step) ck.innerHTML = checkHTML(ed, root.step);
    paintBucket();
    startCountdown(root, ed);
    if (root.onPaint) root.onPaint();
  }
  function paintRunning(root, ed, ms) {
    const p = $(".running", root);
    if (!p || reduced()) return;
    p.textContent = ms > 2000 ? `Running... ${Math.floor(ms / 1000)} s. After a quiet spell the first run also starts the sandbox.` : "Running...";
  }
  let cdTimer = null;
  function startCountdown(root, ed) {
    clearInterval(cdTimer);
    const slot = $("[data-slot=countdown]", root);
    if (!slot || !ed.problem || ed.problem.retry_after == null) return;
    const end = ed.problem.at + ed.problem.retry_after * 1000;
    const tick = () => {
      const left = Math.ceil((end - Date.now()) / 1000);
      slot.textContent = left > 0 ? `About ${left} s left.` : "You can run again now.";
      if (left <= 0) clearInterval(cdTimer);
    };
    tick();
    cdTimer = setInterval(tick, 1000);
  }
  function paintBucket() {
    refill();
    for (const el of $$("[data-slot=tokens]")) el.textContent = String(S.tokens);
  }

  function paintEditor(root, ed) {
    const hl = $("[data-slot=hl]", root);
    const marks = $("[data-slot=marks]", root);
    const gutter = $("[data-slot=gutter]", root);
    const src = ed.source;
    const lines = src.split("\n");
    hl.innerHTML = lex(src) + "\n";
    // The red marks sit on the same grid as the text, in their own layer.
    const res = ed.result;
    const r = res && res.r && res.mode !== "format" && res.kind !== "notrecorded" && recordFor(ed.source, ed.stdin) === res.programId ? res.r : null;
    const diags = r && r.diagnostics ? r.diagnostics.filter((d) => !/^instantiating /.test(d.message)) : [];
    const byLine = {};
    for (const d of diags) (byLine[d.line] ||= []).push(d);
    marks.innerHTML = lines.map((l, i) => {
      const ds = byLine[i + 1];
      if (!ds) return esc(l);
      const d = ds[0];
      let size = d.size;
      if (!size) { const m = /^[\w"'@:.]+/.exec(l.slice(d.column - 1)); size = m ? m[0].length : 1; }
      const a = d.column - 1, b = Math.min(l.length, a + size);
      return esc(l.slice(0, a)) + `<span class="mk">${esc(l.slice(a, b) || " ")}</span>` + esc(l.slice(b));
    }).join("\n") + "\n";
    gutter.innerHTML = lines.map((_, i) => byLine[i + 1] ? `<span class="g-err">${nokta}<span class="visually-hidden">error on line </span>${i + 1}</span>` : `<span>${i + 1}</span>`).join("");
    const longest = lines.reduce((m, l) => Math.max(m, l.length), 0);
    $(".ed", root).style.setProperty("--lines", lines.length);
    $(".ed", root).style.setProperty("--cols", longest + 2);
  }

  function mountEditor(root, ed, opts = {}) {
    const ta = $(".ed-ta", root);
    ta.value = ed.source;
    paint(root, ed);
    const stdin = $(".stdin", root);
    ta.addEventListener("input", () => {
      ed.source = ta.value; ed.origin = "edited"; ed.result = null; ed.explain = null; ed.problem = null; ed.check = null;
      paintEditor(root, ed);
      $("[data-slot=state]", root).textContent = "Edited";
      $("[data-slot=body]", root).innerHTML = bodyHTML(ed, root.dataset.idp);
      $("[data-slot=explain]", root).innerHTML = "";
      const ck = $("[data-slot=check]", root); if (ck && root.step) ck.innerHTML = checkHTML(ed, root.step);
      if (root.onPaint) root.onPaint();
    });
    if (stdin) stdin.addEventListener("input", () => { ed.stdin = stdin.value; ed.result = null; $("[data-slot=state]", root).textContent = "Edited"; if (root.onPaint) root.onPaint(); });
    ta.addEventListener("keydown", (e) => {
      const mod = e.ctrlKey || e.metaKey;
      if (mod && e.key === "Enter") { e.preventDefault(); opts.run(); return; }
      if (e.key === "Escape") { e.preventDefault(); $(".bar button", root).focus(); return; }
      if (e.ctrlKey && (e.key === "]" || e.key === "[")) { e.preventDefault(); indent(ta, e.key === "]"); return; }
      if (e.key === "Enter" && !mod && !e.shiftKey && !e.altKey) {
        e.preventDefault();
        const before = ta.value.slice(0, ta.selectionStart);
        const line = before.slice(before.lastIndexOf("\n") + 1);
        insert(ta, "\n" + /^\s*/.exec(line)[0]);
      }
    });
    root.addEventListener("click", (e) => {
      const b = e.target.closest("button[data-act]");
      if (!b || !root.contains(b)) return;
      const a = b.dataset.act;
      if (a === "run") opts.run();
      else if (a === "fresh") act(ed, "run", { root, fresh: true, expect: opts.expect });
      else if (a === "check") act(ed, "check", { root });
      else if (a === "format") act(ed, "format", { root });
      else if (a === "explain") act(ed, "explain", { root });
      else if (a === "share") share(ed);
      else if (a === "keymap") openDialog("keymap");
      else if (a === "input") {
        ed.showInput = !ed.showInput;
        b.setAttribute("aria-expanded", String(ed.showInput));
        $(".stdin-wrap", root).hidden = !ed.showInput;
        if (ed.showInput) $(".stdin", root).focus();
      } else if (a === "goto") gotoLoc(ta, +b.dataset.line, +b.dataset.col);
      else if (a === "apply") {
        const d = ed.explain.diagnostics[+b.dataset.i];
        ed.source = d.fixed_source; ed.origin = "edited"; ed.result = null; ed.explain = null; ed.check = null;
        ta.value = ed.source;
        paint(root, ed);
        $("[data-slot=status]", root).textContent = `Fix applied at line ${d.line}. Run it to see.`;
        gotoLoc(ta, d.line, d.column);
      } else if (a === "restore") {
        const id = ed.programId; const r = R[id];
        ed.source = r.source; ed.stdin = r.stdin || ""; ed.origin = "recorded"; ed.result = recordedResult(id); ed.explain = null;
        ta.value = ed.source; if (stdin) stdin.value = ed.stdin;
        paint(root, ed);
      } else if (opts.extra && opts.extra[a]) opts.extra[a](b);
    });
  }
  function insert(ta, text) {
    ta.focus();
    if (!document.execCommand("insertText", false, text)) {
      ta.setRangeText(text, ta.selectionStart, ta.selectionEnd, "end");
      ta.dispatchEvent(new Event("input"));
    }
  }
  function indent(ta, more) {
    const v = ta.value;
    const s = v.lastIndexOf("\n", ta.selectionStart - 1) + 1;
    let e = v.indexOf("\n", ta.selectionEnd); if (e < 0) e = v.length;
    const next = v.slice(s, e).split("\n").map((l) => more ? "  " + l : l.replace(/^ {1,2}/, "")).join("\n");
    ta.setSelectionRange(s, e);
    insert(ta, next);
    ta.setSelectionRange(s, s + next.length);
  }
  function gotoLoc(ta, line, col) {
    const lines = ta.value.split("\n");
    let pos = 0;
    for (let i = 0; i < line - 1 && i < lines.length; i++) pos += lines[i].length + 1;
    pos += Math.max(0, col - 1);
    ta.focus();
    ta.setSelectionRange(pos, pos);
  }

  // ---------------------------------------------------------- share links
  const b64url = (bytes) => btoa(String.fromCharCode(...bytes)).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
  const unb64url = (s) => Uint8Array.from(atob(s.replace(/-/g, "+").replace(/_/g, "/")), (c) => c.charCodeAt(0));
  async function pipe(bytes, stream) {
    const out = await new Response(new Blob([bytes]).stream().pipeThrough(stream)).arrayBuffer();
    return new Uint8Array(out);
  }
  async function encodeShare(src) { return "#src=v1." + b64url(await pipe(new TextEncoder().encode(src), new CompressionStream("deflate-raw"))); }
  async function decodeShare(h) {
    const m = /^#src=v1\.([A-Za-z0-9_-]+)$/.exec(h);
    if (!m) return null;
    try { return new TextDecoder().decode(await pipe(unb64url(m[1]), new DecompressionStream("deflate-raw"))); } catch { return null; }
  }
  async function share(ed) {
    const frag = await encodeShare(ed.source);
    const url = `${D.base}/${frag}`;
    const dlg = $("#dlg-share");
    const too = url.length > D.limits.share_chars;
    $("[data-slot=share-body]", dlg).innerHTML = too
      ? `<p>This program is too long for a link: ${url.length.toLocaleString("en")} characters, and a share link holds at most ${D.limits.share_chars.toLocaleString("en")}.</p>`
      : `<p>The program lives in the link itself, after the #. It never reaches our server, and opening the link loads the code without running it.</p>
         <label for="share-url">Link, ${url.length.toLocaleString("en")} characters</label>
         <textarea id="share-url" class="copy-src" readonly rows="4">${esc(url)}</textarea>
         <p class="dlg-actions"><button type="button" class="button" data-copy="#share-url">Copy the link</button> <a class="button button--ghost" href="${esc(frag)}" data-close>Open it here</a></p>`;
    openDialog("share");
  }

  // ------------------------------------------------------------- dialogs
  function openDialog(name) {
    const d = $("#dlg-" + name);
    d.showModal();
    const f = $("textarea, button:not(.dlg-x), a", d) || $(".dlg-x", d);
    if (f) f.focus();
  }
  document.addEventListener("click", async (e) => {
    const c = e.target.closest("[data-copy]");
    if (c) {
      const src = $(c.dataset.copy);
      const text = src.value ?? src.textContent;
      let ok = false;
      try { await navigator.clipboard.writeText(text); ok = true; } catch { ok = false; }
      if (!ok) {
        // Inside a sandboxed frame the clipboard refuses: select it instead.
        if (src.select) { src.focus(); src.select(); } else { const rg = document.createRange(); rg.selectNodeContents(src); const s = getSelection(); s.removeAllRanges(); s.addRange(rg); }
      }
      $("#copy-status").textContent = ok ? "Copied." : "Selected. Press Ctrl C or Cmd C to copy.";
      c.dataset.done = ok ? "Copied" : "Selected";
      setTimeout(() => { delete c.dataset.done; }, 2400);
      return;
    }
    const x = e.target.closest("[data-close]");
    if (x) { const d = x.closest("dialog"); if (d) d.close(); }
    const sim = e.target.closest("[data-sim]");
    if (sim) {
      S.simulate = sim.dataset.sim;
      for (const b of $$("[data-sim]")) b.setAttribute("aria-pressed", String(b.dataset.sim === S.simulate));
      $("#sim-label").textContent = S.simulate ? `Next answers: ${S.simulate}` : "Answers normally";
    }
    if (e.target.closest("[data-act=theme]")) cycleTheme();
    if (e.target.closest("[data-act=nav]")) { S.navOpen = !S.navOpen; paintNav(); }
    if (e.target.closest("[data-act=keymap-global]")) openDialog("keymap");
    if (e.target.closest("[data-act=simulate]")) openDialog("simulate");
  });
  document.addEventListener("keydown", (e) => {
    if (e.key === "?" && !e.target.closest("textarea, input, select") && !$("dialog[open]")) { e.preventDefault(); openDialog("keymap"); }
  });

  // --------------------------------------------------------------- theme
  // iyi.dev's switch: dark unless <html> says data-theme="light". The real
  // site remembers the choice; the mock keeps it for this visit.
  function cycleTheme() {
    S.theme = S.theme === "dark" ? "light" : "dark";
    applyTheme();
  }
  function applyTheme() {
    const el = document.documentElement;
    if (S.theme === "light") el.dataset.theme = "light"; else el.removeAttribute("data-theme");
  }
  function paintNav() {
    $("[data-act=nav]").setAttribute("aria-expanded", String(S.navOpen));
    $(".masthead").dataset.open = String(S.navOpen);
  }

  // --------------------------------------------------------- curl & twins
  const jsonStr = (o) => JSON.stringify(o);
  const shq = (s) => "'" + s.replace(/'/g, "'\\''") + "'";
  function curlFor(ed, mode = "run") {
    const body = { source: ed.source };
    if (ed.stdin) body.stdin = ed.stdin;
    return `curl -s ${D.base}/api/v1/${mode} \\\n  -H 'Content-Type: application/json' \\\n  -d ${shq(jsonStr(body))}`;
  }
  function apiResponse(id, mode = "run") {
    const r = R[id];
    return {
      id: D.ids[mode][id], version: D.version, mode, phase: r.phase, exit_code: r.exit_code, signal: r.signal, timed_out: r.timed_out,
      stdout: r.stdout, stderr: r.stderr, stdout_truncated: r.stdout_truncated, stderr_truncated: r.stderr_truncated,
      diagnostics: r.diagnostics, formatted: null, check: null, duration_ms: r.duration_ms, cached: false,
      ran_at: D.recorded_at, limits: { wall_ms: D.limits.wall_ms, output_bytes: D.limits.output_bytes },
    };
  }
  const fence = (lang, body) => "```" + lang + "\n" + body.replace(/\n$/, "") + "\n```";
  const outFence = (r) => `Recorded with ${D.compiler}:\n\n` + fence("output", (r.phase === "run" ? r.stdout : r.stderr) || "(no output)");

  function twin(path) {
    const url = D.base + (path === "/" ? "/" : path);
    const head = (t) => `# ${t}\n\nSource: ${url}\n\n`;
    const parts = path.split("/").filter(Boolean);
    if (path === "/") {
      const ed = S.ws || newEditor("ex/hello");
      const id = recordFor(ed.source, ed.stdin);
      return head("try iyi") + `A place to write iyi and run it on a server, in a confined sandbox. The editor is interactive, so this twin gives the API call that does the same thing.\n\n## The program in the editor\n\n` +
        fence("iyi", ed.source) + "\n\n## Run it\n\n" + fence("sh", curlFor(ed)) + "\n\n" + (id ? outFence(R[id]) + "\n\n" : "") +
        `## More\n\n- [Examples](${D.base}/examples.md)\n- [Tour](${D.base}/tour.md)\n- [API, for agents](${D.base}/api.md)\n- [Limits and privacy](${D.base}/about.md)\n- [llms.txt](${D.base}/llms.txt)\n`;
    }
    if (parts[0] === "examples" && parts[1]) {
      const ex = exBySlug[parts[1]]; if (!ex) return twin("/404");
      const r = R[ex.program];
      return head(ex.title) + ex.line + "\n\n" + fence("iyi", r.source) + "\n\n" + (r.stdin ? "Input:\n\n" + fence("text", r.stdin) + "\n\n" : "") + outFence(r) + "\n\n## Run it\n\n" + fence("sh", curlFor({ source: r.source, stdin: r.stdin })) + "\n";
    }
    if (parts[0] === "examples") {
      return head("Examples") + D.groups.map((g) => `## ${g.title}\n\n${g.line}\n\n` + D.examples.filter((e) => e.group === g.id).map((e) => `- [${e.title}](${D.base}/examples/${e.slug}.md): ${e.line}`).join("\n")).join("\n\n") + "\n";
    }
    if (parts[0] === "tour" && parts[1]) {
      const st = D.tour.find((t) => t.path === parts[1]); if (!st) return twin("/404");
      const r = R[st.start];
      return head(`Step ${st.n}: ${st.title}`) + st.prompt + "\n\n" + st.aside + "\n\n## Starter\n\n" + fence("iyi", r.source) + "\n\n## Goal\n\nThe program prints exactly:\n\n" + fence("output", st.goal) +
        "\n\n## Check it\n\n" + fence("sh", `curl -s ${D.base}/api/v1/run \\\n  -H 'Content-Type: application/json' \\\n  -d ${shq(jsonStr({ source: "<your program>", expect: { stdout: st.goal } }))}`) +
        "\n\n## Answer\n\n" + fence("iyi", R[st.solve].source) + `\n\nLearn more: [${D.chapters[st.chapter]}](${D.guides}/${st.chapter}.md)\n`;
    }
    if (parts[0] === "tour") return head("Tour") + `${D.tour.length} short steps. Each has a starter program and a goal, and passes when the output matches the goal exactly.\n\n` + D.tour.map((t) => `${t.n}. [${t.title}](${D.base}/tour/${t.path}.md): ${first(t.prompt)}`).join("\n") + "\n";
    if (parts[0] === "problems" && parts[1]) {
      const p = D.problems.find((x) => x.code === parts[1]); if (!p) return twin("/404");
      return head(`${p.status} ${p.code}`) + `${p.title}.\n\n${p.meaning}\n\nWhat to do: ${p.fix}\n\n` + fence("json", JSON.stringify({ type: `${D.base}/problems/${p.code}`, title: p.title, status: p.status, detail: p.meaning }, null, 2)) + "\n";
    }
    if (parts[0] === "problems") return head("Problems") + "Every error the API answers is an RFC 9457 problem, `application/problem+json`, and its `type` is a page here.\n\n" + D.problems.map((p) => `- [${p.status} ${p.code}](${D.base}/problems/${p.code}.md): ${p.title}`).join("\n") + "\n";
    if (parts[0] === "api") return D.llmsTxt.replace(/^# .*\n/, head("For agents"));
    if (parts[0] === "about") return head("Limits and privacy") + D.aboutMd;
    return head("Not found") + "There is no page here. Start from " + D.base + "/.\n";
  }

  // --------------------------------------------------------------- views
  // Layouts follow iyi.dev's playground: a page hero with the eyebrow and the
  // mascot, the program list beside the bench, cards and consoles on the bench.
  const twinLink = (p) => `<p class="twin-link"><a href="#${p === "/" ? "/index" : p}.md">This page as Markdown</a>, as <code>${esc(p === "/" ? "/index.md" : p + ".md")}</code> or <code>Accept: text/markdown</code> answers it.</p>`;
  const eyebrow = (label) => `<p class="eyebrow"><img src="${D.img.mascot80}" alt="" width="20" height="19">${esc(label)}</p>`;
  function hero(label, title, lede, { mascot = false, actions = "" } = {}) {
    return `<header class="page-hero"><div class="copytext">${eyebrow(label)}<h1>${title}</h1>${lede ? `<p class="lede">${lede}</p>` : ""}${actions ? `<div class="hero-actions">${actions}</div>` : ""}</div>
      ${mascot ? `<img class="hero-mascot" src="${D.img.mascot}" alt="The iyi mascot: a smiling red heart with yellow gloves, waving" width="210" height="198">` : ""}</header>`;
  }
  const pad2 = (n) => String(n).padStart(2, "0");
  function consoleHTML(id, caption, body, { note = "", copy = true } = {}) {
    return `<div class="console"><div class="console-chrome"><span>${caption}</span>${copy ? `<button type="button" class="copy" data-copy="#${id}">Copy<span class="visually-hidden">: ${caption}</span></button>` : ""}</div>
      <pre tabindex="0" id="${id}">${esc(body)}</pre>${note ? `<p class="console-note">${note}</p>` : ""}</div>`;
  }
  function exampleSide(currentSlug, mode) {
    return `<nav class="pg-side" aria-label="Examples">` + D.groups.map((g) => `<div><b>${g.title}</b><ul>` + D.examples.filter((e) => e.group === g.id).map((e) => mode === "load"
      ? `<li><button type="button" data-act="load" data-ex="${e.slug}" aria-current="${currentSlug === e.slug ? "true" : "false"}">${esc(e.slug)}</button></li>`
      : `<li><a href="#/examples/${e.slug}" aria-current="${currentSlug === e.slug ? "page" : "false"}">${esc(e.slug)}</a></li>`).join("") + `</ul></div>`).join("") +
      `<div><b>New to iyi?</b><ul><li><a href="#/tour/${D.tour[0].path}">start the tour</a></li></ul></div></nav>`;
  }

  function viewPlayground() {
    if (!S.ws) S.ws = newEditor("ex/hello");
    const ed = S.ws;
    const cur = exByProgram[ed.programId];
    return `${hero("Playground", "Write iyi. Run it on our server.", "Type a program, press Run, and the compiler builds it and runs it in a sandbox. Nothing runs until you press Run, and every example below has its output recorded.", { mascot: true })}
    <div class="pg ws" data-idp="ws">
      ${exampleSide(cur && ed.origin !== "shared" ? cur.slug : null, "load")}
      <div class="bench">
        ${editorHTML(ed, "ws", { path: cur && ed.origin === "recorded" ? `programs/${cur.slug}.iyi` : "main.iyi" })}
        <section aria-labelledby="ws-agent-h">
          <h2 id="ws-agent-h" class="visually-hidden">The same run, without a browser</h2>
          ${consoleHTML("ws-curl", "sh · the same run, without a browser", "", { note: `Agents and scripts get everything this page does, with no key and no CAPTCHA. <a href="#/api">Everything for agents</a>` })}
        </section>
      </div>
    </div>`;
  }
  function mountPlayground() {
    const root = $(".ws");
    const ed = S.ws;
    root.onPaint = () => { $("#ws-curl").textContent = curlFor(ed); };
    mountEditor(root, ed, {
      run: () => act(ed, "run", { root }),
      extra: {
        load: (b) => {
          const ex = exBySlug[b.dataset.ex];
          S.ws = newEditor(ex.program);
          render();
          $(".ws .ed-ta").focus();
          $(".ws [data-slot=status]").textContent = `Loaded ${ex.slug}. The output shown is recorded; press Run to run it.`;
        },
      },
    });
  }

  function firstLine(r) {
    const lines = ((r.phase === "run" ? r.stdout : r.stderr) || "").split("\n");
    return (r.phase === "run" ? lines.find((l) => l.trim()) : lines.find((l) => l.startsWith("Error:"))) || "";
  }
  function viewExamples() {
    let n = 0;
    return `${hero("Playground", "Examples", `Programs to change and run again, mistakes to read, and limits to meet on purpose. Every output here was recorded by running the program with ${esc(D.compiler)}.`)}
    <div class="page">
      ${D.groups.map((g, gi) => `<section class="sec" aria-labelledby="g-${g.id}"><div class="sec__head"><span class="num">${pad2(gi + 1)}</span><h2 id="g-${g.id}">${g.title}</h2><p>${g.line}</p></div>
        <ul class="items">${D.examples.filter((e) => e.group === g.id).map((e) => { n++; return `<li${n === 1 ? ` class="lead"` : ""}><span class="num">${n}</span><a class="name" href="#/examples/${e.slug}">${esc(e.slug)}</a><p class="desc">${esc(e.line)}</p><p class="first"><span class="visually-hidden">First line of output: </span>${esc(firstLine(R[e.program]))}</p><a class="open" href="#/" data-open="${e.slug}">Open in the workspace<span class="visually-hidden">: ${esc(e.title)}</span></a></li>`; }).join("")}</ul></section>`).join("")}
      ${twinLink("/examples")}
    </div>`;
  }
  function viewExample(slug) {
    const e = exBySlug[slug]; if (!e) return viewNotFound();
    const r = R[e.program];
    const idx = D.examples.indexOf(e);
    const out = (r.phase === "run" ? r.stdout : r.stderr);
    return `<div class="pg">
      ${exampleSide(slug, "link")}
      <div class="bench">
        <div class="pg-title"><p class="small"><a href="#/examples">Playground · Examples</a> · ${idx + 1} of ${D.examples.length}</p><h1>${esc(slug)}</h1><p class="lede">${esc(e.line)}${e.from ? ` From <code>${esc(e.from)}</code> in the iyi ${esc(D.version)} release, Apache-2.0.` : ""}</p></div>
        <div class="pg-card">
          <div class="source-head"><span class="path">programs/${esc(slug)}.iyi · recorded with iyi ${esc(D.version)}</span><button type="button" class="copy" data-copy="#ex-src">Copy</button></div>
          <div class="panes">
            <div class="pane-listing"><pre class="ed-static" tabindex="0" id="ex-src" aria-label="The program"><code>${lex(r.source)}</code></pre>
              ${r.stdin ? `<div class="stdin-wrap"><span class="micro">input</span><pre tabindex="0">${esc(r.stdin)}</pre></div>` : ""}</div>
            <section class="pane-output" aria-labelledby="rec-h"><div class="out-head"><h2 id="rec-h">recorded output</h2><p class="status">${r.phase === "run" ? `exit ${r.exit_code == null ? "none" : r.exit_code}${r.timed_out ? ", timed out" : ""}${r.stdout_truncated ? ", truncated" : ""}` : "did not compile"}</p></div>
              <div class="out-body"><pre tabindex="0" class="rec">${esc(out.slice(0, 4000))}${out.length > 4000 ? `<span class="cut">\n[${(out.length - 4000).toLocaleString("en")} more bytes on the page]</span>` : ""}</pre>
              ${r.diagnostics ? diagList(r, "exd").replace(/<button[^>]*class="loc"[^>]*>([^<]*)<\/button>/g, "<code>$1</code>") : ""}</div></section>
          </div>
        </div>
        <p class="hero-actions"><a class="button" href="#/" data-open="${e.slug}">Open in the workspace →</a></p>
        ${twinLink("/examples/" + slug)}
      </div>
    </div>`;
  }

  function viewTour() {
    return `${hero("Playground", `A tour of iyi, in ${D.tour.length} short steps.`, "Each step hands you a program and a goal, and passes when the program's output matches the goal exactly. The check looks only at what the program prints, never at how you wrote it.", { actions: `<a class="button" href="#/tour/${D.tour[0].path}">Start with ${esc(D.tour[0].slug)} →</a>` })}
    <div class="page">
      <section class="sec" aria-labelledby="tour-h"><div class="sec__head"><span class="num">01</span><h2 id="tour-h">The steps</h2><p>Progress is kept for this visit only in the mock. The real site keeps it in this browser's storage and sends nothing.</p></div>
        <ol class="items">${D.tour.map((t, i) => `<li${i === 0 ? ` class="lead"` : ""}><span class="num">${t.n}</span><a class="name" href="#/tour/${t.path}"><span class="visually-hidden">Step ${t.n}: </span>${esc(t.slug)}</a><p class="desc">${esc(first(t.prompt))}</p>${S.passed[t.path] ? `<p class="state">passed</p>` : ""}</li>`).join("")}</ol></section>
      ${twinLink("/tour")}
    </div>`;
  }
  function viewStep(path) {
    const i = D.tour.findIndex((t) => t.path === path); if (i < 0) return viewNotFound();
    const st = D.tour[i];
    if (!S.tours[path]) { S.tours[path] = newEditor(st.start); S.tours[path].result = null; S.tours[path].origin = "recorded"; }
    const ed = S.tours[path];
    return `<div class="pg step" data-idp="t${st.n}">
      <nav class="pg-side" aria-label="Tour steps"><div><b>Tour</b><ul>${D.tour.map((t) => `<li><a href="#/tour/${t.path}" aria-current="${t.path === path ? "page" : "false"}">${esc(t.slug)}</a></li>`).join("")}</ul></div></nav>
      <div class="bench">
        <div class="pg-title"><p class="small"><a href="#/tour">Playground · Tour</a> · ${st.n} of ${D.tour.length}</p><h1>${esc(st.slug)}</h1><p class="lede">${esc(st.prompt)}</p></div>
        <div class="goal"><p class="label">goal: the program prints exactly</p><pre tabindex="0">${esc(st.goal)}</pre></div>
        ${editorHTML(ed, "t" + st.n, { path: `tour/${pad2(st.n)}-${st.slug}.iyi`, toolbar: "tour", tour: true })}
        <p class="aside">${esc(st.aside)} The chapter that explains it: <a href="${D.guides}/${st.chapter}">${esc(D.chapters[st.chapter])}</a>.</p>
        <nav class="pager" aria-label="Steps">${i > 0 ? `<a class="button button--ghost" href="#/tour/${D.tour[i - 1].path}">← ${esc(D.tour[i - 1].slug)}</a>` : `<a class="button button--ghost" href="#/tour">← All steps</a>`}${i < D.tour.length - 1 ? `<a class="button button--ghost" href="#/tour/${D.tour[i + 1].path}">${esc(D.tour[i + 1].slug)} →</a>` : ""}</nav>
        ${twinLink("/tour/" + path)}
      </div>
    </div>`;
  }
  function mountStep(path) {
    const st = D.tour.find((t) => t.path === path);
    const ed = S.tours[path];
    const root = $(".step");
    root.step = { next: D.tour[st.n] ? D.tour[st.n].path : null };
    const expect = { stdout: st.goal };
    root.onPaint = () => { if (ed.check && ed.check.passed) S.passed[path] = true; };
    mountEditor(root, ed, {
      run: () => act(ed, "run", { root, expect }),
      expect,
      extra: {
        reset: () => { S.tours[path] = newEditor(st.start); S.tours[path].result = null; render(); $(".step .ed-ta").focus(); },
        solution: () => { const r = R[st.solve]; ed.source = r.source; ed.origin = "edited"; ed.result = null; ed.check = null; ed.explain = null; $(".ed-ta", root).value = ed.source; paint(root, ed); $("[data-slot=status]", root).textContent = "One solution is in the editor. Run and check it."; $(".ed-ta", root).focus(); },
      },
    });
  }

  function viewApi() {
    const hello = apiResponse("ex/hello");
    const mcpList = `curl -s ${D.base}/mcp \\\n  -H 'Content-Type: application/json' \\\n  -H 'Mcp-Method: tools/list' \\\n  -d '${jsonStr({ jsonrpc: "2.0", id: 1, method: "tools/list", params: { _meta: { "io.modelcontextprotocol/protocolVersion": "2026-07-28" } } })}'`;
    const mcpCall = `curl -s ${D.base}/mcp \\\n  -H 'Content-Type: application/json' \\\n  -H 'Mcp-Method: tools/call' \\\n  -H 'Mcp-Name: run_snippet' \\\n  -d '${jsonStr({ jsonrpc: "2.0", id: 2, method: "tools/call", params: { name: "run_snippet", arguments: { source: "puts 6 * 7" }, _meta: { "io.modelcontextprotocol/protocolVersion": "2026-07-28" } } })}'`;
    const blocks = [
      ["run", "sh · run a program", curlFor({ source: R["ex/hello"].source })],
      ["check", "sh · check it without running", `curl -s ${D.base}/api/v1/check \\\n  -H 'Content-Type: application/json' \\\n  -d ${shq(jsonStr({ source: R["err/typo"].source }))}`],
      ["explain", "sh · explain what is wrong", `curl -s ${D.base}/api/v1/explain \\\n  -H 'Content-Type: application/json' \\\n  -d ${shq(jsonStr({ source: R["err/unsafe"].source }))}`],
      ["limits", "sh · ask what your limits are", `curl -s ${D.base}/api/v1/limits`],
      ["twin", "sh · read any page as Markdown", `curl -s -H 'Accept: text/markdown' ${D.base}/tour`],
    ];
    return `${hero("Playground", "For agents", "Everything a person does here, an agent does with <code>curl</code> or an MCP client: no browser, no CAPTCHA, no account, no key. The limits are the same for both, and every refusal says why in JSON.")}
    <div class="page two">
      <div>
        <section aria-labelledby="a-run"><h2 id="a-run">Run code</h2>
          ${blocks.map(([k, t, c]) => `<div class="stack">${consoleHTML("c-" + k, t, c)}</div>`).join("")}
          <h3>What a run answers</h3><p>Keys always in this order, <code>null</code> when they do not apply. This one is the Merhaba example, recorded.</p>
          ${consoleHTML("c-answer", "json · 200 OK", JSON.stringify(hello, null, 2))}
        </section>
        <section aria-labelledby="a-err"><h2 id="a-err">When it says no</h2>
          <p>Every error is an RFC 9457 problem, <code>application/problem+json</code>. Every <code>type</code> is a page, and every page has a Markdown twin. A 429 or 503 carries <code>Retry-After</code>.</p>
          ${consoleHTML("c-problem", "json · 429 Too Many Requests", JSON.stringify({ type: `${D.base}/problems/rate-limited`, title: "Too many runs from you", status: 429, detail: "Your ten runs in hand are used up. One comes back every 6 seconds.", retry_after: 4 }, null, 2))}
          <p class="copy-row"><a href="#/problems">All ${D.problems.length} problems</a></p>
        </section>
        <section aria-labelledby="a-mcp"><h2 id="a-mcp">MCP</h2>
          <p><code>POST ${D.base}/mcp</code>, streamable HTTP, JSON answers, protocol revision 2026-07-28. Clients on 2025-11-25 and 2025-06-18 are answered too. Same limits as the API, same buckets.</p>
          <table class="prose-table"><thead><tr><th scope="col">Tool</th><th scope="col">Takes</th><th scope="col">Answers</th><th scope="col">Note</th></tr></thead><tbody>
          ${D.mcpTools.map((t) => `<tr><th scope="row"><code>${t.name}</code></th><td><code>${esc(t.input)}</code></td><td>${esc(t.output)}</td><td>${esc(t.note)}</td></tr>`).join("")}</tbody></table>
          ${consoleHTML("c-mcp1", "sh · list the tools", mcpList)}
          <div class="stack">${consoleHTML("c-mcp2", "sh · run a snippet", mcpCall)}</div>
        </section>
      </div>
      <div>
        <section aria-labelledby="a-ep"><h2 id="a-ep">Endpoints</h2>
          <ul class="endpoints">${D.api.map(([m, p, w]) => `<li><span class="m m-${m.toLowerCase()}">${m}</span> <code>${esc(p)}</code><span>${esc(w)}</span></li>`).join("")}</ul>
          <p class="small">Only <code>application/json</code> is accepted. Every answer carries <code>RateLimit-Limit</code>, <code>RateLimit-Remaining</code> and <code>RateLimit-Reset</code>. The whole surface is in <code>/openapi.json</code>, OpenAPI 3.1.</p>
        </section>
        <section aria-labelledby="a-twin"><h2 id="a-twin">Every page in Markdown</h2>
          <p>Add <code>.md</code> to any path, or send <code>Accept: text/markdown</code>. The two answers are the same bytes. A page that only makes sense in a browser, like the editor, documents the API call instead.</p>
          <p><a href="#/api.md">This page's twin</a>. <a href="#/index.md">The workspace's twin</a>.</p>
        </section>
        <section aria-labelledby="a-llms"><h2 id="a-llms">llms.txt</h2>
          <p>Where to start, for a model. Also <code>/llms-full.txt</code>, <code>/sitemap.xml</code> and <code>/robots.txt</code>.</p>
          ${consoleHTML("c-llms", "llms.txt", D.llmsTxt)}
        </section>
      </div>
    </div>
    ${twinLink("/api")}`;
  }

  function viewAbout() {
    return `${hero("Playground", "Limits and privacy", "Your program runs on our server, not in your browser. Here is what it can do there, how much of it everyone gets, and what we keep.")}
    <div class="page about">
      ${D.aboutHtml}
      <section class="about-sec" aria-labelledby="ab-now"><h2 id="ab-now">Your bucket right now</h2><p>In this mock: <span data-slot="tokens"></span> of ${D.limits.bucket} runs in hand. Press Run eleven times in a row in the workspace and the eleventh answers <a href="#/problems/rate-limited">rate-limited</a>.</p></section>
      ${twinLink("/about")}
    </div>`;
  }

  function viewProblems() {
    return `${hero("Playground", "Problems", "Every error the API answers is one of these, as <code>application/problem+json</code>. The workspace shows the same ones in words.")}
    <div class="page">
      <table class="prose-table"><thead><tr><th scope="col">Status</th><th scope="col">Code</th><th scope="col">Means</th></tr></thead><tbody>
      ${D.problems.map((p) => `<tr><td><code>${p.status}</code></td><th scope="row"><a href="#/problems/${p.code}"><code>${p.code}</code></a></th><td>${esc(p.title)}</td></tr>`).join("")}</tbody></table>
      ${twinLink("/problems")}
    </div>`;
  }
  function viewProblem(code) {
    const p = D.problems.find((x) => x.code === code); if (!p) return viewNotFound();
    return `${hero(`Problem · ${p.status}`, esc(p.title), esc(p.meaning))}
    <div class="page">
      <p class="small"><a href="#/problems">All problems</a> · <code>${p.code}</code></p>
      <section aria-labelledby="pr-do"><h2 id="pr-do">What to do</h2><p>${esc(p.fix)}</p></section>
      <section aria-labelledby="pr-json"><h2 id="pr-json">As the API answers it</h2>${consoleHTML("pr-body", `json · ${p.status}`, JSON.stringify({ type: `${D.base}/problems/${p.code}`, title: p.title, status: p.status, detail: p.meaning }, null, 2))}</section>
      ${twinLink("/problems/" + code)}
    </div>`;
  }
  function viewTwin(path) {
    const md = twin(path);
    return `${hero("Markdown twin", `<code>${esc(path === "/" ? "/index.md" : path + ".md")}</code>`, `What <code>GET ${esc(path === "/" ? "/index.md" : path + ".md")}</code> answers, <code>Content-Type: text/markdown; charset=utf-8</code>. A request for <code>${esc(path)}</code> with <code>Accept: text/markdown</code> gets the same bytes.`, { actions: `<a class="button button--ghost" href="#${path}">← Back to the page</a>` })}
    <div class="page twin">${consoleHTML("twin-md", "text/markdown", md)}</div>`;
  }
  function viewNotFound() {
    return `${hero("Playground", "No page here", "Nothing lives at this address.", { actions: `<a class="button" href="#/">Go to the workspace →</a>` })}`;
  }

  // -------------------------------------------------------------- router
  const NAV = [["#/", (p) => p === "/"], ["#/examples", (p) => p.startsWith("/examples")], ["#/tour", (p) => p.startsWith("/tour")], ["#/api", (p) => p.startsWith("/api")], ["#/about", (p) => p.startsWith("/about")]];
  async function render() {
    let h = location.hash || "#/";
    if (h.startsWith("#src=")) {
      if (h !== S.consumedShare) {
        const src = await decodeShare(h);
        if (src != null) {
          S.ws = { source: src, stdin: "", origin: "shared", programId: recordFor(src, "") || "ex/hello", result: null, explain: null, problem: null, status: "", showInput: false, check: null };
        }
        S.consumedShare = h;
      }
      // A sandboxed frame may refuse to rewrite its URL; the page still works.
      try { history.replaceState(null, "", "#/"); } catch { /* keep the #src= address */ }
      h = "#/";
    }
    let path = h.slice(1).split("?")[0] || "/";
    if (path === "/index.md") path = "/.md";
    const isTwin = path.endsWith(".md");
    const base = isTwin ? (path === "/.md" ? "/" : path.slice(0, -3)) : path;
    const parts = base.split("/").filter(Boolean);
    let html, title, mount = null;
    if (isTwin) { html = viewTwin(base); title = "Markdown twin"; }
    else if (base === "/") { html = viewPlayground(); title = "Playground"; mount = mountPlayground; }
    else if (parts[0] === "examples" && parts[1]) { html = viewExample(parts[1]); title = exBySlug[parts[1]]?.title || "Not found"; }
    else if (parts[0] === "examples") { html = viewExamples(); title = "Examples"; }
    else if (parts[0] === "tour" && parts[1]) {
      const st = D.tour.find((t) => t.path === parts[1]);
      html = viewStep(parts[1]); title = st?.title || "Not found";
      if (st) mount = () => mountStep(parts[1]);
    }
    else if (parts[0] === "tour") { html = viewTour(); title = "Tour"; }
    else if (parts[0] === "api") { html = viewApi(); title = "For agents"; }
    else if (parts[0] === "about") { html = viewAbout(); title = "Limits and privacy"; }
    else if (parts[0] === "problems" && parts[1]) { html = viewProblem(parts[1]); title = parts[1]; }
    else if (parts[0] === "problems") { html = viewProblems(); title = "Problems"; }
    else { html = viewNotFound(); title = "Not found"; }
    const main = $("#main");
    main.innerHTML = html;
    main.dataset.route = isTwin ? "twin" : (parts[0] || "playground");
    document.title = `${title}: Playground: iyi`;
    for (const [href, match] of NAV) {
      const a = $(`.subnav a[href="${href}"]`);
      if (a) a.setAttribute("aria-current", !isTwin && match(base) ? "page" : "false");
    }
    $("#twin-foot").href = "#" + (base === "/" ? "/index" : base) + ".md";
    $("#twin-foot").textContent = (base === "/" ? "/index" : base) + ".md";
    if (mount) mount();
    paintBucket();
    S.navOpen = false; paintNav();
    // Move focus to the page's heading on navigation, not on first load.
    if (S.lastHash && S.lastHash !== location.hash) {
      const h1 = $("#main h1");
      if (h1) { h1.setAttribute("tabindex", "-1"); h1.focus({ preventScroll: true }); }
      window.scrollTo(0, 0);
    }
    S.lastHash = location.hash;
  }
  // "Open in the playground" links carry the example to load.
  document.addEventListener("click", (e) => {
    const a = e.target.closest("a[data-open]");
    if (a) S.ws = newEditor(exBySlug[a.dataset.open].program);
  }, true);
  window.addEventListener("hashchange", render);
  setInterval(paintBucket, 1000);
  applyTheme();
  render();
})();
