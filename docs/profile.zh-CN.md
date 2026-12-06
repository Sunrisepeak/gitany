# 脚本化使用的约定

脚本(CI 作业、发布流水线、agent)调用 gitany 并读取它的回答。本文陈述这类调用方可以依赖的部分:调用方式、
账号、时限、退出码,以及下列场景和每个场景读取的字段。通用的契约见 [`contract.zh-CN.md`](contract.zh-CN.md);
本文是其中脚本所依赖的部分,写成可以运行的用例。

两个测试维持本文的成立。`tests/e2e/replay.cpp` 在每个 CI 平台上,以 GitHub 形状的假平台运行
[场景](#场景)中的每一行,退出码或任一字段不符即失败。`tests/unit/schema.cpp` 把程序的 schema 与记录
`tests/unit/data/gitany.v1.txt` 比较;该记录列出 `gitany.v1` 的全部字段、形状与封闭取值,其中的名字只在新的
schema 版本中移除。

## 调用

- `--json` 在 stdout 上回答一个 `gitany.v1` 信封:`ok`、`error.kind` 与 `error.exit` 是结果,`data` 是回答。
  脚本读取字段,不解析给人看的文本。
- `-R host/owner/repo` 连同 host 指名仓库。不带 host 的 `owner/repo` 按默认账号的平台解析,在有多个平台的机器上
  有歧义。
- stdin 不是终端时,破坏性的动词需要 `--yes`;没有提示会阻塞作业。
- 每个写动词都接受 `--dry-run`:回答是计划中的请求,含 header 的名字,不含凭据。

## 账号

- CI 中,`GITANY_TOKEN_<PLATFORM>`(`GITHUB`、`GITLAB`、`GITEE`、`GITCODE`)即该平台的一个账号;自建实例另设
  `GITANY_HOST_<PLATFORM>`。无需配置文件。设置了 `CI` 变量即 `--ci`:argv 上的令牌与 `--debug-tokens` 被拒绝。
- 只在一个 step 上设置的变量,使令牌不进入不使用它的 step。
- `GITANY_KEYRING=off` 使从 stdin 交给的令牌不进系统的密钥环:存成 vault 记录,并记入 `meta.degradations`。没有桌面
  会话的 runner 本就没有密钥环(`auth add` 会说明);令牌在 job 读不了的密钥环里的账号以退出码 3 停下,并指出
  `GITANY_TOKEN_<PLATFORM>` 这条路。macOS 的钥匙串由用户的家指明:以别的 `HOME` 运行 gitany 的 job 找不到它。
- `--anonymous` 不带凭据读取公开仓库,记入 `meta.degradations`,附平台对未认证客户端的限额(GitHub:每个地址
  每小时 60 次)。写操作由平台拒绝(退出码 3)。

## 时限

- `GITANY_HTTP_TIMEOUT`(`[http] timeout`,默认 30 s)约束每一次等待网络进展的时间;持续有进展的传输不被截断,
  无论总共多久。
- `GITANY_HTTP_RETRIES`(默认 3)是幂等的读在 408、5xx 或连接失败之后的重试次数。写操作不重试;在传输中失败的
  写操作标记为 `uncertain`。
- `--timeout S`(`GITANY_TIMEOUT`)约束整条命令。CI 中,不搬运文件、也不按设计等待的动词默认 120 s;
  `asset upload | download | verify`、`run logs | download | watch` 与 `pr merge` 在 CI 中没有默认时限。
- 时限触发时回答 `error.kind = "timeout"`,退出码 5,不重试。

## 退出码

| 退出码 | 含义 | 脚本的处理 |
|---|---|---|
| 0 | 完成 | 继续 |
| 2 | 用法、配置,或平台不提供的动词(`unsupported`) | 修正调用 |
| 3 | 凭据被拒绝或缺失 | 修正账号 |
| 4 | 平台的限额(`error.retry_after`) | 等待,或换一个账号 |
| 5 | 平台出错、连接失败,或时限触发(`timeout`) | 稍后重试,`uncertain` 时除外 |
| 6 | asset 的字节与期望的摘要不符 | 停止:字节是错的 |
| 7 | 不存在 | 创建它,或停止 |
| 8 | 冲突:对象已存在、同名而字节不同、`--expect-sha` 已过期 | 读 remedy |

下载失败(404、连接中断)是 7 或 5,不是 6:只有读到的字节才参与比较。

## 确保式的写

- `release create` 把已存在的 release 报告为 `found`(`--on-exists skip`,默认),或以 8 失败
  (`--on-exists fail`)。在 GitCode 上,没有说明的 release 以其 tag 作为说明创建:平台拒绝空的说明。
- `asset upload` 上传缺少的文件,相同的字节报告为 `unchanged`,同名而字节不同时拒绝(8),除非给出
  `--replace`。release 的全部 asset 都被读取,无论分多少页。
- `file put PATH --from FILE -m MESSAGE` 创建文件;相同的字节报告为 `unchanged`,不产生提交。替换时以
  `--expect-sha` 指名被替换的 blob;过期的 sha 在每个平台上都是 8。
- `member add USER --role R` 先读:相同的角色报告为 `unchanged`,不发送;另一个角色报告为 `updated`
  (`--on-exists update`,默认)、保留(`skip`)或以 8 冲突(`fail`);没有权限的人报告为 `invited`。
  `member remove USER` 对不是成员的人报告为 `absent`,对来自团队或组织的角色报告为 `inherited`,不发送。
- `mirror --plan FILE` 执行一份 release 与 asset 的计划;每一步的 `result` 取 `uploaded`、`unchanged`、
  `replaced`、`verified`、`ensured`、`exists`、`conflict`、`failed`、`skipped`、`planned` 之一。`--verify`
  只读:检查每个 release 存在、每个 asset 与其摘要相符,对仍返回旧对象的 CDN 重读不符的 asset。

## 场景

每一行是脚本运行的一条命令、它得到的退出码,以及它读取的回答字段(数组每个元素的字段写作 `data[].name`)。
各行按顺序以 `gitany --json <command>` 在假平台上运行,所在目录中有 `a.tar.gz`(假平台的 asset)、
`b.tar.gz`、`pointer.json`、`manifest.json`(`a.tar.gz` 的摘要)与 `plan.json`(`v1` 上 `a.tar.gz` 的
`--verify` 计划)。

| exit | command | fields |
|---|---|---|
| 0 | `release get --latest -R o/r` | `data.tag` `data.id` `data.url` `data.published_at` |
| 0 | `release get v1 -R o/r` | `data.tag` `data.draft` `data.prerelease` `data.body` |
| 0 | `release create v1 -R o/r` | `data.action` |
| 8 | `release create v1 -R o/r --on-exists fail` | `error.kind` `error.remedy` |
| 0 | `release create v2 -R o/r -n v2 -b notes --target main` | `data.action` `data.tag` |
| 0 | `release create v3 -R o/r --dry-run` | `data[].method` `data[].url` `data[].header_names` |
| 7 | `release get v404 -R o/r` | `error.kind` `error.http` |
| 2 | `release get v1 --latest -R o/r` | `error.kind` `error.message` |
| 0 | `asset list -T v1 -R o/r` | `data[].name` `data[].size` `data[].digest` `data[].url` |
| 0 | `asset verify -T v1 -R o/r --manifest manifest.json` | `data.ok` `data.rows[].file` `data.rows[].match` `data.rows[].actual` |
| 0 | `asset download a.tar.gz -T v1 -R o/r -o got.tar.gz` | `data.action` `data.bytes` `data.out` |
| 0 | `asset upload b.tar.gz -T v1 -R o/r` | `data[].file` `data[].bytes` `data[].url` |
| 0 | `mirror --plan plan.json --verify` | `data.steps[].op` `data.steps[].result` `data.steps[].ok` |
| 0 | `file put profile/pointer.json -R o/r --from pointer.json -m pointer` | `data.action` `data.sha` `data.commit` |
| 0 | `file put profile/pointer.json -R o/r --from pointer.json -m pointer` | `data.action` `data.sha` |
| 0 | `file get profile/pointer.json -R o/r` | `data.sha` `data.text` `data.size` |
| 0 | `run list -R o/r --event push` | `data[].id` `data[].status` `data[].conclusion` `data[].event` `data[].head_repo` `data[].sha` `data[].workflow_path` `data[].attempt` `data[].duration_s` |
| 0 | `run view 4242 -R o/r` | `data.status` `data.conclusion` `data.jobs[].name` `data.jobs[].conclusion` |
| 0 | `run watch 4242 -R o/r --interval 1 --exit-status` | `data.status` `data.conclusion` |
| 0 | `run artifacts 4242 -R o/r` | `data[].id` `data[].name` `data[].digest` `data[].expired` |
| 0 | `run download 4242 -R o/r -n dist -D artifacts` | `data[].file` `data[].bytes` `data[].sha256` |
| 0 | `pr get 12 -R o/r` | `data.number` `data.state` `data.head_sha` `data.base_sha` `data.head_repo` `data.maintainer_can_modify` `data.merge_state` |
| 0 | `pr update-branch 12 -R o/r` | `data.action` `data.number` |
| 8 | `pr merge 20 -R o/r --yes` | `error.kind` `error.remedy` |
| 0 | `pr merge 12 -R o/r --yes` | `data.action` |
| 0 | `issue list -R o/r --label bug` | `data[].number` `data[].title` `data[].labels` |
| 0 | `issue create -R o/r -t mirror-failed -l mirror-failed` | `data.action` `data.number` |
