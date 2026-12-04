---
name: gitany-workflow
description: CI definitions and starting one on demand. Use to see the workflows a repository declares, or to dispatch one at a branch.
license: Apache-2.0
---

# workflow — CI definitions and their trigger

The repository's CI definitions — GitHub's `.github/workflows/*.yml`, the Actions workflows —
and starting one on demand (`workflow_dispatch`). A platform with no workflow entity says so:
a GitLab pipeline is its ref's `.gitlab-ci.yml`; start it with `gitany api --agent-skill-doc`
posting to the pipelines endpoint, or push.

## Start here

```console
$ gitany workflow list -R github.com/acme/my-tool
$ gitany workflow start release.yml --ref main -R github.com/acme/my-tool --dry-run
```

| When you need | Add | Default |
|---|---|---|
| the branch it runs on | `--ref <branch>` | required for a start |
| the inputs the workflow declares | `key=value` after the id, one per argument | none sent |
| fewer workflows, or a later page | `--limit N`, `--page N`, `--max-pages N` | every page, bounded |

## Heuristics

- `workflow start` is a trigger, not a run: the dispatch answers no run id. `run list` right
  after shows the execution it started (`gitany run --agent-skill-doc`).
- It triggers a real run, so it is destructive in effect: `--yes` off a terminal, and `--dry-run`
  shows the request first.
- `workflow list` answers id, name, path and state: the id is what `start` takes.

## Scenarios

| To | In order | See |
|---|---|---|
| start CI on demand | `workflow list` → `workflow start <id> --ref main` → `run list` | `gitany run --agent-skill-doc` |
| watch CI | `run list` → `run watch` → `run logs` | `gitany run --agent-skill-doc` |
| a release pipeline | `tag create` → `workflow start release.yml --ref v1.2.0` | `gitany tag --agent-skill-doc` |

## Reference

- Shapes: `workflow list` `workflow[]`, `workflow start` `action` — `gitany schema workflow.list`.
- Exit codes: 2 usage or `unsupported`, 5 the platform refused, 7 not found.
- Flags: `gitany workflow <verb> --help`.

## See also

`gitany run --agent-skill-doc` — the executions; `gitany api --agent-skill-doc` — pipeline
schedules on GitLab, Gitee's own pipeline API.
