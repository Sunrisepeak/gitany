---
name: gitany-search
description: Search repositories, issues, pull requests and code through each platform's own search. Use to find something before reading it with the typed verbs.
license: Apache-2.0
---

# search — the platform's search

One verb per kind — `search repo`, `search issue`, `search pr`, `search code` — each backed by
that platform's own search API. The query travels as the platform's search box takes it: its
operators, its language (`repo:acme/my-tool` on GitHub, `scope` filters on GitLab).

## Start here

```console
$ gitany search repo gitany -R github.com/acme/my-tool
$ gitany search issue "upload fails" -R github.com/acme/my-tool --limit 10
```

| When you need | Add | Default |
|---|---|---|
| fewer hits, or a later page | `--limit N`, `--page N`, `--max-pages N` | every page, bounded |
| the platform named, not inferred | `--platform <id>` | the host of `-R` |

## Heuristics

- Search is cross-repository: `-R` names the platform, and narrows only when the query itself
  says so (`repo:owner/name` on GitHub).
- Every hit is one shape: `kind, id, title, repo, path, url, updated_at` — `gitany schema
  search.repo`. A code hit carries no id or time; its `path` says where it lives.
- A kind a platform does not serve refuses with `kind: "unsupported"` and the reason (exit 2):
  Gitee serves no pull-request or code search; GitLab no code shape; GitCode no pull-request or
  code search (measured with a credential: `search/code` answers 404).
- Budgets differ from the API's: GitHub's search answers 10/min without an account and 30 with;
  GitLab's global search needs an account; Gitee's answers without one.
- Then read the hit with the typed verb it names: `issue get` → `gitany issue --agent-skill-doc`,
  `pr get` → `gitany pr --agent-skill-doc`, `repo get` → `gitany repo --agent-skill-doc`.

## Scenarios

| To | In order | See |
|---|---|---|
| find a report | `search issue "<words>"` → `issue get N` | `gitany issue --agent-skill-doc` |
| find a change | `search pr "<words>"` → `pr get N` → `pr comments N` | `gitany pr --agent-skill-doc` |
| find where something lives | `search code "<symbol>"` → `commit list --ref <branch>` | `gitany commit --agent-skill-doc` |

## Reference

- Shapes: every kind answers `search_result[]` — `gitany schema search.code`.
- Exit codes: 2 usage or `unsupported`, 4 the search budget answered (Retry-After honoured), 5
  the platform refused.
- Flags: `gitany search <kind> --help`.

## See also

`gitany platforms --agent-skill-doc` — who serves what; `gitany api --agent-skill-doc` —
a search the rows do not shape.
