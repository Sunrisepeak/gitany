---
name: gitany-version
description: The version of the binary. Use to know which build answers, before relying on a verb or a flag.
license: Apache-2.0
---

# version — the version

`gitany version` prints the version; `gitany --version` is the same from the root. One line,
envelope-free.

## Start here

```console
$ gitany version
```

## Heuristics

- The version is the one `mcpp.toml` declares; a verb or flag this skill names and the binary
  refuses means an older build — check this before anything else.
- The envelope's `schema` is `gitany.v1`, a different thing: it names the answer's shape, not
  the build ([the contract](../../contract.md)).

## Scenarios

| To | In order | See |
|---|---|---|
| report a bug | `gitany version` → the command's `--dry-run` plan | [reporting an issue](../../../.agents/skills/gitany-report-issue/SKILL.md) |
| know what a build answers | `gitany version` → `gitany schema` | [schema](../gitany-schema/SKILL.md) |

## Reference

- Verbs: `version` (none besides).
- Exit codes: 0.

## See also

[schema](../gitany-schema/SKILL.md) — the envelope's `schema` version is `gitany.v1`;
[completion](../gitany-completion/SKILL.md) — generated from the same catalog.
