---
name: gitany-asset
description: Upload, verify, list, download and delete a release's files. Use when artifacts join a release, or their digests have to be proven after an upload.
license: Apache-2.0
---

# asset — the files of a release

An upload is ensured: the release's assets are listed first. The same name and digest is
`unchanged` (zero writes); a different digest is a conflict (8) unless `--replace` is given.
`--replace` backs the old bytes up to `~/.gitany`'s temp, re-lists, deletes, uploads and verifies;
a failed upload restores the backup, and `--no-backup` is the explicit way to give that up. The
delete/upload window is real; it is not atomic. A draft release is listed and downloaded by id,
so a draft's assets are reachable with the credential and never anonymous. An upload right after
`release create` waits for the release to show: a miss is read again three times (0.5 s, 1 s, 2 s),
then it is not found (7).

Every platform's upload is two hops — a prepared target, then the bytes — and gitany folds them
into one verb. `--dry-run` shows the exact steps it will take; `--tag` names the release.

## Start here

```console
$ gitany asset upload dist/my-tool.tar.gz --tag v1.2.0 -R github.com/acme/my-tool --dry-run
$ gitany asset list --tag v1.2.0 -R github.com/acme/my-tool
```

| When you need | Add | Default |
|---|---|---|
| several files in one call | `asset upload FILE…` | one |
| the download to land somewhere | `asset download FILE --out PATH` | the file's name |
| a digest check against a list | `asset verify --manifest m.jsonl` | required for a verify |

## Heuristics

- The release must exist: `release create` → `gitany release --agent-skill-doc` first.
- `asset upload` prints the digests it sent (sha256 or xxh64): copy them into a manifest — JSON
  lines or an array of `{file, sha256}` / `{file, xxh64}` — and `asset verify` downloads each
  asset and compares. Exit 6 is a mismatch: never publish past one.
- The download hop carries no credential where the platform allows it.
- Bytes stream between the disk and the network: an upload is read from its file as it is sent,
  a download is written to `<out>.part` and renamed when complete. There is no size cap but the
  platform's.
- A download that fails (404, a cut connection) is 7 or 5: only bytes that were read are
  compared, so 6 always means the bytes are wrong.
- Every asset of the release is read when one is looked up, however many pages that takes: an
  ensured upload never mistakes an asset past the first page for an absent one.
- `asset delete` is destructive: `--yes` off a terminal, and it lists first.

## Scenarios

| To | In order | See |
|---|---|---|
| ship a release | `tag create` → `release create` → `asset upload` → `asset verify` → `release edit --draft false` | `gitany release --agent-skill-doc`, `gitany tag --agent-skill-doc` |
| replace a rolling pointer | `asset upload latest.json --replace --yes`; the old bytes are backed up, deleted, and restored if the new upload fails | `gitany asset --help` |
| mirror everywhere | the plan carries each asset's digest; `mirror` uploads and verifies per target | `gitany mirror --agent-skill-doc` |
| fetch what shipped | `asset list` → `asset download` | — |

## Reference

- Shapes: `asset list` `asset[]`, `asset upload` `upload`, `asset verify` `verify`, the other
  writes `action` — `gitany schema asset.upload`.
- Exit codes: 2 usage, 5 the platform refused, 6 a digest did not match, 7 the release or asset
  was not found.
- Flags: `gitany asset <verb> --help`.

## See also

`gitany release --agent-skill-doc` — what the files belong to; `gitany mirror --agent-skill-doc` —
upload and verify across platforms; the repository's [publishing a release](../../../.agents/skills/gitany-publish-release/SKILL.md).
