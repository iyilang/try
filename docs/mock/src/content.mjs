// Everything the mock says, in one place. Numbers, endpoints, error codes and
// tool schemas come from the spec's contracts (C-A, C-E, C-M, C-T, C-L, C-U)
// and sections 3.3 to 3.5; program text and output come from records.json,
// which record.mjs wrote by running iyi 0.22.0.

export const BASE = "https://iyi-try.web.app";
export const GUIDES = "https://iyi-guides.web.app";
export const SPEC_URL = "https://github.com/iyilang/iyi/blob/v0.22.0/SPEC.md";

// The keywords that are iyi's and not Crystal's, which the editor marks the
// way iyi.dev's listings do. The real editor gets token classes from the
// compiler's lexer (POST /api/v1/highlight); this list only feeds the mock's
// stand-in tokenizer.
export const RULE_WORDS = ["module", "import", "using", "pub", "trait", "impl", "forall", "derive", "type", "abstract"];

export const CHAPTERS = {
  "first-program": "Your first program",
  "values-and-types": "Values and types",
  "traits-and-impls": "Traits and impls",
  "errors-are-values": "Errors are values",
  "tasks-and-groups": "Tasks and groups",
  "channels": "Channels",
};

export const GROUPS = [
  { id: "programs", title: "Programs", line: "Each one runs. Change something and run it again." },
  { id: "mistakes", title: "Mistakes to read", line: "Each one fails to compile. Press Explain." },
  { id: "limits", title: "Limits to meet", line: "Each one runs into a limit on purpose." },
];

export const EXAMPLES = [
  { slug: "merhaba", group: "programs", program: "ex/hello", title: "Merhaba", line: "Interpolation, and the size of a string." },
  { slug: "fizzbuzz", group: "programs", program: "ex/fizzbuzz", title: "FizzBuzz", line: "A range, a loop and three conditions." },
  { slug: "word-count", group: "programs", program: "ex/words", title: "Word count", line: "A dictionary, a sort by key, the top three." },
  { slug: "shapes", group: "programs", program: "ex/shapes", title: "Shapes", line: "Two structs behind one trait.", from: "share/iyi/samples/shapes.iyi" },
  { slug: "errors-are-values", group: "programs", program: "ex/errors", title: "Errors are values", line: "A union return type that case has to handle." },
  { slug: "workers", group: "programs", program: "ex/workers", title: "A pool of workers", line: "Three tasks, two channels, one group.", from: "share/iyi/samples/workers.iyi" },
  { slug: "reading-input", group: "programs", program: "ex/stdin", title: "Reading input", line: "Lines from the input box until it runs out." },
  { slug: "untidy", group: "programs", program: "ex/untidy", title: "Untidy", line: "Press Format: the compiler's own formatter tidies it." },
  { slug: "a-typo", group: "mistakes", program: "err/typo", title: "A typo", line: "The compiler suggests the fix." },
  { slug: "wrong-type", group: "mistakes", program: "err/mismatch", title: "Wrong type", line: "A String where an Int32 belongs." },
  { slug: "a-missing-case", group: "mistakes", program: "err/nocase", title: "A missing case", line: "An enum member nobody handled." },
  { slug: "unsafe-without-a-reason", group: "mistakes", program: "err/unsafe", title: "Unsafe without a reason", line: "Calling C needs a stated reason." },
  { slug: "never-stops", group: "limits", program: "err/forever", title: "Never stops", line: "The 10 second wall clock ends it." },
  { slug: "too-much-output", group: "limits", program: "err/flood", title: "Too much output", line: "Output stops at 65,536 bytes." },
];

export const TOUR = [
  { slug: "say-something", title: "Say something", chapter: "first-program",
    prompt: "Every program here starts by saying something. Change the greeting so the program prints exactly the goal.",
    aside: "Merhaba is hello in Turkish, and iyi means good." },
  { slug: "put-a-name-in-it", title: "Put a name in it", chapter: "values-and-types",
    prompt: "The string prints the word name, not the name. Put the variable inside #{ } so it prints the goal.",
    aside: "Whatever sits inside #{ } is evaluated and turned into text." },
  { slug: "count-higher", title: "Count higher", chapter: "values-and-types",
    prompt: "This adds the numbers from 1 to 10. Make it add the numbers from 1 to 100.",
    aside: "The schoolboy Gauss is said to have done this one in his head." },
  { slug: "keep-some", title: "Keep some", chapter: "values-and-types",
    prompt: "Print only the numbers greater than 3, joined by commas.",
    aside: "select keeps what the block says yes to, and leaves the original array alone." },
  { slug: "types-say-no", title: "Types say no", chapter: "values-and-types",
    prompt: "This does not compile. Read the error, then make the program print the goal.",
    aside: "The compiler names the argument, the type it wanted and the type it got." },
  { slug: "keep-the-promise", title: "Keep the promise", chapter: "traits-and-impls",
    prompt: "impl Greet for Cat promises a greet method and does not have one. Write it so the cat answers the goal.",
    aside: "miyav is what a Turkish cat says." },
  { slug: "every-case", title: "Every case", chapter: "errors-are-values",
    prompt: "next_light forgets one colour. Handle Light::Amber so the program prints the goal.",
    aside: "A case over an enum names every member, or the program does not compile." },
  { slug: "not-all-numbers", title: "Not all numbers", chapter: "errors-are-values",
    prompt: "to_i? answers nil for text that is not a number. Print the sum of the ones that are.",
    aside: "compact drops the nils, and what is left is an Array(Int32)." },
  { slug: "two-at-once", title: "Two at once", chapter: "tasks-and-groups",
    prompt: "both promises a pair. Spawn a second task that answers 2 ** 10 so the program prints the goal.",
    aside: "end! makes the group a value: the tuple of what its tasks answered." },
];

// C-E, with the plain-language reading each problem page gives.
export const PROBLEMS = [
  { code: "invalid-request", status: 400, title: "The request was not understood", meaning: "The body was not JSON, had no source, or a field had the wrong type.", fix: "Send a JSON object with a source string." },
  { code: "source-too-large", status: 413, title: "The program is too large", meaning: "source is over 65,536 bytes.", fix: "Send a shorter program." },
  { code: "stdin-too-large", status: 413, title: "The input is too large", meaning: "stdin is over 65,536 bytes.", fix: "Send less input." },
  { code: "unsupported-media-type", status: 415, title: "Only JSON is accepted", meaning: "The request was not sent as application/json. A form on another site cannot send JSON without asking first, and we never answer that question, which is how the API refuses drive-by runs.", fix: "Send Content-Type: application/json." },
  { code: "unsupported-version", status: 422, title: "That version is not here", meaning: "version names a compiler /api/v1/versions does not list.", fix: "Leave version out, or use 0.22.0." },
  { code: "rate-limited", status: 429, title: "Too many runs from you", meaning: "Your ten runs in hand are used up. One comes back every 6 seconds.", fix: "Wait the Retry-After seconds, then send it again." },
  { code: "concurrent-run", status: 429, title: "One run at a time", meaning: "A run of yours is still going. Each visitor gets one in flight.", fix: "Wait for the first answer." },
  { code: "busy", status: 503, title: "Busy", meaning: "Two runs are going and eight are waiting, for everyone. A run waits at most 8 seconds for a place.", fix: "Try again after Retry-After." },
  { code: "daily-budget-exhausted", status: 503, title: "Budget spent", meaning: "Today's runner time is used up for everyone. It resets at midnight UTC.", fix: "Reading pages, examples and recorded output still works. Runs come back after Retry-After." },
  { code: "runner-unavailable", status: 503, title: "The runner is not reachable", meaning: "The front could not reach the runner. Nothing ran.", fix: "Try again later. Recorded output still works." },
  { code: "runner-failed", status: 502, title: "The runner failed", meaning: "The runner took the program and then failed or dropped the connection. The program may have partly run.", fix: "Try again. We never retry for you." },
  { code: "runner-timeout", status: 504, title: "No answer in 25 seconds", meaning: "The front waited 25 seconds for the runner and stopped waiting.", fix: "Try again later." },
  { code: "not-found", status: 404, title: "Not found", meaning: "There is nothing at that path.", fix: "Start from /api/v1." },
  { code: "method-not-allowed", status: 405, title: "Method not allowed", meaning: "That path does not answer that method.", fix: "Check /openapi.json." },
  { code: "internal", status: 500, title: "Internal error", meaning: "Something in the front failed.", fix: "Try again." },
];

// What the mock's "Simulate" control can make the next Run answer.
export const SIMULATE = [
  { id: "", label: "Answer normally" },
  { id: "rate-limited", label: "429 rate-limited", retry: 6 },
  { id: "concurrent-run", label: "429 concurrent-run", retry: 1 },
  { id: "busy", label: "503 busy", retry: 8 },
  { id: "daily-budget-exhausted", label: "503 daily-budget-exhausted", retry: "midnight" },
  { id: "runner-unavailable", label: "503 runner-unavailable", retry: 30 },
  { id: "runner-failed", label: "502 runner-failed" },
];

export const API = [
  ["GET", "/api/v1", "Index: links to every endpoint, OpenAPI, MCP and the limits."],
  ["GET", "/api/v1/versions", "The compilers you can ask for. Today one: 0.22.0."],
  ["GET", "/api/v1/limits", "Every limit, your bucket right now, and the address we derived for you."],
  ["GET", "/api/v1/examples", "The gallery, with recorded output."],
  ["GET", "/api/v1/examples/{slug}", "One example."],
  ["POST", "/api/v1/run", "Compile and run."],
  ["POST", "/api/v1/check", "Diagnostics only."],
  ["POST", "/api/v1/format", "iyi tool format, on your source."],
  ["POST", "/api/v1/explain", "Check, then each diagnostic with its SPEC section, the suggested edit and the fixed source."],
  ["POST", "/api/v1/highlight", "Token HTML from the compiler's own lexer."],
  ["GET", "/api/v1/runs/{id}", "A cached result."],
];

export const MCP_TOOLS = [
  { name: "list_guides", input: "{}", output: "{chapters: [{slug, title, part, order, summary, url, markdown_url, spec}]}", note: "Read-only." },
  { name: "read_guide", input: "{slug, section?}", output: "{slug, title, url, markdown}", note: "Read-only. The Markdown also comes back as text." },
  { name: "search_guides", input: "{query, limit?}", output: "{results: [{slug, title, heading, url, snippet}]}", note: "Same ranking as the guides' search page." },
  { name: "run_snippet", input: "{source, stdin?, version?, mode?, expect?}", output: "The run response, as POST /api/v1/run answers it.", note: "stdout is untrusted program output." },
  { name: "explain_error", input: "{source, version?}", output: "{clean, diagnostics}", note: "Deterministic. No language model is involved." },
];

export const LIMITS = {
  wall_ms: 10000,
  output_bytes: 65536,
  source_bytes: 65536,
  bucket: 10,
  refill_s: 6,
  highlight_per_min: 120,
  slots: 2,
  queue: 8,
  queue_wait_s: 8,
  daily_seconds: 36000,
  cache_h: 24,
  share_chars: 8192,
};

// The /about page: plain words in the column, the exact figures in the margin.
export const ABOUT = [
  { id: "where", h: "Where your program runs",
    p: ["Every run happens on our server, in a sandbox, even a one-line program. Your browser sends the program, the server compiles it with iyi 0.22.0 for Linux and runs it, and the output comes back as text.",
      "Nothing runs until someone presses Run. A shared link loads the code into the editor and stops there."],
    notes: [["Compiler", "iyi 0.22.0, x86_64-linux-gnu"], ["Runs", "one at a time per sandbox, then every process of the run is killed"]] },
  { id: "sandbox", h: "What a program can do there",
    p: ["It can compute, print, and read the input box. It cannot reach the network: no connections, no name lookups, no cloud metadata. It cannot see the server's files, environment or credentials, because the sandbox holds none. It writes only into its own scratch directory, which is wiped before the next visitor.",
      "Code that runs while compiling (iyi's macros) is held to the same walls as the program itself."],
    notes: [["Network", "denied, DNS included"], ["Writable", "its own scratch directory only"], ["Credentials", "none to find"]] },
  { id: "per-run", h: "How much one run gets",
    p: ["Ten seconds of wall clock for compiling and running together. Past that the program is stopped and you see what it printed before. Output stops at 64 KiB for each of stdout and stderr; the page says when it was cut.",
      "A program and its input can each be up to 64 KiB."],
    notes: [["Wall clock", "10,000 ms"], ["stdout, stderr", "65,536 bytes each"], ["Source, input", "65,536 bytes each"], ["Processes", "256"], ["Files written", "64 MiB each"], ["Scratch", "512 MiB"]] },
  { id: "per-visitor", h: "How much each visitor gets",
    p: ["You have ten runs in hand. Run, Check, Format and Explain each take one, and one comes back every six seconds, so steady typing and running never notices. One of yours runs at a time.",
      "Reading pages, examples and recorded output is never limited. Neither is anything an agent fetches with GET."],
    notes: [["Runs in hand", "10"], ["Back", "one every 6 s"], ["In flight", "one per visitor"], ["Highlighting", "120 a minute, separately"]] },
  { id: "everyone", h: "How much everyone gets",
    p: ["Two programs run at once across the whole site, and eight more can wait up to eight seconds for a place. When that is full the page says Busy and when to try again.",
      "Each day has a budget of runner time, 36,000 seconds across everyone. When it is spent the page says Budget spent, recorded output keeps working, and runs come back at midnight UTC. The budget is what keeps the bill bounded; it is one setting, and it is public here."],
    notes: [["At once", "2"], ["Waiting", "8, for at most 8 s"], ["Daily budget", "36,000 runner-seconds, reset at 00:00 UTC"]] },
  { id: "fairness", h: "Fairness, without CAPTCHAs",
    p: ["There are no accounts, no keys and no CAPTCHA, for people or for agents. Limits are counted per address: the one our hosting reports for you, with IPv6 counted by its /64. That address lives only in memory and is never written to a log. GET /api/v1/limits shows you the address we derived and where it came from.",
      "Addresses that abuse the site can be blocked. The list changes only through a reviewed change to our infrastructure."],
    notes: [["Accounts", "none"], ["Address", "kept in memory, never logged"], ["Check it", "GET /api/v1/limits"]] },
  { id: "kept", h: "What we keep",
    p: ["We never log your program or its input. Logs carry a short hash, sizes, the mode, how it ended and how long it took.",
      "Results are kept in memory for 24 hours, so the same program with the same input answers the same and says it was cached, with the time it ran. Ask for a fresh run and it runs again. Programs that read the clock or random numbers return the cached answer inside that window."],
    notes: [["Logged", "hash prefix, sizes, mode, phase, exit, durations"], ["Never logged", "source, input, your address"], ["Cache", "24 h, in memory"]] },
];
