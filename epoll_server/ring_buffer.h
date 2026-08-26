#ifndef RING_BUFFER_H
#define RING_BUFFER_H

#include <stdint.h>
#include <stdlib.h>
#include <openssl/ssl.h>
#define RING_BUFFER_SIZE 8192 // 必须为 2 的幂次方

// 环形缓冲区结构体
typedef struct {
    char buf[RING_BUFFER_SIZE];
    uint64_t head; // 读索引 (绝对值单调递增)
    uint64_t tail; // 写索引 (绝对值单调递增)
} RingBuffer;

void rb_init(RingBuffer *rb);
size_t rb_readable_bytes(const RingBuffer *rb);
size_t rb_writable_bytes(const RingBuffer *rb);
void rb_retrieve(RingBuffer *rb, size_t len);
void rb_peek(const RingBuffer *rb, char *dst, size_t len);
ssize_t rb_read_fd(RingBuffer *rb, int fd);
ssize_t rb_read_ssl(RingBuffer *rb, SSL *ssl, int *ssl_err);
#endif
