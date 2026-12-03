---
name: gitany-commit
description: Read commits, compare two refs, and see whether a commit's checks passed. Use to see what a branch adds to another, what a sha is, or what its CI said; nothing here writes.
license: Apache-2.0
---

# commit — commits and comparisons

Read-only: a commit's facts, the commits of a ref, and what one ref adds to another. Writing
commits is git's work; gitany reads what the platform holds.

## Start here

```console
$ gitany commit list --ref main --limit 5 -R github.com/acme/my-tool
$ gitany commit compare --base v1.0.0 --head main -R github.com/acme/my-tool
$ gitany commit checks 3f2a9c1 -R github.com/acme/my-tool
```

| When you need | Add | Default |
|---|---|---|
| another ref's commits | `--ref <branch\|sha>` | the platform's default branch |
| fewer commits, or a later page | `--limit N`, `--page N`, `--max-pages N` | every page, bounded |
| what head adds to base, and the reverse | `commit compare --base REF --head REF` | both required |
| whether a commit passed its checks | `commit checks <sha>` | `check[]`: name, status, conclusion, url — GitHub's check runs, then its commit statuses; refused by name elsewhere |

## Heuristics

- `compare` is not served everywhere: a refusal carries `kind: "unsupported"` (exit 2) and the
  platform's reason — `gitany platforms` says which. For those, `gitany api --agent-skill-doc`
  against the platform's diff endpoint.
- A pull request is a living compare: `gitany pr --agent-skill-doc` for the discussion.
- A commit's checks are one list in the run's words: `status` `queued | running | done`, `conclusion`
  `success | failure | cancelled | skipped | none`. A failed one is a run: `gitany run --agent-skill-doc` has its jobs.
- The base of a compare is often a tag: `tag list` → `gitany tag --agent-skill-doc` names the versions.

## Scenarios

| To | In order | See |
|---|---|---|
| read a repository | `repo get` → `commit list` → `release list` | `gitany repo --agent-skill-doc` |
| review a change | `commit compare --base main --head feature/x` → `pr create` | `gitany pr --agent-skill-doc` |
| did this commit pass | `commit checks <sha>` → `run view <id>` of the one that failed | `gitany run --agent-skill-doc` |
| release notes from the diff | `tag list` → `commit compare --base <last tag> --head main` | `gitany release --agent-skill-doc` |

## Reference

- Shapes: `commit get` one `commit`, `commit list` `commit[]`, `compare` one `compare`, `commit checks`
  `check[]` — `gitany schema commit.checks`.
- Exit codes: 2 usage or `unsupported`, 7 the ref was not found.
- Flags: `gitany commit <verb> --help`.

## See also

`gitany tag --agent-skill-doc`, `gitany branch --agent-skill-doc` — the refs a compare reads;
`gitany pr --agent-skill-doc` — what a change carries.
