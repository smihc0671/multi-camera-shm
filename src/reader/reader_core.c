/*
 * reader_core.c
 * -------------
 * Shared memory ring'den bir "kamera grubu" okur.
 * Writer bir grup icinde aktif kamera frame'lerini kamera ID sirasiyla yazar.
 * ReaderCore bunlari tekrar camera0..camera3 buffer'larina ayirir ve
 * timestamp farkindan sync bilgisini hesaplar.
 */

#include "reader_core.h"

#include "frame_protocol.h"
#include "ring_buffer.h"
#include "transport_sysv.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct ReaderCore {
    SysVTransport transport;
    uint8_t *buffers[MAX_CAMERA_COUNT];
    uint32_t active_camera_count;
    uint32_t active_camera_mask;
    uint32_t active_camera_ids[MAX_CAMERA_COUNT];
    uint32_t frame_width;
    uint32_t frame_height;
    uint32_t frame_stride;
    uint32_t frame_size;
    uint64_t sync_tolerance_ns;
    uint64_t expected_global_sequence;
    uint64_t next_frame_sequence;
    int opened;
};

static void free_buffers(ReaderCore *core)
{
    for (uint32_t id = 0u; id < MAX_CAMERA_COUNT; ++id) {
        free(core->buffers[id]);
        core->buffers[id] = NULL;
    }
}

static int build_active_list(ReaderCore *core)
{
    uint32_t count = 0u;
    for (uint32_t id = 0u; id < MAX_CAMERA_COUNT; ++id) {
        if ((core->active_camera_mask & (1u << id)) == 0u) continue;
        core->active_camera_ids[count++] = id;
    }
    if (count != core->active_camera_count) {
        errno = EPROTO;
        return -1;
    }
    return 0;
}

static int validate_descriptor(
    const ReaderCore *core,
    const FrameDescriptor *descriptor,
    uint32_t expected_camera,
    uint64_t expected_frame,
    uint64_t expected_global)
{
    if (descriptor == NULL) {
        errno = EINVAL;
        return -1;
    }

    if (descriptor->segment_id != expected_camera ||
        descriptor->frame_sequence != expected_frame ||
        descriptor->global_sequence != expected_global ||
        descriptor->width != core->frame_width ||
        descriptor->height != core->frame_height ||
        descriptor->stride != core->frame_stride ||
        descriptor->data_size != core->frame_size ||
        descriptor->pixel_format != PIXEL_FORMAT_UYVY ||
        descriptor->memory_type != MEMORY_TYPE_SYSTEM_V_SHM ||
        (descriptor->flags & FRAME_FLAG_CAPTURE_TIMESTAMP_VALID) == 0u) {
        errno = EPROTO;
        return -1;
    }
    return 0;
}

ReaderCore *reader_core_create(void)
{
    ReaderCore *core = (ReaderCore *)calloc(1u, sizeof(*core));
    if (core == NULL) return NULL;
    sysv_transport_init(&core->transport);
    core->next_frame_sequence = 1u;
    return core;
}

int reader_core_open(ReaderCore *core, uint32_t timeout_ms)
{
    if (core == NULL) { errno = EINVAL; return -1; }
    if (core->opened != 0) { errno = EALREADY; return -1; }

    if (sysv_transport_open(&core->transport, timeout_ms) == -1) return -1;

    core->active_camera_count = core->transport.ring->active_camera_count;
    core->active_camera_mask = core->transport.ring->active_camera_mask;
    core->frame_width = core->transport.ring->frame_width;
    core->frame_height = core->transport.ring->frame_height;
    core->frame_stride = core->transport.ring->frame_stride;
    core->frame_size = core->transport.ring->frame_data_size;
    core->sync_tolerance_ns = core->transport.ring->sync_tolerance_ns;

    if (build_active_list(core) == -1) goto fail;

    for (uint32_t id = 0u; id < MAX_CAMERA_COUNT; ++id) {
        if ((core->active_camera_mask & (1u << id)) == 0u) continue;
        core->buffers[id] = (uint8_t *)malloc(core->frame_size);
        if (core->buffers[id] == NULL) goto fail;
    }

    core->expected_global_sequence = 0u;
    core->next_frame_sequence = 1u;
    core->opened = 1;
    return 0;

fail:
    {
        const int saved = errno != 0 ? errno : ENOMEM;
        free_buffers(core);
        (void)sysv_transport_detach(&core->transport);
        errno = saved;
        return -1;
    }
}

int reader_core_read_group(ReaderCore *core, ReaderGroupInfo *group)
{
    if (core == NULL || group == NULL || core->opened == 0 || core->active_camera_count == 0u) {
        errno = EINVAL;
        return -1;
    }

    memset(group, 0, sizeof(*group));
    group->active_camera_count = core->active_camera_count;
    group->active_camera_mask = core->active_camera_mask;

    for (uint32_t index = 0u; index < core->active_camera_count; ++index) {
        const uint32_t camera_id = core->active_camera_ids[index];
        FrameDescriptor descriptor = {0};

        if (ring_read_frame(
                core->transport.ring,
                &descriptor,
                core->buffers[camera_id],
                RING_WAIT_FOREVER) == -1) {
            if (errno == ENODATA && index == 0u) return 0;
            if (errno == ENODATA) errno = EPROTO;
            return -1;
        }

        if (validate_descriptor(
                core,
                &descriptor,
                camera_id,
                core->next_frame_sequence,
                core->expected_global_sequence) == -1) {
            return -1;
        }

        ReaderFrameInfo *info = &group->frames[camera_id];
        info->camera_id = camera_id;
        info->data_size = descriptor.data_size;
        info->frame_sequence = descriptor.frame_sequence;
        info->global_sequence = descriptor.global_sequence;
        info->capture_timestamp_ns = descriptor.capture_timestamp_ns;
        info->arrival_timestamp_ns = descriptor.arrival_timestamp_ns;
        info->flags = descriptor.flags;
        core->expected_global_sequence++;
    }

    group->frame_sequence = core->next_frame_sequence;

    {
        const uint32_t first = core->active_camera_ids[0];
        uint64_t earliest = group->frames[first].capture_timestamp_ns;
        uint64_t latest = earliest;
        for (uint32_t i = 1u; i < core->active_camera_count; ++i) {
            const uint64_t ts = group->frames[core->active_camera_ids[i]].capture_timestamp_ns;
            if (ts < earliest) earliest = ts;
            if (ts > latest) latest = ts;
        }
        group->sync_delta_ns = latest - earliest;
        group->sync_ok = group->sync_delta_ns <= core->sync_tolerance_ns ? 1u : 0u;
    }

    core->next_frame_sequence++;
    return 1;
}

const uint8_t *reader_core_frame_data(const ReaderCore *core, uint32_t camera_id)
{
    if (core == NULL || camera_id >= MAX_CAMERA_COUNT || core->opened == 0 ||
        (core->active_camera_mask & (1u << camera_id)) == 0u) {
        errno = EINVAL;
        return NULL;
    }
    return core->buffers[camera_id];
}

int reader_core_request_shutdown(ReaderCore *core)
{
    if (core == NULL) { errno = EINVAL; return -1; }
    if (core->opened == 0) return 0;
    return ring_request_shutdown(core->transport.ring);
}

int reader_core_close(ReaderCore *core)
{
    if (core == NULL) { errno = EINVAL; return -1; }
    if (core->opened == 0) return 0;
    free_buffers(core);
    if (sysv_transport_detach(&core->transport) == -1) return -1;
    core->opened = 0;
    core->active_camera_count = 0u;
    core->active_camera_mask = 0u;
    return 0;
}

void reader_core_destroy(ReaderCore *core)
{
    if (core == NULL) return;
    if (core->opened != 0) (void)reader_core_close(core);
    free_buffers(core);
    free(core);
}

uint32_t reader_core_active_camera_count(const ReaderCore *core) { return core ? core->active_camera_count : 0u; }
uint32_t reader_core_active_camera_mask(const ReaderCore *core) { return core ? core->active_camera_mask : 0u; }
uint32_t reader_core_frame_width(const ReaderCore *core) { return core ? core->frame_width : 0u; }
uint32_t reader_core_frame_height(const ReaderCore *core) { return core ? core->frame_height : 0u; }
uint32_t reader_core_frame_stride(const ReaderCore *core) { return core ? core->frame_stride : 0u; }
uint32_t reader_core_frame_size(const ReaderCore *core) { return core ? core->frame_size : 0u; }
uint64_t reader_core_sync_tolerance_ns(const ReaderCore *core) { return core ? core->sync_tolerance_ns : 0u; }
