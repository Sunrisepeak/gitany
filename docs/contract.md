# The output contract

Every answer gitany prints is one document, on every platform. This file states the
contract the human and machine outputs keep; the architecture design under
[`.agents/docs/architecture.md`](../.agents/docs/architecture.md) says how it is built, and
[the scripted profile](profile.md) states the part a script depends on as cases that run.

## The envelope

`--output-format json|ndjson` (`--json` ≡ json) answers with one `gitany.v1` envelope:

| field | meaning |
|---|---|
| `schema` | always `gitany.v1` |
| `run` | the invocation's id (join it with `~/.gitany/history.jsonl`) |
| `ok` | the answer's truth |
| `data` | the payload: the shape the command declares |
| `error` | when `ok` is false: `kind` (`usage`, `config`, `unsupported`, `auth`, `rate_limit`, `remote`, `timeout`, `verify`, `not_found`, `conflict`, `internal`), `exit`, `http`, `message`, `remedy`, `platform`, `uncertain`, `retry_after`; `permissions` when the platform said what the token lacks (github: the `X-Accepted-GitHub-Permissions` header, as it spelled it) |
| `meta` | `command`, `platform`, `account`, `host`, `target`, `pagination`, `rate_limit`, `degradations`, `redactions`, `duration_ms`, `dry_run` |

`gitany schema <noun.verb>` states a command's answer schema as data, and every json
answer validates against it. `--jq EXPR` filters the envelope (a jq subset);
`--fields a,b` projects a listing's columns (`--fields list` names them). The record
`tests/unit/data/gitany.v1.txt` names every field, shape and closed value of `gitany.v1`; a
test fails when one of them disappears, so a name leaves only with a new schema version.

## Exit codes

The exit code is the error's class; `net::classify` is the one place an HTTP status
becomes a class.

| code | class | typical cause |
|---|---|---|
| 0 | ok | |
| 1 | internal | a bug — never printed as a platform answer |
| 2 | usage / config / unsupported | a bad flag, a missing account — or a verb the platform declares it does not serve (`kind: "unsupported"`, with the platform's reason) |
| 3 | auth | the token was refused, or never resolved |
| 4 | rate limit | the platform's budget answered (Retry-After honoured) |
| 5 | remote / timeout | the platform errored, the connection failed, or a time bound fired (`kind: "timeout"`: the idle bound of `[http] timeout`, or the command's `--timeout`) |
| 6 | verify | the bytes read for an asset do not match its digest; a download that fails is 5 or 7, never 6 |
| 7 | not found | |
| 8 | conflict | the exists-refusal of an ensured create; an asset with the same name and different bytes (add `--replace`); a pull request that is a draft, moved its head, or cannot merge; a stale `--expect-sha` |

## The security boundary

- A token travels in a request header only, and only to the hosts its account names;
  a request that carries the token never follows a redirect. A redirect to bytes (an
  artifact's archive, a run's log, `api --output-file`) is read without the credential.
- `--anonymous` sends no credential at all, and says so in `meta.degradations`.
- A token is never accepted on the command line: stdin, an env var or a 0600 file.
- A token's last four characters are the most a person is shown — `***7KxQ` in `auth list` and
  in the line `auth add` answers; never in the JSON envelope, never for a token under 12 characters.
- Every byte of output passes one fail-closed sanitizer: the token is masked by value,
  and credential-shaped residue quarantines the output (`--debug-tokens` is refused in CI).
- Provider error bodies are hostile input: parsed to a kind and a message, URLs
  truncated at `?`.
- `GITANY_TLS_VERIFY=0` and `--allow-query-auth` are loud degradations, announced in
  `meta.degradations`; both are refused in CI.
- A write that fails in transport is reported `uncertain` and never retried.
- The proxy comes from `HTTPS_PROXY`, then `ALL_PROXY`, then `[http] proxy` (and `NO_PROXY` the same
  order); it is never an argv flag. A malformed proxy URL is refused before the first request, never
  replaced by a direct connection. Proxy userinfo never enters a message.

## Agent semantics

- Every write verb has `--dry-run`: the planned requests, header names, no credential.
- A destructive verb asks for `--yes` when stdin is not a terminal; nothing blocks off
  a TTY.
- Rate limits are per account: a pool spreads a plan's steps over accounts, and one
  account's 429 never fails another account's step.
- Every invocation appends one line to `~/.gitany/history.jsonl`.
- Time is bounded twice: each wait for the network by `[http] timeout` (30 s), the whole
  command by `--timeout` (unset; 120 s in CI for a verb that moves no file). A bound that fires
  is `timeout`, exit 5, never retried.
