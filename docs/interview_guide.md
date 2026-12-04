# 轻讯（QingXun）分布式即时通讯系统 — 完整项目面经与深度指南

> 本文严格对齐你的简历 4 大亮点与项目真实源码，覆盖：**自我介绍话术 + 8 张核心架构/时序/E-R 流程图 + 10 大深度技术专题（含 Redis Token/分布式锁、IM 灵魂三问、数据库设计、C++ 底层八股联动、架构演进）+ 5 个真实排障 STAR 案例 + 面试速查表**。

---

## 目录

- [零、30 秒 & 2 分钟自我介绍话术](#零30-秒--2-分钟自我介绍话术)
- [一、整体架构总览与微服务拆分](#一整体架构总览与微服务拆分)
- [二、注册、登录与动态负载均衡](#二注册登录与动态负载均衡)
- [前提了解](#前提了解)
- [三、Redis 专项：Token 生命周期、分布式锁与全量 Key 设计](#三redis-专项token-生命周期分布式锁与全量-key-设计)
- [四、高并发长连接引擎与自定义 TLV 协议](#四高并发长连接引擎与自定义-tlv-协议)
- [五、跨节点实时通信与群聊/好友业务闭环](#五跨节点实时通信与群聊好友业务闭环)
- [六、IM 灵魂三问：不丢、不重、不乱序](#六im-灵魂三问不丢不重不乱序)
- [七、独立文件服务：滑动窗口、断点续传与 MD5 秒传](#七独立文件服务滑动窗口断点续传与-md5-秒传)
- [八、数据库表结构与 SQL 并发设计](#八数据库表结构与-sql-并发设计)
- [九、Qt6 桌面客户端架构与可靠性优化](#九qt6-桌面客户端架构与可靠性优化)
- [十、C++ 底层与网络编程“八股联动”](#十c-底层与网络编程八股联动)
- [十一、架构瓶颈与演进方案（开放题冲高分）](#十一架构瓶颈与演进方案开放题冲高分)
- [十二、5 个真实排障 STAR 案例库](#十二5-个真实排障-star-案例库)
- [附录：简历关键词 → 必考追问速查表](#附录简历关键词--必考追问速查表)

---

## 零、30 秒 & 2 分钟自我介绍话术

### 30 秒极速版（开场破冰）

> “我独立开发了一套基于 **C++17 + Qt6** 的分布式即时通讯系统『轻讯』。后端采用微服务拆分架构，包含 HTTP 接入网关、路由调度服、可水平扩展的多节点长连接消息服、独立文件服务和邮件验证码服务，底层结合 **Boost.Asio/Beast、gRPC、MySQL 和 Redis**。系统除了完整的实时私聊、群聊（含群主踢人、解散、成员退群）和双向好友管理外，还独立实现了基于滑动窗口的大文件分块断点续传、跨重启可用的 MD5 秒传，以及内置 AI 助手。”

### 2 分钟完整亮点版（自然把面试官引到你最熟的 4 个模块）

> “我这个项目的核心出发点，是解决传统单体聊天程序无法水平扩展、以及大文件传输拖垮实时聊天的痛点，所以我把它拆成了五个独立服务：
> 1. **接入与负载均衡层**：`GateServer` 用 Boost.Beast 接 HTTP 登录注册请求，通过 gRPC 调 `VerifyServer` 发邮箱验证码，登录时调 `StatusServer` 根据 Redis 里的各消息节点实时连接数选最低负载的 `ChatServer` 并签发 Token。
> 2. **长连接与跨节点通信层**：`ChatServer` 用 Boost.Asio 的 `IOServicePool` 多线程模型承载长连接，自定义大端 TLV 协议解决公网粘包/半包，逻辑层按连接哈希分片到工作线程池保序。用户连在不同节点时，通过 Redis 全局路由表 + gRPC 连接池封装的 `ForwardNotify` 完成跨节点推送，并且用 Redis 分布式锁解决了同账号异地并发登录互踢的竞态问题。
> 3. **独立文件传输层**：我把头像、图片和文件拆到了独立的 `ResourceServer`，用 6 字节协议头 + 滑动窗口控制并发分块，Redis 按用户维度隔离断点续传和并发下载进度，还结合 MySQL `file_object` 表和文件系统硬链接实现了跨重启可用的 MD5 秒传。
> 4. **客户端体验与稳定性**：Qt6 端做了两级头像内存缓存、游标分页加载历史消息、多开 PID 隔离临时文件，还排查修复了模态弹窗阻塞 TCP 事件循环、公网粘包游标错位、多端并发下头像碰撞等真实线上问题。”

---

## 一、整体架构总览与微服务拆分

### 1.1 系统整体架构图（图 1）

```mermaid
flowchart TD
    subgraph ClientLayer["客户端与外联层"]
        Client["ChatClient (Qt6 桌面客户端)"]
        AI["阿里云百炼大模型 API (HTTPS)"]
    end

    subgraph EdgeLayer["接入与调度层"]
        GW["GateServer (HTTP :8080 / Boost.Beast)"]
        Mail["VerifyServer (Node.js gRPC :50051)"]
        Route["StatusServer (gRPC :50052)"]
    end

    subgraph CoreLayer["长连接消息与文件核心层"]
        M1["ChatServer1 (TCP :8090 / gRPC :50055)"]
        M2["ChatServer2 (TCP :8091 / gRPC :50056)"]
        FS["ResourceServer (TCP :9090)"]
    end

    subgraph StoreLayer["数据存储与状态层"]
        MySQL[("MySQL :3306 (用户/好友/会话/消息/file_object)")]
        Redis[("Redis :6380 (Token/验证码/路由/锁/负载/进度)")]
        Disk[("本地磁盘 output/static (分块落盘与硬链接复用)")]
    end

    %% 0~4: ChatClient 发起的连接（蓝色）
    Client -->|"HTTP :8080 注册/登录/验证码"| GW
    Client <-->|"TCP :8090 4B TLV 长连接（按路由）"| M1
    Client <-->|"TCP :8091 4B TLV 长连接（按路由）"| M2
    Client <-->|"TCP :9090 6B TLV 分块上传/下载"| FS
    Client <-->|"HTTPS AI 助手直连"| AI

    %% 5~8: GateServer 发起的调用（橙色）
    GW -->|"gRPC :50051 发邮件验证码"| Mail
    GW -->|"gRPC :50052 选最低负载节点 & 签 Token"| Route
    GW -->|"校验登录 / reg_user 注册"| MySQL
    GW -->|"校验验证码"| Redis

    %% 9: VerifyServer 写入（玫红色）
    Mail -->|"SMTP 发信后写 code_{email}"| Redis

    %% 10: StatusServer 读写（青色）
    Route -->|"读 logincount / 写 utoken_{uid}"| Redis

    %% 11~15: ChatServer 双节点间与存储层（绿色）
    M1 <-->|"gRPC :50055/:50056 ForwardNotify / 互踢"| M2
    M1 -->|"用户/好友/会话/消息事务"| MySQL
    M1 -->|"校验 Token / uip 路由 / 分布式锁 / logincount"| Redis
    M2 -->|"用户/好友/会话/消息事务"| MySQL
    M2 -->|"校验 Token / uip 路由 / 分布式锁 / logincount"| Redis

    %% 16~20: ResourceServer 跨服通知与存储层（紫色）
    FS -->|"gRPC :50055 图片就绪 1039 / 头像广播 1057"| M1
    FS -->|"gRPC :50056 图片就绪 1039 / 头像广播 1057"| M2
    FS -->|"file_object 秒传索引 / 更新头像"| MySQL
    FS -->|"首块校验 Token / 断点进度 / filemd5"| Redis
    FS -->|"32KB 分块落盘 / 硬链接秒传"| Disk

    %% 节点配色（与各自连线颜色呼应）
    classDef clientCls fill:#eff6ff,stroke:#2563eb,stroke-width:2px,color:#1e3a8a
    classDef aiCls fill:#fdf2f8,stroke:#db2777,stroke-width:1.5px,color:#831843
    classDef gwCls fill:#fff7ed,stroke:#ea580c,stroke-width:2px,color:#7c2d12
    classDef mailCls fill:#fdf2f8,stroke:#db2777,stroke-width:2px,color:#831843
    classDef routeCls fill:#ecfeff,stroke:#0891b2,stroke-width:2px,color:#164e63
    classDef msgCls fill:#f0fdf4,stroke:#16a34a,stroke-width:2px,color:#14532d
    classDef fileCls fill:#faf5ff,stroke:#9333ea,stroke-width:2px,color:#581c87
    classDef storeCls fill:#f8fafc,stroke:#475569,stroke-width:2px,color:#0f172a

    class Client clientCls
    class AI aiCls
    class GW gwCls
    class Mail mailCls
    class Route routeCls
    class M1,M2 msgCls
    class FS fileCls
    class MySQL,Redis,Disk storeCls

    %% 按发出服务区分连线颜色（每条均带箭头）
    linkStyle 0,1,2,3,4 stroke:#2563eb,stroke-width:2px
    linkStyle 5,6,7,8 stroke:#ea580c,stroke-width:2px
    linkStyle 9 stroke:#db2777,stroke-width:2px
    linkStyle 10 stroke:#0891b2,stroke-width:2px
    linkStyle 11 stroke:#15803d,stroke-width:2.5px
    linkStyle 12,13,14,15 stroke:#16a34a,stroke-width:2px
    linkStyle 16,17,18,19,20 stroke:#9333ea,stroke-width:2px
```

> **连线颜色图例（按发起服务区分）**：🟦 蓝色 = `ChatClient` 对外连接（单客户端按 `StatusServer` 路由仅连 `ChatServer1` 或 `ChatServer2` 其中之一）｜🟧 橙色 = `GateServer` 调用｜🩷 玫红 = `VerifyServer` 写入｜🩵 青色 = `StatusServer` 读写｜🟩 绿色 = `ChatServer` 双节点互联与落库｜🟪 紫色 = `ResourceServer` 回推通知与落盘。

### 1.2 面试官高频追问

**Q1：为什么要把系统拆成 5 个服务，而不是写成一个单体服务端？**
* **答法**：核心是**职责隔离、协议匹配、独立扩缩容**：
  1. `GateServer` 是无状态短连接 HTTP，负责注册/登录/重置密码等低频接入，和长连接解耦；
  2. `ChatServer` 是有状态 TCP 长连接（单二进制通过 `-c chat1.ini / chat2.ini` 跑多节点），需要按连接数水平扩容，因此拆出 `StatusServer` 专门负责节点发现、最小负载路由和 Token 签发；
  3. `ResourceServer` 是高带宽/大包体磁盘 I/O 密集型业务，如果和聊天复用同一条 TCP 连接和线程，一张大图片就会阻塞文字消息实时推送，所以必须彻底拆成独立服务和独立 TCP 连接（`FileTcpMgr`）；
  4. `VerifyServer` 专门处理外部 SMTP 邮件发送（可能耗时或超时），独立成 Node.js gRPC 微服务避免阻塞 C++ 网关线程。

**Q2：为什么内部服务通信用 gRPC，而客户端和 ChatServer/ResourceServer 之间用自定义 TCP？**
* **答法**：
  * **服务间用 gRPC**：基于 HTTP/2 多路复用 + Protobuf 二进制序列化，天然强类型接口契约、性能高、跨语言（C++ 网关直接调 Node.js `VerifyServer`），而且容易配合连接池复用长连接；
  * **客户端与消息服/文件服之间用自定义 TLV over TCP**：IM 需要极低的双向实时推送开销、精细的拆粘包控制、自定义心跳与滑动窗口分块流控，4 字节/6 字节定长包头比 HTTP/JSON 或 WebSocket 更轻量直观，也方便完全掌控底层网络细节。

---

## 二、注册、登录与动态负载均衡

### 2.1 登录鉴权 + 负载均衡 + Token 校验时序图（图 2）

```mermaid
sequenceDiagram
    autonumber
    participant C as ChatClient
    participant GW as GateServer (HTTP :8080)
    participant DB as MySQL
    participant RT as StatusServer (gRPC :50052)
    participant RD as Redis (:6380)
    participant MS as ChatServer (node1/node2)

    C->>GW: POST /user_login (email, xor_pwd)
    GW->>DB: 校验邮箱与密码，查出 uid
    DB-->>GW: 校验通过 (uid)
    GW->>RT: gRPC GetChatServer(uid)
    RT->>RD: HGET logincount ChatServer1 / ChatServer2
    RD-->>RT: 返回各节点在线连接数
    RT->>RT: 选出最小负载节点 + 生成 UUID Token
    RT->>RD: SET utoken_{uid} {token}
    RT-->>GW: 返回 {host, port, token}
    GW-->>C: HTTP 200 {uid, host, port, token}

    C->>MS: TCP 建连，发 1005 MSG_CHAT_LOGIN {uid, token}
    MS->>RD: GET utoken_{uid}
    RD-->>MS: 返回 token（比对一致则放行）
    MS->>RD: HSET logincount {self_name} count+1
    MS->>RD: 加分布式锁 lock:lock_{uid} -> 查 uip_{uid} 踢旧连接 -> 写 uip_{uid} / usession_{uid}
    MS->>DB: 拉取用户资料、好友申请列表、好友列表（幂等确保 AI 助手）
    MS-->>C: 回 1006 MSG_CHAT_LOGIN_RSP {user_info, token, friend_list, apply_list}
```

### 2.2 关键实现细节（源码落点）

* **负载均衡策略**（`StatusServer/StatusServiceImpl.cpp`）：
  * `StatusServiceImpl::getChatServer()` 在互斥锁内**仅拷贝候选节点列表快照**，释放锁后再去并发查询 Redis 的 `HGET logincount <server_name>`，避免多路登录 gRPC 请求在互斥锁上串行排队。
  * 如果某个节点在 Redis 中没有记录（说明还没启动或挂了），把它记为 `INT_MAX`，优先避开不可用节点，选出当前在线连接数最小的节点返回。
* **邮箱验证码注册**：
  * 客户端点击获取验证码 → `GateServer` 通过 gRPC 调 `VerifyServer` → `VerifyServer` 生成验证码发 SMTP 邮件并写入 Redis `code_<email>`（带过期时间）；
  * 提交注册时 `GateServer` 校验 Redis 验证码 → 调用 MySQL 存储过程 `reg_user` 在事务内原子检查用户名/邮箱冲突并分配自增 `uid`（从 `1001` 开始）。

### 2.3 面试官高频追问

**Q：按在线人数选最小负载节点，如果刚上线瞬间 1000 个用户同时登录，全被分到同一台节点（羊群效应）怎么办？代码里不是加锁了吗？**
* **先破题（为什么 `_server_mtx` 防不住羊群效应）**：
  * `StatusServer::getChatServer()` 里的 `_server_mtx` 只用来保护 `_servers` 候选列表快照，并不锁整个选节点过程；
  * **更根本的原因是“读计数”与“写计数”之间存在跨网络的 RTT 时间差**：`StatusServer` 只负责读 Redis 的 `logincount`，而真正执行 `+1` 要等到 HTTP 返回给客户端 → 客户端新建 TCP 连接 → 发 `1005` 登录包之后，才由 `ChatServer` 写入。因此**哪怕把 `getChatServer()` 全程锁死**，在这几十毫秒的窗口里，并发进来的 1000 个请求查 Redis 看到的依然是旧值（如 `ChatServer1 = 0, ChatServer2 = 0`），都会集中落到第一个节点。
* **三层工程演进方案**：
  1. **在途预占计数（inflight 补偿）**：`StatusServer` 选出节点的同时，在本地用原子变量（或 Redis 短窗口计数）给该节点的在途派发数 `+1`，选节点时按 `redis_count + inflight` 比较，第 2 个请求毫秒级进来立刻就会切到另一台节点；
  2. **平滑打散 / 随机二选一（Power of Two Choices）**：当节点负载相等或差值低于阈值（如冷启动全为 `0`）时，退化为**轮询或随机打散**；多节点集群场景每次随机抽 2 个健康节点取其中负载更低者，既降低 Redis 查询量又杜绝羊群效应；
  3. **原子计数 + 定时真实值覆盖**：将 `ChatServer` 的 `HGET + HSET` 改为 Redis 原子命令 `HINCRBY`，并由 `ChatServer` 每隔几秒定时把本进程真实的 `_sessions.size()` 覆盖刷入 Redis（带 TTL 兼做心跳摘除），防止计数漂移或节点宕机残留。
* **30 秒口语版参考答法**：
  > “我 `StatusServer` 里的 `_server_mtx` 只保护了节点列表快照，而且更本质的是，就算全程加锁也防不住羊群效应——因为 `StatusServer` 只是读 `logincount`，真正 `+1` 要等客户端建完 TCP 连接发 `1005` 后才由 `ChatServer` 写，这几十毫秒 RTT 窗口内的请求看到的都是旧值。工程上我会做三点优化：一是 `StatusServer` 派发时叠加短窗口的**在途预占计数**，按『Redis 真实数 + 在途派发数』选节点；二是节点负载相近或冷启动都为 0 时用**轮询/随机打散**（多节点用 **Power of Two Choices** 随机二选一）；三是把 `ChatServer` 更新计数改为 `HINCRBY` 并定时用真实连接数覆盖校准。”

---

## 前提了解

> 在深入讲 Token、分布式锁和全量 Key 之前，先把 **Redis 常见数据类型** 以及 **本项目实际用到的 2 种类型（`String` 和 `Hash`）** 摸透，面试官顺手追问类型选型时直接稳答。

### 1. 本项目实际用到的 Redis 数据类型与真实存储样例（`Hash` + `String`）

> 说明：`RedisMgr` 虽然也封装了 `List` 的 `LPush/RPop`，但仅用于 `GateServer` 启动自测，**真实业务只用到了 `Hash` 和 `String` 两种类型**。下面把每一个 Key 的**前缀拼接规则、真实 Key 样例、真实 Value 样例、TTL 与用途**全部列清楚：

#### （1）`Hash`（哈希表）—— 1 类 Key

| Redis Key | Field → Value 真实样例 | 写入命令 / TTL | 作用 |
| --- | --- | --- | --- |
| `logincount` | `"ChatServer1"` → `"1"`<br>`"ChatServer2"` → `"2"` | `HSET logincount ChatServer1 1`<br>无 TTL（节点退出 `HDel`） | 存每个 `ChatServer` 节点当前的在线连接数。`StatusServer` 登录调度时 `HGET` 选最小值做负载均衡。 |

#### （2）`String`（字符串）—— 11 类 Key

| Key 拼接规则（前缀 + 动态部分） | 真实 Key 样例 | 真实 Value 样例 | 写入命令 / TTL | 作用 |
| --- | --- | --- | --- | --- |
| `code_` + **用户邮箱** | `code_demo@qq.com` | `"a3f9"`（`uuidv4()` 截取前 4 位） | `SET ... EX 600`（10 分钟；未过期重复获取则复用原码） | 邮箱注册 / 重置密码验证码，`VerifyServer` 写入、`GateServer` 校验。 |
| `utoken_` + **用户 uid** | `utoken_1002` | `"cbf9750e-1bd6-43fb-9515-84808b618bba"`（36 位随机 UUID） | `SET utoken_1002 <uuid>`（重登覆盖） | 登录态令牌：`StatusServer` 签发写入，`ChatServer`（`1005`）和 `ResourceServer`（首块上传/下载）共用校验。 |
| `uip_` + **用户 uid** | `uip_1002` | `"ChatServer2"`（所在 `ChatServer` 节点名） | `SET uip_1002 ChatServer2`（重登覆盖） | **全局用户路由表**：跨节点发消息、建群推送、踢人、互踢、图片/头像通知都查它定位节点。 |
| `usession_` + **用户 uid** | `usession_1002` | `"aa0531bf-0f3f-4fe5-8d49-101586568213"`（当前 TCP 会话 UUID） | `SET usession_1002 <sid>` | 记录用户当前活跃的 TCP `session_id`。 |
| `lock:lock_` + **用户 uid** | `lock:lock_1002` | `"550e8400-e29b-41d4-a716-446655440000"`（抢锁者随机 UUID） | `SET ... NX EX 10`（10 秒，Lua 比对 UUID 原子删） | **账号级分布式锁**：保护登录时“查旧路由 → 踢旧连接 → 写新路由”原子执行。 |
| `ubaseinfo_` + **用户 uid** | `ubaseinfo_1002` | `{"uid":1002,"name":"xl","nick":"xulei","email":"demo@qq.com","icon":"head.png","desc":"","sex":0,"pwd":"..."}` | `SET`（改资料/头像时覆盖） | 按 `uid` 缓存用户基础资料 JSON，减少高频查 MySQL。 |
| `nameinfo_` + **用户名** | `nameinfo_sb` | `{"uid":1004,"name":"sb","nick":"sb","email":"...","icon":"head.png",...}` | `SET` | 按用户名搜索好友时的资料 JSON 缓存，命中直接返回。 |
| `file_upload_` + **`uid\|md5`** | `file_upload_1002\|e99a18c4...` | `{"file_path_str":".../1002/a.png","name":"a.png","seq":3,"total_size":"102400","trans_size":"98304"}` | `SETEX ... 3600`（1 小时） | **分块上传断点续传进度**：按请求者 `uid` + 文件 `md5` 隔离，支持暂停与 `1005` 续传。 |
| `file_download_` + **`uid\|owner_uid\|name`** | `file_download_1003\|1002\|head.png` | `{"file_path_str":".../1002/head.png","name":"head.png","seq":2,"total_size":"66792","trans_size":"32768"}` | `SETEX ... 3600`（1 小时，下完即 `DEL`） | **分块下载断点续传与防碰撞进度**：带上下载者 `uid`（1003）与所有者 `owner_uid`（1002），多端同下同一头像零冲突。 |
| `filemd5_` + **文件 32 位 MD5** | `filemd5_e99a18c4...` | `"/opt/qingxun/build/ResourceServer/output/static/1002/a.png"` | `SET`（文件失效时 `DEL`） | **MD5 秒传热缓存**：命中直接硬链接复用；Redis 未命中回源 MySQL `file_object` 再回填。 |
| `fileinstant_` + **`uid\|md5`** | `fileinstant_1002\|e99a18c4...` | `"a.png"`（本次秒传目标文件名） | `SETEX ... 120`（2 分钟） | **秒传进行中短标记**：首块命中秒传后写入，拦截滑动窗口中在途的 `seq > 1` 分块直接返回成功。 |

### 2. 为什么选 `String` 而不是全用 `Hash`？

* `logincount` 是所有消息节点共享的一张小表（字段极少、按节点单字段更新），用 `Hash` 归拢在一个 key 里管理最清晰；
* `ubaseinfo_<uid>`、`file_upload_*`、`file_download_*` 每次都是**整体读写**，且上传/下载进度要求**每个传输任务独立设置 3600 秒 TTL**（Redis 传统 `Hash` 只能给整个 key 设过期时间，无法给单个 field 单独设 TTL），因此用 `String` 存 JSON 最合理。

### 3. Redis 常见全部数据类型速查（面试延伸必背）

* **5 大基础类型**：
  * **`String`**：字符串/数字/JSON，适合缓存、Token、验证码、计数器、分布式锁（本项目主力）；
  * **`Hash`**：键值对映射表，适合存对象属性、节点负载表（本项目 `logincount`）；
  * **`List`**：双端链表，适合简单队列、最新消息列表；
  * **`Set`**：无序去重集合，适合存群在线成员、共同好友交集（`SINTER`）；
  * **`ZSet`（Sorted Set）**：按 `score` 排序的集合，适合会话列表按活跃时间排序、排行榜、延迟队列。
* **常见扩展类型**：
  * **`Bitmap`**：按位存储极省内存，适合用户每日签到、海量用户在线状态标记；
  * **`HyperLogLog`**：基数统计，适合统计 UV（独立访客数）；
  * **`Geo`**：经纬度地理坐标，适合“附近的人”；
  * **`Stream`**：支持消费者组和 ACK 的持久消息队列，适合替代 `List` 做轻量异步消息投递。

---

## 三、Redis 专项：Token 生命周期、分布式锁与全量 Key 设计

> 这是面试官最喜欢深挖的专题之一，直接把你项目里 Redis 的全部角色讲透。

### 3.1 Token 的完整生命周期与安全考量

1. **生成与写入（签发阶段）**：
   * `GateServer` 校验完邮箱与密码后，通过 gRPC 请求 `StatusServer::GetChatServer(uid)`；
   * `StatusServer` 使用 `boost::uuids::random_generator()` 生成全局随机 UUID 作为 Token，并写入 Redis：`SET utoken_<uid> <token>`，随后随目标 `ChatServer` 地址一起返回客户端。
2. **多服务共享校验（消费阶段）**：
   * **聊天长连接鉴权**：客户端连接 `ChatServer` 后发 `1005` 登录包，`ChatServer` 直接读 Redis `utoken_<uid>` 校验（不用再绕回 `StatusServer` 多一次 RPC），校验通过后在 `1006` 回包中把 `token` 原样带回给客户端保存；
   * **文件通道鉴权**：客户端连接 `ResourceServer` 上传头像（`1031` 首块）、上传聊天图片/文件（`1037` 首块）、下载文件（`1033` 首块）时，都会携带 `(uid, token)`，`ResourceServer` 直接查 Redis `utoken_<uid>` 校验，防止未登录者伪造请求往他人目录写文件或扫描下载他人隐私文件。
   * **只校验首块的原因**：分块传输动辄几十上百个包，仅在 `seq == 1` 时查一次 Redis 校验身份，后续分块依赖已建立的合法进度，兼顾安全与性能。
3. **同账号异地登录覆盖**：
   * 同一账号在新设备重新登录时，`StatusServer` 会生成新 UUID 覆盖 `utoken_<uid>`，旧设备的 Token 立即失效，且 `ChatServer` 登录阶段会通过分布式锁 + `uip_<uid>` 踢掉旧连接。

### 3.2 同账号异地登录互踢 + Redis 分布式锁时序图（图 7）

```mermaid
sequenceDiagram
    autonumber
    participant C2 as 新设备 (连 ChatServer2)
    participant M2 as ChatServer2
    participant RD as Redis (:6380)
    participant M1 as ChatServer1
    participant C1 as 旧设备 (连 ChatServer1)

    C2->>M2: 1005 Login {uid=1002, token}
    M2->>RD: GET utoken_1002 (校验通过)
    M2->>RD: SET lock:lock_1002 {uuid} NX EX 10 (抢分布式锁)
    RD-->>M2: OK (抢锁成功，Defer 保证异常也释放)
    M2->>RD: GET uip_1002
    RD-->>M2: "ChatServer1" (发现在另一台节点在线)
    M2->>M1: gRPC NotifyKickUser(uid=1002)
    M1->>C1: 推 1021 ID_NOTIFY_OFF_LINE_REQ
    M1->>M1: ClearSession(old_session) & 移除本地会话映射
    M1-->>M2: gRPC OK
    M2->>RD: SET uip_1002 "ChatServer2" & SET usession_1002 {sid2}
    M2->>M2: 绑定本地 UserMgr(1002 -> session2)
    M2->>RD: EVAL Lua (比对 uuid 一致则 DEL lock:lock_1002)
    M2-->>C2: 回 1006 登录成功
```

### 3.3 分布式锁的实现细节（`ChatServer/DistLock.cpp`）

* **加锁**：`SET lock:<name> <uuid> NX EX <lockTimeout>`
  * `NX` 保证互斥（仅 key 不存在时成功）；
  * `EX` 设置自动过期防止持锁进程崩溃引发死锁；
  * `value` 存入当前加锁者独有的随机 UUID（`identifier`），防止锁过期后误删别人刚抢到的锁；
  * 未抢到时 `sleep_for(1ms)` 自旋重试直至 `acquireTimeout`。
* **解锁**：通过 **Lua 脚本**执行原子“比对 + 删除”，并用 RAII `Defer` 包裹确保任何提前 `return` 或异常都能释放锁：
  ```lua
  if redis.call('get', KEYS[1]) == ARGV[1] then
      return redis.call('del', KEYS[1])
  else
      return 0
  end
  ```

### 3.4 项目全量 Redis Key 设计速查表

| Redis Key / 前缀 | 数据类型 | 用途 | 生命周期 / 并发设计 |
| --- | --- | --- | --- |
| `code_<email>` | String | 邮箱注册/重置密码验证码 | 写入时带 TTL 过期，防重放 |
| `utoken_<uid>` | String | 登录态 Token（`ChatServer` 与 `ResourceServer` 共用） | 登录覆盖更新；演进可加 TTL + 心跳续期 |
| `logincount` | Hash | 记录各 `ChatServer` 节点当前在线数（field=`ChatServer1/2`） | 登录 `+1`、断线/启动重置，`StatusServer` 据此负载均衡 |
| `uip_<uid>` | String | 全局用户路由表：记录 `uid` 当前连在哪个 `ChatServer` 节点 | 跨节点转发 `ForwardNotify`、同账号互踢、图片/头像通知都查它 |
| `usession_<uid>` | String | 记录 `uid` 当前绑定的 `session_id` | 辅助识别旧连接与防误删新会话 |
| `lock:lock_<uid>` | String | 账号维度分布式锁（`SET NX EX` + Lua 解锁） | 保护“查旧登录 → 踢人 → 写新路由”临界区原子性 |
| `ubaseinfo_<uid>` | String | 用户基础资料缓存（JSON） | 读缓存未命中回源 MySQL；修改资料/头像时刷新 |
| `nameinfo_<name>` | String | 按用户名搜索的用户资料缓存（JSON） | 搜索好友命中直接返回，减少查 MySQL |
| `file_upload_<uid>\|<md5>` | String | 按 `uid\|md5` 存分块上传进度 JSON（`seq`、`trans_size`、`total_size`） | TTL 3600s；隔离不同用户上传同份文件，支持 `1005` 断点续传恢复 |
| `file_download_<uid>\|<owner_uid>\|<name>` | String | 按 `uid\|owner_uid\|name` 存分块下载进度 JSON | TTL 3600s；隔离不同用户并发下载同一头像/文件，防 `1017` 碰撞 |
| `filemd5_<md5>` | String | 秒传热缓存：`md5 → 物理路径` | 未命中回源 MySQL `file_object` 表并回填 Redis |
| `fileinstant_<uid>\|<md5>` | String | 秒传进行中短标记（TTL 120s） | 拦截客户端在途的 `seq > 1` 分块直接返回成功 |

### 3.5 面试官针对 Token & Redis 的必考追问

**Q1：为什么 Token 没有做成“用完一次就删除”？如果业务要求严格一次性 Token 怎么改？**
* **答法**：当前设计里，客户端同时连 `ChatServer` 和 `ResourceServer`，两边都用 `utoken_<uid>` 校验登录态，如果连上 `ChatServer` 就把 Token 删掉，后续上传头像、发图片、下文件都会在 `ResourceServer` 报 `TokenInvalid`。
* **演进方案**：可以拆成**两套凭证**——登录下发一个短期一次性 `connect_ticket`（连 `ChatServer` 用完即删），同时签发一个带 TTL（如 7 天）的 `session_token` 给 `ResourceServer` 与断线重连使用，并在心跳包里滑动续期。

**Q2：如果 Token 过期或 Redis 重启数据全丢了，系统会怎样？**
* **答法**：已建立的 TCP 长连接不受影响（消息转发查不到路由时可通过心跳重建或降级）；新登录或文件上传首块校验返回 `UidInvalid/TokenInvalid`，客户端会提示重新登录走 `GateServer` 重新签发；秒传缓存 `filemd5_*` 丢失也不影响功能，因为 `ResourceServer` 会自动回源查 MySQL `file_object` 表并回填 Redis。

**Q3：分布式锁设了 10 秒过期，如果业务执行超 10 秒锁自动释放了怎么办？**
* **答法**：本项目中持锁区间只做一次 Redis 查询 + 一次内网 gRPC 踢人 + 写两条 Redis，正常在毫秒级完成，远小于 10 秒；如果是长耗时任务，标准解法是加 **WatchDog 看门狗续期线程**（每隔 `TTL/3` 用 Lua 检查仍是自己持有则 `EXPIRE` 续期），并且解锁必须用 UUID + Lua 保证绝不误删别人的锁。

---

## 四、高并发长连接引擎与自定义 TLV 协议

### 4.1 拆粘包状态机 + 分片逻辑队列流程图（图 4）

```mermaid
flowchart TD
    A["TCP 字节流到达 (Boost.Asio async_read)"] --> B["ReadHead: 定长读包头 (ChatServer 4B / ResourceServer 6B)"]
    B --> C{"大端字节序解析 msg_id 与 msg_len"}
    C -- "msg_len > MAX_LENGTH 非法包" --> D["关闭连接 ClearSession 防 OOM 攻击"]
    C -- "包头合法" --> E["ReadBody: 按 msg_len 定长 async_read 读完整包体"]
    E --> F["封装 LogicNode(shared_from_this, recv_node)"]
    F --> G["按 session_id 哈希路由: idx = hash(sid) % N"]
    G --> H["投入第 idx 个 WorkerShard 队列 + notify_one"]
    H --> I["对应工作线程出队并立即解锁"]
    I --> J["查 _fun_callbacks 分发表执行业务 Handler"]
    J --> K["构造 SendNode 入 _send_que 串行 async_write 回包"]
    E --> B
```

### 4.2 协议与线程模型设计要点

1. **大端 TLV 二进制协议**：
   * **`ChatServer`（4B 包头）**：`2B msg_id (uint16)` + `2B body_len (uint16)` + `JSON body`，全部按网络字节序（大端）编码；单包校验 `MAX_LENGTH` 上限，防恶意超大包耗尽内存。
   * **`ResourceServer`（6B 包头）**：`2B msg_id (uint16)` + `4B body_len (uint32)` + `JSON body`（因为 32KB 文件块 Base64 编码后约 44KB，且未来扩展单块可能超过 64KB，所以长度字段升级为 4 字节 `uint32`）。
   * **服务端拆粘包**：利用 `Boost.Asio` 的 `async_read`（注意不是 `async_read_some`），分两阶段定长读：先精确读满 4B 包头，解析出 `msg_len` 后再精确读满 `msg_len` 字节包体，读完立即发起下一次 `ReadHead`，天然不粘包、不半包。
   * **客户端拆粘包**：`QTcpSocket::readyRead` 把新字节追加到 `_buffer`，在 `forever` 循环中先判断 `_buffer.size() >= 头长`，每轮新建 `QDataStream` 按当前 `_buffer` 头部读出 `id` 和 `len`，若剩余数据不够 `len` 则置 `_b_recv_pending = true` 等待下次 `readyRead`，够了则切出包体继续循环直到消费完所有粘连包。

2. **线程模型（I/O 与业务彻底解耦）**：
   * **网络 I/O 层（`AsioIOServicePool`）**：按 CPU 核数创建多个独立的 `boost::asio::io_context`，每个 `io_context` 绑定 1 个线程并用 `executor_work_guard` 保活；`CServer` 接收新连接时轮询分配到不同 `io_context`，消除单 `io_context` 多线程的锁竞争。
   * **业务逻辑层（`LogicSystem` 分片线程池）**：启动 `max(4, hardware_concurrency)` 个 `WorkerShard`（每个分片有独立 `mutex` + `condition_variable` + `queue` + 工作线程）。入队时按 `session_id` 哈希落到固定分片：**同一连接上的所有请求严格保序（比如先登录再发消息、连续发多条消息），不同连接跨分片完全并行**；而且工作线程出队后**立刻解锁再执行 DB/gRPC 业务**，绝不持锁做同步 I/O 阻塞网络线程入队。

3. **心跳保活与僵尸连接清理**：
   * 客户端定时发 `1023 ID_HEART_BEAT_REQ`，服务端更新该 `CSession` 的最后活跃时间戳并回 `1024 ID_HEARTBEAT_RSP`；
   * 服务端定时巡检超时会话，对拔网线/客户端强杀产生的半开死连接自动 `Close()` 并清理 `CServer::_sessions`、`UserMgr` 及 Redis 状态，防止 FD 与内存泄漏。

---

## 五、跨节点实时通信与群聊/好友业务闭环

### 5.1 跨节点实时推送与通用 `ForwardNotify` 时序图（图 3）

```mermaid
sequenceDiagram
    autonumber
    participant A as Client A (连 ChatServer1)
    participant M1 as ChatServer1
    participant DB as MySQL
    participant RD as Redis
    participant M2 as ChatServer2
    participant B as Client B (连 ChatServer2)

    A->>M1: 发消息 / 建群 / 踢人 / 解散 / 退群 / 删好友
    M1->>DB: 事务落库 + 权限校验（如校验群主/群成员）
    DB-->>M1: 提交成功（返回 message_id 或受影响成员列表）
    M1-->>A: 立即回包（1018 / 1056 / 1071 / 1074 / 1078 / 1066）

    loop 遍历需要实时通知的目标 uid
        M1->>RD: GET uip_{target_uid}
        alt 目标不在线（Redis 无记录）
            M1->>M1: 跳过实时推送（对方上线后从 DB 拉取最新状态）
        else 目标在本节点 (uip == self_name)
            M1->>M1: UserMgr::GetSession(target_uid)->Send(msg_id, payload)
        else 目标在另一节点 (uip == "ChatServer2")
            M1->>M2: 从 ChatConPool 借连接调 gRPC ForwardNotify(to_uid, msg_id, payload)
            M2->>M2: 查本地 UserMgr::GetSession(to_uid)->Send(msg_id, payload)
            M2-->>B: 实时推送 (1019 / 1067 / 1072 / 1075 / 1079 / 1076)
            M2-->>M1: gRPC OK（Defer 归还 gRPC 连接回池）
        end
    end
```

### 5.2 架构巧思：为什么设计通用 `ForwardNotify`？

* **演进过程**：早期私聊文本（`NotifyTextChatMsg`）、加好友（`NotifyAddFriend`）、踢下线（`NotifyKickUser`）每个通知都要在 `.proto` 里单独定义一套 RPC 和 Service 实现，新增群聊功能（建群推送 `1067`、踢人 `1072`、解散 `1075`、退群 `1079`、双向删好友 `1076`）时样板代码爆炸。
* **抽象封装**：我在 `ChatServer/message.proto` 中新增了通用转发 RPC `ForwardNotify(to_uid, msg_id, payload)`，并在 `LogicSystem` 中统一封装 `PushNotifyToUser(to_uid, msg_id, payload)`——**业务层只管传目标 `uid`、消息 ID 和 JSON 字符串，底层自动判断是本节点直发还是经 gRPC 连接池跨节点路由**，后续扩展任何新推送类型都不用再改 `.proto`。

### 5.3 群聊与好友完整权限与一致性闭环

* **建群实时同步（`1055/1056/1067`）**：过滤内置 AI 助手（`uid=900000`），事务写入 `chat_thread`、`group_chat(owner_id)`、`group_chat_member`，回包带 `owner_id`，并通过 `PushNotifyToUser` 实时推 `1067` 给所有在线被拉成员。
* **群主管理（`1068–1075`）**：
  * 群主界面标题带 `[群主]` 标识，支持打开成员管理面板踢人（`1070/1071/1072`）与解散群聊（`1073/1074/1075`）；
  * 服务端强制校验 `group_chat.owner_id == session_uid`，非群主调用直接拒绝返回 `GROUP_PERM_DENIED (1018)`；
  * 成员被踢或退群后，发群消息时服务端校验 `IsUserInGroup`，立即拦截防止继续发消息；
  * 解散群聊在单个事务内连删 `chat_message_deleted` → `chat_message` → `group_chat_member` → `group_chat` → `chat_thread`，彻底清空聊天记录并通知全员移除本地会话。
* **非群主退出群聊（`1077/1078/1079`）**：服务端校验“在群内且不是群主”（群主只能解散），删除其 `group_chat_member` 记录，向其余在线成员推送 `1079` 实时更新群人数。
* **双向删除好友（`1065/1066/1076`）**：在事务内双向删除 `friend`、`friend_apply`（方便后续重新添加）以及私聊的 `chat_message_deleted`、`chat_message`、`private_chat`、`chat_thread`，并向对方推送 `1076` 同步移除好友和聊天记录。

---

## 六、IM 灵魂三问：不丢、不重、不乱序

面试官问：“你做的是即时通讯系统，怎么保证消息不丢、不重、不乱序？”

| 保障目标 | 本项目真实实现 | 面试官继续深挖时的进阶演进方案 |
| --- | --- | --- |
| **不乱序** | 1. 服务端 `LogicSystem` 按 `session_id` 哈希到固定分片线程，同一连接请求严格串行；<br>2. 消息落库后以 MySQL 自增 `message_id` 作为唯一全局时序基准，不信任客户端本地时钟；<br>3. 历史拉取按 `ORDER BY message_id ASC` 顺序渲染。 | 分布式分库分表后自增主键不再全局单调 → 改为按 `thread_id` 分片 + **Snowflake 雪花算法 / 会话级单调递增 `seq`**（Redis `INCR seq_<thread_id>`）定序。 |
| **不丢消息** | 1. **先落库、后回执、再推送**：只有 `AddChatMsg` 成功拿到 `message_id` 才回 `1018` 和推 `1019`；<br>2. 发送方未收到 `1018` 前消息停留在 `_unrsp_item_map`（发送中态）；<br>3. 接收方离线或弱网漏收实时推送时，重连/登录走 `1025/1029` 从 DB 补拉历史消息。 | 1. 增加客户端超时未收 `1018` 自动重发与失败红感叹号手动重发；<br>2. 引入**推拉结合（Sync 增量同步）**：客户端本地持久化每个会话已同步的 `max_msg_id`，断线重连后只拉 `message_id > max_msg_id` 的空洞消息。 |
| **不重（幂等）** | 客户端发送时给每条消息生成 UUID `unique_id`，入库回执 `1018` 带回 `unique_id`，客户端按 `unique_id` 把未回执气泡原地升级为正式 `message_id` 气泡，不会画两条。 | 防弱网客户端超时重试导致服务端重复落库 → 在 `chat_message` 增加 `(thread_id, unique_id)` 唯一索引（或 Redis 短 TTL 去重表），重复包直接返回已存在的 `message_id`。 |

---

## 七、独立文件服务：滑动窗口、断点续传与 MD5 秒传

### 7.1 大文件分块上传（滑动窗口 + 断点续传 + MD5 秒传）流程图（图 5）

```mermaid
flowchart TD
    A["客户端选中图片/文件，计算 MD5 与总大小"] --> B["向 ChatServer 发 1035 入库拿 message_id（气泡立即显示上传中）"]
    B --> C["收到 1036 后，FileTcpMgr 启动 1037 分块上传（每块 32KB）"]
    C --> D{"首块 seq=1: ResourceServer 校验 utoken_{uid}"}
    D -- "Token 无效" --> E["回 1038 TokenInvalid"]
    D -- "校验通过" --> F{"查秒传: Redis filemd5_{md5} -> 未命中查 MySQL file_object"}
    F -- "命中且文件大小一致" --> G["写短标记 fileinstant_{uid}|{md5} + FileWorker 异步创建硬链接"]
    G --> H["回 1038 instant=true，上传瞬间完成"]
    F -- "未命中" --> I["客户端按滑动窗口 (MAX_CWND_SIZE=5) 并发发多块"]
    I --> J["ResourceServer 按文件名哈希落入固定 FileWorker 串行落盘 + Redis 记录进度 uid|md5"]
    J --> K{"用户点击暂停或断线重连?"}
    K -- "恢复上传" --> L["发 1005 同步进度 -> 1006 返回已确认 seq -> seek 偏移继续续传"]
    L --> I
    K -- "全部块落盘完成" --> M["写 MySQL file_object + Redis filemd5_{md5} + 清上传进度"]
    G --> N["ResourceServer 查 Redis uip_{receiver} 经 gRPC 通知 ChatServer 推 1039"]
    M --> N
```

### 7.2 头像变更全网同步 + 并发下载隔离流程图（图 6）

```mermaid
flowchart TD
    A["用户 A 裁剪新头像并 1031 分块上传到 ResourceServer"] --> B["末块落盘 -> 更新 MySQL/Redis icon -> gRPC 广播所有 ChatServer 节点"]
    B --> C["ChatServer 推 1057 通知所有在线客户端 (含 B 与 C)"]
    C --> D["B 与 C 同时清两级内存缓存，发起 1033 下载 owner=A, name=head.png"]
    D --> E["ResourceServer 用 download_key = uid|owner_uid|name 隔离 Redis 进度并分发 DownloadWorker"]
    E --> F["B 与 C 互不干扰按 32KB 分块拉完（0 碰撞、无 1017 报错）"]
    F --> G["客户端写入带进程 PID 的独立临时文件 head.png.{pid}.tmp"]
    G --> H["末块完成原子替换目标文件（带 3 次重试），发 sig_file_downloaded"]
    H --> I["遍历 PendingAvatarLabels 弱引用表，刷新左侧列表/联系人/气泡全部头像"]
```

### 7.3 核心技术点与高频追问

1. **为什么聊天图片/文件要先发 `1035` 给 `ChatServer`，再发 `1037` 给 `ResourceServer`，最后由 `ResourceServer` 反过来通知 `ChatServer` 推 `1039`？**
   * **答法**：这是一个经典的**两阶段分离时序**：
     * 先走 `1035` 让 `ChatServer` 在 `chat_message` 落库占位（`status=0`）并拿到 `message_id`，保证发送方界面立即出现气泡与进度条；
     * 文件本体走独立 `ResourceServer`（`1037`）分块传输，完全不占聊天通道带宽；
     * 只有等 `ResourceServer` 确认**最后一块完整落盘**（或硬链接秒传完成）后，才更新状态并通过 gRPC 通知接收方所在的 `ChatServer` 推送 `1039`——确保接收方收到消息那一刻，文件在服务端已经是 100% 可下载状态，不会出现“点开图片报 404”。
2. **滑动窗口（`MAX_CWND_SIZE = 5`）怎么工作的？乱序回执怎么办？**
   * **答法**：普通一问一答（停等协议）在高延迟公网下带宽利用率极低。客户端 `FileTcpMgr` 维护全局在途窗口 `_cwnd_size`（上限 5 块，每块 `32KB`），发一块窗口 `+1`，收到对应 `seq` 的 `1038` 回执后从 `_flighting_seqs` 移除并窗口 `-1` 补发新块；同时用集合 `_rsp_seqs` 推进**连续已确认游标 `_last_confirmed_seq`**，哪怕网络抖动导致回执乱序，进度条和续传游标也绝不会跳着涨。
3. **MD5 秒传为什么用“硬链接”而不是直接拷贝，也不共用同一个文件路径？**
   * **答法**：
     * 相比文件拷贝，POSIX 硬链接几乎零磁盘空间占用、毫秒级完成；
     * 相比所有用户直接共享一条路径，硬链接让每个发送者目录 `output/static/<sender>/<unique_name>` 下都有独立目录项，未来删除某一条消息的附件时只减少 inode 引用计数，绝不会误删其他用户引用的文件本体；
     * 同时把 `md5 → file_path` 持久化到 MySQL `file_object` 表，Redis 只做热缓存，彻底解决 Redis 重启后秒传失效的问题。

---

## 八、数据库表结构与 SQL 并发设计

### 8.1 MySQL 核心表 E-R 关系图（图 8）

```mermaid
erDiagram
    user ||--o{ friend : "self_id / friend_id"
    user ||--o{ friend_apply : "from_uid / to_uid"
    chat_thread ||--o| private_chat : "thread_id (type=private)"
    chat_thread ||--o| group_chat : "thread_id (type=group)"
    group_chat ||--o{ group_chat_member : "thread_id"
    chat_thread ||--o{ chat_message : "thread_id"
    chat_message ||--o{ chat_message_deleted : "message_id + uid"

    user {
        int uid PK "Unique, 1001+"
        varchar name
        varchar email "Unique"
        varchar pwd
        varchar icon
    }
    friend {
        int id PK
        int self_id
        int friend_id
        varchar back "好友备注"
    }
    chat_thread {
        bigint id PK
        enum type "private / group"
    }
    private_chat {
        bigint thread_id PK
        bigint user1_id "min(u1,u2) 联合唯一"
        bigint user2_id "max(u1,u2) 联合唯一"
    }
    group_chat {
        bigint thread_id PK
        varchar group_name
        bigint owner_id "群主 uid"
    }
    group_chat_member {
        bigint thread_id PK
        bigint user_id PK
    }
    chat_message {
        bigint message_id PK "自增定序"
        bigint thread_id "idx_thread_message"
        bigint sender_id
        text content
        tinyint msg_type "0文本 1图片 3文件"
    }
    chat_message_deleted {
        bigint message_id PK
        int uid PK
    }
    file_object {
        char md5 PK
        bigint file_size
        varchar file_path
        int ref_count
    }
```

### 8.2 面试官最爱问的 4 个数据库设计细节

1. **为什么抽象出 `chat_thread` 统一管理私聊和群聊？**
   * 私聊和群聊共享同一个自增 `thread_id` 命名空间，使得 `chat_message` 表、会话列表加载（`1025/1026`）、历史消息分页（`1029/1030`）、客户端 `ChatThreadData` 全链路统一按 `thread_id` 索引，无需维护私聊/群聊两套消息表。
2. **私聊表 `private_chat` 怎么防止 A 和 B 同时发消息建出两条私聊记录？**
   * 写入和查询前统一做归一化：`uid1 = min(a, b)`、`uid2 = max(a, b)`，并在 `(user1_id, user2_id)` 上建联合唯一索引 `uniq_private_thread`，配合事务保证任意并发下两人之间有且仅有一条私聊线程。
3. **历史消息为什么用游标分页而不是 `LIMIT offset, size`？**
   * `LoadChatMsg` 使用 `WHERE thread_id = ? AND message_id > ? ORDER BY message_id ASC LIMIT pageSize + 1`，走联合索引 `idx_thread_message(thread_id, message_id)`：
     * 避免了 `OFFSET` 深分页回表扫描大量无效行；
     * 多查 1 条即可精确判断 `load_more`，省去一次 `COUNT(*)`；
     * 翻页过程中即使有新消息插入，也不会出现传统 `OFFSET` 的数据重复或漏读。
4. **单条消息删除 vs 解散群/双向删好友，为什么一个逻辑删、一个物理删？**
   * 右键删除单条消息只影响自己视角（类似微信“删除”而非“撤回”），所以在 `chat_message_deleted(message_id, uid)` 插入一条标记，拉取历史消息时用 `NOT EXISTS` 过滤，完全不动对方记录；
   * 而群主解散群聊、双向删除好友需要彻底清空双端数据，因此在 MySQL 事务内先用 `SELECT ... FOR UPDATE` 锁住群/私聊行校验权限，再按外键逻辑顺序物理删除关联表，并用 `Defer` 确保异常回滚且恢复连接 `autocommit=true`，不污染连接池。

---

## 九、Qt6 桌面客户端架构与可靠性优化

1. **两级头像内存缓存 + 弱引用异步回显（`ChatClient/global.cpp`）**：
   * 第一级 `QPixmapCache` 按磁盘路径缓存原图解码结果；第二级 `ScaledCache` 按 `icon#owner_uid@WxH` 缓存缩放后像素，避免列表滚动时反复全图解码 + `SmoothTransformation` 缩放卡顿主线程；
   * 控件通过 `LoadAvatarPixmap(QLabel*, ...)` 注册进 `PendingAvatarLabels`（存 `QPointer<QLabel>` 弱引用，控件销毁自动失效不会野指针），收到 `1057` 或下载完成 `sig_file_downloaded` 后自动刷新全部关联的左侧会话项、联系人项与聊天气泡。
2. **多开进程 PID 隔离临时文件**：
   * 同一台机器多开客户端时共享缓存目录，头像下载写入 `head.png.<pid>.tmp`，末块完成再原子替换目标文件（加 3 次重试），彻底消除多进程写同一个 `.tmp` 互相删改导致的坏图。
3. **异步弹窗调度防阻塞 TCP 事件循环**：
   * Qt 中若在 `QTcpSocket::readyRead` 触发的直连槽里同步调用 `QDialog::exec()` 或 `QMessageBox::information()`，会启动嵌套事件循环且 Qt 会暂停该 socket 的 `readyRead` 派发，导致弹窗打开期间收不到回包与心跳；
   * 统一改为 UI 立即响应状态变更，弹窗通过 `QTimer::singleShot(0, this, ...)` 推迟到下一轮事件循环弹出，保证网络收发永不被 UI 阻塞。
4. **内置 AI 助手（`uid=900000`）**：
   * 服务端登录时幂等确保每个用户都有 AI 助手好友，建群时前后端双重过滤排除该 uid；客户端 `AiClient` 直连阿里云百炼大模型 API，API Key 仅保存在用户本机配置，不上传业务服务端。

---

## 十、C++ 底层与网络编程“八股联动”

面试官经常从你的项目里顺手抽查 C++ 与网络底层八股，下面这 6 道题**直接把八股和你的源码绑在一起答**：

| 面试官顺藤摸瓜问什么 | 结合你项目的标准高分答法 |
| --- | --- |
| **1. Boost.Asio 是 Reactor 还是 Proactor？** | Asio 接口设计是 **Proactor（异步完成通知）** 模式，但在 Linux 底层其实是用 **epoll（Reactor）模拟 Proactor**——由 Asio 内部在 epoll 就绪后替你完成 `read/write` 系统调用，再回调你的 completion handler；在 Windows 下才真正走内核 IOCP Proactor。 |
| **2. `CSession` 为什么要继承 `std::enable_shared_from_this`？** | 因为 `async_read`/`async_write` 是异步的，发起后函数立刻返回，如果在回调执行前连接被 `CServer::ClearSession` 从 map 移除，对象就会析构导致回调访问悬空 `this` 崩溃。通过 `auto self = shared_from_this()` 捕获进回调 lambda（伪闭包），把 `CSession` 生命周期延长到所有异步回调结束。 |
| **3. 为什么 `CSession` 要维护发送队列 `_send_que`，不能直接调 `async_write`？** | `Boost.Asio` 的 `async_write` 内部是多次 `async_write_some` 组成的复合异步操作，**不能对同一个 socket 并发发起多个 `async_write`**，否则两个包的字节会在内核发送缓冲区交错写乱。所以必须加互斥锁入 `_send_que`：仅当队列从空变成 1 时才发起 `async_write`，并在 `HandleWrite` 回调里 `pop` 后继续发队头下一条。 |
| **4. 你的 MySQL / Redis / gRPC 连接池怎么防连接泄漏、虚假唤醒和死连接？** | ① **防泄漏**：每个使用点都用自定义 RAII 工具类 `Defer`（析构时执行归还 lambda），哪怕中途提前 `return` 或抛异常也保证归还连接；<br>② **防虚假唤醒**：出池等待用 `cond_.wait(lock, predicate)` 带谓词循环检查；<br>③ **防死连接**：`MySqlPool` 有后台保活线程定期对空闲超时的连接执行 `SELECT 1`，捕获 `SQLException` 后自动销毁重建连接。 |
| **5. 为什么监听 socket 要开 `reuse_address(true)`？** | 服务端快速重启时，旧进程残留的 `TIME_WAIT` 连接会占用端口导致 `bind` 报 `Address already in use`；在 `CServer` 构造中先 `open` → `set_option(reuse_address(true))` → 再 `bind`，保证热重启秒级拉起成功。 |
| **6. 线程安全怎么保证？如何避免死锁和锁粒度过大？** | ① `LogicSystem` 分片队列出队后**先 `unlock()` 再执行业务/DB**，绝不持锁做网络/磁盘 I/O；<br>② `StatusServer::getChatServer` 锁内仅拷贝服务快照，锁外查 Redis；<br>③ `CServer::ClearSession` 锁内只摘除 map 元素并取出 `uid`，释放锁后再去调 `UserMgr::RmvUserSession`，避免两把锁嵌套形成死锁环。 |

---

## 十一、架构瓶颈与演进方案（开放题冲高分）

面试官最后常问：**“如果这套系统在线用户涨到 10 万、出现千人大群，现在的设计有哪些瓶颈？你会怎么演进？”**

按以下 4 点从容作答，立刻体现架构视野：

1. **群聊扩散模型与大群优化**：
   * 当前群聊采用**读扩散**模型：一条群消息只在 `chat_message` 写 1 份，按 `thread_id` 存，在线成员遍历 `group_chat_member` 实时推送，离线成员上线自己拉。优点是写放大极低，天然适合中大群；
   * **演进**：如果出现千人/万人大群，单次遍历推送会变慢，可以把群成员列表按 `ChatServer` 节点分组做**批量合并 gRPC 转发**（每个目标节点只发 1 次 RPC 带 uid 列表，而不是每个成员发 1 次 RPC），并结合本地热点群成员缓存减少 DB 查询。
2. **消息异步削峰与存储扩展**：
   * 当前消息是同步写 MySQL 再回执，高并发峰值时 DB 写入是第一瓶颈；
   * **演进**：引入 **Kafka / RocketMQ** 削峰，消息先分配有序 `seq` 实时投递并写入 MQ，由消费者批量聚合写入 MySQL；历史消息按 `thread_id` 做水平分库分表，冷数据归档到对象存储或 TiDB/HBase。
3. **服务发现与高可用**：
   * 当前 `StatusServer` 单点、各节点列表静态写在 `config.ini`；
   * **演进**：引入 **etcd / Consul** 做服务注册发现与心跳摘除，`ChatServer` 启动自动注册、宕机自动下线，`StatusServer` 多实例无状态部署并用 Nginx/LVS 做入口高可用。
4. **文件存储与传输安全**：
   * `ResourceServer` 单机磁盘改为对接 **MinIO / 阿里云 OSS + CDN**，元数据与秒传索引仍走 `file_object`；
   * 公网链路升级 **HTTPS / TLS** 加密，Token 拆分为短期一次性建连票据 + 可续期会话令牌，密码由简单异或升级为 **Argon2 / bcrypt 加盐哈希**。

---

## 十二、5 个真实排障 STAR 案例库

> 面试问 **“你在这个项目里遇到最难查 / 印象最深的 Bug 是什么？”**，直接任选 1~2 个按下面 STAR 结构讲，真实感拉满！

### 案例 1：多端并发下载同一头像触发 `err 1017` 导致列表头像不刷新（推荐首选！）
* **S（现象）**：3 个账号同时在线，账号 A 修改头像后，账号 B 左侧列表头像立即同步更新，但账号 C 左侧列表一直停在旧头像，一开始怀疑是跨消息节点推送丢失。
* **T（排查）**：逐行核对服务端与客户端日志，发现 `ChatServer1` 和 `ChatServer2` 在同一毫秒内都成功推送了 `1057` 通知，排除跨节点问题；继续查客户端日志发现账号 C 在下载 `head.png` 第 3 块时收到 `ResourceServer` 返回的 `err 1017 (FileSeqInvalid)`，导致下载中断、`sig_file_downloaded` 未触发。
* **A（根因与修复）**：定位到两处并发竞态：① `ResourceServer` 存下载进度的 Redis Key 只用了 `owner_uid|name`（`1002|head.png`），没带请求者 `uid`，导致 B 和 C 同时下载 A 的头像时，后发的 `seq=1` 覆盖了先发者的进度；② 本机多开客户端共享缓存目录，并发写同一个 `head.png.tmp` 互相踩踏。修复方案：服务端 Key 改为 `uid|owner_uid|name` 并按完整 Key 哈希分发 `DownloadWorker`，客户端头像临时文件改为带进程 PID 隔离（`head.png.<pid>.tmp`）并增加原子替换重试。
* **R（结果）**：编写 Python 交错并发分块测试脚本复现原竞态，双端均 0 报错且文件 SHA-256 完全一致，三账号实测同步刷新彻底解决。

### 案例 2：公网高延迟下 TCP 粘包导致整条流包头错位崩溃
* **S（现象）**：本地回环测试一切正常，切到公网环境后客户端偶发解析出 `Message ID: 31498` 之类的乱码包头，随后整条连接卡死收不到任何消息。
* **T（排查）**：本地抓包与日志比对发现，公网抖动时服务端连续回包会粘在一个 TCP 段里到达 `readyRead`，第一条正常解析，第二条开始偏移全部错乱。
* **A（根因与修复）**：查 `ChatClient/tcpmgr.cpp` 发现 `QDataStream in(&_buffer, QIODevice::ReadOnly)` 被构造在了 `forever` 循环外部，循环内调用 `_buffer = _buffer.mid(...)` 截断缓冲区后，外部 `QDataStream` 的内部读游标并没有归零，导致下一轮跳读了包头字节。将 `QDataStream` 移入 `forever` 循环内部每轮按 `_buffer` 头部重新解析，并改用 `_buffer.remove(0, len)` 就地消费。
* **R（结果）**：公网连续粘包与高并发压测下再未出现包头错位。

### 案例 3：群主打开群成员管理弹窗期间 TCP 冻结 23 秒不收包
* **S（现象）**：群主打开“群成员管理”弹窗踢出一名成员后，客户端标题上的群人数没有立刻变化，直到 23 秒后关闭弹窗的那一瞬间，日志里才一次性涌出 `1071` 踢人回包、多条 `1024` 心跳回包和新消息 `1019`。
* **T（排查）**：对照服务端发送时间戳（0ms 即已发出 `1071`）和客户端 `readyRead` 日志时间戳（延迟 23 秒），确认问题在客户端事件循环。
* **A（根因与修复）**：客户端收到 `1069` 后在 `QTcpSocket::readyRead` 的直连槽调用栈里同步执行了模态弹窗 `dlg.exec()`（以及 `1072/1075` 里的 `QMessageBox::information()`）。Qt 的 `QSocketNotifier` 在当前 `readyRead` 槽未返回前会屏蔽同一 socket 的重入通知，导致整个弹窗存活期间 TCP 彻底“失聪”，超时甚至会被心跳踢断。将所有由网络信号触发的弹窗改为 `QTimer::singleShot(0, this, ...)` 异步弹出。
* **R（结果）**：弹窗打开期间心跳、踢人回包与聊天推送实时到达，彻底消除网络卡顿与误断线风险。

### 案例 4：刚加完好友无法立刻建群 & 跨节点建群成员端不同步
* **S（现象）**：通过好友验证后立刻点“发起群聊”，成员选择框里找不到刚加的好友；且建群后，连在另一个 `ChatServer` 节点的被拉好友看不到新群，必须重登才出现。
* **T（排查）**：检查 `UserMgr` 好友数据结构与 `ChatServer` 建群回调逻辑。
* **A（根因与修复）**：① 客户端 `AddFriend(AuthRsp/AuthInfo)` 只插入了 `_friend_map`，漏掉了供建群对话框遍历的 `_friend_list`，且没有过滤内置 AI 助手；补齐双容器原子更新与去重并过滤 AI 账号。② 建群原先只给发起人回 `1056`，没给其他成员推送；在 `ChatServer` 新增通用跨节点 gRPC `ForwardNotify` 和 `1067` 建群推送，全员无论在哪个节点都能实时看到新群。
* **R（结果）**：新加好友秒级可建群，跨节点双端实时同步出现新群聊。

### 案例 5：删除好友残留记录与解散群聊权限越权防范
* **S（现象）**：初版删除好友仅单侧删 `friend` 表，对方列表仍有残影且聊天记录未清；新增群聊后需要防止非群主越权踢人/解散、以及被踢/退群成员继续往群里发消息。
* **T（排查）**：梳理好友与群聊状态机及关联表依赖。
* **A（根因与修复）**：升级为 `DeleteFriendBothSides` 与 `DissolveGroup` 数据库事务，事务内先加行锁校验 `owner_id` 再连删 `chat_message_deleted`、`chat_message`、关系表与 `chat_thread`，并推送 `1075/1076` 实时同步双端清理本地缓存；群发消息 `DealChatTextMsg` 强制校验 `IsUserInGroup`，拦截已退群/被踢成员。
* **R（结果）**：实现好友与群聊全生命周期权限与数据强一致。

---

## 附录：简历关键词 → 必考追问速查表

> 面试前 10 分钟快速过一遍，确保你简历上每一个**加粗词**都能张口就来！

| 简历里的加粗关键词 | 面试官大概率第一问 | 你立刻要打出的核心关键词 |
| --- | --- | --- |
| **微服务拆分架构** | 为什么要拆这 5 个服务？ | 接入短连 vs 长连解耦、长连水平扩展、大文件高带宽隔离、外部 SMTP 异步隔离 |
| **Boost.Beast + gRPC** | 为什么 HTTP 用 Beast，内部用 gRPC？ | 同生态共享 Asio 模型 + HTTP/2 多路复用 + Protobuf 强契约 + 跨语言（调 Node.js） |
| **Redis 节点在线负载** | 怎么选节点的？锁会不会卡并发？ | `HGET logincount` 最小连接数 + 锁内只拷快照锁外查 Redis + 演进两选一防羊群 |
| **UUID 登录鉴权 Token** | Token 怎么生成、存哪、怎么校验？ | UUID 写 `utoken_<uid>` + `ChatServer`/`ResourceServer` 首块共享校验 + 重登覆盖失效 + 演进双 Token & TTL |
| **Boost.Asio IOServicePool** | 底层怎么跑多线程？为什么多 `io_context`？ | 一线程一 `io_context` + epoll 模拟 Proactor + 减少锁竞争 + `enable_shared_from_this` 保活 |
| **大端 TLV 二进制协议** | 怎么解决粘包和半包？踩过什么坑？ | 4B/6B 定长包头 + 服务端两段 `async_read` + 客户端循环切包 + 讲案例 2（公网流游标错位） |
| **uid/连接线程分片** | 多线程处理消息怎么保证不乱序？ | `LogicSystem` 按 `session_id` 哈希到固定分片线程串行 + 出队立刻解锁 + MySQL `message_id` 定序 |
| **Redis 全局路由 + gRPC 连接池** | A 在节点 1、B 在节点 2 怎么发消息？ | 查 `uip_B` → 借 `ChatConPool` 调通用 `ForwardNotify` → 节点 2 查本地 session 推送 |
| **分布式锁（同账号互踢）** | 两设备同一毫秒登录同一账号怎么办？ | `SET lock:lock_<uid> uuid NX EX` + Lua 原子比对删除 + `Defer` 释放 + 跨节点 gRPC 踢旧连接 |
| **6B 协议头 + 滑动窗口** | 为什么文件头 6 字节？滑动窗口怎么控？ | 4B 长度支持大块 + `MAX_CWND_SIZE=5` 并发在途 + `_last_confirmed_seq` 防乱序回执 |
| **按用户维度隔离并发进度** | 怎么支持断点续传？并发下载踩过什么坑？ | 上传 `uid\|md5` + `1005` 同步续传；下载 `uid\|owner_uid\|name` + 讲案例 1（并发下头像 `1017`） |
| **MySQL 索引 + 文件硬链接秒传** | Redis 重启秒传还在吗？为什么用硬链接？ | `file_object` 表兜底持久化 + 零空间拷贝 + 各发送者目录项独立删除不误伤本体 |
| **游标分页加载** | 历史消息为什么不用 `LIMIT offset`？ | `message_id > last_id LIMIT N+1` 走联合索引，免深分页回表、防新消息导致重复/漏读 |
| **两级头像内存缓存** | 怎么优化 Qt 列表滚动卡顿？ | `QPixmapCache` 原图缓存 + `ScaledCache` 缩放缓存 + `QPointer` 弱引用表异步回显 |
| **PID 隔离临时文件 / 异步弹窗调度** | 客户端遇到过哪些并发/阻塞问题？ | 多开共享目录用 `.<pid>.tmp` 隔离；`QTimer::singleShot(0)` 避免模态弹窗冻结 TCP 事件循环（讲案例 3） |
