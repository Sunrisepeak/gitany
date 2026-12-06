---
name: gitany-member
description: List, read, add and remove the people of a repository, an organization or a team, with one role vocabulary across platforms; list and cancel pending invitations. Use when access is granted, changed, audited or revoked.
license: Apache-2.0
---

# member — people and their roles

A member is a person with a role in a scope: a repository (`-R`), an organization (`--org`) or
a team (`--team org/slug`). gitany speaks one vocabulary and maps it to each platform's words;
`native_role` is the platform's own word, `source` where the role comes from.

| Scope | Roles, weakest first | GitHub's words |
|---|---|---|
| repository | `read` `triage` `write` `maintain` `admin` | pull, triage, push, maintain, admin |
| organization | `member` `owner` | member, admin |
| team | `member` `maintainer` | member, maintainer |

## Start here

```console
$ gitany member list -R github.com/acme/my-tool
$ gitany member get octocat -R github.com/acme/my-tool
$ gitany member add octocat --role write -R github.com/acme/my-tool --dry-run
$ gitany member remove octocat --team acme/core --dry-run
$ gitany member invitations --org acme
```

| When you need | Add | Default |
|---|---|---|
| an organization's or a team's people | `--org <org>`, `--team <org>/<slug>` | the repository's (`-R`) |
| a role the vocabulary lacks (a custom role) | `--native-role <word>`, sent as it is | — |
| a person who has a role already | `--on-exists update`, `skip` or `fail` | `update` |
| fewer people, or a later page | `--limit N`, `--page N`, `--max-pages N` | every page, bounded |

## Heuristics

- `member add` reads the person first. The same role is `unchanged` and nothing is sent; another
  role is `updated` (`--on-exists skip` leaves it, `fail` is exit 8). A person without access is
  `invited` (the role applies once they accept) or `added`, as the platform answers. A pending
  invitation's role changes in place: a second invitation is never sent.
- `member remove` removes the person's own grant. Not a member is `absent` (exit 0; a pending
  invitation is named). A repository role that comes from a team or the organization is
  `inherited`: nothing is sent, and the answer says where to remove it.
- `source` is `direct`, `team:<slug>` (a team that grants the role), `org` (the organization's
  owners and base permission) or `group:<name>` (GitCode's inherited group); `state` is
  `active`, or `pending` while an invitation waits.
- GitHub: a repository an account owns has one collaborator role, `write` (422 otherwise). An
  organization's writes need a token with `admin:org` (403 without it). Adding a person outside
  the organization to a team invites them to the organization (`pending`).
- GitCode and Gitee read a repository's and an organization's people; their writes are planned
  (exit 2 with the reason). `--team` is GitHub's.
- `member get` of someone who is not a member is exit 7; the remedy names a pending invitation.
- `member cancel-invitation <id>` is destructive: `--yes` off a terminal. The id is the one
  `member invitations` lists; a team's invitation is the organization's (`--org`).
- Rehearse a write with `--dry-run`: each read says what it is for, the write when it is sent.

## Scenarios

| To | In order | See |
|---|---|---|
| onboard | `member add <user> --role write` → `member invitations` → (they accept) → `member get <user>` | — |
| audit | `member list --json` → read `role` and `source` → `member list --org <org>` | — |
| offboard | `member remove <user>` → `inherited`? `member remove <user> --team <org>/<slug>` | — |
| a stale invitation | `member invitations` → `member cancel-invitation <id> --yes` | — |

## Reference

- Shapes: `member list` answers `member[]`, `member get` `member`, `member invitations`
  `invitation[]`, the writes `action` — `gitany schema member.add`.
- Actions: `invited`, `added`, `updated`, `unchanged`, `skipped`, `removed`, `uninvited` (a
  pending membership removed), `absent`, `inherited`; `cancel-invitation` answers `cancelled`.
- Exit codes: 2 usage or unsupported, 5 the platform refused (a missing scope included), 7 not a
  member, 8 another role with `--on-exists fail`.
- Flags: `gitany member <verb> --help`.

## See also

`gitany repo --agent-skill-doc` — the repository; `gitany auth --agent-skill-doc` — a token and
its scopes; `gitany api --agent-skill-doc` — what no verb names.
