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

## 读一份文档

- **标识符是字符串,量是数字。** `id`、`number` 和所有 `*_id` 是 JSON 字符串 —— 平台的 64 位 id 作为数字会丢位,
  PR 的编号是 web 路径里的那个词,不是计数。计数、大小与秒(`commits`、`files_changed`、`size`、`duration_s`、
  `attempt`)是数字。`gitany.v1` 不改任何字段的类型;要换类型就在用的地方换:`--jq '.data.number | tonumber'`。
- **null 是"平台没说",绝不是 false 或 0。** 列表说的比单条少(`pr list` 有 `draft`、两个 commit 与 `head_repo`,
  没有可合并性与 `maintainer_can_modify`)。一份不是全部真相的文档会在 `meta.degradations` 里说:平台只描述而不
  携带的文件(`text: null`,大小与 sha 是平台给的)、等到期限仍没等到、用 `--admin` 放行的一道安全门。
- **`merge_state`** 取 `clean`、`conflict`、`blocked`、`behind`、`draft`、`unstable`、`unknown` 或 `other`。`unknown`
  表示平台还没算出来,而且只有 open 的请求会被算出来(GitHub 对已合并的永远说 `unknown`);`pr get --wait-mergeable S`
  等它。
- **run 的 `status` 与 `conclusion`。** `status` 是 run 自己的阶段,`queued | running | done`,绝不是某个 job 的。
  `conclusion` 在平台说了的地方是平台自己的词,GitLab 与 GitCode 折成 `success`、`failure`、`cancelled`、`skipped`、
  `timed_out`;`none` 是"平台没有说"。
- **没有体的 2xx**(`api` 调用答 204 的 dispatch)是成功,`data` 为 `null`。
- **`--jq`** 读 `.a.b[0]`、`.[]`、切片 `.[1:3]`(数组,或按码点切的字符串)、`|`、`//`、算术、比较、`if`、`try`、
  `reduce`、`[..]`、`{..}`、`@text`、`@json` 与一张固定的内建函数表(缺什么 `gitany --jq` 会按名说)。

## 退出码

退出码就是错误的类别;`net::classify` 是 HTTP 状态变成类别的唯一一处。

| 码 | 类别 | 典型原因 |
|---|---|---|
| 0 | ok | |
| 1 | internal | 缺陷 —— 绝不会作为平台回答打印 |
| 2 | usage / config / unsupported | 参数错、缺账号 —— 或平台声明不服务的动词(`kind: "unsupported"`,带平台自己的理由) |
| 3 | auth | token 被拒,或没解析出来 —— 或该账号不能在那里写(对一个能读的仓库,写入答了 404) |
| 4 | rate limit | 平台的预算回答了(遵守 Retry-After) |
| 5 | remote / timeout | 平台出错、连接失败,或时限触发(`kind: "timeout"`:`[http] timeout` 的空闲时限,或命令的 `--timeout`) |
| 6 | verify | 读到的 asset 字节与摘要不符,或文件的字节不是平台所说的那个 blob;下载失败是 5 或 7,不是 6 |
| 7 | not found | |
| 8 | conflict | 确保式创建的存在拒绝;`member add --on-exists fail` 遇到已是另一个角色的成员;同名而字节不同的 asset(加 `--replace`);草稿、头已移动或不能合并的 PR(`blocked` 与 `behind` 可用 `--admin` 放行,由平台裁决);过期的 `--expect-sha` |

## 安全边界

- token 只走请求头,且只发往其账号点名的 host;带 token 的请求绝不跟随重定向。指向字节的重定向
  (artifact 的归档、运行的日志、`api --output-file`)不带凭据地读取。
- `--anonymous` 不发送任何凭据,并记入 `meta.degradations`。
- 从 stdin 交给 gitany 的 token 存进系统的密钥环(`auth add --storage auto`,缺省),配置里是它条目的引用
  (`token-keyring`);没有密钥环时是 vault 记录,`meta.degradations` 说出为什么。没有密钥环时 `--storage keyring`
  退出 3、什么都不写。`auth list --json` 给出每个 token 的 `storage`(`keyring`、`vault`、`env`、`file`、`plain`),
  密钥环的还给出 `store` 与条目;需要 token 时密钥环读不了是退出 3 并给出绕过的办法,从不换用别处的 token。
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
- 写操作在 `data.action` 里说它做了什么,是 `action` 形状声明的一个过去式的词(`gitany schema <noun.verb>` 列出它们):
  `created`、`updated`、`deleted`、`commented`、`labeled`、`cancelled`、`retried`、`started`、`unchanged` 等。2026.12.6.2 之前,
  `labels`、`repo archive`、`run cancel`、`run retry` 与 `workflow start` 答的是动词自己的名字(没有要重跑的 job 时答
  `nothing to retry`),不在声明的词里。
- 破坏性动词在 stdin 不是终端时要求 `--yes`;没有任何命令会在无终端时阻塞。
- 限流按账号计:池把计划的步骤摊到多个账号,一个账号的 429 绝不连累另一个账号的
  步骤。
- 每次调用向 `~/.gitany/history.jsonl` 追加一行。
- 时间受两层约束:每一次等待网络受 `[http] timeout`(30 s)约束,整条命令受 `--timeout` 约束(默认不设;CI 中
  不搬运文件的动词为 120 s)。时限触发即 `timeout`,退出码 5,不重试。
