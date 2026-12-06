# gitany

> 一个静态 CLI,用于在任何 git 平台上管理 release、issue、PR 与 CI 运行。

[![CI](https://github.com/Sunrisepeak/gitany/actions/workflows/ci.yml/badge.svg)](https://github.com/Sunrisepeak/gitany/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/Sunrisepeak/gitany)](https://github.com/Sunrisepeak/gitany/releases)
[![License](https://img.shields.io/badge/license-Apache--2.0-blue)](LICENSE)

[![built with: mcpp](https://img.shields.io/badge/built%20with-mcpp-8E24AA)](https://github.com/mcpp-community/mcpp)
[![C++ 23](https://img.shields.io/badge/C%2B%2B%2023-Modules-00599C)](AGENTS.md)
[![platforms](https://img.shields.io/badge/platforms-github%20%7C%20gitlab%20%7C%20gitee%20%7C%20gitcode%20%7C%20yours-0E7C7B)](https://github.com/Sunrisepeak/gitany#quick-start)

[English](README.md) | **简体中文** · [文档](docs/README.zh-CN.md) · [mcpp](https://github.com/mcpp-community/mcpp) · [xlings](https://github.com/openxlings/xlings) · [xim-pkgindex](https://index.xlings.org/packages/gitany/) · [OpenKal](https://github.com/mcpplibs/openkal) · [Releases](https://github.com/Sunrisepeak/gitany/releases)

一套命令覆盖 git 托管平台:release 与资产、issue、PR、CI 运行与成员均为同一组动词,名称、`--json` 输出与退出码一致。
四个平台内置,第五个是 TOML 文件。token 仅置于 header 中,绝不进入 URL 或命令行。以 C++23 modules 编写,
由 [mcpp](https://github.com/mcpp-community/mcpp) 构建,经 [OpenKal](https://github.com/mcpplibs/openkal) 生成单一静态二进制。

## 快速开始

### 安装

通过 [xlings](https://github.com/openxlings/xlings) 安装 —— 支持 Linux、macOS 与 Windows 的包管理器,`xlings use` 用于切换版本。

```console
xlings install gitany
```

<details>
<summary>尚未安装 xlings 时,展开查看安装命令</summary>

Linux / macOS

```console
curl -fsSL https://d2learn.org/xlings-install.sh | bash
```

Windows —— PowerShell

```console
irm https://d2learn.org/xlings-install.ps1.txt | iex
```

Windows 上镜像暂时不能自己解析名字、也找不到根证书(mcpplibs/openkal#73):`gitany self doctor` 会说明。在此之前,
用 PowerShell 这样设置(在 Windows runner 上实测过):

```powershell
# on the drive gitany runs from: the system's name servers, then its roots as one PEM
mkdir \etc\ssl -Force > $null
(Get-DnsClientServerAddress -AddressFamily IPv4 | ? ServerAddresses).ServerAddresses | Select -Unique | % { "nameserver $_" } | Set-Content \etc\resolv.conf
$pem = foreach ($c in Get-ChildItem Cert:\LocalMachine\Root) { '-----BEGIN CERTIFICATE-----'; [Convert]::ToBase64String($c.RawData, 'InsertLineBreaks'); '-----END CERTIFICATE-----' }
Set-Content \etc\ssl\cert.pem $pem -Encoding ascii
```

</details>

<details>
<summary>亦可由 agent 完成安装,展开查看提示词</summary>

```text
使用 `xlings install gitany` 安装 gitany(https://github.com/Sunrisepeak/gitany)。
若尚未安装 xlings,先从其仓库(https://github.com/openxlings/xlings)安装 xlings。
安装完成后运行 `gitany --version` 确认。
```

</details>

### 配置并使用

首先在 [github-tokens](https://github.com/settings/tokens) 创建 token:`Fine-grained` 类型勾选 `Contents`、`Issues`、
`Pull requests` 的读写权限,或 `Classic` 类型勾选 `repo`。随后添加账号;终端会提示输入 token,粘贴后回车:

```console
gitany auth add my-github --platform github
gitany auth test my-github                              # status 200 · 214 ms · login <用户名>
gitany release list -R github.com/owner/repo
```

账号保存在 `~/.gitany/config.toml`,`gitany auth list` 仅显示各 token 的末四位,形如 `***7KxQ`。粘贴的 token 存进系统的密钥环
(钥匙串、Credential Manager、Secret Service),没有密钥环时存成 vault 记录,gitany 会说明存在哪里。在脚本或 CI 中须显式指定
token 来源:`--token-stdin`、`--token-env GITHUB_TOKEN` 或 `--token-file PATH`。

<details open>
<summary>GitLab —— 个人访问令牌,在 <a href="https://gitlab.com/-/user_settings/personal_access_tokens">gitlab-tokens</a> 创建。</summary>

scope 勾选 `api`;自建实例需附加 `--host gitlab.example.com`。

```console
gitany auth add my-gitlab --platform gitlab
```

</details>

<details>
<summary>Gitee —— 私人令牌,在 <a href="https://gitee.com/profile/personal_access_tokens">gitee-tokens</a> 创建。</summary>

勾选 `user_info`、`projects`、`issues`、`pull_requests`。

```console
gitany auth add my-gitee --platform gitee
```

</details>

<details>
<summary>GitCode —— 个人访问令牌,按 <a href="https://docs.gitcode.com/docs/help/home/user_center/security_management/user_pat">gitcode-tokens 指南</a>创建。</summary>

`头像` → `个人设置` → `访问令牌` → `新建访问令牌`;scope 按需勾选(`projects`、`issues`);token 仅显示一次。

```console
gitany auth add my-gitcode --platform gitcode
```

</details>

<details>
<summary>场景 —— token 与账号、供 agent 使用、添加新平台</summary>

## 场景

### token、账号与平台

每个账号是一个命名条目,对应一个 token 与一个平台。每个平台有一个默认账号(以 `auth use NAME` 设置);命令默认使用该账号,
`--account` 可指定其他账号:

- **不同权限的 token** —— 只读 token 用于查询,可写 token 用于发布 release:分别建立账号。
- **多个平台上的多个账号** —— 个人与公司、GitHub 与 GitLab:`-R host/owner/repo` 按主机选择平台,`--account` 选择账号。
- **一次发布到多个平台** —— 一份 *plan* 指定 release、文件与目标平台;`mirror` 执行时各账号使用各自的预算,
  一个账号收到 429 时不影响其他账号的步骤:

```console
gitany auth add ci-gitee --platform gitee --token-env GITEE_TOKEN
gitany mirror --plan release.json --dry-run
gitany mirror --plan release.json --parallel 6
```

`--parallel 6` 表示并发执行 6 步(默认为 4)。plan 的结构与账号池的预算分配,见 `gitany mirror --agent-skill-doc`。

### 供 agent 使用

输出为结构化数据(`--json`,统一的 `gitany.v1` 结构;各平台退出码一致);每个写操作均提供 `--dry-run`,仅列出 header 名称,
不含凭据;token 按值掩码,不会进入 agent 的上下文。skills 内置,按需加载,包含经验法则与各命令适用的场景:

```console
gitany --agent-skill-doc                  # 总览:规则、场景、经验法则,以及每个 skill 的索引
gitany mirror --agent-skill-doc           # 一个命令的 skill
```

多个 agent 可同时工作而互不阻塞:各自使用独立账号(`--account`);home 目录中的共享状态仅追加、无锁。文件见
[agent skills](docs/gitany-skills/README.md)。

### 添加新平台

一份 TOML 文件即可描述一个 HTTPS API,采用 gitany 的定义方式:主机、token 所用的 header、每个操作对应的一行。内置平台
采用同一写法,因此 `gitany platforms show gitee` 会将 Gitee 以文件形式输出,自定义平台可在此基础上修改。
`gitany platforms` 列出全部平台;`validate <file>` 离线校验文件;`add <file>` 将其安装至 `~/.gitany/platforms/`
(0600;绝不读取工作目录)。各键与行的定义见[平台文件](docs/platforms.zh-CN.md)。

<details>
<summary>平台文件的结构(节选)</summary>

```toml
schema      = "gitany.platform.v1"
id          = "intra"
api_base    = "https://intra.example.com/api/v4"
auth_header = "PRIVATE-TOKEN"          # token 以 "PRIVATE-TOKEN: <token>" 的形式发送
hosts       = ["intra.example.com"]    # token 仅允许发送至这些主机

[[rows]]
op     = "release.list"
method = "GET"
path   = "projects/{owner}/{repo}/releases"
```

完整的文件中,catalog 的每个动词均有对应的一行或一条声明 —— 可从 `gitany platforms show gitee` 的输出开始修改。

</details>

</details>

## 维护和贡献

项目由 [@Sunrisepeak](https://github.com/Sunrisepeak) 维护,欢迎提交 issue 与 PR。

1. **创建 issue** —— 提交 bug(附命令、其 `--dry-run` 输出与退出码)或提案,先讨论再实现。
2. **实现**:基于 `main` 创建分支,按范围验证 —— 行为变更运行 `mcpp build` 及覆盖该行为的测试;文档变更核对示例与链接。
3. **使用 gitany 创建 PR**:`gitany pr create --head <branch> --base main --title <title> --body-file <notes>`;每个 PR 只处理一件事;CI 须通过;绝不推送 `main`。
4. **提交信息**格式 `<type>(<scope>): <description>`(`feat`、`fix`、`test`、`docs`、`refactor`)。

完整规则见[仓库规则](AGENTS.md);设计见[架构设计文档](.agents/docs/architecture.md)。若由 AI agent 协助,发送以下提示词:

```text
Contribute to gitany (https://github.com/Sunrisepeak/gitany).
Run `gitany --agent-skill-doc` and `gitany pr --agent-skill-doc` for the built-in skills,
then follow .agents/skills/gitany-contributing/SKILL.md of the repository to help me submit a contribution.
```

## 许可

Apache-2.0
