/*
 * ring_buffer.c
 * -------------
 * Writer ve reader arasindaki merkezi circular ring'i yonetir.
 * Slot yasam dongusu: EMPTY -> WRITING -> READY -> READING -> EMPTY.
 * Bu dosya kamera veya Qt bilmez; yalnizca byte frame tasir.
 */

#define _POSIX_C_SOURCE 200809L

#include "ring_buffer.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#define RING_POLL_INTERVAL_MS 1u

static int lock_ring(SharedRing *ring)
{
    const int result = pthread_mutex_lock(&ring->mutex);
    if (result != 0) {
        errno = result;
        return -1;
    }
    return 0;
}

static int unlock_ring(SharedRing *ring)
{
    const int result = pthread_mutex_unlock(&ring->mutex);
    if (result != 0) {
        errno = result;
        return -1;
    }
    return 0;
}

static int sleep_poll_interval(void)
{
    struct timespec request = {0, (long)RING_POLL_INTERVAL_MS * 1000000L};
    while (nanosleep(&request, &request) == -1) {
        if (errno != EINTR) {
            return -1;
        }
    }
    return 0;
}

static int wait_for_retry(uint32_t *waited_ms, uint32_t timeout_ms)
{
    if (waited_ms == NULL) {
        errno = EINVAL;
        return -1;
    }

    if (timeout_ms != RING_WAIT_FOREVER && *waited_ms >= timeout_ms) {
        errno = ETIMEDOUT;
        return -1;
    }

    if (sleep_poll_interval() == -1) {
        return -1;
    }

    if (timeout_ms != RING_WAIT_FOREVER) {
        *waited_ms += RING_POLL_INTERVAL_MS;
    }
    return 0;
}

static int validate_descriptor(const SharedRing *ring, const FrameDescriptor *descriptor)
{
    if (ring == NULL || descriptor == NULL) {
        errno = EINVAL;
        return -1;
    }

    if (descriptor->segment_id >= MAX_CAMERA_COUNT ||
        (ring->active_camera_mask & (1u << descriptor->segment_id)) == 0u) {
        errno = EINVAL;
        return -1;
    }

    if (descriptor->width != ring->frame_width ||
        descriptor->height != ring->frame_height ||
        descriptor->stride != ring->frame_stride ||
        descriptor->data_size != ring->frame_data_size ||
        descriptor->pixel_format != ring->pixel_format ||
        descriptor->memory_type != MEMORY_TYPE_SYSTEM_V_SHM) {
        errno = EINVAL;
        return -1;
    }

    return 0;
}

int ring_write_frame(
    SharedRing *ring,
    const FrameDescriptor *descriptor,
    const uint8_t *payload,
    uint32_t timeout_ms)
{
    uint32_t waited_ms = 0u;

    if (ring == NULL || payload == NULL || validate_descriptor(ring, descriptor) == -1) {
        if (errno == 0) errno = EINVAL;
        return -1;
    }

    for (;;) {
        uint32_t index;
        FrameSlotHeader *slot;

        if (lock_ring(ring) == -1) return -1;

        if (ring->shutdown_requested != 0u) {
            (void)unlock_ring(ring);
            errno = ECANCELED;
            return -1;
        }

        if (ring->writer_finished != 0u) {
            (void)unlock_ring(ring);
            errno = EPIPE;
            return -1;
        }

        index = ring->write_index;
        slot = shared_ring_slot_at(ring, index);

        if (slot->state == SLOT_EMPTY) {
            slot->state = SLOT_WRITING;
            if (unlock_ring(ring) == -1) return -1;

            memcpy(shared_ring_slot_payload(slot), payload, descriptor->data_size);

            if (lock_ring(ring) == -1) return -1;
            if (slot->state != SLOT_WRITING) {
                (void)unlock_ring(ring);
                errno = EPROTO;
                return -1;
            }

            slot->descriptor = *descriptor;
            slot->state = SLOT_READY;
            ring->write_index = (index + 1u) % ring->slot_count;
            ring->ready_count++;
            ring->frames_written++;

            return unlock_ring(ring);
        }

        if (unlock_ring(ring) == -1) return -1;
        if (wait_for_retry(&waited_ms, timeout_ms) == -1) return -1;
    }
}

int ring_read_frame(
    SharedRing *ring,
    FrameDescriptor *descriptor,
    uint8_t *payload,
    uint32_t timeout_ms)
{
    uint32_t waited_ms = 0u;

    if (ring == NULL || descriptor == NULL || payload == NULL) {
        errno = EINVAL;
        return -1;
    }

    for (;;) {
        uint32_t index;
        FrameSlotHeader *slot;

        if (lock_ring(ring) == -1) return -1;

        if (ring->shutdown_requested != 0u) {
            (void)unlock_ring(ring);
            errno = ECANCELED;
            return -1;
        }

        if (ring->ready_count > 0u) {
            index = ring->read_index;
            slot = shared_ring_slot_at(ring, index);

            if (slot->state != SLOT_READY) {
                (void)unlock_ring(ring);
                errno = EPROTO;
                return -1;
            }

            slot->state = SLOT_READING;
            ring->ready_count--;
            if (unlock_ring(ring) == -1) return -1;

            *descriptor = slot->descriptor;
            if (descriptor->data_size > ring->frame_data_size) {
                errno = EPROTO;
                return -1;
            }
            memcpy(payload, shared_ring_slot_payload(slot), descriptor->data_size);

            if (lock_ring(ring) == -1) return -1;
            if (slot->state != SLOT_READING) {
                (void)unlock_ring(ring);
                errno = EPROTO;
                return -1;
            }

            slot->state = SLOT_EMPTY;
            ring->read_index = (index + 1u) % ring->slot_count;
            ring->frames_read++;

            return unlock_ring(ring);
        }

        if (ring->writer_finished != 0u) {
            (void)unlock_ring(ring);
            errno = ENODATA;
            return -1;
        }

        if (unlock_ring(ring) == -1) return -1;
        if (wait_for_retry(&waited_ms, timeout_ms) == -1) return -1;
    }
}

int ring_set_writer_finished(SharedRing *ring)
{
    if (ring == NULL) {
        errno = EINVAL;
        return -1;
    }
    if (lock_ring(ring) == -1) return -1;
    ring->writer_finished = 1u;
    return unlock_ring(ring);
}

int ring_request_shutdown(SharedRing *ring)
{
    if (ring == NULL) {
        errno = EINVAL;
        return -1;
    }
    if (lock_ring(ring) == -1) return -1;
    ring->shutdown_requested = 1u;
    return unlock_ring(ring);
}
