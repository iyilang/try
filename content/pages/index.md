# iyi try

Type an iyi program, run it, and read the output. The program compiles and runs on the sandbox, with the same compiler as the release.

## Run from the browser

Open the editor, write a program, and press Run or Ctrl+Enter. Output, the exit code, the duration and any compiler diagnostics appear below it.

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
