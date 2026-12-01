# The request body must be application/json

The API accepts only `Content-Type: application/json`. A plain form or a `text/plain` body is refused, so a page on another site cannot send a run without a preflight, which this API never grants. Set the header and send a JSON object.
