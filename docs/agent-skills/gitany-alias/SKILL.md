---
name: gitany-alias
description: Names that expand to gitany arguments before parsing. Use to shorten a command an agent runs often, or to read what a short name means.
license: Apache-2.0
---

# alias — names that expand to gitany arguments

An alias lives in the config's `[alias]` table and expands to gitany arguments before parsing —
never a shell: no pipes, no quoting traps. An agent reads `gitany alias list` before assuming a
short name is a verb.

## Start here

```console
$ gitany alias set ci "release create --draft true"
$ gitany alias list
$ gitany alias remove ci
```

| When you need | Add | Default |
|---|---|---|
| the arguments exactly as written | `alias set NAME "ARGUMENTS…"` | — |
| to drop one | `alias remove NAME` | — |

## Heuristics

- An alias cannot shadow a built-in command, and a chain of aliases must end in a command.
- A name is one word that does not start with `-`; arguments that begin with `!` are refused —
  an alias expands to gitany arguments only, never a shell command.
- Expansions are logged as their words in the `gitany history --agent-skill-doc`.
- Aliases are a person's or a repository's convenience; an agent reads the tree
  (`gitany schema --agent-skill-doc`) rather than rely on one.

## Scenarios

| To | In order | See |
|---|---|---|
| a shorter release | `alias set ci "release create --draft true"` → `gitany ci v1.2.0 -R …` | `gitany release --agent-skill-doc` |
| understand a short command | `alias list` → the words it expands to | `gitany config --agent-skill-doc` |

## Reference

- Verbs: `list`, `set NAME "ARGUMENTS…"`, `remove NAME`.
- Exit codes: 2 usage (a taken name, a shell escape, a chain without an end).
- Flags: `gitany alias <verb> --help`.

## See also

`gitany config --agent-skill-doc` — where they live; `gitany history --agent-skill-doc` —
expansions are logged as their words.
