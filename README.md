# try

[![Net CI time saved in this repository over the last 30 days](https://metrics.stoop.build/b/g7f5yhoy6uztjwwos7h6lpq63d.svg)](https://metrics.stoop.build/r/g7f5yhoy6uztjwwos7h6lpq63d)

The try front for iyi: a playground and a JSON API that compile and run iyi programs in a sandbox, explain their errors from the release's own SPEC, and serve every page as Markdown for agents.

**Status: work in progress.** The front builds and its unit tests pass. The sandbox runner (a separate repo slice) and the deployed site are not live.

## What it serves

- Pages with Markdown twins: `/`, `/about`, `/api`, `/examples`, `/problems/<code>`. Each page also answers Markdown when `Accept: text/markdown` is sent. The twin is at the same address with `.md`.
- Discovery: `/llms.txt`, `/llms-full.txt`, `/sitemap.xml`, `/robots.txt`, `/openapi.json`.
- The run API (`/api/v1`): run, check, format, explain, versions, limits, examples, and stored results for 24 hours. Errors are RFC 9457 problems, each with a type URL that resolves to a page here.
- MCP (`POST /mcp`): `run_snippet`, `explain_error`, `run`, `check`, `format`, `explain`, `list_guides`, `read_guide`, and `search_guides`. Execution shares the API's limits and sandbox service. The server card is at `/mcp/server-card` and `/.well-known/ai-catalog.json` lists it.

## Limits and cost

- Shared per front instance: a bucket of ten runs, one returned every six seconds, and one run in flight. All visitors compete for the same allowance; it does not provide per-client fairness.
- Daily budget of runner seconds: a best-effort guard held in memory. It resets on restart, so it is not a durable bound.
- The hard cost bound is the infra cap on runner instances (`max_instances`), times vCPUs, times seconds, times price. Staging defaults to 1 instance:
  - 1 instance: about $5 a day, about $150 a month worst case (2 vCPU and 4 GiB at 86,400 seconds a day, using the Cloud Run request-based prices in the spec).
  - 2 instances: about $10 a day, about $300 a month worst case.
  - Before requests and Firebase Hosting charges.

## Build and test

```sh
iyi test src/limits_test.iyi src/cache_key_test.iyi src/service_test.iyi src/request_test.iyi src/governor_test.iyi src/content_test.iyi
iyi build try.iyi -o front
bash tools/route-parity.sh
node ci/mcp-smoke.mjs ./front
```

The Dockerfile compiles the front and checks each example's recorded output against the release compiler.

## Site chrome

The masthead, footer, fonts, color scheme and content layer (heading scale, prose, buttons, cards, code frames) are the iyi chrome kit, vendored in `web/chrome` from an exact iyilang/website commit that `web/chrome/chrome.lock` names. The pages put the kit's classes on their markup, and `web/site.css` only places what is try's own, so it writes no kit selector and declares no kit token. To take a newer kit:

```sh
sh web/chrome/sync.sh pull <website commit> web/chrome
sh web/chrome/sync.sh check web/chrome web/site.css
```

The front serves a fixed list of kit files under `/chrome` (`load_chrome_assets` in `try.iyi`). A kit that names a new file needs it added there. `node tools/agent-smoke.mjs <base url>` against a running front fails when a file a page names answers 404.

## Configuration

See `src/config.iyi`. Key variables: `PUBLIC_BASE_URL`, `RUNNER_URL`, `RUNNER_AUTH` (`metadata` in Cloud Run, `none` only for local runs), `CONTENT_DIR`, `SPEC_PATH`, `BLOCKLIST`, `DAILY_RUNNER_SECONDS`, `RUNNER_SLOTS`, `QUEUE_LIMIT`, `ROBOTS_MODE`.

## Not in this repo's front

- `tools/local_runner/` is an **unconfined** local stand-in for end-to-end tests on a workstation. It runs programs with no sandbox. It is not in any image and must never be deployed.

## Licence

Apache-2.0. See `LICENSE` and `NOTICE`.
