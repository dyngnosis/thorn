#ifndef THORN_NET_H
#define THORN_NET_H

#include <stdint.h>
#include <sys/epoll.h>

#define NET_READ_BUF  65536
#define NET_WRITE_BUF 65536

int net_listen(int port, int backlog);
int net_set_nonblocking(int fd);
int net_epoll_create(void);
int net_epoll_add(int epfd, int fd, uint32_t events, void *ptr);
int net_epoll_mod(int epfd, int fd, uint32_t events, void *ptr);
int net_epoll_del(int epfd, int fd);

#endif /* THORN_NET_H */
