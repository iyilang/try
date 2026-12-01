// Minimal try front: a textarea, Run, and the output as text. No styling, no
// innerHTML: program output is untrusted and is written with textContent only.
(function () {
  "use strict";
  var source = document.getElementById("source");
  var run = document.getElementById("run");
  var out = document.getElementById("out");
  var status = document.getElementById("status");
  if (!source || !run || !out || !status) return;

  function ask() {
    status.textContent = "Running";
    out.textContent = "";
    fetch("/api/v1/run", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ source: source.value })
    }).then(function (res) {
      return res.json().then(function (data) { return { ok: res.ok, data: data }; });
    }).then(function (r) {
      if (!r.ok) {
        out.textContent = (r.data.title || "Error") + ": " + (r.data.detail || "");
        status.textContent = "Did not run";
        return;
      }
      out.textContent = r.data.stdout + r.data.stderr;
      status.textContent = "Ran in " + r.data.duration_ms.total + " ms, exit " + r.data.exit_code;
    }).catch(function () {
      status.textContent = "Did not run: the front did not answer";
    });
  }

  run.addEventListener("click", ask);
  source.addEventListener("keydown", function (event) {
    if ((event.ctrlKey || event.metaKey) && event.key === "Enter") {
      event.preventDefault();
      ask();
    }
  });
})();
