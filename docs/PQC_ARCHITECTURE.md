# Shardora 全面抗量子（PQC-only）架构

本文按分支 `pqc2612` 的当前代码编写，取代 `LWE_SIS_PQ_THRESHOLD_DESIGN.md` 第 29 节的"开关式"描述。那份文档保留为方案调研的历史记录（Falcon+LaBRADOR、Lemur 等路线的比较与实测数据）。

本文的每条结论都标明依据：**[代码]** 表示读过源码，**[已运行]** 表示在服务器上跑过，**[未验证]** 表示没有实际跑过。

## 1. 总览

- 不再有开关，不再有 BLS。全网只有一套密码体系：ML-DSA-44（liboqs）。
- 节点身份、创世成员、用户账户、交易签名、共识投票、QC，全部使用 ML-DSA-44。
- 门限签名被替换为"签名者位图 + 各成员的独立签名"。没有 DKG，没有群公钥。
- 创世后每个周期轮换一部分位置（默认 10%），新成员用自己的账户公钥接任。
- BLS 代码文件仍在仓库里，只是不再被调用，还没有物理删除。**[代码]**

| 项 | 数值 | 依据 |
|---|---|---|
| 公钥 | 1312 B | liboqs `ml_dsa_44` **[代码]** |
| 私钥 | 2560 B | 同上 |
| 签名 | 2420 B | 同上 |
| 地址 | `keccak256(公钥)[0:20]` | `Oqs::GetAddress`、SDK `get_oqs_address` **[代码]** |
| 节点私钥文件格式 | 私钥 ‖ 公钥，共 3872 B，hex 写入配置 `prikey` | `Oqs::SetPrivateKey` **[代码]** |

liboqs 不能由私钥推出公钥，所以节点密钥必须把两者放在一起。

## 2. 用户侧：抗量子账户与交易

### 2.1 账户

账户就是一对 ML-DSA-44 密钥。地址由公钥哈希得到，与节点身份的规则相同。服务端按交易里公钥的长度判断密钥类型 **[代码]**（`tx_pool_manager.cc`）：

| 公钥长度 | 类型 |
|---|---|
| 64 B | 国密 SM2（GmSsl） |
| 大于 128 B | ML-DSA-44 |
| 其余 | ECDSA |

Python SDK（`clipy/shardora_sdk.py`）按私钥长度大于 128 判断走 ML-DSA 路径 **[代码]**。

### 2.2 交易哈希与签名

交易哈希由 `pools::GetTxMessageHash` 计算，`keccak256`（国密公钥时用 SM3）**[代码]**（`src/pools/tx_utils.h`）。按下列顺序拼接，数值均为小端 8 字节：

1. `nonce`
2. `pubkey`
3. `to`
4. `amount`
5. `gas_limit`
6. `gas_price`
7. `step`（有则写）
8. `contract_code`（有则写）
9. `contract_input`（有则写）
10. `contract_prefund`（有则写）
11. `key`，以及有 `value` 时的 `value`

用户对这个 32 字节哈希做 ML-DSA-44 签名，签名长度 2420 B。

### 2.3 发送

SDK 的 `send_oqs_transaction` 向节点 HTTP 接口 `/oqs_transaction` 提交表单 **[代码]**：`nonce`、`pubkey`、`to`、`amount`、`gas_limit`（SDK 固定 5000000）、`gas_price`（固定 1）、`shard_id`、`type`（交易步骤）、`sign`，以及可选的 `bytes_code`、`input`、`prefund`、`key`、`val`。

服务端的处理 **[代码]**（`http_handler.cc`）：
1. 由公钥算出地址，要求 `from != to` 且地址长度为 20。
2. 重建交易并计算哈希，用 `Oqs::Verify` 验签，失败则拒绝。
3. 取 `GetAccountInfo(addr)`，账户不存在则返回 `kAccountNotExists`。
4. 进入交易池。进入交易池时 `tx_pool_manager.cc` 会再验一次签名。

nonce 的取法：SDK 查询当前 nonce 后加 1。执行合约和合约退款时，nonce 所属的键是 `to + 本人地址`，其余交易用本人地址 **[代码]**。

**账户必须先在链上存在。** 签名通过后，如果链上查不到这个地址，交易被拒绝（`kTxInvalidAddress`）。新账户如何在链上被创建，我没有在代码里核实，这里不做断言。**[未验证]**

### 2.4 合约部署与执行

合约字节码由 EVM 执行，与签名算法无关。区别只在交易由哪种密钥签名。SDK 的 PQ 分支 **[代码]**：

| 操作 | `step` | 说明 |
|---|---|---|
| 部署合约 | `kCreateContract`(6) | 合约地址由 `calc_create2_address(sender, salt, 含构造参数的字节码)` 计算；SDK 部署时固定带 `prefund=10000000` |
| 部署库 | `kCreateLibrary`(14) | 服务端检查字节码合法 |
| 设置 gas 预存 | `kContractGasPrefund`(7) | 预存金额放在 `prefund` |
| 调用合约 | `kContractExcute`(8) | `input` 为 ABI 编码的调用数据 |
| 退还预存 | `kContractRefund`(18) | |

预存的标识是"合约地址 + 用户地址"，查询接口把它当作地址使用。

**这些用户侧路径我只读了代码。本轮在新链上没有用 ML-DSA 账户发过普通转账、部署或调用合约。** **[未验证]** 创世账户文件 `init_accounts<N>` 仍是 ECDSA 密钥，`tx_cli` 里的压测工具也仍然用 ECDSA。

## 3. 节点身份与创世

### 3.1 节点身份 **[代码]**

- `security::Oqs` 是节点身份实现。`InitSecurity`、`UpdatePrivateKey` 和 `-K` 命令都构造 `Oqs`。
- 配置 `prikey` 必须是 3872 字节的 hex。不是这个长度会直接初始化失败。
- `Oqs::Encrypt`/`Decrypt` 用于本地加密落盘，用传入密钥的 `keccak256` 派生 32 字节 AES 密钥，因为 AES 只接受 16/24/32 字节密钥。
- `Oqs::GetEcdhKey` 返回错误。ML-DSA 没有密钥协商，已经没有调用方需要它。
- 日志里打印私钥的两行已删除。

### 3.2 创世工具 **[已运行]**

命令仍是 `-U`（根分片）、`-S 3`（分片 3）、`-C`。变化：

- `shards<N>` 文件每行 `<私钥‖公钥 hex>\t<公钥 hex>`，由 `Oqs::GenerateKeyPair` 生成。旧的 32 字节 ECDSA 文件无法使用，需删除后重新生成。
- 创世工具本身也要有一个节点身份。把配置里的 `prikey` 设为 `GENERATE`，工具会生成临时密钥，仅限创世命令使用。
- `CreateNodePrivateInfo` 不再做 BLS DKG，只设置创世成员的身份和 `JoinElectInfo`（公钥、地址）。
- 创世区块的 QC 由前 `n - ⌊(n-1)/3⌋` 个创世成员用 ML-DSA 签名，`pq_slot_epoch = 0`。位置表还没有任何快照时，epoch 0 的 QC 回退到最早的快照验证。
- `bls_pk` 文件仍会被写出，但不再使用。

### 3.3 其他必须改动的点

| 位置 | 改动 | 原因 |
|---|---|---|
| `network/bootstrap.cc` | 引导节点公钥长度允许 1312 B | 原先只接受 33 B 压缩公钥，节点启动即崩溃 |
| `block/block_manager.cc`、`vss/vss_manager.cc` | PQ 的 QC 不使用签名字节 | 签名字节会因成员不同而不同 |

## 4. 共识：位置表与 QC

### 4.1 位置表（`src/pq/slot_table.*`）

每个共识位置对应一个公钥，位置的公钥就是该成员的账户公钥（选举块里 `in[i].pubkey`）。位置表记录每个位置的所有者、公钥和接任的 epoch，并保留历史快照，使旧 QC 能用它所在 epoch 的表验证。

### 4.2 投票与 QC **[已运行]**

- 投票：成员用自己的 ML-DSA 私钥对 QC 消息哈希签名，放在 `VoteMsg.pq_sig`。
- 收票：leader 逐张验签，同一成员重复票不计，达到法定人数后聚合。
- 法定人数：`n - ⌊(n-1)/3⌋`（1024 节点为 683）。
- QC 内容：`pq_suite`、`pq_signers`（位图，尾部多余的位必须为零）、`pq_proof`（每个签名前带 4 字节长度，按位图顺序拼接）、`pq_slot_epoch`。
- `sign_x` 保留为占位字符串，来自证明的哈希，使现有"有签名"的检查继续成立。验证时要求占位字符串与证明一致。
- **没有 PQ 证明的 QC 一律拒绝**，不再有 BLS 分支。

### 4.3 消息认证

原先 follower 发给 leader 的消息用 ECDH 共享密钥加密消息哈希来认证。ML-DSA 没有 ECDH，现在改为对头部哈希做 ML-DSA 签名，仍放在原来的 `ecdh_encrypt` 字段里，`VerifyFollower` 用成员公钥验签 **[代码]**。这个字段名已经不准确，只是为了不改 proto 而沿用。

### 4.4 跨分片 QC

验证其他分片的 QC 时，本节点没有对方的位置表。现在改为取该分片在 QC 的选举高度的成员列表，用成员公钥验证 **[代码]**。轮换之后对方的位置表与成员列表可能不同，这一点还没有处理，见第 7 节。

### 4.5 QC 的大小与成本

QC 随人数线性增长，每个签名 2424 B（含长度）。1024 节点、683 个签名时约 1.6 MB，验证需要 683 次 ML-DSA 验签。`MlDsaBackend` 的聚合就是拼接，没有压缩。LaBRADOR 或 Lemur 的压缩路线仍可接入 `PqBackend` 接口，但没有实现。**1024 节点的网络传输与验证耗时我没有测过。**

## 5. 选举与轮换

### 5.1 流程 **[已运行]**

1. 时间块每约 90 秒产生一个（`kRotationPeriod` 120 秒减 30 秒）。
2. 根分片出选举统计交易，决定淘汰哪些老成员、接纳哪些新成员。
3. 选举块落链后，`HandleElectionBlock` 调用 `PqOnElection`。
4. 第一次（没有位置表）用全体成员的账户公钥建表；之后按种子选出被淘汰的位置，由尚无位置且公钥已知的成员接任。
5. 种子是 vss 的 `EpochRandom`，所有节点相同，所以结果相同。

创世选举块直接从数据库加载，不经过 `HandleElectionBlock`，因此 `PqCrypto` 在没有位置表时通过回调按需建表。

淘汰比例默认 100‰（10%），配置项 `pq_rotate_permille`，位置数不够时至少取 1 个。

### 5.2 移除的 BLS 依赖

- 选举块的 BLS 公钥与共同公钥不再使用；`ElectManager` 不再比较 BLS 公钥个数；`ElectItem` 的 `valid_leaders` 取全体成员。
- 加入选举交易不再带 `g2_req`。`join_elect_tx_item.cc`、`tx_pool_manager.cc`、`network_init.cc` 中的 `g2_req` 检查与生成已删除。
- `AddBlsConsensusInfo`、`CheckBlsConsensusInfo` 不再调用，`BlsManager` 的定时与选举回调不再调用。

### 5.3 选举块的 `prev_elect_height`

原来这个字段由 `AddBlsConsensusInfo` 顺带写入。去掉 BLS 之后它变成 0，所有选举块都被 `ProcessPrevElectMembers` 当成已处理而丢弃，选举高度永远停在 1。现在 **[已运行]**：

- 提案端把它写成该分片最近一个已存储选举块的**区块高度**（新增 `ElectManager::LatestElectBlockHeight`）。
- 验证端检查它与本地一致，不一致则拒绝。

### 5.4 时间块

创世时间块在节点启动阶段处理，那时创建时间块交易的回调条件可能不满足，交易没有建出来，之后再也没有时间块。现在 `HasTimeblockTx` 在交易为空且已有时间块高度时按需创建 **[已运行]**。

### 5.5 测试开关

`test_replace_count`（配置，默认 0 即关闭）。设为 N 后，每次选举固定淘汰 N 个老成员、补入 N 个新成员，上限为成员数的三分之一，N 至少取 1。关闭时走原来的比例逻辑。**仅用于测试，生产不要打开。**

## 6. 验证结果

测试环境：服务器 121.40.200.145 的构建容器内，Debug 构建，每个节点是同一容器里的独立进程。

### 6.1 已通过

| 项 | 结果 |
|---|---|
| `src/pq` 独立测试 | 全部通过；8 个签名者的 QC 约 19 KB |
| `security_test` | 64 个全部通过，含 Oqs 的签名、验签、密钥重载、加解密 |
| 4 根节点 + 4 分片节点，ML-DSA 创世 | 两个分片都出块，根分片 pool 高度到 7，分片 3 到 4；`pq verify qc failed` 为 0 |
| 9 节点（4+4+1 个新节点），`test_replace_count=1`，约 13 分钟 | 老节点在选举高度 10 和 14 两次更新位置表，时间差小于 0.1 秒；新节点也在同样高度更新；日志为 `candidates 1, retire quota 1`；无 core 文件 |
| 新节点参与共识 | 新节点日志里有 1363 条签名/投票相关记录 |

### 6.2 测试中发现并修复的问题

1. 创世选举块从数据库加载，位置表一直为空（5.1）。
2. 本地链只把 `sign_x`、`sign_y` 复制到区块的 QC，`pq_*` 字段丢失。
3. 分片节点拿本分片的位置表验其他分片的 QC，必然失败（4.4）。
4. 选举块 `prev_elect_height` 丢失（5.3）。
5. 时间块交易未创建（5.4）。
6. 新节点崩溃两次，都是对空的"已提交块"指针解引用：`Hotstuff::VerifyViewBlock` 与 `ViewBlockChain::GetViewBlockWithView`。这两处在原代码里就存在，新加入的节点第一次触发。已加空指针保护。
7. `Oqs` 的 `static const` 成员缺少类外定义，测试链接失败；`Encrypt`/`Decrypt` 直接用 3872 字节密钥会失败。

## 7. 已知限制与未验证项

1. **用户侧未在新链上验证。** ML-DSA 账户的转账、部署合约、调用合约、预存与退款，本轮没有端到端运行。新账户如何在链上创建也没有核实。
2. **规模只到 9 个进程。** 1024 节点的 QC 大小、验证耗时、网络传输，没有测。QC 约 1.6 MB 是按单个签名大小推算的。
3. **跨分片 QC 在对方轮换后的验证**还只用选举高度的成员列表，没有对方的位置表，没有验证。
4. **新节点的 13 条 `handle propose message failed`** 没有查原因，推测是刚加入时同步落后。
5. **选举高度 2 和 6 出现 `candidates 0`**，没有确认是时机问题，还是候选没有进入统计。
6. **没有核对新节点占用的位置是否正好是被淘汰的那个。**
7. **每张票都要对证明做一次 SHAKE256 来算占位字符串**，输入 2.5 到 5 KB，在高并发下开销没有评估。
8. **BLS 代码没有物理删除**，`ElectManager` 里留有 `common_pk_zero` 占位。
9. **只测了 Debug 构建**，每个节点日志在 13 分钟内超过 1.7 GB。
10. **没有做密码学评审。** 安全性依赖 ML-DSA-44 的个体签名，法定人数规则与原来的 BFT 假设一致。
11. 节点之间的传输层、DHT 的节点标识等其他处还有哪些地方假设公钥是 33 字节，只修了启动时必现的 `bootstrap.cc` 一处，没有全面排查。
12. `ecdh_encrypt` 字段现在装的是 ML-DSA 签名，字段名有误导性。
