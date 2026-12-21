#define _POSIX_C_SOURCE 200809L

#include "transport_sysv.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <time.h>

#define OPEN_POLL_INTERVAL_MS 10u

static int sleep_milliseconds(uint32_t milliseconds)
{
    struct timespec request;
    request.tv_sec = (time_t)(milliseconds / 1000u);
    request.tv_nsec = (long)(milliseconds % 1000u) * 1000000L;

    while (nanosleep(&request, &request) == -1) {
        if (errno != EINTR) {
            return -1;
        }
    }
    return 0;
}

static void set_initialized(SharedRing *ring, uint32_t value)
{
    __atomic_store_n(&ring->initialized, value, __ATOMIC_RELEASE);
}

static uint32_t get_initialized(const SharedRing *ring)
{
    return __atomic_load_n(&ring->initialized, __ATOMIC_ACQUIRE);
}

/*
 * Onceki writer beklenmedik sekilde kapanirsa System V segmenti sistemde
 * kalabilir. Yeni writer baslarken ayni key ile shmget(... IPC_EXCL ...)
 * EEXIST doner.
 *
 * Burada yalnizca HICBIR process'in bagli olmadigi (shm_nattch == 0)
 * eski segmenti siliyoruz. Aktif bir writer/reader varsa segmente dokunmuyoruz.
 */
static int remove_stale_segment_if_unused(key_t key)
{
    int old_shmid;
    struct shmid_ds info;

    old_shmid = shmget(key, 1u, 0);
    if (old_shmid == -1) {
        return -1;
    }

    if (shmctl(old_shmid, IPC_STAT, &info) == -1) {
        return -1;
    }

    if (info.shm_nattch != 0u) {
        errno = EEXIST;
        return -1;
    }

    if (shmctl(old_shmid, IPC_RMID, NULL) == -1) {
        return -1;
    }

    return 0;
}

void sysv_transport_init(SysVTransport *transport)
{
    if (transport == NULL) {
        return;
    }
    transport->shmid = -1;
    transport->is_owner = 0;
    transport->mapped_size = 0u;
    transport->ring = NULL;
}

static void cleanup_failed_create(SysVTransport *transport, int mutex_initialized)
{
    if (transport == NULL) {
        return;
    }

    if (transport->ring != NULL) {
        if (mutex_initialized != 0) {
            (void)pthread_mutex_destroy(&transport->ring->mutex);
        }
        (void)shmdt(transport->ring);
    }

    if (transport->shmid >= 0) {
        (void)shmctl(transport->shmid, IPC_RMID, NULL);
    }

    sysv_transport_init(transport);
}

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
    uint64_t sync_tolerance_ns)
{
    pthread_mutexattr_t attributes;
    int mutex_initialized = 0;
    int result;
    int saved_errno;
    void *mapping;
    uint32_t slot_count;
    size_t total_size;

    if (transport == NULL ||
        active_camera_count == 0u || active_camera_count > MAX_CAMERA_COUNT ||
        active_camera_mask == 0u || buffer_group_count == 0u ||
        frame_width == 0u || frame_height == 0u || frame_stride == 0u ||
        frame_data_size == 0u || pixel_format != PIXEL_FORMAT_UYVY) {
        errno = EINVAL;
        return -1;
    }

    if ((active_camera_mask & ~((1u << MAX_CAMERA_COUNT) - 1u)) != 0u) {
        errno = EINVAL;
        return -1;
    }

    slot_count = active_camera_count * buffer_group_count;
    total_size = shared_ring_size_for_layout(slot_count, frame_data_size);

    sysv_transport_init(transport);

    transport->shmid = shmget(
        (key_t)SHARED_RING_KEY,
        total_size,
        IPC_CREAT | IPC_EXCL | 0660
    );

    /*
     * Ayni key varsa once bunun gercekten sahipsiz eski bir segment olup
     * olmadigina bak. Bos ise otomatik temizle ve bir kez daha olustur.
     */
    if (transport->shmid == -1 && errno == EEXIST) {
        if (remove_stale_segment_if_unused((key_t)SHARED_RING_KEY) == 0) {
            transport->shmid = shmget(
                (key_t)SHARED_RING_KEY,
                total_size,
                IPC_CREAT | IPC_EXCL | 0660
            );
        }
    }

    if (transport->shmid == -1) {
        return -1;
    }

    transport->is_owner = 1;
    transport->mapped_size = total_size;

    mapping = shmat(transport->shmid, NULL, 0);
    if (mapping == (void *)-1) {
        saved_errno = errno;
        (void)shmctl(transport->shmid, IPC_RMID, NULL);
        sysv_transport_init(transport);
        errno = saved_errno;
        return -1;
    }

    transport->ring = (SharedRing *)mapping;
    memset(mapping, 0, total_size);

    result = pthread_mutexattr_init(&attributes);
    if (result != 0) {
        saved_errno = result;
        cleanup_failed_create(transport, 0);
        errno = saved_errno;
        return -1;
    }

    result = pthread_mutexattr_setpshared(&attributes, PTHREAD_PROCESS_SHARED);
    if (result != 0) {
        saved_errno = result;
        (void)pthread_mutexattr_destroy(&attributes);
        cleanup_failed_create(transport, 0);
        errno = saved_errno;
        return -1;
    }

    result = pthread_mutex_init(&transport->ring->mutex, &attributes);
    if (result != 0) {
        saved_errno = result;
        (void)pthread_mutexattr_destroy(&attributes);
        cleanup_failed_create(transport, 0);
        errno = saved_errno;
        return -1;
    }
    mutex_initialized = 1;

    result = pthread_mutexattr_destroy(&attributes);
    if (result != 0) {
        saved_errno = result;
        cleanup_failed_create(transport, mutex_initialized);
        errno = saved_errno;
        return -1;
    }

    transport->ring->magic = SHARED_RING_MAGIC;
    transport->ring->version = SHARED_RING_VERSION;
    transport->ring->max_camera_count = MAX_CAMERA_COUNT;
    transport->ring->active_camera_count = active_camera_count;
    transport->ring->active_camera_mask = active_camera_mask;
    transport->ring->buffer_group_count = buffer_group_count;
    transport->ring->slot_count = slot_count;
    transport->ring->slot_stride = shared_ring_slot_stride_for_frame(frame_data_size);
    transport->ring->frame_width = frame_width;
    transport->ring->frame_height = frame_height;
    transport->ring->frame_stride = frame_stride;
    transport->ring->frame_data_size = frame_data_size;
    transport->ring->pixel_format = pixel_format;
    transport->ring->sync_tolerance_ns = sync_tolerance_ns;

    transport->ring->write_index = 0u;
    transport->ring->read_index = 0u;
    transport->ring->ready_count = 0u;
    transport->ring->writer_finished = 0u;
    transport->ring->shutdown_requested = 0u;
    transport->ring->frames_written = 0u;
    transport->ring->frames_read = 0u;

    set_initialized(transport->ring, 1u);
    return 0;
}

int sysv_transport_validate(const SysVTransport *transport)
{
    struct shmid_ds info;
    size_t expected_size;

    if (transport == NULL || transport->ring == NULL || transport->shmid < 0) {
        errno = EINVAL;
        return -1;
    }

    if (shmctl(transport->shmid, IPC_STAT, &info) == -1) {
        return -1;
    }

    if (get_initialized(transport->ring) != 1u) {
        errno = EAGAIN;
        return -1;
    }

    if (transport->ring->magic != SHARED_RING_MAGIC ||
        transport->ring->version != SHARED_RING_VERSION ||
        transport->ring->max_camera_count != MAX_CAMERA_COUNT) {
        errno = EPROTO;
        return -1;
    }

    if (transport->ring->active_camera_count == 0u ||
        transport->ring->active_camera_count > MAX_CAMERA_COUNT ||
        transport->ring->active_camera_mask == 0u ||
        transport->ring->buffer_group_count == 0u ||
        transport->ring->slot_count !=
            transport->ring->active_camera_count * transport->ring->buffer_group_count ||
        transport->ring->frame_width == 0u ||
        transport->ring->frame_height == 0u ||
        transport->ring->frame_stride == 0u ||
        transport->ring->frame_data_size == 0u ||
        transport->ring->pixel_format != PIXEL_FORMAT_UYVY) {
        errno = EPROTO;
        return -1;
    }

    if (transport->ring->slot_stride !=
        shared_ring_slot_stride_for_frame(transport->ring->frame_data_size)) {
        errno = EPROTO;
        return -1;
    }

    expected_size = shared_ring_size_for_layout(
        transport->ring->slot_count,
        transport->ring->frame_data_size
    );

    if ((size_t)info.shm_segsz != expected_size) {
        errno = EPROTO;
        return -1;
    }

    return 0;
}

int sysv_transport_open(SysVTransport *transport, uint32_t timeout_ms)
{
    uint32_t waited_ms = 0u;
    int shmid;
    void *mapping;
    struct shmid_ds info;
    int saved_errno;

    if (transport == NULL) {
        errno = EINVAL;
        return -1;
    }

    sysv_transport_init(transport);

    for (;;) {
        shmid = shmget((key_t)SHARED_RING_KEY, 1u, 0);
        if (shmid >= 0) {
            break;
        }

        if (errno != ENOENT) {
            return -1;
        }

        if (waited_ms >= timeout_ms) {
            errno = ETIMEDOUT;
            return -1;
        }

        if (sleep_milliseconds(OPEN_POLL_INTERVAL_MS) == -1) {
            return -1;
        }
        waited_ms += OPEN_POLL_INTERVAL_MS;
    }

    if (shmctl(shmid, IPC_STAT, &info) == -1) {
        return -1;
    }

    mapping = shmat(shmid, NULL, 0);
    if (mapping == (void *)-1) {
        return -1;
    }

    transport->shmid = shmid;
    transport->is_owner = 0;
    transport->mapped_size = (size_t)info.shm_segsz;
    transport->ring = (SharedRing *)mapping;

    waited_ms = 0u;
    while (get_initialized(transport->ring) != 1u) {
        if (waited_ms >= timeout_ms) {
            saved_errno = ETIMEDOUT;
            (void)sysv_transport_detach(transport);
            errno = saved_errno;
            return -1;
        }

        if (sleep_milliseconds(OPEN_POLL_INTERVAL_MS) == -1) {
            saved_errno = errno;
            (void)sysv_transport_detach(transport);
            errno = saved_errno;
            return -1;
        }
        waited_ms += OPEN_POLL_INTERVAL_MS;
    }

    if (sysv_transport_validate(transport) == -1) {
        saved_errno = errno;
        (void)sysv_transport_detach(transport);
        errno = saved_errno;
        return -1;
    }

    return 0;
}

int sysv_transport_detach(SysVTransport *transport)
{
    if (transport == NULL) {
        errno = EINVAL;
        return -1;
    }

    if (transport->ring == NULL) {
        sysv_transport_init(transport);
        return 0;
    }

    if (shmdt(transport->ring) == -1) {
        return -1;
    }

    sysv_transport_init(transport);
    return 0;
}

int sysv_transport_destroy(SysVTransport *transport)
{
    struct shmid_ds info;
    int saved_errno = 0;
    int result;
    int only_owner_attached;

    if (transport == NULL || transport->ring == NULL ||
        transport->shmid < 0 || transport->is_owner == 0) {
        errno = EINVAL;
        return -1;
    }

    if (shmctl(transport->shmid, IPC_STAT, &info) == -1) {
        return -1;
    }

    /*
     * System V'nin dogal davranisini kullaniyoruz:
     * IPC_RMID segmenti hemen "silinmek uzere" isaretler.
     * Reader hala bagliysa bellek reader ayrilana kadar yasamaya devam eder,
     * fakat key hemen serbest kalir. Boylece sonraki writer EEXIST almaz.
     */
    only_owner_attached = (info.shm_nattch <= 1u) ? 1 : 0;
    set_initialized(transport->ring, 0u);

    if (shmctl(transport->shmid, IPC_RMID, NULL) == -1) {
        saved_errno = errno;
        set_initialized(transport->ring, 1u);
        errno = saved_errno;
        return -1;
    }

    /*
     * Mutex'i ancak bu segmentte bizden baska process yoksa destroy ediyoruz.
     * Reader bagliyken mutex destroy etmek guvenli degildir. Segment kernel
     * tarafindan son detach sonrasinda zaten tamamen serbest birakilir.
     */
    if (only_owner_attached != 0) {
        result = pthread_mutex_destroy(&transport->ring->mutex);
        if (result != 0) {
            saved_errno = result;
        }
    }

    if (shmdt(transport->ring) == -1 && saved_errno == 0) {
        saved_errno = errno;
    }

    sysv_transport_init(transport);

    if (saved_errno != 0) {
        errno = saved_errno;
        return -1;
    }

    return 0;
}
