// Exercise the real front with loopback-only runner and guides fixtures.
// No provider, sandbox, or external system is contacted.
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { createServer } from 'node:http';
import { setTimeout as delay } from 'node:timers/promises';

const front = process.argv[2];
if (!front) throw new Error('usage: node ci/mcp-smoke.mjs FRONT_BINARY');
let runnerCalls = 0;
let guidesCalls = 0;
let lastGuideLimit;
// Upstream guide requests by kind, so a test can show what did or did not reach the guides.
const hits = { index: 0, chapter: 0, big: 0, search: 0, slow: 0, hang: 0 };
const children = [];
const servers = [];
const server = async (handler) => {
  const s = createServer(handler);
  await new Promise((resolve) => s.listen(0, '127.0.0.1', resolve));
  servers.push(s);
  return `http://127.0.0.1:${s.address().port}`;
};
const json = (res, status, value) => {
  res.writeHead(status, { 'Content-Type': 'application/json' });
  res.end(JSON.stringify(value));
};
const runner = await server(async (req, res) => {
  let body = '';
  for await (const part of req) body += part;
  runnerCalls++;
  const input = JSON.parse(body);
  if (input.source === '__runner_unavailable__') return json(res, 503, {});
  if (input.source === '__hold__') await delay(250);
  json(res, 200, {
    phase: input.mode === 'format' ? 'format' : input.source === 'bad' ? 'compile' : 'run',
    exit_code: input.source === 'bad' ? 1 : 0, signal: null, timed_out: false,
    stdout: input.mode === 'run' ? '2\n' : '', stderr: '', stdout_truncated: false,
    stderr_truncated: false,
    diagnostics: input.source === 'bad' ? [{ file: 'main.iyi', line: 1, column: 1, size: 3, message: 'bad source', spec: ['III.13'] }] : null,
    formatted: input.mode === 'format' ? 'puts 2\n' : null,
    compile_ms: 10, run_ms: 5, compiler: 'iyi 0.22.0'
  });
});
const guides = await server(async (req, res) => {
  guidesCalls++;
  const url = new URL(req.url, 'http://fixture');
  if (url.pathname === '/guides.json') {
    hits.index++;
    return json(res, 200, { parts: [{ id: 'start', title: 'Start', chapters: [
      { slug: 'first-program', title: 'First program', order: 1, summary: 'A program', url: `${guides}/first-program`, markdown_url: `${guides}/first-program.md`, spec: ['III.13'] },
      { slug: 'big-program', title: 'Big program', order: 2, summary: 'A program too large to serve', url: `${guides}/big-program`, markdown_url: `${guides}/big-program.md`, spec: [] },
    ] }] });
  }
  if (url.pathname === '/first-program.md') { hits.chapter++; res.writeHead(200, { 'Content-Type': 'text/markdown' }); return res.end('# First program\n\nIntroduction.\n\n## Output\n\nThe result.\n\n## Next\n\nContinue.\n'); }
  if (url.pathname === '/big-program.md') { hits.big++; res.writeHead(200, { 'Content-Type': 'text/markdown' }); return res.end('# Big program\n\n## Output\n\n' + 'x'.repeat(300 * 1024) + '\n'); }
  if (url.pathname === '/search') {
    const query = url.searchParams.get('q');
    lastGuideLimit = url.searchParams.get('limit');
    if (query === '__slow__') { hits.slow++; await delay(1500); }
    else if (query === '__hang__') { hits.hang++; await delay(4000); if (res.destroyed || res.writableEnded) return; }
    else hits.search++;
    const results = Array.from({ length: Number(lastGuideLimit) }, (_, n) => ({ slug: 'first-program', title: 'First program', heading: 'Output', url: '/first-program#output', snippet: `The result ${n}.` }));
    return json(res, 200, { results });
  }
  json(res, 404, { error: 'not found' });
});
async function startFront(extra = {}) {
  const probe = createServer();
  await new Promise((resolve) => probe.listen(0, '127.0.0.1', resolve));
  const port = probe.address().port;
  await new Promise((resolve) => probe.close(resolve));
  const base = `http://127.0.0.1:${port}`;
  const child = spawn(front, [], { env: { ...process.env, PORT: String(port), PUBLIC_BASE_URL: base, CLIENT_IP_SOURCE: 'fastly-client-ip', RUNNER_AUTH: 'none', RUNNER_URL: runner, GUIDES_URL: guides, ...extra }, stdio: ['ignore', 'pipe', 'pipe'] });
  let logs = '';
  child.stdout.on('data', (v) => { logs += v; });
  child.stderr.on('data', (v) => { logs += v; });
  children.push(child);
  for (let i = 0; i < 100; i++) {
    if (child.exitCode !== null) throw new Error(`front exited ${child.exitCode}: ${logs}`);
    try { if ((await fetch(base + '/health')).ok) return base; } catch {}
    await delay(100);
  }
  throw new Error(`front did not start: ${logs}`);
}
let id = 0;
const modern = '2026-07-28';
async function rpc(base, method, params = {}, { version = modern, ip = '192.0.2.1', headers = {}, omitId = false } = {}) {
  const payload = { jsonrpc: '2.0', ...(omitId ? {} : { id: ++id }), method, params: version === modern ? { ...params, _meta: { 'io.modelcontextprotocol/protocolVersion': version, 'io.modelcontextprotocol/clientCapabilities': {}, 'io.modelcontextprotocol/clientInfo': { name: 'try-smoke', version: '1.0' } } } : params };
  const metadata = version === modern ? { 'MCP-Protocol-Version': version, 'Mcp-Method': method, ...(method === 'tools/call' ? { 'Mcp-Name': params.name } : {}) } : (method === 'initialize' ? {} : { 'MCP-Protocol-Version': version });
  const response = await fetch(base + '/mcp', { method: 'POST', headers: { 'Content-Type': 'application/json', Accept: 'application/json, text/event-stream', 'Fastly-Client-IP': ip, ...metadata, ...headers }, body: JSON.stringify(payload) });
  const text = await response.text();
  let body;
  try { body = text ? JSON.parse(text) : null; } catch { throw new Error(`${method}: expected JSON, got HTTP ${response.status}: ${text.slice(0, 400)}`); }
  return { response, body };
}
async function call(base, name, args, options) {
  const result = await rpc(base, 'tools/call', { name, arguments: args }, options);
  assert.equal(result.response.status, 200, `${name} HTTP status`);
  assert.equal(result.body?.jsonrpc, '2.0');
  assert.ok(result.body.result, `${name} must have a result: ${JSON.stringify(result.body)}`);
  return result;
}
try {
  const base = await startFront();
  const openapi = await (await fetch(base + '/openapi.json')).json();
  const index = await (await fetch(base + '/api/v1')).json();
  assert.equal(index.mcp, base + '/mcp');
  for (const path of ['/mcp', '/mcp/server-card', '/.well-known/ai-catalog.json']) assert.ok(openapi.paths[path], `OpenAPI must describe ${path}`);
  const catalog = await (await fetch(base + '/.well-known/ai-catalog.json')).json();
  assert.equal(catalog.entries[0].url, base + '/mcp/server-card');
  const card = await (await fetch(catalog.entries[0].url)).json();
  assert.equal(card.remotes[0].url, base + '/mcp');
  assert.ok((await (await fetch(base + '/llms.txt')).text()).includes(base + '/mcp'));
  let result = await rpc(base, 'server/discover');
  assert.equal(result.response.status, 200);
  assert.equal(result.body.result.resultType, 'complete');
  assert.ok(result.body.result.supportedVersions.includes(modern));
  assert.equal(result.body.result.cacheScope, 'public');
  result = await rpc(base, 'tools/list');
  assert.equal(result.response.status, 200);
  assert.equal(result.body.result.resultType, 'complete');
  assert.ok(result.body.result.ttlMs > 0);
  assert.equal(result.body.result.cacheScope, 'public');
  const tools = result.body.result.tools;
  const names = tools.map((tool) => tool.name);
  assert.deepEqual(names, ['list_guides', 'read_guide', 'search_guides', 'run_snippet', 'explain_error', 'run', 'check', 'format', 'explain']);
  const schema = openapi.components.schemas.RunRequest;
  const snippet = tools.find((t) => t.name === 'run_snippet').inputSchema;
  assert.deepEqual(Object.keys(snippet.properties).sort(), ['expect', 'mode', 'source', 'stdin', 'version']);
  assert.equal(snippet.additionalProperties, false);
  assert.deepEqual(snippet.properties.mode, { type: 'string', enum: ['run', 'check', 'format'], default: 'run' });
  for (const key of ['source', 'stdin', 'version', 'expect']) assert.deepEqual(snippet.properties[key], schema.properties[key], `run_snippet ${key} differs from OpenAPI`);
  const explained = tools.find((t) => t.name === 'explain_error').inputSchema;
  assert.deepEqual(Object.keys(explained.properties).sort(), ['source', 'version']);
  assert.equal(explained.additionalProperties, false);
  for (const key of ['source', 'version']) assert.deepEqual(explained.properties[key], schema.properties[key], `explain_error ${key} differs from OpenAPI`);
  for (const name of ['run', 'check', 'format', 'explain']) assert.deepEqual(tools.find((t) => t.name === name).inputSchema, schema, `${name} input schema differs from OpenAPI`);
  assert.match(tools.find((t) => t.name === 'run_snippet').description, /untrusted/i);
  assert.equal((await fetch(base + '/mcp')).status, 405);
  assert.equal((await fetch(base + '/mcp')).headers.get('allow'), 'POST');
  result = await rpc(base, 'tools/list', {}, { headers: { 'Mcp-Method': 'tools/call' } });
  assert.equal(result.response.status, 400);
  assert.equal(result.body.error.code, -32020);
  result = await rpc(base, 'tools/call', { name: 'run', arguments: { source: 'x' } }, { headers: { 'Mcp-Name': 'format' } });
  assert.equal(result.response.status, 400);
  assert.equal(result.body.error.code, -32020);
  result = await rpc(base, 'tools/list', {}, { headers: { Origin: 'https://attacker.example' } });
  assert.equal(result.response.status, 403);
  result = await rpc(base, 'tools/call', { name: 'run', arguments: { source: 'puts 1', fresh: true } }, { headers: { 'Mcp-Name': '=?base64?cnVu?=' }, ip: '192.0.2.7' });
  assert.equal(result.body.result.structuredContent.stdout, '2\n', 'base64-encoded name must be decoded');
  for (const version of ['2025-11-25', '2025-06-18']) {
    result = await rpc(base, 'initialize', { protocolVersion: version, capabilities: {}, clientInfo: { name: 'legacy', version: '1' } }, { version });
    assert.equal(result.response.status, 200);
    assert.equal(result.body.result.protocolVersion, version);
    assert.equal(result.response.headers.get('mcp-session-id'), null);
    result = await rpc(base, 'notifications/initialized', {}, { version, omitId: true });
    assert.equal(result.response.status, 202);
    assert.equal(result.body, null);
    assert.equal((await rpc(base, 'ping', {}, { version })).response.status, 200);
    result = await rpc(base, 'tools/list', {}, { version });
    assert.ok(result.body.result.tools.some((tool) => tool.name === 'run_snippet'));
    result = await call(base, 'run_snippet', { source: 'puts 2' }, { version, ip: version === '2025-11-25' ? '192.0.2.8' : '192.0.2.9' });
    assert.equal(result.body.result.structuredContent.stdout, '2\n');
  }
  result = await call(base, 'run_snippet', { source: 'puts 1 + 1' });
  assert.equal(result.body.result.structuredContent.stdout, '2\n');
  assert.equal(result.body.result.content[0].type, 'text');
  result = await call(base, 'explain_error', { source: 'bad' });
  assert.equal(result.body.result.structuredContent.clean, false);
  assert.equal(result.body.result.structuredContent.diagnostics[0].message, 'bad source');
  assert.equal(result.body.result.structuredContent.diagnostics[0].spec_sections[0].id, 'III.13');
  result = await call(base, 'run_snippet', { source: 'puts 1', fresh: true });
  assert.equal(result.body.result.structuredContent.status, 400, 'run_snippet must not accept fresh');
  assert.match(result.body.result.structuredContent.type, /invalid-request$/);
  result = await call(base, 'explain_error', { source: 'puts 1', stdin: 'x' });
  assert.equal(result.body.result.structuredContent.status, 400, 'explain_error must not accept stdin');
  for (const [name, mode] of [['run', 'run'], ['check', 'check'], ['format', 'format'], ['explain', 'explain']]) {
    result = await call(base, name, { source: 'puts 2', fresh: true });
    assert.equal(result.body.result.structuredContent.mode, mode);
  }
  result = await call(base, 'list_guides', {});
  assert.equal(result.body.result.structuredContent.chapters[0].slug, 'first-program');
  await call(base, 'list_guides', {});
  assert.equal(guidesCalls, 1, 'guide index must be cached');
  result = await call(base, 'read_guide', { slug: 'first-program', section: 'output' });
  assert.match(result.body.result.structuredContent.markdown, /The result/);
  assert.doesNotMatch(result.body.result.structuredContent.markdown, /Continue/);
  result = await call(base, 'search_guides', { query: 'output', limit: 3 });
  assert.equal(result.body.result.structuredContent.results[0].heading, 'Output');
  assert.equal(result.body.result.structuredContent.results[0].url, guides + '/first-program#output');
  assert.equal(lastGuideLimit, '3');
  assert.equal(result.body.result.structuredContent.results.length, 3);
  result = await call(base, 'search_guides', { query: 'output', limit: 20 });
  assert.equal(lastGuideLimit, '20');
  assert.equal(result.body.result.structuredContent.results.length, 20);
  result = await call(base, 'search_guides', { query: 'output' });
  assert.equal(lastGuideLimit, '8');
  assert.equal(result.body.result.structuredContent.results.length, 8);
  result = await call(base, 'search_guides', { query: 'output', limit: 21 });
  assert.equal(result.body.result.structuredContent.status, 400);
  result = await call(base, 'list_guides', { unexpected: true });
  assert.equal(result.body.result.structuredContent.status, 400);
  result = await call(base, 'search_guides', { query: 'output', unknown: true });
  assert.equal(result.body.result.structuredContent.status, 400);
  const beforeInvalidGuide = guidesCalls;
  result = await call(base, 'read_guide', { slug: '../secret' });
  assert.equal(result.body.result.isError, true);
  assert.equal(guidesCalls, beforeInvalidGuide);
  // Guide bounds (TRY-MCP-GUIDES-001): a client's bucket, the slot gate, the
  // deadline, the size limit and the caches. Each test uses its own address.
  const bucketIp = '192.0.2.60';
  const beforeBucket = hits.search;
  let served = 0;
  let limited = 0;
  for (let n = 0; n < 12; n++) {
    result = await call(base, 'search_guides', { query: `bucket-${n}` }, { ip: bucketIp });
    if (result.body.result.isError) {
      assert.equal(result.body.result.structuredContent.status, 429, 'an over-bucket guide call must be rate-limited');
      assert.ok(result.body.result.structuredContent.retry_after > 0);
      limited++;
    } else {
      served++;
    }
  }
  assert.equal(served, 8, 'a client gets its bucket of upstream fetches');
  assert.equal(limited, 4, 'the calls past the bucket must be refused');
  assert.equal(hits.search - beforeBucket, 8, 'refused guide calls must not reach the upstream');
  const beforeGate = hits.slow;
  const gate = await Promise.all([61, 62, 63, 64, 65].map((n) => call(base, 'search_guides', { query: '__slow__' }, { ip: `192.0.2.${n}` })));
  const busy = gate.filter((r) => r.body.result.isError);
  assert.equal(busy.length, 1, 'with four slots, the fifth concurrent guide call is refused');
  assert.equal(busy[0].body.result.structuredContent.status, 503);
  assert.match(busy[0].body.result.structuredContent.type, /guides-unavailable$/);
  assert.equal(hits.slow - beforeGate, 4, 'the refused call must not reach the upstream');
  const hangStart = performance.now();
  result = await call(base, 'search_guides', { query: '__hang__' }, { ip: '192.0.2.66' });
  assert.equal(result.body.result.structuredContent.status, 503);
  assert.match(result.body.result.structuredContent.type, /guides-unavailable$/);
  assert.ok(performance.now() - hangStart < 4500, 'a hung upstream must answer inside the deadline');
  assert.equal(hits.hang, 1);
  const beforeBig = hits.big;
  result = await call(base, 'read_guide', { slug: 'big-program' }, { ip: '192.0.2.67' });
  assert.equal(result.body.result.structuredContent.status, 503, 'an upstream answer past its size limit must be refused');
  assert.equal(hits.big - beforeBig, 1);
  const cachedFront = await startFront();
  const beforeChapter = hits.chapter;
  await call(cachedFront, 'read_guide', { slug: 'first-program', section: 'output' }, { ip: '192.0.2.68' });
  result = await call(cachedFront, 'read_guide', { slug: 'first-program', section: 'output' }, { ip: '192.0.2.68' });
  assert.match(result.body.result.structuredContent.markdown, /The result/);
  assert.equal(hits.chapter - beforeChapter, 1, 'a repeat read must be served from the cache');
  const beforeRepeat = hits.search;
  await call(cachedFront, 'search_guides', { query: 'cache-me' }, { ip: '192.0.2.68' });
  await call(cachedFront, 'search_guides', { query: 'cache-me' }, { ip: '192.0.2.68' });
  assert.equal(hits.search - beforeRepeat, 1, 'a repeat search must be served from the cache');
  const beforeOversize = runnerCalls;
  for (const [key, code] of [['source', 'source-too-large'], ['stdin', 'stdin-too-large']]) {
    result = await call(base, 'run', { source: 'puts 1', [key]: 'é'.repeat(32769) });
    assert.equal(result.body.result.isError, true, `${key} over byte limit must be refused`);
    assert.match(result.body.result.structuredContent.type, new RegExp('/problems/' + code + '$'));
    assert.equal(result.body.result.structuredContent.status, 413);
  }
  assert.equal(runnerCalls, beforeOversize, 'oversized arguments must not reach runner');
  const huge = await fetch(base + '/mcp', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: 'x'.repeat(1048577) });
  assert.equal(huge.status, 413, 'framework must reject oversized JSON-RPC body');
  // A JSON-RPC batch of two well-formed run calls is refused before any tool runs.
  const beforeBatch = runnerCalls;
  const batchItem = (n) => ({ jsonrpc: '2.0', id: n, method: 'tools/call', params: { name: 'run', arguments: { source: `puts ${n}`, fresh: true }, _meta: { 'io.modelcontextprotocol/protocolVersion': modern, 'io.modelcontextprotocol/clientCapabilities': {} } } });
  const batch = await fetch(base + '/mcp', { method: 'POST', headers: { 'Content-Type': 'application/json', Accept: 'application/json, text/event-stream', 'Fastly-Client-IP': '192.0.2.69', 'MCP-Protocol-Version': modern, 'Mcp-Method': 'tools/call', 'Mcp-Name': 'run' }, body: JSON.stringify([batchItem(1), batchItem(2)]) });
  const batchBody = await batch.json();
  assert.equal(runnerCalls, beforeBatch, 'a JSON-RPC batch must not reach the runner');
  assert.equal(batch.status, 400, 'a JSON-RPC batch must be refused');
  assert.equal(batchBody.error.code, -32600);
  const ip = '192.0.2.33';
  for (let n = 0; n < 10; n++) {
    const r = await fetch(base + '/api/v1/run', { method: 'POST', headers: { 'Content-Type': 'application/json', 'Fastly-Client-IP': ip }, body: JSON.stringify({ source: `puts ${n}`, fresh: true }) });
    assert.equal(r.status, 200);
  }
  const callsBeforeLimit = runnerCalls;
  result = await call(base, 'run_snippet', { source: 'puts 100' }, { ip });
  assert.equal(result.body.result.isError, true, 'MCP must share REST token bucket');
  assert.equal(result.body.result.structuredContent.status, 429);
  assert.ok(result.body.result.structuredContent.retry_after > 0);
  assert.equal(Number(result.response.headers.get('retry-after')), result.body.result.structuredContent.retry_after);
  assert.equal(runnerCalls, callsBeforeLimit);
  const ip2 = '192.0.2.34';
  for (let n = 0; n < 10; n++) {
    result = await call(base, 'run', { source: `puts ${n}`, fresh: true }, { ip: ip2 });
    assert.notEqual(result.body.result.isError, true);
  }
  const rest = await fetch(base + '/api/v1/check', { method: 'POST', headers: { 'Content-Type': 'application/json', 'Fastly-Client-IP': ip2 }, body: JSON.stringify({ source: 'puts 99', fresh: true }) });
  assert.equal(rest.status, 429, 'REST must share MCP token bucket');
  const concurrentIp = '192.0.2.35';
  const beforeHeld = runnerCalls;
  const held = fetch(base + '/api/v1/run', { method: 'POST', headers: { 'Content-Type': 'application/json', 'Fastly-Client-IP': concurrentIp }, body: JSON.stringify({ source: '__hold__', fresh: true }) });
  for (let n = 0; n < 100 && runnerCalls === beforeHeld; n++) await delay(10);
  assert.ok(runnerCalls > beforeHeld, 'held request must reach the runner');
  result = await call(base, 'check', { source: 'puts 3', fresh: true }, { ip: concurrentIp });
  assert.match(result.body.result.structuredContent.type, /concurrent-run$/);
  assert.equal(result.body.result.structuredContent.retry_after, 1);
  assert.equal(Number(result.response.headers.get('retry-after')), 1);
  assert.equal((await held).status, 200);
  result = await call(base, 'run', { source: '__runner_unavailable__', fresh: true }, { ip: '192.0.2.36' });
  assert.equal(result.body.result.structuredContent.status, 503);
  assert.match(result.body.result.structuredContent.type, /runner-unavailable$/);
  assert.equal(result.body.result.structuredContent.retry_after, 1);
  assert.equal(Number(result.response.headers.get('retry-after')), 1);
  const spent = await startFront({ DAILY_RUNNER_SECONDS: '0' });
  result = await call(spent, 'run', { source: 'puts 1', fresh: true });
  assert.equal(result.body.result.structuredContent.status, 503);
  assert.match(result.body.result.structuredContent.type, /daily-budget-exhausted$/);
  assert.ok(result.body.result.structuredContent.retry_after > 0);
  assert.equal(Number(result.response.headers.get('retry-after')), result.body.result.structuredContent.retry_after);
  const blocked = await startFront({ BLOCKLIST: '203.0.113.1/32' });
  result = await call(blocked, 'run', { source: 'puts 1' }, { ip: '203.0.113.1' });
  assert.equal(result.body.result.structuredContent.status, 403);
  // The blocklist applies to every tool, guide tools included, and a blocked guide call reaches no upstream.
  const blockedSearches = hits.search;
  const blockedGuides = guidesCalls;
  result = await call(blocked, 'search_guides', { query: 'blocked-search' }, { ip: '203.0.113.1' });
  assert.equal(result.body.result.structuredContent.status, 403, 'the blocklist must apply to search_guides');
  result = await call(blocked, 'list_guides', {}, { ip: '203.0.113.1' });
  assert.equal(result.body.result.structuredContent.status, 403, 'the blocklist must apply to list_guides');
  assert.equal(hits.search, blockedSearches, 'a blocked guide call must not reach the search upstream');
  assert.equal(guidesCalls, blockedGuides, 'a blocked guide call must not reach the guides');
  const noGuides = await startFront({ GUIDES_URL: '' });
  result = await call(noGuides, 'list_guides', {});
  assert.equal(result.body.result.isError, true);
  assert.match(result.body.result.structuredContent.type, /guides-unavailable$/);
  const missingGuides = await startFront({ GUIDES_URL: guides + '/missing' });
  result = await call(missingGuides, 'list_guides', {});
  assert.equal(result.body.result.structuredContent.status, 503);
  assert.match(result.body.result.structuredContent.type, /guides-unavailable$/);
  console.log(`MCP smoke passed: ${names.length} tools, shared REST limits, budget, blocklist on every tool, guide bounds, byte limits, batch refusal, schema parity, guide fixtures and both protocol eras`);
} finally {
  for (const child of children) child.kill('SIGTERM');
  for (const s of servers) { s.closeAllConnections?.(); await new Promise((resolve) => s.close(resolve)); }
}
