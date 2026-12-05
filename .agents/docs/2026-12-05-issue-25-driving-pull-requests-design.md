---
subject: gitany 驱动大批量 PR 的缺口 —— issue #25 的十五条:成因、逐项方案、交付切分、探针与待评审的决定
status: implemented in 2026.12.5.1(2026-12-05;除 G2 的动词 `pr ready`:它等探针 P2,错误的 remedy 已改;见文末"实现记录")
---

# gitany 驱动大批量 PR 的缺口(issue #25)

来源:[#25](https://github.com/Sunrisepeak/gitany/issues/25)。报告人用 gitany 2026.12.4.1 评审 `openxlings/xim-pkgindex`
约 120 个 open PR 并驱动其 CI,列出 15 条缺口:4 个缺的动词、7 处输出不完整或不一致、4 处错误处理。

设计本身仍只在 [architecture.md](architecture.md):一项实现时,设计的变化随同一个 pull request 写回那里(§5 列出
各项落到哪几节),这里只记方案、证据与状态。每项的写法:现状(证据)→ 方案 → 平台差异 → 落点 → 验证。

## 0. 证据与记号

**未实测不写事实**(architecture.md §1.3.7)。本文的每条事实带出处:

| 记号 | 含义 |
|---|---|
| 【实测】 | 2026-12-05 用已构建的 2026.12.4.1 二进制(隔离 `HOME`,`--anonymous`)或对公开 API 的只读请求取得 |
| 【文档】 | GitHub 的 OpenAPI 描述(`github/rest-api-description`,api.github.com 1.1.4,同日取得)所述,未对服务器发请求证实 |
| 【代码】 | 本仓库 `cbf9bd2` 的源码,带 `文件:行` |
| 【报告】 | issue 报告人所述,未复现 |
| 【待探针】 | 需要凭据或写权限才能测量,见 §4;在此之前只能"以事实拒绝",不近似 |

## 1. 综合分析:十五条的五个成因

十五条不是十五个孤立的缺口。逐条读代码之后,它们落进五类成因;同一类的修法相同,所以 §3 按成因而不是按编号切 PR。

| 类 | 成因 | 条目 | 触犯的原则 |
|---|---|---|---|
| A | **预检把预测当裁决**:客户端在发请求前替平台下结论,而平台才知道调用者是谁 | #1,(#2 的 remedy 指向不存在的路由) | 新:见 §7 D1 的原则 |
| B | **静默的零与空**:平台没给的东西被写成 `0`、`""`、`null`、`none`,没有任何降级记录 | #8 #9 #6 #10 | §1.3.2 Doing less is never silent |
| C | **边界上的两道缝**:重试只覆盖"发送失败",不覆盖"收到一半";`api` 只认 JSON | #13 #12 | §7.4、§3.4 |
| D | **行没写**:动词或字段在目录与平台行里就是没有 | #2 #3 #4 #5 | §4.6 |
| E | **契约没写清,或提示不诚实** | #7 #11 #14 #15 | §5 |

**优先级。** P0 是"答案错了而没人知道":#8 #13 #12 #9。P1 是"工作做不下去":#1 #4 #6 #5 #14。P2:#3 #10 #2 #15。P3 只是文档:#7 #11。

**报告里已经做对的**(不改):缺权限时 `pr comment` 点名所缺的权限与 remedy;破坏性动词非 TTY 无 `--yes` 即拒绝;`file put
--expect-sha` 报冲突而不覆盖;`--account` 逐次切换身份。

## 2. 逐项方案

### G1 · `pr merge --admin`(#1)—— A 类

**现状。** 【代码】`pr merge` 在写之前先读一次 PR(`cli.cppm:741`),按 `merge_state` 判定:`blocked`、`behind` 都是
`Conflict`(退出 8),"nothing was merged",不发请求(`cli.cppm:784`)。`blocked` 是平台对"一个普通调用者"的预测;规则集
允许管理员绕过时,服务器会接受,gitany 却不让请求发出去。【文档】GitHub 的 `PUT …/pulls/{n}/merge` 没有 admin 参数,绕过
由调用者的身份决定;体只有 `commit_title`、`commit_message`、`merge_method`、`sha`;答 405(不能合并)、409(`sha` 与头不符)。
GitHub 的 `merge_fields`(`github.cppm:64`)没有发 `sha`。

**方案。**
- `pr merge --admin`:跳过且**只跳过** `blocked` 与 `behind` 两个预检结论,请求照发,由平台裁决。仍在本地拒绝:已合并、
  已关闭、草稿、冲突(任何账号都合不了,平台答 405)、`--expect-head` 不符。`unknown` 的处理不变(`--wait-mergeable`)。
- 越过预检是降低了安全:写进 `meta.degradations`("admin: merged past the platform's 'blocked' verdict; the platform decided
  for this account"),与匿名、`--allow-query-auth` 同一处理。
- `--expect-head` 同时作为 `sha` 发给平台:预读与写之间的窗口由平台关闭(GitHub 409)。`--admin` 跳过了本地最后一道门,
  这一条尤其要紧。
- 平台:GitHub 服务;GitLab、Gitee、GitCode 以 `ValuesDecl`(§4.3)声明不服务,理由"未实测"。每个平台探针后才打开(P1)。

**落点。** `schema.cppm` 一个选项;`cli.cppm` 一行变量加与 `expect_head` 同类的"只改预检"的例外(`cli.cppm:693`);GitHub
分区的 `merge_fields` 加 `sha`。**前置的 `refactor` PR:** 预检现有约 80 行在 `cli.cppm`,而 §2.3 说 cli 只合成优先级;
`--admin`、`--wait-mergeable`(G6)、`--expect-head` 三个旋钮都作用于它。先把它抽成 `core` 里的纯函数
`merge_gate(pr, opts) → optional<Error>` 加一个轮询函数,行为不变,表驱动单测(状态 × 选项),再做功能。

**验证。** unit:`merge_gate` 的表。e2e:假平台 `blocked` 无 `--admin` → 8 且请求日志里没有 PUT;有 `--admin` → PUT 发出
并带 `sha`,`meta.degradations` 有记录;`conflict` 加 `--admin` 仍是 8。真实:P1。

### G2 · `pr ready [--undo]`(#2)—— D 类,且现有 remedy 是错的

**现状。** 【代码】`pr merge` 对草稿的 remedy 写 "github: POST /pulls/<n>/ready_for_review"(`cli.cppm:761`)。【文档】GitHub
的 REST 描述里**没有这条路由**;`PATCH pulls/{n}` 的体是 `base`、`body`、`maintainer_can_modify`、`state`、`title`,没有 `draft`
(`draft` 只在创建时);创建体有 `draft`。在 GitHub 上切换草稿状态只有 GraphQL(`markPullRequestReadyForReview`、
`convertPullRequestToDraft`,需要 PR 的 `node_id`)【文档,待探针 P2】。【实测】`pr get` 的原始对象有 `node_id`,gitany 的形状里没有。

**方案。**
- **立即(与 G1 同一个 PR 或单独的 `fix`):** 把那句 remedy 改成可行的做法。在动词存在之前,它是一条指向不存在的路由的建议。
- **动词是否晋升,按 §3.1 的名词晋升判据第三条决定**:至少两个内置平台有真实的 API。探针(P2)确认 Gitee/GitCode 的
  `PATCH` 是否收 `draft`(【实测】Gitee 的 PR 对象带 `draft`,更新体未测)与 GitLab 的做法(标题前缀 `Draft:`,还是 `draft` 字段)。
  满足则 `pr ready <n> [--undo]`,语义是 ensure:已是目标状态 → `action: unchanged`,退出 0。
- GitHub 的行是 `steps`(§4.4):读 PR 取 `node_id` → `POST graphql` 的一条**固定**变更。这不是 GraphQL 透传(§1.2 的非目标仍成立),
  但 GraphQL 对错误答 HTTP 200 加 `errors[]`,而 `net::classify` 只看状态码(§5.2)。因此需要一个 OpSpec 原语,如 `fail_on`
  (应答里该指针存在即错误)——这是 §4.2 的设计变更,**独立的 PR,在动词之前**("新原语只在某个内置平台需要时才加",§4.5)。
- 不满足判据则留在 `api`,把配方(`api graphql -f query=…`)写进 `pr` skill。

**建议:先做 P2,再定。** 见 D2。

### G3 · `pr update-branch`(#3)—— D 类

**现状。** 【文档】`PUT repos/{o}/{r}/pulls/{n}/update-branch`,体 `expected_head_sha`(可选),应答 202(异步),错误 422、403。
`OpSet` 现在是 `std::bitset<ops_all.size()+1>`(`model.cppm:240`),加动词没有 64 的上限。

**方案。** `pr update-branch <n> [--expect-head SHA]`:GitHub 一行(`body_fields` 与 merge 同法)。应答 `action: requested`,
`head_sha` 是请求时的值;分支稍后才变,读新 head 用 `pr get`(与 `--expect-head` 衔接:`update-branch` → 读 → `merge --expect-head <新>`)。
支持 `--dry-run`。是否要 `--yes`:建议不要——它加一次提交,不删除什么(D4)。GitLab 的 `merge_requests/:iid/rebase` 是变基而非
合并,语义不同,按"不近似"声明 `unsupported` 并写明理由;Gitee、GitCode 未测,声明 `planned`(同 §7.9 对 GitLab `file` 的先例)。

**落点。** `schema.cppm` 一行,四个分区各一行或一条声明,`pr` skill,测试;`core`、`cli`、`output` 零改动。

### G4 · `run job-logs <job-id>`(#4)—— D 类

**现状。** 【代码】`core::run_logs`(`core.cppm:1703`)已实现"带凭据的首跳拿 302,再不带凭据取 `Location`";`api` 在没有
`--output-file` 时对 3xx 报错并给出该 remedy(`cli.cppm`,`api` 流)——这正是报告人看到的"停在 302"。GitLab 把 `run.logs`
声明为 unsupported,理由"流水线本身没有日志,job 有"(`gitlab.cppm:273`)。【文档】GitHub `GET …/actions/jobs/{job_id}/logs` → 302;
而 run 级的 `…/runs/{id}/logs` 给的是**日志归档**(zip),所以在 GitHub 上 agent 要读文字日志只能走 job 级【待核对:`run logs` 现在如何呈现 zip】。

**方案。** 新动词 `run job-logs <job-id>`(新 op `job_logs`),一行 GET,走与 `run logs` 同一条取字节的路径(原始字节流,无信封,
`--output FILE`)。GitHub 一行;GitLab 一行(`projects/:id/jobs/:id/trace`,期望 200 直出,无跳转【待探针 P4】),并把现有 unsupported
的理由改为指向它;Gitee、GitCode 待探针,先声明 `planned`。job id 来自 `run jobs <run>`。

**为什么是新动词而不是 `run logs --job`。** 支持按 op 声明(§4.3):GitLab 的 `run.logs` 是 unsupported 而 job 日志可支持,同一个 op
无法同时是两者;一个 flag 切换 op 需要 cli 里的分派(像 `release_create` 那样),新动词零分派,`run` 一支里 `put("id", first)` 已经够用。
代价是动词名与 gh 的 `--job` 不同(D3)。

**验证。** e2e:假平台 302 → 请求日志证明第二跳不带凭据(§8.2 的既有不变量必须有 e2e);GitLab 的直出路径。

### G5 · `pr` 补三个字段(#5)—— D 类

**现状。** 【实测】gitany 的 `pr get` 没有 `base_sha`、`head_repo`、`maintainer_can_modify`(`has(…)` 全为 false)。GitHub 的原始对象:
`pr get` 与列表都带 `base.sha`、`head.repo.full_name`;`maintainer_can_modify` **只在 get**(列表没有此键)。Gitee 的列表项带 `base.sha`、
`head.repo.full_name`、`draft`、`mergeable`、`can_merge_check`,没有 maintainer 的键。GitLab 的 MR 有 `allow_collaboration`、
`diff_refs`、`source_project_id`(数字,fork 删除后为 null);匿名取到的那条 `diff_refs.base_sha` 为 null,需带凭据重测。

**方案。** `pr` 形状加三个字段,类 `base`:`base_sha`;`head_repo`(完整名;fork 已删为 null;与 `run.head_repo` 同名同义);
`maintainer_can_modify`(boolean|null;列表为 null,按"平台没说是 null 不是 false",`github.cppm:143` 的注释已有此规则)。
GitHub、Gitee 读 `base.sha` 与 `head.repo.full_name`;GitLab 以 `allow_collaboration` 为 `maintainer_can_modify`,`diff_refs.base_sha`
为 `base_sha`,`head_repo` 只有项目 id 没有名字 → null(不近似);GitCode 待 P5。加性变更,v1 内允许。

**落点。** 行级(`pr_fields`,`github.cppm:145` 与其它三个分区),`output.cppm` 的字段表,`gitany.v1.txt`,`gitany schema`,
`docs/contract.md` 与 `.zh-CN.md`,`pr` skill。

### G6 · mergeability 的等待与"unknown"(#6)—— B 类

**现状。** 【实测】GitHub 的列表路由不返回 `mergeable`、`mergeable_state`(键不存在)→ gitany 列表里 `merge_state` 是 null,不是 `unknown`。
`pr get` 对已合并的 #24 答 `mergeable: null`、`merge_state: unknown`:**`unknown` 不总是"还没算好"**,对非 open 的 PR 它永远不会变。
今天 `get` 已能区分 `unknown` 与 `conflict`——缺的是写下来,以及一个不用自己轮询的办法。

**方案。**
- `pr get --wait-mergeable SECONDS`,与 `pr merge` 的同名选项同一个函数:仅当 `state == open` 且 `merge_state == unknown` 时每 2 s 重读,
  至期限。期限到了**不是错误**:答最后一次读到的,并写 `meta.degradations`("merge_state still unknown after Ns");非 open 的不等。
- 列表不加(N+1 个请求)。契约写明:列表的 `mergeable`、`merge_state` 为 null = 列表路由不说,读 `pr get`;`unknown` = 平台说了
  还没算好(仅 open);`conflict` 才是冲突。

**落点。** 等待循环随 G1 的前置 refactor 进 `core`;`schema.cppm` 给 `pr get` 加选项;契约两种语言;`pr` skill。

### G7 · 数字是字符串(#7)—— E 类

**现状。** 【实测】`number`、`id` 是字符串;`commits`、`files_changed` 是数字。【代码】`Conv::id` 的理由是"64 位的 id 不丢位"
(`model.cppm:359`);`number` 用同一个 conv,形状表写 `string|null`("what the web UI puts in the path")。

**方案。** 保持 v1 的类型,把规则写进契约:**标识符(`id`、`number`、`*_id`)是字符串;量(计数、字节、秒)是数字**。改类型是 v1 内不允许的
非加性变更(§5.1)。`--jq` 已有 `tonumber`【实测:`.data.number|tonumber` → `24`】,契约给出示例。**纯文档,不启动 CI。**
否决项见 §6。

### G8 · >1 MB 的文件 `file get` 静默给出空(#8)—— B 类,P0

**现状。** 【实测】GitHub 对 14.5 MB 的文件(`github/rest-api-description` 的 `api.github.com.json`)默认媒体类型答
`encoding: "none"`、`content: ""`、`size: 14548958`、`sha` 正确。gitany 2026.12.4.1 答 `size: 0`、`text: ""`、`sha` 正确,无降级、无警告——已复现。
用 `Accept: application/vnd.github.raw` 读回了全部 14,548,958 字节,与 `size` 相等。【代码】`content_state`(`core.cppm:1868`)把空 `content`
解码成空字节,`file_get` 以解码后的长度作 `size`。`file put` 按 sha 比较,不依赖字节,不受影响。

**方案。**
1. `size` 取平台所说;不再由解码后的长度推出。
2. 内联内容缺失(`encoding: none`,或 `size > 0` 而内容为空)→ 以同一路由的 raw 媒体类型再读:GitHub 分区的 `file_get` 加一行 `when = "raw"`;
   (实现时发现:传输只对**无凭据**的跳转流式,带凭据的读取整体进内存,所以 GitHub 100 MB 的平台上限同时是内存的上限;设计原稿写的
   "走 `download_to_file` 流式"不成立。)
3. 没有 `-o`:`text` 只在 ≤ 1 MiB(平台自己的内联上限)时给;超过则 `text: null`,`size`、`sha` 是真的,并写
   `meta.degradations`("N bytes: not shown inline; pass -o PATH")。
4. **完整性。** 读到的字节的 git blob id 必须等于平台所说的 `sha`,否则是 verify(退出 6):这一整类"读空、读半"的缺陷从静默变成响应。
   只对 SHA-1(40 位)检查。
5. 平台的上限(GitHub 超过 100 MB 答 `too_large`【文档】)按分类原样报告,remedy 指向 git。

**平台差异。** Gitee、GitCode 对大文件的行为未测(P7);第 4 点对它们同样提供保护。**验证。** unit:blob id 不符 → 6;e2e:假平台对大文件
答 `encoding: none`,断言发出第二个请求、`size` 为平台值、无 `-o` 时有降级记录。

### G9 · 搜索命中的 `repo` 为 null(#9)—— B 类

**现状。** 【实测】GitHub 的 `search/issues` 命中没有 `repository` 键,有 `html_url` 与 `repository_url`;行读 `/repository/full_name`
(`github.cppm:229`),故 `repo: null`,已复现(`search pr`)。Gitee 的命中有 `repository.full_name`(匿名实测);GitLab 已用 `/web_url` 加 `web_repo`。

**方案。** GitHub 的 `search_discussion_fields.repo` 改为 `/html_url` 经 `web_repo`(GitHub 的 code 搜索已是此法),一行。GitCode 的命中形状待凭据探针
(P5;假平台的形状必须跟探针走,§3.1)。**验证。** e2e:假平台按探针形状回 issue 与 PR 命中,断言 `repo`。

### G10 · `run watch` 返回 `conclusion: none`(#10)—— B 类,根因未证实

**现状。** 【代码】`run_state` 把 null 的 conclusion 写成 `none`(`model.cppm:976`);`run_watch`(`core.cppm:1816`)在折叠后的 `status == done`
时再读一次(`run_view`)并返回;`--exit-status` 对 `none` 本就退出 5(`cli.cppm:1041`)。GitHub 的 `conclusion` 是 `text`:平台的词原样透出
(`neutral`、`action_required`、`stale`、`startup_failure` 等【文档】),而 §3.1 写的是封闭集 `success | failure | cancelled | skipped | none`——**设计与实现
不一致**。报告里没有复现步骤;代码里能解释 `done` 加 `none` 的,只有"平台报告完成时尚未写出 conclusion"。

**方案。**
- `run_watch`:`done` 而 `conclusion == none` 时再读至多 3 次、间隔 2 s,再作答;仍是 `none` 就写 `meta.degradations`
  ("run is done; the platform states no conclusion"),不静默。
- 对齐设计与实现:建议改**设计文字**(`conclusion` 是平台的词,`none` 表示平台没说),而不是折叠实现——v1 只加不改,脚本可能已在读 `neutral`
  (`not_passed` 也认 `neutral`,`core.cppm:540`)。见 D7。
- 探针 P6 找出真实原因;若不是上述窗口,另开 issue。

### G11 · `run list` 的 `status` 折叠(#11)—— E 类

文档:`status` 是 run 自己折叠后的阶段(`queued | running | done`),不是任何一个 job 的;要看哪个 job 在等,读 `run view` / `run jobs`。写进 `run` skill
与契约。**纯文档。**

### G12 · `api` 对 2xx 空体报 "not JSON"(#12)—— C 类,P0

**现状。** 【代码】`api` 流对解析失败的体,在 `json`/`ndjson` 下报 `the platform's answer is not JSON`(退出 5)(`cli.cppm:2406`);类型化动词早有同类规则:
"平台以空体应答的写:状态就是答案"(`core.cppm:333`)。【文档】`POST /repos/{o}/{r}/dispatches` 答 204。

**方案。** 2xx 且体为空(仅空白)→ 成功,`data: null`;human 无输出;ndjson 零个 item 加 `end`;raw 零字节。要看状态码用 `--include`;不加 `meta` 新键。
非 2xx 不变(`net::classify`)。**验证。** unit(`api` 的应答处理)、e2e(假平台加一条返回 204 的 `dispatches` 路由)。

### G13 · `run list` 的 `truncated response` 不重试(#13)—— C 类,P0

**现状。** 【代码】`net` 的重试循环只重试 `!out`(发送失败)(`net.cppm:589`、`638`)。`body_complete == false` 是一次"成功"的发送,到 `core::checked`
(`core.cppm:94`)才变成 `truncated response`(退出 5,remedy `retry`)——所以 §7.4 的"幂等请求至多重试 3 次"覆盖不到它。报告人"立刻重试就成功"与此吻合。

**方案。** 幂等且不写文件的请求,`!body_complete` 按传输失败对待:同一个重试循环(≤ 3 次,退避 0.5 s·2ⁿ 加 jitter),`retry` 事件带原因 `truncated` 与已读/声明的
字节数(`-v` 可见);用尽后返回今天的同一个错误。非幂等不变(§7.5,不盲重试)。**不**改分页大小:截断与页大小的关系未证实。
**根因未证实**(对端在大 JSON 中途关连接,或 tinyhttps 的长度/分块处理);事件里的字节数是下一次定位的证据(P8)。

**验证。** unit(`tests/unit/net.cpp` 已有 `body_complete=false` 的用例):假传输先截断后完整 → 一次重试后成功;POST 截断不重试。e2e:假平台注入一次截断。

### G14 · `file put` 对 fork 的 404 提示不对(#14)—— E 类

**现状。** 【代码】`file_put` 写入被拒后只重读文件判断冲突,然后原样返回平台的错误(`core.cppm:1936`),404 的通用 remedy 是 "check the owner/repo/tag"。
【报告】contents 路由不认"允许维护者编辑"(GitHub;未复现,P9)。

**方案。** 写入答 404 → 再做一次 `repo get`。读得到 = 仓库存在而这个账号写不了 → 新错误:`http: 404`,message "owner/repo is readable but this account cannot write
to it through the contents route",remedy 指出"别人的 fork:contents 路由不使用 PR 的 allow-edits-from-maintainers,用 git push;`gitany pr get <n>` 现在给出
`head_repo` 与 `maintainer_can_modify`(G5)"。读不到 → 今天的行为。只在失败路径多一次 GET。"fork"一句是平台事实,放进 `BackendDesc` 的一条事实里,`core` 不带平台词。
`kind` 用 `auth`(3)还是保持 `not_found`(7):D6。

### G15 · `--jq` 的切片(#15)—— E 类

**现状。** 【实测】`--jq '.data[0:2]'` → usage 错误,消息明说切片不在子集内(`query.cppm:268`)。`tonumber`、`first`、`last`、`sort_by` 在。

**方案。** 加 `.[a:b]`、`.[a:]`、`.[:b]`,作用于数组与字符串;负下标从尾部数,越界截断;jq 的取整(起点向下、终点向上);`null` → `null`;字符串按 Unicode 标量
而不是字节。解析器与 `OUTSIDE_SUBSET` 的 `:` 提示一并改;§5.1 的子集清单、契约、`--jq` 的 help 更新。不加 `limit(n; f)`(没人要)。
**验证。** unit(`tests/unit/query.cpp`,表驱动:数组、字符串、负、越界、空、`null`、类型错误)。

## 3. 交付切分

一个 PR 一个关切(AGENTS.md)。顺序按优先级与依赖:

| PR | 内容 | 类型 | 触及 | CI |
|---|---|---|---|---|
| S1 | G13 + G12:传输与 `api` 的诚实 | `fix` | `net`、`cli` 的 `api` 流 | 是 |
| S2 | G8 + G14:`file` 的大文件与 404 | `fix` | `core` 的 file 流、`github` 分区、`BackendDesc` 的一条事实 | 是 |
| S3 | G5 + G9:`pr` 的三个字段与搜索的 `repo` | `feat`/`fix` | 行、`output.cppm` 的字段表(数据)、`gitany.v1.txt` | 是 |
| S4a | `refactor`:`pr merge` 的门与等待进 `core`,行为不变 | `refactor` | `cli` → `core` | 是 |
| S4b | G1 + G6:`--admin`、`sha`、`pr get --wait-mergeable`、修正 draft 的 remedy | `feat` | `schema`、一个分区、测试 | 是 |
| S5 | G3 + G4:`pr update-branch`、`run job-logs` | `feat` | `schema` + 分区 + skill;`core`、`cli`、`output` 零改动 | 是 |
| S6 | G10:`run watch` 的窗口与设计文字对齐 | `fix` | `core` | 是 |
| S7 | G15:`--jq` 切片 | `feat` | `query` | 是 |
| S8 | G7 + G11:契约与 skill 的文字(两种语言) | `docs` | 仅文档 | **否** |
| S9 | G2:`pr ready`,依赖 P2 与 `fail_on` 原语的设计 PR | `feat` | 见 G2 | 是 |

S1、S2 先行(P0)。S3 与 S4 无依赖,可并行。S9 最后,且可能整体换成一条 skill 配方。
"backend 或 verb 的 PR 不得 diff `core`、`cli`、`output`"这条规则针对新增动词与平台:S1、S2、S4、S6 是引擎自己的修复,S3 改的是字段表这份数据;
S5 才是严格意义上的动词 PR,所以它零改动那三处。版本号随最后一个 PR 或单独的 release PR,按 `gitany-publish-release` 的做法,本文不规定。

## 4. 探针(先于实现)

下列需要凭据,写探针要在临时仓库上做,并且需要维护者的同意。账号见 [2026-12-03 补充方案 §0](2026-12-03-gitany-supplementary-optimization-plan.md)。
结果写回假平台 `fake_platform.py` 的形状、本文和 architecture.md。

| 编号 | 测什么 | 决定哪一项 |
|---|---|---|
| P1 | GitHub 受保护分支/规则集:管理员与非管理员对 `blocked`、`behind` 的 PUT merge 各答什么;`sha` 不符是否 409;GitLab、Gitee、GitCode 是否有可比的绕过 | G1 |
| P2 | GitHub GraphQL 的 ready/convert 的答案形状(200 加 `errors[]`);`api graphql` 是否可达,GHES 的路径;Gitee/GitCode 的 `PATCH` 是否收 `draft`;GitLab 的做法 | G2 |
| P3 | `update-branch` 的 202 形状、分支已最新与有冲突时的答案;GitLab `rebase` 的形状;Gitee/GitCode 有无此路由 | G3 |
| P4 | GitHub job 日志的 302 与内容;GitLab `jobs/:id/trace`;Gitee/GitCode 的路由;GitHub run 级日志(zip)现在如何呈现 | G4 |
| P5 | GitLab MR 的 `diff_refs`、`allow_collaboration`(带凭据);GitCode 的 PR 与搜索形状 | G5 G9 |
| P6 | 在一个短 workflow 完成的瞬间,以 1 s 间隔读 `run view`,记录 `(status, conclusion)` 的序列 | G10 |
| P7 | Gitee、GitCode 对 >1 MB 文件的 contents 应答 | G8 |
| P8 | 反复 `run list -L 100 -v`,记录读到的字节与声明的 `Content-Length` | G13 |
| P9 | 一个别人的 fork 上,`file put` 与 `GET repos/{o}/{r}` 各答什么 | G14 |

## 5. 落地时 architecture.md 要改的位置

| 节 | 变化 | 随 |
|---|---|---|
| §1.3 | 新原则:**预检是预测,不是裁决**——本地的门只拒绝"任何账号都做不到"的事,其余交给平台,并给出越过的开关与降级记录 | S4b |
| §3.1 | 动词表加 `pr update-branch`、`pr ready`(若晋升)、`run job-logs`;`pr merge --admin`;`pr get --wait-mergeable`;`conclusion` 的取值改为"平台的词,`none` 表示没说" | S4b S5 S6 |
| §3.4 | `api`:2xx 空体是 `data: null` | S1 |
| §4.2 | (若 G2 走 GraphQL)新原语 `fail_on` | S9 前置 |
| §5.1 | `--jq` 子集加切片;标识符是字符串、量是数字的规则 | S7 S8 |
| §7.4 | 截断的应答按传输失败重试 | S1 |
| §7.9 | `file get` 的大文件、完整性检查、写 404 的判别 | S2 |
| §12 | 取舍表补:`--admin` 只越过 `blocked`/`behind`;`run job-logs` 是新动词而非 `--job` | S4b S5 |

## 6. 被否决的

- **`--admin` 跳过全部检查**(像 `gh pr merge --admin`):草稿、冲突、已合并、已关闭没有任何账号能合并,早拒绝仍然是对的;越过的只应是"依账号而异"的 `blocked`、`behind`。
- **把 `number` 改成 JSON 数字**:`gitany.v1` 内是非加性变更(→ v2);**另加 `number_int` 孪生字段**:同一事实两个名字。
- **`run logs --job ID`**:见 G4。
- **`pr list --wait-mergeable`**:N+1 个请求,而 GitHub 的列表本来就不带这两个键。
- **调小 `run list` 的页大小来躲截断**:截断与页大小的关系未证实;重试才是对的层。
- **GraphQL 透传**:仍是非目标(§1.2);G2 至多是 GitHub 行里的一条固定变更。
- **在 `core` 里写 fork 的措辞**:平台事实进数据(`BackendDesc`),不进引擎。

## 7. 待评审的决定

| 编号 | 决定 | 建议 |
|---|---|---|
| D1 | `--admin` 的名字与范围:只越过 `blocked`/`behind`,记入 `meta.degradations`,并新增原则"预检是预测,不是裁决" | 按 G1 |
| D2 | `pr ready`:先做探针 P2,≥ 2 个平台有真实 API 才晋升;GitHub 的 GraphQL 行需要 `fail_on` 原语的设计 PR。不满足则留在 `api` 加 skill 配方。**无论如何先改错误的 remedy** | 先探针后定 |
| D3 | job 日志:新动词 `run job-logs <job-id>`,而不是 `run logs --job` | 新动词 |
| D4 | `pr update-branch` 不要求 `--yes`(加一次提交,不删除);应答是 `requested`(异步) | 不要求 |
| D5 | #7 保持 v1 的类型,只写规则、给 `tonumber` 的例子,不做 v2 | 保持 |
| D6 | #14 的"可读而不可写":`kind` 用 `auth`(3)还是保持 `not_found`(7) | `auth`:脚本应当换账号或改用 git |
| D7 | #10 的 `conclusion`:改设计文字(平台的词原样,`none` = 没说),不折叠实现;加 3 次再读的窗口 | 改文字 |
| D8 | #8 的内联上限取 1 MiB,超过 `text: null` 加降级记录,并在读到字节后核对 blob id(不符 → 6) | 按 G8 |

## 8. 不在本方案内:凭据存储与系统密钥环

评审材料里另附了 gh 的凭据存储行为(默认系统密钥环,缺密钥环的环境回落明文)。这是另一个关切,且工作大头在上游(`mcpplibs.os`,很可能还有
`openkal`),所以独立成 issue,以后再做:**[#26](https://github.com/Sunrisepeak/gitany/issues/26)**。#26 里有:`--storage auto|keyring|vault`(缺省 `auto`:
有密钥环就用,否则回落到 vault,**回落留记录而不静默**)、对 `mcpplibs.os` 0.4.8 的实测(没有 keyring 模块,也没有相关 issue 或代码)、为什么发布物(OpenKal
镜像)使这件事先是 `openkal` 的改动、一个可移植的 `os::keyring` 接口草案,以及未测量项。与本方案无依赖,不进 S1–S9 的任何一个 PR。

## 9. 实现记录(2026.12.5.1)

一个 pull request,按切片分 commit,每个 commit 带自己的测试;顺序与 §3 的切分一致,S1–S7 + S8,G2 的动词除外。

| 切片 | commit | 验证 |
|---|---|---|
| S1 G13、G12 | `fix(net)`、`fix(api)` | `tests/unit/net.cpp` 两个用例;`replay` 的 204 与截断用例(假平台新增 `CUTONCE`、`CUTALWAYS`) |
| S2 G8、G14 | `fix(file)` | `replay` 的大文件、blob 不符(退出 6)、fork 404(退出 3)三个用例 |
| S3 G5、G9 | `feat(pr)` | `tests/unit/backend.cpp`;`replay` 的 `pr get`/列表用例;假平台的 GitHub 搜索命中改为实测形状 |
| S4 G1、G6 | `feat(pr)`、`fix(platform)` | `tests/unit/core.cpp` 的 `merge_gate` 与 `settle_mergeable` 表;`replay` 的 `--admin`、`--wait-mergeable` 用例 |
| S5 G3、G4 | `feat(pr,run)` | `replay` 两个用例;对真实 GitHub 读了一份 94 KB 的 job 日志 |
| S6 G10 | `fix(run)` | `tests/unit/core.cpp` 的 watch 用例 |
| S7 G15 | `feat(jq)` | `tests/unit/query.cpp` 三个用例 |
| S8 G7、G11 | `docs` | 契约与 skill 的文字,`replay` 的脚本化约定表加了四行 |

**D1–D8 的结果。** D1 照 G1。D2:`pr ready` 的动词未做——探针 P2 需要写权限,而 GitHub 只有 GraphQL;错误的 remedy 已改,`pr` skill 写明
GitHub 的 REST 没有这条路由。D3 新动词 `run job-logs`。D4 `pr update-branch` 不要求 `--yes`。D5 保持类型,契约写了规则。D6 用 `auth`(3)。
D7 改设计文字(§3.1),实现里 GitHub 的 `conclusion` 本来就是平台的词。D8 照 G8,1 MiB。

**实现中发现、同一个 PR 修掉的。**
- `pr merge --wait-mergeable N` 在 2026.12.4.1 的每次真实运行都被"按名拒绝"(`github carries no --wait-mergeable for pr.merge`):选项由流程读,
  没有行读它,而"每个声明的选项要么改变请求要么被拒绝"的检查把它当成了第二种。#25 的 #6 正是以为它能用。现已修,有 e2e。
- GitCode 的 `gitany search` 一直 400:它的搜索页最大 50(51 起 400),gitany 总是要 100。OpSpec 加了 `page_size`(平台文件同名),GitCode 的两个
  搜索行写 50。
- `option_values` 的空 `values` 在平台文件里被解析器拒绝,而"一个词都不服务"正是 `--admin` 要表达的;现允许。
- 重试事件(`-v`)一直接着,但没有原因;现带 `reason`。
- 假平台的 GitHub 搜索命中带了一个 `repository` 对象,而真实的 GitHub 没有——这正是 #9 的测试证明不了什么的原因;现改为实测形状。

**仍欠的探针。** P1(规则集上的管理员绕过)、P2(draft 的 GraphQL 与 Gitee/GitCode/GitLab)、P3(update-branch 的真实答案与已最新的分支)、
P5 的 GitLab 带凭据部分、P6(`done` 而 `none` 的真实原因)、P7、P8、P9:都需要写权限或凭据,实现按"以事实拒绝、不近似"的原则声明了它们。

