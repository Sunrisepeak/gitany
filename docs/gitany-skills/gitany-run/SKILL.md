---
name: gitany-run
description: CI executions: list, view with its jobs, watch to the end, retry what did not pass, cancel, read the logs of, list and download the artifacts of. Use when a change's CI is watched or gated on, on any platform.
license: Apache-2.0
---

# run — CI executions

One execution of the repository's CI, on every platform that names one: GitHub's workflow runs,
GitLab's pipelines, GitCode's actions (measured 2026-12-03); Gitee's actions surface waits for a
repository with a pipeline to read. The grain is the run; its jobs ride along with `run view` and
`run jobs`; stages and runners stay with `gitany api --agent-skill-doc`.

## Start here

```console
$ gitany run list --branch main --limit 5 -R github.com/acme/my-tool
$ gitany run view 1234567 -R github.com/acme/my-tool
```

| When you need | Add | Default |
|---|---|---|
| fewer runs, or a later page | `--limit N`, `--page N`, `--max-pages N` | every page, bounded |
| only some runs | `run list --workflow W --branch B --sha S --event E` | where the platform takes them; a filter it ignores is refused by name |
| to stop one | `run cancel ID --yes` | destructive: `--yes` off a terminal |
| to run it again | `run retry ID` | a write, rehearses with `--dry-run` |
| only the jobs that did not pass | `run retry ID --failed` | GitHub: one request; GitLab: job by job; GitCode: by the job ids |
| the log as bytes | `run logs ID` | raw stdout: no envelope, no decoration (GitHub: the run's archive) |
| one job's log as text | `run job-logs JOB` | raw stdout, read through the signed hop; the job's id is in `run jobs ID` |
| what a run produced | `run artifacts ID` | `artifact[]`: id, name, size, digest, expired, the download url |
| its archives on disk | `run download ID -n NAME -D DIR` | every artifact that has not expired, into the working directory |
| to wait for the end | `run watch ID --interval S --exit-status` | reads every 10 s; 0 whatever the conclusion, unless `--exit-status` |
| which job failed | `run view ID` (a jobs table), or `run jobs ID` | `job[]`: id, name, status, conclusion, the times |

## Heuristics

- One shape across platforms: `id, workflow, status, conclusion, branch, sha, url, created_at,
  duration_s` — `gitany schema run.view`. `status` folds to `queued | running | done`; it is the
  run's own phase, never a job's: which job waits is in `run view ID` or `run jobs ID`, since a run
  can read `queued` while its jobs have started. `conclusion` is the platform's own word where it
  states one (GitHub: success, failure, cancelled, skipped, neutral, timed_out, action_required,
  stale, startup_failure; GitLab and GitCode fold theirs to success, failure, cancelled, skipped,
  timed_out), and `none` where it states none: a run still going, or a done one whose conclusion
  is not written yet — `run watch` reads such a run again a few times and says so when it stays `none`.
- A run states its facts for a gate to read: `event` (what triggered it), `head_repo` (where its
  head lives: a fork's pull request names the fork), `workflow_path`, `attempt`, and
  `duration_s` (the platform's own, or from its start to its last change; null while it runs).
  The policy that reads them stays with the caller.
- `run watch` is bounded by `--timeout` only; in CI give one. It answers the finished run in
  `run view`'s shape, its jobs included. `--exit-status` exits 5 for any conclusion but `success` and
  `skipped`, `none` included.
- `run download` reads each archive from the platform's signed hop without the credential and
  streams it to disk; an expired artifact is reported (`expired: true`, no file), not fetched.
- A failed run: `run view ID` names the job that did not pass, and `run retry ID --failed` runs
  those again; when every job passed, nothing is sent (`action: unchanged`, `jobs: 0`).
- A kind the platform does not serve refuses with its reason: `gitany platforms` names them
  before a request is spent (GitLab: no pipeline log, no pipeline-level artifacts; its job log is
  planned until a credential reads its trace).
- A pull request's CI is a run: `pr get` → `gitany pr --agent-skill-doc` names the head sha.

## Scenarios

| To | In order | See |
|---|---|---|
| watch CI | `run list --sha <head>` → `run watch ID --exit-status` → `run retry ID --failed` | `gitany workflow --agent-skill-doc` |
| take what CI built | `run list --sha <head> --event push` → `run artifacts ID` → `run download ID -n NAME` | `gitany asset --agent-skill-doc` |
| start CI on demand | `workflow start <id> --ref main` → `run list` | `gitany workflow --agent-skill-doc` |
| a change lands | `pr create` → `run list` → `pr merge` when green | `gitany pr --agent-skill-doc` |

## Reference

- Shapes: `run list` `run[]`, `run view` and `run watch` one `run`, `run artifacts` `artifact[]`,
  `run download` `download`, `run logs` and `run job-logs` raw bytes, the writes `action`.
- Exit codes: 2 usage or `unsupported`, 5 the platform refused, a deadline fired, or
  (`--exit-status`) the run did not succeed, 7 not found.
- Flags: `gitany run <verb> --help`; the tree: `gitany schema run`.

## See also

`gitany workflow --agent-skill-doc` — the definitions a run executes; `gitany api --agent-skill-doc` —
stages and what no verb names; `gitany history --agent-skill-doc` — the gitany
invocation's own record (`meta.run` is a different `run`).
