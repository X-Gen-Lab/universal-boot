/**
 * \file            can_link.c
 * \brief           Bind classical CAN or CAN FD link frames to one logical ID.
 * \author          X-Gen-Lab
 * \version         1.0.0
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "can_link.h"
#ifdef __linux__
#include <errno.h>
#include <linux/can.h>
#include <linux/can/raw.h>
#include <net/if.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static uint32_t bus_id(uint32_t id) {
    return id | (id > CAN_SFF_MASK ? CAN_EFF_FLAG : 0u);
}

int uff_native_can_open(const char* iface, uint32_t rx_id, bool fd_mode) {
    unsigned index = if_nametoindex(iface);
    if (!index || rx_id > CAN_EFF_MASK) {
        return -1;
    }
    int fd = socket(AF_CAN, SOCK_RAW, CAN_RAW);
    if (fd < 0) {
        return -1;
    }
    const struct can_filter filter = {.can_id = bus_id(rx_id),
                                      .can_mask = UINT32_MAX};
    const struct sockaddr_can addr = {.can_family = AF_CAN,
                                      .can_ifindex = (int)index};
    const int on = 1;
    const struct timeval timeout = {.tv_sec = 1};
    if (setsockopt(fd, SOL_CAN_RAW, CAN_RAW_FILTER, &filter, sizeof(filter)) ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) ||
        (fd_mode &&
         setsockopt(fd, SOL_CAN_RAW, CAN_RAW_FD_FRAMES, &on, sizeof(on))) ||
        bind(fd, (const struct sockaddr*)&addr, sizeof(addr))) {
        close(fd);
        return -1;
    }
    return fd;
}

uff_status_t uff_native_can_receive(int fd, uint32_t rx_id, bool fd_mode,
                                    uff_can_rx_t* rx, uff_frame_t* frame,
                                    bool* complete) {
    *complete = false;
    struct canfd_frame data;
    ssize_t n;
    do {
        n = recv(fd, &data, sizeof(data), MSG_TRUNC);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        return UFF_ERR_IO;
    }
    if (n != CAN_MTU && !(fd_mode && n == CANFD_MTU)) {
        return UFF_ERR_FORMAT;
    }
    if (data.can_id != bus_id(rx_id)) {
        return UFF_OK;
    }
    if (data.len > (n == CAN_MTU ? 8u : 64u)) {
        return UFF_ERR_FORMAT;
    }
    return uff_can_feed(rx, data.data, data.len, frame, complete);
}

uff_status_t uff_native_can_send(int fd, uint32_t tx_id, size_t mtu,
                                 uint8_t tag, const uint8_t* wire,
                                 size_t size) {
    for (size_t offset = 0; offset < size;) {
        struct canfd_frame data = {.can_id = bus_id(tx_id)};
        size_t n, next;
        uff_status_t r = uff_can_fragment(wire, size, offset, tag, mtu,
                                          data.data, &n, &next);
        if (r != UFF_OK) {
            return r;
        }
        data.len = (uint8_t)n;
        size_t frame_size = mtu == 8 ? CAN_MTU : CANFD_MTU;
        ssize_t sent;
        do {
            sent = send(fd, &data, frame_size, MSG_NOSIGNAL);
        } while (sent < 0 && errno == EINTR);
        if (sent != (ssize_t)frame_size) {
            return UFF_ERR_IO;
        }
        offset = next;
    }
    return UFF_OK;
}
#else
int uff_native_can_open(const char* iface, uint32_t rx_id, bool fd_mode) {
    (void)iface;
    (void)rx_id;
    (void)fd_mode;
    return -1;
}
uff_status_t uff_native_can_receive(int fd, uint32_t rx_id, bool fd_mode,
                                    uff_can_rx_t* rx, uff_frame_t* frame,
                                    bool* complete) {
    (void)fd;
    (void)rx_id;
    (void)fd_mode;
    (void)rx;
    (void)frame;
    (void)complete;
    return UFF_ERR_UNSUPPORTED;
}
uff_status_t uff_native_can_send(int fd, uint32_t tx_id, size_t mtu,
                                 uint8_t tag, const uint8_t* wire,
                                 size_t size) {
    (void)fd;
    (void)tx_id;
    (void)mtu;
    (void)tag;
    (void)wire;
    (void)size;
    return UFF_ERR_UNSUPPORTED;
}
#endif
