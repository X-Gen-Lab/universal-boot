/**
 * \file            can_link.h
 * \brief           Linux SocketCAN reference endpoint for the Native device.
 * \author          X-Gen-Lab
 */
#ifndef UFF_NATIVE_CAN_LINK_H
#define UFF_NATIVE_CAN_LINK_H
#include "uff/protocol.h"

int uff_native_can_open(const char* iface, uint32_t rx_id, bool fd_mode);
uff_status_t uff_native_can_receive(int fd, uint32_t rx_id, bool fd_mode,
                                    uff_can_rx_t* rx, uff_frame_t* frame,
                                    bool* complete);
uff_status_t uff_native_can_send(int fd, uint32_t tx_id, size_t mtu,
                                 uint8_t tag, const uint8_t* wire, size_t size);
#endif
