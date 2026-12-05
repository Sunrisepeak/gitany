---
name: gitany-mirror-workflow
description: Use when mirroring a release across platforms and accounts with a gitany plan — the accounts and pools, the dry run, the parallel run, the audit.
---

# Mirror a release across platforms

A plan is a JSON array of entries; each entry names a target (`platform`,
`org`, `repo`, `tag`, and `host` on a self-managed instance). An entry without
`assets` ensures the release; an entry with them uploads each `path` as `file`
and reads it back against its digest. The asset entry does not ensure its
release, so a release-only entry comes first and `after` names its step:

```json
[{"platform": "gitee", "org": "acme", "repo": "my-tool", "tag": "v1.2.3"},
 {"platform": "gitee", "org": "acme", "repo": "my-tool", "tag": "v1.2.3", "after": 0,
  "assets": [{"file": "my-tool.tar.gz", "path": "dist/my-tool.tar.gz", "sha256": "..."}]}]
```

`file` and `path`'s file name are one name. The whole shape (`pool`, `account`,
`replace`, `xxh64`) is in `gitany mirror --agent-skill-doc`.

1. Accounts: one per platform at least, in `~/.gitany/config.toml`; a pool
   (`--pool`) spreads the budget when one platform holds several accounts.
2. `gitany mirror --plan plan.json --dry-run` — the plan lists every request it
   would make, per account.
3. `gitany mirror --plan plan.json` — steps run `--parallel` (default 4); one
   account's 429 cools down and the step requeues on another account.
4. Read the summary; `gitany history --noun mirror` audits the run. A step that
   failed in transport is reported `uncertain` and never retried by gitany —
   check the target before re-running that entry.
