---
name: gitany-mirror-workflow
description: Use when mirroring a release across platforms and accounts with a gitany plan — the accounts and pools, the dry run, the parallel run, the audit.
---

# Mirror a release across platforms

A plan is a JSON array of entries; each entry names a target (`platform`,
`host`, `owner/repo`, `tag`) and the files with their digests:

```json
[{"platform": "gitee", "owner/repo": "acme/my-tool", "tag": "v1.2.3",
  "assets": [{"file": "dist/my-tool.tar.gz", "sha256": "..."}]}]
```

1. Accounts: one per platform at least, in `~/.gitany/config.toml`; a pool
   (`--pool`) spreads the budget when one platform holds several accounts.
2. `gitany mirror --plan plan.json --dry-run` — the plan lists every request it
   would make, per account.
3. `gitany mirror --plan plan.json` — steps run `--parallel` (default 4); one
   account's 429 cools down and the step requeues on another account.
4. Read the summary; `gitany history --noun mirror` audits the run. A step that
   failed in transport is reported `uncertain` and never retried by gitany —
   check the target before re-running that entry.
