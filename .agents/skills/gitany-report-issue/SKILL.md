---
name: gitany-report-issue
description: Use when reporting a bug in gitany — the evidence to bring (the command, its dry-run plan, the JSON answer, the history record) and how to open the issue.
---

# Report a gitany issue

Bring evidence, not narration:

1. The command and its `--dry-run` plan if it is a write (`gitany ... --dry-run`
   prints the requests, header names, no credential).
2. The failing command's answer shape: `gitany schema <noun.verb>`; the answer
   itself as `--json` (the envelope carries `error.kind`, `error.exit`,
   `error.platform`, `meta.run`).
3. `gitany history --last 5` — the run's own record.
4. What the platform said: `error.message` is gitany's parsed form (the raw
   provider body is never echoed, by design).
5. Open the issue with that bundle; redact nothing — gitany already masks token
   values and quarantines credential-shaped residue. Security issues: do not
   open a public issue; use the maintainer's security contact.
