# About

## How a run is confined

The sandbox is designed to run each program with no network access, no credentials and a fresh scratch directory, in its own instance, with its time, memory, process, output and file sizes capped. The runner's own tests check each of these in CI. The same checks against the deployed sandbox are not live yet, and this page will say so until they are.

## What is kept, and for how long

Nothing is stored on disk. The front writes one log line per run: a hash prefix of the source, the mode, the outcome and the times. The source and stdin are never logged, and the front's own request log is off, so paths such as result ids are not logged here. The hosting platform keeps its own request logs, which this front does not control. Results are kept in each front instance's memory for up to 24 hours. Each submission runs again and gets its own unpredictable result id, even when the program is identical. The id is a bearer handle: whoever holds it can read that result from the same instance until it expires or the front restarts. Another instance cannot retrieve it.

## Limits

- Source and stdin: 65,536 bytes each.
- A run: 10 seconds of compile and run time, 3 GiB of memory, 64 MiB of files.
- Shared run limit: each front instance has one bucket of ten runs, one returned every six seconds, and one run in flight for all visitors. A busy visitor can delay or exhaust the allowance for everyone else, so this cannot provide per-visitor fairness.
- Global: a fixed number of runs at once, a queue of eight, and a daily budget of sandbox time. Each run reserves ten seconds of the budget before it is queued and settles to what it used; a run that may have started keeps its reservation. The budget is held in memory and resets when the front restarts, so the cost bound is the operator's cap on sandbox instances.
- Guides: each front instance shares a bucket of eight upstream fetches, one returned every six seconds. Four upstream fetches run at once, and a fetch past that is refused, not queued. A guide call has six seconds in all. An upstream answer over 1 MiB (the index), 256 KiB (a chapter) or 128 KiB (a search) is refused. The index and chapters are cached for five minutes and search results for one minute, so a repeat reaches no upstream.
- Address blocklist: client addresses are unavailable under the shared identity, so address-based blocking cannot identify visitors.

## Private access and public launch

The shared identity is a temporary private-only gate. Public launch remains blocked until option B is built and proven: a global HTTPS load balancer must overwrite the client-IP header, Cloud Run ingress must be restricted, the direct run.app path must be denied, and internal ingress must be checked for an equivalent bypass. IPv6 and raw forwarded-header behavior remain unverified.

## Operator

This site is run by iyi's maintainers. Problems with a page or an answer are read from the [API reference](/api) and the [error list](/api).
