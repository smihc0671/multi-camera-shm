#ifndef TRANSPORT_SYSV_H
#define TRANSPORT_SYSV_H

#include "shared_ring.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SysVTransport {
    int shmid;
    int is_owner;
    size_t mapped_size;
    SharedRing *ring;
} SysVTransport;

void sysv_transport_init(SysVTransport *transport);

int sysv_transport_create(
    SysVTransport *transport,
    uint32_t active_camera_count,
    uint32_t active_camera_mask,
    uint32_t buffer_group_count,
    uint32_t frame_width,
    uint32_t frame_height,
    uint32_t frame_stride,
    uint32_t frame_data_size,
    uint32_t pixel_format,
    uint64_t sync_tolerance_ns
);

int sysv_transport_open(SysVTransport *transport, uint32_t timeout_ms);
int sysv_transport_validate(const SysVTransport *transport);
int sysv_transport_detach(SysVTransport *transport);
int sysv_transport_destroy(SysVTransport *transport);


#ifdef __cplusplus
}
#endif
#endif
