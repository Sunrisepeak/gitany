---
name: gitany
description: The map of the gitany CLI: one static binary for releases, assets, issues, pull requests and CI runs on GitHub, GitLab, Gitee and GitCode, or a platform described by a TOML file. Read first: the rules, the scenario that fits a task and the skills it runs through, the global heuristics, and how to diagnose a refusal locally.
license: Apache-2.0
---

# gitany — the map for agents

One CLI for GitHub, GitLab, Gitee, GitCode and the platforms a TOML file describes. Every
answer is one envelope (`gitany.v1`); every write rehearses with `--dry-run`; a token never
reaches argv or a URL. The repository is https://github.com/Sunrisepeak/gitany; every link
below is relative to this skill's directory, `docs/agent-skills/gitany/`.

## The rules

- A token travels in a request header, only to its account's hosts, and never after a redirect.
- Every byte of output passes one fail-closed sanitizer: the token is masked by value, and
  credential-shaped residue refuses the whole answer.
- A platform's error body is hostile input: parsed to a kind and a message, never echoed.
- A write rehearses with `--dry-run` first; a destructive verb wants `--yes` off a terminal.
- Support is data: a verb a platform does not serve refuses with `kind: "unsupported"` and the
  platform's reason (exit 2) — never a silent fall-through to another platform.
- The exit code is the error's class: [the contract](../../contract.md).

## Pick by scenario

| To | In order | The decisions are in |
|---|---|---|
| add an account | `auth add` → `auth test` | [auth](../gitany-auth/SKILL.md) |
| read a repository | `repo get` → `commit list` → `release list` → `run list` | [repo](../gitany-repo/SKILL.md), [commit](../gitany-commit/SKILL.md), [release](../gitany-release/SKILL.md), [run](../gitany-run/SKILL.md) |
| propose a change | `issue create` → push a branch (git) → `pr create` → `pr labels` → `pr merge` | [issue](../gitany-issue/SKILL.md), [pr](../gitany-pr/SKILL.md), [label](../gitany-label/SKILL.md) |
| ship a release | `tag create` → `release create` → `asset upload` → `asset verify` → `release edit --draft false` | [tag](../gitany-tag/SKILL.md), [release](../gitany-release/SKILL.md), [asset](../gitany-asset/SKILL.md) |
| mirror everywhere | accounts and a plan → `mirror --dry-run` → `mirror` → `history` | [mirror](../gitany-mirror/SKILL.md), [history](../gitany-history/SKILL.md) |
| watch CI | `run list` → `run view` → `run logs` → `workflow start` | [run](../gitany-run/SKILL.md), [workflow](../gitany-workflow/SKILL.md) |
| find something | `search repo`, `search issue`, `search pr`, `search code` | [search](../gitany-search/SKILL.md) |
| call what no verb names | `platforms show <id>` → `api` | [api](../gitany-api/SKILL.md), [platforms](../gitany-platforms/SKILL.md) |
| a platform of your own | the TOML → `platforms validate` → `platforms add` | [platforms](../gitany-platforms/SKILL.md), [the grammar](../../platforms.md) |
| change gitany itself | the issue → the pull request → the repository's skill | [contributing](../../../.agents/skills/gitany-contributing/SKILL.md) |

Every command answers its skill: `gitany <command> --agent-skill-doc`. The index of them, with
each description, ends this skill.

## Heuristics

- `-R host/owner/repo` names the platform by its host; a bare `owner/repo` needs `--platform`.
  `repo set-default` pins a checkout's target so later commands can omit `-R`.
- The typed verbs first; `gitany api` only for what no verb names. `gitany schema <noun.verb>`
  before an answer is parsed.
- One account per agent (`--account`) keeps rate budgets apart; a pool spreads a mirror's steps.
- Every list pages alike: `--limit`, `--page`, `--max-pages`. `--json` for anything parsed.
- Every invocation appends one line to `~/.gitany/history.jsonl`
  ([history](../gitany-history/SKILL.md)).

## Diagnose locally

| When | Ask |
|---|---|
| a token is refused, or "no account" | `gitany auth list` (each token as `***last4`), then `gitany auth test <name>` |
| what would be sent | the command with `--dry-run`: method, URL, header names — never a credential |
| what a command answers, or an exit code | `gitany schema <noun.verb>`; the classes in the contract |
| what a run did | `gitany history --last 10`, `--op`, `--run` |
| which setting won | `gitany config list`: the value and its source (flag > env > config > platform default) |
| whether a platform serves a verb | `gitany platforms`, `gitany platforms show <id>` |
| output refused as credential-shaped | the residue is in the data; find it with `--debug-tokens` off CI, never ship it |

## Develop

`gitany issue create --title <title> --body-file <notes>` opens the discussion; `gitany pr create
--head <branch> --base main --title <title> --body-file <notes>` opens the change once git pushed
the branch; `pr labels`, `pr comment`, `pr merge` carry it — [issue](../gitany-issue/SKILL.md),
[pr](../gitany-pr/SKILL.md). To change gitany itself read [the rules](../../../AGENTS.md), then
[contributing](../../../.agents/skills/gitany-contributing/SKILL.md); a bug is reported with
[reporting an issue](../../../.agents/skills/gitany-report-issue/SKILL.md).
