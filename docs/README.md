# gitany docs

**English** | [简体中文](README.zh-CN.md)

gitany is one static CLI for releases, assets, issues, pull requests, CI runs and members on GitHub, GitLab, Gitee
and GitCode — or any git platform described in one TOML file. The [README](../README.md) installs it and adds a
first token; this page says where each kind of answer is.

| To know | Read |
|---|---|
| What a command answers: the `gitany.v1` envelope, exit codes, the security boundary, what an agent can rely on | [the output contract](contract.md) |
| What a script may rely on: the invocation, accounts in CI, time bounds, exit codes, and the scenarios a test runs | [the scripted profile](profile.md) |
| What a command takes | the program itself: `gitany --help`, `gitany <command> --help` |
| The shape of one answer | `gitany schema`, `gitany schema release.list` |
| How a command is used, and the decisions to make | the built-in skills: `gitany --agent-skill-doc`, `gitany <command> --agent-skill-doc`; the files: [agent skills](gitany-skills/README.md) |
| Which platform serves what, and why a verb is refused there | `gitany platforms`, `gitany platforms show <id>` |
| A platform of your own | [platform files](platforms.md), the grammar of a file; the README's [adding a platform](../README.md#adding-a-platform) |
| Why gitany is the way it is | the [architecture design](../.agents/docs/architecture.md) (Chinese) |
| How to change gitany | [the repository rules](../AGENTS.md) and [the contributing skill](../.agents/skills/gitany-contributing/SKILL.md) |
