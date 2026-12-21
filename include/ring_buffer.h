#ifndef RING_BUFFER_H
#define RING_BUFFER_H

#include "shared_ring.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RING_WAIT_FOREVER UINT32_MAX

/*
 * Descriptor ve payload'i runtime-configured merkezi ring'e yazar.
 * Payload boyutu descriptor->data_size olmali ve ring'in frame_data_size
 * degeriyle birebir eslesmelidir.
 */
int ring_write_frame(
    SharedRing *ring,
    const FrameDescriptor *descriptor,
    const uint8_t *payload,
    uint32_t timeout_ms
);

/*
 * Siradaki READY slotu application-owned payload buffer'ina kopyalar.
 * Caller buffer'i ring->frame_data_size kadar ayirmalidir.
 */
int ring_read_frame(
    SharedRing *ring,
    FrameDescriptor *descriptor,
    uint8_t *payload,
    uint32_t timeout_ms
);

int ring_set_writer_finished(SharedRing *ring);
int ring_request_shutdown(SharedRing *ring);


#ifdef __cplusplus
}
#endif
#endif
