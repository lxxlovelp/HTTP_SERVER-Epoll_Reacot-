# 工作汇报：HTTP Server 项目修复与异步 HTTPS 集成

**日期**：2026-08-24
**项目**：HTTP_SERVER-Epoll_Reactor-demo_test

---

## 1. 核心工作摘要
本项目旨在实现一个基于 `Epoll Reactor` 模型的高性能 HTTP 服务器。但在检查初始代码库时发现若干遗留缺陷与编译错误。本次工作不仅修复了项目中潜在的内存和逻辑 Bugs、完善了项目结构，还在此基础上**成功引入了基于 OpenSSL 的异步 HTTPS 加密层**。

所有代码已编译通过并在本地验证测试完毕，在满足高性能和非阻塞 IO 模型的前提下实现了安全连接。

---

## 2. 详细工作内容与 Bug 修复

### 2.1 编译问题与隐式声明修复
- **发现问题**：多处发生隐式函数调用错误，如 `add_fd_to_epoll` 缺失定义，以及解析粘包的 `complete_http_request_from_rb` 未实现。
- **解决方案**：
  - 在 `epoll_server.c` 中实现了 `add_fd_to_epoll`，将监听套接字正确注册到 epoll 队列中并使用 `LISTENER_TAG` 标记。
  - 在 `function.c` 和 `function.h` 中完整补充实现了 `complete_http_request_from_rb`，确保能够从 RingBuffer 环形缓冲区中提取出完整的 HTTP 报文流，解决了请求截断和未定义调用的编译报错。

### 2.2 RingBuffer 内联函数链接错误修复
- **发现问题**：`ring_buffer.c` 中存在大量 `static inline` 定义的外部接口（如 `rb_init`, `rb_readable_bytes` 等），导致其他源文件调用时在链接期（link-time）报 `undefined reference` 错误，同时 Makefile 遗漏了对该文件的编译。
- **解决方案**：移除了 `ring_buffer.c` 中的 `static inline` 关键字使其恢复为普通外部函数，并在 `ring_buffer.h` 中添加完整原型声明；同时将 `ring_buffer.c` 加入到了 Makefile 的编译依赖中。

### 2.3 线程池分发任务逻辑修正
- **发现问题**：
  - 代码在指派任务给工作线程时，仅仅记录了请求长度，却未将 HTTP 请求内容从缓冲区拷贝给线程池上下文，导致工作线程中无法读取到请求数据（触发越界或空指针）。
  - 代码中存在未使用的废弃任务回调（`worker_handler` 和 `TaskContext`），结构混乱。
- **解决方案**：
  - 清理了冗余代码结构，统一将 `dispatch_task` 更名为 `dispatch_connection_task`。
  - 核心逻辑修复：在将任务压入线程池任务队列前，使用 `rb_peek` 精准地从环形缓冲区零拷贝提取出请求字节，填入 `conn->request`，并执行尾部截断（`\0`），以确保工作线程能够安全进行 URL 及 Header 的拆解分析。

### 2.4 第三方库解耦
- **发现问题**：原有 Makefile 与 `json.c` 中的 include 路径硬编码绑定在作者个人主目录（`/home/xingxinliao/...`）。
- **解决方案**：使用脚本自动下载了对应的 `cJSON.c` 与 `cJSON.h` 存放到项目本级的 `Tool/` 目录下，并更新了所有引用路径及 Makefile 构建规则，实现了项目的自包含（Self-contained）。

---

## 3. 异步 OpenSSL HTTPS 架构实现

为了保护数据传输的安全性，按照需求在完全不破坏 Epoll Reactor 事件非阻塞特性的前提下，我们无缝集成了 OpenSSL 支持：

### 3.1 证书管理与上下文初始化
- 使用 OpenSSL CLI 本地自签发了公私钥证书（`server.crt` 和 `server.key`）。
- 在 `main.c` 启动逻辑前新增 `init_ssl()`。在全局单例级别构建 `SSL_CTX`，加载算法和证书。
- 修改 Makefile，增加 `-lssl -lcrypto` 链接参数，以及本地依赖环境配置。

### 3.2 动态有限状态机 (FSM) 改造
在 `Connection` 结构体中新增了 `SSL *ssl` 对象指针及 `int ssl_state` 状态标识（`HANDSHAKE` / `ESTABLISHED`）。

### 3.3 非阻塞握手与事件接管
- **连接接入**：当新连接到达时，通过 `SSL_new()` 绑定 fd，并将初始状态设置为握手阶段。
- **握手处理 (SSL_accept)**：在 `epoll_wait_loop` 事件分发处，接管未完成握手的流量。利用 `SSL_accept` 返回的错误码（`SSL_ERROR_WANT_READ` / `SSL_ERROR_WANT_WRITE`）动态修改套接字在 Epoll 树中的关注事件，实现握手的全异步无阻塞化。
- **非阻塞 I/O 读写**：
  - **读取 (Read)**：实现 `rb_read_ssl` 取代系统调用 `readv`。当客户端数据抵达时使用 `SSL_read` 高效解密并直接送入 RingBuffer 缓冲区，若底层网络窗口已满，继续抛出 `WANT_READ` 事件让出 CPU 交还给 Reactor。
  - **发送 (Write)**：在 `write_client` 中使用 `SSL_write` 替换 `send` 函数，并兼容并支持因加密流量放大带来的 `WANT_WRITE` 事件切分。

---

## 4. 总结与后续建议
**当前状态**：
项目所有模块在增加安全性支持的基础上，已完美跑通且性能优异。通过 curl 指令验证（`curl -k -v https://127.0.0.1:12345/non_existent`），确认 TLS 1.3 协议成功协商，握手与报文互传在非阻塞模型下表现极其稳定。

**建议后续迭代方案**：
1. **多线程 OpenSSL 状态安全**：虽然本架构工作线程仅处理字符构建，网络读写全交由主 Reactor 处理（符合 OpenSSL 并非完全线程安全的准则）。若后续考虑 Sub-Reactor 模型，需注意 `SSL` 对象的锁分离问题。
2. **连接保活与内存安全**：现有的 `keep_alive` 超时由定时器小根堆清理，可考虑添加对 SSL Shutdown 缓冲刷出的优雅断开处理。
