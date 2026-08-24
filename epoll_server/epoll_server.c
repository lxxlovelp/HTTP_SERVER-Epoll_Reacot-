#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <stdatomic.h>
#include "../network/http.h"
#include "../network/socket.h"
#include "epoll_server.h"
#include "Thread_pool.h"
#include "timer_heap.h"
#include "function.h"

static struct epoll_event events[MAX_EVENTS];

SSL_CTX *server_ssl_ctx = NULL;

void init_ssl(void) {
    SSL_load_error_strings();
    OpenSSL_add_ssl_algorithms();
    server_ssl_ctx = SSL_CTX_new(TLS_server_method());
    if (!server_ssl_ctx) {
        ERR_print_errors_fp(stderr);
        exit(EXIT_FAILURE);
    }
    if (SSL_CTX_use_certificate_file(server_ssl_ctx, "server.crt", SSL_FILETYPE_PEM) <= 0 ||
        SSL_CTX_use_PrivateKey_file(server_ssl_ctx, "server.key", SSL_FILETYPE_PEM) <= 0) {
        ERR_print_errors_fp(stderr);
        exit(EXIT_FAILURE);
    }
}

void cleanup_ssl(void) {
    if (server_ssl_ctx) SSL_CTX_free(server_ssl_ctx);
    EVP_cleanup();
}

int add_fd_to_epoll(int epoll_fd, int fd) {
    struct epoll_event ev = {0};
    ev.events = EPOLLIN;
    ev.data.u64 = LISTENER_TAG;
    return epoll_ctl(epoll_fd, EPOLL_CTL_ADD, fd, &ev);
}


void release_connection(Connection *conn)
{
    if (conn == NULL) return;
    if (atomic_fetch_sub(&conn->ref, 1) == 1) {
        if (conn->fd >= 0) {
            close(conn->fd);
            if (conn->ssl) {
                SSL_free(conn->ssl);
                conn->ssl = NULL;
            }
            conn->fd = -1;
        }
        free(conn->response);
        conn->response = NULL;
        free(conn);
    }
}

void close_connection(int epoll_fd, Connection *conn)
{
    if (conn == NULL) return;
    // 使用原子操作确保多线程/定时器并发调用时，只执行一次注销与资源扣减
    int expected = 0;
    if (atomic_compare_exchange_strong(&conn->closed, &expected, 1)) {
        epoll_ctl(epoll_fd, EPOLL_CTL_DEL, conn->fd, NULL);
        release_connection(conn); // 归还 epoll 监听所持有的初始引用
    }
}

int add_connection(int epoll_fd, int fd, TimerHeap *heap) {
    Connection *conn = calloc(1, sizeof(*conn));
    if (!conn) return -1;

    conn->fd = fd;
    atomic_init(&conn->ref, 1);
    atomic_init(&conn->closed, 0);
    conn->last_active_time = get_current_time_ms();
    rb_init(&conn->in_buf);
    
    conn->ssl = SSL_new(server_ssl_ctx);
    SSL_set_fd(conn->ssl, fd);
    conn->ssl_state = 0; // handshake

    struct epoll_event ev = {0};
    ev.events = EPOLLIN | EPOLLRDHUP | EPOLLONESHOT;
    ev.data.ptr = conn;

    if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, fd, &ev) == -1) {
        free(conn);
        return -1;
    }
    add_or_refresh_timer(heap, epoll_fd, conn);
    return 0;
}

int epoll_wait_loop(int epoll_fd, int listen_fd, ThreadPool *pool) {
    TimerHeap *timer_heap = timer_heap_create(1024);
    if (!timer_heap) return -1;

    for (;;) {
        int timeout_ms = timer_heap_get_next_timeout(timer_heap);
        int n = epoll_wait(epoll_fd, events, MAX_EVENTS, timeout_ms);

        if (n == -1) {
            if (errno == EINTR) continue;
            perror("epoll_wait");
            break;
        }

        for (int i = 0; i < n; ++i) {
            if (events[i].data.u64 == LISTENER_TAG) {
                for (;;) {
                    int client_fd = accept(listen_fd, NULL, NULL);
                    if (client_fd == -1) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        if (errno != EINTR) perror("accept");
                        break;
                    }
                    if (set_nonblock(client_fd) == -1 || 
                        add_connection(epoll_fd, client_fd, timer_heap) == -1) {
                        close(client_fd);
                    }
                }
                continue;
            }

            Connection *newconn = (Connection *)events[i].data.ptr;
            uint32_t ev = events[i].events;

            if (ev & (EPOLLERR | EPOLLHUP)) {
                close_connection(epoll_fd, newconn);
            } else if (newconn->ssl_state == 0) {
                int ret = SSL_accept(newconn->ssl);
                if (ret == 1) {
                    newconn->ssl_state = 1;
                    struct epoll_event ev_mod = {0};
                    ev_mod.events = EPOLLIN | EPOLLRDHUP | EPOLLONESHOT;
                    ev_mod.data.ptr = newconn;
                    epoll_ctl(epoll_fd, EPOLL_CTL_MOD, newconn->fd, &ev_mod);
                } else {
                    int err = SSL_get_error(newconn->ssl, ret);
                    if (err == SSL_ERROR_WANT_READ) {
                        struct epoll_event ev_mod = {0};
                        ev_mod.events = EPOLLIN | EPOLLRDHUP | EPOLLONESHOT;
                        ev_mod.data.ptr = newconn;
                        epoll_ctl(epoll_fd, EPOLL_CTL_MOD, newconn->fd, &ev_mod);
                    } else if (err == SSL_ERROR_WANT_WRITE) {
                        struct epoll_event ev_mod = {0};
                        ev_mod.events = EPOLLOUT | EPOLLRDHUP | EPOLLONESHOT;
                        ev_mod.data.ptr = newconn;
                        epoll_ctl(epoll_fd, EPOLL_CTL_MOD, newconn->fd, &ev_mod);
                    } else {
                        close_connection(epoll_fd, newconn);
                    }
                }
            } else if (ev & EPOLLIN) {
                if (read_client(epoll_fd, newconn, pool, timer_heap) == -1) {
                    close_connection(epoll_fd, newconn);
                }
            } else if (ev & EPOLLOUT) {
                int written = write_client(epoll_fd, newconn);
                if (written == 1) {
                    if (newconn->keep_alive) {
                        free(newconn->response);
                        newconn->response = NULL;
                        newconn->response_len = 0;
                        newconn->response_sent = 0;

                        // 【O(1) 消费数据】：读指针直接推进，完全消除 memmove
                        rb_retrieve(&newconn->in_buf, newconn->parsed_len);
                        newconn->parsed_len = 0;

                        newconn->last_active_time = get_current_time_ms();
                        add_or_refresh_timer(timer_heap, epoll_fd, newconn);

                        // 探测环形缓冲区中是否已有下一个完整请求 (Pipelining / 粘包)
                        ssize_t next_req_len = complete_http_request_from_rb(&newconn->in_buf);
                        if (next_req_len > 0) {
                            if (dispatch_connection_task(epoll_fd, newconn, (size_t)next_req_len, pool) != 0) {
                                close_connection(epoll_fd, newconn);
                            }
                        } else {
                            struct epoll_event ev_reset = {0};
                            ev_reset.events = EPOLLIN | EPOLLRDHUP | EPOLLONESHOT;
                            ev_reset.data.ptr = newconn;
                            epoll_ctl(epoll_fd, EPOLL_CTL_MOD, newconn->fd, &ev_reset);
                        }
                    } else {
                        close_connection(epoll_fd, newconn);
                    }
                } else if (written != 0) {
                    close_connection(epoll_fd, newconn);
                }
            } else if (ev & EPOLLRDHUP) {
                close_connection(epoll_fd, newconn);
            }
        }

        timer_heap_tick(timer_heap);
    }

    timer_heap_destroy(timer_heap);
    return 0;
}