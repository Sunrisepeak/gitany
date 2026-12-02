---
name: gitany-tag
description: List, create and delete tags. Use when a release needs its tag, a comparison needs a base, or a ref has to point at a commit.
license: Apache-2.0
---

# tag — tags (refs)

A tag points at a commit. gitany resolves `--ref` (a branch, a tag or a commit id) before the
create, and the plan shows the sha it resolved. Releases reference tags: make the tag first.

## Start here

```console
$ gitany tag list -R github.com/acme/my-tool
$ gitany tag create v1.2.0 --ref main -R github.com/acme/my-tool --dry-run
```

| When you need | Add | Default |
|---|---|---|
| the tag to point at a branch, a tag or a sha | `--ref <branch\|sha>` | required for a create |
| fewer tags, or a later page | `--limit N`, `--page N`, `--max-pages N` | every page, bounded |
| another platform than the host says | `--platform <id>` | the host of `-R` |

## Heuristics

- A create without `--ref` is refused (exit 2); a `--ref` that resolves to nothing is exit 7.
- `tag delete` is destructive: `--yes` off a terminal, and it reads the tag first.
- A tag that already exists is the platform's refusal (exit 8 or 5, its reason in `error.message`):
  list first when the tag may exist.
- Branches answer to the same verbs under [branch](../gitany-branch/SKILL.md).

## Scenarios

| To | In order | See |
|---|---|---|
| ship a release | `tag create` → `release create` → `asset upload` → `asset verify` | [release](../gitany-release/SKILL.md) |
| compare two versions | `tag list` → `commit compare --base v1.0.0 --head v1.1.0` | [commit](../gitany-commit/SKILL.md) |
| mirror a release everywhere | the tag exists on every target → a plan → `mirror` | [mirror](../gitany-mirror/SKILL.md) |

## Reference

- Shapes: `tag list` answers `ref[]`, the writes answer `action` — `gitany schema tag.create`.
- Exit codes: 2 usage, 5 the platform refused, 7 the ref was not found, 8 it already exists.
- Flags: `gitany tag <verb> --help`; the tree: `gitany schema tag`.

## See also

[branch](../gitany-branch/SKILL.md) — the same verbs for branches; [release](../gitany-release/SKILL.md) —
releases tag too; the repository's [publishing a release](../../../.agents/skills/gitany-publish-release/SKILL.md).
