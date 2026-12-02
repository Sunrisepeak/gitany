---
name: gitany-milestone
description: List a repository's milestones with their due dates and counts. Use when work is grouped by a date or a release; creating one is the platform's own endpoint.
license: Apache-2.0
---

# milestone — milestones

A milestone groups issues and pull requests under a title and a due date. gitany reads them;
creating or editing one is the platform's own endpoint through [api](../gitany-api/SKILL.md).

## Start here

```console
$ gitany milestone list -R github.com/acme/my-tool
```

| When you need | Add | Default |
|---|---|---|
| fewer milestones, or a later page | `--limit N`, `--page N`, `--max-pages N` | every page, bounded |
| only the open or the closed ones | `--state open\|closed\|all`, where the platform's row declares it | the platform's own default — GitHub carries no `--state` here and refuses it by name |

## Heuristics

- One verb only: `milestone list`. A create goes through `gitany api` with the platform's
  milestones endpoint — `gitany platforms show <id>` prints the rows the verbs use, as a model.
- A declared option either changes the request or is refused by name: when `--state` is
  refused, the remedy names the platform's own field, through `gitany api`.
- A milestone's open and closed counts say whether a release is ready to ship
  ([release](../gitany-release/SKILL.md)).
- Not every platform serves it: `gitany platforms` says before a request is spent.

## Scenarios

| To | In order | See |
|---|---|---|
| plan a release | `milestone list` → `issue list` (what is open) → `release create` | [issue](../gitany-issue/SKILL.md), [release](../gitany-release/SKILL.md) |
| triage | `label list` → `milestone list` | [label](../gitany-label/SKILL.md) |

## Reference

- Shapes: `milestone list` answers `milestone[]` — `gitany schema milestone.list`.
- Exit codes: 2 usage or `unsupported`, 7 not found.
- Flags: `gitany milestone list --help`.

## See also

[issue](../gitany-issue/SKILL.md), [pr](../gitany-pr/SKILL.md) — what a milestone groups;
[api](../gitany-api/SKILL.md) — creating one.
