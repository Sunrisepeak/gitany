---
subject: Agent CLI 生态设计 —— gitany 应用层、cmdline 运行时与构建期能力、mcpp-index 发布
status: draft-for-review（2026-12-03；基线 gitany v2026.12.3.3 / 9137e93、cmdline 0.0.7；mcpp-plugins 不改；不含实现）
---

# Agent CLI 生态设计：gitany × cmdline × mcpp-plugins × mcpp-index

本文是一份**跨仓库**设计，不再只是 gitany 的 issue 清单。它回答四层问题：

1. **gitany 应用层**：9 条 issue 里哪些是使用侧或已经支持的，哪些是 bug/缺口；草稿 release、资产替换、
   PR 评审面、代理传输、根 help 与 `self` 怎么落。
2. **cmdline 库层**：`--agent-skill-doc`、帮助分组/一层布局、每命令一句话，哪些是通用机制，能作为
   **可选能力**放进库；哪些必须留在应用。
3. **构建层**：skills 的扫描、校验、LF 归一、嵌入，是否该由 mcpp 的官方构建插件承担；构建期能不能
   “控制 cmdline”。
4. **发布层**：cmdline、gitany、mcpp-index 的版本、feature、依赖与回退顺序；mcpp-plugins 保持 `tools-embed` 不变。

gitany 自身的架构仍以 [architecture.md](architecture.md) 为准；本文是跨仓库的契约与落地计划，gitany 的设计变化
在同一 PR 写回 architecture.md，cmdline 的变化在它的 README/设计文档里落。每条问题的写法相同：
场景 → 证据 → 判定 → 方案 → 验证。文末有一节多角度自我 review，列出初稿的问题与已修正项。

## 生态范围与分层

| 仓库 | 角色 | 本文的设计 |
|---|---|---|
| [Sunrisepeak/gitany](https://github.com/Sunrisepeak/gitany) | 应用：命令树、动作、平台适配、skill 内容 | A–D 的 issue 修复；F 的 `self` 与根 help；消费 cmdline（runtime + build feature） |
| [mcpplibs/cmdline](https://github.com/mcpplibs/cmdline) | 解析器、help、内置构建 helper | G 的运行时 hook/help/`agent_skills`；H 的 `mcpplibs.mplugin.cmdline`（默认路径/布局，生成 C++ module 而非头文件）；删 xmake、README 最简 |
| [mcpp-community/mcpp-plugins](https://github.com/mcpp-community/mcpp-plugins) | 官方构建插件 | 不改：保留通用 `tools-embed`；skills 的默认/自定义 helper 放进 cmdline，不新增官方工具 |
| [mcpp-community/mcpp-index](https://github.com/mcpp-community/mcpp-index) | 包索引 | I 的版本、feature、lock 与发布顺序 |
| [mcpp-community/mcpp](https://github.com/mcpp-community/mcpp) | 构建工具 | 不改；`build.mcpp` 与插件 surface 已够用 |

```text
构建期   mcpp ──> build.mcpp ──> cmdline/rules plugin ──> generated skills table
                                                                     │
运行期   gitany ──> cmdline（help 布局 · pre-action flag hook）      │
              └──> agent_skills resolver ───────────────────────────┘
发布     mcpp-index ──> cmdline 0.1.0（runtime + build features）──> gitany mcpp.toml + mcpp.lock
```

**什么放哪里。**

| 关注点 | 归属 | 理由 |
|---|---|---|
| 命令树、动作、选项、类型校验 | 应用（gitany） | 编译期类型安全；生成出来的树会丢动作与 IDE 支持 |
| 子命令分组、两层/一层布局、字母序、尾注 | cmdline | 纯渲染，跨应用可复用 |
| `--help`/`--version` 之外的自定义“解析后、动作前”应答 | cmdline | 通用时序，不绑定 Agent Skills |
| Agent Skills 的 flag 名、根索引约定 | cmdline 的可选 helper | 约定可复用；不读文件、不嵌入 |
| skill 正文与命令路径的映射 | 应用（gitany） | 产品文档是应用的内容 |
| skill 的扫描、格式校验、LF 归一、嵌入 | cmdline 的 build helper（默认 + 自定义） | 与运行时 helper 同一包/版本；默认路径与布局一键生效 |
| 包的版本、feature、lock | mcpp-index + 各仓库 manifest | 生态发布的事实源 |

**非目标。**

- 不在构建期生成整棵命令树或动作；`build.mcpp` 生成数据与校验，不生成 C++ 行为。
- 不把 skill 正文、Agent Skills 格式解析放进 cmdline 核心；helper 只认“一个 flag 和一个 resolver”。
- 不用宏控制 cmdline 的 feature；可选代码用包 feature / 独立模块，C++23 modules 不靠 `#if`。
- 不引入网络、遥测、运行时文件读取；skill 在构建期嵌入。

## 直接回答

| 问题 | 结论 |
|---|---|
| `--agent-skill-doc` 能放进 cmdline 吗？ | **能，但要拆三层**：通用的“解析后、动作前应答 flag”进 cmdline core（`answer_flag`/`answer_flags`）；Agent Skills 的 flag 名/正文/索引做**可选 helper**；skill 内容与命令路径留在应用。 |
| 命令行的“启发式帮助”能放进 cmdline 吗？ | **布局与时序能，文案不能**。`groups_as_sections`、组顺序、字母序、尾注落点进 cmdline；分几组、每命令一句话、示例与下一步留在应用。 |
| 构建期控制 cmdline 能用 mcpp 构建插件吗？ | **不能控制解析器，能生成数据**。cmdline 的 `mcpp/cmdline/` 里提供内置 build plugin 包 `mcpplibs.mplugin.cmdline`：默认 `docs/<app>-skills` + 标准布局一键 `embed_default()`，也可 `embed(options)` 自定义；`build.mcpp` 通过 runtime 包 reexport 引入它；可选代码用 feature（mcpp 解析，不用宏），命令树/动作仍是 C++。 |
| `auth` 和 `self` 怎么放？ | `auth`、`config`、`platforms`、`schema` 放进 `SUBCOMMANDS`；`self` 收 `alias`、`auth`、`completion`、`config`、`history`、`platforms`、`schema`、`version` 八个孩子；`alias`/`completion`/`history`/`version` 的根拼写变隐藏别名。 |

## 0. 结论摘要（gitany 层）

基线是当前 `main` 的 `9137e93`（`gitany 2026.12.3.3`，已安装二进制与源码一致）。9 条 issue 的判定：

| Issue | 标题要点 | 判定 | 一句话 |
|---|---|---|---|
| [#13](https://github.com/Sunrisepeak/gitany/issues/13) | 草稿 release 不能按 tag 读取或发布 | **bug** | GitHub 的 `releases/tags/{tag}` 看不见草稿，`release get/edit/delete` 与全部 asset 流程都只走这条读路径 |
| [#14](https://github.com/Sunrisepeak/gitany/issues/14) | 资产下载 status 0 / exit 5 | **bug（传输缺口）** | 本机不能直连 `github.com:443`，而 gitany 不读 `HTTPS_PROXY`；tinyhttps 本身支持代理 |
| [#15](https://github.com/Sunrisepeak/gitany/issues/15) | `pr get` 没有 draft/mergeable/files/reviews | **部分支持 + 缺口** | labels/body/head_sha 与 `commit checks` 已有；评审面缺字段、缺两个动词、缺 mergeability 守卫 |
| [#16](https://github.com/Sunrisepeak/gitany/issues/16) | 资产不能被显式替换 | **缺口** | 没有 ensure/`--replace`，mirror 也是盲上传；issue 里写的 exit 8 不是当前行为（当前是平台 422 → 5） |
| [#3](https://github.com/Sunrisepeak/gitany/issues/3) | search 读错对象、GitCode 搜索 | 已修复 | `12.3.1`：GitHub 行读 `/items`，GitCode 的行按实测形状 |
| [#6](https://github.com/Sunrisepeak/gitany/issues/6) | e2e 读了开发者的 config | 已修复 | e2e 每个程序一个自己的 HOME |
| [#7](https://github.com/Sunrisepeak/gitany/issues/7) | issue/PR 缺 labels/body/head_sha，get 按键字母序 | 已修复 | `12.3.3`：三个字段进记录，人读输出先标题后正文 |
| [#9](https://github.com/Sunrisepeak/gitany/issues/9) | merge 方法、issue labels、release target/latest、dispatch inputs | 已修复 | `12.3.3`：五个写选项都在 |
| [#11](https://github.com/Sunrisepeak/gitany/issues/11) | Release workflow 的 checkout 删掉了 dist | 已修复 | `9137e93`：checkout 在前，missing asset 被点名 |

**总体结论：没有一条是“用户用错了”。** 5 条 closed 是已落地的修复；4 条 open 都是 gitany 侧的真实缺口：

| 类别 | issue | 说明 |
|---|---|---|
| 已经支持 / 已修复 | #3 #6 #7 #9 #11；#15 的 checks/labels/body/head_sha | 不需要再动代码；#6 的隔离原则要在 #14 里补代理变量 |
| bug | #13 #14 | 已承诺的流程失败：草稿发布、资产下载 |
| 缺口 | #15 #16 | 字段/动词/守卫、ensure/replace 没有入口 |
| 使用侧 / 环境 | #14 的触发条件 | 本机直连 github.com 被拦；根因仍是 gitany 不读代理 |

- **#13、#14 阻断已写进文档的流程**（发布草稿；mirror/download 资产），优先级最高；
- **#16 阻断“gitany 作为唯一写客户端”的迁移**，但它依赖 #13 的 release 解析；
- **#15 是评审循环的效率与正确性问题**（draft 跳过、mergeability 判定），独立于前三项。

已经支持、可作为绕行但不能算修复的路径：

| Issue | 今天能用什么 | 为什么不算修复 |
|---|---|---|
| #13 | `gitany api -X PATCH repos/.../releases/<id> -f draft=false` | 要先从别处拿 id；`release edit <tag>` 仍失败，asset 仍看不见草稿 |
| #14 | `curl`/`gh` 走 `HTTPS_PROXY`；gitany 的 `api` 直连 `api.github.com` 可用 | 资产下载与 mirror 是文档承诺的路径，不能要求用户换工具 |
| #15 | `commit checks <head_sha>`、`run list --sha`、`api .../files`、`api .../reviews` | 每个 PR 多 2–3 个手工请求，形状不受契约保护 |
| #16 | `asset delete` + `asset upload`；默认不可变语义 | 两条命令之间有指针缺失窗口，issue 已明确拒绝 |
| closed | 各自的修复与测试 | 回归守卫已存在；#6 的测试隔离在 #14 里还要补代理变量 |

另有一项不属于 issue 列表的优化：**根 help 从四组收成两组（`SUBCOMMANDS` / `SELF MANAGEMENT`），
不再有第二级，每个命令只留一句话，并新增 `self` 收纳自管理命令**。它改的是两张命令表，见 §9。

## 1. 判定口径

**基线。** `mcpp.toml` version `2026.12.3.3`；`git log -1` = `9137e93`；已安装 `gitany 2026.12.3.3` 复现。
源码行号以该 commit 为准。

**“使用侧”的定义。** 用户调用方式不对、环境问题但不属于 gitany 的职责、或者不改行为就已能完成。三者都不是时，
判为 gitany 的 bug/缺口。按这个口径，4 条 open 里没有纯使用侧问题；#14 的触发条件在环境，**根因在 gitany**。

**“bug”与“缺口”的区别。** bug 是已承诺的行为失败（文档、目录、契约写明却做不到）；缺口是语义上应有、今天
没有入口。#13/#14 是 bug，#15/#16 是缺口（#15 同时有一处行为缺陷：mergeability 没有守卫）。

**设计规则（只引用，不重复）。** 命令目录是唯一事实源（§3.1）；动词是目录一行加每个平台一行或带理由的拒绝
（§4.2、§4.3）；多步动词用行，过程逻辑才是 Flow（§4.4）；输出是 `gitany.v1` 的加性契约（§5.1）；dry-run 是
全部网络行为（§5.4）；token 只在 header、输出统一净化、平台答案是敌意输入（§8）；未实测不写平台事实（§1.3）。

## 2. 逐条判定

### 2.1 #13：草稿 release 按 tag 不可见

**场景。** Release workflow 用 `--draft` 建一个草稿，评审后发布；发布这一步是 release 流程的动词。

**证据（issue 实测 + 源码）。**

- GitHub：`GET /releases/tags/v2026.12.3.3` → 404；`GET /releases/467097711` → 200（`draft: true`）；
  `GET /releases?per_page=10` → 200，草稿在列表里。同一枚 `contents: write` token。
- 源码只有一条按 tag 的读路径：`core::read_release` 调 `Op::release_get`（`src/core.cppm:647`），
  GitHub 的行是 `repos/{owner}/{repo}/releases/tags/{tag}`（`src/backends/github.cppm:337`）。
  资产列表也走同一个 tag 路径（`src/backends/github.cppm:340`）。
- `release_get`、`release_create`（ensure）、`release_edit`（`fetch_release`）、`release_delete`、`asset_url`
  （list/download/verify/upload 的 URL 与 prepare）、`asset_delete`、`mirror` 的 release 步骤，全部经过它。
- 文档已经承诺这条路：`docs/agent-skills/gitany-release/SKILL.md` 写“`release edit <tag> --draft false`
  是发布的最后一步”，`gitany-publish-release` 也写同一步。今天这一步对草稿必然 404。

**判定：bug。** 不是“GitHub 的怪癖”，而是 gitany 把一个平台的读取限制当成了全部读取。

**影响面。**

| 流程 | 今天 | 期望 |
|---|---|---|
| `release get <tag>` | 草稿 404 | 读到草稿，`draft: true` |
| `release create <tag>` | 草稿被当成不存在，POST 后平台 422 | ensure：`action: found`，不修改 |
| `release edit <tag> --draft false` | 404，无法发布 | PATCH 到 id，发布 |
| `release delete <tag>` | 404 | 读到 id 后删除 |
| `asset list/download/verify/delete` | 草稿资产 404 | 按 release id 读 |
| `asset upload` | prepare 的 tag 读 404 | 按 release id prepare |
| `mirror` 的 release/asset 步骤 | 同上 | 同上 |

**使用侧绕行。** 用 `api` 先按列表找到 id，再 PATCH；这也是 issue 里这次发布的做法。它证明的是“能做”，
不是“gitany 支持”。

### 2.2 #14：资产下载在代理环境里必失败

**场景。** 文档把 `asset download` 作为 mirror/release 的组成；本机上下载一个 GitHub release 资产。

**复现（2026-12-03，已安装 2026.12.3.3）。**

```
$ gitany --account speak-agent asset download SHA256SUMS --tag v2026.12.3.3 \
    -R github.com/Sunrisepeak/gitany --out /tmp/SHA256SUMS -v
gitany: request method=GET ms=1654  status=200 url=https://api.github.com/repos/Sunrisepeak/gitany/releases/tags/v2026.12.3.3
gitany: request method=GET ms=10152 status=0   url=https://github.com/Sunrisepeak/gitany/releases/download/v2026.12.3.3/SHA256SUMS
gitany: GET https://github.com/... -> 0
exit 5
```

同一时刻：

- `curl -4 -sSL --noproxy '*'` 直连 `github.com`：`SSL connection timeout`（12 s，`20.205.243.166`）；
- `curl -4 -x http://127.0.0.1:7897`：302 → 200，0.4 s；
- `curl` 直连 `api.github.com`：200，1 s；
- `getent ahosts github.com` / `objects.githubusercontent.com`：只有 IPv4；
- 环境里 `https_proxy=http://127.0.0.1:7897/`，`ALL_PROXY=socks://127.0.0.1:7897`。

**根因。** 不是 `send_plain` 的信封，不是 IPv6（DNS 只有 A），也不是 TLS 边缘：本机直连 `github.com:443` 被
拦，`api.github.com` 没被拦。`curl`/`gh` 读标准代理变量，gitany 不读。tinyhttps 0.3.6（`mcpp.lock`）的
`HttpClientConfig` 有 `proxy`，`proxy.cppm` 支持 HTTP/HTTPS CONNECT 与 SOCKS5/SOCKS5H；gitany 的
`TinyTransport` 从未设置它（`src/net.cppm`）。10.1 s 正是 tinyhttps 默认的 10 s connect timeout。

**判定：bug（传输缺口）。** 现象是环境，根因是 gitany 缺少标准代理语义；issue 里“something in
send_plain/tinyhttps”的判断可以收窄为“gitany 没把代理交给 tinyhttp”。

**使用侧绕行。** `curl`/`gh`；这不能覆盖 `mirror` 的资产下载与校验，不算修复。

### 2.3 #15：评审面缺字段、缺动词、缺 mergeability 守卫

**场景。** 批量 review 50 个 PR：先跳过 draft，再看改了哪些文件、有没有冲突、有没有 prior review，然后 merge。

**证据（当前 `pr get` 实测 + 源码）。**

- `pr get 1812` 的 JSON 是 14 个键：`base, body, created_at, head, head_sha, id, labels, merged, number,
  state, title, updated_at, url, user`；没有 `draft`、`mergeable`、`merge_state`、`files_changed`、`commits`。
- `gitany pr --help` 只有 10 个动词：list/get/create/edit/comment/comments/labels/merge/close/reopen；
  没有 `files`、`reviews`。
- `pr comments` 是 issue-comment 线程，不是 review；review 的 `state` 不在里面。
- 后端行：GitHub `pr_get` 用 `discussion_fields`（`src/backends/github.cppm:363`），PR 与 issue 共用一张表，
  所以 PR 专属字段没有落点；输出 `pr` 与 `issue` 也共用 `discussion_fields`（`src/output.cppm:112`）。
- 已经支持的部分：`commit checks <head_sha>`、`run list --sha`、`pr get` 的 labels/body/head_sha（#7、#9 的
  修复）。issue 自己也把这三项列为已解决。

**平台事实（本次复核）。**

| 字段/端点 | GitHub | GitLab | Gitee / GitCode |
|---|---|---|---|
| `draft` | `GET /pulls/{n}` 有；列表也有 | `draft` | 未实测 |
| `mergeable` | bool 或 null；刚 push 后是 null | 无这个 bool；有 `has_conflicts` | 未实测 |
| `merge_state` | `mergeable_state`：clean/dirty/blocked/behind/draft/unknown… | `detailed_merge_status` | 未实测 |
| `files_changed` | `changed_files` | `changes_count`（样本为 null） | 未实测 |
| `commits` | `commits` | 无直接字段 | 未实测 |
| `files` | `GET /pulls/{n}/files`，3000 文件上限 | `GET .../changes` 的 `changes[]`，或 `/diffs` | 未实测 |
| `reviews` | `GET /pulls/{n}/reviews`，state 为 APPROVED/CHANGES_REQUESTED/COMMENTED/PENDING/DISMISSED | `GET .../reviews` 404（实测）；approvals 是另一个端点 | 未实测 |

**判定：部分已支持 + 缺口。** 缺的是字段、两个动词和 mergeability 守卫；`pr get → commit checks` 的
路由已经存在，不需要第五个 CI 动词。

**使用侧绕行。** 每个 PR `api pulls/{n}` + `api pulls/{n}/files` + `api pulls/{n}/reviews`，50 个 PR 约 150 个
额外请求；mergeability 还要自己轮询 `pulls/{n}`。能做，但不是契约定型。

### 2.4 #16：同名资产不能显式替换

**场景。** `xlings-res/xim-index` 的 rolling release 里，`*-latest.json` 按设计每次覆盖；其余资产版本唯一。

**证据（源码 + 平台文档）。**

- `asset upload` 只接收 `--tag`，流程是“读文件 → 走 upload steps”，没有先列资产、没有 replace
  （`src/core.cppm:1035` 起；目录行在 `src/schema.cppm` 的 `asset_verbs`）。
- `mirror` 对带 `path` 的资产直接 `asset_upload`，然后 verify（`src/core.cppm:1443` 起）。
- GitHub 文档明确：同名资产上传会报错，必须先删除旧文件（[Upload a release asset](https://docs.github.com/en/rest/releases/assets#upload-a-release-asset)）；
  `gh release upload --clobber` 的做法也是 delete + upload。当前 gitany 没有先列，平台会答 422
  `already_exists`，`net::classify` 把 422 归到 remote/5。**issue 里写的 “conflict (exit 8)” 是它期望的语义，
  不是当前行为**——这正好说明 ensure 语义也没实现。
- GitHub 的 asset 对象现在有 `digest`（实测 `sha256:dbd8…`），但 `asset` 形状与行都没有它，所以今天无法
  不下载就判断“同名同字节”。

**判定：缺口，且是“默认 ensure”与“显式替换”两件事都缺。** 默认的不可变语义应当保留；rolling pointer 是
显式例外。

**使用侧绕行。** `asset delete` + `asset upload`，两条命令之间有窗口；issue 已明确拒绝。

### 2.5 closed issue：已落地的修复

| Issue | 修复证据 | 回归覆盖 |
|---|---|---|
| #11 | `.github/workflows/release.yml` 的 draft job：checkout（`:231`）在 download（`:237`）之前；`[ -f "$a" ]` 点名缺失文件（`:252`） | 该 job 只在 dispatch 跑；建议在发布演练里跑一次 |
| #6 | `tests/e2e/cli.cpp:43` 的 `clean_env()` 给每个程序自己的 HOME | `cli` 32 个 case 在 0664 config 下全过 |
| #7 | `discussion_fields` 的 `labels/body/head_sha`；人读输出按标题、字段、正文 | `tests/unit/output.cpp`、e2e replay |
| #9 | `pr merge --method/--expect-head/--subject/--body`、`issue labels`、`issue create --labels`、`release create --target`、`release edit --latest`、`workflow start key=value` | 目录表与 e2e replay |
| #3 | GitHub 搜索行读 `/items`；GitCode 的 search repo/issue 行按实测，code 404 带理由 | `tests/e2e/replay.cpp` 的假平台形状 |

**判定：都已修复，不需要再动代码。** 唯一要补的是 #6 的同一条测试隔离原则：`clean_env()` 还没有清除
`HTTPS_PROXY`/`ALL_PROXY`/`NO_PROXY`，在 #14 落地后这会让测试依赖开发者的代理。

## 3. 方案总览

应用层 A–F、生态层 G–I，加文档收尾 E：

```text
A  release 解析与草稿（#13） ──> B 资产 ensure / replace（#16）
D  代理传输（#14）                         C  PR 评审面（#15）
F  self / 根 help ──> G  cmdline 0.1.0 ──┐
                  └─> H  cmdline build ───┼─> I  mcpp-index / lock
E  文档与 skill 的连带修正（贯穿）         ┘
```

| 包 | 归属 | 解决 | 主要改动 | 不做什么 |
|---|---|---|---|---|
| A | gitany | #13 | core 的 `resolve_release` / 资产读取回退；GitHub 行；draft 内容下载 | 不新增 `release publish` 动词 |
| B | gitany | #16 | `asset upload --replace`；digest；mirror plan 的 `replace`；备份/回滚 | 不把 release 默认改成可变 |
| C | gitany | #15 | `pr` 字段、`pr files`、`pr reviews`、mergeability 守卫 | 不新增 CI 动词，`commit checks` 已有 |
| D | gitany | #14 | 代理变量/配置、NO_PROXY、测试隔离、错误提示 | 不加 `--proxy`（密码会进 argv） |
| E | gitany | 文档/skill 与 issue 无关但真实 | mirror 的 plan 示例、release 的 assets 说法、dry-run 措辞 | 不改契约 |
| F | gitany | 根 help、`self`、skill 路径 | `root_commands`/`self_commands` 两张表；每命令一句话；`self`；skill 映射 | 不手写根 help（两份渲染会漂移） |
| G | cmdline | 通用可选能力 | `answer_flag`/`answer_flags`；`groups_as_sections`；可选 `agent_skills` helper | 不把 skill 正文/格式放进 core |
| H | cmdline（`mcpp/cmdline/` build plugin） | 构建期 skills | `mcpplibs.mplugin.cmdline`；默认路径/布局/一键 embed + options 自定义；runtime 包 reexport | 不生成命令树/动作；不新增官方插件 |
| I | mcpp-index | 发布 | cmdline 0.1.0 的 runtime/build features、gitany lock/CI | 不做路径依赖 |

**共同原则。**

- 机制在 core，平台事实在行；A/B 的回退由 core 的通用步骤表达，不把 GitHub 写进 core。
- 平台事实没探测就不写；Gitee/GitCode 的 `pr files`、`pr reviews`、`digest` 在实现前用凭据探测，探测不到
  就 `unsupported`/`planned` 并带理由。
- 输出只做加性变更，仍是 `gitany.v1`；新字段在没有平台值时是 `null`，不是省略。
- `--dry-run` 仍然是“全部网络行为”，包括“只在 404 时才发”的回退请求；计划里的条件用 `when` 说明。
- 破坏性不只看动词：`asset upload --replace` 让原本非破坏的动词变成破坏性，非 TTY 必须 `--yes`。
- 根 help 的每条命令只留一句话；usage、选项、平台差异归 `gitany <command> --help`、`gitany schema` 与 skill。

## 4. A：草稿 release 的读取、资产与发布（#13）

### A.1 决策

**不新增 `release publish`。** `release edit <tag> --draft false` 已经是中性写动词，发布只是它的一种取值；
新增 `release publish` 会把 GitHub 的 draft 语义抬成跨平台动词，而 GitLab/Gitee/GitCode 的 release 没有
draft（字段为空）。issue 把它列为备选，本文选“修读取 + 用 edit 发布”，动词面不变。

**一个解析入口。** `core::resolve_release(org, repo, tag)` 成为所有 release 级流程的唯一读入口：

1. 先走 `release_get`（按 tag），与今天完全一致；
2. 只在 **404** 时，走 `releases_list`（已有的行），按 `tag` 匹配；列表按页读，最多 10 页（1000 条）；
3. 找到就返回归一化对象；找不到返回**原来的 404**；
4. 回退请求失败（401/403/429/5xx）时不把 404 改成别的错误，但记一条 `meta.degradations`
   “draft fallback could not run: <class>”，并在 stderr 说一次，避免静默。

为什么复用 `releases_list` 而不是新增内部 op：列表行四个内置平台都有，形状已经归一化（`tag`、`id`、`draft`），
不需要给 `ops_all` 再加一位并让四个分区都写声明。回退是 core 的机制，列表是数据。

**HTTP 请求数。** release 级读（get/create/edit/delete）：已发布仍然 1 个 GET，草稿才是 1 个 404 + 1–N 个
列表页。asset 的读取见 A.2；上传因为多了 ensure 的资产探测，会多一个 GET，这是 B 的语义成本，不是草稿
回退的成本。

**分页上限。** 10 页是刻意的：用一个拼错的 tag 触发 100 页列表是攻击自己的限流。草稿通常在最前面几页；
更深的草稿用 `release list` 或 `api` 找 id，并在 404 的 remedy 里写出来。列表只对有 push 权限的 token 返回
草稿；只读 token 看不到草稿是平台的权限事实，不是回退失败。

**也不把 `assets` 塞进 `release` 形状。** 嵌套数组需要新的字段机制，而 `asset list` 已经是资产的入口；
`docs/agent-skills/gitany-release/SKILL.md` 里“`release get` 有 `assets` 字段”的说法直接修正（§13）。

### A.2 资产读取：按 release id

`asset list/download/verify/delete/upload` 今天都通过 tag 读 release 或 assets。草稿的资产只能按 release id 读。

- **列表回退。** 新增 GitHub 的 `assets_list` 行：`GET /repos/{owner}/{repo}/releases/{release_id}/assets`，
  `.when = "release_id"`。core 的 `assets_of_release` 先按 tag 列；404 时 `resolve_release`，若选中的行
  路径含 `{release_id}`，再按 id 列；否则保留原 404。Gitee/GitLab/GitCode 没有 draft，不需要第二行。
- **上传 prepare。** GitHub 保留按 tag 的 prepare 行给已发布 release，另加一条按 `release_id` 的
  `asset_upload` 行（`.when = "release_id"`），只在草稿回退时选中。`asset_upload` 先走
  `assets_of_release`：tag 列表成功 → 已发布，`release_id` 不设，走原 prepare；tag 列表 404 → 按 A 的
  `resolve_release` 找到 id，设 `release_id`，再走 by-id 的列表与 prepare。Gitee/GitCode/GitLab 的步骤
  继续用 tag（它们没有 draft）。为此 `flow_vars` 增加 `{Op::asset_upload, "release_id"}`。**已发布的
  上传不因为草稿支持而多一次 release 读**；多出来的只有 B 的资产探测。
- **草稿内容。** `browser_download_url` 对草稿资产不是匿名可读的；`send_plain` 不带凭据。新增内部 op
  `asset_content`（不是动词）：GitHub 行是
  `GET /repos/{owner}/{repo}/releases/assets/{asset_id}` + `Accept: application/octet-stream`，
  `expect_redirect`；凭据只到 `api.github.com`，302 的 Location 由 `send_plain` 跟随。**不把 github.com
  加进 allowed_hosts**，不把 token 发到 web 主机。
- **有远端 digest 时不下载。** GitHub 的 asset 对象有 `digest`；`asset verify` 先看 manifest 与列表里的
  digest，能比就不下载。没有 digest 的草稿资产才走 `asset_content`。这也让 B 的 ensure 决策不需要下载旧
  文件；replace 的备份仍要旧字节（见 §5.3）。

### A.3 输出与错误

- `release get` 草稿返回对象，`draft: true`；`release create` ensure 返回 `action: found`；`release edit`
  按 id PATCH；`release delete` 按 id DELETE。
- 404 的 remedy 从“`release list`”扩展为“`release list`，或草稿：`gitany release get <tag>` 会回退列表；
  仍找不到时用 `release list --limit 0` 或 `gitany api` 找 id”。
- dry-run：普通计划是 `GET tags → PATCH/PUT`；草稿回退是
  `GET tags` → `GET releases?per_page=100&page=1`（`when: "the tag read is 404"`）→ 写。计划条目的
  `when`/`purpose` 是加性字段（见 §8.1）。
- 缓存：一条命令内 `resolve_release` 只解析一次；多文件 `asset upload` 复用同一次 release 解析与资产列表。

### A.4 验证

e2e replay（GitHub 假平台，形状按 issue 实测）：

1. `GET /releases/tags/v1` → 404，`GET /releases?per_page=100&page=1` → 含 `draft: true, tag_name: v1`：
   `release get v1` 200；`release edit v1 --draft false` 只发一次 PATCH 到 `/releases/{id}`；`release delete`
   同理。
2. `release create v1` 对草稿返回 `action: found`，不发 POST；`--on-exists fail` 返回 8。
3. `asset list --tag v1` 在 tag 读 404 后发 `/releases/{id}/assets`；`asset download` 走 `asset_content`
   的 authed 302 + plain hop。
4. 已发布 release：release 读只发 1 个 `GET tags`，不发列表；已发布 `asset upload` 走 tag 的 probe +
   tag 的 prepare，不选 by-id 行。
5. 草稿 `asset upload`：tag probe 404 → release 列表 → by-id assets → by-id prepare → POST。
6. 草稿在第 2 页：回退翻页找到。
7. 列表也没有：保留原 404，`remedy` 含 `release list`。
8. 回退列表 429：404 保留，`meta.degradations` 有记录；不把 404 变成 4。
9. dry-run：计划含条件列表，`when` 为 404；没有凭据。

## 5. B：资产的 ensure 与显式替换（#16）

### 5.1 语义

资产身份是 `(release, file name, content digest)`。`asset upload` 从“盲 POST”改成“先读后写”：

| 同名资产 | 远端 digest | 无 `--replace` | 有 `--replace` |
|---|---|---|---|
| 不存在 | — | `uploaded` | `uploaded` |
| 存在 | 与本地相同 | `unchanged`，零写请求 | `unchanged`，零写请求 |
| 存在 | 与本地不同 | **conflict 8**，`remedy` 指向 `--replace` | `replaced` |
| 存在 | 平台不报 digest | **conflict 8**，说明无法证明相同 | `replaced`，先备份 |

- **默认仍是不可变。** 同名不同字节不覆盖；默认与 `release create` 的 ensure 语义一致。
- **平台没有 `assets_list` 时不假装 ensure。** 它是平台文件可能缺的行；此时 `asset upload` 退化为今天的
  盲 POST，并记一条 degradation；`--replace` 也因为没有删除/列表能力而按名拒绝。
- **平台不报 digest 时不猜。** 不比 size、不比 mtime；冲突信息里给出 size 与“平台未报 digest”，让用户
  用 `asset verify` 或 `--replace` 决定。
- **`--replace` 是显式例外。** 它是一个选项，不是新动词；目录里 `asset upload` 仍是同一个动词。
- **exit 8 是语义统一。** 今天同名上传是平台 422 → 5；改成先列后判，冲突在发上传之前就是 8。这是行为
  变化，release notes 要写明。

### 5.2 digest 进入契约

- `asset` 形状加 `digest: string|null`；GitHub 行 `/digest`（`sha256:…`），Gitee/GitCode/GitLab 没有就
  `null`。比较时统一去掉 `sha256:` 前缀、小写。
- `Capabilities::asset_sha256_remote` 今天只被序列化，没有被流程使用；B 用它决定能不能不下载就 ensure。
- `asset verify` 增加一条不下载的路径：manifest 的 sha256 与列表的 digest 相同即 `match`；这是草稿
  （不可匿名下载）与 mirror 重跑的关键。没有 digest 时保持今天的下载+计算。

### 5.3 replace 的顺序与回滚

GitHub 没有原子替换；delete + upload 是唯一路径。方案：

1. `resolve_release` + 列资产（A）；
2. 同名不同字节时，若 `--replace`：
   - 若平台 `immutable_release` 或没有 `asset_delete` 行：在发请求前拒绝（unsupported，2）；
   - **备份**：下载旧资产到 `~/.gitany/tmp/` 的 0600 临时文件。已发布 release 用 `send_plain` 走
     `browser_download_url`；草稿 release 用 A 的 `asset_content`（authed + 302 + plain hop），不把 token
     发到 web 主机。若旧资产不可下载，拒绝替换，旧资产保持可达；
   - 若远端 digest 存在，校验备份的 sha256 与远端 digest 一致；
   - 重新列一次资产，确认 id/digest 没变（把 TOCTOU 窗口压到最小；仍不是原子 CAS）；
   - DELETE 旧资产 → 上传新资产 → 校验新资产（digest 或下载）；
   - 上传/校验失败：尝试把备份按同名上传回去，返回失败；恢复也失败时 `uncertain: true`，消息给出备份
     路径与核对命令；
   - 成功：删除备份。
3. `--no-backup` 是显式的、危险的覆盖：跳过备份与恢复，dry-run 里以 degradation 说明“旧字节不可恢复”。
   没有 `--replace` 时 `--no-backup` 是无意义的，命令按名拒绝。非 TTY 需要 `--yes`；TTY 需要确认。

**为什么默认备份。** issue 明确要求“失败时旧资产仍可达”。rolling pointer 通常很小；大资产的备份成本由
用户用 `--no-backup` 显式承担。备份上限沿用 `net::max_body_bytes`（256 MiB），超过时在替换前拒绝并说明。

**不可消除的窗口。** delete 与 upload 之间客户端仍可能读到 404；gitany 能做的是把窗口压到两条相邻请求，
并在失败时恢复。文档要诚实写出这一点，不承诺原子性。

### 5.4 mirror 的 `replace`

- 每个 asset 条目可写 `"replace": true`；顶层 `--replace` 作为默认，条目里的 `false` 可以覆盖。
- `MirrorStep` 加 `replace`；`run_step` 的 upload 路径把它传给 `asset_upload`。
- 汇总里的 action：`uploaded` / `replaced` / `unchanged`；verify-only 的步骤仍是 `verified`。
- 没有 `replace` 且同名不同字节：该 step 失败 8，计划继续（除非 `--fail-fast`）。
- `--dry-run` 仍逐 step 输出；每个 step 的 detail 说明是 planned，并在有 replace 时说明会备份/删除。

### 5.5 输出与 dry-run

`asset upload` 的 `upload` 形状每项加 `action`：

```json
{"file":"xim-index-latest.json","bytes":1234,"url":"…","ok":true,"action":"replaced"}
```

`action ∈ uploaded | replaced | unchanged`；`replaced` 可以带 `previous_digest`/`previous_size`（加性）。
dry-run 的 `requests` 每项加 `purpose`（`probe|backup|delete|upload|restore`）与条件 `when`：

```json
[{"method":"GET","url":"…/releases/tags/v1","purpose":"release.read"},
 {"method":"GET","url":"…/releases/1/assets","purpose":"probe"},
 {"method":"GET","url":"…/assets/9","purpose":"backup","when":"the bytes differ"},
 {"method":"DELETE","url":"…/assets/9","purpose":"delete","when":"the bytes differ"},
 {"method":"POST","url":"…/assets","purpose":"upload","when":"the bytes differ"}]
```

### 5.6 验证

- 同名同 digest：`unchanged`，假平台断言没有 DELETE/POST。
- 同名不同 digest、无 `--replace`：8，没有 DELETE/POST；消息含 `--replace`。
- `--replace`：GET probe → GET backup → DELETE → POST → verify；汇总 `replaced`。
- 上传失败：假平台让 POST 500，断言旧资产被重新 POST；恢复失败时 `uncertain` 且消息带备份路径。
- `--no-backup`：跳过 GET backup，dry-run 有 degradation。
- `immutable_release`：拒绝在请求前，exit 2。
- mirror：`"replace": true` 与 `--replace` 的优先级；verify-only 不受影响。
- 多文件：一次 release 解析、一次列表，逐文件决策。

## 6. C：PR 评审面（#15）

### 6.1 字段

`pr` 输出形状从 `discussion_fields` 里独立出来（issue 继续用原表），新增：

| 字段 | 类型 | 说明 |
|---|---|---|
| `draft` | boolean\|null | 平台说它是草稿 |
| `mergeable` | boolean\|null | 平台说能不能合；`null` = 未观测，不是“不能” |
| `merge_state` | string\|null | 归一为 `clean \| conflict \| blocked \| behind \| draft \| unstable \| unknown \| other` |
| `files_changed` | number\|null | 改动文件数 |
| `commits` | number\|null | 提交数 |

- GitHub：`/draft`、`/mergeable`、`/mergeable_state`、`/changed_files`、`/commits`；列表只有 `draft`，其余
  `null`。`mergeable` 为 null 时绝不当作 false，也不当作 true。
- GitLab：`/draft`、`/detailed_merge_status`、`/changes_count`；`mergeable` 为 null（平台没有这个 bool），
  `commits` 为 null。`merge_state` 用 `Conv::merge_state` 归一。
- Gitee/GitCode：实现前用凭据探测；没有的字段输出 null。**不猜。**
- `discussion_fields` 保持给 issue；PR 的行改用新的 `pr_fields`，避免 issue 也多出五个恒为 null 的字段。

### 6.2 `pr files`

- 目录：`pr` 加一个动词 `files <number>`，shape `file[]`，选项 `--limit/--page/--max-pages`，无 `--state`。
- 新 op `pr_files`；行：
  - GitHub：`GET /repos/{owner}/{repo}/pulls/{number}/files`，`per_page/page`，`link_next`。
  - GitLab：`GET /projects/{project}/merge_requests/{number}/changes`，`.items = "/changes"`；一页，平台
    有上限。实现时对比 `/diffs`（可分页）；默认 `/changes` 以兼容旧自建实例，文档写上限。
  - Gitee/GitCode：探测；没有就 `unsupported`/`planned` 带理由。
- 形状 `file`：`path`（string）、`previous_path`（string|null）、`status`
  （`added|modified|removed|renamed|copied|changed|other`）、`additions/deletions/changes`
  （number|null）。GitHub 的 `previous_filename` → `previous_path`；`patch` 不进输出（二进制/大文件本来
  就没有，且会把文档撑大）。
- GitLab 的 `status` 由 `new_file/deleted_file/renamed_file` 三个布尔读；加 `Conv::change_status`，输入
  是 change 对象本身。`additions/deletions/changes` 没有就 null。

### 6.3 `pr reviews`

- 目录：`pr` 加 `reviews <number>`，shape `review[]`，同一组分页选项。
- 新 op `pr_reviews`；行：
  - GitHub：`GET /repos/{owner}/{repo}/pulls/{number}/reviews`，`link_next`。
  - GitLab：实测 `/reviews` 404；approvals 是另一端点。声明 `unsupported`，理由写“GitLab 没有 review
    state；approvals 走 `api .../approvals`”，不在 gitany 里把 approvals 伪装成 reviews。
  - Gitee/GitCode：探测；没有就 `unsupported`/`planned`。
- 形状 `review`：`user`（string|null）、`state`（`approved|changes_requested|commented|pending|dismissed|other`）、
  `submitted_at`（RFC3339|null）、`body`（string|null）。加 `Conv::review_state`，大小写不敏感。
- 与 `pr comments` 的分工写进 skill：comments 是讨论线程，reviews 是 review 状态。

### 6.4 mergeability 守卫

今天 `pr merge` 只在 `--expect-head` 时读一次；其余直接 PUT。改为一个 `Flow::pr_merge`（过程逻辑，进
core），顺序：

1. 读 `pr_get`：拿到 `state`、`draft`、`head_sha`、`mergeable`、`merge_state`；
2. 已 merged/closed → 8（“已经合了/已关闭”），不轮询；
3. `draft: true` → 8（“草稿 PR 不能合；先在平台标记 ready for review”）。GitHub 的 API 是
   `POST /pulls/{n}/ready_for_review`，GitLab 对应“mark as ready”；gitany 目前没有这个动词，remedy 给出
   `api` 的路由，不复用 release 的 `--draft`（那是 release 的草稿，不是 PR 的）；
4. `--expect-head`：head 不是给定的 → 8，什么都不合；
5. `merge_state`（平台没报 `merge_state` 但有 `mergeable` 时看 `mergeable`；两者都没有时跳过守卫）：
   - `clean` → 继续；
   - `conflict`/`blocked`/`behind`/`draft` → 8，remedy 说清是哪种；
   - `unstable`/`has_hooks`/`other` → 继续（平台自己会判，失败由平台答）；
   - 没有 `merge_state` 时：`mergeable: false` → 8；`true` → 继续；`null` → 按下一行处理；
   - `unknown`/null：平台**报了** mergeability 但还没算好 → 若 `--wait-mergeable S` 给了就每 2 s 重读，
     到 S 秒仍未定则 8；没给就 8，remedy 指向 `--wait-mergeable`；
   - 平台**没有**这个字段（Gitee/GitCode 等）→ 跳过守卫，直接合，由平台裁决。
6. 发 `pr_merge`。

`--wait-mergeable <seconds>` 是 `pr merge` 的新选项，默认 0（一次读，不等待）。它改变的是读的次数，不是
请求体；dry-run 里只计划一次 GET 和条件 PUT，不睡眠。`--expect-head` 与守卫共用同一次读，不重复请求。
平台不报 mergeability 时，显式给了 `--wait-mergeable` 仍按名拒绝——它不会改变任何行为，不能静默无效。

### 6.5 验证

- e2e replay：GitHub 的 `pr get` 返回 19 个键（14 + 5），`null` 字段按键存在；`pr list` 的 merge 字段为
  null；`pr files` 分页、`pr reviews` 形状。
- `pr merge`：draft → 8；mergeable false/`dirty` → 8，零 PUT；`unknown` 默认 → 8；`--wait-mergeable 4`
  时假平台第一次 unknown、第二次 clean → 一次 PUT；平台没有 mergeable 字段 → 直接 PUT。
- 输出 schema：`gitany schema pr.files` / `pr.reviews` 有形状；`--fields path,status` 可用；人读列默认
  仍短，`draft` 可加到 `pr_columns`。
- skill：`gitany-pr` 写 `pr files`、`pr reviews`、`pr get → commit checks`、merge 守卫；`gitany-run` 指向
  `run list --sha`。

## 7. D：代理传输（#14）

### 7.1 语义

- 读 **`HTTPS_PROXY`**（大小写两种拼写）、**`ALL_PROXY`**、**`NO_PROXY`**；配置里 `[http] proxy` 与
  `[http] no_proxy` 是更低优先级的来源。优先级按全局规则：env > config；没有 CLI flag。
- **不加 `--proxy`**：代理 URL 可能带 `user:password`，那会出现在 `ps` 的 argv 里，违反“token 类凭据不上
  argv”的同一条理由。配置文件的 0600 是它的保管方式。
- 支持的代理 scheme：`http`、`https`（到代理本身用 TLS）、`socks5`、`socks5h`。`socks://` 按
  `socks5h://` 读（远程 DNS，和本机 `ALL_PROXY` 的写法兼容）；其它 scheme 在发请求前拒绝，绝不静默直连。
- `NO_PROXY`：`*`、精确 host、域后缀（`example.com`/`.example.com`）、可选 `:port`；逗号分隔，忽略空白，
  大小写不敏感。CIDR 不在第一版（文档写明；需要时再加）。
- 代理 URL 解析失败（端口不是数字、scheme 不认识、host 为空）→ `config`/usage 错误，发请求前拒绝。**失败
  不回落直连**，否则一个写错的代理变量会悄悄改变流量路径。

### 7.2 传输与安全

- `TinyTransport` 的 `HttpClientConfig.proxy` 设成规范化后的代理 URL；客户端缓存 key 从
  `(redirect slot, ca_file)` 变成 `(redirect slot, ca_file, proxy)`。
- 凭据只到目标 host：HTTP CONNECT 隧道里 TLS 是端到端的；HTTPS 代理时 TLS 到代理、目标 TLS 在隧道里。
  代理看不到 `Authorization`。代理 URL 的 userinfo 只给 tinyhttps 做 `Proxy-Authorization`，不进任何输出。
- 日志/`-v`/错误只打印 `scheme://host:port`，不打印 userinfo；`sanitize` 不因代理路径新增例外。
- tinyhttps 的内部重定向在一个 client 内完成，**重定向目标不再按 `NO_PROXY` 重新选路**。本机的
  `github.com → release-assets.githubusercontent.com` 两个 host 都不在 no_proxy，所以 #14 修复；这个限制
  写进 architecture §8.2，后续要按 hop 选路时再改（不在本方案）。
- `GITANY_TLS_VERIFY=0` 仍作用于目标与代理；私有 CA 同理。

### 7.3 错误信息

- status 0 时，如果代理生效：remedy 区分“经代理 host:port 无法到达目标”与“直连不可达”；不打印代理
  userinfo。
- 407：`auth`/`remote` 类，remedy 说“代理要求认证，检查 `HTTPS_PROXY` 的 userinfo 或配置”；不把代理密码
  写进 message。
- 代理配置读不出/解析失败：exit 2，指向 `[http] proxy`/`HTTPS_PROXY`。

### 7.4 测试隔离

`tests/e2e/cli.cpp` 的 `clean_env()` 必须清除 `HTTPS_PROXY`/`https_proxy`/`HTTP_PROXY`/`http_proxy`/
`ALL_PROXY`/`all_proxy`/`NO_PROXY`/`no_proxy`，需要代理的 case 显式设置。这是 #6 的同一条教训：测试不能
读开发者或 CI 的环境。

### 7.5 验证

- unit：`NO_PROXY` 匹配（精确、后缀、端口、`*`、空白、大小写）；`proxy_for` 的 HTTPS_PROXY > ALL_PROXY >
  config；`socks://` 映射；坏代理 URL 拒绝。
- e2e：本地 CONNECT 代理 + 假平台，设置 `HTTPS_PROXY` 后 `release list` 成功，目标仍收到 token header；
  `NO_PROXY` 时绕过；代理 407 的错误不含密码；`clean_env` 清代理后不经过代理。
- 手工：本机 `gitany asset download ...` 从失败变为成功（#14 的原始命令）。
- CI：七条腿不依赖外部代理；代理 case 只连本地。

## 8. 横切：契约、平台数据与探针

### 8.1 输出契约

全部是加性字段，`schema` 仍是 `gitany.v1`：

- `pr`：+5 字段；`file`、`review` 两个新资源。
- `asset`：`digest`。
- `upload`：每项 `action`（+ `previous_*` 可选）。
- dry-run `requests`：每项 `purpose`、`when`（可选）。
- `meta.degradations`：代理/回退的说明；`meta` 结构不变。

人类输出读同一张字段表；`pr_columns` 可加 `draft`，但 `mergeable`/`merge_state` 默认不进窄表，`--fields`
可选。schema 的 `platforms` 列表对 `pr files`/`pr reviews` 按支持声明生成。

目录变化：`pr` 加 `files`、`reviews` 两个动词；`pr merge` 加 `--wait-mergeable`；`asset upload` 加
`--replace`、`--no-backup` 两个 flag（`--no-backup` 只在 `--replace` 时合法）。其余动词面不变。

`file`、`review` 的字段表进 `output.cppm` 的 `tables`/`resources`，那是形状的数据；`core` 不为这两个
动词加分支（它们仍是 `Flow::op` 的行执行），符合“一个动词不改 core/output”的边界。`pr` 的额外字段同理
只是表。

### 8.2 平台数据与支持

新增 op 的位：

| op | 位 | 说明 |
|---|---|---|
| `pr_files` | 62 | `pr files` |
| `pr_reviews` | 63 | `pr reviews` |
| `asset_content` | 64 | 草稿资产的 authed 内容读取（内部 op，不是动词） |

`ops_all` 从 62 变 65；四个内置平台每个都要有行或 `SupportDecl`，单测继续断言“无未声明”。平台文件的
`docs/platforms.md` 同步列出这三个 op（`asset_content` 只对支持它的平台有意义）。`pr files`/`pr reviews`
在 Gitee/GitCode 上先探测，再决定 `unsupported` 还是 `planned`；理由必须写平台的事实，不写“暂不支持”。

### 8.3 探针清单（实现前，不做写操作）

| 要确认 | 平台 | 探针 |
|---|---|---|
| 草稿按 tag 404、列表可见 | GitHub | 已由 issue 实测；实现时用假平台复刻 |
| 草稿资产按 id 列表/内容 | GitHub | 用一个测试草稿 release 读 `releases/{id}/assets` 与 `assets/{id}` + `Accept: octet-stream` |
| `digest` 字段 | GitHub | 已实测 `sha256:…`；Gitee/GitCode/GitLab 用公开资产读列表 |
| `pr get` 的 draft/mergeable/merge_state/changed_files/commits | GitHub/GitLab | GitHub 已读 1812：`draft:false, mergeable:null, mergeable_state:"unknown", changed_files:2, commits:2`；GitLab 匿名读 1 号 MR |
| `pr files` 形状 | GitLab | 已读 `/changes` 的 `changes[]`（old_path/new_path/new_file/deleted_file/renamed_file/diff） |
| `pr reviews` | GitHub/GitLab/Gitee/GitCode | GitHub 文档；GitLab `/reviews` 404 已实测；Gitee/GitCode 带凭据探 |
| `pr files` on Gitee/GitCode | 两家 | 公开仓库的 PR 端点；没有就记 `unsupported` |

**不做的探针。** 不为了探测 merge 去真的 merge，不为了探测 replace 去覆盖别人的资产；用测试仓库/假平台。

## 9. F：根 help、`self` 与 agent skill

这一项不属于 issue 列表，但它改的是命令树的形状：`--help`、裸运行、根 skill 索引、补全、`gitany schema`
都读它。它也第一次把问题从 gitany 抬到生态：哪些机制应当进 cmdline（§10），哪些留在应用（本节）。

### 9.1 根 help 的目标

两组、没有第二级、组内字母序；`auth` 作为高频入口进 `SUBCOMMANDS`。`config`、`schema`、`platforms` 也放进
SUBCOMMANDS，因为它们是设置与 agent 契约的高频入口；`alias`、`completion`、`history`、`version` 收进
`self`。`SELF MANAGEMENT` 只剩一行 `self`，不再列八个命令。

```text
gitany 2026.12.3.3

A static, multi-platform CLI for GitHub, GitLab, Gitee and GitCode.

USAGE:
    gitany [OPTIONS]

OPTIONS:
    ...（不变）

SUBCOMMANDS:
    api          an authenticated request to the platform's API
    asset        the files of a release
    auth         accounts and their tokens
    branch       branches
    commit       commits and their checks
    config       settings and defaults
    issue        issues
    label        labels
    milestone    milestones
    mirror       run a release plan across platforms
    platforms    the platforms gitany knows
    pr           pull requests (GitLab calls them merge requests)
    release      releases and their notes
    repo         repositories
    run          CI runs and their jobs
    schema       the command tree and shapes as data
    search       the platform's search
    tag          tags
    workflow     CI definitions and triggers
SELF MANAGEMENT:
    self         the commands that manage gitany itself

EXAMPLES:
    ...（不变）

LEARN MORE:
    gitany <command> --help               a command's verbs and their options
    gitany <command> --agent-skill-doc    a command's skill for agents
    gitany self --help                    the commands that manage gitany itself
    gitany schema                         the command tree as data
```

- **两组**：`SUBCOMMANDS` 是对平台做事的命令；`SELF MANAGEMENT` 是 gitany 自己的入口，只有 `self`。
- **没有第二级**：根下不再有 START HERE / COMMON COMMANDS / PLATFORMS AND AGENTS / OTHER COMMANDS。
- **组内字母序**：`api` 第一；`auth`、`config`、`platforms`、`schema` 是按“高频”提升的四个例外。
- **`self` 是唯一的自管理入口**：`gitany self --help` 再列它的八个子命令（一层，无分组）。

如果根列表还嫌长，`platforms`、`schema` 可以下一步降到 `self` 下；它们今天在根上是因为 agent 契约和诊断
文档大量使用，且旧拼写会一直以隐藏别名可用。这一点列为开放问题（§17）。

### 9.2 `self` 子命令

`gitany self <command>` 与 `gitany <command>` 是同一个实现的两条路径；旧拼写不删，作为**隐藏别名**保留
（解析与运行不变，help/补全/schema 的树里不列出）。这样脚本与 agent 不会因为整理 help 而断。

```text
$ gitany self --help
SUBCOMMANDS:
    alias        names that expand to gitany arguments
    auth         accounts and their tokens
    completion   the shell completion script
    config       settings and defaults
    history      what gitany did
    platforms    the platforms gitany knows
    schema       the command tree and shapes as data
    version      the version
```

| 路径 | 今天 | 之后 |
|---|---|---|
| `gitany auth …` | 可见 | 仍可见；`gitany self auth …` 同义 |
| `gitany config …` | 可见 | 仍可见；`gitany self config …` 同义 |
| `gitany schema …` | 可见 | 仍可见；`gitany self schema …` 同义 |
| `gitany platforms …` | 可见 | 仍可见；`gitany self platforms …` 同义 |
| `gitany history …` | 可见 | **隐藏别名**；`gitany self history …` 是规范路径 |
| `gitany alias …` | 可见 | 隐藏别名；`gitany self alias …` |
| `gitany completion …` | 可见（cmdline 自动生成） | 隐藏别名；`gitany self completion …` |
| `gitany version` | 可见 | 隐藏别名；`gitany self version`；`--version` 不变 |

实现要点：

- 用**共享构造函数**建两条路径：`add_auth(parent, hidden)`、`add_config(...)`、`add_schema(...)` 等，
  不复制 action 逻辑，也不让两份 help 文案漂移。`App` 可复制，但共享构造函数更清楚。
- `self` 本身是一个一级命令，group 为 `SELF MANAGEMENT`，描述一句话；它没有 action group，`gitany self`
  裸跑由 cmdline 的“需要子命令”消息列出八个孩子。
- `completion`：把根上的自动生成关掉（`CompletionOptions.command = ""`，entry 保留），建一个真实的
  `completion` 命令，action 调 `App::completions(shell)`；根上隐藏，`self` 下可见。否则 cmdline 自动生成的
  那一行不受 `root_commands` 管，也无法归到 `self`。
- `schema`：`schema_root` 仍是根 App 的全局快照；`self schema` 和根 `schema` 都读它，树里包含 `self`，
  不包含隐藏别名。
- `version`：`--version` 由 cmdline 处理；`self version` 与隐藏的 `gitany version` 都保留。
- 旧拼写的隐藏别名必须继续通过 `--agent-skill-doc`、`--help`、`--dry-run` 的既有语义；它们是“不列出的
  正规命令”，不是废弃报错。

### 9.3 数据、计数与测试

根命令与 `self` 孩子是两张表，不合成一张“23 行”的表：

- `schema::root_commands`：20 行 `{name, group, doc}`。
  - `SUBCOMMANDS`（19）：api · asset · auth · branch · commit · config · issue · label · milestone · mirror ·
    platforms · pr · release · repo · run · schema · search · tag · workflow
  - `SELF MANAGEMENT`（1）：self
- `schema::self_commands`：8 行 `{name, doc}`：alias · auth · completion · config · history · platforms ·
  schema · version。
- `catalog` 的名词仍是 15 个；根工具命令是 auth/config/platforms/schema/self 五个；`self` 孩子 8 个
  （其中 auth/config/platforms/schema 与根重叠）。
- 唯一路径：15 个名词 + 8 个 self 孩子 + self = **24**；根可见 **20**；`self` 可见 **8**；
  隐藏根别名 **4**（alias/completion/history/version）。
- 技能表：根 + 24 个唯一路径 = **25** 份；根索引列 20 个可见命令，`self` 技能索引列 8 个孩子。
  sheet 的 key 仍是**叶命令名**（`auth.md`、`self.md`）；`self.auth` 是解析路径，不是新目录，不新增
  `gitany-self-auth` 这类复制。
- 测试要改：`tests/unit/skills.cpp` 的 23→20/8/24/25 计数、`order.front() == "api"`、两组断言；
  `tests/e2e/cli.cpp:178` 的两组标题、`:195` 的裸运行、`gitany self` 与旧别名各一条；根索引的行序。
- `gitany schema` 的人类尾行按 `root_commands` 两组打印；JSON 树含 `self`，不含隐藏别名。
- `docs/release-notes/2026.12.3.3.md` 的“四组”是历史，不改；新 release notes 写“根两组、`self`、旧别名”。

### 9.4 每个命令一句话

根与 `self` 的每一条 `doc` 最长 56 字符；不放 usage、选项、`[ ]`、`< >`、`--`、换行或第二个句子。
细节留在 `gitany <command> --help`、`gitany schema <noun.verb>` 和 skill。

根（20）：

| 命令 | 一句话 |
|---|---|
| `api` | an authenticated request to the platform's API |
| `asset` | the files of a release |
| `auth` | accounts and their tokens |
| `branch` | branches |
| `commit` | commits and their checks |
| `config` | settings and defaults |
| `issue` | issues |
| `label` | labels |
| `milestone` | milestones |
| `mirror` | run a release plan across platforms |
| `platforms` | the platforms gitany knows |
| `pr` | pull requests (GitLab calls them merge requests) |
| `release` | releases and their notes |
| `repo` | repositories |
| `run` | CI runs and their jobs |
| `schema` | the command tree and shapes as data |
| `search` | the platform's search |
| `tag` | tags |
| `workflow` | CI definitions and triggers |
| `self` | the commands that manage gitany itself |

`self` 孩子（8）：

| 命令 | 一句话 |
|---|---|
| `alias` | names that expand to gitany arguments |
| `auth` | accounts and their tokens |
| `completion` | the shell completion script |
| `config` | settings and defaults |
| `history` | what gitany did |
| `platforms` | the platforms gitany knows |
| `schema` | the command tree and shapes as data |
| `version` | the version |

- `api` 当前的长句（`<endpoint> [-X …] …`）从根列表移走；`api --help` 与 skill 保留细节。
- 顶层 `gitany` 描述收成一句：`A static, multi-platform CLI for GitHub, GitLab, Gitee and GitCode.`；
  输出格式/skill 指针移到 `LEARN MORE`。
- 守卫：单测遍历 `root_commands` 与 `self_commands`，断言 `doc` 非空、无换行、≤ 56 字符、不含
  `[ ] < > --`。`Verb.doc` 不变（它是 `gitany <noun> --help` 的一行）。

### 9.5 `--agent-skill-doc` 的路径

`--agent-skill-doc` 仍是“解析后、动作前”的原始 markdown；范围从“根 + 一级命令”变成“根 + 根可见命令 +
`self` + `self` 孩子”。路径映射由应用提供，cmdline 只负责时序（§10）：

| 输入路径 | 应答 |
|---|---|
| `root` | 根 skill 正文 + 根索引（20 行） |
| `self` | `self` skill 正文 + `self` 索引（8 行） |
| `self.auth` / `auth` | `auth` skill |
| `self.config` / `config` | `config` skill |
| `self.schema` / `schema` | `schema` skill |
| `self.history` / `history`（隐藏别名） | `history` skill |
| `self.alias` / `alias` | `alias` skill |
| `self.completion` / `completion` | `completion` skill |
| `self.version` / `version` | `version` skill |
| 更深路径（`self.auth.add`、`pr.create`） | 其一级/`self` 一级的 skill |

- 根索引只列根可见的 20 个；`self` 索引列 8 个孩子；两者都是渐进披露，不在根索引里重复 8 行。
- 隐藏别名不在索引里，但仍应答 `--agent-skill-doc`；这是兼容性，不是可发现性。
- `--help` 优先于 `--agent-skill-doc`；两者都在账号、配置、网络之前。没有 skill 时退出 2，消息指出
  哪个命令缺 sheet。
- 守卫：每个根可见命令、每个 `self` 孩子、每个隐藏别名都有 sheet；每个 sheet 都有路径可答；旧别名与新
  路径答同一份正文。

### 9.6 验证

- e2e：`gitany --help` 两个标题；`SUBCOMMANDS` 有 `auth`、`config`、`schema`、`platforms`，`SELF MANAGEMENT`
  只有 `self`；旧四标题消失；`gitany` 裸运行同序；`gitany self --help` 八个孩子；`gitany self` 裸跑列八个；
  `gitany history` 与 `gitany self history` 都成功且 help 不列 `history`；`gitany --help` 不列 `history`。
- e2e：`gitany --agent-skill-doc` 的根索引 20 行；`gitany self --agent-skill-doc` 的索引 8 行；
  `gitany self auth --agent-skill-doc` 与 `gitany auth --agent-skill-doc` 字节相同；`gitany history --agent-skill-doc`
  仍答 history。
- e2e：`gitany self completion bash` 与旧的 `gitany completion bash` 都输出脚本；`gitany self schema` 的树含
  `self`、不含隐藏别名。
- 单测：两张表的组/序/描述守卫；sheet 覆盖；根/`self` 索引行序；`self` 孩子与根重叠的四项只实现一次
  （代码走共享构造函数，测试断言两条路径的输出相同）。
- 文档：根 skill 的索引由构建期生成；新增 `gitany-self` sheet；把 `history`/`alias`/`completion`/`version`
  的文档路径改成 `gitany self <cmd>`；旧拼写只作为兼容别名提一句。

### 9.7 与生态的分界

本节只定应用侧：命令树、`self`、描述、路径映射、skill 内容。通用的 flag 时序、help 分组/一层渲染、
Agent Skills 的约定 helper 归 cmdline（§10）；skill 的扫描/校验/嵌入归 cmdline 的内置构建 helper（§11）；
版本与发布归 mcpp-index（§12）。应用不把这三层重新实现一遍，库也不替应用决定命令树。

## 10. G：cmdline 的通用能力（可选开启）

现在的 `--agent-skill-doc` 是 gitany 在每个 action 里手写：

```cpp
if (skill_doc(inv, "auth", p)) return;
```

二十多个命令各写一次，新增命令忘写就静默没有 skill；`--help`/`--version` 却由 cmdline 在动作前统一回答。
这不是应用的业务逻辑，是**解析后、动作前**的通用时序，应该进 cmdline。帮助布局也一样：`groups_as_sections`
是纯渲染，跨应用可复用。

### 10.1 分成三层，不混在一起

| 层 | 归属 | 内容 |
|---|---|---|
| 通用时序 | cmdline core | 任意“动作前应答 flag”的 hook；`--help`/`--version` 已有的路径 |
| 通用渲染 | cmdline core | `HelpOptions.groups_as_sections`、字母序、组顺序、尾注 |
| Agent Skills 约定 | cmdline 可选模块 | flag 名、原始 markdown、根索引、缺 sheet 的退出码 |
| 内容与路径 | 应用 | 命令树、描述、skill 正文、`self` 路径映射 |
| 构建期嵌入 | cmdline `mcpp/cmdline/` 的 `mcpplibs.mplugin.cmdline` | 扫描、校验、LF，生成 C++ module（`<app>.skills`）里的表；默认路径/布局一键 |

“启发式帮助”再拆一次：

| 通用（cmdline） | 应用（gitany） |
|---|---|
| 组/节的层级（`groups_as_sections`）、组顺序、组内字母序 | 分几组、哪条命令归哪组 |
| `--help` / `--agent-skill-doc` / 自定义 flag 的优先级与时序 | flag 名字、帮助文案、skill 正文 |
| `EXAMPLES` / `LEARN MORE` 的落点（尾注） | 示例命令、下一步建议、每命令一句话的文本 |
| `snapshot` 让应用遍历命令树做检查 | 长度/语言/覆盖守卫的具体阈值 |

cmdline 不替应用写文案，也不替应用做“每命令一句话”的裁剪；它保证**布局与时序**。`snapshot` 已经能把命令树
交给应用，应用的守卫据此检查描述长度、sheet 覆盖和顺序。

### 10.2 通用 pre-action flag hook

```cpp
// 0.1.0 的提案；名字可改，语义不变。
using FlagAnswer = std::function<std::optional<int>(std::string_view path, const ParsedArgs&)>;

App& answer_flag(std::string_view name, std::string_view help, FlagAnswer answer);
std::optional<int> answer_flags(const ParsedArgs& parsed) const; // 显式的解析后步骤
```

- 注册的是一个**全局 flag**；解析在任意层都认；`path` 是点分的命令路径（`self.auth.add`、`pr.create`），
  `ParsedArgs` 记下它（或由 `subcommand_matches` 可推导）。
- 解析成功、`--help` 未触发、action 未运行之前调用；返回 `std::optional<int>`：有值即该 flag 已被回答，
  进程以该退出码结束；`nullopt` 表示不处理，继续正常 action（一个 flag 可以被多个 handler 看，先答者赢）。
- **两阶段**：`parse` → `answer_flags(parsed)` → 建 Context/账号 → `run(parsed)`。这样 `--agent-skill-doc`
  才真的在账号、网络之前；如果应用先建 Context 再 `run(argc, argv)`，`run` 仍会调用一次，但已经晚了。
  gitany 改成两阶段，`completion --agent-skill-doc` 现在那段“parse 之前特判”可以删掉。
- **但“在 config 之前”还要多一步**：gitany 的 `build_app(inv, ctx)` 把动作和 Context 绑在一起，先建
  Context 才 build。要兑现 config 之前，得把“建树”和“绑动作”拆开：`build_tree()`（无 Context）→ `parse`
  → `answer_flags` → 建 Context → `bind_actions(ctx)` → `run(parsed)`。这是应用的重构；如果不想付，就把
  承诺收窄成“在账号选择/网络之前，config 已读”，并改 design §10.2 与 skill 文案。本文主张先做两阶段，
  把 config 的承诺单独作为 F 的第二步；不在同一个 PR 里硬塞。
- `--help` 优先于任何自定义 flag；`--version` 仍由 cmdline 自己处理；`--help` 本身是否也提前到 Context 之前，
  是 cmdline 的下一步，不在本设计里承诺。
- flag 出现在 OPTIONS 里，help 文案由应用给；它不读文件、不发网络、不碰账号。
- 这个 hook 不绑定 Agent Skills：应用可以拿它做 `--print-manpage`、`--schema`、`--agent-skill-doc`。

### 10.3 可选的 Agent Skills helper

```cpp
// mcpplibs.cmdline.agent_skills，0.1.0 的可选模块；不装就没有这个 flag。
struct SkillDocOptions {
    std::string flag = "agent-skill-doc";
    std::string help = "print the command's skill for agents";
    std::function<std::optional<std::string_view>(std::string_view path)> find;
    std::function<std::string(std::string_view path)> index;     // 该路径正文末尾追加；空 = 不追加
};
void install(App& app, SkillDocOptions options);
```

- `find(path)` 返回 skill 的**正文**（frontmatter 之后，与今天 `agent_skills::body` 一致）；helper 只写
  stdout、返回 0；没有就 stderr + 2。frontmatter 不进输出，helper 不解析它。
- 正文末尾按路径追加 `index(path)`（返回值，helper 负责拼接）；应用决定哪些路径有索引、索引长什么样
  （gitany 的根 20 行、`self` 8 行）。
- helper **不读文件、不解析 frontmatter、不嵌入**；它只认“路径 → 正文”的函数。`install_default` 读构建期生成的表；`install_runtime` 是开发期回退，直接读标准布局，发布不推荐。
- `--help` 优先；`--agent-skill-doc` 在账号/网络之前；“config 之前”是 F 的第二步（§10.2），不是 helper 能单独保证的。
- 作为可选模块/feature：不调用 `install` 的 CLI 没有这个 flag，也没有额外依赖；调用者只多一个模块。
- 为什么放 cmdline：它共享 `App`/`ParsedArgs`/路径，薄；为什么不做进 core：Agent Skills 是外部约定，
  核心解析器不应当知道 markdown 格式。

### 10.4 构建期能不能“控制 cmdline”？

要区分三件事：

| 诉求 | 机制 | 结论 |
|---|---|---|
| 可选代码是否编入（agent-skills helper） | cmdline 的包 feature / 独立模块，mcpp 解析 | 可以；不用宏，不靠 build 插件 |
| skills 这种数据文件的扫描、校验、嵌入 | cmdline `mcpp/cmdline/` 的 build plugin，`build.mcpp` 调用 | 可以；这是构建期数据生成，runtime 包 reexport |
| 用构建期生成整棵命令树/动作/help | 代码生成器 + DSL | 不做；丢类型安全、动作与调试，收益不抵成本 |

所以：**cmdline 的运行时可选能力用 feature；构建期数据用 cmdline `mcpp/cmdline/` 的 build plugin（runtime 包 reexport，`build.mcpp` 引入），不放进 mcpp-plugins，也不让构建插件决定解析器。构建期生成的是 C++ module（`<app>.skills`），不是头文件：开发者只 import module，不碰 include 路径。** `build.mcpp` 是 mcpp 的构建插件面；它适合调用
helper 生成 `sheets` 头，不适合决定“cmdline 里要不要有某个类”。

### 10.5 兼容与版本

- 0.0.7 的 API 不变：`HelpOptions` 新字段有默认值；`answer_flag` 是新增；不调用就没有行为变化。
- `groups_as_sections = false` 保持 0.0.7 的两级 behavior；gitany 设 true。
- 可选 helper 是新模块，独立 feature；不装不影响 `--help`/解析/补全。
- 目标是 **cmdline 0.1.0**：additive，不改已有语义；0.1.0 的 release notes 写清 hook、布局、helper。
- cmdline 自己的测试：flag 的时序（在 action 前、在 help 后）、路径、缺 doc、根索引、隐藏命令、
  `groups_as_sections` 不打印双标题、补全候选不受影响、0.0.7 行为的不变量。
- **真实消费者**：gitany 就是真实消费者，examples 只是 API smoke——不再把“第二个 CLI”作为门槛。helper 仍是
  可选 feature：其他应用不装就没有方向，不会被这一层绑架；gitany 的用法和测试就是第一份真实证据。

## 11. H：cmdline 内置的构建 helper：默认 + 自定义

结论先说：**不放到 mcpp-plugins**。skills 的构建期处理与 `--agent-skill-doc` 的运行时是一件事的两端，
放在 cmdline 同一个仓库/版本里，默认路径与标准布局才能“一个函数开启”。口语上叫“构建插件”；在 mcpp 的术语里它不是 rule/dist 成员（不编译翻译单元、不声明设备扩展），而是
`build.mcpp` 引入的 **host module / 构建期 helper**：`mcpp/cmdline/` 的包 `mcpplibs.mplugin.cmdline`，
只 imports `mcpp`（构建程序 API）。它**自己写 `sheet[]` 头**，不依赖 `mcpp.plugins` 的 `tools-embed`；
`mcpp-plugins` 完全不动，`tools-embed` 仍留给别的数据。

### 11.1 默认路径与标准布局

```text
docs/<app>-skills/
  <app>/SKILL.md                 # 根；frontmatter name = <app>
  <app>-<command>/SKILL.md       # frontmatter name = <app>-<command>
  <app>-self-<command>/SKILL.md  # 可选：嵌套命令独立 sheet；frontmatter name = <app>-self-<command>
```

- gitany 就是 `docs/gitany-skills/gitany/SKILL.md`、`gitany-auth/SKILL.md`、`gitany-pr/SKILL.md`、
  `gitany-self/SKILL.md`；**目录名仍是 skill 的 name**，现有格式守卫不变。
- 迁移成本低：把 `docs/agent-skills/gitany*` 整体移到 `docs/gitany-skills/`，目录名不变；相对链接的
  深度都是 `docs/<root>/<skill>` 三层，`../../../` 不用改。
- key 的推导：`<app>` → `root`；`<app>-<command>` → `<command>`；`<app>-self-<command>` →
  `self.<command>`。`self` 的孩子仍复用叶命令 sheet（`auth`），不复制 `gitany-self-auth` 目录。
- 默认路径由 app 名推导，app 名从 manifest 读；读不到时 `options.app` 必填，不猜。
- **默认的根 skill 优先 `docs/<app>-skills/<app>/SKILL.md`**，也就是标准布局里的内层 `gitany/SKILL.md`；
  只有这个标准目录不存在时，才回退到 **`build.mcpp` 同目录的 `AGENTS.md`**。
  - `AGENTS.md` 是单文件回退：只作为根 skill，没有子命令 sheet；`--agent-skill-doc` 的根正文就是它，索引为空；
  - 标准目录存在但缺 `<app>/SKILL.md` 是错误，不静默回退到 `AGENTS.md`；
  - 两者都没有：`embed_default()` 失败并说明“建标准布局或提供 AGENTS.md”，不生成空表；
  - `options.fallback_agents = false` 可关闭回退；默认 true。
- 注意：这里的 `gitany/SKILL.md` 指 `docs/gitany-skills/gitany/SKILL.md` 的内层，不是仓库根的 `gitany/`。
  若你要的是仓库根目录，`options.root = "."` 即可（Tier 1），不改变默认。
- **一步到位**：gitany 的 F 一次性把 `docs/agent-skills` 迁到 `docs/gitany-skills`，同一 PR 改完
  `build.mcpp`、测试、architecture、AGENTS、README 与 skill 正文里的路径；不保留旧路径、不做双读、不用
  `options.root` 过渡。

### 11.2 一键默认

`build.mcpp`：

```cpp
import mcpplibs.mplugin.cmdline;

int main() {
    return mcpplibs::mplugin::cmdline::embed_default() ? 0 : 1;
}
```

运行期：

```cpp
import mcpplibs.cmdline.agent_skills;
// 生成的 gitany::skills::sheets 表已由 build.mcpp 编入
cmdline::agent_skills::install_default(app, gitany::skills::sheets,
    {.root_commands = schema::root_command_names(),   // 20 行，根索引的顺序
     .self_commands = schema::self_command_names()});  // 可选；不给就由 gitany-self 的正文自带索引
```

- `embed_default()`：app 名从 manifest、root `docs/<app>-skills`、标准布局；标准根不存在时回退到
  `AGENTS.md`（根-only）；扫描、校验、LF 归一、
  按内容比较、确定性排序，生成 `sheet[]` 表（key、data、size），注册 `rerun_if_changed`；输出在
  `target/` 下，不进仓库。
- 生成物是一个 **C++ module**（默认 `<app>.skills`，`export namespace <app>::skills`）：行是
  `{key, data, size}`，`install_default` 用模板按这三个字段读。build plugin 用 `mcpp::source` 把生成的
  `.cppm` 加入构建，不写头文件、不碰 include 路径。
- `install_default()`（推荐，表在二进制里）：注册 `--agent-skill-doc`；按路径找 exact key，找不到就逐段退回（`self.auth.add` →
  `self.auth` → `auth`，`pr.create` → `pr`）；根的正文末尾按
  `root_commands` 生成一行一命令索引；`self` 的索引用 `self_commands`（不给就写在 `gitany-self` 的正文里）。
  **它不扫描、不猜哪些 sheet 是 self 孩子**：根/self 的可见集合是应用的命令表，由应用传进来；
  索引只列存在的 sheet，缺的留给构建期的回退 warning，不在运行期报错。简单 CLI 不传 `root_commands` 时按所有
  无点的 key 生成根索引；不传 `self_commands` 时 self 索引由正文自带。
- 两个函数都不需要应用写 staging、CRLF、排序、rerun 表；默认 tier 的 `build.mcpp` 只有三行，运行期只多
  一个生成的 module import 和表参数。
- **运行期读取是可选回退，不是默认。** `install_runtime(app, options)` 在 install 时从
  `docs/<app>-skills` 读同一布局，适合开发与自带文档的程序；发布二进制不推荐（二进制与 skill 可能版本不一致）。
  默认路径是构建期 module，`--agent-skill-doc` 不读文件、不查环境。

### 11.3 自定义：路径、布局、key、索引

```cpp
mcpplibs::mplugin::cmdline::options o;
o.root            = "docs/skills";
o.app             = "gitany";
o.standard_layout = false;            // 目录名与 key 不再按默认约定
o.max_lines       = 120;
o.key             = [](std::string_view rel) { /* rel -> "self.auth" */ };
return mcpplibs::mplugin::cmdline::embed(o) ? 0 : 1;
```

```cpp
mcpplibs::cmdline::agent_skills::options a;
a.flag  = "agent-skill-doc";
a.help  = "print the command's skill for agents";
a.find  = [](std::string_view path) -> std::optional<std::string_view> { /* ... */ };
a.index = [](std::string_view path) -> std::string { /* ... */ };
cmdline::agent_skills::install(app, a);
```

### 11.4 默认 + 自定义分级

| Tier | 构建 | 运行 | 适用 |
|---|---|---|---|
| 0 默认 | `embed_default()` | `install_default(app, sheets, root/self lists)` | 新 CLI，默认路径/布局 |
| 1 自定义路径 | `embed({.root, .app})` | `install_default`（布局/key 仍标准，仍传 root/self lists） | 文档目录不同、目录名仍按约定 |
| 2 自定义布局/key/索引 | `embed({.standard_layout=false, .key, .max_lines, .out_dir, …})` | `install(custom find/index)` | 目录名不按约定、嵌套、别名、不同索引格式 |
| 3 不用 skills | 无 | 无 | 不装 helper，不加 flag |

分级的原则：**能默认的就默认，默认不遮挡自定义**。Tier 0 不要求应用知道 key 规则；Tier 2 只替换函数，
不重新实现扫描/校验/LF/嵌入。简洁的边界：默认只找两处（标准目录、`build.mcpp` 同目录的 `AGENTS.md`），
不按框架/语言猜路径、不引入 manifest 配置文件；需要更多候选才用 `options`。

### 11.5 打包：runtime 包 reexport 一个 `mcpp/cmdline/` 构建插件包

参考 [mcpplibs/slint-m](https://github.com/mcpplibs/slint-m) 的真实做法：runtime 包与 build plugin 是**同一个
仓库里的两个包**，build plugin 在 `rules/`，runtime 包用 `[build-dependencies]` 的 `path` + `reexport` 把它
交给消费者的 build 程序。消费者只依赖 runtime 包，`build.mcpp` 直接 import 插件模块。

照搬的部分：

- 包 id / 模块 / 命名空间同一个名字：`<owner>.mplugin.<name>`，这里是 `mcpplibs.mplugin.cmdline`；
- `mcpp/cmdline/` 的独立 `mcpp.toml`、独立源文件；runtime 包不 imports `mcpp`；
- runtime 的 `[build-dependencies]` 用 `path = "mcpp/cmdline"`、`host-module = true`、`reexport = true`；
- 消费者只加 runtime 依赖，build.mcpp 的 import 通过 reexport 到达。

不照搬的部分：slint-m 的 rule 驱动 `slint-compiler`、按 SDK 版本发版；cmdline 的 plugin 只读仓库里的
markdown、写 `sheet[]` 头，没有外部工具与 SDK 版本。slint-m 的注释也说明了“为什么放本仓库而不是
mcpp-plugins”：mcpp-plugins 放不绑定某个库版本的通用规则；这个 plugin 与 cmdline 的 `--agent-skill-doc`
同版本，所以放在 cmdline 的 `mcpp/cmdline/`。

```text
cmdline/
  mcpp.toml                    # 包 mcpplibs.cmdline（runtime）
  src/*.cppm
  mcpp/
    cmdline/
      mcpp.toml                # 包 mcpplibs.mplugin.cmdline（build plugin）
      src/skills.cppm          # module mcpplibs.mplugin.cmdline
```

runtime 的 `mcpp.toml`：

```toml
[build-dependencies]
mcpplibs.mplugin.cmdline = { path = "mcpp/cmdline", host-module = true, reexport = true }
```

build plugin 的 `mcpp/cmdline/mcpp.toml`：

```toml
[package]
namespace = "mcpplibs.mplugin"
name      = "cmdline"
version   = "0.1.0"
standard  = "c++23"

[targets.cmdline]
kind = "lib"

[build]
sources = ["src/skills.cppm"]
```

- 插件只 imports `mcpp`（build 程序 API），自己写 `sheet[]` 头；不依赖 `mcpp.plugins`/`tools-embed`。
- 消费者的依赖边只有 runtime：
  ```toml
  [dependencies]
  cmdline = { version = "0.1.0", features = ["agent-skills"] }
  ```
  `build.mcpp` 的 `import mcpplibs.mplugin.cmdline;` 通过 runtime 的 reexport 到达，不需要再加一条
  `[build-dependencies]`。这与 slint-m 的 `mcpplibs.mwrap.slint` reexport `mcpplibs.mplugin.slint` 是同一形状。
- runtime 的 `agent-skills` 仍是可选 feature；build plugin 不需要 feature，它是独立包。没有“同一个包既做
  runtime 又做 build”的双边假设，也没有 `build-skills` feature。
- `mcpp-index` 发布 runtime 包（归档里带 `mcpp/cmdline/`）；如果别的项目想单独用插件，再给
  `mcpplibs.mplugin.cmdline` 一个独立条目，不是本设计的必需项。
- `mcpp-plugins` 不新增 skills 工具，`tools-embed` 保持原样。
- **构建系统**：cmdline 只支持 mcpp；xmake 相关文件/文档/配置随 0.1.0 删除，README 重写为最简；详见 §11.7。

### 11.6 校验、嵌入、跨平台与迁移

- 校验：frontmatter `name` 与目录名一致、`description` 存在、≤ `max_lines`、无 CR、key 唯一、正文非空。
  `AGENTS.md` 回退没有 frontmatter、没有 100 行限制，只有根 key，正文非空。
- 跨平台：文件 IO 用 `std::filesystem::path`，key 用 `.generic_string()`（`/` 分隔，写进表/匹配），不把宿主
  分隔符带进 key；目录遍历后按 key 排序，不依赖文件系统顺序；LF 归一、去 UTF-8 BOM；拒绝指向 root 之外的
  符号链接；app 名/命令名只接受 `[A-Za-z0-9._-]`，不允许 `/`、`\`、`..`；Windows 的盘符/长路径不进入 key。
- 大小写：key 比较区分大小写；Windows 上由文件系统保证不能出现仅大小写不同的两个目录，不作额外折叠。
- 归一：CRLF → LF；按内容比较，不重写未变化的文件。
- 生成：`sheet[]` 表在 `<app>.skills` module 里，确定性排序；`rerun_if_changed_glob` + 每个输入；
  生成的 `.cppm` 在 `target/`，`mcpp pack` 不额外收集。
  `AGENTS.md` 回退时表里只有 `root` 一行，并在 build 输出一条 warning（不是静默降级）。
- 迁移（一步到位）：`docs/agent-skills/*` → `docs/gitany-skills/*`；`docs/agent-skills/README.md`、
  `build.mcpp`、`tests/unit/skills.cpp`、`.agents/docs/architecture.md`、`AGENTS.md`、README、skill 正文里的
  路径同一 PR 一起改；相对链接深度不变，不保留旧目录。
- 测试：`mcpp/cmdline/` 的 fixture 项目（自己的 `mcpp.toml` + `build.mcpp`），覆盖默认/自定义
  路径、AGENTS 回退、标准目录缺根、CRLF、缺 frontmatter、超长、重复 key、空正文、`self` key；确定性；未变化
  不重写；生成的是 `.cppm` module，不产生 `.h`；`mcpp pack` 后二进制仍答 skill；回退时构建期有
  一条明确的 warning。fixture 在 Linux/macOS/Windows 三条腿跑。
- 不做：生成命令树/动作/选项；控制解析器；运行时读文件；网络下载；把 skill 正文变成非 C++ 字符串常量的数据。

### 11.7 仓库清理：删 xmake，README 最简

这条属于 cmdline 仓库，不是 gitany；与 0.1.0 同发，单独一个 PR。

**删除：**

- `xmake.lua`、`examples/xmake.lua`、`tests/xmake.lua`。
- README 里的“使用 xmake”与“集成到构建工具 → xmake”两节。
- `.gitignore` 的 `.xmake` 条目。
- 任何只在 xmake 下成立的示例/测试说明；CI 当前已经用 `mcpp build`/`mcpp test`，没有 xmake 步骤，删完保持
  一条 mcpp 腿。

**保留：**

- `mcpp.toml`（库目标、模块源）、`examples/*.cpp`（作为代码示例；需要时用一个 mcpp 示例目标编译，或只作为
  README 的片段）、`tests/*.cpp`（`mcpp test`）。
- `.xlings.json` 与 CI 的 xlings 安装步骤：它们不是 xmake，只是把 mcpp 装到 runner 上的引导；如果以后要
  去掉 xlings，另开一个“用官方 mcpp 安装方式”的 PR，不混在本次清理里。

**README 最简结构（英文默认 + 中文）：**

- `README.md` 是默认英文，`README.zh.md` 是中文翻译；两份顶部互相链接（cmdline 仓库内）。
- 内容收成：一句话定位、特性（子命令/全局选项/类型安全/补全/分组 help/Agent Skills 可选）、要求
  （C++23 modules + mcpp）、`mcpp build` / `mcpp test`、一个 20 行以内示例、`docs/api.md`/`examples`/LICENSE
  链接。
- 不再解释 xmake、xlings 工作流、跨构建系统兼容；只写 mcpp 这一条路；中文版只是翻译，不增加另一套内容。
- **文档默认英文**：`docs/api.md` 改英文（中文可保留为 `docs/api.zh.md` 可选）；示例注释、CLI 消息、代码注释
  尽量英文，避免中英混排。README 是唯一强制双语的入口，其余英文优先。
- 版本：**0.1.0（已定）**。删 xmake 是构建集成的不兼容变化，不是库 API 变化；release notes 写明
  “mcpp only”。
- 验证：clean checkout 上 `mcpp build`、`mcpp test`、一个 examples 编译（若保留 mcpp 示例目标）；README
  的代码块能编译。

## 12. I：归属、分级、版本与发布

**三条原则。**

1. **默认是约定，不是策略。** 默认路径/布局/索引让新 CLI 一个函数就能开启；每一项都能用 `options` 覆盖，
   不把应用钉死在库的目录结构上。
2. **构建期只产数据。** `mcpplibs.mplugin.cmdline` 扫描/校验/生成一个 C++ module（不是头文件），不生成命令树、动作或选项；解析器仍是 C++，
   类型安全与调试信息不被构建期代码生成破坏。
3. **运行时库不依赖构建系统。** `cmdline` 的 runtime 模块不 imports `mcpp`；build plugin 在 `mcpp/cmdline/` 的独立包，
   由 runtime 包 reexport，`host-module`。cmdline 只支持 mcpp；xmake 文件/文档/配置删除。

### 12.1 谁拥有什么

三句话：

| 层 | 管什么 | 不管什么 |
|---|---|---|
| cmdline runtime | flag 时序、help 布局、可选 `agent-skills` helper | 命令树、文案、skill 内容 |
| cmdline build helper | 默认路径/布局、扫描/校验/LF/嵌入、`options` 覆盖 | 运行时行为、解析器、命令树 |
| gitany | 命令树、每命令一句话、内容、`self` 路径映射 | 通用时序/渲染/扫描 |

| 关注点 | 归属 | 理由 |
|---|---|---|
| 命令树、动作、选项、类型校验 | gitany | 编译期类型安全；生成树丢动作/IDE/调试 |
| 子命令分组、一层布局、字母序、尾注 | cmdline runtime core | 纯渲染，跨应用 |
| `--help`/`--version` 之外的自定义“动作前应答” | cmdline runtime core | 通用时序，不绑定 Agent Skills |
| Agent Skills 的 flag 名、正文、根索引约定 | cmdline `agent-skills` 可选模块 | 与 `App`/`ParsedArgs` 同栈，薄 |
| skill 的扫描、校验、LF、嵌入 | cmdline `mcpp/cmdline/` 的 `mcpplibs.mplugin.cmdline` | runtime 包 reexport；版本成对；默认路径/布局一键；产物是 module 不是头文件 |
| 默认路径与标准布局 | cmdline build helper | 约定由库给，应用可 `options` 覆盖 |
| skill 正文、命令分组、每命令一句话 | gitany | 产品内容 |
| 通用 `tools-embed` | mcpp-plugins（不改） | 仍是其他数据嵌入的工具；本 helper 不用它 |
| 版本、feature、lock | mcpp-index + 各 manifest | 生态发布的事实源 |

### 12.2 版本与发布顺序

| 仓库 | 今天 | 目标 | 变化 |
|---|---|---|---|
| cmdline | 0.0.7 | **0.1.0** | runtime：`answer_flag`/`answer_flags`、`groups_as_sections`、`agent-skills` feature；build plugin：`mcpp/cmdline/` 的 `mcpplibs.mplugin.cmdline`；**删 xmake、README 最简** |
| mcpp-plugins | 0.11.1 | **不改** | 只用现有的 `tools-embed`；不新增 skills 工具 |
| gitany | 2026.12.3.3 | **2026.12.3.4**（或落地日新号） | 消费 cmdline；`self`/help；A–D；skills 迁移到 `docs/gitany-skills` |
| mcpp-index | — | cmdline 0.1.0 的 runtime 包（归档含 `mcpp/cmdline/`）；可选单独 plugin 条目 | 消费者只依赖 runtime，reexport 到 build |
| mcpp | — | 不改 | build.mcpp 与 feature 解析已够 |

```text
cmdline runtime ───────────────> gitany binary
cmdline mcpp/cmdline/plugin ──> build.mcpp ──> generated C++ module ──> gitany binary
mcpp-index ──> cmdline 0.1.0 features ──> gitany mcpp.toml + mcpp.lock
```

- **顺序**：cmdline 0.1.0 先发（runtime + build features 同一版）；gitany 升依赖、迁 skill 路径、落 `self`/help；
  issue 修复 A–D 不依赖 cmdline，可先发。
- **回退**：cmdline 延迟时，gitany 保留手写 `skill_doc` 与现有 `build.mcpp`；但 `docs/gitany-skills` 的
  迁移与 F 同 PR 一次完成，不做旧路径的双读/过渡。不 fork、不把 helper 挪回 mcpp-plugins。
- **兼容**：cmdline 0.0.7 的 API 不变；gitany 旧命令拼写仍是隐藏别名；旧 skill 路径可作自定义 root。
- **CI**：cmdline 的 runtime/build 两套测试；gitany 七条腿与 lock；跨仓库集成用已发布版本，不用路径依赖。
- **安全/可复现**：skills 是静态文档，构建期读仓库文件，无网络/无 token；生成的 `.cppm` 确定性、LF 归一；
  `mcpp pack` 不额外收集。

## 13. 文档与 skill 的连带修正

分析中发现三处与实现不一致，必须随对应 PR 修掉：

1. **mirror 的 plan 示例用错键。** `docs/agent-skills/gitany-mirror/SKILL.md` 和
   `.agents/skills/gitany-mirror-workflow/SKILL.md` 写 `"owner/repo": "acme/my-tool"`，而 `parse_plan` 读的是
   `"org"` 和 `"repo"`（`src/core.cppm:1389` 起）。实测这个示例直接报
   `plan entry lacks backend/org/repo/tag/file`。改成 `"org": "acme", "repo": "my-tool"`。
2. **release skill 说 `release get` 有 `assets` 字段。** 当前 `release` 形状只有 `id/tag/name/draft/
   prerelease/created_at/published_at/url/body`（`src/output.cppm:91`），没有 `assets`。改成
   “`release get` 读 release；资产用 `asset list --tag`”。
3. **mirror skill 说 dry-run 列出每个请求。** 当前 `mirror --dry-run` 列的是每个 step（`planned`），不是
   逐请求。改成“每个 step 与它的账号；单个 step 的请求在 `asset upload --dry-run` 里看”。

4. **`self` 的文档**：新增 `docs/agent-skills/gitany-self/SKILL.md`（八个孩子的索引）；`docs/agent-skills/README.md`
   的 skill 表加一行；根 skill 的生成索引从 23 行变 20 行，`self` 索引 8 行；`history`/`alias`/`completion`/
   `version` 的规范路径改成 `gitany self <cmd>`，旧拼写只作为兼容别名提一句。`docs/agent-skills/gitany-release/
   SKILL.md` 的发布流程在 A 落地后才是真的；在 A 落地前不要把“`release edit --draft false`”作为可用步骤写进
   新的 skill 示例，或者标注为 #13 修复后可用。`AGENTS.md` 与 architecture §10 的“一级命令”表述要改成
   “根可见命令 + `self` 孩子”，否则守卫的适用范围会和命令树不一致。
5. **跨仓库文档**：cmdline 的 README 重写为最简（英文默认 + `README.zh.md`，mcpp only，删 xmake/跨构建系统段），`docs/` 英文优先，设计文档写
   `answer_flag`、`groups_as_sections`、`agent-skills` 与 `mcpplibs.mplugin.cmdline`（默认路径/布局/一键 + options）；
   mcpp-plugins 的 tools README 只保留 `tools-embed` 的说明；gitany 的 architecture §10 跟着改；mcpp-index
   的条目写 feature。文档都指向本文的层级与“什么放哪里”。

**守卫。** architecture §10.3 的三条守卫保留；建议补三条：

- skill 里的 plan JSON 用 `parse_plan` 的单测跑一遍，避免“示例语法对、键名错”；这是把 example 也当测试输入。
- `--agent-skill-doc` 是原样正文，不走信封；用 `sanitize` 的凭据形状扫描 skill 正文（构建期或单测），命中就
  失败。它不能靠运行期净化兜底，因为正文必须与仓库逐字节一致。
- `self` 的覆盖：根可见命令、`self` 孩子、隐藏别名各有 sheet；`self auth` 与 `auth` 的
  `--agent-skill-doc` 字节相同。

## 14. 实施顺序、验证与风险

### 14.1 PR 拆分

一条 concern 一个 PR；跨仓库的依赖按 §12 的顺序。gitany 的每个 PR 更新 architecture 对应小节、skill、
docs（英中同改）、测试；cmdline 的 PR 更新它自己的设计文档与 README。

| 顺序 | 仓库 | PR | 解决 | 依赖 | 备注 |
|---|---|---|---|---|---|
| 1 | cmdline | repo cleanup: remove xmake, minimal README | 构建系统 | 无 | 删 `xmake.lua`/examples/tests 的 xmake 文件、README 两节；mcpp only；0.1.0 |
| 2 | cmdline | generic flag hook + help sections + optional agent_skills | G | 无 | 发 0.1.0；cmdline 自己的测试；mcpp-index 条目 |
| 3 | cmdline | `mcpp/cmdline/` build plugin (`mcpplibs.mplugin.cmdline`) | H | 无 | 同 0.1.0；默认路径/布局 + options；fixture 测试；mcpp-index 条目 |
| 4 | gitany | transport: proxy | #14 / D | 无 | 最小，可单独发；先补 e2e 的代理变量隔离 |
| 5 | gitany | release: draft resolution | #13 / A | 无 | core 的 `resolve_release` + GitHub 行 |
| 6 | gitany | asset: ensure/replace | #16 / B | 5 | digest 与 rollback |
| 7 | gitany | pr: review surface | #15 / C | 无 | fields + files/reviews + merge guard |
| 8 | gitany | self + root help | F | 2、3 | `self`、根两组、每命令一句话、`docs/gitany-skills` 一步迁移 |
| 9 | gitany | docs/skills truth | E | 4–8 | 示例、措辞、守卫；可拆成两个小 PR |

版本号在落地日按 `YYYY.M.D.N` 规则定；若与 2026.12.3 同日，下一版是 `2026.12.3.4`，否则是新日期的
`.1`。release PR 与最后一个功能 PR 分开，release notes 写行为变化（同名上传 5→8、`--replace` 需
`--yes`、代理、根 help 两组、`self` 与隐藏别名；cmdline 0.1.0 “mcpp only”）。

### 14.2 验收矩阵

| 工作 | 单测 | e2e | 手工 |
|---|---|---|---|
| A | `resolve_release` 的分页/404/降级 | 草稿 get/edit/delete/create/assets/upload；已发布只 1 GET；dry-run 条件 | 用一个真实草稿发布一次 |
| B | digest 归一、决策表 | unchanged/conflict/replace/rollback/immutable/mirror | 在本机测试 release 上 replace 一个小文件 |
| C | 字段映射、`Conv::merge_state/review_state/change_status` | pr get 19 键、files 分页、reviews 形状、merge 守卫/轮询 | 对一个 PR 跑 `pr get`/`pr files`/`pr merge --dry-run` |
| D | NO_PROXY/proxy_for/坏 URL | 本地 CONNECT 代理、407、no_proxy、clean_env | #14 的原始下载命令 |
| E | plan 示例解析 | 链接/命令守卫 | 文档 review |
| F | 两张命令表的组/序/description 长度；sheet 覆盖 | 根两组、`self` 八个孩子、旧别名、隐藏不列、skill 路径 | `gitany --help`、`gitany self --help`、`gitany self history` |
| G | flag 时序/路径/缺 doc/根索引/`groups_as_sections` | cmdline 自己的 e2e；gitany 升依赖后 `--agent-skill-doc` | 一个不装 helper 的最小 CLI |
| H | fixture：CRLF/BOM/缺 frontmatter/超长/重复 key/符号链接/排序 | cmdline 的 build 测试（Linux/macOS/Windows）；gitany 的 build | 用旧 `build.mcpp` 与新 `embed_default()` 比字节 |
| I | — | mcpp-index 条目/feature；gitany 的 lock | 三条腿的 lock 不变 |

CI 七条腿、`mcpp build`、`mcpp test`、skills 守卫、docs 链接、lock 不变；代理 case 不连外网；cmdline 的
runtime/build 测试在 Linux/macOS/Windows 三条腿跑。

### 14.3 风险与取舍

| 风险/取舍 | 处理 |
|---|---|
| 回退列表增加请求与限流 | 只在 404；最多 10 页；已发布路径零增加；回退失败只记 degradation |
| 草稿内容要凭据 | 只走 `api.github.com` 的 asset 路由；302 后 plain；不把 token 发到 web host |
| replace 的备份成本 | 显式 `--replace`；`--no-backup` 才跳过；上限 256 MiB；失败恢复 |
| replace 不是原子 | 文档诚实说明窗口；重新列一次做 best-effort CAS；不承诺原子 |
| 默认上传行为变化 5→8 | release notes 写明；这是把“平台错误”变成“gitany 语义” |
| merge 守卫增加一次 GET | 只在 merge；`--expect-head` 复用；默认不睡眠 |
| 代理重定向不重新选路 | 文档限制；本方案不扩到按 hop 选路 |
| Gitee/GitCode 未实测 | 先探针；没有就 unsupported/planned；不猜字段 |
| 输出加字段 | 加性，`gitany.v1`；`null` 不省略；schema 测试 |
| cmdline 被 Agent Skills 耦合 | 通用 hook 在 core，Agent Skills 只做可选 helper；不装就没有 flag |
| `self` 的两条路径漂移 | 共享构造函数；测试断言 `self auth` 与 `auth` 的输出相同 |
| 隐藏别名变成永久债 | 先保留；加一条“何时可以删”的开放问题，不静默变成第二套命令 |
| 根 help 计数/技能守卫错位 | root 20 / self 8 / 唯一 24 / sheets 25 写进单测；新增命令必须同时改两张表 |
| 跨仓库版本耦合 | §12 的顺序 + 回退：gitany 可以晚一代消费，不 fork |
| 构建 helper 越界 | `mcpplibs.mplugin.cmdline` 只生成数据；不生成命令树/动作 |
| 跨平台路径/换行/BOM/符号链接 | `std::filesystem` + `generic_string()` key；LF、去 BOM、拒绝 root 外链接；三条腿 fixture |
| 通用能力只有示例 | gitany 是真实消费者，examples 是 smoke；helper 可选，不强迫其他应用 |
| 每命令一句话限制表达 | 56 字符守卫；细节留在 `--help`/`schema`/skill，不靠根 help |

### 14.4 需要 review 的开放问题

1. `asset upload` 的默认是否立刻改成“同名同 digest = unchanged、不同 = 8”，还是先只加 `--replace`，下一版再改默认？
   本文主张一次改到位，否则 mirror 的“ensure”仍然是假的。
2. replace 默认备份是否接受小文件/大文件不同策略？本文主张统一默认备份，`--no-backup` 显式承担；
   256 MiB 上限是否合适？
3. `pr merge --wait-mergeable` 默认 0 是否够用？还是默认 10 s 更贴近评审循环？本文主张 0（不替用户等），
   把等待写成显式选择。
4. GitLab 的 `pr files` 用 `/changes`（兼容旧实例、一页）还是 `/diffs`（可分页、较新版本）？本文主张
   `/changes`，把上限写进文档。
5. 代理只读 env/config，不加 `--proxy`；企业 CI 是否还需要一个 `GITANY_PROXY` 的显式变量？
6. 草稿 release 的扫描上限 10 页（1000 条）是否够？是否需要 `--release-scan-pages`？
7. `asset_content` 作为内部 op 是否值得，还是先只支持“有 digest 的草稿 verify”，把无 digest 的草稿下载
   留给 `api`？本文主张加，因为 Release 流程的 verify 需要它。
8. 根 help 的两组名是否就用 `SUBCOMMANDS` / `SELF MANAGEMENT`？本文用这两个；若改成 `SELF-MANAGED`，
   只是两张表的一处字符串与 e2e 断言。
9. `auth`/`config`/`platforms`/`schema` 的提升是否合适？本文把它们放 SUBCOMMANDS，把 `alias`/`completion`/
   `history`/`version` 收进 `self`；如果根仍然太长，`platforms`/`schema` 可以下一步下沉。
10. `self` 用真实子命令 + 隐藏别名，还是只做 help 分组？本文主张真实子命令：用户要求“统一放到 `self`”，
    且隐藏别名保住脚本；代价是两棵子树用共享构造函数。
11. cmdline 的 Agent Skills helper 放 `cmdline` 的可选 feature，还是独立 `mcpplibs.agentskills` 包？本文主张
    先放 cmdline 可选模块（共享 `App`/`ParsedArgs`，薄）；如果第二个生态要用，再拆包。
12. cmdline 目标版本是 0.1.0 还是 0.0.8？本文主张 0.1.0：新增 hook/可选模块，0.0.8 会让人以为是补丁。
13. skill 的构建期 key 用叶命令名还是路径？本文主张**叶命令名**（`auth.md`、`self.md`），`self.auth` 由
    resolver 映射；不复制 `gitany-self-auth` 目录。只有未来嵌套命令要独立 sheet 时才引入 relative path key。
14. 隐藏别名何时可以删？本文主张先不删；等一个 release 周期后统计 `history` 等旧拼写的调用，再决定是否
    加弃用提示。
15. build-time feature 与 runtime opt-in 的边界：本文主张 hook 常驻、Agent Skills helper 可选；不把
    “是否编入”做成 build 插件。
16. slint-m 的 `rules/` + reexport 形状已在真实项目成立；cmdline 只需把
    `mcpplibs.mplugin.cmdline = { path="mcpp/cmdline", host-module=true, reexport=true }` 放进 runtime manifest，
    并用一个最小项目回归“只依赖 runtime、build.mcpp 能 import 插件”。
17. 你说的 `gitany/SKILL.md` 是 `docs/gitany-skills/gitany/SKILL.md` 的内层，还是仓库根的 `gitany/SKILL.md`？
    本文按内层（默认 `docs/<app>-skills`）设计；仓库根只需 `options.root = "."`，不改变默认。


## 15. 附录

### 15.1 关键源码位置（基线 9137e93）

| 主题 | 位置 |
|---|---|
| 目录/动词 | `src/schema.cppm`（`asset_verbs`、`pr_verbs`、`release_verbs`、`Flow`） |
| release 读取 | `src/core.cppm:647`（`read_release`）、`:788`（`release_get`）、`:803`（`fetch_release`） |
| 资产 URL/上传/下载 | `src/core.cppm:1146`（`asset_url`）、`:1035`（`asset_upload`）、`:1200`（`asset_download`） |
| mirror | `src/core.cppm:1370`（`MirrorStep`）、`:1443`（`run_step`） |
| GitHub 行 | `src/backends/github.cppm:337`（release get）、`:340`（assets list）、`:357`（upload）、`:363`（pr get） |
| PR 字段 | `src/backends/github.cppm:112`（`discussion_fields`） |
| 输出形状 | `src/output.cppm:91`（release）、`:104`（asset）、`:112`（discussion/pr/issue） |
| 根 help | `src/schema.cppm:310`（当前 `command_groups`，目标 `root_commands` + `self_commands`）、`src/cli.cppm:2539`（`help_options`）、`:2932`（裸运行）、`:1985`（`gitany schema` 尾行）、`src/agent-skills.cppm:75`（根索引） |
| skill 嵌入 | `build.mcpp`（目标 cmdline `mcpp/cmdline/` 的 `embed_default`/`embed`，生成 `.cppm` module）、`src/agent-skills.cppm`（import 生成 module） |
| 根 help 的测试 | `tests/e2e/cli.cpp:178`（当前四个标题，目标两个）、`:195`（裸运行）、`tests/unit/skills.cpp:102`（当前 23/order/groups，目标 20/8/24/25） |
| cmdline（另一仓库） | `src/cmdline.cppm`（`HelpOptions`、`listed`、`snapshot`）、目标 `src/agent_skills.cppm` 可选模块 |
| cmdline build（另一仓库） | 目标 `mcpp/cmdline/src/skills.cppm`；只用 `mcpp` 的 build API，写 `.cppm` module，不写 header |
| 传输 | `src/net.cppm`（`TinyTransport`、`send_plain`、`classify`） |
| 测试 | `tests/e2e/replay.cpp`（假平台）、`tests/e2e/cli.cpp:43`（`clean_env`） |

### 15.2 期望的 `pr get` JSON（示意）

```json
{
  "id": "5598984130", "number": "1812", "title": "…", "state": "merged",
  "user": "FarnaHerry", "head": "feat/…", "base": "main",
  "head_sha": "41273be…", "merged": true,
  "draft": false, "mergeable": null, "merge_state": "unknown",
  "files_changed": 2, "commits": 2,
  "labels": ["add-xpkg"], "url": "…", "created_at": "…", "updated_at": "…", "body": "…"
}
```

### 15.3 期望的 replace 计划（示意）

```json
[{"method":"GET","url":"…/releases/tags/latest","purpose":"release.read"},
 {"method":"GET","url":"…/releases/1/assets","purpose":"probe"},
 {"method":"GET","url":"…/releases/assets/9","purpose":"backup","when":"the bytes differ"},
 {"method":"DELETE","url":"…/releases/assets/9","purpose":"delete","when":"the bytes differ"},
 {"method":"POST","url":"…/releases/1/assets?name=xim-index-latest.json","purpose":"upload","when":"the bytes differ"}]
```

## 16. 与现有补充方案的关系

`.agents/docs/2026-12-03-gitany-supplementary-optimization-plan.md` 记录的是 2026-12-03 上午那次任务的
收尾（命令顺序、cmdline 0.0.7、skill 指针、令牌提示等），状态是随实现更新。本文不重复那些已落地项，处理
issue 复盘、四项应用层设计（A–D）、F 的 `self`/help，以及 G/H/I 的生态层。两者可以并行；A/E 落地时，如果
补充方案里“release 的草稿发布”或“mirror 示例”有对应条目，把它改成指向本文的验证结果。

**与补充方案 §1、§2 的关系**：§1 的四组被本文 §9 取代；§2 的 cmdline 0.0.7 是历史，本文的 G 目标为
cmdline 0.1.0（0.0.7 的分组行为保留为 `groups_as_sections = false` 的默认）。F 落地时把 §1 的 status 改成
“由本文 §9 取代”，不要保留两份当前方案。

## 17. 多角度自我 review

初稿是“gitany 的 issue 清单 + 根 help 两组”。从生态、架构、兼容、UX、安全、测试六个角度重读后，发现
十四个结构性问题；下表是问题、角度与已经做的修改。没有改的，留在 §14.4。

| # | 角度 | 初稿的问题 | 已做的修改 | 仍待确认 |
|---|---|---|---|---|
| 1 | 架构分层 | F 把应用命令树、cmdline 布局、构建期嵌入、根 help 文案混在一节 | 拆成 §9 应用 / §10 cmdline runtime / §11 cmdline build / §12 发布；开头加“什么放哪里” | 分层是否过细 |
| 2 | 通用性 | `--agent-skill-doc` 被当作 gitany 的二十多次手工调用，像是应用逻辑 | cmdline 加通用 `answer_flag`；Agent Skills 只做可选 helper；应用只提供 resolver | helper 放 cmdline 还是独立包 |
| 3 | 构建期边界 | 只问“能不能用 mcpp 构建插件控制 cmdline”，没有区分 feature 与 build tool | §10.4 明确：feature 选代码、插件生成数据、不生成命令树 | 是否需要 build-time 校验 |
| 4 | 命令面 | 初稿为了两层，把 `auth` 放进 SELF MANAGEMENT；用户指出它常用 | `auth`/`config`/`platforms`/`schema` 进 SUBCOMMANDS；`self` 只留一行；`alias`/`completion`/`history`/`version` 进 `self` | 提升的四个是否过多 |
| 5 | 兼容性 | 把旧命令搬进 `self` 会让脚本/agent 断 | 旧拼写保留为隐藏别名；解析/运行不变，help/补全/schema 不列；`--agent-skill-doc` 双向映射 | 隐藏别名何时删 |
| 6 | 计数/守卫 | 旧测试按 23 个一级命令、四组写死 | root 20 / self 8 / 唯一 24 / sheets 25；两张表；根/ self 索引分开；测试改 | 数字是否还漏了 completion |
| 7 | 构建期 skills | 初稿只描述 gitany 的 `build.mcpp`，后来又把 helper 放到 mcpp-plugins | 改为 cmdline `mcpp/cmdline/` 的 `mcpplibs.mplugin.cmdline`，runtime 包 reexport；mcpp-plugins 不改 | 最小项目回归 reexport |
| 8 | 发布 | 只说 cmdline 0.0.8，没写 mcpp-index/回退与双依赖边 | §12 版本表、顺序、feature、回退；§14.1 跨仓库 PR | 版本号与时间 |
| 9 | 时序 | 声称 skill 在配置/账号之前，但 gitany 先建 Context 再 `run`，且 `build_app` 需要 Context | §10.2 改成 `parse` → `answer_flags` → Context → `run(parsed)`；把“config 之前”拆成第二步（`build_tree`/`bind_actions`） | 是否值得为 config 拆树 |
| 10 | UX | 根 19 个 SUBCOMMANDS 仍长；隐藏别名降低可发现性 | `self` 一行、组内字母序；旧拼写兼容但不列；开放问题留使用数据 | 是否下沉 platforms/schema |
| 11 | 安全 | 构建期读文档、嵌入头、隐藏别名是否引入新面 | 静态文档、无网络/无 token；生成的 module 确定性；隐藏别名不改变凭据边界 | 无 |
| 12 | 测试/发布 | 跨仓库测试、lock、回退是否说清 | §12 顺序/回退；§14.2 矩阵；fixture/CI；旧 API 不变量 | gitany 是真实消费者 |
| 13 | 构建系统 | cmdline 仍保留 xmake 文档/配置，与“只支持 mcpp”含糊 | §11.7：删 xmake 文件/README 两节/`.xmake`；README 最简；CI 只 mcpp | xmake 用户的迁移声明 |
| 14 | 目录/回退 | `rules/` 不够直观；没有 skills 的项目怎么起步？ | 插件放 `mcpp/cmdline`；默认标准目录优先，缺失时用 build.mcpp 同目录 `AGENTS.md` 根-only；docs 英文优先 | AGENTS.md 的语义/长度 |

### 17.1 逐项展开

**架构。** 初稿的 §9 同时是“根 help 目标、cmdline 改动、self、skill 路径”，读者无法判断哪一条该在哪个仓库
改。现在 §9 只定应用，§10 定运行时库，§11 定构建 helper，§12 定发布；三层之间用“什么放哪里”表和“非目标”隔开。

**通用性。** `--agent-skill-doc` 的**时序**是通用的：解析后、动作前、`--help` 之后、账号/网络之前。它和
`--help`/`--version` 是同一类东西。把它做成 cmdline 的 `answer_flag`，应用不再在每个 action 里重复
`if (skill_doc(...)) return;`；Agent Skills 的正文/索引/退出码仍由可选 helper 决定。这样 cmdline 核心
不需要知道 markdown。时序还有一个坑：gitany 现在先建 Context（读 config/accounts）再 `run`，所以“在配置
之前”的承诺并不成立；设计改成两阶段 `parse` → `answer_flags` → Context → `run(parsed)`，并把 completion 的
parse 前特判删掉。但 gitany 的 `build_app(inv, ctx)` 又要求先有 Context；所以“config 之前”比“账号之前”
多一次拆树（`build_tree` → `bind_actions`），本文把它列为 F 的第二步，不和第一刀混在一起。

**构建期。** `build.mcpp` 是 mcpp 的官方构建插件面，能做的是“跑程序、生成 module、声明依赖”；它不能决定
`App` 里有没有某个方法。可选代码用 package feature；可选数据用 cmdline `mcpp/cmdline/` 的 build plugin：默认路径/布局
`embed_default()` 一键，`embed(options)` 自定义。把命令树/动作生成出来会丢类型安全、动作闭包和调试信息，
收益不抵成本，列为非目标。

**构建系统。** cmdline 只保留 mcpp：删 `xmake.lua`、examples/tests 的 xmake 文件、README 的两节 xmake 与
`.gitignore` 的 `.xmake`；`.xlings.json`/CI 的 xlings 只是装 mcpp 的引导，不是 xmake，保留。README 重写为
最简（一句话、要求、`mcpp build`/`mcpp test`、一个示例、链接），不再解释跨构建系统。删 xmake 是构建集成的
不兼容变化，release notes 写明；库 API 不变。

**命令面。** `auth` 是高频入口；同时 `config`/`platforms`/`schema` 是设置与 agent 契约的高频
入口，所以放在 SUBCOMMANDS。`self` 收纳八个自管理命令；`alias`/`completion`/`history`/`version` 只在
`self` 下可见，旧拼写隐藏。这不是“删命令”，是“整理可发现性”；脚本不受影响。

**兼容。** 隐藏别名不是废弃报错：`gitany history`、`gitany schema`、`gitany version` 仍解析、仍运行、
仍答 skill，只是不在 help/补全/schema 里出现。代价是两棵子树；用共享构造函数避免动作/文案漂移，测试断言
`self auth` 与 `auth` 输出相同。

**计数。** 初稿的 23 是“15 个平台名词 + 8 个工具命令”。加入 `self` 后唯一路径是 24；根可见 20（15 平台 +
auth/config/platforms/schema + self）；`self` 可见 8。`completion` 从 cmdline 自动生成改成真实命令，因此
它进入 `self_commands` 与测试（根上是隐藏别名，不在 `root_commands`）；这是初稿漏掉的一项。

**skills。** 根索引列 20；`self` 索引列 8；children 的 sheet 仍按 `auth`/`history` 等命名，resolver 把
`self.auth` 映射到 `auth`。隐藏别名不进入索引，但仍答 `--agent-skill-doc`。构建期 key 用**叶命令名**
（`auth.md`、`self.md`），不复制 `gitany-self-auth` 目录。

**UX。** 根 help 的两组是“可发现性”而不是“功能分类”：`auth`/`config`/`platforms`/`schema` 高频，留在
根；`alias`/`completion`/`history`/`version` 低频，收进 `self`。代价是隐藏别名让“规范路径”有两个；先用
文档与 `self --help` 引导，开放问题保留“何时删”。

**安全。** skills 是仓库里的静态 markdown，构建期读文件、生成 module；运行期不读文件、不发网络、不碰 token。
隐藏别名不改变凭据边界。**`--agent-skill-doc` 不走信封，也不经过平台答案的净化路径**：技能是 agent 的输入，
现有实现就是原样正文；安全靠“仓库内容经过 review”+ 新增一条构建/单测守卫，用 `sanitize` 的凭据形状扫描
skill 正文，命中就失败（不是运行期改写）。这条要在 §13 的守卫里写明，不能假设输出净化会兜底。构建头的
key/data 确定性、LF 归一，避免跨 checkout 的字节漂移。

**测试。** 应用侧 A–F 的矩阵在 §14.2；cmdline 的 runtime/build 测试在它的仓库；gitany 的七条 CI 腿验证
lock 不变。跨仓库集成用已发布版本，不用路径依赖；回退是“晚一代消费”，不是 fork。

**发布。** cmdline 0.1.0 的 `agent-skills` 与 `mcpp/cmdline` 插件包是 gitany F 的硬依赖；issue 修复 A–D 不依赖它们，可以先发。mcpp-index 是版本与 feature 的事实源；lock 由 gitany 重推。

### 17.2 仍然不舒服的地方

1. **根列表 19 个 SUBCOMMANDS + self** 仍然不短；`platforms`/`schema` 是否该下沉，需要真实使用数据。
2. **隐藏别名是债**：它保住脚本，但让“规范路径”有两个；需要统计与弃用计划，不能永远不提。
3. **`self` 的两棵子树**：共享构造函数能防漂移，但命令树大小翻倍；如果 cmdline 未来支持“命令别名/重定向”，
   可以改成一条路径，当前不做。
4. **Agent Skills helper 的归属**：放 cmdline 可选模块省一个包，但把“Agent Skills”这个名字带进解析器生态；
   如果以后要独立发布，拆包即可，不在当前设计里预设。
5. **构建期格式校验的边界**：`mcpplibs.mplugin.cmdline` 能查 frontmatter/行数，但“每个命令有 sheet”需要命令树；这条仍由
   应用单测守，不在插件里重复。
6. **通用性证明**：gitany 是真实消费者，cmdline 的示例只是 smoke；不再以“第二个 CLI”作为门槛。
   `agent_skills` 仍保持可选，其他应用不装就没有这个方向，不会被库绑架。

### 17.3 四视角检查：架构、跨平台、通用性、默认/控制

| 视角 | 检查的问题 | 结论 / 已做的修改 |
|---|---|---|
| 架构 | runtime 与 build plugin 是否又变成“一个包两种身份”？ | 按 slint-m 的真实形状：runtime 包 + 独立 build plugin 包（slint-m 叫 `rules/`，cmdline 叫 `mcpp/cmdline`），runtime 用 `path` + `reexport` 交给消费者；消费者只依赖 runtime。没有 `build-skills` feature、没有双依赖边假设。 |
| 跨平台 | 路径、分隔符、大小写、换行、BOM、符号链接、排序、CI 腿 | 文件 IO 用 `std::filesystem`，key 用 `generic_string()`；LF 归一、去 BOM、拒绝 root 外符号链接；按 key 排序；app/command 名白名单；cmdline CI 需要 Linux/macOS/Windows 三条腿（现在只有 Linux 一条，补）。 |
| 通用性 | cmdline 里有没有写死 `gitany`？默认路径是否可推导？ | 默认 root 由 manifest 的 app 名推导为 `docs/<app>-skills`；标准目录缺失时回退到 `build.mcpp` 同目录的 `AGENTS.md`（根-only）。gitany 只是第一个消费者；插件包名 `mcpplibs.mplugin.cmdline` 不含应用名。 |
| 默认简单 + 可控制 | 默认是否一个函数？自定义是否有逃生口？ | Tier 0 `embed_default()` + `install_default(...)`；Tier 1 改 root/app；Tier 2 改 layout/key/index；Tier 3 不用。默认不遮挡自定义，helper 可选，不装就没有 flag。 |
| 文档/命名 | `askills` 是否别扭？README 语言与 xmake 残留在不在？ | 路径统一 `docs/<app>-skills`；README.md 英文默认 + `README.zh.md` 中文；`docs/` 英文优先；xmake 文件/两节/`.xmake` 删除，只写 mcpp。 |

**跨平台的具体规则（已写入 §11.6）：**

- 只用 `std::filesystem::path` 做 IO；key 用 `.generic_string()`，永远是 `/`。
- 遍历后按 key 的字节序排序；不依赖 `directory_iterator` 的顺序。
- 读入后 CRLF → LF、去 UTF-8 BOM；行数按归一后的文本数。
- 拒绝指向 root 之外的符号链接；不跟出去读仓库外的文件。
- app 名/命令名只接受 `[A-Za-z0-9._-]`，不允许路径分隔符与 `..`；`docs/<app>-skills` 因此总是可预测的。
- Windows 的大小写不敏感由文件系统处理；key 比较仍区分大小写，不折叠。
- cmdline CI 从“Linux 一条”补成 Linux/macOS/Windows：runtime 编译/测试 + build helper 的 fixture（默认/自定义
  路径、CRLF、BOM、符号链接拒绝、排序）。gitany 已有七条腿，继续验证生成的表在三条腿上字节一致。

**架构的额外检查：**

- runtime 包不 imports `mcpp`；`mcpp/cmdline/` 包才 imports `mcpp`，只被 build 程序编译。
- `reexport` 让消费者只加一条 runtime 依赖；如果未来要单独发布 `mcpplibs.mplugin.cmdline`，加一个 index 条目
  即可，不改 runtime manifest。
- `mcpp-plugins` 保持通用 `tools-embed`，不吸收 cmdline 的约定；避免“官方插件知道 gitany 的目录”。

**通用性的额外检查：**

- 插件包名、模块名、命名空间都不含 `gitany`：`mcpplibs.mplugin.cmdline` / `mcpplibs::mplugin::cmdline`。
- 默认 root 用 app 名，`gitany` 只是 `docs/gitany-skills` 的一个实例；换一个 app 名就得到另一个默认路径。
- 默认布局的 frontmatter `name` 规则仍是 `<app>` / `<app>-<command>`；自定义布局用 `options.key` 覆盖。

**默认/控制的额外检查：**

- Tier 0 的两个函数都不要求应用知道扫描/校验/LF/rerun 细节；根/self 的可见集合由应用传入，库不猜。
- 自定义只替换函数/选项，不重新实现插件；Tier 3 不装 helper 就没有 `--agent-skill-doc`，没有隐藏行为。
- `--agent-skill-doc` 是原样正文、不走信封；凭据形状由构建/单测守卫扫描，不靠运行期净化。

## 18. 一句话总结

gitany 的 4 个 open issue 是应用层要修的 bug/缺口；根 help 与 `self` 是应用层的可发现性整理；`answer_flag`
与 help 布局是 cmdline 的通用可选能力；skills 的扫描/嵌入是 cmdline 的构建期 helper；版本与 feature 由
mcpp-index 发布。四层各归其位，gitany 不再手写通用的东西，库也不替应用决定命令树。

