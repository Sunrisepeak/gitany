---
name: gitany-commit
description: Read commits and compare two refs. Use to see what a branch adds to another, or what a sha is; nothing here writes.
license: Apache-2.0
---

# commit — commits and comparisons

Read-only: a commit's facts, the commits of a ref, and what one ref adds to another. Writing
commits is git's work; gitany reads what the platform holds.

## Start here

```console
$ gitany commit list --ref main --limit 5 -R github.com/acme/my-tool
$ gitany commit compare --base v1.0.0 --head main -R github.com/acme/my-tool
```

| When you need | Add | Default |
|---|---|---|
| another ref's commits | `--ref <branch\|sha>` | the platform's default branch |
| fewer commits, or a later page | `--limit N`, `--page N`, `--max-pages N` | every page, bounded |
| what head adds to base, and the reverse | `commit compare --base REF --head REF` | both required |

## Heuristics

- `compare` is not served everywhere: a refusal carries `kind: "unsupported"` (exit 2) and the
  platform's reason — `gitany platforms` says which. For those, [api](../gitany-api/SKILL.md)
  against the platform's diff endpoint.
- A pull request is a living compare: [pr](../gitany-pr/SKILL.md) for the discussion.
- The base of a compare is often a tag: [tag list](../gitany-tag/SKILL.md) names the versions.

## Scenarios

| To | In order | See |
|---|---|---|
| read a repository | `repo get` → `commit list` → `release list` | [repo](../gitany-repo/SKILL.md) |
| review a change | `commit compare --base main --head feature/x` → `pr create` | [pr](../gitany-pr/SKILL.md) |
| release notes from the diff | `tag list` → `commit compare --base <last tag> --head main` | [release](../gitany-release/SKILL.md) |

## Reference

- Shapes: `commit get` one `commit`, `commit list` `commit[]`, `compare` one `compare` —
  `gitany schema commit.compare`.
- Exit codes: 2 usage or `unsupported`, 7 the ref was not found.
- Flags: `gitany commit <verb> --help`.

## See also

[tag](../gitany-tag/SKILL.md), [branch](../gitany-branch/SKILL.md) — the refs a compare reads;
[pr](../gitany-pr/SKILL.md) — what a change carries.
