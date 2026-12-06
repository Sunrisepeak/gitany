---
name: gitany-auth
description: Add, test, list, rotate and remove accounts and their tokens. Use before anything that needs a credential, when a token is refused, or when a person has to tell tokens apart.
license: Apache-2.0
---

# auth — accounts and tokens

An account names a platform, a host (for a self-managed instance) and a token's source. Tokens
come from stdin, an environment variable or a 0600 file — never argv, never a URL. One added
from stdin is kept in the system's keyring (Keychain, Credential Manager, the Secret Service) and
the config names its entry; where there is no keyring it is a vault record in
`~/.gitany/config.toml` (0600), and `meta.degradations` says why.

## Start here

```console
$ gitany auth add ci-gitee --platform gitee --token-env GITEE_TOKEN
$ gitany auth list
$ gitany auth test <name>
```

A person at a terminal names no source and is asked for the token, unechoed:
`gitany auth add my-github --platform github`, paste, Enter. An agent pipes it —
`echo <token> | gitany auth add my-github --platform github --token-stdin` — or names a variable.

| When you need | Add | Default |
|---|---|---|
| a token from the environment (CI, a masked secret) | `--token-env GITHUB_TOKEN` | a pipe must name its source |
| a mounted secret | `--token-file /run/secrets/token` (0600) | — |
| a self-managed instance | `--host gitlab.example.com` | the platform's own host |
| the account that wins when several match | `--default` | the scope's default, else the first |
| to know the token is right before it is kept | `--verify` | no request at add time |
| where a token from stdin is kept | `--storage keyring` (strict: exit 3 if there is none) or `vault` | `auto`: the keyring, else a vault record |

## Heuristics

- The name is yours and says the purpose: `my-github` for a person, `ci-gitee` for automation.
- Exit 3, a token refused: `auth test <name>` asks the platform who the token is (a real request).
  Exit 2, "no account configured": `auth list` says what there is, and for which platform and host.
- `auth list` shows a token as `***last4` — a person tells tokens apart with it. `--json` states
  the storage form (`ga1`), never a hint.
- Several accounts of one platform: `auth use NAME` picks the default of that platform and host.
- `auth rotate NAME` replaces a token and keeps the name, the default and the pool membership;
  it probes the new token before it replaces the old one.
- `auth token NAME` prints the token for a credential helper; a terminal needs `--show-token`.
- `GITANY_TOKEN_<PLATFORM>` in the environment is an account named `env:<platform>` with no file.
- Exit 3, "its token is in the keyring, which cannot be read now": unlock it, set
  `GITANY_TOKEN_<PLATFORM>` for the run, or `auth migrate --to vault` where it can be read.
  `GITANY_KEYRING=off` keeps new tokens out of the keyring; `self doctor` says which keyring and why not.
- Going back to a gitany before 2026.12.6.1: `auth migrate --to vault` first — an older one does not
  read `token-keyring` and finds no token (exit 3).

## Scenarios

| To | In order | See |
|---|---|---|
| add an account | `auth add` → `auth test` → `auth list` | this skill |
| mirror with several accounts | one account each → a `[pool]` in the config → `mirror --pool` | `gitany mirror --agent-skill-doc`, `gitany config --agent-skill-doc` |
| a self-managed GitLab | `auth add … --host H` → every verb with `-R H/owner/repo` | `gitany repo --agent-skill-doc` |
| a platform of your own | `platforms add` → `auth add … --platform <id>` | `gitany platforms --agent-skill-doc` |

## Reference

- Verbs: `list`, `add`, `test [--all]`, `use`, `rename`, `rotate` (written back where it is), `remove`
  (`--yes` off a terminal; the keyring entry goes too), `migrate` (plaintext tokens become vault
  records; `--to keyring|vault` moves them, one account at a time), `token`.
- `auth list --json` states each token's `storage` (`keyring`, `vault`, `env`, `file`, `plain`).
- `auth test` answers status, latency, the login and the remaining budget.
- Exit codes: 2 usage or config, 3 the token was refused or never resolved, 4 the budget answered.
- Flags: `gitany auth <verb> --help`.

## See also

`gitany config --agent-skill-doc` — the file the accounts live in;
`gitany platforms --agent-skill-doc` — what each platform serves.
