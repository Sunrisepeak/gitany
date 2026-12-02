---
name: gitany-run
description: CI executions: list, view, cancel, retry, read the logs of, list the artifacts of. Use when a change's CI is watched, on any platform.
license: Apache-2.0
---

# run — CI executions

One execution of the repository's CI, on every platform that names one: GitHub's workflow runs,
GitLab's pipelines, Gitee's and GitCode's actions surface (planned until a credential probes
their shape). The grain is the run itself; jobs, stages and runners stay with
[api](../gitany-api/SKILL.md).

## Start here

```console
$ gitany run list --limit 5 -R github.com/acme/my-tool
$ gitany run view 1234567 -R github.com/acme/my-tool
```

| When you need | Add | Default |
|---|---|---|
| fewer runs, or a later page | `--limit N`, `--page N`, `--max-pages N` | every page, bounded |
| to stop one | `run cancel ID --yes` | destructive: `--yes` off a terminal |
| to run it again | `run retry ID` | a write, rehearses with `--dry-run` |
| the log as bytes | `run logs ID` | raw stdout: no envelope, no decoration |
| what a run produced | `run artifacts ID` | `artifact[]`: name, size, the download url |

## Heuristics

- One shape across platforms: `id, workflow, status, conclusion, branch, sha, url, created_at,
  duration_s` — `gitany schema run.view`. The status folds both ways: `queued | running | done`
  and `conclusion: success | failure | cancelled | skipped | none`, whatever the platform said.
- `duration_s` is what the platform states; GitHub states two timestamps instead, so it reads
  null there and an agent subtracts.
- A kind the platform does not serve refuses with its reason: `gitany platforms` names them
  before a request is spent (GitLab: no run log, no pipeline-level artifacts).
- A pull request's CI is a run: [pr get](../gitany-pr/SKILL.md) names the head sha.

## Scenarios

| To | In order | See |
|---|---|---|
| watch CI | `run list` → `run view ID` → `run logs ID` | [workflow](../gitany-workflow/SKILL.md) |
| start CI on demand | `workflow start <id> --ref main` → `run list` | [workflow](../gitany-workflow/SKILL.md) |
| a change lands | `pr create` → `run list` → `pr merge` when green | [pr](../gitany-pr/SKILL.md) |

## Reference

- Shapes: `run list` `run[]`, `run view` one `run`, `run artifacts` `artifact[]`, `run logs` raw
  bytes, the writes `action`.
- Exit codes: 2 usage or `unsupported`, 5 the platform refused, 7 not found.
- Flags: `gitany run <verb> --help`; the tree: `gitany schema run`.

## See also

[workflow](../gitany-workflow/SKILL.md) — the definitions a run executes; [api](../gitany-api/SKILL.md) —
jobs, stages and logs at job grain; [history](../gitany-history/SKILL.md) — the gitany
invocation's own record (`meta.run` is a different `run`).
