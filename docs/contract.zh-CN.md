# 输出契约

gitany 打印的每一条回答都是一个文档,在每个平台上都一样。本文件陈述人与机器输出
共同遵守的契约;构建方式见[架构设计](../.agents/docs/architecture.md),脚本所依赖的部分见
[脚本化使用的约定](profile.zh-CN.md),写成可以运行的用例。

## 信封

`--output-format json|ndjson`(`--json` ≡ json)的回答是一个 `gitany.v1` 信封:

| 字段 | 含义 |
|---|---|
| `schema` | 恒为 `gitany.v1` |
| `run` | 本次调用的 id(与 `~/.gitany/history.jsonl` 对得上) |
| `ok` | 回答的真值 |
| `data` | 载荷:该命令声明的形状 |
| `error` | `ok` 为假时:`kind`(`usage`、`config`、`unsupported`、`auth`、`rate_limit`、`remote`、`timeout`、`verify`、`not_found`、`conflict`、`internal`)、`exit`、`http`、`message`、`remedy`、`platform`、`uncertain`、`retry_after`;平台说了令牌缺什么时另有 `permissions`(GitHub:`X-Accepted-GitHub-Permissions` 头的原话) |
| `meta` | `command`、`platform`、`account`、`host`、`target`、`pagination`、`rate_limit`、`degradations`、`redactions`、`duration_ms`、`dry_run` |

`gitany schema <noun.verb>` 以数据形式给出一条命令的回答 schema,每条 json 回答都
对它校验。`--jq EXPR` 过滤信封(jq 子集);`--fields a,b` 投影列表的列
(`--fields list` 列出全部列名)。记录 `tests/unit/data/gitany.v1.txt` 列出 `gitany.v1` 的全部字段、形状与
封闭取值;其中任何一项消失,测试即失败,因此一个名字只在新的 schema 版本中移除。

## 退出码

退出码就是错误的类别;`net::classify` 是 HTTP 状态变成类别的唯一一处。

| 码 | 类别 | 典型原因 |
|---|---|---|
| 0 | ok | |
| 1 | internal | 缺陷 —— 绝不会作为平台回答打印 |
| 2 | usage / config / unsupported | 参数错、缺账号 —— 或平台声明不服务的动词(`kind: "unsupported"`,带平台自己的理由) |
| 3 | auth | token 被拒,或没解析出来 |
| 4 | rate limit | 平台的预算回答了(遵守 Retry-After) |
| 5 | remote / timeout | 平台出错、连接失败,或时限触发(`kind: "timeout"`:`[http] timeout` 的空闲时限,或命令的 `--timeout`) |
| 6 | verify | 读到的 asset 字节与摘要不符;下载失败是 5 或 7,不是 6 |
| 7 | not found | |
| 8 | conflict | 确保式创建的存在拒绝;同名而字节不同的 asset(加 `--replace`);草稿、头已移动或不能合并的 PR;过期的 `--expect-sha` |

## 安全边界

- token 只走请求头,且只发往其账号点名的 host;带 token 的请求绝不跟随重定向。指向字节的重定向
  (artifact 的归档、运行的日志、`api --output-file`)不带凭据地读取。
- `--anonymous` 不发送任何凭据,并记入 `meta.degradations`。
- token 绝不上命令行:stdin、环境变量或 0600 文件。
- 一个人能看到的最多是 token 的末四位 —— `auth list` 与 `auth add` 的回答里是 `***7KxQ`;
  绝不进 JSON 信封,12 位以下的 token 不显示。
- 输出的每个字节都过同一个 fail-closed 净化器:token 按值掩码,凭据形状的残留
  隔离整份输出(`--debug-tokens` 在 CI 中被拒绝)。
- 平台的错误响应体是敌意输入:解析成 kind 与 message,URL 截到 `?` 为止。
- `GITANY_TLS_VERIFY=0` 与 `--allow-query-auth` 是大声降级,写进
  `meta.degradations`;两者在 CI 中都被拒绝。
- 传输层失败的写操作报 `uncertain`,绝不重试。

## Agent 语义

- 每个写动词都有 `--dry-run`:计划发出的请求、头的名字,没有凭据。
- 破坏性动词在 stdin 不是终端时要求 `--yes`;没有任何命令会在无终端时阻塞。
- 限流按账号计:池把计划的步骤摊到多个账号,一个账号的 429 绝不连累另一个账号的
  步骤。
- 每次调用向 `~/.gitany/history.jsonl` 追加一行。
- 时间受两层约束:每一次等待网络受 `[http] timeout`(30 s)约束,整条命令受 `--timeout` 约束(默认不设;CI 中
  不搬运文件的动词为 120 s)。时限触发即 `timeout`,退出码 5,不重试。
