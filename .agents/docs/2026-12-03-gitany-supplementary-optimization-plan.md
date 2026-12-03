---
subject: gitany 补充优化方案 —— 命令面的顺序与分组、cmdline 的分组能力、xim 包的补全注册、一次真实任务暴露的通用语义缺口
status: in-progress(2026-12-03;随实现逐项更新:一项落地即写明验证;全部落地后改 status 为 done)
---

# gitany 补充优化方案

一份随实现更新的清单。每一项都来自 2026-12-03 的一次真实任务:修复并发布 2026.12.3.2、把它加进
xim-pkgindex、在本机装好,以及这之后对 help、skill、令牌提示和补全的四次讨论;任务里的 GitHub 操作全部
改用 gitany 完成,做不下来的才退回 `gh`,每一次退回都是这里的一条。

设计本身仍只在 [architecture.md](architecture.md):一项实现时,设计的变化随同一个 pull request 写回那里,
这里只记方案与状态。每项的写法相同:场景 → 问题(证据)→ 方案(通用语义、平台差异、架构落点)→ 验证。

**落地方式(2026-12-03 定)。** 这一轮全部进一个 pull request(Sunrisepeak/gitany#10),按 commit 做
checkpoint,最后一个 commit 带版本号 `2026.12.3.3`,所以它同时是 release PR。此前已单独合并的 #4、#5、#8
保持不变。

## 0. 原则

- **以真实场景为准,不以别的工具为对标。** 收录的是这次任务里真用到的操作和真撞到的问题。
- **动词语义跨平台不变。** 一个动词先有中立的名字和一份归一后的输出;平台有没有、叫什么,是适配器里的行
  和支持表的数据(architecture.md §3.1、§4.3),不进 `core`、`cli`、`output`。
- **目录是唯一的事实源。** 顺序、分组、每个动词的选项都写在 `schema.cppm` 的目录里;help、无动词时的提示、
  根 skill 的索引、补全读同一份数据。
- **声称要有凭据。** 一个平台的行为由探测记录或能抓住回归的 e2e 证明;假平台的形状必须跟着真实探测走。
  2026-12-03 之后,四个平台都有可用的凭据(GitHub 的 `speak-agent` 只读、`speak-agent-all` 可写,GitCode 的
  `xlings-res`,Gitee 的 `sunrisepeak-gitee`),新的平台声明一律先探测。

## 1. 命令面:一个顺序,四个分组,启发式引导

**场景。** 人第一次打开 `gitany --help` 要知道从哪儿开始;agent 读根 skill 的索引挑命令;两边的顺序还应当一样。

**问题。** 同一组 23 个命令有三套顺序(help 里 `completion` 第一、其余按声明顺序;无子命令的报错按声明顺序;
根索引按字母序)。`gitany issue` 与 `gitany issue view 743` 都打印根一级的命令,拼错的动词不被点名。

**方案。** 分组是 `schema::command_groups` 一张表;四个分组,组内字母序:

| 分组 | 命令 |
|---|---|
| START HERE | auth · config |
| COMMON COMMANDS | asset · branch · commit · issue · label · milestone · pr · release · repo · run · search · tag · workflow |
| PLATFORMS AND AGENTS | api · mirror · platforms · schema |
| OTHER COMMANDS | alias · completion · history · version |

help(cmdline 0.0.7 的分组与尾注 EXAMPLES / LEARN MORE)、裸运行的报错、根索引、补全的候选都读这张表。
裸命令回答它自己的动词;拼错的动词被点名(`'view' is not a verb of issue: its verbs are …`)。

**被否决的。** 纯字母序(`auth` 排第四)。把 COMMON 再拆成四组:细分不改可找性,却每次新增命令都要多做一个归属决定。

**已落地(PR #10 `3919948`)。** 验证:`tests/e2e/cli.cpp` 断言 help 的四个标题与 EXAMPLES、LEARN MORE 的次序、
组内字母序、裸运行的分组提示、`gitany issue` / `gitany auth` / 拼错的动词三种回答;`tests/unit/skills.cpp`
断言每个命令有分组、每个分组有 sheet、根索引按这张表的顺序。

> 2026-12-03 晚更新:根 help 的方向改为**两组、一层**(`SUBCOMMANDS` / `SELF MANAGEMENT`),每个命令一句话;
> 见 [agent CLI ecosystem design](2026-12-03-agent-cli-ecosystem-design.md) §9。F 落地后本节四组被取代,
> 届时把本节 status 改成指向 §9,不要保留两份当前方案。

## 2. cmdline 0.0.7:分组与顺序

**已完成(2026-12-03)。** mcpplibs/cmdline#15 合并为 `e7760f47`(squash),标签 `v0.0.7`,GitHub release `0.0.7`;
CN 镜像 `mcpp-res/cmdline` 的 release `0.0.7` 与资产 `cmdline-0.0.7.tar.gz` 用 gitany 做(`xlings-res`:
`release create`、`asset upload`),下载回来与 GitHub 归档同一 sha256(`2e998d70…`);mcpplibs/mcpp-index#974 合并
(`bcf6e275`):三个平台各一段,`tests/examples/cmdline` 升到 0.0.7 并断言分组的次序。本地:`lua5.4` 的六个
描述符 lint 全过;`bash tests/run_members.sh cmdline` → `cmdline: ok`。gitany 取 0.0.7 并重新推导 lock
(PR #10 `3919948`;gnu、musl、openkal 三条腿由本地真实构建得出,macOS 与 Windows 两条腿的 target 按上一次的做法写进同一条目,CI 的每条腿验证 lock 不变)。

## 3. skill 的 See also 放命令

**问题。** skill 里指向兄弟 skill 的是相对路径(`[config](../gitany-config/SKILL.md)`),只在仓库的
`docs/agent-skills/` 下成立:只有二进制的 agent 打不开,去仓库取到的是 `main` 上的版本。

**已落地(PR #10;2026-12-03 在 `2336f95` 上数得 177 处兄弟 skill 链接,另有 3 处指向根 skill)。** 全部改成 `gitany <command> --agent-skill-doc`
(带动词短语的那 8 处写成 `` `pr get` → `gitany pr --agent-skill-doc` ``);指向仓库独有文档的链接保留
(`contract.md`、`platforms.md`、`AGENTS.md`)。守卫:单测断言没有兄弟路径、每个被指的命令都有 sheet;e2e 把每个
sheet 里写到的 `gitany <cmd> --agent-skill-doc` 都跑一遍,以 0 退出。守卫一上线就抓到两处根索引原样打印、
却跑不通的命令(见 G18)。代价:GitHub 上这几行不再是可点链接。

## 4. 粘贴令牌时显示 `***末四位`

**问题。** `auth add`、`auth rotate` 在终端里要人粘贴令牌,粘贴之后屏幕上什么都没有。

**已落地(PR #10)。** 提示语换行后,下一行是令牌的影子:从第一个字符起 `***`,满 12 位起 `***末四位`
(`config::token_hint_of`,与 `auth list` 同一条规则);用回车加空格重画,不用转义序列,单独一行免得窄终端下
错位。不变量从"屏幕与滚动缓冲不留任何东西"变成"留末四位"。验证:`tests/e2e/data/pty_run.py`(python 的 pty)
驱动真实终端——令牌全值不在终端的输出里、Backspace 退到 12 位以内提示消失、Ctrl-C 之后 termios 与开始前一致。

## 5. 测试留下的临时目录

**已落地(PR #10)。** `tests/e2e/skills.cpp` 的 `rehearsal_dir()` 每次调用建一个目录、从不删除(一次全量测试后
68 个),名字用秒级时间戳。现在登记在案、进程结束时删除,名字用 `steady_clock` 的计数加序号。验证:一次全量
测试后 `ls /tmp/gitany-skills-*` 为空。

## 6. 真实任务暴露的缺口

"平台差异"一栏只写已经探测到的;标"待探测"的要先拿凭据探一次再写行。

| # | 场景(本次任务) | 问题与证据 | 通用语义与方案 | 平台差异(实测日期) | 状态 |
|---|---|---|---|---|---|
| G1 | 查一个包的条目被哪些 PR 改过 | GitHub 的搜索答 `{total_count, incomplete_results, items}`,行读不到 | 行读 `/items`;假平台改成真实的对象形状 | GitHub:对象带 `items`;GitCode:数组,`search/code` 404 | 已合并(#4,`12222e9`) |
| G2 | 读 issue、PR 的正文来引用它 | `get` 与 `list` 都没有 `body`、`labels`、`head_sha` | 四个名词共用一份行 | 标签:前三家是带 `name` 的对象数组,GitLab 是字符串;正文 `body`(GitLab `description`);头提交 `head.sha`(GitLab `sha`) | 已合并(#8,`a14f8bb`) |
| G3 | 一次 CI 失败,要知道是哪个 job;按 commit 找运行;只重跑失败的 | `run view` 只有运行一级;`run list` 没有过滤;`run retry` 重跑整个运行 | `run view` 带 `jobs[]`、`run jobs`;`run list --workflow/--branch/--sha`,平台不认的过滤按行拒绝;`run retry --failed`:没通过的 job(`status: done` 且结论不是 success、skipped、neutral)再跑一遍,都通过时什么都不发(`action: nothing to retry`) | GitHub(2026-12-03):`actions/runs/{id}/jobs`、`branch` 与 `head_sha`、workflow 自己的路由、`rerun-failed-jobs` 一个请求。GitLab:`pipelines/{id}/jobs`、`ref`/`sha`、没有 workflow 实体、逐 job `jobs/{job}/retry`。GitCode:actions 在 `/api/v8`,`runs/{id}/jobs`,`workflow_name`/`branch` 过滤而 `head_sha` 被忽略,`retry` 带 job id 数组。Gitee:带凭据探测 `actions/runs` 对 GET 答 405、`actions/jobs` 404,账号下的仓库没有 `.workflow` → 仍 planned | 已落地(PR #10 `2336f95`) |
| G4 | 按仓库的约定合并一个 PR | `pr merge` 的体是固定的,不能选 squash,不能钉住 head | `--method` 的词是支持表的数据;`--expect-head` 先读后合并;`--subject`/`--body` 命名合并落地的提交(GitHub 的 `commit_title`/`commit_message`,GitLab 的 `squash_commit_message`/`merge_commit_message`;两者都不声明它的平台按名拒绝);只有合并这类体全可选的动词在没有给任何成员时发送空体(行上的 `body_optional`),其余动词照旧拒绝“没有可写的东西” | GitHub 三种;GitLab 有 squash、没有 rebase 合并;Gitee、GitCode 只写 merge(未实测:合并是终态) | 已落地(`a52ff89`) |
| G5 | 手动触发发布流水线并传输入 | `workflow start` 只有 `<id> --ref` | `key=value` 位置参数进 `inputs` | GitHub:`workflow_dispatch` 的 inputs。GitLab、Gitee:声明不支持。GitCode:文档里有 `actions/workflows/{id}/dispatches`(/api/v8,体是 `ref` 与一个 `inputs` 对象),未实测、行未写,声明仍为 planned 并写明原因 | GitHub 已落地(`a52ff89`);GitCode 待做 |
| G6 | 等 PR 的 CI 跑完并知道各项结果 | 没有读检查结果的动词 | `commit checks <sha>`:`check[]`(name、status、conclusion、url、两个时间),运行的那套词表 | GitHub:`commits/{ref}/check-runs`(`check_suite_latest=true`),再并上 `commits/{ref}/status` 的 `statuses`(没有上下文报告时是 `{state: pending, total_count: 0, statuses: []}`)。GitLab:只有 commit statuses,匿名答 401 → planned。GitCode:v5 与 v8 都 404 Route Not Found → unsupported。Gitee:`check-runs` 对匿名答空列表,`status` 404 → planned | GitHub 已落地(`2336f95`) |
| G7 | 提 issue 时打标签 | `issue create` 没有 `--label`,`issue` 没有 `labels` | `issue labels -l a,b`;`issue create --labels` | 四个平台 | 已落地(`a52ff89`) |
| G8 | 发布 draft 并标为 latest | `release edit` 没有 `--latest` | `--latest true\|false` | GitHub `make_latest`;其余按名拒绝 | 已落地(`a52ff89`) |
| G9 | 名词后面没写动词,或动词拼错 | 都打印根一级的 23 个命令,拼错的不点名 | 提示落在被点名的那一级 | 与平台无关 | 已落地(`3919948`) |
| G10 | 人读一个对象 | `get` 是按键名字母序的字段表 | 标题在前,其余按表的次序,空一行写正文 | 与平台无关 | 已合并(#8) |
| G11 | 按 author、head、base 筛 PR | `pr list` 只有 `--state` | `--author`、`--head`、`--base` | 待核对 | 可选,未做 |
| G12 | 令牌被拒时知道该补哪项权限 | `403: Resource not accessible by personal access token`,remedy 让人看 `auth test`,而它只显示登录名 | 平台事实进注册表(`permissions_header`);403 时 `error.permissions` 带平台的原话,remedy 写"缺哪一项" | GitHub:`X-Accepted-GitHub-Permissions`(403 与 2xx 都带);其余平台待探测,不声明就不带 | 已落地;实测(真实只读令牌):`remedy: the token lacks Issues (write): add them to the token, then gitany auth test <account>`。`auth test` 对 fine-grained 令牌仍报不出权限(GitHub 不给列权限的接口),只能在被拒时得知 |
| G13 | 用 `auth token <名字>` 取令牌 | 位置参数不被接受,同一组的 `auth test` 认 | 两个动词取名字的方式一致 | 与平台无关 | 已落地 |
| G14 | 匿名读公开仓库 | 没有账号就不发请求,探测 GitLab 形状时退回了 curl | 没有账号时平台的匿名只读请求照发,不带 Authorization,记进 `degradations` | 四个平台的公开读都接受匿名(GitHub 限速更严) | 待做 |
| G15 | 在指定的提交上建标签并发 release | `release create` 没有 `--target` | `--target <commit\|branch>` | GitHub、GitCode、Gitee `target_commitish`;GitLab release 的 `commit` | 已落地(`a52ff89`) |
| G16 | 读一个 release 的资产 | GitCode 上把平台自己打的源码包与上传的资产列在一起 | 没有 size 的条目标 `source: true` 或不列 | GitCode 这样 | 待做 |
| G17 | 够不到另一个版本的 API | GitCode 的 actions 在 `/api/v8`,base 是 `/api/v5`;`api ../v8/…` 答 404 | 以 `//` 开头的路径从 host 的根读起(`gitany api //api/v8/…`,行同理);单个 `/` 保持相对 base,不变 | GitCode 这样 | 已落地(`2336f95`) |
| G18 | 根索引原样打印的命令跑不起来 | `gitany api --agent-skill-doc` 报 `required argument 'endpoint' missing`(解析器先要必填参数);`gitany completion --agent-skill-doc` 被补全机制接走 | api 的 endpoint 改由 flow 报缺(sheet 先答);completion 的 sheet 在解析前回答 | 与平台无关 | 已落地;守卫:e2e 对每个 sheet 写到的 `gitany <cmd> --agent-skill-doc` 都跑一遍 |
| G19 | 读一个失败 job 的日志 | GitHub 的 `actions/jobs/{id}/logs` 答 302 到签名 URL;gitany 不带凭据跟随重定向(§8.2 的正确行为),`api` 同样读不到;本次三次退回 `gh run view --log` | 只读的 GET 遇到指向另一 host 的 3xx 时不带凭据跟随一次(与资产下载的 CDN hop 同一机制),记进 `degradations` | GitHub 这样 | 待做 |
| G20 | clang 收下、gcc 拒绝的行 | write verbs 的首轮 CI:gcc 与 musl 两条腿红,七行的 designator 不按声明顺序(`-Wreorder-init-list` 在 clang 只是告警,构建成功时 mcpp 不打印告警;`mcpp.toml` 的 cxxflags 不能按编译器区分,gcc 不认这个 `-Werror=`) | 七行改正;规则写在 `OpSpec` 处 | — | 已落地(`267ba37`);本地拦不住这一点,记给 mcpp |
| G21 | Gitee 上列出个人的仓库 | `repo list -R gitee.com/<user>/<repo>` 走 `orgs/{owner}/repos`,答 404 Group(2026-12-03 实测) | 个人的仓库在 `users/{login}/repos`(待探测确认) | Gitee | 待做 |
| G22 | Windows 腿的 e2e 编译失败 | MSVC 的 STL 上 `json == string_view` 有歧义(replay.cpp,`2336f95` 的 CI) | 测试里按字符串比较 | — | 已落地 |
| G23 | Gitee 的 `label list` 没有分页参数 | v5 的这个操作不声明 `per_page`/`page`(2026-12-03 核对),`--limit` 只在本地裁剪;表驱动的 e2e 因此对"平台不分页的列表"放行 `--limit`/`--page`,并写明理由 | 平台事实记在行与测试里,行为不变 | Gitee | 已记录 |

**验证的约定。** 每条一个用例:单测断言目录里的选项与各平台的行;e2e 以假平台的请求日志证明发出的是什么;
平台形状由探测证明(本表"平台差异"一栏即探测记录的摘要,不含凭据)。

## 7. xim 包:`config()` 里注册补全

**问题。** gitany 的 xpkg 装完之后 `gitany <TAB>` 没有反应;index 里已有共用的模块 `libs/shell_profile.lua`
(`xim.pkgindex.shell_profile`),`register_completion{ name, bin, args }` 替包生成、校验、放置四个 shell 的脚本。

**方案。** 配方里 `config()` 调一次 `register_completion`,`uninstall()` 调 `unregister_completion`;import 写在
钩子里面(卸载时配方是快照,顶层 import 会得到静默的空实现,openxlings/xlings#743)。gitany 与 mcpp 不同的一点:
程序是 ok 镜像,启动器 `bin/gitany` 靠 PATH 上的 `okrun`;钩子按路径点名两边:`pkginfo.dep_install_dir("xim:okrun")`
下的 `bin/okrun`,镜像取 `lib/<arch>/gitany.oke`。

**已在隔离的 home 里验证(2026-12-03,xlings 2026.11.23.1,Linux x86_64)。** `register_completion -> true`;
bash 里 `complete -p gitany` 有定义,`gitany au<TAB>` → `auth`,`gitany config <TAB>` → `get set list`;fish 同;
卸载后块与脚本都没有了。过程中的事实:钩子里 `os.setenv` 改的 PATH 到不了子进程;`os.arch` 等不存在,架构用
`uname -m` 判;钩子里任何异常都会让安装失败。限制:xlings 升级重写 profile 时块会丢(`--reconfig` 补回,
openxlings/xlings#744);用户的 shell 要 source xlings 的 profile 补全才生效。Windows、ARM64、PowerShell 未测。

**状态。** 方案已验证,配方待做(随 2026.12.3.3 的条目一起)。

## 8. 发布与生态

1. 顺序:cmdline 0.0.7(§2,已完成)→ PR #10(一个 PR,§1、§3–§5、§6 里已落地的各项,按 commit 做 checkpoint,
   最后带版本 `2026.12.3.3`,即 release PR)→ 发布 → CN 镜像 → xim-pkgindex 的新版本条目(§7)→ 本机升级。
2. 设计的变化随 PR #10 写回 architecture.md(已写:§3.1 的目录与输出、§3.4 的 `//`、§4.2 的 `{?k=v}` 与
   `Conv`、§8.1 的四个 header 形式)。
3. 发布说明:模板里有一句 "with the .okso they link",v2026.12.3.1、v2026.12.3.2 都是发布前手改的。已改:模板只写
   包的那段(与两次已发布的说明相同),"这一版改了什么"从树的 `docs/release-notes/<version>.md` 读(draft 的 job
   为此加了一步 sparse checkout);本版的那份(中英)已写好。
4. CN 镜像用 gitany 自己做(`release create` + `asset upload`,gitcode 的 `xlings-res` 账号)。
5. 验收:xim-pkgindex 那个 PR 从 `pr create`、等 CI(`run list --sha`、`commit checks`)、`pr merge` 到发布后的
   `release edit`、本机 `xlings update` 与升级,全程只用 gitany;不得不退回 `gh` 的地方记在 §11。
6. 版本号的机械步骤(本次走通):三处一起改——`mcpp.toml` 的 `version`、`src/cli.cppm` 的 `version` 常量、`mcpp.lock`
   里两个 `mcpplibs.os` 条目(键名随程序 id 变,`programs` 行写新版本;targets 由本地 `mcpp build`、
   `--target x86_64-linux-musl`、`--target x86_64-openkal` 得出 gnu/musl/openkal,macOS 与 Windows 沿用上一次的条目)。
   验证:三条腿的二进制都报 `2026.12.3.3`,再跑一次构建 lock 不再变动。

## 9. 默认取值,可改

- 分组的名字与归属(§1)。
- 版本号:cmdline `0.0.7`;gitany `2026.12.3.3`。
- 令牌提示:12 位以内不显示末四位(四位就是一个短秘密的全部)。

## 10. 更新记录

- 2026-12-03:建立。证据来自当天的任务:三套顺序的实测、`search` 在 GitHub 上的失败、`issue get` 的 schema、
  `pr merge` 的 dry-run、隔离 home 里的补全注册。
- 2026-12-03(晚):§2 完成;G1、G2、G10 落为 #4、#8;另有不在计划里的修复 #5(`tests/e2e/cli.cpp` 的
  `clean_env()` 给每次运行独立的 HOME);新增 G12–G16;§11 记每一次退回 gh 的操作。
- 2026-12-03(夜):按决定改为一个 PR(#10)按 commit 做 checkpoint。G3–G9、G12、G13、G15、G17、G18、G20、G22
  落地;§1、§3、§4、§5 落地;用三个凭据实测了 Gitee 的 header 形式(`Authorization: token` → 200,匿名 401,
  四个平台的 header 全部已验证)、GitCode 的 actions(v8)、GitHub 的 jobs 与 checks、GitLab 的 jobs;新增
  G17–G22 与 G5 的 GitCode 一栏。
- 2026-12-03(深夜):`speak-agent-all` 验证可写,之后的 GitHub 写操作走它;发布说明模板已改。
- 2026-12-03(深夜,二):版本 `2026.12.3.3` 的三处改动与 lock 的两个条目落地(三条本地腿构建得出,macOS/Windows 沿用);
  发布说明改为读 `docs/release-notes/<version>.md`,本版那份写好;本文件按自查改正:链接数(177+3)、lock 的腿、
  说明的机制,新增 G23 与 §12。

## 11. 执行记录:哪些操作经了别的东西,为什么

规则是 GitHub 上的操作都走 gitany:`speak-agent` 读,`speak-agent-all` 写(2026-12-03 深夜起)。`speak-agent` 是一枚
fine-grained 令牌(2027-03-02 过期),对四个仓库都是协作者,但权限只读:每一次写都被拒,`X-Accepted-GitHub-Permissions`
逐个写明要 `issues=write`、`pull_requests=write`、`contents=write`、`workflows=write`(gitany 的 remedy 现在直接说出
缺的那一项,G12)。`speak-agent-all` 同名登录、另一枚令牌:对已合并的 PR #8 再发一次 `pr merge`(平台本就会拒绝,
什么都没改)——`speak-agent` 答 403 `contents=write`,`speak-agent-all` 通过。它之前的写操作经了 gh,逐笔记在下表。

| 操作 | 经了什么 | gitany 这边缺什么 |
|---|---|---|
| 读:issue、PR、release、run、check-runs、search、jobs 的探测 | gitany(`speak-agent`) | — |
| cmdline#15 建、squash 合并;`v0.0.7` 标签;release `0.0.7`;mcpp-index#974 | gh;标签随 `git push`(SSH) | `POST /pulls`、合并、`POST /releases` → 403(令牌只读) |
| cmdline 0.0.7 的 CN 镜像(release 与资产) | gitany(`xlings-res`,GitCode) | — |
| gitany 的 issue #3、#6、#7、#9 与 PR #4、#5、#8、#10 建;#4、#5、#8 的 squash 合并 | gh | 同上 |
| PR #10 的提交推到分支 | `git push`(SSH) | 标签与提交随 git 推送,不经令牌 |
| CI 失败 job 的日志(gcc 腿、musl 腿、Windows 腿、openkal 腿) | 早先 gh(`gh run view --job --log`);815a5b1 起手动两跳:`gitany auth token` 取令牌,curl 对 `actions/jobs/{id}/logs` 只把凭据发到 api.github.com,跟随 302 时不带 | 与 G19 同:`actions/jobs/{id}/logs` 答 302 到签名 URL,gitany 不带凭据跟随;`annotations` 能读,但没有错误的正文 |
| Gitee 的 header 形式探测;GitLab 的形状探测 | curl(Gitee 探测时 gitany 还拒付;GitLab 是匿名读) | G14:没有账号就不发请求 |
| 验证 G12 | gitany(`speak-agent` 的真实只读令牌:`issue create` → 403,没有创建任何东西) | — |
| `speak-agent-all` 可写的验证 | gitany(对已合并的 PR #8 发 `pr merge`:只读令牌 403,可写令牌通过;PR 的状态没有变);PR #10 的标题与正文经 gitany `pr edit`(发布说明,写后读回) | — |

xim-pkgindex 上要绕过 review 规则的合并,speak-agent 不是管理员:`speak-agent-all` 能不能合,到那一步实测;合不了就退回 gh
(Sunrisepeak 的凭据),记在这里。

## 12. 质量与验证(本次)

**测试。** `mcpp test` 406 个用例(19 个程序)全过;新增的 e2e 覆盖:三个假平台上的 jobs、过滤、`retry --failed`、
`commit checks`(`tests/e2e/replay.cpp`)、help 的分组与裸命令的回答、真终端里的令牌影子(`tests/e2e/cli.cpp`;ok 镜像由它自己的 loader 启动,没有 pty 的机器断言 `--token-stdin` 的同一结果而不是跳过 +
`tests/e2e/data/pty_run.py`)、skill 指针的守卫(`tests/unit/skills.cpp`、`tests/e2e/skills.cpp`);单测覆盖
`{?k=v}`、`epoch_ms`、`result_word`、Gitee 的 header、403 的 permissions、`spoken_permissions`。

**真实探测。** 每条平台声明都有凭据实测或 e2e:Gitee 的 `Authorization: token`(200,匿名 401)、GitCode 的
`/api/v8` actions、GitHub 的 jobs / check-runs / combined status / 过滤、GitLab 的 jobs 与 `ref`/`sha`;Gitee 与
GitCode 的 commit-check 路由(404)、GitLab 的匿名 401 都记在 §6 的相应行。

**没有验证到的(留给发布那一步或下个版本)。** 改过的 release 流水线(说明文件的 sparse checkout)要到发布时
才第一次跑;xim 的补全配方与 `config()` 注册在隔离 home 里演练过,但配方本身还没进 index;GitCode 的
`rerun`/`retry`/`stop` 三条写路由是文档事实、没有真花过;Windows 与 ARM64 上的补全、`speak-agent-all` 在
`openxlings/xim-pkgindex` 上的权限,都到那一步才知道;G14、G16、G19、G21 与可选的 G11 仍是开着的缺口。

**质量的边界。** 平台事实一律先进注册表或行、再由探测证明;选项要么改变请求、要么按名拒绝(表驱动 e2e 守着);
输出没有任何一条绕过净化;错误与 remedy 说清"是谁、缺什么、下一步"。gcc 的腿抓到了 clang 收下的一类错误(G20),
这是这台机器上唯一拦不住的地方(mcpp 在成功的构建里不打印告警)。
