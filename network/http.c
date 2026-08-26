#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include "../Tool/json.h"
#include "../Tool/send.h"
#include "http.h"

#define STATIC_ROOT "/home/xingxinliao/project/HTTP_SERVER-Epoll_Reactor/Resource"
static int make_response(int status,
                         const char *reason,
                         const char *type,
                         const char *body,
                         size_t body_len,
                         int keep_alive,
                         char **response,
                         size_t *response_len)
{
    const char *conn_str = keep_alive ? "keep-alive" : "close";

    int header_len = snprintf(
        NULL,
        0,
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: %s\r\n\r\n",
        status,
        reason,
        type,
        body_len,
        conn_str);

    if (header_len < 0) {
        return -1;
    }

    size_t response_size = (size_t)header_len + body_len + 1;
    *response = malloc(response_size);
    if (*response == NULL) {
        return -1;
    }

    snprintf(
        *response,
        response_size,
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: %s\r\n\r\n",
        status,
        reason,
        type,
        body_len,
        conn_str);

    if (body_len != 0 && body != NULL) {
        memcpy(*response + header_len, body, body_len);
    }

    *response_len = (size_t)header_len + body_len;
    return 0;
}


static int static_response(const char *path, int keep_alive, char **response, size_t *response_len)
{
    if (strstr(path, "..") != NULL) {
        return make_response(
            403, "Forbidden", "text/plain", "Forbidden\n", 10,
            keep_alive, response, response_len);
    }

    const char *name = path + strlen("/static/");
    if ((*name == '\0') || (strchr(name, '?') != NULL)) {
        return make_response(
            404, "Not Found", "text/plain", "Not Found\n", 10,
            keep_alive, response, response_len);
    }

    char filepath[512];
    int path_len = snprintf(filepath, sizeof(filepath), "%s/%s", STATIC_ROOT, name);
    if ((path_len < 0) || ((size_t)path_len >= sizeof(filepath))) {
        return -1;
    }

    int fd = open(filepath, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return make_response(
            404, "Not Found", "text/plain", "Not Found\n", 10,
            keep_alive, response, response_len);
    }

    struct stat st;
    if ((fstat(fd, &st) == -1) || (!S_ISREG(st.st_mode)) || (st.st_size > 4 * 1024 * 1024)) {
        close(fd);
        return make_response(
            404, "Not Found", "text/plain", "Not Found\n", 10,
            keep_alive, response, response_len);
    }

    size_t size = (size_t)st.st_size;
    char *body = malloc((size == 0) ? 1 : size);
    if (body == NULL) {
        close(fd);
        return -1;
    }

    size_t got = 0;
    while (got < size) {
        ssize_t n = read(fd, body + got, size - got);
        if (n > 0) {
            got += (size_t)n;
            continue;
        }
        if ((n == -1) && (errno == EINTR)) {
            continue;
        }

        free(body);
        close(fd);
        return -1;
    }

    close(fd);

    int rc = make_response(
        200, "OK", "text/html; charset=UTF-8", body, size,
        keep_alive, response, response_len);

    free(body);
    return rc;
}

int build_http_response(const char *request,
                        size_t request_len,
                        int client_fd,
                        char **response,
                        size_t *response_len,
                        int *keep_alive)
{
    (void)request_len;

    *response = NULL;
    *response_len = 0;

    // 默认 HTTP/1.1 为长连接
    *keep_alive = 1;

    // 1. 查找 Header 结束位置
    const char *header_end = strstr(request, "\r\n\r\n");
    if (header_end == NULL) {
        return HTTP_RESPONSE_ERROR;
    }

    // 2. 逐行精确解析请求头中的 Connection 字段
    const char *line = strstr(request, "\r\n");
    if (line != NULL) {
        line += 2; // 跳过请求行，进入第一个 Header
        while (line < header_end) {
            const char *next_line = strstr(line, "\r\n");
            if (next_line == NULL || next_line > header_end) {
                break;
            }

            // 匹配以 "Connection:" 开头的头部行
            if (strncasecmp(line, "Connection:", 11) == 0) {
                const char *val = line + 11;
                // 跳过冒号后面的空格
                while (val < next_line && (*val == ' ' || *val == '\t')) {
                    val++;
                }
                
                if (strncasecmp(val, "close", 5) == 0) {
                    *keep_alive = 0;
                } else if (strncasecmp(val, "keep-alive", 10) == 0) {
                    *keep_alive = 1;
                }
                break;
            }
            line = next_line + 2;
        }
    }

    // 3. 解析请求行 (Method 和 Path)
    char *copy = strdup(request);
    if (copy == NULL) {
        return HTTP_RESPONSE_ERROR;
    }

    char *line_end = strstr(copy, "\r\n");
    if (line_end == NULL) {
        free(copy);
        return HTTP_RESPONSE_ERROR;
    }
    *line_end = '\0';

    char *saveptr;
    char *method = strtok_r(copy, " ", &saveptr);
    char *path = strtok_r(NULL, " ", &saveptr);

    if ((method == NULL) || (path == NULL)) {
        free(copy);
        return HTTP_RESPONSE_ERROR;
    }

    const char *body = header_end + 4;
    int rc;

    // 4. 路由与响应生成
    if ((strcmp(method, "POST") == 0) && (strcmp(path, "/upload") == 0)) {
        if ((parse_json_data(body) == 0) && (Send_Data_Quene() == 0)) {
            rc = make_response(
                200, "OK", "application/json", "{\"ok\":true}\n", 12,
                *keep_alive, response, response_len);
        } else {
            rc = make_response(
                400, "Bad Request", "application/json", "{\"ok\":false}\n", 13,
                *keep_alive, response, response_len);
        }
    } else if ((strcmp(method, "GET") == 0) && (strncmp(path, "/static/", 8) == 0)) {
        rc = static_response(path, *keep_alive, response, response_len);
    } else if ((strcmp(method, "GET") == 0) && (strcmp(path, "/sensor/sensor.cgi") == 0)) {
        pid_t pid = fork();
        if (pid == 0) {
            char fd_string[16];
            snprintf(fd_string, sizeof(fd_string), "%d", client_fd);
            execl(
                "/home/xingxinliao/project/Http_Server_Project/CGI/cgi_query",
                "cgi_query",
                fd_string,
                NULL);
            _exit(127);
        }
        rc = (pid < 0) ? -1 : HTTP_RESPONSE_CGI_HANDOFF;
    } else {
        rc = make_response(
            404, "Not Found", "text/plain", "Not Found\n", 10,
            *keep_alive, response, response_len);
    }

    free(copy);

    if (rc == 0) {
        return HTTP_RESPONSE_READY;
    }
    return rc;
}


//解析 HTTP 请求，返回请求总长度（包括请求头和请求体），如果请求不完整返回 0，如果请求无效返回 -1
 ssize_t complete_http_request(const char *buf, size_t len)
{
    const char *header_end = NULL;

    for (size_t i = 3; i < len; ++i) {
        if (memcmp(buf + i - 3, "\r\n\r\n", 4) == 0) {
            header_end = buf + i + 1;// 指向请求头+请求行结束位置
            break;
        }
    }
    if (header_end == NULL) {// 请求头未完整接收
        if (len >= MAX_REQUEST_SIZE) {// 请求头过大，超过最大请求大小
            return -1;
        }
        return 0;
    }


    size_t header_len = (size_t)(header_end - buf);// 请求头长度
    size_t content_len = 0;// 请求体长度
    const char *line = buf;

    while (line < header_end) {

        const char *line_end = strstr(line, "\r\n");
        if (line_end == NULL || line_end >= header_end) {// 处理最请求行异常情况
            break;
        }

        if (strncasecmp(line, "Content-Length:", 15) == 0) {// 找到 Content-Length 头部
            char *end = NULL;
            unsigned long value = strtoul(line + 15, &end, 10);// 解析请求体长度
            if (end == line + 15 || end > line_end || value > MAX_REQUEST_SIZE) {// 无效的 Content-Length
                return -1;
            }
            content_len = (size_t)value;
        }

        line = line_end + 2;// 移动到下一行
    }


    if (content_len > MAX_REQUEST_SIZE - header_len) {
        return -1;
    }
    size_t total = header_len + content_len;
    return len >= total ? (ssize_t)total : 0;// 返回请求总长度，如果请求不完整返回 0
}