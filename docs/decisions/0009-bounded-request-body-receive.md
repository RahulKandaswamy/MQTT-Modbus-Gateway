# 0009. Own bounded receive loop for request bodies, no multipart uploads

- **Status:** Accepted
- **Date:** 2026-12-03
- **Related:** ISS-034, ISS-036, ISS-002, ADR 0008

## Context

The web server is one httpd task that handles requests one at a time. PsychicHttp 3.1.2
(pinned) reads request bodies in three loops (`PsychicRequest::loadBody`, the raw upload
loop in `PsychicUploadHandler`, `MultipartProcessor`) that do not treat `httpd_req_recv`
returning 0 (peer closed) or `HTTPD_SOCK_ERR_TIMEOUT` (peer silent) as an end. A client that
closes or disappears mid-request (browser closed, phone out of hotspot range, laptop asleep)
blocks the task forever: portal and API are dead until a reboot, and a stuck tag upload keeps
the config upload lock. `loadBody` also ran for unauthenticated not-found requests.

Options considered: (A) patch the library in `lib/` (a fork to maintain on every upgrade);
(B) read bodies with our own bounded loop and keep the library untouched; (C) upgrade
PsychicHttp (unknown whether fixed, upgrade risk of its own). For multipart tag uploads, only
used by `curl -F` (the portal sends a raw body since ISS-002): (B1) drop them, or (B2) buffer
the body with our loop and hand it to the library's multipart parser.

## Decision

Option B with B1 (owner, 2026-12-03). Every route reads its body through the web module's
own loop (`web_recv`): a closed connection ends the read at once, 3 consecutive socket
timeouts (5 s each, `recv_wait_timeout` set explicitly) end it, and an overall 60 s deadline
per body ends a slow trickle. No route uses the library's body loops. Multipart tag uploads
are refused with `415` and a hint to send the file as the raw body
(`curl --data-binary @tag_config.json -H "Content-Type: application/json" ...`).

## Consequences

- A broken or slow client costs the web server at most about 60 s, then it serves others.
- New replies: `408` (body not received in time), `415` (multipart upload), `503` JSON when a
  body buffer cannot be allocated, `413` for a body over 1 KB on a route that takes none.
- Breaking for `curl -F` scripts; the portal is unaffected. The 256 KB tag file limit is
  unchanged; the 2 KB allowance for the multipart envelope is gone, so a raw request over
  256 KB is refused with 413 before it is read.
- A `401` from the login check closes the connection when the request has a body, so httpd
  does not drain an unauthenticated body (its own drain has no overall time limit).
- The 60 s deadline includes the flash writes of a tag upload (about 1-3 s for 256 KB).
- The receive logic and the per-route decisions are host-tested with a fake socket and clock
  (`test_web_recv`).
- Not covered: httpd's own header parsing (up to 1 KB of headers at up to 5 s per receive) is
  inside the framework. A watchdog does not catch it either, because a task blocked in
  `recv()` does not starve the idle task; only a watchdog subscription of the httpd task
  would (consider in ISS-005).
- Supersedes the note in ADR 0008 that multipart is still accepted.
