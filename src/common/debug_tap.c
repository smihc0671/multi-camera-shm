#include "debug_tap.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>

#define DEBUG_TAP_MAGIC 0x44544232u /* DTB2 */
#define DEBUG_TAP_PERMISSIONS 0660
#define DEBUG_TAP_SNAPSHOT_RETRIES 64u
#define DEBUG_TAP_ALIGNMENT 64u

typedef struct DebugTapFrameHeader {
    uint64_t guard;
    uint32_t valid;
    uint32_t reserved;
    FrameDescriptor descriptor;
} DebugTapFrameHeader;

typedef struct DebugTapShared {
    uint32_t magic;
    uint32_t version;
    uint32_t max_camera_count;
    uint32_t active_camera_mask;
    uint32_t frame_capacity;
    uint32_t slot_stride;
    uint32_t writer_alive;
    uint32_t reserved;
    uint8_t storage[];
} DebugTapShared;

static size_t align_up(size_t value, size_t alignment)
{
    return (value + alignment - 1u) & ~(alignment - 1u);
}

static uint32_t slot_stride_for_capacity(uint32_t frame_capacity)
{
    return (uint32_t)align_up(sizeof(DebugTapFrameHeader) + (size_t)frame_capacity, DEBUG_TAP_ALIGNMENT);
}

static size_t total_size_for_capacity(uint32_t frame_capacity)
{
    return sizeof(DebugTapShared) + (size_t)MAX_CAMERA_COUNT * slot_stride_for_capacity(frame_capacity);
}

static DebugTapShared *shared_from_tap(DebugTap *tap)
{
    return tap != NULL && tap->mapping != NULL ? (DebugTapShared *)tap->mapping : NULL;
}

static const DebugTapShared *shared_from_const(const DebugTap *tap)
{
    return tap != NULL && tap->mapping != NULL ? (const DebugTapShared *)tap->mapping : NULL;
}

static DebugTapFrameHeader *frame_at(DebugTapShared *shared, uint32_t camera_id)
{
    return (DebugTapFrameHeader *)(void *)(shared->storage + (size_t)camera_id * shared->slot_stride);
}

static const DebugTapFrameHeader *const_frame_at(const DebugTapShared *shared, uint32_t camera_id)
{
    return (const DebugTapFrameHeader *)(const void *)(shared->storage + (size_t)camera_id * shared->slot_stride);
}

static uint8_t *frame_payload(DebugTapFrameHeader *frame)
{
    return ((uint8_t *)(void *)frame) + sizeof(DebugTapFrameHeader);
}

static const uint8_t *const_frame_payload(const DebugTapFrameHeader *frame)
{
    return ((const uint8_t *)(const void *)frame) + sizeof(DebugTapFrameHeader);
}

void debug_tap_init(DebugTap *tap)
{
    if (tap == NULL) return;
    tap->shmid = -1;
    tap->mapping = NULL;
    tap->mapped_size = 0u;
    tap->owner = 0;
}

int debug_tap_create(DebugTap *tap, uint32_t active_camera_mask, uint32_t frame_capacity)
{
    int shmid;
    void *mapping;
    DebugTapShared *shared;
    size_t total_size;

    if (tap == NULL || frame_capacity == 0u || active_camera_mask == 0u) {
        errno = EINVAL;
        return -1;
    }
    if (tap->mapping != NULL) {
        errno = EBUSY;
        return -1;
    }

    total_size = total_size_for_capacity(frame_capacity);
    shmid = shmget((key_t)DEBUG_TAP_SHM_KEY, total_size, DEBUG_TAP_PERMISSIONS | IPC_CREAT | IPC_EXCL);
    if (shmid == -1) return -1;

    mapping = shmat(shmid, NULL, 0);
    if (mapping == (void *)-1) {
        const int saved = errno;
        (void)shmctl(shmid, IPC_RMID, NULL);
        errno = saved;
        return -1;
    }

    memset(mapping, 0, total_size);
    shared = (DebugTapShared *)mapping;
    shared->magic = DEBUG_TAP_MAGIC;
    shared->version = DEBUG_TAP_VERSION;
    shared->max_camera_count = MAX_CAMERA_COUNT;
    shared->active_camera_mask = active_camera_mask;
    shared->frame_capacity = frame_capacity;
    shared->slot_stride = slot_stride_for_capacity(frame_capacity);
    __atomic_store_n(&shared->writer_alive, 1u, __ATOMIC_SEQ_CST);

    tap->shmid = shmid;
    tap->mapping = mapping;
    tap->mapped_size = total_size;
    tap->owner = 1;
    return 0;
}

int debug_tap_attach_read_only(DebugTap *tap)
{
    int shmid;
    void *mapping;
    struct shmid_ds info;
    const DebugTapShared *shared;

    if (tap == NULL || tap->mapping != NULL) {
        errno = EINVAL;
        return -1;
    }

    shmid = shmget((key_t)DEBUG_TAP_SHM_KEY, 1u, 0440);
    if (shmid == -1) return -1;
    if (shmctl(shmid, IPC_STAT, &info) == -1) return -1;

    mapping = shmat(shmid, NULL, SHM_RDONLY);
    if (mapping == (void *)-1) return -1;
    shared = (const DebugTapShared *)mapping;

    if (shared->magic != DEBUG_TAP_MAGIC || shared->version != DEBUG_TAP_VERSION ||
        shared->max_camera_count != MAX_CAMERA_COUNT || shared->frame_capacity == 0u ||
        shared->slot_stride != slot_stride_for_capacity(shared->frame_capacity) ||
        (size_t)info.shm_segsz != total_size_for_capacity(shared->frame_capacity)) {
        (void)shmdt(mapping);
        errno = EPROTO;
        return -1;
    }

    tap->shmid = shmid;
    tap->mapping = mapping;
    tap->mapped_size = (size_t)info.shm_segsz;
    tap->owner = 0;
    return 0;
}

int debug_tap_publish(DebugTap *tap, const FrameDescriptor *descriptor, const uint8_t *payload)
{
    DebugTapShared *shared;
    DebugTapFrameHeader *frame;
    uint64_t guard;

    if (tap == NULL || descriptor == NULL || payload == NULL || tap->owner == 0 ||
        descriptor->segment_id >= MAX_CAMERA_COUNT) {
        errno = EINVAL;
        return -1;
    }

    shared = shared_from_tap(tap);
    if (shared == NULL || descriptor->data_size > shared->frame_capacity) {
        errno = EPROTO;
        return -1;
    }

    frame = frame_at(shared, descriptor->segment_id);
    guard = __atomic_load_n(&frame->guard, __ATOMIC_SEQ_CST);
    if ((guard & 1u) != 0u) guard++;
    __atomic_store_n(&frame->guard, guard + 1u, __ATOMIC_SEQ_CST);
    frame->descriptor = *descriptor;
    memcpy(frame_payload(frame), payload, descriptor->data_size);
    frame->valid = 1u;
    __atomic_store_n(&frame->guard, guard + 2u, __ATOMIC_SEQ_CST);
    return 0;
}

int debug_tap_snapshot(
    DebugTap *tap,
    uint32_t camera_id,
    uint32_t offset,
    uint32_t requested_bytes,
    FrameDescriptor *descriptor_out,
    uint8_t *bytes_out,
    uint32_t *copied_bytes,
    uint32_t *writer_alive)
{
    const DebugTapShared *shared;
    const DebugTapFrameHeader *frame;

    if (tap == NULL || descriptor_out == NULL || bytes_out == NULL || copied_bytes == NULL ||
        writer_alive == NULL || camera_id >= MAX_CAMERA_COUNT || requested_bytes == 0u ||
        requested_bytes > DEBUG_TAP_MAX_VIEW_BYTES) {
        errno = EINVAL;
        return -1;
    }

    shared = shared_from_const(tap);
    if (shared == NULL) {
        errno = ENOTCONN;
        return -1;
    }
    *writer_alive = __atomic_load_n(&shared->writer_alive, __ATOMIC_SEQ_CST);
    frame = const_frame_at(shared, camera_id);

    for (uint32_t attempt = 0u; attempt < DEBUG_TAP_SNAPSHOT_RETRIES; ++attempt) {
        uint64_t before = __atomic_load_n(&frame->guard, __ATOMIC_SEQ_CST);
        FrameDescriptor local;
        uint32_t available;
        uint32_t to_copy;
        uint64_t after;

        if ((before & 1u) != 0u) continue;
        if (frame->valid == 0u) {
            errno = ENODATA;
            return -1;
        }

        local = frame->descriptor;
        if (local.segment_id != camera_id || local.data_size > shared->frame_capacity) {
            errno = EPROTO;
            return -1;
        }
        if (offset >= local.data_size) {
            errno = ERANGE;
            return -1;
        }

        available = local.data_size - offset;
        to_copy = requested_bytes < available ? requested_bytes : available;
        memcpy(bytes_out, const_frame_payload(frame) + offset, to_copy);
        after = __atomic_load_n(&frame->guard, __ATOMIC_SEQ_CST);

        if (before == after && (after & 1u) == 0u) {
            *descriptor_out = local;
            *copied_bytes = to_copy;
            *writer_alive = __atomic_load_n(&shared->writer_alive, __ATOMIC_SEQ_CST);
            return 0;
        }
    }

    errno = EAGAIN;
    return -1;
}

int debug_tap_set_writer_alive(DebugTap *tap, uint32_t alive)
{
    DebugTapShared *shared;
    if (tap == NULL || tap->owner == 0 || (shared = shared_from_tap(tap)) == NULL) {
        errno = EINVAL;
        return -1;
    }
    __atomic_store_n(&shared->writer_alive, alive != 0u ? 1u : 0u, __ATOMIC_SEQ_CST);
    return 0;
}

int debug_tap_detach(DebugTap *tap)
{
    if (tap == NULL) { errno = EINVAL; return -1; }
    if (tap->mapping == NULL) { debug_tap_init(tap); return 0; }
    if (shmdt(tap->mapping) == -1) return -1;
    debug_tap_init(tap);
    return 0;
}

int debug_tap_destroy(DebugTap *tap)
{
    int first_error = 0;
    int shmid;
    void *mapping;
    if (tap == NULL) { errno = EINVAL; return -1; }
    if (tap->mapping == NULL) { debug_tap_init(tap); return 0; }
    if (tap->owner == 0) return debug_tap_detach(tap);

    shmid = tap->shmid;
    mapping = tap->mapping;
    (void)debug_tap_set_writer_alive(tap, 0u);
    if (shmctl(shmid, IPC_RMID, NULL) == -1) first_error = errno;
    if (shmdt(mapping) == -1 && first_error == 0) first_error = errno;
    debug_tap_init(tap);
    if (first_error != 0) { errno = first_error; return -1; }
    return 0;
}

int debug_tap_shmid(const DebugTap *tap)
{
    return tap != NULL ? tap->shmid : -1;
}

uint32_t debug_tap_frame_capacity(const DebugTap *tap)
{
    const DebugTapShared *shared = shared_from_const(tap);
    return shared != NULL ? shared->frame_capacity : 0u;
}

uint32_t debug_tap_active_camera_mask(const DebugTap *tap)
{
    const DebugTapShared *shared = shared_from_const(tap);
    return shared != NULL ? shared->active_camera_mask : 0u;
}
