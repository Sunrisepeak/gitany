---
name: gitany-api
description: One authenticated request to any endpoint of a platform's API. Use for what no typed verb names; the same account, sanitizer and history line as the verbs.
license: Apache-2.0
---

# api — an authenticated request to any endpoint

The typed verbs cover what every platform names alike, on purpose; `gitany api` is the official
path for the rest — the same account resolution, the same sanitizer, the same history line.

## Start here

```console
$ gitany api repos/acme/my-tool/tags -R github.com/acme/my-tool
$ gitany api repos/acme/my-tool/releases -X POST -F draft=true -f tag_name=v2 -R github.com/acme/my-tool --dry-run
```

| When you need | Add | Default |
|---|---|---|
| a verb other than GET | `-X POST\|PATCH\|DELETE` | `GET` |
| a typed field (true/false/null/number/JSON, `@file`, `@-` stdin) | `-F key=value` | — |
| a field sent as a string | `-f key=value` | — |
| a header | `-H 'Key: value'` | the platform's `Accept` |
| a raw body | `--input FILE` (or `-` for stdin) | the fields |
| every page of a list | `--paginate` (Link rel=next) | one page |
| the status line and headers first | `--include` | body only |
| a binary answer | `--output-file PATH` | stdout (binaries never go to stdout) |

## Heuristics

- Check first: `gitany platforms show <id>` prints a platform's rows, and a verb that is
  `unsupported` there says which endpoint is missing — `gitany platforms --agent-skill-doc`.
- Placeholders come from `-R` and the flags: `{owner}` `{repo}` `{branch}` `{user}` `{id}`;
  `--placeholder name=value` adds your own.
- The token travels in a header only and never follows a redirect; it is refused on argv; an
  error body is parsed, never echoed. `--dry-run` plans the request. A route that answers a
  redirect to bytes (a log, an archive) is followed without the credential only into
  `--output-file`; for a job's log `gitany run job-logs` does it to stdout.
- A 2xx with no body (a repository dispatch answers 204) is a success: `data` is `null`; ask
  `--include` for the status line.
- A GraphQL endpoint is `api graphql -X POST -f query='…'`; answers are the platform's own
  shape — not the envelope's `data` — so `gitany schema` does not describe them.

## Scenarios

| To | In order | See |
|---|---|---|
| call what no verb names | `platforms show <id>` → `api <endpoint>` | `gitany platforms --agent-skill-doc` |
| a milestone or a run's archive | `api` with the platform's endpoint | `gitany milestone --agent-skill-doc`, `gitany run --agent-skill-doc` |
| a platform of your own, before it is a file | `api` against it → write the rows | [the grammar](../../platforms.md) |

## Reference

- Shapes: the platform's answer under `data`, raw with `--output-format raw`; exit codes as
  every verb (2 usage, 3 auth, 4 rate limit, 5 remote).
- Flags: `gitany api --help`.

## See also

`gitany platforms --agent-skill-doc` — what is left uncovered; `gitany schema --agent-skill-doc` —
why the typed verbs exist.
