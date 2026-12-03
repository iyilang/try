// Exercise the front against a loopback runner. No external service is contacted.
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { createServer } from 'node:http';
import { once } from 'node:events';
import { test } from 'node:test';
import { setTimeout as delay } from 'node:timers/promises';

const front = process.argv[2];
if (!front) throw new Error('usage: node ci/identity-smoke.mjs FRONT_BINARY');

async function listen(server) {
  server.listen(0, '127.0.0.1');
  await once(server, 'listening');
  return `http://127.0.0.1:${server.address().port}`;
}

async function withFront(run, extra = {}) {
  let calls = 0;
  const runner = createServer(async (req, res) => {
    for await (const _ of req) { /* consume the request */ }
    calls++;
    res.writeHead(200, { 'Content-Type': 'application/json' });
    res.end(JSON.stringify({
      phase: 'run', exit_code: 0, signal: null, timed_out: false,
      stdout: `runner call ${calls}\n`, stderr: '', stdout_truncated: false,
      stderr_truncated: false, diagnostics: null, formatted: null,
      compile_ms: 1, run_ms: 1, compiler: 'iyi 0.22.0'
    }));
  });
  const runnerUrl = await listen(runner);
  const probe = createServer();
  const base = await listen(probe);
  await new Promise((resolve) => probe.close(resolve));
  const port = new URL(base).port;
  const child = spawn(front, [], {
    env: { ...process.env, PORT: port, PUBLIC_BASE_URL: base, RUNNER_AUTH: 'none', RUNNER_URL: runnerUrl, ...extra },
    stdio: ['ignore', 'pipe', 'pipe']
  });
  let logs = '';
  child.stdout.on('data', (data) => { logs += data; });
  child.stderr.on('data', (data) => { logs += data; });
  try {
    let ready = false;
    for (let i = 0; i < 100; i++) {
      if (child.exitCode !== null) throw new Error(`front exited ${child.exitCode}: ${logs}`);
      try { if ((await fetch(base + '/health')).ok) { ready = true; break; } } catch {}
      await delay(100);
    }
    if (!ready) throw new Error(`front did not start: ${logs}`);
    await run(base, () => calls);
  } finally {
    child.kill('SIGTERM');
    await new Promise((resolve) => runner.close(resolve));
  }
}

async function submit(base, fastly, forwarded) {
  const headers = { 'Content-Type': 'application/json', 'Fastly-Client-IP': fastly };
  if (forwarded) headers['X-Forwarded-For'] = forwarded;
  const response = await fetch(base + '/api/v1/run', {
    method: 'POST', headers, body: JSON.stringify({ source: 'puts 1' })
  });
  return { status: response.status, body: await response.json() };
}

test('forged address headers cannot change the shared bucket', async () => {
  for (const source of ['fastly-client-ip', 'x-forwarded-for']) {
    await withFront(async (base) => {
      const response = await fetch(base + '/api/v1/limits', {
        headers: { 'Fastly-Client-IP': '192.0.2.1', 'X-Forwarded-For': '203.0.113.1', 'X-Real-IP': '198.51.100.1' }
      });
      const limits = await response.json();
      assert.equal(limits.client.ip, 'unknown', `${source} must ignore supplied addresses`);
      assert.equal(limits.client.source, 'shared');
    }, { CLIENT_IP_SOURCE: source });
  }
});

test('identical requests under shared identity never reuse another result', async () => {
  await withFront(async (base, calls) => {
    const first = await submit(base, '192.0.2.1');
    const second = await submit(base, '192.0.2.2');
    assert.equal(first.status, 200);
    assert.equal(second.status, 200);
    assert.equal(calls(), 2, 'both identical submissions must reach the runner');
    assert.notEqual(first.body.id, second.body.id);
    assert.equal(first.body.cached, false);
    assert.equal(second.body.cached, false);
  }, { CLIENT_IP_SOURCE: 'x-forwarded-for' });
});

test('different forged addresses cannot evade the shared run limit', async () => {
  await withFront(async (base, calls) => {
    for (let n = 1; n <= 10; n++) {
      const answer = await submit(base, `192.0.2.${n}`, `203.0.113.${n}`);
      assert.equal(answer.status, 200, `request ${n}`);
    }
    const refused = await submit(base, '192.0.2.11', '203.0.113.11');
    assert.equal(refused.status, 429, 'request 11 must share the exhausted bucket');
    assert.ok(refused.body.retry_after > 0);
    assert.equal(calls(), 10);
  }, { CLIENT_IP_SOURCE: 'fastly-client-ip' });
});

test('each bearer id retrieves its own recorded result', async () => {
  await withFront(async (base) => {
    const first = await submit(base, '192.0.2.1');
    const second = await submit(base, '192.0.2.2');
    assert.notEqual(first.body.id, second.body.id, 'identical requests need distinct bearer ids');
    for (const answer of [first, second]) {
      const response = await fetch(base + '/api/v1/runs/' + answer.body.id, {
        headers: { 'Fastly-Client-IP': '198.51.100.100' }
      });
      assert.equal(response.status, 200);
      const retrieved = await response.json();
      assert.equal(retrieved.id, answer.body.id);
      assert.equal(retrieved.stdout, answer.body.stdout);
      assert.equal(retrieved.cached, true);
    }
    assert.notEqual(first.body.stdout, second.body.stdout);
  }, { CLIENT_IP_SOURCE: 'x-forwarded-for' });
});
