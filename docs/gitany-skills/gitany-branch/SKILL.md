---
name: gitany-branch
description: List, create and delete branches. Use when a change needs its own branch, or a pull request needs a head.
license: Apache-2.0
---

# branch — branches (refs)

A branch is a ref that moves. gitany resolves `--ref` (a branch, a tag or a commit id) before
the create; the verb set is the tag's.

## Start here

```console
$ gitany branch list -R github.com/acme/my-tool
$ gitany branch create feature/x --ref main -R github.com/acme/my-tool --dry-run
```

| When you need | Add | Default |
|---|---|---|
| the new branch to start at a branch, a tag or a sha | `--ref <branch\|sha>` | required for a create |
| fewer branches, or a later page | `--limit N`, `--page N`, `--max-pages N` | every page, bounded |

## Heuristics

- A create without `--ref` is refused (exit 2); a `--ref` that resolves to nothing is exit 7.
- `branch delete` is destructive: `--yes` off a terminal. The platform refuses its default
  branch (exit 5, its reason in `error.message`).
- A branch pushed with git is already there: `branch list` before a create when in doubt.
- Commits live on a branch: `commit list --ref <branch>`
  (`gitany commit --agent-skill-doc`).

## Scenarios

| To | In order | See |
|---|---|---|
| propose a change | `branch create feature/x --ref main` → commits (git) → `pr create --head feature/x` | `gitany pr --agent-skill-doc` |
| read a repository | `branch list` → `commit list --ref main` | `gitany commit --agent-skill-doc` |

## Reference

- Shapes: `branch list` answers `ref[]`, the writes `action` — `gitany schema branch.create`.
- Exit codes: 2 usage, 5 the platform refused (its default branch, for one), 7 the ref was not
  found, 8 it already exists.
- Flags: `gitany branch <verb> --help`.

## See also

`gitany tag --agent-skill-doc` — the same verbs for tags; `gitany pr --agent-skill-doc` — a branch
is what a pull request opens from.
