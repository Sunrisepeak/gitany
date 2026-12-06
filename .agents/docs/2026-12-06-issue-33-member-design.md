---
subject: 成员与角色 —— issue #33 的 `member` 名词:范围、一套角色词与各平台的映射、先读后写、角色从哪来,以及实测、兼容与测试
status: 已实施(2026-12-06)
---

# 成员与角色(issue #33)

来源:[#33](https://github.com/Sunrisepeak/gitany/issues/33)。管理一个仓库、组织或团队的成员,今天只能经 `gitany api` 拼各平台的路由,
角色的词也各不相同(GitHub 的 pull/push、GitCode 的 admin/push/pull 与 `role_name`、Gitee 的布尔 `permissions`、GitLab 的数字
access level)。#33 要一个类型化的名词:list、get、add、remove、invitations,一套角色词,按平台映射。

本文是这个名词的设计与实测;实现的结论写回 [architecture.md](architecture.md) 的 §3.1 与 §7.10,用法在
`docs/gitany-skills/gitany-member/SKILL.md`。随 gitany#31 发布(2026.12.6.1)。

## 0. 证据与记号

| 记号 | 含义 |
|---|---|
| 【实测】 | 2026-12-06 测得。GitHub:一个账号的临时仓库、一个组织的临时仓库与一个临时团队,第二个账号接受与拒绝邀请,测后删除;读取另在一个组织的公开仓库上。GitCode、Gitee:组织与仓库的读取(没有第二个账号,写入未测) |
| 【代码】 | gitany `main` 当日的源码 |

## 1. 事实

### 1.1 GitHub【实测】

| 路由 | 答 |
|---|---|
| `GET repos/{o}/{r}/collaborators` | 每人的 `role_name`(确切的角色:read、triage、write、maintain、admin 或自定义角色名)与 `permission`(旧词:maintain 折成 write,triage 折成 read);`affiliation=direct` 只列直接授权;列它要 push 权限(否则 403) |
| `GET …/collaborators/{u}` | 204 或 404 |
| `GET …/collaborators/{u}/permission` | 公开仓库的任何人都答 `read`;邀请未答复时答 `none` —— 不能单独用来判断"是不是成员" |
| `PUT …/collaborators/{u}` `{"permission"}` | 没有权限的人:201 与一个邀请;协作者:204(角色改不改都是);邀请未答复时再 PUT:原样答同一个邀请,角色不变;账号自己的仓库:只有 write(其他 422) |
| `PATCH …/invitations/{id}` `{"permissions"}` | 改未答复的邀请的角色 |
| `DELETE …/collaborators/{u}` | 204,不论这个人在不在 |
| `GET repos/{o}/{r}/teams` | 仓库的团队,每个带 `slug` 与 `permission`(这个团队在这个仓库的授权) |
| `GET orgs/{o}/members` | 不带角色;一次只列一种(`role=admin` 是 owner) |
| `GET|PUT|DELETE orgs/{o}/memberships/{u}` | `role`(admin · member)与 `state`(active · pending);写入要 token 带 admin:org,组织 owner 的 token 不带它也是 403 "You must be an admin" |
| `GET orgs/{o}/teams/{t}/members?role=all` | 每人带 `role`(member · maintainer) |
| `PUT orgs/{o}/teams/{t}/memberships/{u}` | 组织外的人:`state: pending`,并建一个组织邀请(`team_count` 1);从团队移除后组织邀请仍在(`team_count` 0) |
| `GET|DELETE orgs/{o}/invitations[/{id}]` | 组织的邀请(团队的邀请就是它们) |

### 1.2 GitCode 与 Gitee【实测】

- GitCode:协作者带 `permission`(admin · push · pull)、`role_name`(Owner 等)、`access_level`、`join_way`(`inherit` 是从组继承)与
  `source_name`;组织成员带 `member_role`;`orgs/{o}/memberships/{u}` 答 405;检查 `collaborators/{u}` 答 204。
- Gitee:协作者带 `permissions` 布尔对象(admin、push、pull);`collaborators/{u}/permission` 给一个词;组织成员带 `member_role`,
  `orgs/{o}/memberships/{u}` 给 `role`;检查答 204。
- 两者都没有团队;邀请与写入没有测(没有第二个账号可加)。

### 1.3 GitLab

成员路由(`projects/:id/members/all`、`groups/:id/members`)以数字 `user_id` 与 `access_level`(10 guest … 50 owner)写入,本轮没有实例
可测:全部声明为 planned,不照文档猜形状。

## 2. 设计

### 2.1 名词与范围

`gitany member list | get <user> | add <user> --role R | remove <user> | invitations | cancel-invitation <id>`。范围:仓库(`-R`,
缺省)、组织(`--org o`)、团队(`--team o/slug`,不带 `/` 是用法错误)。给了 `--org` 或 `--team` 就不需要 `-R`。

名词晋升的判据(architecture §3.1)都满足:形状能归一(一个人、一个角色、一个来源、一个状态);审计与开通是脚本与 agent 的
真实用途;三个内置平台有读取的 API;动词落在 `noun.verb` 与声明式行上。list、get、add、remove 是 Flow(先读、合并多次读取),
invitations 与 cancel-invitation 是普通的行。

### 2.2 一套角色词

| 范围 | 角色(由弱到强) | GitHub 的词 |
|---|---|---|
| 仓库 | read · triage · write · maintain · admin | pull · triage · push · maintain · admin |
| 组织 | member · owner | member · admin |
| 团队 | member · maintainer | member · maintainer |

读的方向:行的 `fields` 经 `conv` 归一(`repo_role`:read/pull/guest → read,write/push/developer → write,maintainer/maintain →
maintain,owner/admin → admin;`permissions_role`:布尔对象取最强的为真者;`org_role`、`team_role`),平台的词原样进 `native_role`,
归一不了的(自定义角色)`role` 为 null 而 `native_role` 有值。写的方向:行的 `vars` 把 gitany 的词映射成平台的词;`--native-role`
原样发送,给自定义角色。一个范围里没有的角色是用法错误并列出这个范围的词;平台没有的角色按名拒绝并列出平台有的,不就近取整。

### 2.3 行的选择

同一个 op 的行按变量 `team`、`org` 选:团队的行(`when = "team"`)、组织的行(`"org"`)、仓库的行(`"!org"`),第一条成立的生效。
仓库的行是缺省:没有任何变量时它成立,所以支持模型(`support_of` 以无变量取行)把这个 op 记为支持。范围不需要派生变量,
平台文件也能用同样的三行表达。GitCode 的 `member_get` 只有仓库的行(组织的一个人从列表里找)。

### 2.4 先读后写

- `add`:先读(仓库先 `member_check`,是成员再 `member_get` 与来源;不是成员再列邀请)。同角色 `unchanged`,不发送。另一个角色
  按 `--on-exists`:**缺省 `update`**。确保式的创建缺省 `skip`(已存在即 `found`),这里不同:调用方给出的就是角色,意图是"这个人
  应当是这个角色",平台自己的写也是设置角色的 PUT;缺省 `skip` 会让一次降级静默地不生效,对权限是更坏的失败。`skip` 保留原角色,
  `fail` 以 8 退出。没有权限的人是 `invited`(201 或 `state: pending`)或 `added`。未答复的邀请:同角色 `unchanged`,另一个角色
  经 PATCH 就地改(`updated`),不发第二个邀请;平台没有改邀请的行时,以 unsupported 指向 `cancel-invitation` 再 `add`。
- `remove`:只移除这个人自己的授权。不是成员是 `absent`(退出 0;有未答复的邀请时写进降级,给出 `cancel-invitation`)。仓库里来自
  团队或组织的角色是 `inherited`:不发送,降级写明在哪里移除(`--team o/slug`,或组织的设置)。团队里未答复的成员移除后是
  `uninvited`;它可能也是一个组织邀请(GitHub 的就是,移除团队后仍在),所以接着读组织的邀请而不是假定:在,就给出它的 id 与
  `cancel-invitation <id> --org`;读不到(列组织的邀请是 owner 的读取)就说明去哪里看。
- `get`:不是成员是 7,remedy 指出未答复的邀请。
- 仓库的写入答 422 时,平台说明原因(`Backend::member_write_note`,与 `contents_write_note` 同一做法):GitHub 的是"账号自己的仓库只有
  一个协作者角色 write"。core 不带平台词。

### 2.5 角色从哪来

`source`:`direct`;`team:<slug>`;`org`(组织的 owner 与基础权限);`group:<name>`(GitCode 的 `join_way = inherit`,经
`Post::member_source`)。GitHub 上由三次读得出:直接授权(`affiliation=direct`)、仓库的团队(按授权由强到弱),每个团队的成员。
只有团队授予的角色不弱于这个人的角色时才归给团队——组织 owner 在某个团队里时,他的 admin 是组织的,不是那个团队的(测得的
第一版把 owner 说成了 `team:coreteam`)。读不到团队时 `source` 为 `org` 并记降级;平台什么也不说时 `source` 保持行给的(null)。
团队与组织范围里 `source` 是 `direct`。`state` 是 `active`,邀请未答复时 `pending`。

### 2.6 形状

- `member = { login, id, role, native_role, source, state }`(list 与 get)。
- `invitation = { id, login, role, native_role, inviter, created_at, expired }`。
- 写入答 `action`:`login`、`scope`(repo · org · team)、`target`、`platform`、`action`(invited · added · updated · unchanged ·
  skipped · removed · uninvited · absent · inherited)、`role`、`previous_role`、`native_role`、`state`、`source`、`invitation`;
  `cancel-invitation` 是通用的 `cancelled`。

### 2.7 各平台

| op | GitHub | GitCode | Gitee | GitLab |
|---|---|---|---|---|
| list · get | 仓库 · 组织 · 团队 | 仓库 · 组织 | 仓库 · 组织 | planned |
| add · remove | 仓库 · 组织 · 团队 | planned | planned | planned |
| invitations | 仓库 · 组织 · 团队 | planned | planned | planned |
| cancel-invitation | 仓库 · 组织(团队按名拒绝,指向 `--org`) | planned | planned | planned |

`--team` 在 GitCode 与 Gitee 上按名拒绝("v5 API 没有团队")。planned 与 unsupported 都以退出码 2 与原因作答。

### 2.8 dry-run

列出每一次读与它的用途(`purpose`),依赖回答的请求带上它在什么时候发送(`when`):检查、读这个人、仓库的团队、未答复的邀请,
最后是写入("这个人没有角色或是另一个角色时")。与 `file put` 的计划同一写法。

## 3. 兼容

- `gitany.v1` 只增:命令 member.add/cancel-invitation/get/invitations/list/remove 与形状 `member`、`invitation` 记入
  `tests/unit/data/gitany.v1.txt`;已有的字不变。
- 平台文件:加载时一个新版本加的 op 读作未声明并按名拒绝(`validate(every_op = false)`),旧文件照常加载;`platforms validate`
  会列出新的 op,写行或声明即可。
- 根的命令 21 个(`SUBCOMMANDS`)加 `self`;skill 的索引与 help 由同一张表生成。

## 4. 测试

- `tests/unit/member.cpp`(10 个用例,一个按路径应答的假传输):归一、来源、组织的 owner、GitCode 的来源、邀请与 PATCH、
  unchanged/updated/skipped/fail、按名拒绝且不发请求、absent/inherited/removed、团队的 pending、get 的 7。
- `tests/e2e/replay.cpp` 两个用例,经真的二进制、TLS 与请求日志:仓库的来源、先读后写(不发送的就不在日志里)、PATCH 而不是
  第二个邀请、7、inherited、removed/absent、邀请的列出与取消;组织的 owner、团队的 pending 与组织邀请的说明、没有 admin:org 的
  403(5)、owner 映射为 admin。假平台照 §1.1 的实测应答(`tests/e2e/data/fake_platform.py` 的 `people`)。
- 守卫:每个 op 有行或声明、多行各有 `when`、平台文件的往返、目录驱动的选项检查(`--team` 的样例是 `org/slug`)、skill 的示例在
  `--dry-run` 下运行。

- 发布后的真实读取(xlings 从索引装的 2026.12.6.1,2026-12-06):GitHub 上一个账号的仓库(两人,`direct`)、GitCode 上一个组织的仓库
  (`group:<组织>`,平台词 Owner)与该组织(owner);GitCode 的 `member add` 以 planned 按名拒绝,不发请求。

## 5. 不做

- GitLab 的成员(数字 access level 与 user_id,待实例实测)。
- GitCode 与 Gitee 的写入与邀请(待第二个账号实测)。
- 组织的基础权限与自定义角色的管理(`api` 透传)。
