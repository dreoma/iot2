#pragma once

#include "test_support.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/socket.h>

namespace test
{
class LoopbackSocket
{
public:
    explicit LoopbackSocket(int type)
    {
        fd_ = socket(AF_INET, type, 0);
        if (fd_ == -1) check(errno, "socket");
        try
        {
            if (fcntl(fd_, F_SETFD, FD_CLOEXEC) == -1) check(errno, "set close-on-exec on socket");
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (bind(fd_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == -1)
                check(errno, "bind loopback socket");
            socklen_t length = sizeof(address);
            if (getsockname(fd_, reinterpret_cast<sockaddr*>(&address), &length) == -1)
                check(errno, "getsockname");
            port_ = ntohs(address.sin_port);
        }
        catch (...)
        {
            close(fd_);
            throw;
        }
    }
    ~LoopbackSocket() { close(fd_); }
    LoopbackSocket(const LoopbackSocket&) = delete;
    LoopbackSocket& operator=(const LoopbackSocket&) = delete;
    int fd() const { return fd_; }
    int port() const { return port_; }

private:
    int fd_;
    int port_;
};

inline int freePort() { return LoopbackSocket(SOCK_STREAM).port(); }
}
