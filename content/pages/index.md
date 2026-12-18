# iyi try

Type an iyi program, run it, and read the output. The program compiles and runs on the sandbox, with the same compiler as the release.

<form id="try">
<div class="iyi-code try-editor">
<div class="iyi-code-head"><label for="source">Program</label></div>
<textarea id="source" rows="12" cols="80" spellcheck="false" autocapitalize="off" autocomplete="off">puts "hello, iyi"
</textarea>
</div>
<div class="try-run">
<button type="button" id="run" class="iyi-button iyi-button--brand" aria-keyshortcuts="Control+Enter Meta+Enter">Run</button>
<p id="status" role="status" aria-live="polite"></p>
</div>
</form>
<div class="iyi-code">
<div class="iyi-code-head"><span>Output</span></div>
<pre id="out" tabindex="0" aria-label="Output"></pre>
</div>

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
