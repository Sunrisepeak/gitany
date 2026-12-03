---
name: gitany-contributing
description: Use when contributing to gitany — a bug fix, a new verb, a platform row, a sheet, documentation, or any pull request; the issue → branch → verify → pull request workflow, where everything lives, and what a change touches.
---

# Contribute a change to gitany

The repository is https://github.com/Sunrisepeak/gitany. [AGENTS.md](../../../AGENTS.md)
is the rules file: read it whole before the first edit. This skill is the
workflow, and never overrides it.

## The workflow

1. **Open an issue first.** A bug carries the command, its `--dry-run` plan
   (if a write), the `--json` answer (`error.kind`, `error.exit`,
   `error.platform`) and what the platform said; a proposal carries the
   platform behaviour it claims, measured — a probe transcript or an e2e that
   would catch its regression.
2. **Branch off `main`**, one concern per branch. Never push to `main`.
3. **Implement, then verify by scope.**
   - A behaviour change: `mcpp build`, then `mcpp test`. (`mcpp test` rebuilds
     the test programs but not the binary, and the e2e cases run the binary —
     build first.)
   - A documentation change: the examples and the links. The console examples
     a skill under `docs/gitany-skills/` shows are run by `tests/e2e/skills.cpp`,
     and every link a skill makes must resolve from the skill's own directory.
   - A change that keeps behaviour (a rename, a move, a signature): the build
     is the verification.
4. **Commit** as `<type>(<scope>): <description>` — `feat`, `fix`, `test`,
   `docs`, `refactor`, `ci`, `chore`, `deps` — one concern per commit.
5. **Open the pull request** with `gitany pr create --head <branch> --base main --title <title> --body-file <notes>`, base `main`: what changed, what
   was run. CI has seven legs (Linux ×4, macOS, Windows ×2) and must pass on
   all of them; a pull request whose whole diff is documentation starts no CI
   run. Stay with it until it is green.
6. **A design change** changes `.agents/docs/architecture.md` in the same pull request —
   the one design document: the design and its trade-offs, nothing else.

## Where everything is

| Path | What lives there |
|---|---|
| `src/main.cpp` | `main()` and nothing else |
| `src/cli.cppm` | the command tree from the catalog, the precedence (flag > env > config > platform default), the one place a result becomes text |
| `src/schema.cppm` | the catalog: every noun, verb, option and answer shape (`gitany schema`) |
| `src/backends/` | `model.cppm` (`gitany.backend`: the concept, the capability table) and one partition per built-in platform |
| `src/platform.cppm` | a platform described by a TOML file |
| `docs/gitany-skills/` | the skills `gitany <command> --agent-skill-doc` prints (`<gitany-command>/SKILL.md`); `build.mcpp` embeds them |
| `src/core.cppm`, `net.cppm`, `output.cppm`, `sanitize.cppm` | rows run, requests sent, answers rendered and scrubbed |
| `src/auth.cppm`, `vault.cppm`, `config.cppm` | accounts, their tokens, the file they live in |
| `tests/unit/`, `tests/e2e/` | mtest cases beside the subject; the binary as its users run it |
| `docs/` | user documentation; English and Chinese in parity — and the agent skills, in English |
| `.agents/docs/architecture.md`, `.agents/skills/` | the architecture design; the skills for agents working on the repository |

## What a change touches

| To add or change | Is |
|---|---|
| a verb | a row in `src/schema.cppm`, one row per platform in `src/backends/<platform>.cppm` (or a refusal with the platform's reason), the command's skill under `docs/gitany-skills/`, tests beside both — never a diff of `core` or `output` |
| a platform | one partition under `src/backends/` plus one registry row |
| a flag | the catalog's options and the precedence in `src/cli.cppm`; a declared option either changes the plan or is refused by name |
| an answer field | the catalog's shape, `gitany schema`, `docs/contract.md` in both languages |
| a skill | `docs/gitany-skills/<gitany-command>/SKILL.md`, under 100 lines, its examples runnable with `--dry-run`; a skill edit alone re-embeds |

## What is refused

- A `.cpp`, `.h` or `.hpp`; a platform macro or a system header (`#if defined(_WIN32)`,
  `<unistd.h>`) — an OS operation is an `mcpplibs.os` call.
- A token on argv or in a URL; output that bypasses `gitany.sanitize`.
- A platform difference outside `src/backends/*.cppm`; a backend or verb PR that
  diffs `core`, `cli` or `output`.
- The banned word for a platform (design §1.4) in anything a user reads: the word is
  *platform* (the code keeps `Backend`); `tests/unit/skills.cpp` guards the skills.
- A pushed `main`; a claim that was not run on the final tree.
