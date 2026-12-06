---
subject: 凭据存进系统的密钥环 —— issue #26 的跨仓库方案:openkal 0.26.2 的 openkal.secret、三个系统的实现、okrun、mcpplibs.os.keyring、gitany 的 --storage,以及任务依赖、发布次序与真实验证
status: 已实施(2026-12-06)
---

# 凭据存进系统的密钥环(issue #26)

来源:[#26](https://github.com/Sunrisepeak/gitany/issues/26)。gitany 的 token 今天只能以 vault 记录(混淆,不是加密)存在
`config.toml` 里;`AGENTS.md` 的安全不变量 3 写着 "keychain references",代码里没有。#26 要的是 gh 的形状 —— 有密钥环就用,
没有就回落 —— 但**回落留记录而不静默**,回落的目标是 vault 而不是明文。

本文是这一轮的总方案:跨哪些仓库、每个仓库交付什么、为什么这样分、任务的依赖与发布次序、怎么验证。各仓库自己的设计在各自
仓库里(§9),gitany 的设计变化随实现写回 [architecture.md](architecture.md) 的 §6.3、§6.4、§8.1。

## 0. 证据与记号

| 记号 | 含义 |
|---|---|
| 【实测】 | 2026-12-06 测得:macOS 与 Windows 在 GitHub 的 runner 上(探针分支 `probe/secret-store`,见 §1),Linux 在本机一条私有会话总线上(临时的 gnome-keyring,不碰本机用户的密钥环) |
| 【代码】 | 各仓库 `main` 当日的源码 |
| 【规范】 | openkal `SPEC.md` 0.26.1 的条文 |

## 1. 事实

### 1.1 三个系统的密钥存储【实测】

| | macOS 15.8(arm64) | Windows Server 2022 / 2025 | Linux(gnome-keyring 46.1,私有总线) |
|---|---|---|---|
| 设施 | Keychain(Security.framework;`/usr/bin/security`) | Credential Manager(advapi32 `CredWriteW` 等) | Secret Service(D-Bus `org.freedesktop.secrets`) |
| CI 作业里是否可用 | login 钥匙串已解锁,`no-timeout` | 交互式登录(INTERACTIVE、CONSOLE LOGON);`CredGetSessionTypes` 对通用凭据给 3(ENTERPRISE) | runner 上没有会话总线;私有总线 + `gnome-keyring-daemon --unlock` 可得已解锁的 login 集合 |
| 一次操作的代价 | 框架内 4–14 ms;经 `security` 工具一次读 17 ms(含起进程) | 写 7–10 ms,读 < 1 ms | 毫秒级(本地套接字) |
| 长度上限 | 未见 | **密文 2560 字节**(2561 报 1783);用户名 600 字符报 1734(上限 513) | 未见 |
| 名字 | (service, account) 是条目的身份 | **TargetName 是唯一身份**:同一 TargetName 换 UserName 再写,覆盖原条目 | 属性字典;按属性子集查找 |
| 要人介入时 | **框架与工具默认都弹窗并等待**(15 s 告警杀掉);进程内 `SecKeychainSetUserInteractionAllowed(false)` 之后立即返回 -25293 | 未见弹窗 | 集合锁住时 `Unlock` 返回一个 prompt 对象,由客户端决定是否执行 |
| **程序更新之后** | **A 存、代码哈希不同的 B 读:-25293**;把解密 ACL 改成"任何程序"之后仍是 -25293(分区列表绑定创建者);`security` 工具建的条目,B 同样读不到;**工具读自己建的条目始终可以** | 无绑定 | 无绑定 |
| 无签名程序的 data protection keychain | -34018(缺 entitlement) | — | — |
| 默认集合 | — | — | 未建 login 时默认别名是 `/`,只有不持久的 `session` 集合 |

结论:

1. macOS 上,一个没有团队签名的程序每次构建都是一个新身份,而 ok 镜像的读者是**加载器**(okrun),它随版本更新。用框架存的
   条目在 okrun 或 gitany 升级后就读不到了。系统自带的 `security` 工具身份固定,条目由它建、由它读,跨越任何更新 —— gh 走工具
   正是这个原因。工具会弹窗等人,所以调用前先问钥匙串是否解锁(框架的只读查询,不弹窗),调用本身再加时间上限。
2. Windows 的 TargetName 是身份,(service, account) 必须拼进 TargetName,读时核对 UserName。
3. Linux 的"有没有存储"取决于会话(有无会话总线、有无已建的集合),是运行时的事实。

### 1.2 openkal 的规范决定了形状【规范】

- **6.1**:实现不提供的接口在链接(或加载)时缺失;一个"在但运行时说不支持"的接口是缺陷。所以"这个实现没有密钥存储"
  (Emscripten、固件、DOS)由接口缺失表达,不是运行时的错误。
- **12.2、12.4**:镜像只导入规范声明的名字;加载器拒绝要求它不提供的接口的镜像,并点名该接口。**弱导入是可选的**:实现
  提供则绑定,否则为零。openkal-musl 0.29.6 起对 `openkal.fs`、`.process`、`.task` 就是这样做的。
- **8**:补丁版本只增加实现可以不接的东西。一个新的**可选接口**正是任何已有实现都可以不提供的东西,所以它进 0.26.2,而不是
  0.27:整个家族的 `openkal = "^0.26.0"` 不用动。
- **1.1**:环境的名字不向上穿越。"这是 Keychain 还是 Secret Service"不进 openkal;`mcpplibs.os` 按宿主系统说出它的名字。
- **11 条 6**:规范不定义身份与权限。密钥存储保护的是"别的用户"与"读磁盘的人",不是"同一用户的别的程序";条文照实写。

### 1.3 现状【代码】

- gitany:`resolve_token` 的顺序 `token-env` > `token-file` > 配置里的 token(vault 记录或遗留明文);`auth add|rotate|migrate`
  写 vault 记录;没有任何密钥环的代码。
- `mcpplibs.os` 0.4.9:没有 keyring 模块。它在镜像里只导入 `kal_*`,原生构建经 openkal-linux/-macos/-windows 实现。
- okrun 0.7.3:按 `SURFACE.txt` 生成绑定表,按实现的 `provides-interfaces` 绑定;新接口只需实现声明、okrun 重新构建。
- 索引:`gitany` 的依赖是 `xim:okrun`(不带版本);已装的机器不会因为装新 gitany 而换 okrun。

## 2. 分层与职责

```
gitany            --storage auto|keyring|vault;token-keyring 引用;auth list / self doctor / migrate;回落的记录
   │  import mcpplibs.os.keyring
mcpplibs.os       os::keyring:available / put / get / remove;按宿主说出存储的名字;镜像里弱导入
   │  openkal.secret(kal_secret_*)
openkal 0.26.2    接口与条文:open / close / put / get / remove;不等人;名字与长度;错误的含义
   │
openkal-linux     Secret Service(自写的 D-Bus 客户端,系统调用之上)
openkal-macos     Keychain:/usr/bin/security 操作条目,框架只读查询锁定状态,时间上限兜底
openkal-windows   Credential Manager(advapi32)
okrun 0.7.4       把 openkal.secret 绑定给镜像(实现声明了就绑定;等待类调用登记)
```

一句话:**openkal 规定"一个程序向环境要它替用户保管的秘密"这件事;实现把它接到各系统的设施上;os 给 C++ 一个可移植的面;
gitany 决定存在哪里、说出为什么。**

谁拥有什么:

| 事 | 归属 | 不在这里的原因 |
|---|---|---|
| 秘密在哪个系统设施里、怎么不等人 | 各实现 | 一个镜像在任何加载器上都应得到同一行为,只能在实现里 |
| 存储叫什么名字 | `mcpplibs.os` | 1.1:环境的名字不穿越 openkal |
| 运行器太旧时怎么办 | `mcpplibs.os`(弱导入,回答 `not_supported`) | 镜像不能要求新接口,否则旧 okrun 整个拒绝 gitany |
| auto/keyring/vault、回落的记录、引用的格式 | gitany | 应用的语义 |
| 测试不碰真实的密钥环 | 每一层各自负责:openkal 的实现在 CI 的临时存储上测;gitany 经缝测 | — |

## 3. 接口:openkal.secret(openkal 0.26.2)

细节与条文在 openkal 的设计(§9)。要点:

```c
struct kal_secret_store { kal_uintptr h; };
int        kal_secret_open  (struct kal_secret_store* out);
void       kal_secret_close (struct kal_secret_store);
int        kal_secret_put   (struct kal_secret_store, const char* service, kal_uintptr service_len,
                             const char* account, kal_uintptr account_len, const void* secret, kal_uintptr len);
kal_intptr kal_secret_get   (struct kal_secret_store, const char* service, kal_uintptr service_len,
                             const char* account, kal_uintptr account_len, void* out, kal_uintptr cap);
int        kal_secret_remove(struct kal_secret_store, const char* service, kal_uintptr service_len,
                             const char* account, kal_uintptr account_len);
```

| 结果 | 含义 | 调用者的动作 |
|---|---|---|
| `kal_err_not_found`(open) | 环境此刻不为这个用户保管秘密:没有会话总线、没有 Secret Service、登录不保存凭据 | 用别的存储(gitany:回落到 vault) |
| `kal_err_again` | 存储在,但此刻要人才能用:锁着、还没有可保存的集合、会弹窗、或超过时间上限 | 请人解锁后再试;非交互时回落 |
| `kal_err_not_found`(get/remove) | 这个名字下没有秘密 | 引用失效,重新 `auth add` |
| `kal_err_no_space` | 秘密超出存储能保管的长度(每个实现至少 `KAL_SECRET_MIN_CAPACITY` = 1024 字节) | — |
| `kal_err_exists`(put) | 环境以一个字符串标识秘密,而它已标识另一对名字的秘密 | 换名字 |

- **一对名字**(service, account):UTF-8,各 1–255 字节,无控制字符。
- **不等人**:不弹窗;环境要问人时报 `kal_err_again` 且不改动;无法得知环境是否在问人时,以时间上限为界。
- **秘密属于用户,不属于存它的程序**:同一用户的另一个程序、同一程序的后续版本经同一实现读得到。macOS 的实现因此经系统工具
  操作条目(§1.1 结论 1)。
- **不留副本**:操作返回后实现不保留秘密的字节。
- **读的形状**与其他计数操作相同:返回秘密的长度,写入 min(cap, 长度) 字节;不超过 1024 字节的秘密,cap 为 1024 的缓冲一次就够。
  下限是 1024 而不是起初设想的 2048:macOS 经工具 `security -i` 写入,一条命令至多 4094 字节,在最长的两个名字旁边只放得下
  1517 字节的任意秘密(含零字节或换行的秘密按十六进制写,一字节两个字符);Windows 的上限是 2560(openkal 设计 §6)。
- 位置 `KAL_IFACE_SECRET`(第 19 位);可跨越 S、L、X 三种边界(4.4 的六条都满足)。

## 4. mcpplibs.os.keyring(os 0.4.10)

```cpp
namespace mcpplibs::os::keyring {
enum class store { keychain, credential_manager, secret_service };
struct key { std::string_view service, account; };
class secret;                                   // 只移动;析构时覆写自己的字节
std::string_view name(store) noexcept;          // "Keychain", "Credential Manager", "Secret Service"
result<store>  available();                     // 不等人;errc 说明为什么没有
result<void>   put(const key&, std::string_view secret);
result<secret> get(const key&);
result<std::size_t> length(const key&);         // 只问长度,秘密不进调用者(doctor 用)
result<void>   remove(const key&);
}
```

- `available()` 的错误:`not_found`(此会话没有存储)、`again`(锁着或要人)、`not_supported`(这个程序够不到存储:运行它的
  okrun 早于 openkal 0.26.2,或目标没有实现,如 Emscripten)。
- 原生目标强引用 `kal_secret_*`(静态库里弱引用不会拉出成员);镜像目标弱引用,运行器没有该接口时回答 `not_supported`,
  镜像的需求 note 不因此要求 `openkal.secret`。
- 存储的名字由宿主决定:原生按编译期平台,镜像按 `os::platform::host()`。

## 5. gitany

行为按 #26,这里只记定下来的细节:

| 项 | 决定 |
|---|---|
| `auth add --storage auto\|keyring\|vault` | 缺省 `auto`。只对 gitany 自己保管的 token(`--token-stdin`、终端提示)有意义;与 `--token-env`、`--token-file` 同用是用法错误 |
| `auto` | `available()` 成功即存进密钥环;否则写 vault 记录,`meta.degradations` 一条、stderr 一行,说出为什么(锁着 / 此会话没有 / 运行器太旧 / `GITANY_KEYRING=off`) |
| `keyring` | 严格:存不进就退出 3,remedy 说怎么办,什么都不写 |
| 配置行 | `token-keyring = "<id>"`,文件里没有 token 也没有 vault 记录;与 `token` 互斥,读取从不猜 |
| 引用 | service `gitany`,account `<账号名>.<8 位随机十六进制>`:同一用户的两个 gitany 家(`GITANY_HOME`、测试、agent 的隔离家)不会互相覆盖;改名保留引用 |
| 解析顺序 | `token-env` > `token-file` > `token-keyring` > vault 记录 |
| 读时不可用 | `auth` 错误(退出 3),remedy:解锁、注入 `GITANY_TOKEN_<PLATFORM>`,或 `auth migrate --to vault`;没有可回落的东西 |
| `GITANY_KEYRING=off` | 用户的开关:`auto` 直接用 vault 并说明;`keyring` 报错;已有的 `token-keyring` 行照常读(开关管写,不管读) |
| `auth list` | 每个账号的 token 在哪里(`keyring`、`vault`、`env`、`file`、`plain`);不读秘密 |
| `self doctor` | 密钥环:哪个存储、是否可用、为什么;每个 `token-keyring` 账号的条目是否在(长度查询,秘密不进 gitany) |
| `auth migrate --to keyring\|vault` | 逐个账号搬:先写新处、再存配置、最后删旧处;任何一步失败,该账号保持原样并报告。不带 `--to` 照旧把明文改成 vault 记录 |
| `auth remove` / `rotate` / `rename` | remove 同时删条目(删不了时配置照删,降级记录说出遗留的条目与清理办法);rotate 写回原处;rename 不动引用 |
| 测试的缝 | `gitany.vault` 增加 `Keyring`(五个函数:available、put、get、length、remove),缺省接 `os::keyring`,单元测试注入内存里的假存储;e2e 在 Linux 上起私有总线与临时 gnome-keyring,走真实路径;`GITANY_KEYRING=off` 与指向不存在的总线覆盖"没有"的路径。没有任何测试读写真实的密钥环 |

## 6. 兼容与无感升级

- **旧配置**:没有 `token-keyring` 的行行为不变;`auto` 只影响新写入的 token。旧 gitany 读到 `token-keyring` 行,都不会把引用
  当 token 发出去(2026-12-06 实测):2026.12.5.1 点名未知键(`config: account 'x': unknown key 'token-keyring'`)并答没有 token
  (退出 3);2026.12.4.1 及更早只答没有 token。所以回到旧版本之前先 `auth migrate --to vault`;2026.12.4.1 写的家由 2026.12.6.1
  照常读取,`auth migrate --to keyring` 把它移进密钥环。
- **旧 okrun**:新 gitany 在 okrun 0.7.3 上照常运行(弱导入),密钥环不可用,`auto` 回落并说"运行器(okrun)早于 openkal
  0.26.2,`xlings install okrun@0.7.4`"。新 okrun 运行旧镜像不受影响(多绑定一个接口)。
- **旧实现上的 os**:os 0.4.10 的原生构建要求 openkal ≥ 0.26.2 与对应的实现版本;下限随包写明。
- **openkal 0.26.2 是补丁**:没有提供 `openkal.secret` 的实现照旧符合 0.26.2(6.1、8)。
- **索引**:`gitany` 仍依赖 `xim:okrun`;`okrun` 的 latest 升到 0.7.4。不在 gitany 的依赖上写版本下限(旧客户端读旧快照,
  下限在索引的安装测试里找不到 —— 索引的经验),运行器太旧由 gitany 自己说清楚。

## 7. 任务与依赖

| ID | 仓库(分支) | 内容 | 依赖 | 完成标准 |
|---|---|---|---|---|
| K0 | openkal-macos / -windows(`probe/secret-store`) | 探针 | — | §1.1 的数字(已完成;分支在记录写入后删除) |
| S1 | openkal(`openkal-0.26.2`) | 条文、头文件、模块、`SURFACE.txt`、`KAL_IFACE_SECRET`、一致性套件的 secret 一节、设计 | K0 | 规范自己的四项检查;套件在三个实现上通过 |
| I1 | openkal-linux(`openkal-0.26.2`) | Secret Service:D-Bus 客户端、映射、时间上限;0.27.4 | S1 | 套件在私有总线 + 临时 gnome-keyring 上通过;无总线、未解锁、无默认集合各有用例;独立性检查(无 C 库符号) |
| I2 | openkal-windows(`openkal-0.26.2`) | Credential Manager;0.23.3 | S1 | 套件在 runner 上通过;2560/2561、名字冲突、UserName 核对 |
| I3 | openkal-macos(`openkal-0.26.2`) | 工具 + 锁定查询 + 时间上限;0.24.3 | S1 | 套件在 runner 上通过;锁住的钥匙串不弹窗(临时钥匙串) |
| R1 | openkal-image(`openkal-0.26.2`) | okrun 绑定 `openkal.secret`、等待类登记、实现的版本下限;0.7.4;四个系统的 okrun 归档 | I1 I2 I3 | 镜像在新 okrun 上读写临时存储;在 0.7.3 上照常运行 |
| P1 | openkal-platform(`platform-0.32.2`、`platform-0.32.3`) | 版本组:openkal 0.26.2、三个实现、run/tools/ld 0.7.4、musl 0.30.5;0.32.3 换 musl 0.30.6(§11 第 8 条) | R1 | family-release 的 group 与 resolve 通过 |
| O1 | os(`keyring-0.4.10`) | `mcpplibs.os.keyring`、镜像弱导入、测试、文档 | S1(I* 用于联调) | hosted 行与镜像行通过;Emscripten 检查编译通过并回答 `not_supported` |
| M1 | mcpp-index | 按发布的阶段各一个 PR:规范与三个实现、openkal-image 的四个包、版本组、os 0.4.10(后一个的 CI 解析前一个已发布的版本) | 各自的发布 | 索引的 CI 通过 |
| G1 | gitany(`issue-26-keyring`) | §5 全部、architecture.md、AGENTS.md、docs、skill、release notes;2026.12.6.1 | O1(联调用 git 分支,合入前换成版本) | 七条腿通过、无 skip |
| X1 | xim-pkgindex | okrun 0.7.4、gitany 2026.12.6.1 | R1 G1 发布 | 索引 CI 通过 |
| V1 | — | 真实验证(§8) | X1 | 全部通过 |
| C1 | gitany | 以 speak-agent 在 #26 说明并关闭 | V1 | — |

```mermaid
flowchart LR
  K0 --> S1 --> I1 & I2 & I3
  S1 --> O1
  I1 & I2 & I3 --> R1 --> P1
  P1 & O1 --> M1 --> G1rel[G1 发布]
  O1 -. git 分支联调 .-> G1[G1 实现]
  G1 --> G1rel
  R1 --> X1
  G1rel --> X1 --> V1 --> C1
```

**联调(先用 git + 分支):** openkal 的实现仓库的 CI 按同名分支检出规范(`openkal-0.26.2`),所以 S1 与 I1–I3 用同一个分支名
互相验证;os 与 gitany 在开发期用 `{ git = ..., branch = ... }` 依赖上游分支,本地用路径覆盖;发布前一律换成版本(提交的清单里
没有本机路径,也没有分支)。

**发布次序:** openkal 0.26.2 → 三个实现 → openkal-image 0.7.4 → openkal-platform 0.32.2 → openkal-musl 0.30.6 与 openkal-platform 0.32.3(okrun 归档以它构建,§11 第 8 条)→ os 0.4.10;
每一步发布后:GitCode(`mcpp-res/<repo>` 的源码归档,gitany `mirror --plan`)与 mcpp-index 的 PR → gitany 换成版本依赖、CI、合入、发布 →
GitCode(`xlings-res/okrun`、`xlings-res-1/gitany`)→ xim-pkgindex 一个 PR → 真实验证 → 关闭 #26。

## 8. 测试、CI 与真实验证

| 层 | 测什么 | 在哪里 |
|---|---|---|
| openkal | 声明、表面、类型、版本四项检查;套件的 secret 一节 | 规范的 CI;各实现的 CI 跑套件 |
| openkal-linux | 往返、替换、删除、空秘密、1024 字节、UTF-8 名字、非法名字、小缓冲、两个句柄;无总线 → not_found;锁住 → again;无默认集合 → again;服务不应答 → again(时间上限) | ubuntu runner:私有总线 + 临时 gnome-keyring(apt) |
| openkal-windows | 往返;2560/2561;TargetName 冲突(`a:b`/`c` 与 `a`/`b:c`) | windows runner |
| openkal-macos | 往返;锁住的临时钥匙串 → again 且不弹窗;条目由工具建 | macos runner |
| okrun | 新 okrun 上镜像往返;0.7.3 上同一镜像照常启动、`available()` 为 `not_supported` | Linux 本机 + CI |
| os | hosted 行、镜像行、Emscripten 编译 | os 的 CI |
| gitany | 单元(假存储:auto/keyring/vault、回落记录、解析顺序、migrate 的失败点);e2e(Linux:真实 Secret Service 的私有实例;各平台:`GITANY_KEYRING=off` 与无总线) | gitany 的七条腿 |

真实验证(发布之后,经 xlings 安装):

1. Linux:临时家 + 私有会话总线 + 临时 gnome-keyring;`xlings install gitany okrun`;`auth add --storage auto` 写进密钥环
   (配置里没有 token)、`auth test` 读到;`GITANY_KEYRING=off` 回落 vault 并说明;`migrate --to vault` 再 `--to keyring`;
   `remove` 之后条目不在;okrun 0.7.3 上同一 gitany 回落并点名运行器。
2. macOS、Windows(以及 Linux 的 runner):`.github/workflows/verify-install.yml`,只在验证时手动触发,经安装脚本装 xlings、从索引装
   gitany 与 okrun,对 runner 的存储(Linux 上是私有总线与临时 gnome-keyring)做同样的往返并清理,`GITANY_KEYRING=off` 回落 vault 并说明。
3. 旧家升级:2026.12.5.1 的家 + vault 记录,升级后照常读;`migrate --to keyring` 之后读到。

## 9. 各仓库的设计与文档

| 仓库 | 文档 |
|---|---|
| openkal | `.agents/docs/2026-12-06-openkal-0.26.2-secret-design.md`;`SPEC.md`(3、11 条新条目、表格)、`README.md` |
| openkal-linux / -macos / -windows | `README.md` 的接口表;源码中的说明(各仓库的习惯) |
| openkal-image | `README.md`、okrun 的说明 |
| os | `.agents/docs/2026-12-06-keyring-design.md`、`README.md`、`CHANGELOG.md` |
| gitany | 本文、`architecture.md` §6.3 §6.4 §8.1 §12、`AGENTS.md` 不变量 3、`docs/contract.md`、`gitany-auth` skill、release notes |

## 10. 不做

- 加密 vault(vault 仍是混淆):密钥环就是加密的去处,vault 是没有它时的回落。
- 读取其他工具(gh、git-credential)的凭据:架构 §6.3 的决定不变。
- macOS 的 data protection keychain:无团队签名的程序拿不到(-34018)。
- 在索引里给 gitany 的依赖写 okrun 的版本下限(§6)。

## 11. 实施记录

2026-12-06,按 §7 的次序完成;每一步发布后即镜像到 GitCode(`gitany mirror --plan`,逐一下载读回核对 sha256)。

| 仓库 | PR | 发布 | 要点 |
|---|---|---|---|
| openkal | mcpplibs/openkal#71 | 0.26.2 | 条文第 11 条 67、`include/openkal/secret.h`、`KAL_IFACE_SECRET`(第 19 位)、套件 0.12.0 的 `secret` 一节;`KAL_SECRET_MIN_CAPACITY` 定为 1024(§3) |
| openkal-linux | mcpplibs/openkal-linux#63 | 0.27.4 | 自写的 D-Bus 客户端;`tools/scratch-secret-service.sh`(私有总线 + 临时 gnome-keyring),各仓库的测试共用 |
| openkal-macos | mcpplibs/openkal-macos#56 | 0.24.3 | `security -i` 从标准输入读命令(秘密不上命令行),含零字节或换行的秘密以十六进制写;Security.framework 经弱导入的 `NSAddImage` 只读地问锁定状态;5 秒上限后 SIGKILL |
| openkal-windows | mcpplibs/openkal-windows#55 | 0.23.3 | Credential Manager;句柄槽位用 `okw::atomic`(MSVC 没有 `__atomic_*`) |
| mcpp-index | mcpplibs/mcpp-index#987 | — | 规范与三个实现 |
| openkal-image | mcpplibs/openkal-image#49 | 0.7.4 | okrun 绑定 `openkal.secret`;四个会等的调用登记为等待类;okld 第 19 位;i386 运行器也跑密钥存储的往返 |
| mcpp-index | mcpplibs/mcpp-index#989 | — | openkal-ld/-run/-tools/-bind 0.7.4;`every-listed-version` 对构建插件改从 `[build-dependencies]` 取(否则 openkal-bind 的每个版本都"装不上") |
| openkal-musl | mcpplibs/openkal-musl#106 | 0.30.5 | `main` 得到全部参数、`environ` 得到全部变量(见下 6) |
| openkal-platform | mcpplibs/openkal-platform#45 | 0.32.2 | 版本组;i686 与 riscv64 行的一致性套件加 `secret` 并断言这一节被检查;hosted 程序以一千个参数启动;`family-release` 真正用上最新的 mcpp |
| mcpp-index | mcpplibs/mcpp-index#990、#991 | — | openkal-musl 0.30.5;openkal-platform 0.32.2(`family_release.py index` 写出) |
| openkal-musl | mcpplibs/openkal-musl#107 | 0.30.6 | macOS 上的程序不导出任何名字(见下 8) |
| mcpp-index | mcpplibs/mcpp-index#992 | — | openkal-musl 0.30.6 |
| openkal-platform | mcpplibs/openkal-platform#46 | 0.32.3 | 版本组换 openkal-musl 0.30.6;macOS 的 hosted 检查断言程序不导出 |
| mcpp-index | mcpplibs/mcpp-index#994 | — | openkal-platform 0.32.3 |
| openkal-image | mcpplibs/openkal-image#50 | 0.7.4 的资产修订 `platform-0.32.3` | `release-binaries` 以平台 0.32.3 构建;打包出的 okrun 在每个宿主上对系统的存储做往返(Linux 上是私有总线与临时 gnome-keyring);改动这个工作流的 PR 会把它整个跑一遍而不上传,步骤不再由发布第一次运行 |
| os | mcpplibs/os#31 | 0.4.10 | `mcpplibs.os.keyring`;同一个镜像在 okrun 0.5.3 上得到 `not_supported`、在 okrun 0.7.4 上往返(四个宿主);CI 的 mcpp 升到 2026.11.27.1(0.32.2 要求 ≥ 2026.11.17.1);unit lifecycle 检查换到提供 openkal.secret 的已发布版本 |
| mcpp-index | mcpplibs/mcpp-index#995 | — | mcpplibs.os 0.4.10 |
| gitany | Sunrisepeak/gitany#31 | 2026.12.6.1 | §5 全部;清单写明镜像的平台 `openkal-platform@0.32.3`(mcpp 2026.11.27.1 缺省用 0.32.1,其版本组的 openkal 0.26.0 与钉住的 0.26.2 冲突);有存储的 e2e 遇到不绑定密钥环的运行器即失败,而不是当作"没有存储"通过;`.github/workflows/verify-install.yml`(§8 的真实验证);另修 `mirror --plan` 摘要行缺 tag(`org/repo@:`)与 GitCode 的上传类型、附件删除(#32,见下 10);并入 `member` 名词(#33,见下 11) |
| gitany | — | v2026.12.6.1 | 由 `release.yml` 在 f0dc90b 上起草后发布;GitCode `xlings-res-1/gitany` 以发布出的 gitany 自己的 `mirror --plan` 上传、`--verify` 读回,四个文件匿名 GET 的 sha256 与 GitHub 给出的摘要和 `SHA256SUMS` 相同 |
| xim-pkgindex | openxlings/xim-pkgindex#2044 | — | okrun 0.7.4(资产修订 `platform-0.32.3`:以平台 0.32.3 重新构建)与 gitany 2026.12.6.1,二者成为 latest;索引 CI 在 Linux、macOS、Windows 上安装二者,`static` 检查 14880 项通过 |

实施中查明并处理的问题:

1. **macOS 的工具路径。** `kal_process_spawn` 拒绝绝对路径(以给定的根为界),工具改为相对 `/` 的 `usr/bin/security`;CI 首次运行时
   put/get/remove 立即失败由此而来。
2. **容量下限从 2048 降到 1024。** `security -i` 一条命令至多 4094 字节,在最长的两个名字旁边只放得下 1517 字节的任意秘密(§3)。
3. **mcpp 的版本组。** 平台的版本组约束一切来自索引的版本:根的 `override = true` 先被告知"已覆盖",遍历后的检查又拒绝它;只有
   路径或 git 来源不受约束。openkal-image 的 i686 作业(仍在 0.31.2 之上)因此按标签引用两棵树,直到 0.32.2。已报
   mcpp-community/mcpp#1045。
4. **GCC 16.1 的内部错误。** 单元测试里把返回 `std::expected<std::string, os::error>` 的函数赋给 `Keyring::get` 的 `std::function`
   时 ICE(`apply_identity_attributes`,cp/tree.cc:1665);缝的 `get` 改为返回 `os::keyring::secret`(只移动、析构时覆写),这本来
   也更好。登记在 mcpp 的上游缺陷登记(mcpp-community/mcpp#1027 的 UP-16;UP-15 已是另一条)。
5. **e2e 的配置文件权限。** gitany 拒绝别人可读的配置,测试自己写的配置以 0600 写入;私有存储的守护进程在套件结束时由 `tidy()`
   停掉(`atexit` 在测试框架里不运行)。
6. **openkal-musl 的参数与变量被截断(0.26 家族以来)。** os 的 hosted 检查一直钉在平台 0.24.4,那一代不做"启动只受系统限制"
   (openkal 0.26 第 7.6 条)的断言;换到 0.32.2 后 `process_test` 以 2004 个参数启动的副本只收到 255 个。根因在 openkal-musl
   的 `okm_start.c`:argv 与 environ 是 256 与 512 项的定长数组,超出的部分无声丢弃(平台 0.31.0–0.32.1 都如此)。0.30.5 按
   个数分配,内存不足时以原因结束;`examples/vectors` 在每一行与四个宿主的 ok 镜像上以一千个参数与变量验证,平台 0.32.2
   的 hosted 检查也以一千个参数启动。
7. **索引与平台的检查本身。** mcpp-index 新加的 `every-listed-version` 以 `[dependencies]` 探测构建插件,openkal-bind 的每个版本
   都"装不上"(改为 mcpp 说是构建插件时从 `[build-dependencies]` 再取);平台的 `family-release` 想比较"下限的 mcpp 与最新的
   mcpp",但两个名字是同一个 shim,实际都是下限 2026.11.17.1,而它已无法解析上一个补丁(mcpp#956 在 2026.11.19.1 修复),
   改为单独下载最新发布的 mcpp。
8. **macOS 上 hosted 程序的弱定义被系统框架借用。** os 的 hosted 检查在 macOS 上一请求存储就结束在 openkal-musl 的
   `__okm_get_tp`。lldb 在 runner 上给出每个线程的调用栈:openkal-macos 为问钥匙串是否锁住而载入 Security.framework,框架经
   CoreAnalytics 在 dispatch 的工作线程上发消息,那个线程的 `operator new` 是程序的(加载器按名字跨映像合并弱定义),于是 C 库
   的 `malloc` 跑在一个它从未启动的线程上。以 0.32.2 构建的 okrun 0.7.4 macOS 二进制同样导出 `__Znwm`(258 个名字),镜像一用
   密钥环就会这样结束。修在 C 库的链接行(openkal-musl 0.30.6 加 `-no_exported_symbols`,探针实测:导出 0 个,带写入的测试通过),
   平台 0.32.3 收入;okrun 的二进制以 0.32.3 重新构建(资产修订 `platform-0.32.3`),索引只指向新的。
9. **macOS 的默认钥匙串经用户的家找到。** gitany 的 e2e 在 macOS 上第一次运行时,借用 runner 存储的两个用例得到"没有默认钥匙串":用例为隔离把 `HOME` 换成了自己的目录,而会话的默认钥匙串由用户家里的偏好设置指明。程序的回答是对的(`not_found`,回落 vault 并说明);用例改为在 macOS 借用存储时保留 runner 的 `HOME`,gitany 自己的文件仍经 `GITANY_HOME` 与`GITANY_CONFIG` 在用例的目录里。Windows 的 Credential Manager 属于登录会话,与 `USERPROFILE` 无关。
10. **GitCode 的上传类型与附件删除(#32,随本 PR 修)。** 把 okrun 0.7.4 的 zip 镜像到 GitCode 时 PUT 全部 401:`upload_url` 按文件类型签名(`.zip` 是 `application/zip`,`.txt` 是 `text/plain`),gitany 以行的缺省 `application/octet-stream` 覆盖了应答给出的类型;按应答的头原样 PUT 得到 200。改为应答给出的 `Content-Type` 胜过缺省,计划在原处说明;同一 issue 的 `asset delete` 改用列表给出的附件 `id`(名字是 400)。e2e 的假平台照实测:按类型签名、类型不符回 401、以名字删除回 400。
11. **成员与角色(#33,随本 PR 实现)。** `gitany member` 的 list、get、add、remove、invitations、cancel-invitation,一套角色词按平台映射,写之前先读,`source` 说明角色从哪来;GitHub 的写入在临时仓库、组织与团队上实测(邀请、PATCH 改未答复的邀请、账号仓库只有 write、组织写入要 admin:org、团队邀请即组织邀请)。设计与实测见 [2026-12-06-issue-33-member-design.md](2026-12-06-issue-33-member-design.md),结论写回 architecture §3.1 与 §7.10。
12. **真实验证(2026-12-06,发布与索引之后)。** gitany 的 `verify-install.yml`(run 47632724851):干净的 Linux、macOS、Windows runner 以
    xlings 官方安装脚本安装,`xlings install gitany@2026.12.6.1` 从索引取到 okrun 0.7.4 与 gitany,token 经各自系统的存储(Secret Service
    的私有总线、Keychain、Credential Manager)往返:存入且配置里没有它的字节、读回、`auth list` 与 `self doctor` 说出存储与条目、
    `migrate` 双向、`remove` 带走条目、`GITANY_KEYRING=off` 留 vault 记录并说明 —— 三个系统都通过。本机 Linux:隔离的家里以官方安装
    脚本装 xlings 2026.12.5.3(CN),`xlings install gitany@2026.12.6.1` 从 GitCode 取 okrun 0.7.4 与 gitany,经 shim 在私有会话总线的临时
    gnome-keyring 上往返;`member list | get | invitations` 读 GitHub 与 GitCode 的真实仓库与组织(GitCode 的 `group:<name>` 来源、组织的
    owner),GitCode 的写入以 planned 按名拒绝。旧 okrun 0.7.3 上回落 vault 并说明,`--storage keyring` 以 3 退出并指出 `xlings install
    okrun`;2026.12.4.1 写的家照常读取并移进密钥环(见 §6)。**发现:** Windows runner 上 `gitany self doctor` 用了约 9 分钟(Linux 与 macOS
    几秒);同一个 doctor 不出网时(e2e 的做法:代理指向关闭的端口、不重试)在 Windows 上几秒完成,所以时间在各平台的连通性探测上。镜像在
    Windows 上的网络路径另行调查,不影响本次的功能。
