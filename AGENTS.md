# AGENTS.md

gitany is a static, multi-platform release/asset CLI — GitHub, GitLab, Gitee, GitCode, and a platform
described by a TOML file — in C++23 modules, built by [mcpp](https://github.com/mcpp-community/mcpp).
This page holds the rules in their shortest form, each linked to where it is stated in full; where
the two differ, the linked document holds.

## Where a fact lives

| Path | Holds | Rule |
|---|---|---|
| `src/` | one module unit per file, flat: `cli`, `schema`, `core`, `net`, `output`, `sanitize`, `auth`, `vault`, `config`, `history`, `pool`, `target`, `query`; `backends/` is one directory of partitions, a partition per built-in platform | a single-file module gets no directory of its own; a new unit first argues why it cannot join an existing one; unit-local helpers live after `module :private;` |
| `docs/` (+ `*.zh-CN.md`) | how to use what a release implements: [the index](docs/README.md), [the contract](docs/contract.md), [platform files](docs/platforms.md) | English and Chinese in parity |
| `docs/gitany-skills/` | the skills behind `gitany <command> --agent-skill-doc` | Agent Skills format, English, ≤ 100 lines; `build.mcpp` embeds them |
| `tests/unit/`, `tests/e2e/` | mtest cases beside the subject; the binary as its users run it (an isolated HOME, a fake platform over TLS) | a case names the behaviour it asserts; a case lacking what a machine holds says `skip` with the reason — CI asserts none did |
| `.agents/docs/architecture.md` | the design: goals, architecture, every subsystem, the trade-offs | one document, pure design; it changes in the pull request that changes the design |
| `.agents/skills/` | the procedures for agents on this repository | [contributing](.agents/skills/gitany-contributing/SKILL.md), [an issue](.agents/skills/gitany-report-issue/SKILL.md), [a release](.agents/skills/gitany-publish-release/SKILL.md), [a mirror workflow](.agents/skills/gitany-mirror-workflow/SKILL.md) |
| `.github/workflows/` | CI (seven legs) and the release (a draft, by hand) | a documentation-only pull request starts no CI run; a skill does |

## Code

- **`.cppm` only** — never `.cpp`, `.h`, `.hpp`. One recorded exception (design §2.3): `src/main.cpp`
  (`main()` alone). The skills are a generated C++ module (`gitany.skills`), not a header.
- **An import names the module that defines a type**, not one that forwards it: `import std;`,
  `import gitany.<x>;`, the mcpplibs modules. Dependencies come from mcpp-index first; header-only
  libraries do not enter the tree; what the index lacks is a minimal `.cppm` here.
- **No platform macros and no system headers** in `src/` or `tests/`: a platform question is a
  compile-time constant of `mcpplibs.os` in `if constexpr`, an OS operation an `mcpplibs.os` call, a
  run-time fact asked once at run time. Platform differences live in the adapter partitions and data
  tables.
- **The core is platform-agnostic:** `gitany.core` orchestrates through the `Backend` concept and the
  capability tables. A new backend is one adapter partition plus one registry row; a backend PR that
  diffs `core`, `cli` or `output` is rejected.
- **The CLI is declared**, with the mcpplibs `cmdline` module; `gitany.cli` only synthesizes
  precedence — flag > env > config > platform default. A declared option changes the request or is
  refused by name; every default has an explicit override.
- **Operations are data:** a verb is a row of the catalog and one `OpSpec` row per platform;
  `gitany.core` runs rows and has no verb of its own (a verb PR that diffs `core` or `output` is
  rejected; a missing platform row is refused before any request).
- **One document shape**, `gitany.v1` — `data`, `error{kind, exit, http, message, remedy}`, `meta`;
  `net::classify` is the one place an HTTP status becomes an exit code.
- **The baseline is C++23;** C++26 features enter on demonstrated need, where both compilers agree.
  A comment states why, from what was measured.
- **Accounts are data** — `~/.gitany/config.toml` (0600), or env injection for CI: a platform, a host,
  a token reference. Parallel work is an account pool with per-account rate limiting and
  work-stealing: one account's 403/429 never fails another's task.

## Security invariants

Structural — a change that weakens one needs a change to the design (§8.1) and a reviewed migration.

1. **Tokens travel in headers only.** A query-parameter fallback is printed as a loud degradation
   and forbidden where the output may reach a public surface.
2. **Every byte of output passes `gitany.sanitize`**, fail-closed: credential-shaped residue refuses
   the output unless `--debug-tokens` is given — which CI rejects.
3. **Tokens never on argv** (`ps` sees it): named accounts, keyring references (`token-keyring`: the
   system's keyring, gitany#26), env injection. A token gitany keeps goes to the keyring by default
   (`--storage auto`) and is a vault record only where there is none, said in `meta.degradations`.
4. **Provider error bodies are hostile input:** an exit class and a message, never the body; URLs
   printed truncated at `?`.
5. **A platform file is guarded like a token** ([the grammar](docs/platforms.md)): read only from
   `~/.gitany/platforms/<id>.toml` (0600) or an explicit `--platform-file`, an explicit `hosts`
   allow-list, header-only auth, an `https://` base, a built-in's id refused rather than merged.
6. **Support is data:** a platform serves an operation through a row or refuses it with its reason
   (`kind: "unsupported"`, exit 2) — never a silent fall-through to another platform.

## Build, test, contribute

- `mcpp build` (the manifest `mcpp.toml`); CI runs GCC 16.2 and LLVM 23 on Linux, macOS and Windows.
- `mcpp test` rebuilds the test programs, not the binary — `mcpp build` first; `--list`,
  `--case <pattern>`, `--changed <path>`, `--since <commit>` pick what runs.
- A build that rewrote `mcpp.lock` fails CI's "the lock file holds": restore it, unless the
  dependency change is the point — then commit it.
- The skills' guards (design §10.3): 1 a first-level command without a skill, 2 a link that does not resolve from the
  skill's own directory, 3 a console example that does not run under `--dry-run`.
- To see what gitany does, ask the built binary under `target/`, an isolated `HOME` and
  `GITANY_CONFIG`: `--dry-run` what would be sent, `auth test <name>` the token, `history --last 5`
  what a run did, `schema <noun.verb>` the shape, the contract the exit code's class.
- An issue (`gitany issue create`) → a branch off `main` → verified by scope (behaviour: build plus
  the tests that cover it; documentation: its examples and links) → commits `<type>(<scope>):
  <description>` (`feat`, `fix`, `test`, `docs`, `refactor`, `ci`, `chore`, `deps`) → `gitany pr create`
  → CI's seven legs green. One concern per pull request; a design change edits the design document in
  the same pull request; never push to `main`.

## Read on

- [The contributing skill](.agents/skills/gitany-contributing/SKILL.md) — the whole workflow, what a
  change touches, what is refused.
- [The skills](docs/gitany-skills/README.md) — `gitany --agent-skill-doc` is the map, `gitany <command>
  --agent-skill-doc` one command.
- [Platform files](docs/platforms.md), [the documentation](docs/README.md), [the architecture design](.agents/docs/architecture.md).
