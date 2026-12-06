# gitany

> One static CLI for releases, issues, pull requests and CI runs — on any git platform.

[![CI](https://github.com/Sunrisepeak/gitany/actions/workflows/ci.yml/badge.svg)](https://github.com/Sunrisepeak/gitany/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/Sunrisepeak/gitany)](https://github.com/Sunrisepeak/gitany/releases)
[![License](https://img.shields.io/badge/license-Apache--2.0-blue)](LICENSE)

[![built with: mcpp](https://img.shields.io/badge/built%20with-mcpp-8E24AA)](https://github.com/mcpp-community/mcpp)
[![C++ 23](https://img.shields.io/badge/C%2B%2B%2023-Modules-00599C)](AGENTS.md)
[![platforms](https://img.shields.io/badge/platforms-github%20%7C%20gitlab%20%7C%20gitee%20%7C%20gitcode%20%7C%20yours-0E7C7B)](https://github.com/Sunrisepeak/gitany#quick-start)

**English** | [简体中文](README.zh-CN.md) · [Docs](docs/README.md) · [mcpp](https://github.com/mcpp-community/mcpp) · [xlings](https://github.com/openxlings/xlings) · [xim-pkgindex](https://index.xlings.org/packages/gitany/) · [OpenKal](https://github.com/mcpplibs/openkal) · [Releases](https://github.com/Sunrisepeak/gitany/releases)

One command surface over git hosting platforms: releases and assets, issues, pull requests, CI runs and members are
typed verbs — same names, same `--json` envelope, same exit codes on every platform. Four platforms are built in; a fifth
is a TOML file. A token travels in a header, never in a URL or on the command line. C++23 modules, built with
[mcpp](https://github.com/mcpp-community/mcpp), shipped as one static binary through [OpenKal](https://github.com/mcpplibs/openkal).

## Quick start

### Install

Install with [xlings](https://github.com/openxlings/xlings) — a package manager for Linux, macOS and Windows; `xlings use` switches versions.

```console
xlings install gitany
```

<details>
<summary>Don't have xlings yet? Click for the install command</summary>

Linux / macOS

```console
curl -fsSL https://d2learn.org/xlings-install.sh | bash
```

Windows — PowerShell

```console
irm https://d2learn.org/xlings-install.ps1.txt | iex
```

On Windows the image does not yet resolve names or find roots by itself (mcpplibs/openkal#73):
`gitany self doctor` says so. Meanwhile, from PowerShell (what was measured on a Windows runner):

```powershell
# on the drive gitany runs from: the system's name servers, then its roots as one PEM
mkdir \etc\ssl -Force > $null
(Get-DnsClientServerAddress -AddressFamily IPv4 | ? ServerAddresses).ServerAddresses | Select -Unique | % { "nameserver $_" } | Set-Content \etc\resolv.conf
$pem = foreach ($c in Get-ChildItem Cert:\LocalMachine\Root) { '-----BEGIN CERTIFICATE-----'; [Convert]::ToBase64String($c.RawData, 'InsertLineBreaks'); '-----END CERTIFICATE-----' }
Set-Content \etc\ssl\cert.pem $pem -Encoding ascii
```

</details>

<details>
<summary>Or let an agent do it — a prompt to send</summary>

```text
Install gitany (https://github.com/Sunrisepeak/gitany) with `xlings install gitany`.
If xlings is missing, install it first from its repository (https://github.com/openxlings/xlings).
Then run `gitany --version` to confirm.
```

</details>

### Configure and use

Make a token at [github-tokens](https://github.com/settings/tokens) — fine-grained with `Contents`, `Issues`, `Pull requests`
read and write, or classic with `repo` — and add it; the terminal asks for it, paste and Enter:

```console
gitany auth add my-github --platform github
gitany auth test my-github                              # status 200 · 214 ms · login <you>
gitany release list -R github.com/owner/repo
```

Accounts live in `~/.gitany/config.toml`, and `gitany auth list` shows a token as `***7KxQ`. A token you paste is kept in
the system's keyring (Keychain, Credential Manager, the Secret Service) where there is one, else as a vault record, and
gitany says which. In a script or CI, name the source: `--token-stdin`, `--token-env GITHUB_TOKEN` or `--token-file PATH`.

<details open>
<summary>GitLab — a personal access token, made at <a href="https://gitlab.com/-/user_settings/personal_access_tokens">gitlab-tokens</a>.</summary>

Scope `api`; a self-managed instance adds `--host gitlab.example.com`.

```console
gitany auth add my-gitlab --platform gitlab
```

</details>

<details>
<summary>Gitee — a private token, made at <a href="https://gitee.com/profile/personal_access_tokens">gitee-tokens</a>.</summary>

Scopes `user_info`, `projects`, `issues`, `pull_requests`.

```console
gitany auth add my-gitee --platform gitee
```

</details>

<details>
<summary>GitCode — a personal access token, made by the <a href="https://docs.gitcode.com/en/docs/help/home/user_center/security_management/user_pat">gitcode-tokens guide</a>.</summary>

`avatar` → `Personal Settings` → `Access Tokens` → `Create New Access Token`; the scopes you need
(`projects`, `issues`); the token is shown once.

```console
gitany auth add my-gitcode --platform gitcode
```

</details>

<details>
<summary>Scenarios — tokens and accounts, agents, adding a platform</summary>

## Scenarios

### Tokens, accounts and platforms

An account is one token on one platform, named. Each platform has a default account (`auth use NAME`),
and a command acts with it unless `--account` names another:

- **Tokens of different permissions** — a read-only one to look, a writing one to release: two accounts.
- **Accounts on several platforms** — personal and work, GitHub and GitLab: `-R host/owner/repo` picks
  the platform by its host, `--account` the account.
- **Everywhere at once** — a *plan* names the release, the files and the platforms; `mirror` runs it
  with every account on its own budget, so one account's 429 never fails another's step:

```console
gitany auth add ci-gitee --platform gitee --token-env GITEE_TOKEN
gitany mirror --plan release.json --dry-run
gitany mirror --plan release.json --parallel 6
```

`--parallel 6` runs six steps at a time (the default is 4). The plan's shape, and the pool that spreads the
budget: `gitany mirror --agent-skill-doc`.

### For agents

Answers are structured (`--json`, one `gitany.v1` envelope; the same exit codes on every platform); every write
has a `--dry-run` plan with header names and no credential; a token is masked by value, so it never reaches an
agent's context. The skills are built in — progressive, with heuristics and the scenarios a command belongs to:

```console
gitany --agent-skill-doc                  # the map: rules, scenarios, heuristics, and the index of every skill
gitany mirror --agent-skill-doc           # one command's skill
```

Several agents work at once without blocking: scope each to its own account (`--account`); the home's shared
state is append-only, nothing locks. The files: [agent skills](docs/gitany-skills/README.md).

### Adding a platform

A TOML file states an HTTPS API in gitany's terms — its hosts, the header a token travels in, one row per
operation. The built-in platforms are written in the same words, so `gitany platforms show gitee` prints one as a
file, and a platform of your own starts from it. `gitany platforms` lists them; `validate <file>` checks one
without a network; `add <file>` installs it under `~/.gitany/platforms/` (0600 — never from a working
directory). Every key and row: [platform files](docs/platforms.md).

<details>
<summary>The shape of a platform file (an excerpt)</summary>

```toml
schema      = "gitany.platform.v1"
id          = "intra"
api_base    = "https://intra.example.com/api/v4"
auth_header = "PRIVATE-TOKEN"          # the token goes out as "PRIVATE-TOKEN: <token>"
hosts       = ["intra.example.com"]    # the only hosts the token may reach

[[rows]]
op     = "release.list"
method = "GET"
path   = "projects/{owner}/{repo}/releases"
```

A complete file serves or declares every verb of the catalog — start from `gitany platforms show gitee`.

</details>

</details>

## Maintaining and contributing

The project is maintained by [@Sunrisepeak](https://github.com/Sunrisepeak); issues and pull requests are welcome.

1. **Discuss** — an issue for a bug (the command, its `--dry-run` plan, the exit code) or a proposal, before the code.
2. **Implement** on a branch off `main`, verified by scope: `mcpp build` and the tests that cover the change; for docs, the examples and the links.
3. **Open a pull request** with `gitany pr create` — one concern per PR, CI passing, `main` never pushed to.
4. **Commit** as `<type>(<scope>): <description>` — `feat`, `fix`, `test`, `docs`, `refactor`.

The rules in full are [the repository rules](AGENTS.md); the design is the [architecture document](.agents/docs/architecture.md). To an AI agent, send this prompt:

```text
Contribute to gitany (https://github.com/Sunrisepeak/gitany).
Run `gitany --agent-skill-doc` and `gitany pr --agent-skill-doc` for the built-in skills,
then follow .agents/skills/gitany-contributing/SKILL.md of the repository to help me submit a contribution.
```

## License

Apache-2.0
