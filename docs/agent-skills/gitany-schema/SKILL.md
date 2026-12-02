---
name: gitany-schema
description: The command tree and every answer's shape as data. Use before parsing an answer, to see which platforms serve a verb, or to list what a command takes.
license: Apache-2.0
---

# schema — the command tree and output shapes as data

`gitany schema` prints the command tree; `gitany schema <noun.verb>` prints one command's
output schema — the field names, their types, and which platforms serve it. Every `--json`
answer validates against that schema; an agent that wants to parse an answer reads the schema
first, not the docs.

## Start here

```console
$ gitany schema
$ gitany schema release.list
```

| When you need | Add | Default |
|---|---|---|
| the schema as data | `--json` | a field table |
| one verb's fields | `schema <noun.verb>` | the whole tree |
| a subset of the fields in an answer | `--fields a,b` on the verb | every field |

## Heuristics

- The resource commands are the ones a schema names (`repo`, `tag`, `release`, `pr`, …); the
  tool commands (`auth`, `config`, `platforms`, `history`, `alias`, `version`) describe
  themselves with `--help`.
- A verb a platform does not serve answers `platforms: []` there before a request is spent —
  the same fact [platforms](../gitany-platforms/SKILL.md) states with the reason.
- Shapes name the answer's class: `release[]` is a list, `release` one object, `action` a write's
  receipt, `raw` bytes outside the envelope, `none` nothing.
- The tree is the catalog the completion script is generated from
  ([completion](../gitany-completion/SKILL.md)); a flag a verb declares either changes the
  request or is refused by name.

## Scenarios

| To | In order | See |
|---|---|---|
| parse an answer | `schema <noun.verb>` → the verb with `--json` → `--jq`/`--fields` as needed | [the contract](../../contract.md) |
| know who serves a verb | `schema <noun.verb>` (`platforms`) → `platforms` (the reasons) | [platforms](../gitany-platforms/SKILL.md) |
| add a verb to gitany | a catalog row, a row per platform, the command's skill | [contributing](../../../.agents/skills/gitany-contributing/SKILL.md) |

## Reference

- `gitany schema` answers the tree in `data.tree` and the catalog in `data.verbs` with `--json`.
- The envelope around every answer — `gitany.v1`, the exit codes, the sanitization — is
  [the contract](../../contract.md).

## See also

[platforms](../gitany-platforms/SKILL.md) — why a verb is missing somewhere;
[completion](../gitany-completion/SKILL.md) — the same tree as a script.
