# Changelog

## [Unreleased] — 0.1.0

尚未发布。公开 API 在 0.1.0 发布前仍可能调整。

### Changed
- 文档：`setKeepAlive` 的形参是 `std::chrono::seconds`，调用方需先转换成整秒；库把小于 1 秒的值调至 1 秒。`sendMessage(std::move(msg))` 在调用时已转移调用者的 buffer，即使稍后得到 `EMSGSIZE` 也不会退还；长度检查只保证载荷未进入会话控制块。
- `Udp::setMembership` / `setSourceMembership` / `setMulticastInterface` 的网卡地址形参由 `interface` 改为 `interfaceAddress`，避免与 Windows COM 的 `interface` 宏冲突。调用仍使用位置参数，无需改动。同步把 `WriteAwaiter` 里的 `small` 缓冲以及部分头文件中名为 `max` 的局部变量改成不易与 Windows 宏冲突的名字。
- 文档：`Tcp::setKeepAlive` 只拒绝超出 `unsigned` 范围的延迟；在此范围内由平台决定是否接受，库不在各平台统一封顶 32767 秒。
- `Pipe::create`、`KcpSessionStats::pendingSendBytes`、`BufferedReader::lineScanBytes()` 与 `TtyBlock::mode()` 不再作为公开 API。`Pipe::open` 仍走可失败的内部工厂，初始化失败时返回错误且不接管 fd。回归测试通过 `uvco::detail::TestAccess`（`detail/test_access.hpp`，非公开）访问这些接口。`KcpEndpoint::abort()` 仍是公开接口。
- 文档：`Process::wait()` 必须在 `close()` 之前取得；`close()` 之后再调用 `p.wait()` 是契约违规。已取得的等待在关闭已发起、子进程尚未退出时开始，仍立即返回 `aborted`。`kill()` 同样必须在 `close()` 之前调用；`close()` 之后再调用 `p.kill()` 是契约违规。
- 文档：`Timer::dueIn()` 仅在 `isActive()` 时有意义；`stop()` 之后仍返回 libuv 的剩余时间，可能非 0。
- 文档：KCP 把 IPv4 与 IPv4 映射的 IPv6 视为不同对端；需要单一身份时由应用绑定 IPv4 或自行规范化地址。

### Added
- `KcpEndpoint::abort(reason = aborted)`：停止共享 UDP 端点的收发泵并关闭底层 UDP，与 `KcpSession` / `KcpStream` 的 `abort` 对齐。端点句柄仍保持打开，直到显式 `close()`。
- `DnsResolver()` 空句柄、移动赋值、`isOpen()` / `explicit operator bool()`。空对象上 `resolve()` 返回 `bad_descriptor`，`invalidate()` 为空操作，`cacheSize()` 为 0。移动赋值会释放目标原先的 resolver，并中止其中尚未完成的查询（与析构相同）。
- `Timer()` 空句柄：`start()` / `tick()` 返回 `bad_descriptor`；查询接口在空对象上返回 0 / false，不崩溃。
- `KcpSession()` / `KcpStream()` / `KcpEndpoint()` 空句柄：收发、accept 与 `openSession` / `openStream` 返回 `bad_descriptor`；`stats()` / 计数为 0，`abort()` 无效果。有挂起操作时移动赋值仍是契约违规（与其它 Handle 相同）。
- `uvco::join(JoinHandle&)`：解开 co2 `JoinHandle::join()` 返回的 `optional`；空值（已停止）与 `run()` 一样映射为 `Errc::canceled`。
- 架构、模块设计、时序图与使用手册（见 [docs/README.md](docs/README.md)），以及可编译的 `examples/`（`UVCO_BUILD_EXAMPLES` 默认随测试打开，并注册为 ctest）。
- 实验 KCP 可选 target（默认 OFF）：固定原样 vendor、纯核、消息/stream、共享 UDP endpoint 与有界显式 accept。
- C++14/co2 + libuv 的 Result、Loop、请求/句柄生命周期与取消基础层。
- Timer/sleep、Event/Mutex/Channel、whenAny/whenAllResults/timeout、yieldNextTurn。
- Tcp/Pipe/TTY、零缓冲流、BufferedReader、UDP 与 listener 门面。
- File、目录迭代、FsEvent/FsPoll、Signal、Idle/Prepare/Check hooks。
- Process spawn/wait、capture/communicate、POSIX private-group signaling。
- DNS 解析、可选有界缓存/single-flight、Happy Eyeballs 核心子集、queueWork。
- CMake install/export、消费者检查、Linux CI 与实验 macOS/Windows jobs。
- MIT LICENSE；Result create 工厂与统一格式规则。

### Fixed
- KCP 在把短消息提交到核心、在等待中取消、或 `stop`/`abort` 之后，会释放待发送缓冲的底层分配，空闲会话不再长期持有大块 `capacity`。
- `SocketAddress::parse` / `ipv4` / `ipv6` 的 `std::string` 重载，以及 `Udp` 的组播 membership / interface / source 字符串，在含内嵌空字符时返回 `invalid_argument`，避免 `c_str()` 截断后解析或加入错误的地址。
- `Pipe::bind` / `Pipe::connect` 在路径含内嵌空字符或超过 Unix 套接字路径上限时返回 `invalid_argument`。Unix 在 libuv 1.46+ 启用 `UV_PIPE_NO_TRUNCATE`，旧版为 `sun_path` 的结尾 NUL 预留一字节。Windows 由系统校验管道名，支持 UTF-8 编码超过 256 字节的合法名称。
- `BufferedReader` 的行扫描计数（测试内部接口）命中换行时只计入到分隔符（含）为止；`readLine` / `readExactly` / `readToEnd` 在入口遇到已停止的 token 立即返回 `canceled`，不消费缓冲。
- `KcpSession::sendMessage` 先按已终止、预取消、槽被占检查，再以 `EMSGSIZE` 拒绝超长消息，超长载荷仍不进入会话。
- `Result<T>` 的拷贝赋值通过复制构造重建值，临时对象再经 `const T&` 放回目标，避免在 `T(T&)` 被删除时选中已删除的构造函数。不再要求 `T` 可移动构造或可赋值。
- Channel 把排队发送者补入缓冲时若移动抛异常，将该发送者移出队列，并在其 `send()` 上重新抛出该异常；接收者仍得到自己的值，并继续按容量接纳后续发送者。插入仍只做 `push_back`，不再析构后原地重建。立即发送要求发送队列为空，避免插队。会合路径把值写入接收结果后再唤醒发送者；若最后把 `Result` 交给调用方时再抛异常，仅对可无抛移动构造的 `T` 保证交付与确认同时成立。
- TTY 在内部 `uv_close` 路径（包括写取消）上会先恢复终端模式。libuv 1.50 自己也会在 close 时恢复 termios，因此回归测试检查的是 `TtyBlock` 记录的 mode，而不是只看 termios。
- `BufferedReader::readLine` 记住已扫描位置，跨多次 `fill` 时不再从行首重扫。
- `whenAny` 的 `maxOf` 只计算一次后缀最大值，20 路及以上的 `int` 分支在 Clang 下可以编译。
- `KcpEndpoint::localAddress` 在内部 UDP 因收包错误或 `abort` 已关闭后返回 `bad_descriptor`，不再因访问空 UDP 句柄而中止进程。
- `Process::wait` 在 `close` 已经发起但子进程尚未退出时立即返回 `aborted`，不再等到进程退出。
- `queueWork` 在把工作体异常重新抛出时会清空已保存的 `exception_ptr`，复用同一个 awaiter 时（包括下一轮预取消）不会再次抛出上一轮的异常。
- `connect` 在空的 `DnsResolver` 上返回 `bad_descriptor`，不再因检查 `loop()` 而中止进程。
- 文件系统路径（含 `rename`/`copyfile` 的源和目标，以及 `openDir`、`mkstemp`/`mkdtemp` 模板）若含内嵌空字符，在提交给 libuv 之前返回 `invalid_argument`，避免 `c_str()` 截断后误改已有文件。`FsEvent`/`FsPoll` 原本已做同样检查。
- `drain` / `Loop::runUntilIdle` 在进入 `uv_run` 前若发现已排队的 `post`/`schedule` 回调，会在 loop 线程上引用 `async_` 并再唤醒一次，避免同线程取消在 loop 已空闲后入队却被下一次 `drain` 丢掉。
- Channel `recvNow` 先把队首移动构造成 `Result`，成功后再出队并接纳发送者；把结果交给调用方时再抛异常不会丢掉已接纳的发送。接纳发送者失败时，接收仍然成功，该次 `send()` 重新抛出异常。回滚改用析构加原地移动构造，`Channel<T>` 与 `Result<T>` 的赋值都不再要求 `T` 可赋值。
- Channel `sendNow` / `recvNow` 在值的构造或移动抛异常时不再把已出队的等待者孤立；若把发送者的值补进缓冲后、取出队首时抛异常，会把该值移回发送者，避免丢元素。
- Channel `recvNow` 在把发送者的值移回等待者时若再次抛异常，仍会 `pop_back()` 以保持 `size() <= capacity`；发送者留在队列中，其载荷可能丢失。
- `WaitQueue::enqueue` 在把节点链入侵入式链表之前分配 `CancelHook`，避免分配失败时留下悬空节点或在退栈时触发契约检查。
- `StreamBlock::newPeer` / `tryAccept` 改为不抛异常：`uv_*_init` 失败或 OOM 时返回错误码，而不是在 `noexcept` 的 `onConnection` 回调里终止，也不会把 `acceptSlot_` 卡在非空闲状态。
- `Tcp::open` / `Pipe::open` 改为先走 fallible 的 `create()`，初始化失败时返回错误并保留调用者对 fd 的所有权，不再在构造阶段契约失败。
- `Tcp::setKeepAlive` 在延迟超过 `unsigned` 上限时返回 `invalid_argument`，不再静默截断成一个较小的成功值。
- `fs::writeFile` 在某次写入成功返回 0 字节时返回 `UV_EIO`，避免在 `done < size` 的循环里空转。
- `DnsResolver` 在 `subscribe()` 入口把查询 key 的 epoch 刷新为当前代次，因此 `resolve()` 构造与实际等待之间发生的 `invalidate()` 仍能命中并写入新代缓存。
- `writeFile` 的零字节回归测试改为在 `UVCO_TEST_DIR_PARENT` 下 `uv_fs_mkdtemp`，不再硬编码构建机路径，并断言确实走到了注入的 0 字节写入。

### Changed
- BufferedReader 与 KcpEndpointBlock 的泵函数改为 CO2_BEG_MEMBER 成员协程，去掉静态 *Task/self 转接；公开行为不变。
- ReqAwaiter 不再提供 `operator_co_await() &` 包装：左值等待改由 co2 就地完成；`find_package(co2)` 需通过能力探测（当前要求 cb51fc2 或更新）。公开等待语义不变。
- FetchContent 将 co2 从 `c997a5d` 更新到 `review-fixes` 的 `cdfa0ac`。若下游结果类型 `T` 显式删除了 `T(T&)`、保留了 `T(T const&)`，则 `co2::Task<T>` 从非 const 左值 `v` 返回时可写 `CO2_RETURN(static_cast<T const&>(v))` 来选择复制构造。
- uvco 的手写续体兼容新旧帧头，已安装的 `cb51fc2` 仍可使用。对于显式删除移动构造、可从 const 左值复制的普通结果类型，新版 co2 支持时，`uvco::join` 可复制取值。组合器在编译期拒绝内置数组引用结果，以免返回指向已销毁 awaiter 的指针。
- co2 的三种结束通道中，"已停止"在 uvco 里映射为 `Errc::canceled`（`run()`、`uvco::join`、`whenAny` / `whenAllResults` 收集），不单独公开 stopped 状态；已停止的 Task 不会再调用 `takeResult()`。
- `scheduleOn` 在 cb51fc2 起是取消点：token 已请求时 hop 之后协程以停止结束。必须完成的 hop 写 `co2::unstoppable(co2::scheduleOn(...))`。
- WriteAwaiter 热路径保持 co2 默认64B槽内联，pending native Req 才拥有 CancelHook；try_write 成功的右值 await 不再装箱分配。
- BufferedReader 与 process capture 直接读入带异常/取消回滚的 string 尾部；已提交字节、输出 cap、EOF 与 reap 契约不变。
- Work 构造不创建取消状态：无 token callable 不分配内部停止状态，合作式 callable 每次真正提交创建新状态；晚到取消规则不变。
- KCP采用自有C offsetof适配TU，保留vendor哈希，所有sanitizer继续开启。
- KCP合并每batch显式flush，新增字节高低/硬水位、持续输出拥塞保护和超限消息终止。
- KcpStream leftover不再误用发送消息上限，write遵守终止错误优先级；拒绝16位wire接收窗溢出。
- KCP native close经schedule恢复，其他句柄默认策略不变。
- Linux CI启用KCP，增加KCP包/两TU与pending-lifetime回归、可选loopback/模拟时延基准。
- pending write 取消默认关闭整个流，等待原生回调后返回 canceled。
- 部分写入后失败关闭流，禁止把未知偏移当作可安全重试。
- Work callable 已完成时保留结果，晚到取消不撤销副作用。
- 双族 DNS 失败保留可重试错误；ExitStatus 字段采用 exitStatus/termSignal。
- noexcept scheduler 使用构造期预分配的显式有界队列。

### Limitations
- KCP 原样 vendor 保留部分OOM不可恢复限制；TX串行，缺少握手/认证/FIN，不宣称公网时延优势或未验证平台支持。
- HE 是 RFC8305 核心子集；process group 不是严格进程树 containment。
- Windows Job、精确 TTY snapshot guard、完整 RFC6724/NAT64 尚未实现。
- macOS/Windows/QNX 原生支持仍需目标环境验证。
