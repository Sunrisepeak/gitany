---
name: gitany-label
description: List, create and delete a repository's labels. Use when a triage vocabulary is set up; applying labels to a pull request or an issue is their own verb.
license: Apache-2.0
---

# label — labels

A label is repository-scoped metadata: a name, a colour, a description. Applying one to a
pull request or an issue is `pr labels` / the platform's own verb, not here.

## Start here

```console
$ gitany label list -R github.com/acme/my-tool
$ gitany label create bug --color DD4B39 --description "something broke" -R github.com/acme/my-tool --dry-run
```

| When you need | Add | Default |
|---|---|---|
| a colour | `--color RRGGBB` (no `#`) | the platform's |
| a description | `--description <text>` | none |
| fewer labels, or a later page | `--limit N`, `--page N`, `--max-pages N` | every page, bounded |

## Heuristics

- A refused name or colour is the platform's answer (exit 5 or 8): the reason is in
  `error.message`.
- `label delete` is destructive: `--yes` off a terminal; it reads the label first.
- Create the vocabulary once, then apply with `pr labels` → `gitany pr --agent-skill-doc`; an issue takes
  its labels through `gitany api --agent-skill-doc` where no typed verb names it.

## Scenarios

| To | In order | See |
|---|---|---|
| triage | `label create` × the vocabulary → `issue list` → `pr labels N --labels a,b` | `gitany issue --agent-skill-doc`, `gitany pr --agent-skill-doc` |
| propose a change | `pr create` → `pr labels N --labels a,b` | `gitany pr --agent-skill-doc` |

## Reference

- Shapes: `label list` answers `label[]`, the writes `action` — `gitany schema label.create`.
- Exit codes: 2 usage, 5 the platform refused, 7 not found, 8 it already exists.
- Flags: `gitany label <verb> --help`.

## See also

`gitany pr --agent-skill-doc` — `pr labels`; `gitany issue --agent-skill-doc` — what labels triage.
