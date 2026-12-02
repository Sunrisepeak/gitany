---
name: gitany-issue
description: Open, read, discuss, close and reopen issues. Use when a bug or a proposal is written up, triaged or followed on any platform.
license: Apache-2.0
---

# issue — issues

An issue is a repository's discussion record: a title is all a creation needs. The discussion
verbs are the pull request's — edit, comment, comments.

## Start here

```console
$ gitany issue list -R github.com/acme/my-tool
$ gitany issue create --title "upload fails on gitee" --body "steps to reproduce" -R github.com/acme/my-tool --dry-run
```

| When you need | Add | Default |
|---|---|---|
| a long body from a file (or stdin with `-`) | `--body-file notes.md` | `--body <text>`, or none |
| closed issues too | `--state open\|closed\|all` | `open` |
| fewer issues, or a later page | `--limit N`, `--page N`, `--max-pages N` | every page, bounded |

## Heuristics

- A good bug body carries the failing command, its `--dry-run` plan and the `--json` answer
  (`error.kind`, `error.exit`): the repository's
  [reporting an issue](../../../.agents/skills/gitany-report-issue/SKILL.md).
- `issue close` is destructive: `--yes` off a terminal; `issue reopen` rehearses with `--dry-run`.
- `issue labels N --labels a,b` adds labels; `issue create --labels a,b` starts with them where
  the platform's create takes them (GitHub, GitLab) — elsewhere the refusal names the option.
- A proposal becomes a pull request: open the issue first when the design is open, then
  [pr create](../gitany-pr/SKILL.md).
- Triage vocabulary lives in [label](../gitany-label/SKILL.md); a date or a release groups work in
  [milestone](../gitany-milestone/SKILL.md) (reading only).

## Scenarios

| To | In order | See |
|---|---|---|
| propose a change | `issue create` → `branch create` → commits and `git push` → `pr create` | [pr](../gitany-pr/SKILL.md), [branch](../gitany-branch/SKILL.md) |
| triage | `label list` → `issue list --state open --limit 50` | [label](../gitany-label/SKILL.md) |
| find a report | `search issue "<words>"` → `issue get N` | [search](../gitany-search/SKILL.md) |

## Reference

- Shapes: `issue list` answers `issue[]`, `issue get` one `issue` — the labels and the text included —
  `issue comments` `comment[]`, the writes `action` — `gitany schema issue.create`.
- Exit codes: 2 usage, 5 the platform refused, 7 not found.
- Flags: `gitany issue <verb> --help`; the tree: `gitany schema issue`.

## See also

[pr](../gitany-pr/SKILL.md) — where a proposal lands; [label](../gitany-label/SKILL.md),
[milestone](../gitany-milestone/SKILL.md) — triage; [search](../gitany-search/SKILL.md) —
finding reports across repositories.
