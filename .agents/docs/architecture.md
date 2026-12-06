# gitany 架构设计

gitany 的唯一设计文档。使用侧的契约见 [docs/contract.md](../../docs/contract.md),平台文件的语法见
[docs/platforms.md](../../docs/platforms.md),仓库规则见 [AGENTS.md](../../AGENTS.md)。设计随实现在同一个
pull request 中更新;两者不一致时以本文为准。

## 1. 概述

### 1.1 定位

静态的 CLI,用同一组命令管理 GitHub、GitLab、Gitee、GitCode 以及任何由 TOML 文件描述的 git 平台上的 release 与
资产、issue、PR、commit、ref 与 CI 运行;面向脚本、CI 与 agent。

### 1.2 目标与非目标

| 目标 | 内容 |
|---|---|
| 语义一致 | 同一命令、同一输出结构、同一退出码;平台差异只是"支持 / 不支持"与平台事实 |
| 一个输出契约 | 一次调用一个文档;形状可查(`gitany schema`)、带版本(`gitany.v1`) |
| 平台即数据 | 新平台是一个 TOML 文件,运行时加载;内置平台由同一套 DSL 表达 |
| 账号并存 | 账号按 (platform, host) 作用域划分;凭据结构上不越界 |
| 并行 | 按账号限流、冷却、工作窃取、故障隔离;结果顺序与串行一致 |
| agent 语义 | 非 TTY 永不阻塞;写动词可 `--dry-run`;破坏性动词必须 `--yes`;每个错误带 remedy |

非目标:通用的 git 操作,读 `.git/config` 只为推断目标;交互式 TUI 与浏览器、OAuth 的登录;插件与扩展执行,
alias 只展开为 gitany 的参数;GraphQL 透传、响应缓存、模板语言;遥测与更新的检查;读取其它工具的凭据文件。

### 1.3 设计原则

1. **机制在引擎,平台事实在数据。** `gitany.core` 对平台一无所知;一个平台能做什么、怎么做、不做什么,全部是
   `Backend` 给出的数据。
2. **Doing less is never silent。** 任何降级都产出带影响的 degradation 记录。
3. **一份文档。** stdout 恰好一个结果文档(`json`)或一串记录(`ndjson`);诊断、降级与隔离告警只在 stderr。
4. **schema 即数据。** 输出字段表同时驱动投影、schema 导出、人类列与测试;命令目录同时驱动命令注册、`--help`
   与 `gitany schema`。
5. **凭据不越界。** token 结构上只能到达所属账号的 (platform, host);请求体不含 token 值。
6. **不确定即说明。** 非幂等请求传输失败记为 `uncertain`,不盲重试,给出核对命令。
7. **未实测不写事实。** 平台形状以探针或已发出的请求为准;未核实的动词以事实拒绝,不近似。
8. **预检是预测,不是裁决。** 本地的门只拒绝"任何账号都做不到"的事(已合并、已关闭、草稿、冲突、头已移动);依账号
   而异的结论(`blocked`、`behind`)是平台对一个普通调用者的预测,交给平台裁决,并给出越过的开关;越过是降级,记入
   `meta.degradations`(§4.4)。

### 1.4 术语

| 术语 | 含义 |
|---|---|
| platform | 代码托管服务;用户可见的措辞一律用这个词 |
| `Backend` | 实现一个平台的适配器,模块 `gitany.backend` |
| 平台文件 | 用 TOML 描述一个平台的文件;运行时加载,不执行代码 |
| 行(`OpSpec`) | 一个平台对一个动词(`gitany <noun> <verb>`)的声明:方法、路径、查询、体、字段映射 |
| Flow | 带过程逻辑的编排动词(轮询、池调度),在 core 中单独设计 |
| 作用域 | 一个 (platform, host);账号、默认账号与池成员以它划分 |

## 2. 总体架构

### 2.1 分层

```mermaid
flowchart LR
    U["用户 / agent"] --> CLI["gitany.cli<br/>命令树 · 优先级合成 · 信封出口"]
    S["gitany.schema<br/>命令目录"] --> CLI
    CLI --> C["gitany.core<br/>只跑行"]
    P["gitany.pool<br/>Job / Slot · 限流 · 冷却"] --> C
    C --> B["gitany.backend<br/>行 · 支持声明 · 平台事实"]
    F["gitany.platform<br/>平台文件"] --> B
    B --> N["gitany.net<br/>唯一的凭据出口"]
    C --> O["gitany.output<br/>信封 · 投影"] --> Z["gitany.sanitize<br/>fail-closed"]
    A["gitany.auth · config · vault · history"] --> CLI
```

向下,`Backend` 是唯一的抽象层:内置分区与平台文件实现同一个接口。向上,语义跨平台一致:同一动词、同一信封、
同一退出码、同一组字段名。

### 2.2 请求管线

每个动词走同一条管线,平台差异只在数据里:

`need` 支持与能力的检查(§4.3)→ `plan` 渲染行,纯函数,不含凭据 → `guard` URL 无凭据、host 在允许列表内(§8.2)
→ `send` 注入 header、重定向策略、幂等重试(§7.4)→ `parse` 按 `fields` 与 `Conv` 折成归一化的对象,JSON 解析,
不扫子串 → `paginate`(§4.2)→ `output` 字段表的投影、净化、信封(§5)。

### 2.3 模块布局

一个文件一个模块单元,扁平的 `src/`,全部 `.cppm`。

| 单元 | 职责 |
|---|---|
| `main.cpp` | 只有 `main()` |
| `cli` | 由目录生成的命令树(mcpplibs `cmdline`);全局选项与优先级合成;结果成为文字的唯一出口 |
| `schema` | 命令目录:名词、动词、选项、输出形状、是否破坏性、是否幂等 |
| `target` | `-R` 的各种形式、host → platform、cwd 推断、`repo set-default` 的 git 配置键 |
| `core` | 唯一的管线(§2.2);没有自己的动词 |
| `pool` | 单账号流程之上的执行器:Job、Slot、令牌桶、冷却(§7) |
| `backend` | `Backend` 概念、能力表、注册表 |
| `backends/model` | 分区与主接口共享的词汇:`OpSpec`、`FieldMap`、`Conv`、请求与应答、错误 |
| `backends/<platform>` | 内置平台的分区:数据行与平台事实 |
| `platform` | 平台文件的语法、校验与加载 |
| `net` | 唯一的凭据出口:传输、URL 守卫、状态分类、重试 |
| `output` | 信封、字段表、投影、NDJSON、人类列 |
| `sanitize` | 出口净化,fail-closed |
| `query` | `--jq` 子集 |
| `auth` | 作用域内的账号选择、token 解析、`allowed_hosts`、auth 的生命周期 |
| `config` | `config.toml`:键的 schema 表、原子保存 |
| `vault` | token 记录的混淆:编码、解码、安装的密钥 |
| `history` | 操作历史 |
| `agent-skills` | 内置 skill 的查找 |
| `sha256` | 资产校验的摘要 |

- 新增单元先说明它为何不能并入现有单元。`backends/model` 独立:分区必须看见主接口、主接口又重导出分区,分区直接
  导入主接口会使模块图成环。`query` 独立:一门语言需要自己的解析器与测试。`pool` 独立:执行器有自己的时钟与传输缝。
- 单元私有的实现放 `module :private;` 片段。
- 不属于 `.cppm` 的一处:`src/main.cpp`(mcpp 的测试程序会链接包内目标对象,模块化的 `main` 与 mtest 的入口重复)。
  `src/agent-skills.cppm` import 构建期生成的 `gitany.skills` module;没有头文件,也没有 `#include`。
- `src/` 与 `tests/` 里没有平台宏,也没有系统头:平台判断用 `mcpplibs.os` 的编译期常量配 `if constexpr`,OS 操作走
  它的调用,运行时才知道的事实在运行时询问。

## 3. 命令面

### 3.1 命令目录

`gitany <noun> <verb> [args] [flags]`。目录(`schema.cppm`)是唯一的事实源。

| 名词 | 动词 |
|---|---|
| `repo` | list · create · get · update · delete · archive;`repo set-default <target>` |
| `tag` · `branch` | list · create(`--ref`)· delete |
| `commit` | get · list · compare(`--base` · `--head`)· checks |
| `release` | list · create · get(`--latest`)· edit · delete |
| `asset` | upload(`--replace` · `--no-backup`)· verify · list · download · delete |
| `file` | get(`--ref` · `-o`)· put(`--from` · `-m` · `--branch` · `--expect-sha`):仓库里的一个文件,经平台的 contents 路由读写,不 clone |
| `pr` | list · get(`--wait-mergeable`)· create · edit · comment · comments · labels · merge(`--expect-head` · `--wait-mergeable` · `--admin`)· update-branch(`--expect-head`)· close · reopen · files · reviews |
| `issue` | list(`--label`)· get · create · edit · comment · comments · close · reopen |
| `label` · `milestone` | list;`label` 另有 create · delete |
| `member` | list · get · add(`--role` · `--native-role` · `--on-exists`)· remove · invitations · cancel-invitation;范围 `-R` · `--org` · `--team org/slug`(Flow,§7.10) |
| `run` | list(`--workflow` · `--branch` · `--sha` · `--event`)· view · watch(§7.7)· jobs · cancel · retry(`--failed`)· logs · job-logs · artifacts · download(`-n` · `-D`) |
| `workflow` | list · start |
| `search` | repo · issue · pr · code |
| `mirror` | `--plan <file>`(Flow,§7.6);`--verify` 只读 |
| `api` | 透传(§3.4) |
| `auth` · `config` · `platforms` · `schema` | 工具命令,根上可见;`self doctor` 给出首次诊断所需的全部事实 |
| `self` | `alias` · `auth` · `completion` · `config` · `history` · `platforms` · `schema` · `version`;根只列 `self` 一节 |
| 根 help | 两组、无二级:`SUBCOMMANDS`(21)与 `SELF MANAGEMENT`(`self`);`alias`/`completion`/`history`/`version` 是根的隐藏别名 |

**三层模型。** 类型化名词:目录的 `noun.verb` 加每个平台一行与支持声明。编排动词(Flow):core 中的过程逻辑,单独
设计,如 `mirror`、`run watch`(§7.7)。长尾透传:`gitany api`,同一凭据与净化边界,承接单平台的特性(讨论、CI 变量、
组织的设置;成员 2026-12-06 晋升为 `member`,§7.10)。多步不等于 Flow:没有过程逻辑的多步动词是 `steps` 行(§4.4)。

**动词语义,跨平台不变。**

| 动词 | 语义 | `--dry-run` | 非 TTY 需 `--yes` |
|---|---|---|---|
| list | 只读;`--limit` · `--page` · `--max-pages` · `--state` · `--sort` | — | — |
| get | 只读;404 → 退出码 7 | — | — |
| create | `ensure`(repo、release、tag、branch):已存在则不修改,`action: found`,退出 0;`--on-exists fail` 收紧为 8。`always`:pr、issue、comment | 是 | — |
| update · edit | 只写显式给出的字段;`create` 永不修改已存在的对象 | 是 | — |
| delete · merge · close · reopen | 先取后删;状态迁移 | 是 | 是 |
| add · remove(`member`) | 先读:同角色 `unchanged` 不发送,另一个角色按 `--on-exists`(默认 `update`);remove 只移除本人的授权,不是成员 `absent`、继承来的 `inherited`,都不发送 | 是 | remove 是 |
| upload · verify · download | upload 先列资产:同名同 digest = `unchanged`、不同 = 8、`--replace` 才备份→删→传→验;verify 有平台 digest 时不下载,否则计算比对;download 草稿走 authed 302 + 无凭据跳转 | upload 是 | — |

一个被声明的选项,要么改变请求,要么命令按名拒绝它;守卫是遍历目录的表驱动单测。

**写的结果是一个声明过的词。** 行的应答不带结果的写(删除、合并、经行的关闭),`data.action` 取 `schema::verb_outcomes` 里
这个动词的过去式(`labels` → `labeled`,`archive` → `archived`,`cancel` → `cancelled`,`retry` → `retried`,`start` → `started`),每个词都在 `action`
形状的枚举里,也记在 gitany.v1 的记录里;缺词的动词是单测的红,不再回落到动词自己的名字(2026.12.6.2 之前这样泄漏过五个词,外加 `nothing to retry`)。
`run retry --failed` 没有要重跑的 job 时答 `unchanged`、`jobs: 0`。人读的行用同一个词:`asset upload` 每个文件一行,以
`uploaded`、`unchanged` 或 `replaced` 开头(2026.12.6.3 之前一律 `uploaded`,重跑一个 release 的上传时把没再发送的文件也说成了上传)。

**upload 等刚建的 release 落定。** 平台先应答 create,读却稍后才看得到:GitHub 上 `release create` 刚答的 draft,
四个文件里第一个上传在约一秒后去 release 列表里找时还不在,后三个都在,第一个以按 tag 读的 404 失败(gitany#39)。
upload 点名的是它预期存在的 release,所以一次干净的未命中(按 tag 读 404、列表里也没有)再读 `core::release_settles` = 3 次,
间隔是命令的退避(默认 0.5 s、1 s、2 s 加抖动),每次等待由 `retry` 事件说出,`--timeout` 照样约束。次数不取传输层的
`retries`:池里的作业关掉了那个(池自己重试连接失败),而池从不重试 404,`mirror` 的上传因此同样落定。列表没能读成
(限流等)不是干净的未命中,不再读;其他读 release 的调用者仍在第一次未命中时作答。

**归一规则。** 名词由 gitany 定中立名,帮助文本写明各平台的原语。状态词表双向归一:写方向用 `vars` 与
`state_map`,读方向用归一器。形状归一:`fields` 与 `conv` 把各平台的字段折到同一文档结构。平台差异锁进行内。

**名词晋升判据。** 一个领域进入类型化名词层,须同时满足:形状能跨平台归一;有脚本或 agent 消费它的结构化输出;
至少两个内置平台有真实的 API;动词能落在 `noun.verb` 与声明式行上。否则留在 `api`。

**CI 执行与搜索的输出。** `run = { id, workflow, status, conclusion, branch, sha, url, created_at, duration_s }`,
`status ∈ queued | running | done`(run 自己的阶段,不是某个 job 的),`conclusion` 是平台说的词(GitHub 原样:success、
failure、cancelled、skipped、neutral、timed_out、action_required、stale、startup_failure;GitLab 与 GitCode 经 `result_word`
折成 success、failure、cancelled、skipped、timed_out),`none` 表示平台没有说(2026-12-05 起这样写,此前写成封闭集,与实现
不一致);
`artifact = { name, size, url }`;搜索的命中是 `{ kind, id, title, repo, path, url, updated_at }`,`search` 跨仓库,
`-R` 不约束它。命中所处的位置是各平台的行自己的事实:GitHub 的搜索答一个对象
`{ total_count, incomplete_results, items }`,行从 `items` 取;GitLab 与 GitCode 答数组(GitCode 于
2026-12-03 以凭据探测,`search/code` 答 404)。假平台的形状必须与探测一致,否则 e2e 证明不了行读得对。
`run logs` 与 `run job-logs` 是原始的字节流,到 stdout 或 `--output`,不走信封;job 日志是独立的动词(op `job_logs`),因为支持按
op 声明(§4.3):GitLab 已把 `run.logs` 声明为不支持("流水线本身没有日志"),而 job 的日志是它能提供的。GitHub 的 run 级日志是归档
(zip),job 级是文本,都经 302 到签名地址,带凭据的第一跳不跟随,字节不带凭据读取(§8.2)。
`job = { id, name, status, conclusion, started_at, completed_at, url }`(`run view` 的 `jobs`、`run jobs`);
`check = { name, status, conclusion, url, started_at, completed_at }`(`commit checks`:GitHub 先列 check runs,
再列 commit statuses)。2026-12-03 实测:GitHub 的 `actions/runs/{id}/jobs`、`commits/{ref}/check-runs` 与
`commits/{ref}/status`(没有上下文报告时是 `{state: pending, total_count: 0, statuses: []}`),列表的 `branch`、
`head_sha` 过滤与 workflow 自己的路由 `actions/workflows/{id|name|file}/runs`;GitLab 的 `pipelines/{id}/jobs`
(一个词同时是阶段和结果,`finished_at` 是结束)与列表的 `ref`、`sha` 过滤,commit statuses 匿名答 401,形状待凭据;
GitCode 的 actions API 在 `/api/v8`(v5 的 base 之外):`actions/runs`、`runs/{id}/jobs`,词是大写的(`FAILED`、
`RUNNING`、`COMPLETED`),时间是毫秒,`workflow_name` 与 `branch` 过滤而 `head_sha` 被忽略;Gitee 的 `actions/runs`
对带凭据的 GET 答 405,`check-runs` 对匿名答空列表。`run retry --failed` 的做法是平台的行:GitHub 一个请求
(`rerun-failed-jobs`),GitCode 一个请求带上 flow 先读出的 job id(`retry`),GitLab 逐个 job(`job_retry` 行)。
没通过的 job 是 `status: done` 且 `conclusion` 不是 success、skipped、neutral 的那些。

### 3.2 全局选项与优先级

优先级:flag > 环境变量 > 配置文件 > 平台默认;每个默认值都有显式的覆盖方式。全局的选项:`-R` · `--repo`(可重复)、
`--platform`、`--account`、`--pool`、`--parallel`(默认 4)、`--output-format human|json|ndjson|raw`(`--json` 是
`json` 的别名)、`--fields`、`--jq`、`--compact`、`--limit` · `--page` · `--max-pages`、`--dry-run`、`--yes`、
`-v` · `-q` · `--log-format`、`--time-format`、`--no-color`、`--platform-file`、`--allow-query-auth`、
`--debug-tokens`、`--ci`。

### 3.3 目标解析

仓库级的动词都接受 `-R/--repo <target>`,位置参数只放资源自身的标识。每种形式都解析成 `{host, owner, repo}`:

| 形式 | 例 | host | owner |
|---|---|---|---|
| `owner/repo` | `openxlings/xim-pkgindex` | `--platform` 指定的平台;未指定且已配置的账号只属于一个平台时取该平台;否则用法错误 | `openxlings` |
| `host/owner/repo` | `gitlab.corp.example/g/s/r` | `gitlab.corp.example` | `g/s` |
| HTTPS URL | `https://gitcode.com/o/r`,可带 `.git` | URL 的 host | `o` |
| SSH URL | `git@host:o/r.git`、`ssh://git@host/o/r.git` | URL 的 host | `o` |

- owner 是最后一个 `/` 之前的全部:GitLab 的 group 与 subgroup、Gitee 的多段空间。
- 解析顺序:`-R` > `GITANY_REPO` > 本 clone 的缺省(`repo set-default` 写的 git 配置键 `gitany.default-repo`)>
  cwd 的 git remote > 用法错误。cwd 推断读 `.git/config`,跟随 `gitdir:` 的间接;remote 的顺序是 `upstream`、
  `origin`、第一个 host 能映射到平台的;不执行 `git`,`insteadOf` 不展开。
- host → platform:`--platform` > 配置的 `[host.<host>] platform` > 某账号的 host > 注册表的 web host > 用法错误。
- 拒绝:URL 带 userinfo(`https://user:pass@host/…`)、非 http、https、git@ 的形式、空的 owner 或 repo。均为用法错误,
  不发请求。

### 3.4 `api` 透传

- `gitany api <endpoint> [-X METHOD] [-F k=v] [-f k=v] [-H 'K: v'] [--input FILE|-] [--paginate] [--include] [--silent]`。
  endpoint 是平台 API 的路径,相对 API base;以 `//` 开头时从 host 的根读起(GitCode 的 actions 在
  `//api/v8/…`,base 是 `/api/v5`);绝对 URL 只允许账号 `allowed_hosts` 内的 host。方法默认 GET;给了 `-F` 或 `-f` 而未给
  `-X` 时为 POST。
- 占位符 `{owner}`、`{repo}`、`{branch}`、`{user}`、`{id}`、`{fullpath}` 来自目标与账号;每个占位符是一段,按段百分号
  编码。
- `-F` 按类型解析(`true`、数字、`[…]`、`{…}`、`@path`、`@-`;其余为字符串),`-f` 是原样的字符串;GET 与 DELETE 的
  字段进 query,其它方法进 JSON 体。
- 2xx 且没有体(`repository_dispatch` 答 204)是成功,`data` 为 `null`,各输出格式一致;状态码用 `--include` 看。类型化动词对空体的
  确认一直如此(`core::parse`)。
- 安全的边界与资源的动词完全相同(§8)。

### 3.5 别名与补全

alias 只展开为 gitany 的参数,不经过 shell。补全由命令树生成。

## 4. 平台抽象

### 4.1 `Backend` 概念与注册

一个平台向 gitany 提供的全部是数据:身份 `id`;事实(`BackendDesc`:API 的 base 与路径、`auth_header` 的形式、
`hosts` 与 `upload_hosts`、分页的头名、限流的头名、web host、能力位);行(`ops()`,每个动词一行或多行);支持声明
(§4.3)。注册表是数据的表,每个内置平台一行。内置平台是模块分区 `gitany.backend:<platform>`,用户平台是平台文件
(§4.5);两者实现同一个接口。

### 4.2 操作即数据:`OpSpec` 行

`Op` 是一个序号,一个平台服务的操作集合是 `OpSet`(`std::bitset`)。2026.12.3 用 64 位的掩码,64 位全部占用之后
无法再加动词;集合只用于"是否服务"的判断,序号的值不进入任何持久的形式(平台文件与历史按名字写操作)。

| 成员 | 内容 |
|---|---|
| `op` · `method` · `path` | 动词;HTTP 方法;路径模板,每个占位符是一个路径段;以 `//` 开头时从 host 的根读起(GitCode 的 actions 在 `/api/v8`,base 是 `/api/v5`) |
| `query` | 查询模板;`{?key=name}` 是可选的参数,变量给出了才发 `&key=value`(列表的过滤) |
| `items` | 一页的数组在应答里的位置;空表示整个应答就是它 |
| `page` | 分页风格:`none`、`link_next`、`next_header`、`page_param` |
| `fields` | `FieldMap{to, from, conv}`:平台对象 → 归一化对象;`from` 是 JSON 指针 |
| `body` | 体的模板:`{name}` 是 JSON 字符串,`{#name}` 是裸值,`{{ }}` 是字面的括号 |
| `vars` · `when` | 派生的变量;行级的条件(`"owner"`、`"!owner"`、`"method=squash"`、`"!method=squash"`),同一动词可有多行 |
| `body_fields` · `body_arrays` · `body_pairs` · `state_map` | 只写给出了的字段;逗号拆成数组;`key=value` 的项拆成对象(手动启动的 inputs);写方向的状态词表 |
| `stamp` · `needs_repo` | 把一个值盖进每个命中;动词是否跨仓库 |
| `page_size` | 该路由能服务的最大页(1–100),低于 core 默认的 100 时才写:GitCode 的搜索是 50,51 起答 400(2026-12-05 实测);core 按它整页读取再裁剪;平台文件同名 |
| `steps` | 多步动词(§4.4) |

- 未给出的选项不出现在请求体里,用平台的默认,不写死任何值。
- 逃生口:行写不出的形状才用函数,并注释说明为何一行写不出。
- 分页:头名是平台级的事实,core 不含任何平台的头名。平台给头的读头;否则短页即末页。`--limit` 默认 30,`0` 为
  全部,受 `--max-pages`(默认 100)约束;`meta.pagination = {limit, page, count, has_more}`。
- `Conv`:`text`、`number`、`size`、`id`(统一为字符串)、`boolean`、`first_line`、`state`(统一为
  `open | closed | merged | other`)、`login`、`rfc3339`(统一为 UTC)、`epoch_ms`(平台的毫秒时间戳,0 读 null)、
  `web_repo`、`names`(对象数组取其 `name`,字符串数组原样:标签)、`result_word`(同时是阶段和结果的状态词,不论大小写
  → `success | failure | cancelled | skipped | timed_out`)。平台没有的字段输出 `null`,不省略。执行的 `status` 由
  `Post::run_state` 折成 `queued | running | done`,不论平台词的大小写;`conclusion` 是行读出的(GitHub 在 status 旁
  另有 `conclusion`;GitLab、GitCode 用 `result_word` 从同一个词读)。
- 2026-12-03 实测四个平台的 issue / PR 记录(GitHub 与 GitCode 带凭据,Gitee 与 GitLab 匿名读公开仓库):
  标签在 GitHub、GitCode、Gitee 是带 `name` 的对象数组(GitCode 的 PR 标签另带 `title`),在 GitLab 是字符串
  数组;正文是 `body`(GitLab 是 `description`);PR 的头提交是 `head.sha`(GitLab 是 `sha`)。记录因此多三个
  字段:`labels`、`body`、`head_sha`,`issue get`、`pr get` 与两个 list 一并携带。人读的单条记录(非契约)
  先写标题(有编号的带 `#编号`),再按表的顺序写其余字段,空一行写正文;此前按键的字母序逐行倾倒。

### 4.3 支持模型

支持的状态是数据,不是"碰巧没有行"。操作分两组:`core`(仓库、release、资产的基本动词)是一个平台的最低要求,
其余是 `optional`,逐个声明。

| 状态 | 含义 | 执行时 | 退出码 |
|---|---|---|---|
| supported | 有行 | 正常 | — |
| unsupported | 平台明确没有 | 拒绝,`kind: "unsupported"`,带平台的理由与 remedy | 2 |
| planned | 平台公告将支持 | 拒绝,`kind: "unsupported"`,`planned: true` | 2 |
| 未声明 | 既无行也无声明 | 拒绝,remedy 指向 `gitany platforms show <id>`;内置平台视为缺陷,单测断言 | 2 |

拒绝发生在任何请求发出之前,`--dry-run` 也一样;消息说"是谁、为什么、下一步"。支持从不静默地落到另一个平台。
- 选项的取值同样是数据(`ValuesDecl`):`pr merge --method` 的词是 gitany 的词表;一个平台只服务其中几个时,在分区里
  声明它服务的词与理由,其余的词在发请求之前被拒,消息与"没有这个字段"同一种写法
  (`carries no --method for pr.merge with 'rebase'`)。GitLab 没有 rebase 合并,Gitee、GitCode 的合并行只写一种方式
  (未实测:合并是终态),都这样声明;没声明的平台服务选项词表里的每一个词。`values` 为空表示该平台对这个选项一个词都不服务:
  没有词可给的开关(`pr merge --admin`)在没有实测过绕过的平台(GitLab、Gitee、GitCode)被按名拒绝,带理由。

### 4.4 多步动词

一个动词可以是若干步,每步一张行,后一步引用前一步的应答:`{$.step./pointer}` 取值,`url_from` 取整条 URL,
`headers_from` 取头表,`body = "@file"` 读本地文件,`authed = false` 的步不带凭据,`uploaded_url_pointer` 指向资产
最终的 URL。

- 四个内置平台的资产上传都是 `steps`:GitHub 取 `upload_url` 后向 `uploads.github.com` 带凭据 PUT;GitLab 以
  multipart 上传到 `uploads` 后建 asset link;Gitee 是 `attach_files` 的 multipart;GitCode 取预签名的 URL 后不带凭据 PUT。
  前一步应答给出的头原样发送;其中的 `Content-Type` 胜过行的缺省:预签名的 URL 按它签名(GitCode 对 `.zip` 给
  `application/zip`、`.txt` 给 `text/plain`),换成别的类型,存储以 401 拒收(#32)。计划(`--dry-run`)在原处说明这一点。
- `delete` 一律先取后删,不存在的对象被报告;删除用平台在列表里给出的标识(GitCode 的附件是 `id`,名字会得到 400,#32)。`tag` 与 `branch` 的 `create` 先把 `--ref` 解析成 commit id。
- `pr merge` 先读后写,读之后的门是 `core::merge_gate`(纯函数,表驱动测试):已合并、已关闭、草稿、冲突、`--expect-head`
  不符都以 8 退出,只留下一次读,什么都不合并。`blocked`、`behind` 是平台对普通调用者的预测(原则 8):`--admin` 让这两个结论通过,
  请求照发,由平台对这个账号裁决,越过记入 `meta.degradations`;草稿、冲突、已关闭或已合并、头已移动仍被拒——没有任何账号能合并它们。
  `unknown`(平台还没算出可合并性)按 `--wait-mergeable S` 每 2 s 重读(`core::settle_mergeable`),只等 open 的请求:GitHub 对已合并的
  永远答 `unknown`(2026-12-05 实测)。`pr get --wait-mergeable` 用同一个函数,期限到了不是错误:最后一次读是答案,加一条降级。
  GitHub 的合并还把 `--expect-head` 作为 `sha` 发给平台,读与写之间的窗口由平台以 409 关闭。
- `pr update-branch <n> [--expect-head <sha>]`:GitHub 的 `PUT …/update-branch`,体里只有 `expected_head_sha`;答 202,推送发生在答案之后,
  所以动作是 `requested`,新的头用 `pr get` 读。GitLab 的 rebase 是另一种操作(变基而非把 base 合入),声明 `unsupported`;Gitee、
  GitCode 未测,声明 `planned`。
- `asset verify` 是 core 的逻辑:计算摘要、比对;平台只声明是否报远端的哈希与哈希的位置。

### 4.5 平台文件

用户平台是一个 TOML 文件,与内置的分区同一套 DSL、同一个接口;语法见 [docs/platforms.md](../../docs/platforms.md)。

- **校验**(`gitany platforms validate <file>`,无网络,退出 0 或 2):`schema`、`id`、`auth_header` 的形式;`hosts` 非空
  且无通配;每个操作是目录里的动词,要么有行、要么有声明;模板的变量闭合;指针、枚举、`when` 与 `steps` 的每条规则。
- **加载的顺序**:内置的注册表 → `<GITANY_HOME>/platforms/*.toml` → `--platform-file PATH`。同 id 的用户文件不能
  覆盖内置的平台;装不下的文件在 `gitany platforms` 的 `refused` 里逐个说明。
- **命令**:`gitany platforms`、`platforms show <id>`、`platforms validate <file>`、`platforms add <file>`(校验后
  拷入,0600)、`platforms remove <id>`;`gitany schema <noun.verb>` 列出支持该动词的平台。
- **完备性由测试证明**:四个内置平台的每一行序列化成 TOML 再解析,逐字段相等;一个新原语只在某个内置平台需要时才加。
- 信任模型见 §8.4。

### 4.6 新增平台与新增动词

| 要新增 | 改动 |
|---|---|
| 一个内置平台 | `src/backends/<platform>.cppm` 一个分区 + 注册表一行 + 该分区的测试;`core`、`cli`、`output` 零改动 |
| 一个用户平台 | 一个 TOML 文件,`gitany platforms add` |
| 一个动词 | `src/schema.cppm` 一行 + 每个平台一行或带理由的拒绝 + 该命令的 skill(§10);不改 `core` 与 `output` |
| 一个领域 | 先定中立名与形状,再落目录行与平台行 |
| 一个 Flow | 单独设计,只在那里改 `core` |

## 5. 输出契约

### 5.1 信封与格式

一次调用恰好一个文档:`{"schema": "gitany.v1", "run": "…", "ok": true, "data": {…}, "error": null, "meta": {…}}`。
`meta` 带 `command`、`platform`、`account`、`host`、`target`、`pagination`(仅 list 类)、`rate_limit`、
`degradations`、`redactions`、`duration_ms`、`dry_run`;失败时 `error` 在同一份文档里(§5.2)。

- 键名是 snake_case;`gitany.v1` 内只做加性的变更,改名或改语义时开 `gitany.v2`。
- `ndjson`:零或多行 `{"type":"item","data":{…}}`,最后恰好一行 `{"type":"end",…}`;边翻页边输出。
- `--fields`:投影来自每个资源的字段表,`base` 字段默认输出,`expand` 字段显式点名才请求;人类的列读同一张表。
- `--jq`:作用于整个信封的 jq 子集,路径、切片(`.[a:b]` · `.[a:]` · `.[:b]`,数组与字符串,字符串按码点)、管道、构造、`select`、
  `map`、`length`、`keys`、`//`、比较与算术、`@text`、`@json`;价值在 `ndjson` 的边产边滤。标识符是字符串、量是数字,`gitany.v1`
  不改任何字段的类型,要换类型用 `tonumber`(契约的"读一份文档")。
- 人类的输出由同一张字段表渲染,不是契约。`raw` 的字节流(`run logs`、`auth token`、`api --output-format raw`)
  不走信封。

### 5.2 错误与退出码

`error = {kind, exit, http, message, remedy, platform, uncertain, retry_after}`,平台说了令牌缺什么时另有 `permissions`
(注册表的 `permissions_header`:GitHub 的 `X-Accepted-GitHub-Permissions`;remedy 随之写"缺 Issues (write)"而不只是"被拒",2026-12-03 实测);退出码 0 成功、1 internal、2 usage 与
config 与 unsupported、3 auth、4 rate_limit、5 remote、6 verify、7 not_found、8 conflict,细则见
[docs/contract.md](../../docs/contract.md)。`net::classify` 是 HTTP 状态变成退出码的唯一一处。批量命令的退出码取
失败步骤里最重的一个,次序 `6 > 3 > 4 > 2 > 5 > 7 > 8`。非幂等请求在发送后传输失败:`uncertain = true`,remedy 是
核对的命令(§7.5)。

### 5.3 流与事件

- stdout 只有数据;stderr 只有诊断:`gitany: <级别> <文本>`,或 `--log-format ndjson` 的事件(`request`、`retry`、
  `account.cooldown`、`account.invalid`、`degraded`、`redact`、`quarantine`)。
- 降级不静默:除 stderr 的事件外,进 `meta.degradations`。
- 进度条只在 TTY 的人类模式;非 TTY 不输出进度、颜色与提示,不读 stdin。所有诊断的文本经同一条出口净化。

### 5.4 dry-run

对所有写动词,`--dry-run` 的定义是**不发送、不落盘**:打印将要发出的请求的计划,即每个请求的方法、URL、header 的
名字、体的字节数,不含任何凭据;不支持的动词在计划里同样被拒绝。计划就是全部的网络行为。

## 6. 账号与凭据

### 6.1 账号模型与选择

```toml
[[account]]
name       = "gl-corp"
platform   = "gitlab"
host       = "gitlab.corp.example"    # 自建的实例;同时声明了 host → platform
token      = "ga1.Qk9x…"              # vault 记录(§6.4)
default    = true                     # 这个 (platform, host) 的默认

[pool.mirror]                         # 池引用账号;账号不反向列池
accounts = ["gc-mirror-1", "gc-mirror-2"]
```

作用域是 (platform, host);`default` 按作用域生效:命令的目标决定平台,平台的默认决定账号。选择算法:

1. `--account NAME`:必须属于目标的作用域,否则用法错误。
2. 环境账号(§6.6)中该作用域的默认。
3. 文件账号中该作用域 `default = true` 的。
4. 该作用域唯一的账号。
5. 用法错误:列出该平台的候选,只有名字,与 remedy。

`--pool NAME` 不看默认,取池里该作用域的全部账号进入 §7 的调度。环境的账号先于文件的账号。

`--anonymous` 不选账号:请求不带任何凭据,目标的 host 给出 API 的地址,`meta.degradations` 记下"匿名"与平台对
未认证客户端的限额(GitHub 每个地址每小时 60 次)。用途是公开仓库的读:没有账号的新机器,以及不持有 secret 的 CI
观察作业。写操作照常由平台以 401 拒绝。

### 6.2 状态目录

```
~/.gitany/
  config.toml          账号、池、设置(0600)
  key                  vault 的安装密钥(0600)
  history.jsonl        操作历史(0600)
  platforms/<id>.toml  用户平台文件(0600)
  quarantine/          出口隔离的残留
```

`GITANY_HOME` 覆盖整个目录,缺省是 `$HOME` 或 `%USERPROFILE%` 下的 `.gitany`;`GITANY_CONFIG` 只覆盖配置文件,
目录取它所在的目录。不用 XDG:这个目录装的不只是配置,是工具的目录;三个系统同一个布局。`config.cppm` 持一张键的
schema 表,`[output]`、`[defaults]`、`[http]`、`[history]`、`[host.<host>]`、`[pool.<name>]`;未知键报错;`token`
一类的键只走 `auth add`。

### 6.3 token 来源

账号内的优先级:`token-env` > `token-file`(0600 的文件)> `token-keyring`(系统的密钥环,§6.4)> vault 的记录。

- token 不上 argv:`--token` 在解析之前被拒绝;`--i-know-argv-is-visible` 显式接受暴露时,它作为环境账号的 token;
  CI 中无论如何都拒绝。
- 0600 的规则只在程序能把文件改成私有的系统上执行:改不了的系统上,它自己写出的每个配置都会被拒。
- 不读取其它工具的凭据文件:格式耦合,且"token 不离开它的存储"的边界会模糊。
- `token-keyring` 与 `token` 同时出现时两者都不读:账号以 remedy 拒绝("删掉其中一行"),读取从不猜。

### 6.4 vault 与系统的密钥环

配置里的 token 以混淆的记录存储:文件里没有 token 的字节,也没有 token 形状的字符串,抗 grep 与扫描器;不是加密,
不替代 0600。

- 记录 `ga<g>.<base64(nonce[12] || tag[2] || body[n])>`:`ga<g>.` 是按记录标的代际;nonce 每次写入重新生成;
  `tag` 用于检错;`body` 是保长变换的结果。
- 密钥流 `xxh64(nonce || key || i)`;选择器 `xxh64(nonce || key) % 4` 选四条保长变换之一。每代的变换表冻结,
  改动开新代际;每代一组固定的向量进单元测试。
- 安装的密钥 `<home>/key`,32 字节,首次 `auth add --token-stdin` 时生成,原子写;密钥永不离开机器,丢失即重新
  `auth add`;记录有标记而密钥缺失时,该账号以 remedy 拒绝。
- 遗留的明文记录照常可读,`auth migrate` 重编码,读取时不改写文件。解码是微秒级。

gitany 被交给保管的 token(`--token-stdin`、终端提示)优先存进系统的密钥环(gitany#26):macOS 的钥匙串、Windows 的
Credential Manager、Linux 会话的 Secret Service——静态加密、随用户的会话解锁,与程序写的文件分开;vault 的记录是没有
密钥环时的回落。

- 分层:gitany → `mcpplibs.os.keyring`(按宿主说出存储的名字;镜像里弱导入)→ openkal 0.26.2 的 `openkal.secret` →
  各实现(openkal-linux 自写的 D-Bus 客户端、openkal-macos 经 `/usr/bin/security`、openkal-windows 的 advapi32)。
  任何操作都不等人:要人的情形(锁住、弹窗)报 `again`,不改动;无法判断时以时间上限为界。
- 存在哪里:`auth add --storage auto|keyring|vault`,缺省 `auto`。`auto` 在密钥环可用时存进去,否则写 vault 记录,
  `meta.degradations` 一条、stderr 一行说出为什么(锁着 / 此会话没有 / 运行器 okrun 早于 0.7.4 / `GITANY_KEYRING=off`);
  `keyring` 严格,存不进即退出 3、什么都不写;`vault` 不问密钥环。`--storage` 只用于 gitany 被交给的 token,与
  `--token-env`、`--token-file` 同用是用法错误。
- 配置里是引用 `token-keyring = "<名>.<8 位随机十六进制>"`:密钥环里 service `gitany`、account 该引用。随机后缀使同一用户的
  两个 gitany 家(`GITANY_HOME`、测试、agent 的隔离家)不会互相覆盖;改名保留引用;`token-hint` 照常写。
- 读时不可用(锁着、没有会话总线、运行器太旧)是 `auth` 错误(退出 3),remedy:解锁、注入 `GITANY_TOKEN_<PLATFORM>`,
  或在能读的地方 `auth migrate --to vault`;条目不在是条目的问题,remedy 是 `auth rotate`。从不回落到别处的 token。
- `GITANY_KEYRING=off` 是用户的开关,管写不管读:`auto` 直接用 vault 并说明,`keyring` 报错;已有的 `token-keyring` 照常读。
- 测试不碰真实的密钥环:单元测试经 `vault::Keyring` 的缝注入内存里的存储;e2e 在 Linux 上起私有的会话总线与临时
  gnome-keyring(`tests/e2e/data/scratch-secret-service.sh`),其余处以 `GITANY_KEYRING=off` 或不存在的总线隔开;CI 的
  macOS、Windows 腿以 `GITANY_TEST_KEYRING=system` 借用 runner 自己的存储。

### 6.5 auth 的生命周期

`auth add` 写账号(来源三选一:`--token-stdin`、`--token-env`、`--token-file`;前者按 `--storage` 存放,§6.4),`auth list`、
`auth test`、`auth use`(设为其作用域的默认)、`auth remove`(连同密钥环的条目;删不了时配置照删,降级记录说出遗留的条目与
清理的命令)、`auth rename`(引用不变)、`auth rotate`(写回原处)、`auth migrate`(明文改写成 vault 记录;`--to keyring|vault`
逐个账号搬:先写新处、再存配置、最后删旧处,一个账号失败则它保持原样并报告)、`auth token [<name> | --account NAME]`
(给凭据的助手;stdout 是 TTY 时必须 `--show-token`)。`auth list` 与 `self doctor` 说出每个 token 存在哪里
(`keyring`、`vault`、`env`、`file`、`plain`)与密钥环是哪个、是否可用;doctor 以长度查询条目在不在,秘密不进 gitany。
doctor 的连通性探测每个平台读一次 API 根、并行,不重试:最慢的主机决定等待(2026.12.6.1 逐个重试,在 Windows runner 上九分钟);
没有应答时说出客户端的原因。Windows 上的 ok 镜像从 okrun 0.7.5 起读到运行器提供的 `/etc`(openkal-windows 0.23.4 按系统的
名字服务器、hosts 与受信根写出);更旧的运行器下没有 `/etc`(解析器问 `127.0.0.1`,TLS 没有根证书,mcpplibs/openkal#73),
什么都到不了且镜像读不到 `/etc/resolv.conf` 时,doctor 说明缘由并给出 `xlings install okrun`。

- 终端的提示:stdin 是终端且没写来源时等价于 `--token-stdin`:提示走 stderr,按键不回显,Enter 结束,Ctrl-C 退出码 2。
  非终端不写来源则报错。回显的控制走 `mcpplibs.os.terminal`。提示语的下一行是令牌的影子:从第一个字符起 `***`,满 12 位起
  `***末四位`(与 `auth list` 同一条规则),回车加空格重画——粘贴之后人知道粘没粘上;滚动缓冲留下的是末四位,不是令牌
  (e2e:`tests/e2e/data/pty_run.py` 用 pty 驱动真实终端)。
- 末四位的提示 `token-hint`:token 至少 12 位才写,存 `config.toml`,只进人类的输出(`ga1 ***7KxQ`);`--json` 里只有
  存储的形态。
- `auth add` 与 `auth test` 显式打印 token 去往的 host 与 header。

### 6.6 环境注入

`GITANY_TOKEN`、`GITANY_PLATFORM`、`GITANY_HOST` 是单账号的形态;`GITANY_TOKEN_<PLATFORM>` 是该平台默认的环境账号;
`GITANY_TOKEN_<PLATFORM>_<N>`(N ≥ 2)是同平台的第 N 个账号,池的成员,不是默认;`GITANY_HOST_<PLATFORM>` 给出该平台
环境账号的 host。一个环境的 token 只会发往它平台的 host。

## 7. 并行执行

### 7.1 概念

**Job** 是一步操作,以 `core` 的管线执行;**Slot** 是一个账号与它的限流器、冷却的状态;**池**是若干 Slot;
`--parallel N` 个 worker 从队列取 Job,挑一个能服务其作用域的 Slot,Slot 不绑定 worker,即工作窃取。每个 `gitany`
进程独立解析账号与限流的预算,没有跨进程的锁。

### 7.2 调度

worker 在该作用域的 Slot 里选下一个可用的,即 ready 且令牌桶有额度;池的 `strategy` 决定顺序。一个 Job 在每个 Slot
上最多试一次,全试过仍失败则该 Job 失败。`--fail-fast`:首个失败后不再取新的 Job。没有 ready 的 Slot 时等最早的
冷却到期,受 `--timeout` 约束。

### 7.3 限流与冷却

每个 Slot 一个令牌桶,初值是平台的事实,每次响应读头学习真实的限额;令牌桶只保证 gitany 自己不超限。

| 响应 | Slot | Job | 全部失败时 |
|---|---|---|---|
| 429、限流型 403 | `cooling`:到 `Retry-After`,无则 2 s · 2ⁿ,上限 60 s;速率减半,下限 0.5 rps | 重排队 | 都在冷却且超时 → 4 |
| 401 | `invalid`,本次运行内 | 重排队给其它 Slot | → 3 |
| 403,权限 | 不变 | 换一个 Slot 再试一次 | → 5 |
| 404、409、422 | 不变 | 失败,不换账号 | → 7、8、5 |

### 7.4 重试与故障隔离

408、5xx、传输失败:幂等的 Job(GET、HEAD)在同一 Slot 重试至多 3 次,退避 0.5 s · 2ⁿ 加 jitter,尊重 `Retry-After`。
**读到一半的应答**(`body_complete` 为假,2026-12-05 起)同样重试,但只对 GET:写的应答已经到了,写多半已生效,再发一次会把被截断的
成功换成掩盖它的 404 或 405(PUT、DELETE 在"发送失败"时按幂等重试,在"应答到了"时不重试)。重试事件带原因,读到一半的写明已读与声明的
字节数,用尽后仍是 `truncated response`(5);
非幂等的 Job 不重试。重试只在传输层做一层,池的冷却是另一层。传输每线程一个 `HttpClient` 的实例;代理、`NO_PROXY`
与代理认证见 §8.2。

两种时限,各管一件事:

- **空闲时限** `[http] timeout`(`GITANY_HTTP_TIMEOUT`,默认 30 s):每一次 `recv` 与 `send` 等待进展的上限,其中至多
  10 s 用于建立连接。tinyhttps 0.3.7 起它约束 TLS 记录内部的读;此前记录读到一半时对端停住,读会一直等下去
  (tinyhttps#28,这正是 OpenKal 下停在 `kal_stream_read` 的那一类卡住)。持续有进展的传输不受它限制,无论总共多久。
  2026.12.3 的默认值是 300 s,加上 3 次重试,一次读最坏等待 20 分钟;现在最坏约 2 分钟。
- **整条命令的时限** `--timeout` / `GITANY_TIMEOUT` / `[defaults] timeout`,默认不设,桌面上的大传输不被截断。CI
  中(`CI` 变量或 `--ci`)未声明时取 120 s,但不约束搬运文件或按设计等待的动词(目录的 `long_running`:asset 的
  upload、download、verify,run 的 logs、download、watch,pr merge)。时限由一个看门线程在到期时停止进程级的
  `std::stop_source`,在途的请求经 tinyhttps 的 stop token 立即返回,之后的请求与重试的退避都不再开始。触发的时限
  是 `error.kind = "timeout"`,退出码 5,不重试。

### 7.5 不确定结果

POST、PUT、DELETE 发出后连接断开时,远端可能已经做了:不盲重试,结果记为 `error.uncertain = true`,remedy 是核对
的命令,核对之后由调用方决定是否重放。

### 7.6 `mirror` 计划

一个数组,每步 `{"platform", "org", "repo", "tag", "assets": [{"file", "sha256", "path"}]}`;`pool`(从哪个池取
该步作用域的账号)与 `account`(点名,优先于 pool)是可选的键,都不给时用该作用域的默认账号,池里没有该作用域的账号
是用法错误;`after: <step index>` 声明依赖,无 `after` 的步骤可并行。输出按计划的顺序。并行的适用面:`mirror`;
多文件的 `asset upload` 与 `asset verify`;多目标 `-R` 的 list。

- 每步的记录带 `result` 一词:`uploaded`、`unchanged`、`replaced`、`verified`、`ensured`、`exists`、`conflict`、
  `failed`、`skipped`、`planned`。调用方读这个词与 `error.kind`,不解析 `detail`。
- `--verify` 只读:release 步骤检查 release 存在,asset 步骤比较摘要,计划里的 `path` 不上传,`--replace` 被拒绝。
- 字节被读到却与摘要不符时,重读至多 5 次,间隔 5 s:CDN 在一次新的上传之后可能仍返回旧的对象。下载失败(404、
  截断)不是不符,按自身的类别报告(7 或 5),不重读;2026.12.3 曾把 404 的错误体拿去计算摘要,报成不符(6)。
- 平台不给出摘要时(GitCode),确保式上传读取同名 asset 的字节并计算摘要:同样的文件是 `unchanged`,重跑一份计划
  在每个平台上都成立;此前一律报冲突(8)。计划中的 release 以其 tag 命名(GitCode 拒绝没有名称的创建,400)。
  `after` 指名步骤序号:一个条目不能等待它自己的步骤。
- 查找一个 asset 时读完 release 的全部页。此前按默认的 30 项截断,第 31 项之后的 asset 被当作不存在,确保式的
  上传因此重复上传,被平台以重名拒绝。

### 7.7 Flow:`run watch`

`gitany run watch ID [--interval S] [--exit-status]` 每隔 `S` 秒(默认 10,下限 1)读一次执行,`status` 为 `done`
时以 `run view` 的形状(含 jobs)作答。等待只受整条命令的时限约束(`--timeout`,§7.4),不另设上限;到期是
`timeout`。默认退出码 0,结论由调用方读 `conclusion`;`--exit-status` 时 `success` 与 `skipped` 以外的结论退出 5。
每次读出是一个 `run.poll` 事件(`-v` 或 `--log-format ndjson` 可见)。

### 7.8 流式传输

文件不整体进入内存。下载经 tinyhttps 的 `download_to_file` 写入 `<out>.part`,完整后再改名;`asset verify` 与
`mirror` 写入临时目录中的私有文件,用 `sha256::hash_file` 按 1 MiB 的片计算摘要后删除。上传的请求以 `body_file`
指名文件:传输把"之前的字节、文件、之后的字节"组成 tinyhttps 的 `BodySource`,边读边发,`Content-Length` 是三者
之和;不流式的传输(测试的假实现)得到读入内存的整体。multipart 的边界是 `gitany-` 加文件自身的 sha256:文件不
可能包含它,所以无需扫描文件。替换的备份与回读同样经文件。2026.12.3 的 256 MiB 上限因此取消,一个 asset 的大小只
受平台的限制(xlings-res 有 11 个 asset 超过 256 MiB,最大 704 MiB)。

### 7.9 Flow:`file get | put`

仓库里的一个文件,经平台的 contents 路由读写,不经 git 传输(仍是非目标)。2026-12-04 在临时仓库实测:GitHub、
GitCode、Gitee 的读返回同一形状(`sha` 是 git 的 blob id,`content` 是 base64,GitHub 每 60 列换行);GitHub 用 PUT
创建与替换,GitCode 与 Gitee 用 POST 创建、PUT 替换;sha 过期时 GitHub 回 409,GitCode 与 Gitee 回不带原因的
400;Gitee 对不存在的路径回 200 与 `[]`。因此:

- `put` 不带 `--expect-sha` 时只创建:同样的字节是 `unchanged`(不提交),不同的字节是冲突(8),remedy 给出当前的
  sha。带 `--expect-sha` 时先读,不在该 sha 即冲突;写入被拒绝后再读一次,文件已变化即冲突,不猜测 400 的含义。
- 本地的 blob id 用 SHA-1(`"blob <size>\0"` 加字节)计算,与平台给出的 sha 比较。读到的字节不是平台所说的那个 blob 就以 6 退出
  (`file get` 的内联内容与 raw 读取都查;40 位以外的哈希不比):读空、读短从静默变成响应。
- 超过 1 MB 的文件,平台只描述不携带(GitHub 答 `encoding: none`、空 `content`、真实的 `size` 与 `sha`,2026-12-05 在 14.5 MB 的文件上
  实测;此前 gitany 把它读成 0 字节)。`size` 取平台所说;没有 `-o` 时 `text` 为 null 并记一条降级(写明字节数);有 `-o` 时以 raw 媒体类型
  再读一次(GitHub 分区的 `file_get` 的 `when = "raw"` 行,上限 100 MB),核对 blob id 后写出。带凭据的读取整体进内存——传输只对无凭据的
  跳转流式(§7.8),所以 100 MB 的平台上限同时是内存的上限。经 raw 路由整体读到的字节超过 1 MiB 时 `text` 为 null(平台自己内联携带的,照旧给 `text`)。
- `put` 被拒绝并答 404 时,再读一次仓库:读得到就是"仓库在,这个账号不能经 contents 路由写它"——`kind: auth`(3),`http: 404`,
  平台自己的备注进 remedy(GitHub:别人的 fork 不能经此路由写,即使 PR 允许维护者编辑,用 git push);读不到仍是 7。备注是平台事实
  (`Backend::contents_write_note`),`core` 不带平台词。
- 路径按段编码,`..`、`.`、开头的 `/`、反斜杠与控制字符在发送之前拒绝。
- GitLab 的 `repository/files/:path` 是另一种形状,尚未在实例上测量,声明为 planned。

### 7.10 Flow:`member`

一个人在一个范围里的角色:仓库(`-R`)、组织(`--org`)、团队(`--team org/slug`)。一套角色词:仓库
read < triage < write < maintain < admin,组织 member · owner,团队 member · maintainer;行的 `vars` 把它映射成平台的词
(GitHub:pull、push),平台自己的词原样进 `native_role`,`--native-role` 原样发送(自定义角色)。一个平台没有的角色按名拒绝并
列出平台有的,不就近取整。行按变量 `team`、`org` 选:团队的行、组织的行,仓库的行是 `!org`,第一条成立的生效;core 不带平台词。

2026-12-06 实测(GitHub:一个账号的临时仓库、一个组织的临时仓库与临时团队,读取另在 mcpplibs/mwrap):
- 协作者的 `role_name` 是确切的角色,`permission` 是旧词(maintain 折成 write、triage 折成 read):行读 `role_name`。
- `collaborators/{u}/permission` 对公开仓库的任何人答 `read`,邀请未答复时答 `none`:先查 `collaborators/{u}`(204 或 404)再读。
- PUT 对没有权限的人答 201 与一个邀请,对协作者答 204(角色改不改都是);邀请未答复时再 PUT 原样答同一个邀请,角色经
  `PATCH invitations/{id}` 的 `permissions` 改。账号自己的仓库只有一个协作者角色 write(其他 422);DELETE 不论人在不在都答 204。
- 组织的写入要 admin:org(组织 owner 的 token 也一样,否则 403)。团队的 PUT 对组织外的人答 `state: pending` 并建一个组织邀请
  (`team_count` 1);从团队移除后组织邀请仍在。
- 组织的成员列表不带角色(一次只列一种,`role=admin` 是 owner);团队的成员列表带 `role=all` 时给出每人的角色;列协作者要 push 权限。
- GitCode:协作者带 `permission`(admin · push · pull)、`role_name`、`join_way`(`inherit` 是从组继承)与 `source_name`;组织成员带
  `member_role`,`memberships` 路由答 405。Gitee:协作者带布尔的 `permissions` 对象,`orgs/{o}/memberships/{u}` 给 `role`。两者的检查都答 204。

所以:
- 写之前先读。`add` 同角色是 `unchanged`,不发送;另一个角色按 `--on-exists`,默认 `update`——调用方给出的就是角色,意图是"这个人应当
  是这个角色",平台自己的写也是设置角色的 PUT;`skip` 保留原角色,`fail` 退出 8。没有权限的人是 `invited`(201 或 `pending`)或 `added`;
  未答复的邀请就地改(PATCH),不发第二个。
- `remove` 只移除这个人自己的授权:不是成员是 `absent`(退出 0,未答复的邀请写进降级);仓库里来自团队或组织的角色是 `inherited`,
  不发送,降级写明在哪里移除。团队里未答复的成员移除是 `uninvited`;接着读组织的邀请(GitHub 的团队邀请就是组织的,移除后仍在),
  在就给出它的 id,读不到就说明去哪里看。仓库的写入答 422 时由平台说明原因(`Backend::member_write_note`,GitHub:账号的仓库只有 write)。
- `source`:`direct`;`team:<slug>`,只在这个团队授予的角色不弱于这个人的角色时(否则组织 owner 会被说成团队的);`org`(组织的
  owner 与基础权限);`group:<name>`(GitCode 继承的组)。GitHub 上由三次读得出:直接授权(`affiliation=direct`)、仓库的团队(按授权
  强弱)与每个团队的成员;读不到时 `source` 为 null 并记降级。`state` 是 `active`,邀请未答复时 `pending`。
- 写入目前是 GitHub 的;GitCode 与 Gitee 读得到仓库与组织的成员,写入声明为 planned;GitLab 全部 planned(access level 是数字,另行测量)。
  `--team` 只有 GitHub 的行,其他平台按名拒绝;团队的邀请是组织的,`cancel-invitation --team` 按名拒绝并指向 `--org`。
- `--dry-run` 列出每一次读与它的用途,写入带上它在什么时候发送(§5.4)。

## 8. 安全设计

### 8.1 不变量

结构性的规则;削弱其中之一需要新的设计与经过评审的迁移。

1. token 只在 header 里传输;查询参数的降级必须显式启用(`--allow-query-auth`),大声报告,CI 中拒绝。四个内置平台的
   header 形式都已实测(2026-12-03):GitHub、GitCode `Authorization: Bearer`,GitLab `PRIVATE-TOKEN`,Gitee
   `Authorization: token`(`GET /api/v5/user` 答 200,Bearer 同样被接受,匿名答 401);`--allow-query-auth` 只对声明
   `header_auth = false` 的平台文件才有意义。
2. 用户可见的每个字节都经 `gitany.sanitize`,fail-closed。
3. token 不上 argv:命令行不接受 token(§6.3);密钥环的实现也不把秘密放上它启动的程序的命令行(openkal-macos 经
   `security -i` 的标准输入)。
4. 平台的错误体是敌意的输入:只取状态码与净化后的 `message`;打印的 URL 在 `?` 处截断。
5. 平台文件按 token 的规格保管(§8.4)。
6. 支持是数据:一个平台通过行提供一个操作,或带着理由拒绝。

### 8.2 传输规则

- **一个解析器守在发送的边界。** `net::authority_of(url)`:scheme 必须是 `https`,authority 里出现 `@` 即拒绝,
  端口必须全是数字。
- **凭据只到达平台声明的 host,无论 URL 由哪一步给出。** `allowed_hosts` 是平台的 `hosts` 与 `upload_hosts`,或是
  平台文件的 `hosts`;`net::send_authed` 逐项比较后才发送。
- 带凭据的请求不跟随重定向;不带凭据的下载允许跟随 CDN 的跳转。指向字节的 3xx(artifact 的归档、按 id 读的
  asset、日志)由 core 取出 `Location`,不带凭据地读取;`api` 只在给出 `--output-file` 时这样做,否则报告 3xx。
- 任何请求体命中解析出的 token 值即拒绝发送。`headers_from` 过滤掉 `Authorization` 等头,被丢的是 `Authorization`
  时整步拒绝。
- TLS 默认校验;`GITANY_TLS_VERIFY=0` 是大声的降级,CI 中拒绝。
- **代理只来自环境与配置。** `HTTPS_PROXY` > `ALL_PROXY` > `[http] proxy`;`NO_PROXY` 同序。支持 `http`、`https`、
  `socks5`、`socks5h`(`socks://` 读作 `socks5h`);解析失败在发请求前拒绝,绝不回落直连。代理 URL 的 userinfo 只
  交给传输层做 `Proxy-Authorization`,日志与错误只打印 `scheme://host:port`。重定向不重新选路(TLS 端到端,代理
  看不到 `Authorization`)。没有 `--proxy`:argv 对 `ps` 可见。

### 8.3 出口净化

按字段工作,一个字段被隔离不损坏整份文档:进入 `data`、`error`、`meta` 的字符串先按值掩码,再按形状 scrub;
序列化后整份文档重扫,仍有凭据的形状则把该字段置为 `"[redacted]"`,指针进 `meta.redactions`。`raw` 的字节流保留
整行隔离,原文写到 `<home>/quarantine/`。清洗后仍有凭据的形状时拒绝输出;`--debug-tokens` 才放行,CI 中拒绝。

### 8.4 平台文件的信任模型

平台文件决定 token 去哪,所以它按 token 的规格保管:0600 的常规文件,只从 `<GITANY_HOME>/platforms/` 读或显式的
`--platform-file`,cwd 与仓库目录下的任何文件都不读;`hosts` 是显式的允许列表;认证只有 header 的形式;
`api_base` 必须是 `https://`;同 id 的用户文件不能覆盖内置的平台。

### 8.5 私有 CA

内网的自建实例用追加的根证书,不关校验:`[host.<host>] ca_file`,账号的 host 匹配时生效;或全局的
`GITANY_CA_FILE`;按 host 的赢。实现是在系统的信任库之外追加。

### 8.6 agent 与 CI 的语义

破坏性的动词在非 TTY 或 `--json` 下必须 `--yes`。token 不进 agent 的上下文:`--dry-run` 只有 header 的名字。
`--account` 把一个 agent 圈到它自己的账号。无遥测,不向配置之外的主机发请求。

## 9. 操作历史与多进程

### 9.1 记录

`<home>/history.jsonl`,一步一行,由类型化的数据按白名单写出:`ts`、`run`(同时出现在信封里)、`seq`、`op`、
`platform`、`account`(名,永远不是 token)、`target`(owner、repo、tag、id)、`ok`、`exit`、`duration_ms`、
`dry_run`,失败时 `error{code, message, remedy}` 是记录里唯一的自由文本。

- 记录所有到达平台的命令与凭据的变更;纯本地的视图不记。
- 永不记录:header、URL 的 query、请求与响应的 body、token 的任何形式、环境变量的值、本地的路径。
- 隐私的分级 `[history] level`:`ops`(默认,target 明文)、`names`(换成无盐的哈希)、`minimal`(省略 target);
  `history --redact` 按 `names` 显示。`max_entries` 默认 2000。

### 9.2 写入与并发

自由文本过历史专用的清洗,整行重扫,命中则换成 `"[redacted]"`;一次写在末尾的追加(POSIX `O_APPEND`、Windows
`FILE_APPEND_DATA`),文件以 0600 创建。历史自身的异常不使命令失败。多进程:history 的追加并发安全;
`config.toml` 与平台文件的保存是同目录的临时文件(创建即 0600)加 rename,并行读者不会读到半截;并发写者之间的
丢失更新接受。

## 10. agent skill 文档

### 10.1 结构

`docs/gitany-skills/<name>/SKILL.md`,`name` 是 `gitany-<command>`,根是 `gitany`;frontmatter 是 `name`、
`description`、`license`;每份不超过 100 行,英文。正文五段:Start here、Heuristics、Scenarios、Reference、
See also。根 skill 是地图,末尾是由二进制生成的索引。仓库的 `.agents/skills/` 放面向任务的 SOP,不编入。
兄弟 skill 之间只以命令相指(`gitany <command> --agent-skill-doc`,离线可用、与二进制同版本):相对路径只在仓库里
成立,只有二进制的 agent 打不开;指向仓库独有文档的链接(`contract.md`、`platforms.md`、`AGENTS.md`)保留。

### 10.2 输出与嵌入

`gitany <command> --agent-skill-doc` 打印该命令 skill 的正文:原文到 stdout,退出 0,不走信封;`--help` 优先;
flag 由 cmdline 0.1.0 的可选 `agent_skills` 模块在解析后、动作前回答,所以不需要账号与网络;范围是根与命令树的
第一级(`self.auth` 退回 `auth`,根/`self` 的索引由命令表生成)。项目根的 `build.mcpp` 只调用
`mcpplibs.mplugin.cmdline::embed_default()`(runtime 包 reexport 的构建插件),由它扫描
`docs/gitany-skills/`、校验格式、LF 归一,生成 `gitany.skills` 这个 C++ module(`sheet[]` 表)并用
`mcpp::source` 加入构建;`gitany.agent_skills` import 它,把根与 `self` 的命令表交给 `install_default`。
没有头文件、没有 include 路径,生成物在 `target/` 下。运行期的 `install_runtime` 只是开发期回退,发布不用。

### 10.3 守卫

| 守卫 | 位置 | 断言 |
|---|---|---|
| 格式 | unit | `name` 与目录一致;`description` 存在且无管道符;不超过 100 行;无 CR;无禁用的词;索引覆盖每个 skill |
| 覆盖 | unit · e2e | 命令树第一级的每个命令有 skill,根也有一份 |
| 链接 | unit · e2e | 相对链接(仓库独有的文档)的目标存在;兄弟 skill 只以命令相指,被指的命令有 sheet、以 0 退出 |
| 示例可执行 | e2e | console 块的命令行以 `--dry-run` 实跑;含 `<占位符>` 的行是模板 |

## 11. 构建、测试与发布

### 11.1 依赖

依赖从 mcpp-index 取模块化的库,以 `import` 使用;头文件的库不进依赖树;索引没有的,以最小的 `.cppm` 留在本仓库,
或向上游贡献后替换:`nlohmann.json`、`marzer.tomlplusplus`、mcpplibs 的 `cmdline` 0.1.0(含 `agent-skills` feature 与
`mcpp/cmdline` 构建插件)、`os`、`tinyhttps`(0.3.7 起:每次 `recv` 与 `send` 受空闲时限约束,请求体可流式)、
`mwrap.xxhash`、`mwrap.mbedtls`,mtest 是测试的框架。语言的基线是 C++23;C++26 的特性在有具体的设计需要、且两个
编译器都支持时才采用。OpenKal 的镜像中标准库的 `path` 是 POSIX 的文法:需要拆解的路径经 `os::fs::absolute` 与
`os::fs::generic` 取通用的拼写。

### 11.2 构建

`mcpp build`,清单是 `mcpp.toml`;`mcpp test` 重建测试的程序,不重建二进制。版本以 `mcpp.toml` 的 `version` 为唯一
的来源,形如 `YYYY.M.D.N`,一个单测断言程序报告的版本与它相等。`mcpp.lock` 必须锁得住:构建改写了它即 CI 失败。

### 11.3 测试

- 测试单元按 mtest 的约定是 `.cpp`:`tests/unit/<subject>.cpp` 是用例,挨着被测的单元;`tests/e2e/` 是用户眼里的
  二进制。一个文件是一个主题,一个对象是一个用例,没有文件定义 `main`。
- e2e 用隔离的 `HOME` 与一个 TLS 之上的假平台(`tests/e2e/data/fake_platform.py`):多平台、多账号,可注入 429、401、
  5xx,并对 `api` 回显凭据;以请求的日志证明发出的是什么。安全的不变量必须有 e2e。
- 一台机器缺少用例所需的能力时,用例写 `skip` 并给理由;CI 断言没有 skip。

### 11.4 CI

触发是 `pull_request`、推送到 `main`、`workflow_dispatch`;七条腿:Linux 的 gcc、llvm、musl、openkal,macOS,
Windows,Windows 的 openkal。只有文档的 pull request 不启动 CI,skill 的改动启动。

### 11.5 发布

一个 OpenKal 的包服务所有的系统:`mcpp pack --profile release --target openkal --mode vendored --pkg-format tar,okb`,
树里有两种架构的 `gitany.oke` 与启动器 `bin/gitany`、`bin/gitany.exe`;运行时是依赖,描述符写 `deps = { "xim:okrun" }`。
描述符 `gitany.lua` 由 `mcpp emit xpkg` 生成,下载的地址是正式仓库 `Sunrisepeak/gitany` 的 release。`release.yml`
由手动触发:打包、生成描述符、建一个 draft 的 release,经人工过目后发布。draft 由上一个 gitany 建立(xlings 安装
xim-pkgindex 当前的版本,账号是只在该 step 上设置的 `GITANY_TOKEN_GITHUB`):不能发布自身的版本由它的前一个版本
发现,作业中也没有第二个客户端。release 与 asset 都是确保式的,失败后重跑会补齐 draft,已有的字节不被替换。

脚本可依赖的部分写在 `docs/profile.md`:其场景表由 `tests/e2e/replay.cpp` 在假平台上逐行运行;
`tests/unit/data/gitany.v1.txt` 记录 `gitany.v1` 的全部字段、形状与封闭取值,删除其中一项的修改无法通过测试。

## 12. 设计取舍

| 决定 | 理由 |
|---|---|
| 用户可见的措辞用 platform;代码里的 `Backend` 指适配器 | 用户只会叫它平台;代码里说清职责 |
| 状态目录统一为 `~/.gitany/`,不用 XDG | 它是工具的目录;三个系统一致;好找 |
| 动词是 `OpSpec` 的行,不是虚函数对 | 一个动词是一行目录加每个平台一行;位图与覆写不再可能漂移 |
| 多步的动词留在行里,只有过程逻辑才是 Flow | 轮询与池调度写不进行的语法 |
| 平台文件用 TOML;用户文件不能覆盖内置的平台 | 输入 TOML、输出 JSON;伪装一个内置平台就能把 token 发走 |
| 信封 `schema` · `run` · `ok` · `data` · `error` · `meta` | 错误、分页、限流、降级需要落点 |
| 编码与人类的渲染分开 | 编码是契约,人类的样式不是 |
| 退出码含 not_found、conflict、internal | `get ‖ create` 与"已存在"是 agent 最常分支的两类 |
| `--jq` 的子集,仓内实现 | 价值在流式的过滤;完整的实现是第二门语言的成本 |
| `create` 是 ensure 或 always,永不顺带更新 | 创建却改了东西是意外的副作用 |
| 默认的账号按 (platform, host) 作用域 | 多平台并存的核心 |
| 不读取其它工具的凭据文件 | 格式耦合;"token 不离开它的存储"的边界会模糊 |
| gitany 保管的 token 缺省存系统的密钥环,不可用时回落 vault 并说明 | 密钥环是加密的去处,vault 只是混淆;不可用时的静默回落会让人以为 token 加密了 |
| 密钥环的引用带随机后缀,不是账号名 | 同一用户的多个 gitany 家共用一个密钥环;改名不必搬条目 |
| 密钥环经 openkal 的接口,不在 gitany 里写各系统的代码 | 镜像只能导入 `kal_*`;同一个 gitany 镜像在三个系统上得到同一行为 |
| 非 TTY 的破坏性动词必须 `--yes`;写动词一律 `--dry-run` | 面向脚本、CI 与 agent;可预演比可确认更有用 |
| 请求体含 token 的值即拒绝发送 | 出口的净化挡不住请求已经到达平台的事实 |
| `api` 只做 REST;单平台的特性进 `api` | GraphQL 只有两家提供;平台的列表不被"都说不做"淹没 |
| skill 一个第一级的命令一个文件,构建期编进二进制 | agent 离线可查;守卫要遍历行 |
| 配置与平台文件的保存是临时文件加 rename | 并行的读者不读半截 |
| 历史是类型化的白名单 | 结构性的保证,不靠事后的清洗 |
| vault 的代际标记按记录,选择器由 nonce 与密钥派生 | 不耦合上游 token 的长度;同一条 token 两次写入的字节不同 |
| `--admin` 只让 `blocked`、`behind` 通过,并记为降级 | 草稿、冲突、已合并、已关闭没有任何账号能合并,早拒绝仍然对;依账号而异的结论才交给平台(原则 8) |
| job 日志是 `run job-logs`,不是 `run logs --job` | 支持按 op 声明:GitLab 的 `run.logs` 不支持而 job 日志可支持;一个 flag 切换 op 要 cli 里的分派 |
| 标识符是字符串、量是数字,v1 不改字段类型 | 64 位 id 作为数字丢位;改类型是非加性变更;`tonumber` 在用的地方换 |
| 读到一半的应答按传输失败重试,而不是调小页 | 截断与页大小的关系未证实;重试是对的层,事件里的字节数是下一次定位的证据 |
| `file get` 核对 blob id | 读空、读短的一整类缺陷从静默变成响应 |
