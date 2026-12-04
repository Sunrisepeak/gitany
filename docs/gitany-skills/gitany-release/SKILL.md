---
name: gitany-release
description: Create, read, edit and delete releases at a tag. Use when a version is published, its notes change, or a release has to exist before assets are uploaded.
license: Apache-2.0
---

# release — releases and their notes

A release is the platform's object at a tag: a name, notes, a draft flag, the assets. Where the
tag does not exist, the platform makes it — at `--target <commit|branch>`, else at its default
branch's head (measured on GitCode: every tag of a mirror pointed at one commit). To point the
tag yourself, `tag create` first.

## Start here

```console
$ gitany release list -R github.com/acme/my-tool
$ gitany release create v1.2.0 --name "1.2.0" --body "the 1.2.0 notes" -R github.com/acme/my-tool --dry-run
```

| When you need | Add | Default |
|---|---|---|
| the notes from a file (or stdin with `-`) | `--body-file notes.md` | `--body <text>`, or none |
| a name other than the tag | `--name <text>` | the tag |
| to publish later | `--draft true` | `false` |
| a prerelease | `--prerelease true` | `false` |
| a tag that does not exist yet, made at a commit | `--target <commit\|branch>` | the default branch's head |
| an existing release to be an error | `--on-exists fail` | `skip`: the existing one is reported, never modified |

## Heuristics

- Ensured, never overwritten: a create on an existing release reports it. To change notes use
  `release edit`, which needs at least one of `--name`, `--body`, `--body-file`, `--draft`,
  `--prerelease`, `--latest` (the release users get by default; GitHub's own member — elsewhere
  the refusal names it).
- A draft is unpublished: `release edit <tag> --draft false` is the last step of shipping.
- `release get/edit/delete` read a draft too: a 404 by tag falls back to the release list,
  matched by tag for at most ten pages. A fallback that cannot run keeps the 404 and says why in
  `meta.degradations`. There is no `release publish`: `--draft false` is the publication.
- `release delete` is destructive: `--yes` off a terminal, and it reads the release first.
- `release get --latest` reads the platform's own latest release (GitHub and GitCode: the newest
  that is neither a draft nor a prerelease), not a tag named `latest`; it takes no tag.
- On GitCode a release created without notes takes its tag as its notes: the platform refuses an
  empty one. `release edit` there sends the current name and notes with the change.
- `release get` does not nest assets: `asset list --tag <tag>` is the assets' entry point;
  `gitany asset --agent-skill-doc` builds on them.

## Scenarios

| To | In order | See |
|---|---|---|
| ship a release | `tag create` → `release create --draft true` → `asset upload` → `asset verify` → `release edit --draft false` | `gitany tag --agent-skill-doc`, `gitany asset --agent-skill-doc` |
| mirror everywhere | the same, on every platform in a plan → `mirror` | `gitany mirror --agent-skill-doc` |
| read what shipped | `release list --limit 5` → `release get <tag>` | `gitany asset --agent-skill-doc` |

## Reference

- Shapes: `release list` answers `release[]`, `release get` one `release`, the writes `action` —
  `gitany schema release.get` names the fields.
- Exit codes: 2 usage (or a platform that serves no releases), 5 the platform refused, 7 the tag
  or release was not found, 8 `--on-exists fail` met an existing release.
- Flags: `gitany release <verb> --help`; the tree: `gitany schema release`.

## See also

`gitany tag --agent-skill-doc` — the tag a release references; `gitany asset --agent-skill-doc` —
the files of a release; the repository's [publishing a release](../../../.agents/skills/gitany-publish-release/SKILL.md).
