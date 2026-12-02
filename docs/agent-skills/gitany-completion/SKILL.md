---
name: gitany-completion
description: A shell completion script for bash, zsh, fish or PowerShell, generated from the command tree. Use when a person types gitany.
license: Apache-2.0
---

# completion — a shell completion script

`gitany completion bash|zsh|fish|powershell` prints the adapter; the parent shell wires it up.
The completion knows every command, option and value the tree declares — it is generated from
the same catalog `gitany schema` prints, so it never falls behind a verb.

## Start here

```console
$ gitany completion bash
```

| Shell | Wire it up |
|---|---|
| bash | `source <(gitany completion bash)` in `~/.bashrc` |
| zsh | `gitany completion zsh > ~/.zfunc/_gitany`, with the directory in `$fpath` |
| fish | `gitany completion fish > ~/.config/fish/completions/gitany.fish` |
| PowerShell | `gitany completion powershell` in `$PROFILE` |

## Heuristics

- The command names a shell; without one gitany refuses and names the four.
- `gitany completion --agent-skill-doc` answers this sheet before the completion machinery
  reads the arguments; the root's index points at it by that command.
- An agent rarely needs it; a person who types gitany does.

## Scenarios

| To | In order | See |
|---|---|---|
| a person types gitany | wire the script once per shell | — |
| know the tree as data | `gitany schema` | `gitany schema --agent-skill-doc` |

## Reference

- Verbs: `completion <shell>`.
- Exit codes: 2 usage (no shell, or an unknown one).

## See also

`gitany schema --agent-skill-doc` — the same tree as data.
