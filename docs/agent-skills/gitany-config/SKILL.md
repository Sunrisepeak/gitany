---
name: gitany-config
description: Read and write the settings file and see which setting won. Use when output, timeouts, retries or history have to change, or a value's source is in question.
license: Apache-2.0
---

# config — the settings file

`~/.gitany/config.toml` (0600) holds the settings, the accounts, the hosts and the pools. The
precedence everywhere is flag > environment > config > the platform's default, and every default
has an override.

## Start here

```console
$ gitany config list
$ gitany config get output.format
$ gitany config set output.format json
```

| When you need | Add | Default |
|---|---|---|
| a file of your own (an environment, a test) | `GITANY_CONFIG=<path>` | `~/.gitany/config.toml` |
| the whole home elsewhere | `GITANY_HOME=<dir>` | `~/.gitany` |
| one run without a history line | `GITANY_NO_HISTORY=1` | recorded |
| the output as data, once | `--json` on any command | `[output] format` |

## Heuristics

- `config list` shows the effective value and its source — the question "which setting won" is
  answered there, not guessed.
- Accounts, hosts and pools are edited by the `auth` and `platforms` verbs, never by
  `config set`: those tables have invariants the verbs keep (0600, token references, host
  allow-lists).
- `config set` writes atomically — a temporary file, then a rename — so a parallel reader never
  sees a half-written config.
- Timeouts and retries live under `[http]` (`http.timeout`, `http.retries`), the history under
  `[history]` ([history](../gitany-history/SKILL.md)); the key list is `gitany config list`.

## Scenarios

| To | In order | See |
|---|---|---|
| an agent reads answers | `config set output.format json` — or `--json` per command | [schema](../gitany-schema/SKILL.md) |
| a slow platform | `config set http.timeout <s>` → `config set http.retries <n>` | — |
| one config per environment | `GITANY_CONFIG=<path>` per shell or CI job | [auth](../gitany-auth/SKILL.md) |
| a platform of your own | the home's `platforms/` directory | [platforms](../gitany-platforms/SKILL.md) |

## Reference

- Verbs: `list`, `get <table.key>`, `set <table.key> <value>`; a value is validated against
  the key's row, and a bad one names the allowed list.
- Shapes: `config list` answers one row per key — key, value, source.
- Exit codes: 2 usage or config.
- Flags: `gitany config <verb> --help`.

## See also

[auth](../gitany-auth/SKILL.md), [platforms](../gitany-platforms/SKILL.md) — the tables the verbs
keep; [history](../gitany-history/SKILL.md) — the `[history]` settings.
