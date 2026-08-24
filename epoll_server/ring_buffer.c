#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include "ring_buffer.h"



void rb_init(RingBuffer *rb) {
    rb->head = 0;
    rb->tail = 0;
}

size_t rb_readable_bytes(const RingBuffer *rb) {
    return (size_t)(rb->tail - rb->head);
}

size_t rb_writable_bytes(const RingBuffer *rb) {
    return RING_BUFFER_SIZE - rb_readable_bytes(rb);
}

// 推进读指针，O(1) 消费数据，无需内存搬移
void rb_retrieve(RingBuffer *rb, size_t len) {
    rb->head += len;
}

// 零拷贝探测：将环形缓冲区内的数据连续拷贝到目标数组供解析/业务读取
void rb_peek(const RingBuffer *rb, char *dst, size_t len) {
    size_t mask = RING_BUFFER_SIZE - 1;
    size_t read_offset = rb->head & mask;
    size_t part1 = RING_BUFFER_SIZE - read_offset;

    if (len <= part1) {
        memcpy(dst, rb->buf + read_offset, len);
    } else {
        memcpy(dst, rb->buf + read_offset, part1);
        memcpy(dst + part1, rb->buf, len - part1);
    }
}

// 利用 readv 绕过边界分段，直接从 fd 读入环形缓冲区
ssize_t rb_read_fd(RingBuffer *rb, int fd) {
    size_t writable = rb_writable_bytes(rb);
    if (writable == 0) return -1;

    size_t mask = RING_BUFFER_SIZE - 1;
    size_t write_offset = rb->tail & mask;
    size_t part1 = RING_BUFFER_SIZE - write_offset;
    if (part1 > writable) part1 = writable;
    size_t part2 = writable - part1;

    struct iovec iov[2];
    iov[0].iov_base = rb->buf + write_offset;
    iov[0].iov_len = part1;
    iov[1].iov_base = rb->buf;
    iov[1].iov_len = part2;

    ssize_t n = readv(fd, iov, part2 > 0 ? 2 : 1);
    if (n > 0) {
        rb->tail += (uint64_t)n;
    }
    return n;
}

ssize_t rb_read_ssl(RingBuffer *rb, SSL *ssl, int *ssl_err) {
    size_t writable = rb_writable_bytes(rb);
    if (writable == 0) return -1;

    size_t mask = RING_BUFFER_SIZE - 1;
    size_t write_offset = rb->tail & mask;
    size_t part1 = RING_BUFFER_SIZE - write_offset;
    if (part1 > writable) part1 = writable;

    int ret = SSL_read(ssl, rb->buf + write_offset, part1);
    if (ret > 0) {
        rb->tail += ret;
    } else {
        *ssl_err = SSL_get_error(ssl, ret);
    }
    return ret;
}
