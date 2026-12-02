// Builds try-mock.html: one self-contained file, every asset inlined.
//   bun record.mjs   (once, to record real iyi 0.22.0 output into records.json)
//   bun build.mjs
import { readFileSync, writeFileSync } from "node:fs";
import { createHash } from "node:crypto";
import { join } from "node:path";
import * as C from "./src/content.mjs";
const png = (p) => `data:image/png;base64,${b64(p)}`;

const ROOT = import.meta.dir;
const read = (p) => readFileSync(join(ROOT, p), "utf8");
const b64 = (p) => readFileSync(join(ROOT, p)).toString("base64");
const rec = JSON.parse(read("records.json"));
const VERSION = "0.22.0";
if (!rec.compiler.startsWith(`iyi ${VERSION} `)) throw new Error(`records are from ${rec.compiler}`);
const esc = (s) => String(s).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;");

// ---------------------------------------------------------------- fonts
const LATIN = "U+0000-00FF,U+0131,U+0152-0153,U+02BB-02BC,U+02C6,U+02DA,U+02DC,U+0304,U+0308,U+0329,U+2000-206F,U+20AC,U+2122,U+2191,U+2193,U+2212,U+2215,U+FEFF,U+FFFD";
const LATIN_EXT = "U+0100-02BA,U+02BD-02C5,U+02C7-02CC,U+02CE-02D7,U+02DD-02FF,U+1D00-1DBF,U+1E00-1E9F,U+1EF2-1EFF,U+2020,U+20A0-20AB,U+20AD-20C0,U+2113,U+2C60-2C7F,U+A720-A7FF";
const font = (fam, file, style, weight, range, stretch = "") =>
  `@font-face{font-family:"${fam}";font-style:${style};font-weight:${weight};${stretch ? `font-stretch:${stretch};` : ""}font-display:swap;src:url(data:font/woff2;base64,${b64(file)}) format("woff2");unicode-range:${range}}`;
// The faces iyi.dev serves: Mona Sans with its weight and width axes, and
// JetBrains Mono for code and small labels. Both are SIL OFL 1.1.
const MS = "node_modules/@fontsource-variable/mona-sans/files/";
const JB = "node_modules/@fontsource-variable/jetbrains-mono/files/";
const fonts = [
  font("Mona Sans Variable", MS + "mona-sans-latin-standard-normal.woff2", "normal", "200 900", LATIN, "75% 125%"),
  font("Mona Sans Variable", MS + "mona-sans-latin-ext-standard-normal.woff2", "normal", "200 900", LATIN_EXT, "75% 125%"),
  font("JetBrains Mono Variable", JB + "jetbrains-mono-latin-wght-normal.woff2", "normal", "100 800", LATIN),
  font("JetBrains Mono Variable", JB + "jetbrains-mono-latin-ext-wght-normal.woff2", "normal", "100 800", LATIN_EXT),
  font("JetBrains Mono Variable", JB + "jetbrains-mono-latin-wght-italic.woff2", "italic", "100 800", LATIN),
].join("\n");

// --------------------------------------------------------------- images
// The mascot and favicon are copied from iyilang/website (public/), never redrawn.
const img = { mascot: png("assets/mascot.png"), mascot80: png("assets/mascot-80.png"), mascot56: png("assets/mascot-56.png") };
const favicon = png("assets/favicon-32.png");

// ------------------------------------------------------------ result ids
// C-A: id = "r_" + base32(sha256(canonical JSON of {version, mode, source, stdin}))[0..26].
const B32 = "abcdefghijklmnopqrstuvwxyz234567";
function base32(buf) {
  let bits = 0, value = 0, out = "";
  for (const byte of buf) { value = (value << 8) | byte; bits += 8; while (bits >= 5) { out += B32[(value >>> (bits - 5)) & 31]; bits -= 5; } }
  if (bits > 0) out += B32[(value << (5 - bits)) & 31];
  return out;
}
const canonical = (o) => JSON.stringify(Object.fromEntries(Object.keys(o).sort().map((k) => [k, o[k]])));
const resultId = (mode, source, stdin) => "r_" + base32(createHash("sha256").update(canonical({ version: VERSION, mode, source, stdin })).digest()).slice(0, 26);
const ids = { run: {}, check: {}, explain: {} };
for (const [id, r] of Object.entries(rec.programs)) for (const m of Object.keys(ids)) ids[m][id] = resultId(m, r.source, r.stdin || "");

// ---------------------------------------------------------------- tour
const TOUR = C.TOUR.map((t, i) => {
  const n = i + 1;
  const nn = String(n).padStart(2, "0");
  const solve = rec.programs[`tour/${nn}.solve`];
  if (!solve || solve.phase !== "run" || solve.exit_code !== 0) throw new Error(`tour ${nn}: solution did not run`);
  const start = rec.programs[`tour/${nn}.start`];
  if (start.phase === "run" && start.stdout === solve.stdout) throw new Error(`tour ${nn}: starter already passes`);
  return { ...t, n, path: `${nn}-${t.slug}`, start: `tour/${nn}.start`, solve: `tour/${nn}.solve`, goal: solve.stdout };
});

// --------------------------------------------------------------- SPEC
const SPEC = read("iyi/share/iyi/SPEC.md").split("\n");
const specLine = SPEC.findIndex((l) => l.startsWith("### III.13 Unsafe code")) + 1;
if (specLine !== 9399) throw new Error(`III.13 moved: line ${specLine}`);
const ruleAt = SPEC.findIndex((l, i) => i > specLine && l.startsWith("**The rule.**"));
// The rule's sentence and its first three bullets, whole.
const bullets = [];
for (let i = ruleAt + 1; i < SPEC.length && bullets.length <= 3; i++) {
  const l = SPEC[i];
  if (l.startsWith("- ")) bullets.push(l.slice(2));
  else if (/^\s+\S/.test(l) && bullets.length) bullets[bullets.length - 1] += " " + l.trim();
  else if (bullets.length && !l.trim()) break;
}
const excerpt = SPEC[ruleAt].replace(/\*\*/g, "").replace(/\*/g, "") + " " + bullets.slice(0, 3).map((b) => b.replace(/`/g, "")).join(" ") + " and more.";
const spec = { "III.13": { id: "III.13", title: "Unsafe code", excerpt: excerpt.replace(/\s+/g, " ").trim(), url: `${C.SPEC_URL}?plain=1#L${specLine}` } };

// ---------------------------------------------------------------- about
const PROBES = ["runtime-net", "runtime-dns", "runtime-metadata", "runtime-uring", "macro-env", "runtime-proc1env", "runtime-proc1mem", "runtime-kill1", "persist", "scratch-peek", "runtime-rootfs", "bomb-*", "runtime-unshare"];
const aboutHtml = C.ABOUT.map((s) => `<section class="about-sec" aria-labelledby="ab-${s.id}"><h2 id="ab-${s.id}">${esc(s.h)}</h2><div>${s.p.map((p) => `<p>${esc(p)}</p>`).join("")}</div>
  <dl class="notes">${s.notes.map(([k, v]) => `<div><dt>${esc(k)}</dt><dd>${esc(v)}</dd></div>`).join("")}</dl></section>`).join("") +
  `<section class="about-sec" aria-labelledby="ab-proof"><h2 id="ab-proof">What the last deploy proved</h2><div>
  <p>Every deploy sends hostile programs through the public API and fails if any of them gets through. This list shows each probe and what the deployed runner answered.</p>
  <p><strong>Not run yet.</strong> The runner has not been deployed, so there is no result to show. Once it is, each line below says refused, with the error the runner gave.</p></div>
  <ul class="probes">${PROBES.map((p) => `<li><code>${p}</code><span>no result yet</span></li>`).join("")}</ul></section>`;
const aboutMd = C.ABOUT.map((s) => `## ${s.h}\n\n${s.p.join("\n\n")}\n\n${s.notes.map(([k, v]) => `- ${k}: ${v}`).join("\n")}`).join("\n\n") +
  `\n\n## What the last deploy proved\n\nNot run yet. Probes: ${PROBES.join(", ")}.\n`;

// --------------------------------------------------------------- llms.txt
const B = C.BASE;
const llmsTxt = `# try.iyi.dev

> Run iyi programs on a server, in a confined sandbox, from a web page, curl or an MCP client. No account, no key, no CAPTCHA. Every page has a Markdown twin at its path plus .md.

## Run code

- [Run a program](${B}/api.md): curl -s ${B}/api/v1/run -H 'Content-Type: application/json' -d '{"source":"puts 6 * 7"}'
- [OpenAPI 3.1](${B}/openapi.json): every endpoint and schema
- [Limits and privacy](${B}/about.md): per run, per client and for everyone, and what is kept
- [Problems](${B}/problems.md): every error, as application/problem+json, one page each

## MCP

- [MCP endpoint](${B}/mcp): POST, streamable HTTP; tools ${C.MCP_TOOLS.map((t) => t.name).join(", ")}

## Examples

${C.EXAMPLES.map((e) => `- [${e.title}](${B}/examples/${e.slug}.md): ${e.line}`).join("\n")}

## Tour

${TOUR.map((t) => `- [${t.n}. ${t.title}](${B}/tour/${t.path}.md): ${t.prompt.split(". ")[0].replace(/\.$/, "")}.`).join("\n")}

## Optional

- [iyi guides](${C.GUIDES}/llms.txt): the book, chapter by chapter, with runnable cells
- [iyi.dev](https://iyi.dev/llms.txt): the language
`;

// ---------------------------------------------------------------- data
const data = {
  version: VERSION, compiler: rec.compiler, recorded_at: rec.recorded_at.replace(/\.\d+Z$/, "Z"), base: B, guides: C.GUIDES,
  records: rec.programs, ids, examples: C.EXAMPLES, groups: C.GROUPS, tour: TOUR, problems: C.PROBLEMS, simulate: C.SIMULATE,
  api: C.API, mcpTools: C.MCP_TOOLS, limits: C.LIMITS, chapters: C.CHAPTERS, spec, ruleWords: C.RULE_WORDS, llmsTxt, aboutHtml, aboutMd, img,
};

const simulate = C.SIMULATE.map((s) => `<li><button type="button" data-sim="${s.id}" aria-pressed="${s.id === "" ? "true" : "false"}">${esc(s.label)}</button></li>`).join("");

let html = read("src/shell.html")
  .replace("%%FONTS%%", () => fonts)
  .replace("%%STYLE%%", () => read("src/style.css"))
  .replace("%%FAVICON%%", () => favicon)
  .replaceAll("%%MASCOT56%%", () => img.mascot56)
  .replaceAll("%%MASCOT80%%", () => img.mascot80)
  .replace("%%SIMULATE%%", () => simulate)
  .replace("%%DATA%%", () => JSON.stringify(data).replace(/</g, "\\u003c"))
  .replace("%%APP%%", () => read("src/app.js"));

// The Relic handlers go before the last </body>, as the publishing skill asks.
const relic = read("src/relic-handlers.html");
const at = html.lastIndexOf("</body>");
html = html.slice(0, at) + relic + html.slice(at);

for (const bad of ["\u2014", "\u2013", "lorem", "ipsum", "http-equiv", "%%"]) {
  if (html.toLowerCase().includes(bad)) throw new Error(`forbidden text in output: ${JSON.stringify(bad)}`);
}
if (/\b(src|href)="(?!#|data:|https:\/\/)[^"]+"/.test(html.replace(/<script[\s\S]*?<\/script>/g, ""))) throw new Error("a local src or href is left in the markup");
writeFileSync(join(ROOT, "try-mock.html"), html);
console.log(`wrote try-mock.html ${(html.length / 1024).toFixed(0)} KB, ${Object.keys(rec.programs).length} recorded programs, ${TOUR.length} tour steps`);
