#ifndef F6005_V3_H
#define F6005_V3_H

#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define F6005_TESTED_FIRMWARE "V3.0.10P2N6"
#define F6005_DEFAULT_IP "192.168.1.1"
#define ETH "/sys/class/net/eth0/"

#ifndef ONT_BUILD_VERSION
#define ONT_BUILD_VERSION "dev"
#endif

static int read_line(const char *path, char *line, size_t capacity)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ssize_t length = read(fd, line, capacity - 1);
    close(fd);
    if (length <= 0)
        return 0;
    char *newline = memchr(line, '\n', (size_t)length);
    if (!newline)
        return 0;
    *newline = '\0';
    return 1;
}

static int vendor_ioctl(const char *path, void *query)
{
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return -1;
    int result = ioctl(fd, 0, query);
    close(fd);
    return result;
}

/* switchtst's ABI: operation, reserved, logical port and reply words. */
struct switch_query {
    uint32_t operation;
    uint32_t reserved;
    uint32_t port;
    uint32_t values[298];
};

_Static_assert(offsetof(struct switch_query, values) == 12, "unexpected switch ioctl header");
_Static_assert(sizeof(struct switch_query) == 1204, "unexpected switch ioctl size");

enum switch_operation {
    SWITCH_MAC_PAUSE_SET = 8,
    SWITCH_MAC_PAUSE_GET = 9,
    SWITCH_LINK_GET = 22,
    SWITCH_PORT_COUNTERS_GET = 58,
};

static int switch_query(struct switch_query *query)
{
    return vendor_ioctl("/dev/switch_dev", query);
}

#endif
