#ifndef DEBUG_TAP_H
#define DEBUG_TAP_H

#include "frame_protocol.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DEBUG_TAP_SHM_KEY 0x43414D44 /* CAMD */
#define DEBUG_TAP_VERSION 2u

/*
 * Raw Frame Inspector normalde sadece secilen bir bolgeyi okur.
 * "Frame Ozeti" modunda ise tek frame'in tamamini bir kerede okuyup
 * istatistik cikarmamiz gerekir.
 *
 * Bu deger debug shared-memory boyutunu BUYUTMEZ. Shared memory zaten
 * writer tarafinda tam frame'i tutar. Bu sadece monitorun tek snapshot
 * isteginde kopyalayabilecegi en yuksek byte miktaridir.
 *
 * Clean transport 616x512 UYVY icin frame boyutu 630784 byte'tir;
 * 1 MiB bu frame icin fazlasiyla yeterlidir.
 */
#define DEBUG_TAP_MAX_VIEW_BYTES (1024u * 1024u)

typedef struct DebugTap {
    int shmid;
    void *mapping;
    size_t mapped_size;
    int owner;
} DebugTap;

void debug_tap_init(DebugTap *tap);
int debug_tap_create(DebugTap *tap, uint32_t active_camera_mask, uint32_t frame_capacity);
int debug_tap_attach_read_only(DebugTap *tap);
int debug_tap_publish(DebugTap *tap, const FrameDescriptor *descriptor, const uint8_t *payload);
int debug_tap_snapshot(
    DebugTap *tap,
    uint32_t camera_id,
    uint32_t offset,
    uint32_t requested_bytes,
    FrameDescriptor *descriptor_out,
    uint8_t *bytes_out,
    uint32_t *copied_bytes,
    uint32_t *writer_alive
);
int debug_tap_set_writer_alive(DebugTap *tap, uint32_t alive);
int debug_tap_detach(DebugTap *tap);
int debug_tap_destroy(DebugTap *tap);
int debug_tap_shmid(const DebugTap *tap);
uint32_t debug_tap_frame_capacity(const DebugTap *tap);
uint32_t debug_tap_active_camera_mask(const DebugTap *tap);

#ifdef __cplusplus
}
#endif

#endif
