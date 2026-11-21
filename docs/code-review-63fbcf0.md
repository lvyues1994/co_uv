# co_uv 代码审查报告

## 本轮修复（基于 `abb6a17`）

| 审查项 | 结果 |
| --- | --- |
| P2 · Channel 记录接纳异常 | 每次发送自行保存异常，异常处理无需扩容。两个失败发送按相反顺序领取结果时，均得到自己的异常。也修复了恢复时访问已销毁 Channel 的 P1。[实现](../include/uvco/sync/channel.hpp#L85) · [回归测试](../tests/sync_tests.cpp#L1460) |
| P2 · 自定义 co2 等待槽 | Channel 和 UDP 的默认布局检查移入测试。32 字节槽可以包含公共总头文件，并完成 Channel 收发。[小槽测试](../tests/libuv_header_tests.cpp#L27) |
| P2 · 旧版 Unix 管道路径边界 | libuv 1.46 之前为结尾 NUL 预留一字节，同时修复旧分支在严格编译选项下失败的 P1。[边界测试](../tests/stream_tests.cpp#L440) |
| P2 · Windows 多字节管道名 | 仅 Unix 启用 `UV_PIPE_NO_TRUNCATE`。Windows 的绑定和连接都交由系统校验名称，仍传回 libuv 的同步错误。[平台标志](../include/uvco/stream/pipe.hpp#L68) · [Windows 回归测试](../tests/listener_tests.cpp#L23) |
| P3 · KCP 消息所有权 | 文档明确按值传参的行为。传左值可保留原消息，显式移动会在调用时移交缓冲。[设计文档](design-kcp.md#L138) |

Linux 验证通过。Clang 18 / libuv 1.48.0 通过 7 组定向测试，GCC 13 / libuv 1.44.2 通过 3 组（含 107、108、109 字节路径边界）。全局设为 32 字节等待槽时另有 3 组通过。开启 ASan、UBSan 并关闭复制消除后，同步模块 44/44 通过。Windows 实机结果待验证。

仍开放的 P1 是首次向接收者移动载荷时，若移动构造先改写源值再抛异常，重试可能交付改写后的值。

## 修复复审 · `abb6a17`

复核了 `5990447..abb6a17` 的 7 个提交。上轮 11 项中，9 项的原始问题已解决，包括有界 Channel 补位失败后交付错误值、后续发送者挂起以及相应测试未触发异常。仍需补全的两项是旧版 libuv 的 Unix 路径边界和 KCP 文档对左值所有权的说明。

### Channel

1. **P1 · 失败发送在恢复时可能访问已销毁的 Channel。** 发送者接纳失败后已经出队，协程稍后才恢复。此时等待队列可以为空，按项目约定允许销毁通道，但 `await_resume()` 仍通过原始 `channel_` 指针读取异常队列。这条悬空访问路径由源码确认。共享队列还把异常归属绑定到领取顺序：在通道存活的单线程用例中，适配器延迟领取第一项结果，两位发送者实际拿到了彼此的异常。应让每次发送持有自己的失败结果，且唤醒后即可独立完成。[channel.hpp · 恢复发送](../include/uvco/sync/channel.hpp#L134-L139) · [取出异常](../include/uvco/sync/channel.hpp#L233-L237) · [唤醒后的生命周期约定](architecture-history.md#L179-L184)

2. **P1 · 首次向接收者移动载荷失败后，重试仍会交付已改变的值。** 上轮修复覆盖了把排队发送者补入缓冲的路径。直接从会合发送者或缓冲队首构造接收结果时，若移动先改写源值再抛异常，原对象仍留在原处。前后两个版本都实测发送 2、首次接收抛错、再次接收得到 -1，发送端记录成功。异常发生在首次构造接收结果时，早于文档已说明的最终返回移动。会合发送应以失败结束，缓冲项也应有明确的失败消费语义，避免重试交付已改变的值。[channel.hpp · 两个接收分支](../include/uvco/sync/channel.hpp#L241-L252)

3. **P2 · 记录接纳异常本身可能分配失败。** `admissionExceptions_.push_back()` 可能在队列扩容时抛出 `bad_alloc`。此时接收者的原队首已弹出，失败发送者却尚未出队。接收方会丢失本次结果，发送者的载荷也可能已经改变。建议在发送操作进入队列时就准备好异常存储，使失败处理无需再次分配。此项由控制流确认。[channel.hpp · 异常记录](../include/uvco/sync/channel.hpp#L219-L229) · [接收提交顺序](../include/uvco/sync/channel.hpp#L249-L252)

4. **P2 · 仅包含 Channel 头文件就会拒绝较小的 co2 等待槽。** 在 64 位环境将 `CO2_AWAIT_STORAGE_SIZE` 设为 32，独立包含该头文件在 `5990447` 可编译，新版因 `64 <= 32` 断言失败。co2 支持超出内联容量的等待对象转为堆存储。建议将默认布局的性能断言放入测试。[channel.hpp · 静态断言](../include/uvco/sync/channel.hpp#L269-L270) · [工程对内联槽的说明](architecture.md#L120-L123)

### Pipe 的版本兼容

1. **P1 · 旧版 Unix libuv 分支不能通过工程自己的编译选项。** 选择 1.46 之前的预处理分支后，GCC 和 Clang 均在 `((struct sockaddr_un*)0)` 处报错。项目测试同时启用了 `-Wold-style-cast` 和 `-Werror`。改用 `sizeof(sockaddr_un::sun_path)` 即可消除该构建回归。[pipe.hpp · 旧版分支](../include/uvco/stream/pipe.hpp#L71-L76) · [测试编译选项](../tests/CMakeLists.txt#L9-L13)

2. **P2 · 旧版 Unix 分支仍放行恰好填满 `sun_path` 的路径。** Linux 本机该字段为 108 字节，旧分支的纯校验对 107、108、109 字节分别返回成功、成功、`EINVAL`。libuv 1.44.2 为路径保留末尾 NUL，因此 108 字节输入会丢掉最后一个字节，可能绑定或连接错误的端点。旧分支应使用 `>=`，并覆盖这三个长度。[pipe.hpp · 长度判断](../include/uvco/stream/pipe.hpp#L73-L75) · [libuv 1.44.2 的 bind](https://github.com/libuv/libuv/blob/v1.44.2/src/unix/pipe.c#L63-L69) · [connect](https://github.com/libuv/libuv/blob/v1.44.2/src/unix/pipe.c#L181-L187)

3. **P2 · Windows 配合 libuv 1.46.0 时会误拒合法的多字节管道名。** 新实现也在 Windows 上传入 `UV_PIPE_NO_TRUNCATE`。该版本会按 UTF-8 字节数检查 256 上限，而 Windows 的命名上限按字符计。因此字符数合法的中文名称可能在绑定和连接时都得到 `EINVAL`。建议只在 Unix 启用这个标志。此项依据上游实现和 Windows 命名规则核对。[pipe.hpp · connect](../include/uvco/stream/pipe.hpp#L85-L95) · [bind](../include/uvco/stream/pipe.hpp#L141-L147) · [libuv 1.46.0 实现](https://github.com/libuv/libuv/blob/v1.46.0/src/win/pipe.c#L674-L677) · [Windows 命名规则](https://learn.microsoft.com/en-us/windows/win32/ipc/pipe-names)

### 文档

**P3 · `sendMessage(msg)` 传左值时，调用者仍持有原缓冲。** 新的设计文档把“原缓冲已移走”推广到了所有调用。公开接口按值接收，左值会被复制，即使返回 `EMSGSIZE`，原消息仍可直接重试。将“已移走”限定于 `sendMessage(std::move(msg))` 即可与模块文档一致。[设计文档](design-kcp.md#L138-L141) · [公开接口](../include/uvco/kcp/runtime.hpp#L1124-L1129) · [模块文档](modules/kcp.md#L27)

**验证范围。** Linux、Clang 18.1.3、libuv 1.48、co2 `cb51fc2`，启用 KCP。9 个定向 CTest 目标全部通过，另用 `-fno-elide-constructors` 运行同步模块，43 个用例全部通过。旧版 Unix 分支做了编译和纯长度校验，Windows 差异按上游源码核对，未在对应旧版库或 Windows 实机上执行管道 I/O。

## 修复复审 · `5990447`

复核了 `271a624..5990447` 的 10 个提交。上轮 9 项中，7 项的原始问题已修复。另 2 项已明确调用契约：`Process::wait()` 必须在关闭前取得，零容量 Channel 仅对无抛移动构造的载荷保证最终交付与发送确认一致。

### 优先修复

**P1 · 有界 Channel 可能把已改变的消息当作原消息发送成功。** 本轮已消除重复析构，但补入缓冲失败时仍会吞掉移动异常，把发送者留在队列里。若 `T` 的移动构造先改变源值再抛异常，下一次接收会交付改变后的值，发送者却得到成功。容量为 1、原本发送 2 的独立用例，在本轮前后两个版本都收到了 -1。建议在不能保全原值时，以失败结束该发送，避免重试已改变的载荷。[channel.hpp · 补入缓冲](../include/uvco/sync/channel.hpp#L217-L228)

### 本轮引入的问题

1. **P2 · `Result<T>` 的复制赋值会选中被删除的构造函数。** 当 `T(const T&)` 和移动构造可用、`T(T&)` 显式删除时，`T` 满足可复制构造要求。两个 `Result<T>` 左值赋值在 `271a624` 可编译，新实现却把临时值当作 `T&` 重建目标。GCC 与 Clang 均报告调用了已删除的构造函数。复制分支应通过 `const T&` 重建，并将该类型纳入编译测试。[result.hpp · assign](../include/uvco/core/result.hpp#L146-L152)

2. **P2 · 新增的 Channel 生命周期测试可以在没有触发异常时通过。** 用例配置第 3、4 次移动抛异常，当前实现却在第 2 次移动时接纳排队发送者。GCC 13 默认 C++14 构建中，整个 `tryRecv()` 只有两次移动。此后 `txDone.finished` 仍为假，仅说明协程尚未被调度。关闭复制消除后，第 3 次移动发生在返回结果时。建议按载荷和接纳阶段注入异常，并断言注入已触发、缓冲为空、发送者仍可完成。[sync_tests.cpp · 新增用例](../tests/sync_tests.cpp#L1405-L1421)

### 在本轮修改路径上确认的既有问题

1. **P2 · 有界 Channel 有空位时，第二个排队发送者仍可能一直挂起。** 容量为 1，先缓存 1，让 2 和 3 排队。若接收 1 时补入 2 失败一次，下次接收会直接从发送队列取走 2 并立即返回，没有把 3 补入空闲缓冲。实测此时运行到 Loop 空闲后，缓冲长度仍为 0，发送 3 仍未完成。若消费方先等该发送完成再读，就无法继续。直接取走队首后，应按有界容量继续接纳下一位发送者。[channel.hpp · 缓冲为空时的接收分支](../include/uvco/sync/channel.hpp#L209-L219)

2. **P2 · Unix 上超长的 Pipe 路径仍会被静默截短。** 内嵌 NUL 已被拒绝。普通路径超过平台 `sockaddr_un::sun_path` 的容量时，当前调用的 libuv 接口仍会截断，因而可能绑定或连接前缀相同的另一个端点。可在支持的 libuv 版本使用 `UV_PIPE_NO_TRUNCATE`，在较早版本提交前校验平台路径上限。[pipe.hpp · bind](../include/uvco/stream/pipe.hpp#L119-L123) · [pipe.hpp · connect](../include/uvco/stream/pipe.hpp#L70-L75) · [libuv 管道接口说明](https://docs.libuv.org/en/v1.x/pipe.html#c.uv_pipe_bind)

3. **P2 · UDP 公共头文件与 Windows COM 的 `interface` 宏冲突。** 三个组播方法都使用 `interface` 作形参名。调用方先包含 COM 头后，该标识符会展开成 `struct`，即使没有调用组播方法，包含 uvco 头文件也会编译失败。已按 SDK 的宏定义在 C++14 编译中验证。将形参改为 `interfaceAddress` 即可，无须改变接口类型。[udp.hpp · 组播接口](../include/uvco/udp/udp.hpp#L423-L439) · [Windows SDK 宏定义](https://github.com/microsoft/win32metadata/blob/main/generation/WinSDK/RecompiledIdlHeaders/um/combaseapi.h#L151-L160)

4. **P2 · KCP 发送合法短消息后，空闲会话可长期持有大块内存。** 若调用者移动传入一个 `size()` 很小、`capacity()` 很大的消息，`beginSend()` 会接管整块分配。提交到核心或在等待中取消后只调用 `clear()`，容量保留至下次有效发送或控制块析构。此时测试诊断看到的待发送字节已经为 0。应在提交、取消和停止后释放待发送缓冲的底层分配。超出消息长度上限的拒绝路径已修复。[runtime.hpp · 接管](../include/uvco/kcp/runtime.hpp#L503-L511) · [提交后清理](../include/uvco/kcp/runtime.hpp#L682-L685) · [取消后清理](../include/uvco/kcp/runtime.hpp#L725-L732)

5. **P2 · Process 文档仍会让调用者在 `close()` 后误用 `kill()`。** 文档称正在关闭时 `kill()` 返回 `aborted`。实际调用 `p.close()` 时就已移走控制块，子进程即使仍在运行，随后调用 `p.kill()` 也会触发契约检查，终止调用进程。应与同表的 `wait()` 一样，写明何时还能使用原 `Process` 对象。[process.md · kill](modules/process.md#L17) · [handle.hpp · 移交与检查](../include/uvco/core/handle.hpp#L247-L265) · [process.hpp · kill](../include/uvco/process/process.hpp#L191-L195)

### P3 文档勘误

| 位置 | 实际行为与建议措辞 |
| --- | --- |
| Channel 发送队列 | 排队时只有 `send()` 会入队。`trySend()` 立即返回 `again`，调用者需要自行重试。应改正“新的 send / trySend 必须入队”的说明。[sync.md](modules/sync.md#L45) · [trySend](../include/uvco/sync/channel.hpp#L89-L95) |
| KCP 消息所有权 | `sendMessage(std::move(msg))` 在调用时已经转移了调用者的缓冲，即使稍后得到 `EMSGSIZE` 也不会退还。长度检查保证的是“载荷未移入会话控制块”。[design-kcp.md](design-kcp.md#L138-L141) · [sendMessage](../include/uvco/kcp/runtime.hpp#L1118-L1121) |
| TCP keepalive 延迟 | `setKeepAlive()` 的形参是 `std::chrono::seconds`。传入 `milliseconds{1500}` 在 Clang C++14 下编译失败。文档应说明调用方先转换成整秒，库再把小于 1 秒的值调至 1 秒。[stream.md](modules/stream.md#L38) · [tcp.hpp](../include/uvco/stream/tcp.hpp#L124-L135) |

**验证范围。** Linux、Clang 18.1.3、libuv 1.48、co2 `cb51fc2`，开启 KCP，在独立临时目录构建。9 个定向 CTest 目标全部通过，其中涉及本机套接字和子进程的 5 组在放行本地通信后重跑通过。临时安装包排除了测试专用头文件，安装后的公共头和 KCP 头可以独立引入。Windows 项核对了 SDK 宏定义和预处理后的编译结果，未在 Windows 实机运行。

## 修复复审 · `271a624`

复核了 `63fbcf0..271a624` 的 13 个提交。上轮 14 项中，12 项的原始问题已有代码修复，另 2 项通过文档明确了现有行为。本轮发现 1 项 P1、7 项 P2 和 1 项 P3。优先处理有界 Channel 回滚时的对象生命周期问题。

### 修复中出现的问题

1. **P1 · Channel 回滚再次抛异常，会留下已析构的消息对象。** 接收者为排队的发送者腾出空间后，若消息移入缓冲失败，回滚会先析构 `sender.value`，再原地移动构造它。如果这次构造也抛异常，外层会吞掉异常并保留发送节点。此后接收会从生命周期已结束的对象取值，发送节点析构时也会再次析构该成员，产生未定义行为。这条路径由源码确认。应取消先析构再恢复的步骤，保证每个排队节点始终持有有效对象，或将接纳失败的发送者移出队列并返回错误。[channel.hpp · 回滚](../include/uvco/sync/channel.hpp#L221-L233)

2. **P2 · 有界 Channel 在一次接纳失败后允许新发送者插队。** 容量为 1 时，先缓存 1，再让发送者 2 排队。取出 1 时若接纳 2 失败，缓冲区会空出，但 2 仍在队首。此时 `trySend(3)` 成功，实测接收顺序为 1、3、2，违反严格 FIFO。应把排队发送者纳入快速发送条件，让后来的发送等待队首或收到 `again`。[channel.hpp · 快速发送判定](../include/uvco/sync/channel.hpp#L191-L193) · [FIFO 约定](modules/sync.md#L45)

3. **P2 · `Result<T>` 的复制赋值意外要求 `T` 可移动构造。** 若 `T` 可复制构造、可复制赋值，但显式删除了移动构造，两个 `Result<T>` 左值之间的赋值在 `63fbcf0` 可编译，当前版本会在用 `std::move(tmp)` 重建目标时编译失败。复制赋值路径应允许以复制构造完成重建，并用该类型覆盖编译测试。[result.hpp · assign](../include/uvco/core/result.hpp#L140-L150)

4. **P2 · KCP 的消息长度检查掩盖了取消、会话终止和发送槽占用。** 同一个预取消令牌、同一个 4 字节上限，实测发送 4 字节得到 `ECANCELED`，发送 5 字节却得到 `EMSGSIZE`。长度检查提前返回，也绕过了会话终止原因和 `busy`。应先按现有 `checkSender()` 顺序检查状态，再校验长度，最后把消息移入会话。[runtime.hpp · beginSend](../include/uvco/kcp/runtime.hpp#L487-L505) · [错误优先级](design-kcp.md#L141)

5. **P2 · Process 文档将关闭后可用的 `wait()` 范围写宽了。** 关闭前已取得的等待操作，在关闭后启动会立即得到 `aborted`，新增测试覆盖了这个顺序。但调用 `p.close()` 时，`p` 的控制块指针就被清空，此后重新调用 `p.wait()` 会触发契约检查并终止调用进程。应在文档中写清取得等待操作的时机。[process.md · wait](modules/process.md#L16) · [handle.hpp · close](../include/uvco/core/handle.hpp#L247-L252) · [process.hpp · wait](../include/uvco/process/process.hpp#L188)

6. **P3 · `lineScanBytes()` 会把换行之后的字节也算入扫描量。** 当前实现每次查找前都累加剩余缓冲长度。一次读入 4096 个换行后逐行取出，计数实测为 8,390,656，而每次查找的第一个字符就已命中。长行跨填充的重复扫描已修复，但该计数会让密集短行看起来仍有二次开销。若用于诊断实际扫描量，命中时应只累计到分隔符。若保留当前算法，应把模块文档中的指标明确为候选搜索区间的累计长度。[buffered_reader.hpp · 查找与计数](../include/uvco/stream/buffered_reader.hpp#L35-L42) · [stream.md · 指标定义](modules/stream.md#L55)

### 复核相邻路径时确认的既有问题

1. **P2 · 零容量 Channel 在接收结果移动失败时仍确认发送成功。** 发送者先被唤醒，随后 `recvNow()` 才将局部 `Result<T>` 返回给接收者。实测返回移动抛异常后，接收者得到异常，发送者得到成功，下一次接收得到 `again`。这与上轮已修复的有界缓冲补位路径不同。应把会合发送的成功确认延迟到接收方取得有效结果，或明确限制可保证交付的载荷类型。[channel.hpp · 直接交付](../include/uvco/sync/channel.hpp#L207-L214)

2. **P2 · BufferedReader 缓存命中时忽略已请求的取消。** 实测缓存剩余 4095 字节时，用已停止的令牌启动 `readLine()` 仍成功取走一行，缓存降为 4094 字节。直接命中缓存的 `readExactly()` 和已知 EOF 的 `readToEnd()` 也绕过底层读取。应在三个操作入口检查停止令牌，使预取消返回 `canceled` 并保留缓冲。[buffered_reader.hpp · 读取入口](../include/uvco/stream/buffered_reader.hpp#L24-L59) · [stream.md · 预取消约定](modules/stream.md#L59)

3. **P2 · 命名管道仍会截断含内嵌 NUL 的路径。** 本轮修复覆盖了文件系统操作。相邻的 `Pipe::bind()` 和 `Pipe::connect()` 仍将 `std::string` 以无长度的 C 字符串传给 libuv，可能绑定或连接到仅与前缀同名的端点。应在提交这两种操作前校验完整路径并返回 `invalid_argument`。[pipe.hpp · connect](../include/uvco/stream/pipe.hpp#L70-L74) · [pipe.hpp · bind](../include/uvco/stream/pipe.hpp#L124-L129)

### 上轮问题与本次验证

| 上轮条目 | 复核结果 |
| --- | --- |
| P1 第 1–4 项，P2 第 1–7、9 项 | 原触发条件均已修复。有界 Channel 返回结果时抛异常后仍可取回已确认的消息。私有 PTY 上短写失败后，回显和规范输入均已恢复。 |
| P1 第 5 项 | 项目明确将 IPv4 与 IPv4-mapped IPv6 视为不同 KCP 对端。双栈调用方需要用一致的地址表示注册会话。[KCP 模块文档](modules/kcp.md#L47) |
| P2 第 8 项 | 项目明确 `Timer::dueIn()` 只在定时器活动时有意义。判断是否还会触发，应先查 `isActive()`。[Timer 模块文档](modules/timer.md#L16) |

Linux 下使用 Clang 18、libuv 1.48 和项目锁定的 co2 提交 `cb51fc2` 构建。覆盖改动模块的 12 个 CTest 目标最终全部通过，其中连接、进程和 KCP 三组在允许本机回环与子进程通信的环境中重跑通过。现有 Channel 回归用例在第 3 次移动时注入异常，此时发送者尚未收到成功确认。独立 C++14 用例另行覆盖了第 4 次移动在返回阶段抛异常的路径，确认有界通道内仍可取回消息 2。建议将这个断言补入测试。[sync_tests.cpp · 异常注入](../tests/sync_tests.cpp#L1323-L1346)

## 初审 · `63fbcf0`

审查基线为 `main` 的 `63fbcf0`，共发现 5 项 P1 和 9 项 P2。建议先修复 Channel 丢消息和文件路径截断，两者都可能向调用方报告成功。

### P1

1. **有界 Channel 会丢掉已确认发送成功的消息。** 通道已满且有发送者排队时，`recvNow()` 先把待发送的消息放入缓冲，再弹出原队首并唤醒发送者。若返回 `Result<T>` 时移动构造抛异常，回滚逻辑会把刚补入的消息也弹掉。容量为 1 的用例中，发送者收到成功，接收者收到异常，再次接收得到 `EAGAIN`。应缩小回滚范围，避免异常处理撤销已确认的发送。[channel.hpp · recvNow](../include/uvco/sync/channel.hpp#L205-L221)

2. **文件路径中的 NUL 会让写入落到另一个文件。** `OpenSpec` 把 `std::string` 直接以 C 字符串传给 libuv。路径含内嵌 NUL 时，`writeFile()` 默认用 `O_TRUNC` 打开 NUL 前缀对应的文件，覆盖已有内容后仍可返回成功。`unlink()`、`rename()` 和 `copyfile()` 同样会截断路径。应在提交操作前校验完整路径，双路径操作须同时校验源和目标。[fs.hpp · 路径提交](../include/uvco/fs/fs.hpp#L377-L449) · [writeFile 默认标志](../include/uvco/fs/fs.hpp#L594-L601)

3. **空闲 Loop 会漏处理已经入队的取消。** `post()` 把取消回调加入队列后，仅调用 `uv_async_send()`。当默认不保活的 async 句柄是唯一唤醒来源时，`drain()` 可以直接返回。实测在同一线程取消等待 `Event` 的任务后，任务仍未就绪，随后调用 `join()` 会一直等待。应在判定 Loop 空闲前处理已入队的回调。[loop.hpp · post](../include/uvco/core/loop.hpp#L249-L260) · [runUntilIdle](../include/uvco/core/loop.hpp#L291-L300)

4. **TTY 写失败或取消后会留下 Raw 模式。** 部分写入后提交失败，或取消已挂起的写入，都会直接调用 `closeInternally()`，绕过 `TtyBlock` 的模式恢复。在独立 PTY 上验证，句柄关闭后回显 `ECHO` 和规范输入 `ICANON` 仍被禁用。内部关闭也应在 `uv_close()` 前执行终端恢复逻辑。[stream.hpp · 写失败与取消](../include/uvco/stream/stream.hpp#L437-L467) · [tty.hpp · restoreForClose](../include/uvco/stream/tty.hpp#L101-L108)

5. **KCP 双栈端点无法匹配已注册的 IPv4 会话。** `kcpSamePeer()` 先比较地址族。双栈 UDP 以 IPv4-mapped IPv6 地址报告 IPv4 来源，按 IPv4 地址注册的会话因而收不到对应的数据或 ACK。回环测试中，同一对端、端口和 `conv` 能用两种表示重复注册，重传被交给了第二个会话。应在注册和查找时统一地址表示。[runtime.hpp · kcpSamePeer](../include/uvco/kcp/runtime.hpp#L56-L69) · [入站路由](../include/uvco/kcp/runtime.hpp#L806-L814)

### P2

1. **进程开始关闭后，已保存的 `wait()` 仍可能等到子进程退出。** `beginClose()` 设置 `teardown_`，但开始等待时只检查 `closing()`。实测先保存等待操作、发起关闭，再启动等待，直到子进程退出才收到 `aborted`。开始等待时应检查进程是否已进入关闭流程。[process.hpp · begin](../include/uvco/process/process.hpp#L78-L86) · [beginClose](../include/uvco/process/process.hpp#L104-L110)

2. **向 `connect()` 传入空 `DnsResolver` 会终止进程。** 参数校验先调用 `resolver.loop()`，默认构造、移走或关闭后的 resolver 都会触发契约失败，数字地址也走这条路径。应先检查 `isOpen()`，并与 `resolve()` 一样返回 `bad_descriptor`。[connect.hpp · 参数校验](../include/uvco/net/connect.hpp#L335-L347)

3. **复用 `queueWork` 时，预取消会重抛上次异常。** `finish()` 重抛后仍持有 `exception_`，下次等待若已取消，又会跳过清理它的 `start()`。独立用例中，第二轮没有执行工作函数，却收到了第一轮的异常。应在交付异常时取走并清空 `exception_`。[work.hpp · finish](../include/uvco/work/work.hpp#L65-L70) · [req_awaiter.hpp · 预取消](../include/uvco/core/req_awaiter.hpp#L92-L102)

4. **KCP 拒绝超长消息后仍持有整块内存。** `beginSend()` 先将消息的 `vector` 移入会话，再检查大小。即使发送已返回 `EMSGSIZE`，空闲会话仍持有这块分配，直到下一次发送或控制块析构。应在转移所有权前检查消息大小。[runtime.hpp · beginSend](../include/uvco/kcp/runtime.hpp#L495-L505)

5. **KCP 接收出错后查询本地地址会终止进程。** 接收泵遇错后关闭内部 `Udp`，外层 endpoint 此时仍持有控制块，`isOpen()` 仍为真。`localAddress()` 因而访问空的 UDP 句柄并触发契约失败。应先检查底层句柄或停止状态，再返回地址或错误。[runtime.hpp · receivePump](../include/uvco/kcp/runtime.hpp#L220-L231) · [localAddress](../include/uvco/kcp/runtime.hpp#L1186-L1190)

6. **`readLine()` 在 Loop 线程上反复扫描同一行。** 每次补入 4096 字节后，搜索都会从行首重新开始。按此计算，读取一条 8 MiB 长行累计要扫描约 8 GiB，拖慢同一 Loop 上的其他任务。应记录已检查的位置，下次只扫描新增字节。[buffered_reader.hpp · readLine](../include/uvco/stream/buffered_reader.hpp#L33-L45)

7. **`Channel<T>::tryRecv()` 新增了对移动赋值的要求。** 回滚时给 `sender.value` 赋值，导致可移动构造、不可移动赋值的 `T` 无法实例化 `tryRecv()`。同一接收端函数在 `9ab0fb2` 的父提交上编译通过。应让回滚路径兼容原先支持的类型。[channel.hpp · 回滚赋值](../include/uvco/sync/channel.hpp#L216-L221)

8. **已停止的定时器仍报告下一次到期时间。** `dueIn()` 只检查句柄是否存在，而 libuv 在停止后保留旧截止时间。实测 `start(10s)` 后立即 `stop()`，`isActive()` 为假，`dueIn()` 却返回 10000 ms。应在定时器未活动时返回零。[timer.hpp · dueIn](../include/uvco/timer/timer.hpp#L157-L167)

9. **20 个分支即可使变参 `whenAny` 编译失败。** 求结果存储大小和对齐时，`maxOf()` 在元素相等时递归计算同一后缀两次，编译期开销呈指数增长。在 Clang 默认 C++14 配置下，20 个 `int` 分支已耗尽 constexpr 求值步数。将后缀最大值存入局部常量即可避免重复计算。[when_any.hpp · maxOf](../include/uvco/sync/when_any.hpp#L74-L77)

### 验证范围

在 Linux 上使用 GCC 13、libuv 1.48 和工程锁定的 co2 提交 `cb51fc2` 重新构建，9 个定向 CTest 目标全部通过。上述边界行为另以独立用例或源码控制流核对。运行时复核使用临时目录、回环端口和私有 PTY。
