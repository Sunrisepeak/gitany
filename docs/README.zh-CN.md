# gitany 文档

[English](README.md) | **简体中文**

gitany 是一个静态 CLI,管 GitHub、GitLab、Gitee、GitCode 上的 release、资产、issue、PR、CI 运行与成员 —— 也能管你用
一份 TOML 文件描述的任何 git 平台。[README](../README.md) 负责安装并添加第一枚令牌;本页说明每类答案在哪里。

| 想知道 | 看 |
|---|---|
| 一个命令回答什么:`gitany.v1` 信封、退出码、安全边界、agent 能依赖什么 | [输出契约](contract.zh-CN.md) |
| 脚本能依赖什么:调用方式、CI 中的账号、时限、退出码,以及测试运行的场景 | [脚本化使用的约定](profile.zh-CN.md) |
| 一个命令接受什么 | 程序本身:`gitany --help`、`gitany <command> --help` |
| 一个答案的形状 | `gitany schema`、`gitany schema release.list` |
| 一个命令怎么用、要做哪些决策 | 内置的 skill:`gitany --agent-skill-doc`、`gitany <command> --agent-skill-doc`;文件在 [agent skills](gitany-skills/README.md)(英文) |
| 哪个平台提供什么、某个动词为什么在那里被拒 | `gitany platforms`、`gitany platforms show <id>` |
| 你自己的平台 | [平台文件](platforms.zh-CN.md),一份文件的语法;README 的[添加新平台](../README.zh-CN.md#添加新平台) |
| gitany 为什么是这样 | [架构设计](../.agents/docs/architecture.md) |
| 怎么改 gitany | [仓库规则](../AGENTS.md)与[贡献 skill](../.agents/skills/gitany-contributing/SKILL.md) |
