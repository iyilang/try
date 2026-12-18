// Agent smoke: the sitemap, every page's Markdown twin, llms.txt links, and the
// problem types all resolve. CI-only (Node is never in an image). It reads the
// front and never posts a program, so it runs no code.
const base = process.argv[2];
if (!base) {
  console.error("usage: node tools/agent-smoke.mjs BASE_URL");
  process.exit(2);
}

let failures = 0;
const fail = (msg) => { failures += 1; console.error("FAIL " + msg); };

async function get(url, accept) {
  const res = await fetch(url, accept ? { headers: { Accept: accept } } : {});
  return { status: res.status, type: res.headers.get("content-type") || "", body: await res.text() };
}

const sitemap = (await get(base + "/sitemap.xml")).body;
const locs = [...sitemap.matchAll(/<loc>([^<]+)<\/loc>/g)].map((m) => m[1].replace(base, ""));
if (locs.length === 0) fail("sitemap lists no pages");

for (const path of locs) {
  const negotiated = await get(base + path, "text/markdown");
  const twin = await get(base + (path === "/" ? "/index.md" : path + ".md"));
  if (twin.status !== 200) fail(`twin of ${path} answers ${twin.status}`);
  if (!twin.type.startsWith("text/markdown")) fail(`twin of ${path} is ${twin.type}`);
  if (negotiated.body !== twin.body) fail(`negotiated Markdown of ${path} differs from its .md twin`);
}

const llms = (await get(base + "/llms.txt")).body;
const links = [...llms.matchAll(/\]\((https?:\/\/[^)]+)\)/g)].map((m) => m[1]);
for (const link of links) {
  if (!link.startsWith(base)) continue; // other origins are checked by their own smoke
  const res = await get(link);
  if (res.status !== 200) fail(`llms.txt link ${link} answers ${res.status}`);
}

const problemTypes = new Set();
for (const path of locs.filter((p) => p.startsWith("/problems/"))) problemTypes.add(path);
for (const path of problemTypes) {
  const res = await get(base + path);
  if (res.status !== 200) fail(`problem type page ${path} answers ${res.status}`);
}

// Every asset a page names resolves: the kit's stylesheets, scripts, fonts and
// icons under /chrome, and the site's own under /assets, then whatever those
// stylesheets name in turn. A file the front does not serve answers the 404 page,
// which is HTML, so a stylesheet the kit's head names but the front forgot breaks
// every page without any other check noticing.
const assets = new Set();
const pending = [];
const note = (ref, from) => {
  const url = new URL(ref, from);
  if (url.origin !== new URL(base).origin) return;
  if (!url.pathname.startsWith("/chrome/") && !url.pathname.startsWith("/assets/")) return;
  if (assets.has(url.pathname)) return;
  assets.add(url.pathname);
  pending.push(url.pathname);
};
const home = (await get(base + "/")).body;
for (const [, ref] of home.matchAll(/\b(?:href|src)="([^"]+)"/g)) note(ref, base + "/");
for (const [, list] of home.matchAll(/\bsrcset="([^"]+)"/g)) {
  for (const entry of list.split(",")) note(entry.trim().split(/\s+/)[0], base + "/");
}
while (pending.length > 0) {
  const path = pending.shift();
  const res = await get(base + path);
  if (res.status !== 200) fail(`asset ${path} answers ${res.status}`);
  else if (res.type.startsWith("text/html")) fail(`asset ${path} answers a page, not the file`);
  else if (res.body.length === 0) fail(`asset ${path} is empty`);
  if (res.type.startsWith("text/css")) {
    for (const [, ref] of res.body.matchAll(/url\(\s*['"]?([^'")]+)['"]?\s*\)/g)) note(ref, base + path);
  }
}

const refused = await get(base + "/api/v1/run", null);
if (refused.status !== 405) fail(`GET /api/v1/run answers ${refused.status}, expected 405`);
const type = JSON.parse(refused.body).type;
const typePage = await get(type + ".md");
if (typePage.status !== 200) fail(`problem type ${type} answers ${typePage.status}`);

console.log(`agent smoke: ${locs.length} pages, ${links.length} llms.txt links, ${assets.size} assets, ${failures} failures`);
process.exit(failures === 0 ? 0 : 1);
