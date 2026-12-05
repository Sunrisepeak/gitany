---
name: gitany-file
description: Read or write one file of a repository through the platform, without a clone. Use when a release updates a small manifest elsewhere — a recipe, a pointer, a tap entry — or a script needs one file's content and blob sha.
license: Apache-2.0
---

# file — one file of a repository, read or written through the platform

`file get` reads a file through the platform's contents route: its blob sha (the git id of its
bytes), its size, and its text when it is UTF-8. `-o PATH` writes the bytes whatever they are.

`file put` writes one file in one commit. Without `--expect-sha` it only creates: the same bytes
already there is `unchanged` (no commit), other bytes are a conflict (8) whose remedy names the sha
to replace. With `--expect-sha` it replaces the file only while it is at that sha — compare and
swap: read, merge, put with the sha you read, and a writer that came first is a conflict, never
lost. No delete, no directory, no commit of several files: that is git's work.

## Start here

```console
$ gitany file get README.md -R github.com/acme/my-tool --dry-run
$ gitany file put pointers.json --from pointers.json -m "pointer: v1.2.0" -R github.com/acme/index --dry-run
```

| When you need | Add | Default |
|---|---|---|
| the file at a branch, a tag or a commit | `file get PATH --ref REF` | the default branch |
| the bytes on disk | `file get PATH -o OUT` | the text in the answer |
| the commit on another branch | `file put … --branch B` | the default branch |
| to replace what is there | `file put … --expect-sha SHA` | create only |

## Heuristics

- A path is named from the repository's root (`a/b/file.json`): `..`, `.`, a leading `/` and a
  backslash are refused before anything is sent.
- Keep a writer's loop small: `file get` → merge your change into `text` → `file put
  --expect-sha <sha>`; on 8, read again and repeat a bounded number of times.
- A put of the bytes already there costs one read and no commit: scheduled jobs can put freely.
- A file past 1 MB is described by the platform, not carried: `size` and `sha` are the platform's,
  `text` is null and a degradation says so; `-o OUT` reads the bytes by the raw route and writes them
  (up to the platform's 100 MB). Every byte read is checked against the blob sha the platform named: a
  read that is short or other is exit 6, never a file of zero bytes. A file read whole by the raw
  route puts no text in the document past 1 MiB; one a platform carries inline keeps its text.
- A put answered 404 on a repository you can read is exit 3, not a missing path: this account may not
  write it through the contents route. On GitHub that includes someone else's fork even when the pull
  request allows edits from maintainers — `pr get N` shows `head_repo` and `maintainer_can_modify`;
  push with git.
- GitHub, GitCode and Gitee answer the same shape (measured 2026-12-04); GitLab's files route
  differs and is declared, not guessed: `gitany platforms show gitlab`.

## Scenarios

| To | In order | See |
|---|---|---|
| bump a manifest after a release | `release create` → `asset upload` → `file put manifest.lua --expect-sha …` | `gitany release --agent-skill-doc` |
| propose the change instead | `branch create` → `file put … --branch B` → `pr create --head B` | `gitany pr --agent-skill-doc` |
| read one setting file in CI | `file get config.json --json --jq '.data.text'` | — |

## Reference

- Shapes: `file get` `content` (`path`, `ref`, `sha`, `size`, `text`); `file put` `action`
  (`created`, `updated`, `unchanged`) with `sha` and `commit` — `gitany schema file.put`.
- Exit codes: 2 usage, 3 the account may not write there, 5 the platform refused, 6 the bytes are not
  the blob named, 7 no such file, 8 a conflict (exists without `--expect-sha`, or not at the sha named).
- Flags: `gitany file <verb> --help`.

## See also

`gitany branch --agent-skill-doc` — a branch to write to; `gitany pr --agent-skill-doc` — the change
as a pull request.
