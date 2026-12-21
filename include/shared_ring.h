#ifndef SHARED_RING_H
#define SHARED_RING_H

#include "frame_protocol.h"

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#define SHARED_RING_KEY 0x43414D52 /* CAMR */
#define SHARED_RING_MAGIC 0x53485247u /* SHRG */
#define SHARED_RING_VERSION 4u
#define SHARED_RING_ALIGNMENT 64u

typedef enum SlotState {
    SLOT_EMPTY = 0,
    SLOT_WRITING = 1,
    SLOT_READY = 2,
    SLOT_READING = 3
} SlotState;

typedef struct FrameSlotHeader {
    FrameDescriptor descriptor;
    uint32_t state;
    uint32_t reserved;
} FrameSlotHeader;

typedef struct SharedRing {
    uint32_t magic;
    uint32_t version;
    uint32_t initialized;
    uint32_t reserved0;

    uint32_t max_camera_count;
    uint32_t active_camera_count;
    uint32_t active_camera_mask;
    uint32_t buffer_group_count;

    uint32_t slot_count;
    uint32_t slot_stride;
    uint32_t frame_width;
    uint32_t frame_height;
    uint32_t frame_stride;
    uint32_t frame_data_size;
    uint32_t pixel_format;
    uint32_t reserved1;

    uint64_t sync_tolerance_ns;

    uint32_t write_index;
    uint32_t read_index;
    uint32_t ready_count;
    uint32_t writer_finished;
    uint32_t shutdown_requested;
    uint32_t reserved2[3];

    uint64_t frames_written;
    uint64_t frames_read;

    pthread_mutex_t mutex;

    uint8_t storage[];
} SharedRing;

static inline size_t shared_ring_align_up(size_t value, size_t alignment)
{
    return (value + alignment - 1u) & ~(alignment - 1u);
}

static inline size_t shared_ring_header_size(void)
{
    return offsetof(SharedRing, storage);
}

static inline uint32_t shared_ring_slot_stride_for_frame(uint32_t frame_data_size)
{
    return (uint32_t)shared_ring_align_up(
        sizeof(FrameSlotHeader) + (size_t)frame_data_size,
        SHARED_RING_ALIGNMENT
    );
}

static inline size_t shared_ring_size_for_layout(uint32_t slot_count, uint32_t frame_data_size)
{
    const size_t slot_stride = shared_ring_slot_stride_for_frame(frame_data_size);
    return shared_ring_header_size() + ((size_t)slot_count * slot_stride);
}

static inline FrameSlotHeader *shared_ring_slot_at(SharedRing *ring, uint32_t index)
{
    return (FrameSlotHeader *)(void *)(ring->storage + ((size_t)index * ring->slot_stride));
}

static inline const FrameSlotHeader *shared_ring_const_slot_at(const SharedRing *ring, uint32_t index)
{
    return (const FrameSlotHeader *)(const void *)(ring->storage + ((size_t)index * ring->slot_stride));
}

static inline uint8_t *shared_ring_slot_payload(FrameSlotHeader *slot)
{
    return ((uint8_t *)(void *)slot) + sizeof(FrameSlotHeader);
}

static inline const uint8_t *shared_ring_const_slot_payload(const FrameSlotHeader *slot)
{
    return ((const uint8_t *)(const void *)slot) + sizeof(FrameSlotHeader);
}

FRAME_PROTOCOL_STATIC_ASSERT(sizeof(FrameSlotHeader) == 72u, "FrameSlotHeader 72 byte olmali");

#endif
