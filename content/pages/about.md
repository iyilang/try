# About

## How a run is confined

The sandbox is designed to run each program with no network access, no credentials and a fresh scratch directory, in its own instance, with its time, memory, process, output and file sizes capped. The runner's own tests check each of these in CI. The same checks against the deployed sandbox are not live yet, and this page will say so until they are.

## What is kept, and for how long

Nothing is stored on disk. The front writes one log line per run: a hash prefix of the source, the mode, the outcome and the times. The source and stdin are never logged, and the front's own request log is off, so paths such as result ids are not logged here. The hosting platform keeps its own request logs, which this front does not control. Results are kept in memory for 24 hours. A repeat run reuses a result only within its client bucket: the IPv4 address, the IPv6 /64, or one shared bucket for requests whose address is unknown. A result id is a bearer handle: whoever holds it can read that result from any address, for 24 hours or until the front restarts, which empties the memory and changes every id.

## Limits

- Source and stdin: 65,536 bytes each.
- A run: 10 seconds of compile and run time, 3 GiB of memory, 64 MiB of files.
- Per client: a bucket of ten runs, one returned every six seconds, and one run in flight. These are fairness limits. The client address behind the hosting is not guaranteed, so they are not the cost bound.
- Global: a fixed number of runs at once, a queue of eight, and a daily budget of sandbox time. Each run reserves ten seconds of the budget before it is queued and settles to what it used; a run that may have started keeps its reservation. The budget is held in memory and resets when the front restarts, so the cost bound is the operator's cap on sandbox instances.
- Guides: per client, a bucket of eight upstream fetches, one returned every six seconds. Across all clients, four upstream fetches run at once, and a fetch past that is refused, not queued. A guide call has six seconds in all. An upstream answer over 1 MiB (the index), 256 KiB (a chapter) or 128 KiB (a search) is refused. The index and chapters are cached for five minutes and search results for one minute, so a repeat reaches no upstream.
- Blocklist: a blocked address is refused every MCP tool, the guide tools included. It reaches neither the runner nor the guides.

## Operator

This site is run by iyi's maintainers. Problems with a page or an answer are read from the [API reference](/api) and the [error list](/api).
