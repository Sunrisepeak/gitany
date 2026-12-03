---
name: gitany-mirror
description: Run a plan across platforms and accounts: ensure releases, upload and verify assets everywhere at once. Use when one release goes to several platforms, or several accounts share the budget.
license: Apache-2.0
---

# mirror — run a plan across platforms and accounts

One command for "make it so everywhere": ensure the releases exist, upload the assets, verify
their digests — across platforms, with a pool of accounts spreading the rate budget. A plan is a
JSON array of entries (`--plan FILE`); each entry names a target and the files with their digests:

```json
[{"platform": "gitee", "owner/repo": "acme/my-tool", "tag": "v1.2.3",
  "assets": [{"file": "dist/my-tool.tar.gz", "sha256": "<digest>"}]}]
```

## Start here

```console
$ gitany mirror --plan <plan.json> --dry-run
$ gitany mirror --plan <plan.json> --parallel 6
```

| When you need | Add | Default |
|---|---|---|
| several steps at once | `--parallel N` (`-P`) | 4, or `[defaults] parallel` in the config |
| the accounts a plan draws from | `--pool <name>` | the scope's default account per platform |
| to stop starting steps after a failure | `--fail-fast` | the plan runs to its end |
| one account for the whole plan | `--account <name>` | — |

## Heuristics

- An entry's asset needs its digest (`sha256` or `xxh64`) in the plan: verify is part of the
  step, not an afterthought.
- Rehearse first: `--dry-run` lists every request the plan would make, per account.
- One account's 429 cools down and the step requeues on another account of the pool — one
  account's budget never fails another's step (`gitany auth --agent-skill-doc`).
- A step that failed in transport is reported `uncertain` and never retried: check the target
  before running that entry again (`gitany history --agent-skill-doc` says which).
- An asset entry may say `"replace": true`; the top-level `--replace` is the default for entries
  that do not state it. A same-named asset with different bytes fails that step with 8 unless
  replace is on; the summary says `uploaded`, `replaced` or `unchanged`.
- Each step writes a `mirror.*` event to the log; the summary says what was ensured, uploaded,
  verified, and what failed with which account.

## Scenarios

| To | In order | See |
|---|---|---|
| mirror everywhere | `release create` on one platform → `asset upload` (prints the digests) → the plan → `mirror --dry-run` → `mirror` | `gitany release --agent-skill-doc`, `gitany asset --agent-skill-doc` |
| share the budget | an account each (`auth add`) → a `[pool]` → `mirror --pool <name>` | `gitany auth --agent-skill-doc`, `gitany config --agent-skill-doc` |
| audit the run | `history --noun mirror --since 1h` | `gitany history --agent-skill-doc` |

## Reference

- The plan's shape and the run's summary: `gitany mirror --help`, then the `--dry-run` plan.
- Exit codes: 2 usage (a plan that does not parse, an asset without a digest), 3 auth, 4 a
  budget answered on every account, 5 remote, 6 a digest mismatch, 8 a conflict.
- Flags: `gitany mirror --help`; `--parallel`, `--pool`, `--account` are global options.

## See also

`gitany release --agent-skill-doc`, `gitany asset --agent-skill-doc` — what a step ensures;
`gitany auth --agent-skill-doc` — pools are accounts; the repository's
[mirror workflow](../../../.agents/skills/gitany-mirror-workflow/SKILL.md) — the walkthrough.
