#ifndef READER_CORE_H
#define READER_CORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define READER_CORE_MAX_CAMERA_COUNT 4u

typedef struct ReaderFrameInfo {
    uint32_t camera_id;

    /*
     * Shared memory'den okunan descriptor'in bildirdigi payload boyutu.
     * Terminal reader bunu beklenen frame boyutuyla karsilastirabilir.
     */
    uint32_t data_size;

    uint64_t frame_sequence;
    uint64_t global_sequence;
    uint64_t capture_timestamp_ns;
    uint64_t arrival_timestamp_ns;
    uint32_t flags;
} ReaderFrameInfo;

typedef struct ReaderGroupInfo {
    uint64_t frame_sequence;
    uint64_t sync_delta_ns;
    uint32_t sync_ok;
    uint32_t active_camera_count;
    uint32_t active_camera_mask;
    ReaderFrameInfo frames[READER_CORE_MAX_CAMERA_COUNT];
} ReaderGroupInfo;

typedef struct ReaderCore ReaderCore;

ReaderCore *reader_core_create(void);
int reader_core_open(ReaderCore *core, uint32_t timeout_ms);
int reader_core_read_group(ReaderCore *core, ReaderGroupInfo *group);
const uint8_t *reader_core_frame_data(const ReaderCore *core, uint32_t camera_id);
int reader_core_request_shutdown(ReaderCore *core);
int reader_core_close(ReaderCore *core);
void reader_core_destroy(ReaderCore *core);

uint32_t reader_core_active_camera_count(const ReaderCore *core);
uint32_t reader_core_active_camera_mask(const ReaderCore *core);
uint32_t reader_core_frame_width(const ReaderCore *core);
uint32_t reader_core_frame_height(const ReaderCore *core);
uint32_t reader_core_frame_stride(const ReaderCore *core);
uint32_t reader_core_frame_size(const ReaderCore *core);
uint64_t reader_core_sync_tolerance_ns(const ReaderCore *core);

#ifdef __cplusplus
}
#endif

#endif
