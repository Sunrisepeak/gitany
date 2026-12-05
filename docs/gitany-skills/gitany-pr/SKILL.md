---
name: gitany-pr
description: Open, read, discuss, label, merge, close and reopen pull requests (GitLab: merge requests). Use when a change is proposed, reviewed or merged on any platform; a branch is its head.
license: Apache-2.0
---

# pr — pull requests (GitLab: merge requests)

The noun is gitany's; GitLab's merge requests answer to it. A pull request needs a head and a
base — both branches of the same repository — and a title. Git pushes the branch; gitany opens
the request.

## Start here

```console
$ gitany pr create --head feature/x --base main --title "x" --body "what changed" -R github.com/acme/my-tool --dry-run
$ gitany pr update-branch 12 -R github.com/acme/my-tool --dry-run
$ gitany pr merge 12 --admin --yes -R github.com/acme/my-tool --dry-run
```

| When you need | Add | Default |
|---|---|---|
| the text from a file (or stdin with `-`) | `--body-file notes.md` | `--body <text>`, or none |
| closed or merged requests too | `--state open\|closed\|all` | `open` |
| fewer requests, or a later page | `--limit N`, `--page N`, `--max-pages N` | every page, bounded |
| one account for the request | `--account <name>` | the scope's default |

## Heuristics

- The head must be on the platform: `git push` first; `branch list` → `gitany branch --agent-skill-doc`
  says whether it is.
- `pr edit` takes `--title`, `--body`, `--body-file` — at least one; `pr comment` takes
  `--body` or `--body-file`. Keep long prose out of argv: `--body-file -` reads stdin.
- `pr labels N --labels a,b` adds labels; the labels themselves are `gitany label --agent-skill-doc`'s.
- `pr get N` carries `draft`, `mergeable`, `merge_state`, `files_changed` and `commits` beside the
  discussion fields, and where a push goes: `base_sha`, `head_repo` (a fork's, not the base's; null
  when it was deleted) and `maintainer_can_modify`. A null means the platform has not said, never
  false: a list states `draft`, the two commits and `head_repo`, and no mergeability or flag.
- `merge_state` is `clean`, `conflict`, `blocked`, `behind`, `draft`, `unstable`, `unknown` or `other`.
  `unknown` is the platform saying it has not computed it yet (GitHub does so on a first read; it
  says `unknown` of a merged request for ever); `pr get N --wait-mergeable S` reads again every 2 s
  while the request is open, and a wait that runs out is the last read plus a degradation, not an error.
- `pr files N` lists the changed files (`path`, `previous_path`, `status`, `additions`, `deletions`,
  `changes`); `pr reviews N` lists review state (`user`, `state`, `submitted_at`, `body`). Comments
  are the discussion; reviews are state.
- `pr merge N --method squash` picks the way where the platform has more than one (GitHub: merge,
  squash, rebase; GitLab: merge, squash); a platform that states one way refuses the others by name.
- `pr merge` reads the request first: a draft, a merged/closed one, a conflict/blocked/behind
  state, or an unset mergeability is refused before the merge. `--wait-mergeable S` re-reads every
  2 s while the platform is still computing; a platform that states no mergeability is left to decide
  (and refuses `--wait-mergeable` by name).
- `blocked` and `behind` are the platform's prediction for an ordinary caller. An administrator the
  rules let through passes `--admin`: the request is sent and the platform decides (a degradation
  says so). A draft, a conflict, a closed or merged request and a moved head stay refused. GitHub
  serves `--admin`; the other platforms refuse it by name until a bypass is measured there.
- `pr update-branch N [--expect-head <sha>]` asks the platform to bring the head up to date with its
  base (GitHub merges the base in). It answers `requested`: the push comes after the answer, so read
  the new head with `pr get N`, then `pr merge N --expect-head <new>`. GitLab's rebase is another
  operation and is refused with that reason.
- Marking a draft ready for review has no verb: GitHub's REST API has no route for it (its web page,
  or the GraphQL mutation `markPullRequestReadyForReview`).
- `pr merge N --expect-head <sha>` reads the request first and merges nothing when its head is
  another commit (exit 8): the change moved since it was read. GitHub is sent the sha too, so the
  platform refuses a head that moved after the read.
- `pr merge N --subject <text> --body <text>` name the commit the merge lands (GitHub's
  `commit_title`/`commit_message`, GitLab's `squash_commit_message`/`merge_commit_message`): a
  platform that states neither refuses them by name.
- `pr merge` and `pr close` are destructive: `--yes` off a terminal. `pr reopen` is a write
  that rehearses with `--dry-run`.
- `pr comments N` reads the discussion; `pr get N` the request itself.

## Scenarios

| To | In order | See |
|---|---|---|
| propose a change | `issue create` → `branch create` → commits and `git push` → `pr create` → `pr labels` → `pr merge` | `gitany issue --agent-skill-doc`, `gitany branch --agent-skill-doc` |
| review a change | `commit compare --base main --head feature/x` → `pr get` → `pr comment` | `gitany commit --agent-skill-doc` |
| watch it land | `pr get N` → `run list` (the CI it triggered) | `gitany run --agent-skill-doc` |
| contribute to gitany itself | the same, on the gitany repository | [contributing](../../../.agents/skills/gitany-contributing/SKILL.md) |

## Reference

- Shapes: `pr list` answers `pr[]`, `pr get` one `pr` — the labels, the text and the commit of its head included —
  `pr comments` `comment[]`, the writes `action` — `gitany schema pr.create`.
- Exit codes: 2 usage (or `unsupported`: some platforms close no pull request through the API),
  5 the platform refused, 7 not found, 8 a conflict.
- Flags: `gitany pr <verb> --help`; the tree: `gitany schema pr`.

## See also

`gitany issue --agent-skill-doc` — the same discussion verbs; `gitany label --agent-skill-doc` —
what `pr labels` applies; `gitany run --agent-skill-doc` — the CI a request triggers.
