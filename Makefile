CC = gcc
CFLAGS = -Wall -Wextra -g -O0 -fsanitize=address -Ilibs/usr/include -Ilibs/usr/include/x86_64-linux-gnu

# 主程序目标和 CGI 目标
MAIN_TARGET = epoll_server_project
CGI_TARGET = CGI/cgi_query

# 主程序源码（移除 CGI/cgi_query.c）
MAIN_SRCS = main.c network/socket.c epoll_server/epoll_server.c network/http.c \
            Tool/json.c Tool/send.c Tool/cJSON.c \
            Tool/no_find.c Tool/process_create.c epoll_server/Thread_pool.c \
			epoll_server/function.c epoll_server/timer_heap.c epoll_server/ring_buffer.c

# CGI 源码
CGI_SRCS = CGI/cgi_query.c

MAIN_OBJS = $(MAIN_SRCS:.c=.o)
CGI_OBJS = $(CGI_SRCS:.c=.o)

#冒号 : 是告诉 gcc 不要自动补 lib 和 .so。
#-lm LDLIBS = -L路径 -l库名 也就是：先告诉链接器去哪里找，再告诉它找什么。
LDLIBS = -lm -Llibs/usr/lib/x86_64-linux-gnu -l:libssl.so.3 -l:libcrypto.so.3



.PHONY: all clean

all: $(MAIN_TARGET) $(CGI_TARGET)

$(MAIN_TARGET): $(MAIN_OBJS)
	$(CC) $(CFLAGS) -o $@ $(MAIN_OBJS) $(LDLIBS) -fsanitize=address
	
$(CGI_TARGET): $(CGI_OBJS)
	$(CC) $(CFLAGS) -o $@ $(CGI_OBJS) $(LDLIBS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(MAIN_TARGET) $(CGI_TARGET) $(MAIN_OBJS) $(CGI_OBJS)

