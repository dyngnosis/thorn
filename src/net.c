#include "net.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

int net_listen(int port, int backlog) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        LOG_ERROR("socket: %s", strerror(errno));
        return -1;
    }

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt));

    int nodelay = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons((uint16_t)port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        LOG_ERROR("bind port %d: %s", port, strerror(errno));
        close(fd);
        return -1;
    }

    if (listen(fd, backlog > 0 ? backlog : 128) < 0) {
        LOG_ERROR("listen: %s", strerror(errno));
        close(fd);
        return -1;
    }

    if (net_set_nonblocking(fd) < 0) {
        close(fd);
        return -1;
    }

    LOG_INFO("listening on port %d (fd=%d)", port, fd);
    return fd;
}

int net_set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        LOG_ERROR("fcntl F_GETFL: %s", strerror(errno));
        return -1;
    }
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        LOG_ERROR("fcntl F_SETFL: %s", strerror(errno));
        return -1;
    }
    return 0;
}

int net_epoll_create(void) {
    int epfd = epoll_create1(EPOLL_CLOEXEC);
    if (epfd < 0) {
        LOG_ERROR("epoll_create1: %s", strerror(errno));
    }
    return epfd;
}

int net_epoll_add(int epfd, int fd, uint32_t events, void *ptr) {
    struct epoll_event ev;
    ev.events   = events;
    ev.data.ptr = ptr;
    if (epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev) < 0) {
        LOG_ERROR("epoll_ctl ADD fd=%d: %s", fd, strerror(errno));
        return -1;
    }
    return 0;
}

int net_epoll_mod(int epfd, int fd, uint32_t events, void *ptr) {
    struct epoll_event ev;
    ev.events   = events;
    ev.data.ptr = ptr;
    if (epoll_ctl(epfd, EPOLL_CTL_MOD, fd, &ev) < 0) {
        LOG_ERROR("epoll_ctl MOD fd=%d: %s", fd, strerror(errno));
        return -1;
    }
    return 0;
}

int net_epoll_del(int epfd, int fd) {
    if (epoll_ctl(epfd, EPOLL_CTL_DEL, fd, NULL) < 0) {
        LOG_ERROR("epoll_ctl DEL fd=%d: %s", fd, strerror(errno));
        return -1;
    }
    return 0;
}
