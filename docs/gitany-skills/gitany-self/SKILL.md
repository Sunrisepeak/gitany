---
name: gitany-self
description: Manage gitany itself — accounts, configuration, the platform list, the schema, aliases, completions and history — through `gitany self <command>`. The same commands remain at the root for scripts.
license: Apache-2.0
---

# gitany self — manage the tool

`gitany self <command>` groups what manages this installation. The same commands
stay at the root (`gitany auth`, `gitany config`, …) for scripts; the two paths
share one implementation, so their output is byte for byte the same.

| To | Run | Read |
|---|---|---|
| add, test or rotate an account | `gitany self auth add work --platform github --token-stdin` → `gitany self auth test work` | `gitany auth --agent-skill-doc` |
| read or change configuration | `gitany self config list`, `gitany self config set …` | `gitany config --agent-skill-doc` |
| see what a platform serves | `gitany self platforms`, `gitany self platforms show github` | `gitany platforms --agent-skill-doc` |
| inspect the command tree as data | `gitany self schema`, `gitany self schema pr.get` | `gitany schema --agent-skill-doc` |
| shorten a command | `gitany self alias set …`, `gitany self alias list` | `gitany alias --agent-skill-doc` |
| print a completion script | `gitany self completion bash` | `gitany completion --agent-skill-doc` |
| see what a run did | `gitany self history --last 10` | `gitany history --agent-skill-doc` |
| print the version | `gitany self version` | `gitany version --agent-skill-doc` |
| see what this machine gives gitany | `gitany self doctor` | the version, home, config, accounts, proxy, roots, the keyring (which, usable or why not, each account's entry), and each platform's time to answer |

## Rules

- `self` changes only local state. Three commands open a connection and say so: `auth test`
  and `auth add --verify` probe a token, `doctor` reaches each platform's host without one --- once
  each and all at once, naming why a host did not answer (on Windows an ok image under okrun older
  than 0.7.5 reaches no host: doctor says `xlings install okrun`, mcpplibs/openkal#73).
- The root's hidden aliases (`gitany auth`, `gitany config`, `gitany platforms`,
  `gitany schema`, `gitany alias`, `gitany completion`, `gitany history`,
  `gitany version`) are kept for compatibility. Prefer the `self` spelling in new
  scripts and agent instructions.
- `--help` after any of these prints the command's own options; the section you
  are reading is the map, not the reference.
