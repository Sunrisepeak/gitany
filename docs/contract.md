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

## Reading a document

- **Identifiers are strings; quantities are numbers.** `id`, `number` and every `*_id` are JSON
  strings — a platform's 64-bit ids lose digits as numbers, and a pull request's number is what the
  web UI puts in a path, not a count. Counts, sizes and seconds (`commits`, `files_changed`, `size`,
  `duration_s`, `attempt`) are numbers. `gitany.v1` changes no field's type; convert at the point of
  use: `--jq '.data.number | tonumber'`.
- **A null is "the platform did not say", never false or zero.** A list states less than a get
  (`pr list` has `draft`, the two commits and `head_repo`, and no mergeability or
  `maintainer_can_modify`). A document that is not the whole truth says so in `meta.degradations`:
  a file the platform describes without carrying (`text: null`, the size and sha are the platform's),
  a wait that ran out, a safety let go with `--admin`.
- **`merge_state`** is `clean`, `conflict`, `blocked`, `behind`, `draft`, `unstable`, `unknown` or
  `other`. `unknown` means the platform has not computed it yet, and only an open request will be
  (GitHub says `unknown` of a merged one for ever); `pr get --wait-mergeable S` waits for it.
- **`status` and `conclusion` of a run.** `status` is the run's own phase, `queued | running | done`,
  never a job's. `conclusion` is the platform's own word where it states one, folded to `success`,
  `failure`, `cancelled`, `skipped`, `timed_out` on GitLab and GitCode; `none` is "the platform states
  none".
- **A 2xx with no body** (`api` of a dispatch that answers 204) is a success whose `data` is `null`.
- **`--jq`** reads `.a.b[0]`, `.[]`, slices `.[1:3]` (an array, or a string by code points), `|`, `//`,
  arithmetic, comparison, `if`, `try`, `reduce`, `[..]`, `{..}`, `@text`, `@json` and a fixed list of
  builtins (`gitany --jq` says what it lacks, by name).

## Exit codes

The exit code is the error's class; `net::classify` is the one place an HTTP status
becomes a class.

| code | class | typical cause |
|---|---|---|
| 0 | ok | |
| 1 | internal | a bug — never printed as a platform answer |
| 2 | usage / config / unsupported | a bad flag, a missing account — or a verb the platform declares it does not serve (`kind: "unsupported"`, with the platform's reason) |
| 3 | auth | the token was refused, or never resolved — or the account may not write there (a write answered 404 on a repository that reads) |
| 4 | rate limit | the platform's budget answered (Retry-After honoured) |
| 5 | remote / timeout | the platform errored, the connection failed, or a time bound fired (`kind: "timeout"`: the idle bound of `[http] timeout`, or the command's `--timeout`) |
| 6 | verify | the bytes read for an asset do not match its digest, or a file's bytes are not the blob the platform named; a download that fails is 5 or 7, never 6 |
| 7 | not found | |
| 8 | conflict | the exists-refusal of an ensured create; a member with another role under `member add --on-exists fail`; an asset with the same name and different bytes (add `--replace`); a pull request that is a draft, moved its head, or cannot merge (`blocked` and `behind` pass with `--admin`, and the platform decides); a stale `--expect-sha` |

## The security boundary

- A token travels in a request header only, and only to the hosts its account names;
  a request that carries the token never follows a redirect. A redirect to bytes (an
  artifact's archive, a run's log, `api --output-file`) is read without the credential.
- `--anonymous` sends no credential at all, and says so in `meta.degradations`.
- A token is never accepted on the command line: stdin, an env var or a 0600 file.
- A token given on stdin is kept in the system's keyring (`auth add --storage auto`, the default)
  and the config names its entry (`token-keyring`); where there is no keyring it is a vault record
  and `meta.degradations` says why. `--storage keyring` without a keyring is exit 3 and writes
  nothing. `auth list --json` states each token's `storage` (`keyring`, `vault`, `env`, `file`,
  `plain`) and, for the keyring, `store` and the entry; a keyring that cannot be read when a token
  is needed is exit 3 with the way around, never another token.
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
- A write answers what it did in `data.action`, one past-tense word of the `action` shape (`gitany schema
  <noun.verb>` lists them): `created`, `updated`, `deleted`, `commented`, `labeled`, `cancelled`, `retried`,
  `started`, `unchanged` and the rest. Before 2026.12.6.2, `labels`, `repo archive`, `run cancel`, `run retry` and
  `workflow start` answered the verb's own name (and a retry with nothing to run `nothing to retry`),
  outside the declared words.
- A destructive verb asks for `--yes` when stdin is not a terminal; nothing blocks off
  a TTY.
- Rate limits are per account: a pool spreads a plan's steps over accounts, and one
  account's 429 never fails another account's step.
- Every invocation appends one line to `~/.gitany/history.jsonl`.
- Time is bounded twice: each wait for the network by `[http] timeout` (30 s), the whole
  command by `--timeout` (unset; 120 s in CI for a verb that moves no file). A bound that fires
  is `timeout`, exit 5, never retried.
