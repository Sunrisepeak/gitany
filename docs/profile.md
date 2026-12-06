# The scripted profile

A script — a CI job, a release pipeline, an agent — calls gitany and reads its answer. This
file states what such a caller may rely on: the invocation, the accounts, the time bounds, the
exit codes, and the scenarios below with the fields each reads. The general contract is
[`contract.md`](contract.md); this file is the part of it a script depends on, stated as
cases that run.

Two tests hold it. `tests/e2e/replay.cpp` runs every row of [the scenarios](#the-scenarios)
against the fake platform in GitHub's shape, on every CI leg, and fails when a row's exit code
or one of its fields differs. `tests/unit/schema.cpp` compares the program's schemas with the
record `tests/unit/data/gitany.v1.txt`, which names every field, shape and closed value of
`gitany.v1`: a name in the record leaves only with a new schema version.

## Invocation

- `--json` answers one `gitany.v1` envelope on stdout; `ok`, `error.kind` and `error.exit` are
  the outcome, `data` is the answer. A script reads fields, never the human text.
- `-R host/owner/repo` names the repository with its host. A bare `owner/repo` is resolved
  against the default account's platform and is ambiguous on a machine with several.
- A destructive verb needs `--yes` when stdin is not a terminal; no prompt blocks a job.
- Every write verb takes `--dry-run`: the answer is the planned requests, with header names and
  no credential.

## Accounts

- In CI, `GITANY_TOKEN_<PLATFORM>` (`GITHUB`, `GITLAB`, `GITEE`, `GITCODE`) is an account for
  that platform, with `GITANY_HOST_<PLATFORM>` for a self-hosted instance. No configuration file
  is needed. A set `CI` variable is `--ci`: a token on argv and `--debug-tokens` are refused.
- A variable scoped to one step keeps a token out of the steps that do not use it.
- `GITANY_KEYRING=off` keeps a token given on stdin out of the system's keyring: it is a vault
  record, and `meta.degradations` says so. A runner with no desktop session has no keyring anyway
  (`auth add` then says why); an account whose token is in a keyring the job cannot read stops
  with exit 3 and names `GITANY_TOKEN_<PLATFORM>` as the way around. On macOS the keychain is
  the one the user's home names: a job that runs gitany with another `HOME` finds none.
- `--anonymous` reads a public repository with no credential. It is recorded in
  `meta.degradations` with the platform's unauthenticated budget (GitHub: 60 requests an hour
  per address). A write is refused by the platform (exit 3).

## Time

- `GITANY_HTTP_TIMEOUT` (`[http] timeout`, default 30 s) bounds each wait for the network to
  make progress; a transfer that keeps moving is not cut, however long it takes.
- `GITANY_HTTP_RETRIES` (default 3) is how often an idempotent read is retried after a 408, a
  5xx or a failed connection. A write is not retried; a write that fails in transport is
  `uncertain`.
- `--timeout S` (`GITANY_TIMEOUT`) bounds the whole command. In CI it defaults to 120 s for the
  verbs that move no file and wait for nothing; `asset upload | download | verify`,
  `run logs | download | watch` and `pr merge` have no default bound there.
- A bound that fires answers `error.kind = "timeout"`, exit 5, and is not retried.

## Exit codes

| code | meaning | a script |
|---|---|---|
| 0 | done | continues |
| 2 | usage, configuration, or a verb the platform does not serve (`unsupported`) | fixes the call |
| 3 | the credential was refused or is missing | fixes the account |
| 4 | the platform's rate limit (`error.retry_after`) | waits, or uses another account |
| 5 | the platform failed, the connection failed, or a bound fired (`timeout`) | retries later, unless `uncertain` |
| 6 | an asset's bytes do not match the expected digest | stops: the bytes are wrong |
| 7 | not found | creates it, or stops |
| 8 | conflict: an existing object, other bytes under one name, a stale `--expect-sha` | reads the remedy |

A download that fails (404, a cut connection) is 7 or 5, never 6: only bytes that were read
are compared.

## Ensured writes

- `release create` reports an existing release as `found` (`--on-exists skip`, the default) or
  fails with 8 (`--on-exists fail`). On GitCode a release without notes is created with its tag
  as its notes: the platform refuses an empty one.
- `asset upload` uploads what is absent, leaves the same bytes `unchanged`, and refuses other
  bytes under the same name (8) unless `--replace`. Every asset of the release is read, however
  many pages it takes.
- `file put PATH --from FILE -m MESSAGE` creates the file; the same bytes are `unchanged` and
  nothing is committed. A replacement names the blob it replaces with `--expect-sha`; a stale
  one is 8 on every platform.
- `member add USER --role R` reads first: the same role is `unchanged` and nothing is sent; another
  role is `updated` (`--on-exists update`, the default), left (`skip`) or a conflict, 8 (`fail`); a
  person without access is `invited`. `member remove USER` is `absent` for a person who is not a
  member, and `inherited` — nothing sent — for a role that comes from a team or the organization.
- `mirror --plan FILE` runs a plan of releases and assets; each step's `result` is one of
  `uploaded`, `unchanged`, `replaced`, `verified`, `ensured`, `exists`, `conflict`, `failed`,
  `skipped`, `planned`. `--verify` only reads: it checks each release exists and each asset
  matches its digest, retrying a mismatch for a CDN that still serves the old object.

## The scenarios

Each row is a command a script runs, the exit code it gets, and the fields of the answer it
reads (a field of every element is written `data[].name`). The rows run in order against the
fake platform, as `gitany --json <command>`, in a directory holding `a.tar.gz` (the fake's
asset), `b.tar.gz`, `pointer.json`, `manifest.json` (the digest of `a.tar.gz`) and `plan.json`
(a `--verify` plan of `a.tar.gz` at `v1`).

| exit | command | fields |
|---|---|---|
| 0 | `release get --latest -R o/r` | `data.tag` `data.id` `data.url` `data.published_at` |
| 0 | `release get v1 -R o/r` | `data.tag` `data.draft` `data.prerelease` `data.body` |
| 0 | `release create v1 -R o/r` | `data.action` |
| 8 | `release create v1 -R o/r --on-exists fail` | `error.kind` `error.remedy` |
| 0 | `release create v2 -R o/r -n v2 -b notes --target main` | `data.action` `data.tag` |
| 0 | `release create v3 -R o/r --dry-run` | `data[].method` `data[].url` `data[].header_names` |
| 7 | `release get v404 -R o/r` | `error.kind` `error.http` |
| 2 | `release get v1 --latest -R o/r` | `error.kind` `error.message` |
| 0 | `asset list -T v1 -R o/r` | `data[].name` `data[].size` `data[].digest` `data[].url` |
| 0 | `asset verify -T v1 -R o/r --manifest manifest.json` | `data.ok` `data.rows[].file` `data.rows[].match` `data.rows[].actual` |
| 0 | `asset download a.tar.gz -T v1 -R o/r -o got.tar.gz` | `data.action` `data.bytes` `data.out` |
| 0 | `asset upload b.tar.gz -T v1 -R o/r` | `data[].file` `data[].bytes` `data[].url` |
| 0 | `mirror --plan plan.json --verify` | `data.steps[].op` `data.steps[].result` `data.steps[].ok` |
| 0 | `file put profile/pointer.json -R o/r --from pointer.json -m pointer` | `data.action` `data.sha` `data.commit` |
| 0 | `file put profile/pointer.json -R o/r --from pointer.json -m pointer` | `data.action` `data.sha` |
| 0 | `file get profile/pointer.json -R o/r` | `data.sha` `data.text` `data.size` |
| 0 | `run list -R o/r --event push` | `data[].id` `data[].status` `data[].conclusion` `data[].event` `data[].head_repo` `data[].sha` `data[].workflow_path` `data[].attempt` `data[].duration_s` |
| 0 | `run view 4242 -R o/r` | `data.status` `data.conclusion` `data.jobs[].name` `data.jobs[].conclusion` |
| 0 | `run watch 4242 -R o/r --interval 1 --exit-status` | `data.status` `data.conclusion` |
| 0 | `run artifacts 4242 -R o/r` | `data[].id` `data[].name` `data[].digest` `data[].expired` |
| 0 | `run download 4242 -R o/r -n dist -D artifacts` | `data[].file` `data[].bytes` `data[].sha256` |
| 0 | `pr get 12 -R o/r` | `data.number` `data.state` `data.head_sha` `data.base_sha` `data.head_repo` `data.maintainer_can_modify` `data.merge_state` |
| 0 | `pr update-branch 12 -R o/r` | `data.action` `data.number` |
| 8 | `pr merge 20 -R o/r --yes` | `error.kind` `error.remedy` |
| 0 | `pr merge 12 -R o/r --yes` | `data.action` |
| 0 | `issue list -R o/r --label bug` | `data[].number` `data[].title` `data[].labels` |
| 0 | `issue create -R o/r -t mirror-failed -l mirror-failed` | `data.action` `data.number` |
