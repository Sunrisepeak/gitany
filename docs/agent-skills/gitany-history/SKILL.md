---
name: gitany-history
description: Read what gitany did: one line per invocation. Use to audit a run, find the account or platform a failure belongs to, or join an answer to its record.
license: Apache-2.0
---

# history — what gitany did

Every invocation appends one line to `~/.gitany/history.jsonl`; `gitany history` reads it back.
This is how an agent audits a run: which account, which platform, what failed, how long it took.

## Start here

```console
$ gitany history --last 10
$ gitany history --op release.create --since 1d
```

| When you need | Add | Default |
|---|---|---|
| another window | `--last N` | 20 |
| one verb, one noun, one platform, one account | `--op noun.verb`, `--noun`, `--platform`, `--account` | every line |
| a time window | `--since 2026-01-02` or `Nd` / `Nh` / `Nm` | no bound |
| one run's lines | `--run <id>` (the envelope's `meta.run`) | — |
| less of a target named | `--level <L>` | the config's `[history] level` |
| account names as hashes | `--redact` | the names |
| to start over | `--purge --yes` | destructive: `--yes` off a terminal |

## Heuristics

- An answer joins its line through `meta.run`: the same id names the invocation in both.
- A write that failed in transport is reported `uncertain` and never retried — check the target
  before running that write again; the history says which.
- The file is 0600 before its first byte and holds no token: values are masked, URLs are cut at
  `?`. `GITANY_NO_HISTORY=1` leaves one run unrecorded; `[history]` in the
  [config](../gitany-config/SKILL.md) sets `enabled`, `level` and `max-entries`.
- The gitany invocation's `run` is not a CI run: CI executions are [run](../gitany-run/SKILL.md).

## Scenarios

| To | In order | See |
|---|---|---|
| audit a mirror | `mirror` → `history --noun mirror --since 1h` | [mirror](../gitany-mirror/SKILL.md) |
| what a failure was | `history --last 5` → the line's class and platform → the remedy | [the map](../gitany/SKILL.md) |
| report a bug | the command's `--dry-run` plan and its history line | [reporting an issue](../../../.agents/skills/gitany-report-issue/SKILL.md) |

## Reference

- `--json` answers the entries in the envelope's `data`; the file holds one JSON object per line.
- Exit codes: 2 usage; the command reads a file and sends nothing.
- Flags: `gitany history --help`.

## See also

[config](../gitany-config/SKILL.md) — the `[history]` settings; [mirror](../gitany-mirror/SKILL.md) —
the per-step events.
