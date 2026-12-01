# iyi try

Type an iyi program, run it, and read the output. The program compiles and runs on the sandbox, with the same compiler as the release.

<form id="try">
<label for="source">Program</label>
<textarea id="source" rows="12" cols="80">puts "hello, iyi"
</textarea>
<button type="button" id="run" aria-keyshortcuts="Control+Enter Meta+Enter">Run</button>
</form>
<p id="status" role="status" aria-live="polite"></p>
<pre id="out" tabindex="0" aria-label="Output"></pre>

## Run from the browser

Write a program in the editor and press Run, or Ctrl+Enter (Cmd+Enter on a Mac). Output, the exit code and the duration appear below it.

## Run from the command line

```sh
curl -s -X POST https://iyi-try.web.app/api/v1/run \
  -H 'Content-Type: application/json' \
  -d '{"source":"puts \"hello, iyi\"\n"}'
```

The answer is JSON. It carries `stdout`, `stderr`, `exit_code`, `diagnostics` and timings. Read [the API reference](/api) for every field, and [the limits and errors](/about) for what the sandbox allows.

## Pages for agents

Every page has a Markdown twin at the same address with `.md`, and the same page answers Markdown when `Accept: text/markdown` is sent. The site describes itself in [llms.txt](/llms.txt), with the full text in [llms-full.txt](/llms-full.txt). The API is described in [openapi.json](/openapi.json).

## Examples

See [the examples](/examples), each with the output it produced when it was recorded.
