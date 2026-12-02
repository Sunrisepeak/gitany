---
name: gitany-publish-release
description: Use when publishing a release with gitany — the tag, the release, the assets, the digests verified, a draft published — and mirroring it to other platforms.
---

# Publish a release with gitany

1. Tag first: `gitany tag create v1.2.3 --ref main` (a release references a tag;
   `--dry-run` shows the resolved sha).
2. `gitany release create v1.2.3 --name "1.2.3" --body-file notes.md`
   (ensured — an existing release is reported, never modified; `--on-exists fail`
   to make that an error).
3. `gitany asset upload dist/* --tag v1.2.3` — it prints the digests it sent.
4. `gitany asset verify --tag v1.2.3 --manifest manifest.jsonl` — exit 6 is a
   digest mismatch; never publish past one.
5. `gitany release edit v1.2.3 --draft false` when it was a draft.
6. Mirror the same release to other platforms with a plan:
   [the mirror workflow](../gitany-mirror-workflow/SKILL.md).
