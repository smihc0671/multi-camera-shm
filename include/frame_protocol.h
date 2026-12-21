#ifndef FRAME_PROTOCOL_H
#define FRAME_PROTOCOL_H

#ifdef __cplusplus
#define FRAME_PROTOCOL_STATIC_ASSERT(condition, message) static_assert((condition), message)
#else
#define FRAME_PROTOCOL_STATIC_ASSERT(condition, message) _Static_assert((condition), message)
#endif

#include <stdint.h>

#define FRAME_PROTOCOL_MAGIC 0x46524D45u /* FRME */
#define FRAME_PROTOCOL_VERSION 4u
#define MAX_CAMERA_COUNT 4u

/* Transport format: sources are normalized to UYVY before entering SHM. */
typedef enum PixelFormat {
    PIXEL_FORMAT_INVALID = 0,
    PIXEL_FORMAT_UYVY = 1
} PixelFormat;

typedef enum MemoryType {
    MEMORY_TYPE_INVALID = 0,
    MEMORY_TYPE_SYSTEM_V_SHM = 1
} MemoryType;

typedef enum FrameFlags {
    FRAME_FLAG_NONE = 0u,
    FRAME_FLAG_CAPTURE_TIMESTAMP_VALID = 1u << 0,
    FRAME_FLAG_ARRIVAL_TIMESTAMP_VALID = 1u << 1,
    FRAME_FLAG_CAPTURE_TIMESTAMP_MONOTONIC = 1u << 2,
    FRAME_FLAG_SOURCE_FRAME_DROPPED = 1u << 3,
    FRAME_FLAG_CAPTURE_TIMESTAMP_FALLBACK = 1u << 4
} FrameFlags;

typedef struct FrameDescriptor {
    uint32_t segment_id;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t data_size;
    uint32_t pixel_format;
    uint32_t memory_type;
    uint32_t flags;
    uint64_t frame_sequence;
    uint64_t global_sequence;
    uint64_t capture_timestamp_ns;
    uint64_t arrival_timestamp_ns;
} FrameDescriptor;

static inline uint32_t frame_uyvy_stride(uint32_t width)
{
    return width * 2u;
}

static inline uint32_t frame_uyvy_data_size(uint32_t width, uint32_t height)
{
    return frame_uyvy_stride(width) * height;
}

FRAME_PROTOCOL_STATIC_ASSERT(sizeof(uint32_t) == 4u, "uint32_t 4 byte olmali");
FRAME_PROTOCOL_STATIC_ASSERT(sizeof(uint64_t) == 8u, "uint64_t 8 byte olmali");
FRAME_PROTOCOL_STATIC_ASSERT(sizeof(FrameDescriptor) == 64u, "FrameDescriptor 64 byte olmali");

#endif
