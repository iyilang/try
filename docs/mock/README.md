# try.iyi.dev mock (slice M1)

A clickable mock of try.iyi.dev for review. `try-mock.html` is one self-contained file, hash-routed so it works inside a Relic's sandboxed frame: no fetch, no storage, no frames, state in memory, a capture-phase handler for `a[href^="#"]` and the submit shim before the last `</body>` (`src/relic-handlers.html`).

Every output it shows was recorded by running the program with iyi 0.22.0. Nothing is invented: a program the mock has no recording for says so and shows the API request the real page would send.

Art direction: **Meşk, the practice sheet.** In Ottoman calligraphy a student copies the master's model line over and over on a ruled practice sheet, and the master corrects in red ink. The guides are the bound book; try is the practice sheet beside it. The full note is at the top of `src/style.css`.

## Rebuild

```sh
bun install
curl -fsSL https://raw.githubusercontent.com/iyilang/iyi/v0.22.0/install.sh | IYI_VERSION=0.22.0 IYI_PREFIX=$PWD/iyi sh
bun record.mjs   # runs every program in programs/ with iyi 0.22.0, writes records.json
bun build.mjs    # writes try-mock.html
```

`build.mjs` reads `iyi/share/iyi/SPEC.md` for the III.13 excerpt and refuses to build if the records come from another compiler, if III.13 moved, if a tour starter already passes, or if the output holds a dash, lorem ipsum, a CSP meta tag or a local `src`/`href`.

## Files

- `programs/ex`, `programs/err`, `programs/tour`: every program the mock shows. `record.mjs` compiles and runs each as `main.iyi` the way the runner does (build then run, 10,000 ms of wall clock for both together, 65,536-byte caps on each stream) and records `iyi check -f json` and `iyi tool format -`. A suggested edit and a formatted version get their own recordings, so Apply the fix and Format can be followed by a real Run.
- `records.json`: those 35 recordings.
- `src/content.mjs`: every word the pages say beyond the programs: examples, tour text, problems, limits, MCP tools, the API table.
- `src/karalama.mjs`: the procedural imagery, reed-pen drills on a practice sheet, fixed seeds.
- `src/app.js`, `src/style.css`, `src/shell.html`: the mock itself.
- `measure-playground.json`: the cld design gate's measurement of `#/` at 1440x900.

## Routes

`#/` playground, `#/examples` and `#/examples/<slug>` (14), `#/tour` and `#/tour/<nn>-<slug>` (9), `#/api` (For agents), `#/about` (Limits and privacy), `#/problems` and `#/problems/<code>` (15). Any route plus `.md` is its Markdown twin (`#/index.md` for `/`). `#src=v1.<...>` share links load code without running it.

"Simulate a server answer" in the top bar makes the next Run answer with a chosen problem (rate-limited, concurrent-run, busy, daily-budget-exhausted, runner-unavailable, runner-failed). Rate limiting is also real in memory: ten runs in hand, one back every six seconds.
