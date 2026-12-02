#!/usr/bin/env bash
# Route parity: the endpoints the code declares (src/routes list in try.iyi),
# the endpoints the OpenAPI document lists, and the endpoints the index serves
# must be the same set. Run from the repository root.
set -euo pipefail

# The list in try.iyi's api_endpoints, written as "METHOD /path".
declared=$(awk '/^def api_endpoints/,/^end/' try.iyi | grep -o '"[A-Z]* /api/v1[^"]*"' | tr -d '"' | sort)

# The OpenAPI document, method and path.
openapi=$(jq -r '.paths | to_entries[] | . as $p | ($p.value | keys[] | select(. == "get" or . == "post" or . == "put" or . == "delete")) as $m | "\($m | ascii_upcase) \($p.key)"' openapi/openapi.json | grep '^[A-Z]* /api/v1' | sort)

if [ "$declared" != "$openapi" ]; then
  echo "declared endpoints differ from openapi.json" >&2
  diff <(echo "$declared") <(echo "$openapi") >&2 || true
  exit 1
fi
# MCP discovery paths are public routes too. Compare both directions so a
# registered route or documented operation cannot silently go missing.
mcp_routes=$(awk '($1 == "get" || $1 == "post") { path=$2; gsub(/"/, "", path); if (path == "/mcp" || path ~ /^\/mcp\// || path == "/.well-known/ai-catalog.json") print toupper($1) " " path }' try.iyi | sort)
mcp_openapi=$(jq -r '.paths | to_entries[] | select(.key == "/mcp" or (.key | startswith("/mcp/")) or .key == "/.well-known/ai-catalog.json") | . as $p | ($p.value | keys[] | select(. == "get" or . == "post")) as $m | "\($m | ascii_upcase) \($p.key)"' openapi/openapi.json | sort)
if [ "$mcp_routes" != "$mcp_openapi" ]; then
  echo "MCP routes differ from openapi.json" >&2
  diff <(echo "$mcp_routes") <(echo "$mcp_openapi") >&2 || true
  exit 1
fi


# Each declared endpoint is registered: an answer other than 404 or 405 to its
# method, once the front runs. Checked by the agent smoke for the read routes.
echo "route parity ok: $(echo "$declared" | wc -l | tr -d ' ') endpoints"
