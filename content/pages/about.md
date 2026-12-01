# About

## How a run is confined

The sandbox is designed to run each program with no network access, no credentials and a fresh scratch directory, in its own instance, with its time, memory, process, output and file sizes capped. The runner's own tests check each of these in CI. The same checks against the deployed sandbox are not live yet, and this page will say so until they are.

## What is kept, and for how long

Nothing is stored on disk and nothing is written to a log except a hash prefix of the source, the mode, the outcome and the times. The source and stdin are never logged. Results are kept in memory for 24 hours, so a repeated identical run answers from memory. A restart empties the memory.

## Limits

- Source and stdin: 65,536 bytes each.
- A run: 10 seconds of compile and run time, 3 GiB of memory, 64 MiB of files.
- Per client: a bucket of ten runs, one returned every six seconds, and one run in flight. These are fairness limits. The client address behind the hosting is not guaranteed, so they are not the cost bound.
- Global: a fixed number of runs at once, a queue of eight, and a daily budget of sandbox time. The daily budget is best effort and resets when the front restarts. The cost bound is the operator's cap on sandbox instances.

## Operator

This site is run by iyi's maintainers. Problems with a page or an answer are read from the [API reference](/api) and the [error list](/api).
