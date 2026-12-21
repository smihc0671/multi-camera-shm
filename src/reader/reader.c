#define _POSIX_C_SOURCE 200809L

#include "reader_core.h"
#include "frame_protocol.h"

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static volatile sig_atomic_t stop_requested = 0;

static void handle_signal(int signal_number)
{
    (void)signal_number;
    stop_requested = 1;
}

static int install_signal_handlers(void)
{
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_signal;
    sigemptyset(&action.sa_mask);

    if (sigaction(SIGINT, &action, NULL) == -1 ||
        sigaction(SIGTERM, &action, NULL) == -1) {
        return -1;
    }

    return 0;
}

static uint64_t monotonic_now_ns(void)
{
    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) == -1) {
        return 0u;
    }

    return ((uint64_t)now.tv_sec * 1000000000ULL) +
        (uint64_t)now.tv_nsec;
}

/*
 * Raw flags=0x7 gibi okunmasi zor bir deger gostermek yerine
 * timestamp durumunu insan tarafindan okunabilir hale getiriyoruz.
 */
/*
 * Timestamp bilgisini artik kamera satirlarinda tekrar tekrar yazmiyoruz.
 * Grup seviyesinde tek bir ozet uretiyoruz.
 */
static const char *group_timestamp_status(const ReaderGroupInfo *group)
{
    int saw_fallback = 0;
    int saw_invalid = 0;
    int all_monotonic = 1;

    for (uint32_t id = 0u; id < READER_CORE_MAX_CAMERA_COUNT; ++id) {
        if ((group->active_camera_mask & (1u << id)) == 0u)
            continue;

        const uint32_t flags = group->frames[id].flags;

        if ((flags & FRAME_FLAG_CAPTURE_TIMESTAMP_FALLBACK) != 0u)
            saw_fallback = 1;

        if ((flags & FRAME_FLAG_CAPTURE_TIMESTAMP_VALID) == 0u)
            saw_invalid = 1;

        if ((flags & FRAME_FLAG_CAPTURE_TIMESTAMP_MONOTONIC) == 0u)
            all_monotonic = 0;
    }

    if (saw_invalid)
        return "TS=INVALID";

    if (saw_fallback)
        return "TS=FALLBACK";

    if (all_monotonic)
        return "TS=MONOTONIC";

    return "TS=VALID";
}

/*
 * Kaynak tarafinda eski bir V4L2 frame'i atlandiysa bunu hata gibi
 * gostermiyoruz. Bu, latest-frame-wins mantiginin bilerek yaptigi bir sey:
 * eski frame yerine en guncel frame secildi.
 */
static int group_used_latest_frame(const ReaderGroupInfo *group)
{
    for (uint32_t id = 0u; id < READER_CORE_MAX_CAMERA_COUNT; ++id) {
        if ((group->active_camera_mask & (1u << id)) == 0u)
            continue;

        if ((group->frames[id].flags & FRAME_FLAG_SOURCE_FRAME_DROPPED) != 0u)
            return 1;
    }

    return 0;
}

static void print_group(
    ReaderCore *core,
    const ReaderGroupInfo *group,
    double read_fps)
{
    uint64_t earliest_capture = UINT64_MAX;
    uint64_t first_global = UINT64_MAX;
    uint64_t last_global = 0u;
    const char *ts_status = group_timestamp_status(group);
    const int latest_frame_selected = group_used_latest_frame(group);

    for (uint32_t id = 0u; id < READER_CORE_MAX_CAMERA_COUNT; ++id) {
        if ((group->active_camera_mask & (1u << id)) == 0u)
            continue;

        const ReaderFrameInfo *frame = &group->frames[id];

        if (frame->capture_timestamp_ns < earliest_capture)
            earliest_capture = frame->capture_timestamp_ns;

        if (frame->global_sequence < first_global)
            first_global = frame->global_sequence;

        if (frame->global_sequence > last_global)
            last_global = frame->global_sequence;
    }

    if (read_fps > 0.0) {
        printf(
            "Frame %-7llu | Global %llu-%llu | SHM okuma %5.1f grup/s | "
            "Sync %6.3f ms | %s%s | %s\n",
            (unsigned long long)group->frame_sequence,
            (unsigned long long)first_global,
            (unsigned long long)last_global,
            read_fps,
            (double)group->sync_delta_ns / 1000000.0,
            ts_status,
            latest_frame_selected ? " | GUNCEL FRAME SECILDI" : "",
            group->sync_ok ? "OK" : "SYNC WARN"
        );
    } else {
        printf(
            "Frame %-7llu | Global %llu-%llu | SHM okuma  hesaplanıyor | "
            "Sync %6.3f ms | %s%s | %s\n",
            (unsigned long long)group->frame_sequence,
            (unsigned long long)first_global,
            (unsigned long long)last_global,
            (double)group->sync_delta_ns / 1000000.0,
            ts_status,
            latest_frame_selected ? " | GUNCEL FRAME SECILDI" : "",
            group->sync_ok ? "OK" : "SYNC WARN"
        );
    }

    /*
     * Mutlak capture timestamp'i gostermiyoruz.
     * Her kameranin, grubun en erken capture zamanina gore farkini veriyoruz.
     *
     * SIMULATE-4 modunda dort logical kamera ayni fiziksel frame'i kullandigi
     * icin hepsinde +0.000 ms gorulmesi normaldir.
     */
    for (uint32_t id = 0u; id < READER_CORE_MAX_CAMERA_COUNT; ++id) {
        if ((group->active_camera_mask & (1u << id)) == 0u)
            continue;

        const ReaderFrameInfo *frame = &group->frames[id];
        const double relative_ms =
            frame->capture_timestamp_ns >= earliest_capture
                ? (double)(frame->capture_timestamp_ns - earliest_capture) / 1000000.0
                : 0.0;

        {
            const uint32_t expected_size = reader_core_frame_size(core);
            const int size_ok = frame->data_size == expected_size;

            printf(
                "  Kamera %u | Global %-8llu | Payload %u/%u B | %s | "
                "Capture farki +%6.3f ms\n",
                id,
                (unsigned long long)frame->global_sequence,
                frame->data_size,
                expected_size,
                size_ok ? "SIZE OK" : "SIZE HATA",
                relative_ms
            );
        }
    }

    printf("\n");
}

int main(void)
{
    ReaderCore *core = NULL;
    uint64_t groups = 0u;
    int exit_code = EXIT_FAILURE;

    uint64_t rate_window_start_ns = 0u;
    uint64_t rate_window_groups = 0u;
    double read_fps = 0.0;

    setvbuf(stdout, NULL, _IONBF, 0);

    if (install_signal_handlers() == -1) {
        perror("sigaction");
        return EXIT_FAILURE;
    }

    core = reader_core_create();
    if (core == NULL) {
        perror("reader_core_create");
        return EXIT_FAILURE;
    }

    printf("MultiCameraShm Terminal Reader\n");
    printf("==============================\n");
    printf("Writer / shared memory bekleniyor...\n");

    if (reader_core_open(core, 30000u) == -1) {
        perror("reader_core_open");
        goto cleanup;
    }

    printf("\nBaglanti\n");
    printf("--------\n");
    printf(
        "Aktif kameralar : %u / 4 (mask=0x%X)\n",
        reader_core_active_camera_count(core),
        reader_core_active_camera_mask(core)
    );
    printf(
        "Frame           : %ux%u UYVY\n",
        reader_core_frame_width(core),
        reader_core_frame_height(core)
    );
    printf(
        "Stride          : %u byte\n",
        reader_core_frame_stride(core)
    );
    printf(
        "Frame boyutu    : %u byte\n",
        reader_core_frame_size(core)
    );
    printf(
        "Sync toleransi  : %.3f ms\n",
        (double)reader_core_sync_tolerance_ns(core) / 1000000.0
    );

    printf("\nAkis\n");
    printf("----\n");

    rate_window_start_ns = monotonic_now_ns();

    while (stop_requested == 0) {
        ReaderGroupInfo group;
        const int result = reader_core_read_group(core, &group);

        if (result == 0) {
            printf("Normal veri sonu.\n");
            exit_code = EXIT_SUCCESS;
            break;
        }

        if (result == -1) {
            if (errno == ECANCELED) {
                exit_code = EXIT_SUCCESS;
                break;
            }

            perror("reader_core_read_group");
            goto cleanup;
        }

        ++groups;
        ++rate_window_groups;

        {
            const uint64_t now_ns = monotonic_now_ns();

            if (rate_window_start_ns != 0u &&
                now_ns > rate_window_start_ns &&
                now_ns - rate_window_start_ns >= 1000000000ULL) {

                const double elapsed_s =
                    (double)(now_ns - rate_window_start_ns) / 1000000000.0;

                read_fps = elapsed_s > 0.0
                    ? (double)rate_window_groups / elapsed_s
                    : 0.0;

                rate_window_start_ns = now_ns;
                rate_window_groups = 0u;
            }
        }

        /*
         * Terminali gereksiz doldurmamak icin:
         * ilk 10 grup + sonra her 31. grup.
         */
        if (groups <= 10u || (group.frame_sequence % 31u) == 0u) {
            print_group(core, &group, read_fps);
        }
    }

    if (stop_requested != 0) {
        (void)reader_core_request_shutdown(core);
        exit_code = EXIT_SUCCESS;
    }

cleanup:
    (void)reader_core_close(core);
    reader_core_destroy(core);

    printf(
        "\nReader kapandi. Toplam okunan grup: %llu\n",
        (unsigned long long)groups
    );

    return exit_code;
}
