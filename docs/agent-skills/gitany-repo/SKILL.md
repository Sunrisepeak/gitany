---
name: gitany-repo
description: Create, inspect, update, delete or archive a repository and pin a checkout's default target. Use when a repository itself is the object: its facts, its visibility, its existence on one more platform.
license: Apache-2.0
---

# repo — repositories

A repository is the target of everything else. `-R owner/repo`, `-R host/owner/repo` or a URL
names it; `repo set-default` pins the checkout's target so later commands can omit `-R`.

## Start here

```console
$ gitany repo get -R github.com/acme/my-tool
$ gitany repo create my-tool --description "demo" --visibility public --dry-run
```

| When you need | Add | Default |
|---|---|---|
| the repository under an organization | `--org <owner>` | the account's own |
| an existing repository to be an error | `--on-exists fail` | `skip`: reported, never modified |
| a description, a visibility | `--description`, `--visibility public\|private` | the platform's |
| a new name, a new visibility, a new description | `repo update --name/--visibility/--description` | at least one required |

## Heuristics

- Ensured, never overwritten: `repo create` on an existing repository reports it.
- `repo delete` and `repo archive` are destructive: `--yes` off a terminal; they read first, and
  a missing one is reported rather than failed. An archived repository is read-only afterwards.
- `repo set-default TARGET` writes this checkout's `.git/config`: no network, no account.
- A bare `owner/repo` needs `--platform`; `-R host/owner/repo` names it by the host
  ([the map](../gitany/SKILL.md)).

## Scenarios

| To | In order | See |
|---|---|---|
| read a repository | `repo get` → `commit list` → `release list` → `run list` | [commit](../gitany-commit/SKILL.md), [release](../gitany-release/SKILL.md), [run](../gitany-run/SKILL.md) |
| start a project on every platform | `repo create` per platform (or a plan → `mirror`) | [mirror](../gitany-mirror/SKILL.md) |
| propose a change | `repo set-default` → `branch create` → `pr create` | [pr](../gitany-pr/SKILL.md) |

## Reference

- Shapes: `repo get` one `repo`, `repo list` `repo[]`, the writes `action` — `gitany schema repo.get`.
- Exit codes: 2 usage or `unsupported` (a platform that archives no repository through its API),
  5 the platform refused, 7 not found, 8 `--on-exists fail` met an existing repository.
- Flags: `gitany repo <verb> --help`; the tree: `gitany schema repo`.

## See also

[platforms](../gitany-platforms/SKILL.md) — what each platform serves a repository;
[mirror](../gitany-mirror/SKILL.md) — ensure many repositories at once.
