// SD write benchmark for the ESP-IDF "sdmmc" example.
//
// How to use:
//   1. Paste this whole file's contents into the example's main .c file,
//      above app_main(). Add these includes at the top of that file if missing:
//        #include <unistd.h>
//        #include "esp_timer.h"
//        #include "esp_heap_caps.h"
//   2. Right after the "Filesystem mounted" log line (and before the card is
//      unmounted), add:   sd_bench_all("/sdcard");
//   3. Build, flash, monitor. The test writes four 100 MB files in a row and
//      deletes each one afterwards, so it takes a minute or two.
//
// It measures the things that decide your ring buffer size:
//   - sustained write speed
//   - the slowest single write (the latency spike)
//   - how many writes were slow (over 50 / 100 / 250 ms)
//   - the slowest flush+fsync

#define BENCH_TOTAL_BYTES  (100u * 1024u * 1024u)
#define BENCH_SYNC_EVERY   (4u * 1024u * 1024u)   // fsync every 4 MB, like a real recorder would

static const char *BENCH_TAG = "sd_bench";

static void sd_bench_run(const char *dir, size_t chunk)
{
    char path[64];
    snprintf(path, sizeof(path), "%s/bench.bin", dir);

    uint8_t *buf = heap_caps_aligned_alloc(64, chunk, MALLOC_CAP_DMA);
    if (!buf) {
        ESP_LOGE(BENCH_TAG, "buffer alloc failed for chunk %u", (unsigned)chunk);
        return;
    }
    for (size_t i = 0; i < chunk; i++) {
        buf[i] = (uint8_t)(i * 31u + 7u);
    }

    FILE *f = fopen(path, "wb");
    if (!f) {
        ESP_LOGE(BENCH_TAG, "cannot open %s", path);
        free(buf);
        return;
    }
    setvbuf(f, NULL, _IONBF, 0);   // unbuffered, so each fwrite is a real write

    int64_t t_start = esp_timer_get_time();
    int64_t max_write_us = 0, max_sync_us = 0;
    uint32_t n_writes = 0, over50 = 0, over100 = 0, over250 = 0;
    size_t written = 0, since_sync = 0;
    bool failed = false;

    while (written < BENCH_TOTAL_BYTES) {
        int64_t t0 = esp_timer_get_time();
        size_t n = fwrite(buf, 1, chunk, f);
        int64_t dt = esp_timer_get_time() - t0;

        if (n != chunk) {
            ESP_LOGE(BENCH_TAG, "short write at %u bytes", (unsigned)written);
            failed = true;
            break;
        }
        n_writes++;
        written += n;
        since_sync += n;

        if (dt > max_write_us) max_write_us = dt;
        if (dt > 50000)  over50++;
        if (dt > 100000) over100++;
        if (dt > 250000) over250++;

        if (since_sync >= BENCH_SYNC_EVERY) {
            t0 = esp_timer_get_time();
            fflush(f);
            fsync(fileno(f));
            dt = esp_timer_get_time() - t0;
            if (dt > max_sync_us) max_sync_us = dt;
            since_sync = 0;
        }
    }

    fflush(f);
    fsync(fileno(f));
    int64_t t_end = esp_timer_get_time();
    fclose(f);
    unlink(path);
    free(buf);

    double secs = (double)(t_end - t_start) / 1e6;
    double mbps = ((double)written / (1024.0 * 1024.0)) / secs;

    ESP_LOGI(BENCH_TAG,
             "chunk %6u B | %.2f MB/s | %u writes | max write %lld ms | >50ms: %u  >100ms: %u  >250ms: %u | max sync %lld ms%s",
             (unsigned)chunk, mbps, (unsigned)n_writes,
             (long long)(max_write_us / 1000),
             (unsigned)over50, (unsigned)over100, (unsigned)over250,
             (long long)(max_sync_us / 1000),
             failed ? " | FAILED" : "");
}

static void sd_bench_all(const char *dir)
{
    ESP_LOGI(BENCH_TAG, "starting benchmark (100 MB per run, fsync every 4 MB)");
    const size_t chunks[] = { 16 * 1024, 32 * 1024, 64 * 1024, 128 * 1024 };
    for (size_t i = 0; i < sizeof(chunks) / sizeof(chunks[0]); i++) {
        sd_bench_run(dir, chunks[i]);
    }
    ESP_LOGI(BENCH_TAG, "benchmark done");
}

// ---------------------------------------------------------------------------
// Timed benchmark: writes continuously for duration_s seconds using one chunk
// size, printing a progress line every 30 s plus a final summary.
// The file is restarted every 256 MB so it never nears FAT32's 4 GB limit.
//
// Usage (instead of sd_bench_all):   sd_bench_timed("/sdcard", 64 * 1024, 300);
// ---------------------------------------------------------------------------
static void sd_bench_timed(const char *dir, size_t chunk, int duration_s)
{
    const size_t  FILE_LIMIT = 256u * 1024u * 1024u;
    const int64_t REPORT_US  = 30LL * 1000000LL;

    char path[64];
    snprintf(path, sizeof(path), "%s/bench.bin", dir);

    uint8_t *buf = heap_caps_aligned_alloc(64, chunk, MALLOC_CAP_DMA);
    if (!buf) {
        ESP_LOGE(BENCH_TAG, "buffer alloc failed");
        return;
    }
    for (size_t i = 0; i < chunk; i++) {
        buf[i] = (uint8_t)(i * 31u + 7u);
    }

    FILE *f = fopen(path, "wb");
    if (!f) {
        ESP_LOGE(BENCH_TAG, "cannot open %s", path);
        free(buf);
        return;
    }
    setvbuf(f, NULL, _IONBF, 0);

    ESP_LOGI(BENCH_TAG, "timed run: chunk %u B for %d s", (unsigned)chunk, duration_s);

    int64_t t_start  = esp_timer_get_time();
    int64_t t_stop   = t_start + (int64_t)duration_s * 1000000LL;
    int64_t t_report = t_start + REPORT_US;

    // Totals for the whole run
    int64_t  max_write_us = 0, max_sync_us = 0;
    uint32_t n_writes = 0, over50 = 0, over100 = 0, over250 = 0, over1000 = 0;
    size_t   total = 0;

    // Stats for the current 30 s window
    int64_t i_max_us = 0;
    size_t  i_bytes = 0;

    size_t file_bytes = 0, since_sync = 0;
    bool failed = false;

    while (esp_timer_get_time() < t_stop) {
        int64_t t0 = esp_timer_get_time();
        size_t n = fwrite(buf, 1, chunk, f);
        int64_t dt = esp_timer_get_time() - t0;

        if (n != chunk) {
            ESP_LOGE(BENCH_TAG, "short write after %u MB", (unsigned)(total >> 20));
            failed = true;
            break;
        }
        n_writes++;
        total += n; i_bytes += n; file_bytes += n; since_sync += n;

        if (dt > max_write_us) max_write_us = dt;
        if (dt > i_max_us)     i_max_us = dt;
        if (dt > 50000)   over50++;
        if (dt > 100000)  over100++;
        if (dt > 250000)  over250++;
        if (dt > 1000000) over1000++;

        if (since_sync >= BENCH_SYNC_EVERY) {
            t0 = esp_timer_get_time();
            fflush(f);
            fsync(fileno(f));
            dt = esp_timer_get_time() - t0;
            if (dt > max_sync_us) max_sync_us = dt;
            since_sync = 0;
        }

        if (file_bytes >= FILE_LIMIT) {          // restart the file
            fclose(f);
            f = fopen(path, "wb");
            if (!f) {
                ESP_LOGE(BENCH_TAG, "reopen failed");
                failed = true;
                break;
            }
            setvbuf(f, NULL, _IONBF, 0);
            file_bytes = 0;
        }

        int64_t now = esp_timer_get_time();
        if (now >= t_report) {
            double win_mbps = ((double)i_bytes / (1024.0 * 1024.0)) / 30.0;
            ESP_LOGI(BENCH_TAG, "t=%3d s | %.2f MB/s | slowest write in window %lld ms",
                     (int)((now - t_start) / 1000000), win_mbps,
                     (long long)(i_max_us / 1000));
            i_max_us = 0;
            i_bytes = 0;
            t_report += REPORT_US;
        }
    }

    if (f) {
        fflush(f);
        fsync(fileno(f));
        fclose(f);
    }
    unlink(path);
    free(buf);

    double secs = (double)(esp_timer_get_time() - t_start) / 1e6;
    double mbps = ((double)total / (1024.0 * 1024.0)) / secs;

    ESP_LOGI(BENCH_TAG, "=== SUMMARY: %.0f s, %u MB written, %.2f MB/s average ===",
             secs, (unsigned)(total >> 20), mbps);
    ESP_LOGI(BENCH_TAG, "max write %lld ms | >50ms: %u  >100ms: %u  >250ms: %u  >1000ms: %u | max sync %lld ms%s",
             (long long)(max_write_us / 1000),
             (unsigned)over50, (unsigned)over100, (unsigned)over250, (unsigned)over1000,
             (long long)(max_sync_us / 1000),
             failed ? " | FAILED" : "");
}
