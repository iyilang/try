# Too many requests from this client

Each client has a bucket of ten runs, and one run returns every six seconds. Run, check, format and explain share the bucket, and a cached answer costs a run too. `Retry-After` says how long to wait. The `RateLimit-*` headers on every API answer show the bucket. The limit is for fairness between clients. The cost bound is the global daily budget.
