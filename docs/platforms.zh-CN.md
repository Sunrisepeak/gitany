# 平台文件

[English](platforms.md) | **简体中文**

一份平台文件用 gitany 的语言描述一个 HTTPS API:API 在哪、它的 token 可以到达哪些主机、token 走哪个头,
以及每个动词用到的操作各一行。四个内置平台就是用同一套语法写成的 —— `gitany platforms show gitee`
会把其中一个按文件打印出来 —— 所以你自己的平台就是在内置平台的基础上改。命令见
[platforms skill](gitany-skills/gitany-platforms/SKILL.md)。

## 流程

```console
gitany platforms show gitee > intra.toml
gitany platforms validate intra.toml
gitany platforms add intra.toml
gitany auth add my-intra --platform intra
gitany release list -R intra.example.com/owner/repo
```

1. **从内置平台起步。** 它的行是每个动词的范本,而且目录里的每个动词要么有一行、要么在 `[support]`
   里有声明 —— 文件要么完整,要么被拒。
2. **改事实**:`id`、`api_base`、`api_path`、`web_host`、`auth_header`,并写上 `hosts`(内置平台的 `show`
   不打印它)。
3. **改行**:你的平台提供哪些动词就留哪些行,其余在 `[support]` 里声明为 `unsupported` 或 `planned`,附原因。
4. **validate**:检查语法与信任模型,不联网;退出码 2,并逐条点名问题。
5. **add**:装到 `~/.gitany/platforms/<id>.toml`(0600)。

只跑一次、不想安装(测试、CI):给任何命令加 `--platform-file intra.toml`。

## 事实

| 键 | 含义 |
|---|---|
| `schema` | `"gitany.platform.v1"` |
| `id` | `[a-z0-9][a-z0-9_-]*`,至少两个字符;内置平台的 id 会被拒绝,绝不合并 |
| `api_base` | `https://…`,不带查询串、不带通配符;它的主机必须是 `hosts` 之一 |
| `api_path` | 自建主机名后面接的路径:账号点名的主机不是平台自己的主机时,base 是 `https://<host><api_path>` |
| `auth_header` | `Name: scheme`(`Authorization: Bearer` → `Authorization: Bearer <token>`),或光秃秃的 `Name`(`PRIVATE-TOKEN` → `PRIVATE-TOKEN: <token>`) |
| `header_auth` | 这个头的形式是否已对平台实测;`false` 时拒绝 token,除非 `--allow-query-auth` 明确接受这次降级(CI 里不允许) |
| `web_host` | 拼网页地址用的主机,也就是 `-R host/owner/repo` 里点名的那个 |
| `permissions_header` | 可选:说出一次拒绝需要哪些权限的响应头名(GitHub 的 `X-Accepted-GitHub-Permissions`);403 时 `error.permissions` 带它的原话,remedy 写缺哪一项 |
| `hosts` | 允许名单:光主机名,无通配符、无协议;token 只到达这些主机 |
| `caps` | 可选:`repo.create`、`repo.delete`、`release.delete`、`immutable_release`、`asset_sha256_remote` |
| `[rate_limit]` | `remaining`、`reset`、`limit` 是响应头名;`rps`、`burst` 是预算 |
| `[paging]` | `next`、`total`、`page` 是三个响应头名,要给就一起给;行里写 `page = "page_param"` 则按查询参数翻页 |

## Support

```toml
[support]
"pr.close"    = "unsupported"
"search.code" = "unsupported"
"run.list"    = "planned"

[support.reasons]
"pr.close"    = "nothing verified says a pull request can be closed through the API"
"search.code" = "the platform publishes no code search endpoint"
"run.list"    = "the actions route is unverified until probed with a credential"
```

一个选项的词,平台只服务其中几个时也在这里声明;其余的词在任何请求发出之前被拒,带上原因:

```toml
[[option_values]]
op     = "pr.merge"
option = "method"
values = ["merge", "squash"]
reason = "a merge request is merged or squashed into its target; a rebase onto it is another endpoint there"
```

空的 `values = []` 表示平台对该选项一个词都不服务:像 `pr.merge --admin` 这样的开关因此被按名拒绝并带上原因,
直到在该平台上测量了它的行为。

目录里的每个动词(`gitany schema` 列出)要么有一行,要么在这里声明为 `supported`、`unsupported` 或
`planned`;一行加一个非 `supported` 的声明是不允许的。`unsupported` 或 `planned` 必须写原因。被拒的动词回答
`kind: "unsupported"`、退出码 2,带上那条原因 —— 绝不悄悄落到另一个平台上。

## 行

```toml
[[rows]]
op     = "tag.list"
method = "GET"
path   = "repos/{owner}/{repo}/tags"
query  = "per_page={#limit}&page={#page}"
page   = "page_param"
headers = ["Accept: application/json"]
fields = [{ to = "name", from = "/name", conv = "text" }, { to = "sha", from = "/commit/sha", conv = "text" }]

[[rows]]
op     = "tag.create"
method = "POST"
path   = "repos/{owner}/{repo}/tags"
body   = '{{"tag_name":{name},"refs":{sha}}}'
headers = ["Accept: application/json", "Content-Type: application/json"]
```

| 键 | 含义 |
|---|---|
| `op` | 目录里的动词,`noun.verb` |
| `method` | `GET`、`POST`、`PATCH`、`DELETE` |
| `path` | 可含 `{owner}` `{repo}` 和动词自己的参数;相对 `api_base`,以 `//` 开头时从 host 的根读起(GitCode 的 actions 在 `/api/v8`,`/api/v5` 的 base 之外) |
| `query` | 查询模板;`{#limit}`、`{#page}` 是列表自己的变量;`{?key=name}` 是可选的参数 `&key=value`,变量给出了才发 |
| `body` | JSON 模板:`{name}` 把值放成 JSON 字符串,`{=name}` 在你自己写的字符串里做转义 |
| `page` | `none`、`link_next`、`next_header` 或 `page_param` |
| `page_size` | 该路由能服务的最大页,`1` 到 `100`,低于 core 默认的 100 时才写(GitCode 的搜索是 50,51 起答 400);core 按这个大小整页读取,再裁剪 |
| `items` | 指向答案里那个数组的 JSON 指针 |
| `fields` | `[{ to, from, conv }]`:从 JSON 指针读出并转换 —— `text`、`id`、`number`、`boolean`、`first_line`、`state`、`rfc3339`、`epoch_ms`(平台的毫秒时间戳,0 读 null)、`size`、`present`、`base_name`、`dir_name`、`web_repo`、`names`(对象数组取其 `name`,字符串数组原样)、`result_word`(同时是阶段和结果的状态词 → `success | failure | cancelled | skipped | timed_out`)、`digest`(`sha256:<hex>` 或 `<hex>` → 小写的 hex;其他算法的摘要读作 null) |
| `headers` | 固定的头,`Name: value` |
| `vars` | `[{ name, tmpl, map }]`:请求前算出的变量 |
| `body_fields` | `[{ name, from, type, truth, required }]`:创建或编辑的请求体,由选项拼成(`type` 是 `string`、`bool` 或 `number`;`bool` 要写 `truth`) |
| `body_arrays`、`body_pairs` | `[{ name, from, split }]`:成员是选项的值拆成的数组;`[{ name, from, item_sep, kv_sep }]`:成员是它的 `key=value` 项拼成的对象(手动启动的 inputs) |
| `steps`、`uploaded_url_pointer`、`stamp` | 上传的两跳:先拿到目标,再送字节 —— 从内置平台抄 |
| `skip_when_present`、`nested_to`、`nested_from`、`nested_fields`、`when`、`post` | 平台答案形状需要的细化;`when` 写 `"x"`、`"!x"`、`"x=v"` 或 `"!x=v"`;内置平台的 `platforms show` 是参考 |

有四个操作是流程内部的请求,而不是独立的动词:`release.latest`(`release get --latest`)、`run.download`
(`run download` 读取 artifact 的归档,回答是指向字节的重定向),以及 `file.get`、`file.put`(`file get | put`)。
文件的行以 `{#path}` 写路径:流程逐段编码,并在渲染之前拒绝 `..`、`.`、开头的 `/`、反斜杠与控制字符。put 的请求体
取 `message`、`content`(base64,由流程生成)、`branch`,替换时另有 `sha`;创建与替换使用不同方法的平台写两行,
`when = "!sha"` 与 `when = "sha"`(GitCode 与 Gitee:先 `POST`,后 `PUT`)。

## validate 守住的

- `api_base` 是 `https`,不带查询串、不带通配符,主机在 `hosts` 之内;`hosts` 不为空,不含通配符、userinfo、协议、空格。
- `auth_header` 是 `Name: scheme` 或 `Name`:名字只含字母、数字、连字符;scheme 是一个词。
- 模板只能点名动词的参数与选项,以及流程自己的变量 —— `owner`、`repo`、`limit`、`page`、`project`;`fields` 是 JSON 指针;
  枚举词就是上面那些。
- 文件只从 `~/.gitany/platforms/<id>.toml`(0600,普通文件)或显式的 `--platform-file` 加载 —— 绝不读工作目录。
- 不属于 validate,但 core 以此要求一行:`file.get` 行映射的 `sha` 是文件字节的 git blob id(SHA-1,40 位十六进制),
  `gitany file get` 把读到的字节与它核对(不符退出 6);`sha` 是别的东西的行应当不映射它。
- 为较早的版本写的文件,即使没有声明较晚的版本新增的 op,也能加载:那个 op 读作"未声明",按名拒绝
  (`gitany platforms show <id>`);`platforms validate` 与 `platforms add` 仍要求每个 op。

这些规则守住的安全边界:[输出契约](contract.zh-CN.md)。
