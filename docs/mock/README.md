# try.iyi.dev mock (slice M1)

A clickable mock of try.iyi.dev for review. `try-mock.html` is one self-contained file, hash-routed so it works inside a Relic's sandboxed frame: no fetch, no storage, no frames, state in memory, a capture-phase handler for `a[href^="#"]` and the submit shim before the last `</body>` (`src/relic-handlers.html`).

Every output it shows was recorded by running the program with iyi 0.22.0. Nothing is invented: a program the mock has no recording for says so and shows the API request the real page would send.

## Brand

try.iyi.dev is the Playground of iyi.dev, so it wears iyi.dev's brand, not one of its own: the same masthead (wordmark, the site's ten links with Playground current, the color scheme switch, the menu below 960px), the same colophon, the same tokens, buttons, cards and mono micro-labels. Dark is the default, as on iyi.dev; the switch sets `data-theme="light"` on `<html>`. The tokens at the top of `src/style.css` were read from iyilang/website at `45d9fb7` and checked against the live site; where the playground needs a color the site does not have, the note beside it says so.

Because the site is shared, this mock is expected to resemble iyi.dev, and the cld design gate's "different from our other sites" check is recorded in `measure-playground.json` but not designed against.

## Assets and licences

- `assets/mascot.png` is `src/assets/mascot.png` from iyilang/website at `45d9fb7`, byte for byte (sha256 `fcbf729c62817bd6cc148a62e3a2ae68d9dd5900afa57077a9b7d34e1eb148d9`). `mascot-80.png` and `mascot-56.png` are the same image scaled down, as the site's image pipeline does. `assets/favicon-32.png` is `public/favicon-32.png` from the same commit. They are the iyi project's own marks, used in an iyilang repository. iyilang/website carries no licence file, so their terms are the project's to state.
- Mona Sans (GitHub) and JetBrains Mono (JetBrains) are inlined from `@fontsource-variable/mona-sans` and `@fontsource-variable/jetbrains-mono` 5.3.0, both under the SIL Open Font License 1.1, whose text ships in each package's `LICENSE`.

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
- `src/app.js`, `src/style.css`, `src/shell.html`: the mock itself.
- `assets/`: the mascot and favicon, above.
- `measure-playground.json`: the cld design gate's measurement of `#/` at 1440x900.

## Routes

`#/` the workspace, `#/examples` and `#/examples/<slug>` (14), `#/tour` and `#/tour/<nn>-<slug>` (9), `#/api` (For agents), `#/about` (Limits and privacy), `#/problems` and `#/problems/<code>` (15). Any route plus `.md` is its Markdown twin (`#/index.md` for `/`). `#src=v1.<...>` share links load code without running it.

"Simulate a server answer" in the mock notice makes the next Run answer with a chosen problem (rate-limited, concurrent-run, busy, daily-budget-exhausted, runner-unavailable, runner-failed). Rate limiting is also real in memory: ten runs in hand, one back every six seconds.
