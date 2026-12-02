---
name: gitany-platforms
description: The platform registry: what each platform serves, refuses or plans, and a platform described by a TOML file. Use before calling a verb on a platform, and to add a platform of your own.
license: Apache-2.0
---

# platforms — what each platform can do

The registry: the four built-ins (GitHub, GitLab, Gitee, GitCode) plus every file under
`~/.gitany/platforms/`. This is where an agent asks "does this platform serve this verb" before
spending a request — and where a platform of your own is described, validated and installed.

## Start here

```console
$ gitany platforms
$ gitany platforms show gitee
$ gitany platforms validate <my-platform.toml>
$ gitany platforms add <my-platform.toml>
```

| When you need | Add | Default |
|---|---|---|
| a file for one run only (tests, CI) | `--platform-file PATH` on any command | the installed files |
| a built-in as a file, to copy its rows | `platforms show <id>` | — |
| to remove an installed file | `platforms remove <id> --yes` | destructive: `--yes` off a terminal |

## Heuristics

- A verb a platform does not serve refuses with `kind: "unsupported"` (exit 2) and the platform's
  reason — never a silent fall-through to another platform. `platforms` lists them first.
- A file is guarded like a token: loaded only from `~/.gitany/platforms/<id>.toml` (0600, a
  regular file) or an explicit `--platform-file` — never from a working directory. It names an
  explicit `hosts` allow-list, auth is header-only, the base is `https://`, and a built-in's id
  is refused, not merged.
- The built-ins are written in the same grammar, so `platforms show github` is the documentation
  of a file; the full grammar is [platform files](../../platforms.md).
- `platforms validate` checks grammar and trust model without a network; exit 2 names every problem.

## Scenarios

| To | In order | See |
|---|---|---|
| a platform of your own | the TOML → `platforms validate` → `platforms add` → `auth add … --platform <id>` → the verbs with `-R host/owner/repo` | [auth](../gitany-auth/SKILL.md), [the grammar](../../platforms.md) |
| call what no verb names | `platforms show <id>` (the rows) → `api` | [api](../gitany-api/SKILL.md) |
| a verb refuses with `unsupported` | `platforms` → the reason → another verb, or `api` | [the map](../gitany/SKILL.md) |

## Reference

- Verbs: `platforms` (the registry), `show <id>`, `validate <file>`, `add <file>`, `remove <id>`.
- Shapes: the registry answers one row per platform (`--json` for the data); `show` prints the
  platform in the file grammar.
- Exit codes: 2 usage, an invalid file, or an `unsupported` verb; 7 no such platform.
- Flags: `gitany platforms <verb> --help`; `--platform-file` is global.

## See also

[auth](../gitany-auth/SKILL.md) — the token a new platform's header takes; [api](../gitany-api/SKILL.md) —
the escape hatch for what no row serves; [config](../gitany-config/SKILL.md) — the home the files live in.
