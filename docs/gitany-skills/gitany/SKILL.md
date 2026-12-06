---
name: gitany
description: The map of the gitany CLI: one static binary for releases, assets, issues, pull requests, CI runs and members on GitHub, GitLab, Gitee and GitCode, or a platform described by a TOML file. Read first: the rules, the scenario that fits a task and the skills it runs through, the global heuristics, and how to diagnose a refusal locally.
license: Apache-2.0
---

# gitany — the map for agents

One CLI for GitHub, GitLab, Gitee, GitCode and the platforms a TOML file describes. Every
answer is one envelope (`gitany.v1`); every write rehearses with `--dry-run`; a token never
reaches argv or a URL. The repository is https://github.com/Sunrisepeak/gitany; every link
below is relative to this skill's directory, `docs/gitany-skills/gitany/`.

## The rules

- A token travels in a request header, only to its account's hosts, and never after a redirect;
  a redirect to bytes (an artifact, a log) is read without it. `--anonymous` sends none at all.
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
| add an account | `auth add` → `auth test` | `gitany auth --agent-skill-doc` |
| read a repository | `repo get` → `commit list` → `release list` → `run list` | `gitany repo --agent-skill-doc`, `gitany commit --agent-skill-doc`, `gitany release --agent-skill-doc`, `gitany run --agent-skill-doc` |
| propose a change | `issue create` → push a branch (git) → `pr create` → `pr labels` → `pr merge` | `gitany issue --agent-skill-doc`, `gitany pr --agent-skill-doc`, `gitany label --agent-skill-doc` |
| ship a release | `tag create` → `release create` → `asset upload` → `asset verify` → `release edit --draft false` | `gitany tag --agent-skill-doc`, `gitany release --agent-skill-doc`, `gitany asset --agent-skill-doc` |
| manage the tool | `gitany self auth`, `gitany self config`, `gitany self platforms`, `gitany self schema`, `gitany self history` | `gitany self --agent-skill-doc` |
| mirror everywhere | accounts and a plan → `mirror --dry-run` → `mirror` → `history` | `gitany mirror --agent-skill-doc`, `gitany history --agent-skill-doc` |
| watch CI | `run list` → `run watch` → `run logs` → `workflow start` | `gitany run --agent-skill-doc`, `gitany workflow --agent-skill-doc` |
| gate on CI's output | `run list --sha <head> --event push` → `run download` | `gitany run --agent-skill-doc` |
| change one file elsewhere | `file get` → `file put --expect-sha` | `gitany file --agent-skill-doc` |
| grant or revoke access | `member list` → `member add <user> --role <role>` → `member invitations` → `member remove` | `gitany member --agent-skill-doc` |
| find something | `search repo`, `search issue`, `search pr`, `search code` | `gitany search --agent-skill-doc` |
| call what no verb names | `platforms show <id>` → `api` | `gitany api --agent-skill-doc`, `gitany platforms --agent-skill-doc` |
| a platform of your own | the TOML → `platforms validate` → `platforms add` | `gitany platforms --agent-skill-doc`, [the grammar](../../platforms.md) |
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
- A draft release is read by tag through a list fallback; its assets are listed and downloaded by
  id. A proxy in the environment is used (`HTTPS_PROXY`, `ALL_PROXY`, `NO_PROXY`), never an argv
  flag. An upload with the same name and a different digest is a conflict (8) unless `--replace`.
- Time is bounded twice: each wait for the network by `[http] timeout` (30 s), the whole command
  by `--timeout` (unset; 120 s in CI for a verb that moves no file). A bound that fires is
  `kind: "timeout"`, exit 5. A script's guarantees are [the scripted profile](../../profile.md).
- Every invocation appends one line to `~/.gitany/history.jsonl`
  (`gitany history --agent-skill-doc`).

## Diagnose locally

| When | Ask |
|---|---|
| a first command fails on a new machine | `gitany self doctor`: the version, the home, the accounts, the proxy, the roots, the keyring, and how fast each platform answers |
| a token is refused, or "no account" | `gitany auth list` (each token as `***last4`), then `gitany auth test <name>` |
| what would be sent | the command with `--dry-run`: method, URL, header names — never a credential |
| what a command answers, or an exit code | `gitany schema <noun.verb>`; the classes in the contract |
| what a run did | `gitany history --last 10`, `--op`, `--run` |
| which setting won | `gitany config list`: the value and its source (`environment`, `config` or `default`) |
| whether a platform serves a verb | `gitany platforms`, `gitany platforms show <id>` |
| output refused as credential-shaped | the residue is in the data; find it with `--debug-tokens` off CI, never ship it |

## Develop

`gitany issue create --title <title> --body-file <notes>` opens the discussion; `gitany pr create
--head <branch> --base main --title <title> --body-file <notes>` opens the change once git pushed
the branch; `pr labels`, `pr comment`, `pr merge` carry it — `gitany issue --agent-skill-doc`,
`gitany pr --agent-skill-doc`. To change gitany itself read [the rules](../../../AGENTS.md), then
[contributing](../../../.agents/skills/gitany-contributing/SKILL.md); a bug is reported with
[reporting an issue](../../../.agents/skills/gitany-report-issue/SKILL.md).
