## HTTP Server (Epoll Reactor & HTTPS 支持)

本项目实现了一个基于 Epoll Reactor 模式与线程池的 C/C++ 高并发 HTTP/HTTPS 服务器。系统设计遵循严格的事件驱动与职责分离原则，以保证多线程环境下的内存安全与极高的吞吐量。目前已全面支持基于 OpenSSL 的异步 TLS 1.3 加密传输。

## 🚀 核心功能

- **非阻塞 I/O 多路复用**：基于 `epoll` 和 `EPOLLONESHOT` 机制的高效并发处理。
- **异步 HTTPS 加密层**：无缝集成 OpenSSL，在不阻塞 Reactor 的情况下完成 TLS 握手及读写 (`SSL_accept`, `SSL_read`, `SSL_write`)。
- **高效 RingBuffer**：底层采用环形缓冲区，搭配零拷贝策略（`rb_peek`）安全拆解并分离网络层数据。
- **高性能工作线程池**：基于任务队列、互斥锁和条件变量。主线程专职 I/O，线程池负责 HTTP 报文解析与响应构建，职责完美分离。
- **丰富路由支持**：
  - `GET /static/<文件名>`：返回静态文件内容。
  - `POST /upload`：解析 JSON 格式传感器数据，支持本地化 `cJSON` 极速解析。
  - `GET /sensor/sensor.cgi`：利用多进程支持 CGI 动态查询机制。

## 📂 目录结构

```text
Http_Server_Project/
├── main.c                    # 程序入口与 SSL 初始化
├── Makefile                  # 构建规则
├── server.crt / server.key   # 供本地 HTTPS 测试用的自签名证书
├── network/
│   ├── socket.c/.h            # 监听 socket 与非阻塞设置
│   └── http.c/.h              # HTTP 路由与响应构造
├── epoll_server/
│   ├── epoll_server.c/.h      # epoll 事件循环、连接状态、SSL握手接管
│   ├── Thread_pool.c/.h       # 线程池和单向链表任务队列
│   ├── ring_buffer.c/.h       # 环形缓冲区实现，包含 `rb_read_ssl` 接口
│   └── function.c/.h          # 请求任务分发、生命周期回调绑定
├── Tool/                      # 自包含的 cJSON 库、消息队列及进程工具
└── Resource/preview.html      # 示例静态页面
```

## ⚙️ 架构与数据流

```text
客户端 HTTPS 请求
       ↓
监听 socket → accept()
       ↓
epoll_wait() 捕捉事件 (全异步状态机)
       ├─ 未完成握手 → 调用 SSL_accept() → 处理 WANT_READ/WANT_WRITE → 返回 Reactor
       ├─ 已建立连接 (EPOLLIN)  → rb_read_ssl() → 若请求完整 → 投递至 ThreadPool
       ├─ ThreadPool (业务层)   → rb_peek() 解析头部并构造 HTTP Response → 重新激活 EPOLLOUT
       ├─ 已建立连接 (EPOLLOUT) → SSL_write() 非阻塞发送缓冲数据
       └─ HUP / ERR / RDHUP   → 优雅摘除 Epoll 树、销毁 SSL 对象及连接状态
```

## 🛠️ 编译与构建

**依赖**：Linux、GCC、Make、OpenSSL (libssl-dev / libcrypto)

当前项目已被改造为自包含（Self-contained）模式，第三方 JSON 解析器已被集成在 `Tool/` 中。

```bash
# 清理旧的编译缓存
make clean

# 编译项目
make
```

## 🧪 运行与测试

```bash
# 启动服务器（默认监听 12345 端口）
./epoll_server_project

# 或者指定端口
./epoll_server_project 8080
```

### HTTPS 测试案例

由于服务器启用了安全的加密连接，进行测试时必须使用支持 TLS 的工具，并加上 `-k` 忽略自签名证书检查：

```bash
# 获取静态文件
curl -k -i https://127.0.0.1:12345/static/preview.html

# 模拟上传传感器 JSON
curl -k -i -X POST https://127.0.0.1:12345/upload \
  -H 'Content-Type: application/json' \
  -d '{"Temperature":25.5,"Humidity":60,"Light":120,"CO₂":450}'

# 测试 CGI 接口
curl -k -i https://127.0.0.1:12345/sensor/sensor.cgi
```

## 💡 关键机制与设计避坑指南

### 1. 动态 OpenSSL 状态机接管
由于非阻塞套接字的特性，`SSL_accept` 和 `SSL_write` 会遭遇系统底层 TCP 窗口用尽引发的 `WANT_READ` 与 `WANT_WRITE`。在本项目中，我们接管了错误码并动态利用 `EPOLL_CTL_MOD` 修改监控事件（从 EPOLLIN 切换到 EPOLLOUT 或相反），杜绝了卡死或空转循环。

### 2. 多线程资源一致性保障 (EPOLLONESHOT)
所有建立连接的套接字均严格启用了 `EPOLLONESHOT` 标志，确保同一时间绝对只有一个工作线程或主 Reactor 操作该 Socket 的 SSL 加密块，从根本上防止了 OpenSSL 协议对象的竞态崩溃。

### 3. FD Hijacking 与优雅释放
在主线程或任意异常流中，绝不直接调用 `close(fd)`。所有关闭动作必须在原子引用计数（`atomic_int ref`）归零的终态函数 `release_connection` 中执行。先执行 `EPOLL_CTL_DEL` 摘除，再释放 SSL Context 资源并关闭套接字，防止系统立即复用 FD 给新连接引发错乱。
