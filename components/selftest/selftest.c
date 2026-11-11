// Self-test firmware: every component check in one place, so main.c can stay a plain boot
// sequence. Built when CONFIG_EOC_SELFTEST is set.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "sdkconfig.h"
#include "selftest.h"
#include "errors.h"
#include "timebase.h"
#include "logger.h"
#include "board.h"
#include "app_state.h"
#include "input.h"
#include "display.h"
#include "session.h"
#include "storage.h"
#include "media_buffer.h"
#include "writer.h"
#include "video_capture.h"

static const char *TAG = "selftest";

static int s_fails;

static void check(bool ok, const char *msg)
{
    if (ok) {
        ESP_LOGI(TAG, "PASS  %s", msg);
    } else {
        ESP_LOGE(TAG, "FAIL  %s", msg);
        s_fails++;
    }
}

static bool near(int64_t v, int64_t want, int64_t tol)
{
    return v >= want - tol && v <= want + tol;
}

// ---------------------------------------------------------------------------
// errors
// ---------------------------------------------------------------------------
static void errors_check(void)
{
    int problems = err_table_selftest();
    ESP_LOGI(TAG, "errors: %u codes, selftest %s", (unsigned)err_table_count(),
             problems == 0 ? "OK" : "FAILED");
    if (problems != 0) {
        s_fails++;
    }
}

// ---------------------------------------------------------------------------
// timebase
// ---------------------------------------------------------------------------
static void timebase_check(void)
{
    char buf[32];

    int64_t a = timebase_now_us();
    vTaskDelay(pdMS_TO_TICKS(100));
    int64_t b = timebase_now_us();
    check(near(b - a, 100000, 10000), "monotonic advances ~100 ms");

    check(!timebase_session_active(), "no session active at start");
    check(timebase_session_us() == 0, "session time is 0 before begin");
    int64_t pre = timebase_now_us();
    vTaskDelay(pdMS_TO_TICKS(50));
    timebase_session_begin();
    check(timebase_session_active(), "session active after begin");
    vTaskDelay(pdMS_TO_TICKS(300));
    check(near(timebase_session_us(), 300000, 20000), "session time ~300 ms after 300 ms");
    int64_t stamp = timebase_now_us();
    vTaskDelay(pdMS_TO_TICKS(200));
    check(near(timebase_to_session_us(stamp), 300000, 20000), "earlier stamp converts to ~300 ms");
    check(timebase_to_session_us(pre) < 0, "stamp from before the session is negative");
    timebase_session_end();
    check(!timebase_session_active(), "session inactive after end");
    check(timebase_session_us() == 0, "session time is 0 after end");

    check(!timebase_wall_valid(), "wall clock not valid at start");
    timebase_wall_string(buf, sizeof(buf));
    check(strcmp(buf, "(time not set)") == 0, "string says (time not set)");
    check(!timebase_set_wall_time(1000), "rejects a 1970 value");
    check(!timebase_set_wall_time(4102444800LL), "rejects 2100-01-01");
    check(!timebase_wall_valid(), "still not valid after rejected values");
    check(timebase_set_wall_time(1794052800LL), "accepts 2026-11-07 12:00:00Z");
    timebase_wall_string(buf, sizeof(buf));
    check(strcmp(buf, "2026-11-07 12:00:00Z") == 0, "string reads 2026-11-07 12:00:00Z");
    vTaskDelay(pdMS_TO_TICKS(2000));
    int64_t w = 0;
    check(timebase_wall_time(&w) && near(w, 1794052802LL, 1), "wall time advances ~2 s");
    check(near((int64_t)time(NULL), 1794052802LL, 1), "system time() follows (used for FAT timestamps)");

    timebase_session_begin();
    vTaskDelay(pdMS_TO_TICKS(100));
    int64_t s1 = timebase_session_us();
    timebase_set_wall_time(1794060000LL);
    int64_t s2 = timebase_session_us();
    check(s2 >= s1 && s2 - s1 < 10000, "re-sync leaves session time untouched");
    timebase_session_end();
}

// ---------------------------------------------------------------------------
// logger
// ---------------------------------------------------------------------------
#define CAP_MAX 100
static char s_cap[CAP_MAX][LOGGER_LINE_MAX];
static volatile int s_cap_n;

static void cap_sink(const char *line)
{
    if (line == NULL) {
        return;                                // end-of-batch call, nothing to store
    }
    if (s_cap_n < CAP_MAX) {
        strncpy(s_cap[s_cap_n], line, LOGGER_LINE_MAX - 1);
        s_cap[s_cap_n][LOGGER_LINE_MAX - 1] = '\0';
        s_cap_n++;
    }
}

static void test_ctx(char *buf, size_t len)
{
    snprintf(buf, len, "state=TEST paused=0");
}

static void logger_check(void)
{
    logger_init();

    logger_set_sink(cap_sink);
    logger_flush(1000);
    logger_set_sink(NULL);

    logger_event("buffered one");
    logger_event("buffered two %d", 2);
    check(logger_pending_count() == 2, "2 lines wait in RAM while no sink is attached");

    s_cap_n = 0;
    logger_set_sink(cap_sink);
    check(logger_flush(1000), "flush delivers the buffered lines");
    check(logger_pending_count() == 0, "nothing pending after the flush");
    check(s_cap_n == 2, "the sink received 2 lines");
    check(strstr(s_cap[0], "buffered one") != NULL, "first line is delivered first");
    check(strstr(s_cap[1], "buffered two 2") != NULL, "second line follows, with its argument");
    check(strncmp(s_cap[0], "t=", 2) == 0, "line starts with t=");
    check(timebase_wall_valid() == (strchr(s_cap[0], '[') != NULL),
          "[wall time] appears only when the wall clock is set");

    logger_set_context(test_ctx);
    s_cap_n = 0;
    logger_event("with context");
    logger_flush(1000);
    check(s_cap_n == 1 && strstr(s_cap[0], "state=TEST paused=0 with context") != NULL,
          "context text appears before the message");
    logger_set_context(NULL);

    s_cap_n = 0;
    logger_error(ERR_SD_WRITE_ERROR, "retrying");
    logger_flush(1000);
    check(s_cap_n == 1 && strstr(s_cap[0], "E207 SD write error [R] - retrying") != NULL,
          "error line has code, name, severity and detail");

    char big[300];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    s_cap_n = 0;
    logger_event("%s", big);
    logger_flush(1000);
    check(s_cap_n == 1 && strlen(s_cap[0]) < LOGGER_LINE_MAX, "a 300 character message is truncated safely");

    logger_flush(1000);
    logger_set_sink(NULL);
    logger_event("after detach");
    check(logger_pending_count() == 1, "a line logged after detaching waits in RAM");
    check(!logger_flush(50), "flush times out when lines wait and no sink is attached");

    logger_set_sink(cap_sink);
    logger_flush(1000);
    logger_set_sink(NULL);
    for (int i = 0; i < LOGGER_RING_LINES + 16; i++) {
        logger_event("overflow %d", i);
    }
    check(logger_pending_count() == LOGGER_RING_LINES, "the ring holds exactly LOGGER_RING_LINES lines");
    check(logger_dropped_count() == 16, "16 lines are counted as dropped");

    s_cap_n = 0;
    logger_set_sink(cap_sink);
    check(logger_flush(2000), "flush delivers the overflowed buffer");
    check(s_cap_n == LOGGER_RING_LINES + 1, "sink got a drop notice plus the newest lines");
    check(strstr(s_cap[0], "log lines dropped: 16") != NULL, "the drop notice comes first");
    check(strstr(s_cap[1], "overflow 16") != NULL, "oldest surviving line is overflow 16");
    check(strstr(s_cap[LOGGER_RING_LINES], "overflow 79") != NULL, "newest line is overflow 79");
    check(logger_dropped_count() == 0, "drop count is cleared after it is reported");

    logger_set_sink(NULL);
    size_t before = logger_pending_count();
    logger_boot_reason();
    check(logger_pending_count() > before, "logger_boot_reason adds a line");

    logger_set_sink(cap_sink);
    logger_flush(1000);
    logger_set_sink(NULL);
}

// ---------------------------------------------------------------------------
// board
// ---------------------------------------------------------------------------
static void board_check(void)
{
    check(board_selftest() == 0, "pin map: no duplicate pins, bad GPIOs or devkit conflicts");

    check(board_init() == ESP_OK, "I2C bus created");
    i2c_master_bus_handle_t bus = board_i2c_bus();
    check(bus != NULL, "bus handle available");
    check(board_init() == ESP_OK && board_i2c_bus() == bus, "board_init can be called twice");

    uint8_t found[16];
    size_t n = board_i2c_scan(found, sizeof(found));
    for (size_t i = 0; i < n; i++) {
        ESP_LOGI(TAG, "  I2C device at 0x%02X: %s", found[i], board_i2c_describe(found[i]));
    }
    check(n > 0, "I2C scan found at least one device");
    check(board_i2c_probe(BOARD_I2C_ADDR_OLED), "OLED answers at 0x3C");
}

// ---------------------------------------------------------------------------
// app_state (with stub hooks that count calls)
// ---------------------------------------------------------------------------
static int s_start_calls, s_stop_calls, s_export_calls, s_reclaim_calls, s_reboot_calls;
static int s_start_result;
static int s_start_delay_ms;

static int  hook_start(void)   { s_start_calls++; if (s_start_delay_ms) vTaskDelay(pdMS_TO_TICKS(s_start_delay_ms)); return s_start_result; }
static int  hook_stop(void)    { s_stop_calls++; return 0; }
static int  hook_export(void)  { s_export_calls++; return 0; }
static int  hook_reclaim(void) { s_reclaim_calls++; return 0; }
static void hook_reboot(void)  { s_reboot_calls++; }

static const app_hooks_t s_test_hooks = { hook_start, hook_stop, hook_export, hook_reclaim, hook_reboot };

static app_status_t post_and_get(app_evt_t evt, int32_t arg)
{
    app_post_event(evt, arg);
    app_flush(2000);
    app_status_t st;
    app_get_status(&st);
    return st;
}

static void app_state_check(void)
{
    app_status_t st;

    check(app_state_init(&s_test_hooks) == ESP_OK, "app_state starts");
    app_get_status(&st);
    check(st.state == APP_BOOT, "starts in BOOT");

    st = post_and_get(EVT_STOP, 0);
    check(st.state == APP_BOOT && s_stop_calls == 0, "input during BOOT does nothing yet (it is held)");
    st = post_and_get(EVT_BOOT_DONE, 0);
    check(st.state == APP_IDLE, "BOOT_DONE moves to IDLE");
    st = post_and_get(EVT_SHORT_PRESS, 0);
    check(st.state == APP_IDLE && st.paused, "privacy press in IDLE arms the pause");
    st = post_and_get(EVT_SHORT_PRESS, 0);
    check(st.state == APP_IDLE && !st.paused, "a second privacy press clears it");

    // Start, pause, resume, stop
    st = post_and_get(EVT_LONG_PRESS, 0);
    check(st.state == APP_RECORDING && s_start_calls == 1, "long press in IDLE starts recording");
    check(st.rec_start_us != 0 && st.session_count == 1 && timebase_session_active(), "session is running");
    check(!st.paused && !gate_is_paused(), "recording starts live, not paused");
    st = post_and_get(EVT_SHORT_PRESS, 0);
    check(st.state == APP_RECORDING && st.paused && gate_is_paused(), "short press pauses (gate closes)");
    st = post_and_get(EVT_SHORT_PRESS, 0);
    check(!st.paused && !gate_is_paused(), "short press resumes");
    post_and_get(EVT_PAUSE, 0);
    st = post_and_get(EVT_PAUSE, 0);
    check(st.paused, "PAUSE is idempotent");
    post_and_get(EVT_RESUME, 0);
    st = post_and_get(EVT_RESUME, 0);
    check(!st.paused, "RESUME is idempotent");
    post_and_get(EVT_PAUSE, 0);
    st = post_and_get(EVT_LONG_PRESS, 0);
    check(st.state == APP_IDLE && s_stop_calls == 1, "long press while recording stops");
    check(!st.paused && !gate_is_paused() && !timebase_session_active(), "stop clears pause and ends the session");

    // Armed pause
    st = post_and_get(EVT_PAUSE, 0);
    check(st.state == APP_IDLE && st.paused, "PAUSE in IDLE arms the pause");
    st = post_and_get(EVT_START, 0);
    check(st.state == APP_RECORDING && st.paused && gate_is_paused(), "recording starts already paused");
    st = post_and_get(EVT_STOP, 0);
    check(st.state == APP_IDLE && !st.paused, "stop clears the armed pause");

    int stops = s_stop_calls;
    st = post_and_get(EVT_STOP, 0);
    check(st.state == APP_IDLE && s_stop_calls == stops, "STOP in IDLE is ignored");

    // USB host
    st = post_and_get(EVT_USB_ATTACHED, 0);
    check(st.usb_host && s_export_calls == 1, "host attached in IDLE exports the card");
    post_and_get(EVT_USB_ATTACHED, 0);
    check(s_export_calls == 1, "a repeated attach does not export twice");
    int starts = s_start_calls;
    int64_t t0 = timebase_now_us();
    st = post_and_get(EVT_LONG_PRESS, 0);
    check(st.state == APP_IDLE && s_start_calls == starts, "start is refused while the host holds the card");
    check(st.blocked_until_us > t0, "the E508 notice is raised for the display");
    st = post_and_get(EVT_USB_EJECTED, 0);
    check(!st.usb_host && s_reclaim_calls == 1, "eject gives the card back to the firmware");
    st = post_and_get(EVT_LONG_PRESS, 0);
    check(st.state == APP_RECORDING, "recording works again after eject");
    int exports = s_export_calls;
    st = post_and_get(EVT_USB_ATTACHED, 0);
    check(st.state == APP_RECORDING && st.usb_host && s_export_calls == exports,
          "attach during recording does not export yet");
    st = post_and_get(EVT_LONG_PRESS, 0);
    check(st.state == APP_IDLE && s_export_calls == exports + 1, "the card is exported after the session stops");
    st = post_and_get(EVT_USB_DETACHED, 0);
    check(!st.usb_host && s_reclaim_calls == 2, "detach gives the card back");

    // Warnings
    post_and_get(EVT_START, 0);
    st = post_and_get(EVT_FAULT, ERR_SLOW_WRITE);
    check(st.state == APP_RECORDING && st.warning, "a warning fault shows the ! marker and keeps recording");
    post_and_get(EVT_STOP, 0);
    st = post_and_get(EVT_START, 0);
    check(st.state == APP_RECORDING && !st.warning, "a new session clears the ! marker");
    post_and_get(EVT_STOP, 0);

    // Start failures
    s_start_result = ERR_SD_NOT_READY;
    st = post_and_get(EVT_START, 0);
    check(st.state == APP_IDLE && st.warning && st.err_code == ERR_SD_NOT_READY, "1st start failure: back to IDLE with a warning");
    st = post_and_get(EVT_START, 0);
    check(st.state == APP_IDLE, "2nd start failure: back to IDLE");
    st = post_and_get(EVT_START, 0);
    check(st.state == APP_ERROR && st.err_code == ERR_SD_NOT_READY, "3rd start failure: ERROR");
    int reboots = s_reboot_calls;
    post_and_get(EVT_LONG_PRESS, 0);
    check(s_reboot_calls == reboots + 1, "long press in ERROR asks for a reboot");
    s_start_result = 0;

    // Fatal fault while recording
    app_state_test_reset();
    post_and_get(EVT_BOOT_DONE, 0);
    post_and_get(EVT_START, 0);
    stops = s_stop_calls;
    st = post_and_get(EVT_FAULT, ERR_CARD_REMOVED);
    check(st.state == APP_ERROR && st.err_code == ERR_CARD_REMOVED && s_stop_calls == stops + 1,
          "a fatal fault while recording stops the session and enters ERROR");

    // A full queue never loses a STOP
    app_state_test_reset();
    post_and_get(EVT_BOOT_DONE, 0);
    s_start_delay_ms = 300;
    app_post_event(EVT_START, 0);
    vTaskDelay(pdMS_TO_TICKS(50));
    for (int i = 0; i < 30; i++) {
        app_post_event(EVT_SHORT_PRESS, 0);
    }
    stops = s_stop_calls;
    check(app_post_event(EVT_STOP, 0) == ESP_OK, "STOP is accepted even when the queue is full");
    app_flush(3000);
    app_get_status(&st);
    s_start_delay_ms = 0;
    check(st.state == APP_IDLE && s_stop_calls == stops + 1, "the STOP was processed, never dropped");

    // Presses during BOOT are held and applied once boot is done
    app_state_test_reset();
    int starts_before = s_start_calls;
    st = post_and_get(EVT_LONG_PRESS, 0);
    check(st.state == APP_BOOT && s_start_calls == starts_before, "a long press during BOOT waits");
    st = post_and_get(EVT_BOOT_DONE, 0);
    check(st.state == APP_RECORDING && s_start_calls == starts_before + 1,
          "the held long press starts recording after BOOT_DONE");
    post_and_get(EVT_STOP, 0);
}

// ---------------------------------------------------------------------------
// session
// ---------------------------------------------------------------------------
static char s_order[32];
static size_t s_order_n;
static int s_res_b;
static int s_stop_res_c;
static int s_card_calls;

static void note(char c)
{
    if (s_order_n < sizeof(s_order) - 1) {
        s_order[s_order_n++] = c;
        s_order[s_order_n] = '\0';
    }
}
static void order_clear(void) { s_order_n = 0; s_order[0] = '\0'; }

static int a_start(void) { note('a'); return 0; }
static int a_stop(void)  { note('A'); return 0; }
static int b_start(void) { note('b'); return s_res_b; }
static int b_stop(void)  { note('B'); return 0; }
static int c_start(void) { note('c'); return 0; }
static int c_stop(void)  { note('C'); return s_stop_res_c; }
static int noop(void)    { return 0; }
static int card_stub(void) { s_card_calls++; return 0; }

static void session_check(void)
{
    const session_stage_t a = { "a", a_start, a_stop };
    const session_stage_t b = { "b", b_start, b_stop };
    const session_stage_t c = { "c", c_start, c_stop };

    session_test_reset();
    check(session_register_stage(&a) == ESP_OK && session_register_stage(&b) == ESP_OK &&
          session_register_stage(&c) == ESP_OK, "3 stages register");
    const app_hooks_t *h = session_hooks();
    check(h != NULL && h->start != NULL && h->stop != NULL, "session provides start and stop hooks");
    check(!session_active(), "no session at start");

    order_clear();
    check(h->start() == 0 && session_active(), "start succeeds when every stage is ok");
    check(strcmp(s_order, "abc") == 0, "stages start in registration order");
    order_clear();
    check(h->stop() == 0 && !session_active(), "stop succeeds");
    check(strcmp(s_order, "CBA") == 0, "stages stop in reverse order");

    s_res_b = ERR_SD_NOT_READY;
    order_clear();
    check(h->start() == ERR_SD_NOT_READY && !session_active(), "a failing stage fails the start with its code");
    check(strcmp(s_order, "abA") == 0, "started stages are stopped; the failing and later ones are not touched");
    s_res_b = 0;

    h->start();
    s_stop_res_c = ERR_FINALIZE_FAILED;
    order_clear();
    check(h->stop() == ERR_FINALIZE_FAILED, "stop returns the first stage error");
    check(strcmp(s_order, "CBA") == 0 && !session_active(), "every stage still stops after an error");
    s_stop_res_c = 0;

    h->start();
    order_clear();
    check(h->start() == ERR_INVALID_TRANSITION && s_order[0] == '\0', "a second start is refused without touching the stages");
    h->stop();
    order_clear();
    check(h->stop() == 0 && s_order[0] == '\0', "stop with no session does nothing");

    session_test_reset();
    const session_stage_t n = { "noop", noop, noop };
    int accepted = 0;
    for (int i = 0; i < SESSION_MAX_STAGES; i++) {
        if (session_register_stage(&n) == ESP_OK) {
            accepted++;
        }
    }
    check(accepted == SESSION_MAX_STAGES, "the maximum number of stages can be registered");
    check(session_register_stage(&n) == ESP_ERR_NO_MEM, "one more stage is refused");

    check(h->card_export() == 0 && h->card_reclaim() == 0, "card hooks succeed when none are registered");
    check(session_register_card_ops(card_stub, card_stub) == ESP_OK, "card ops register");
    h->card_export();
    h->card_reclaim();
    check(s_card_calls == 2, "card hooks call the registered functions");

    session_test_reset();
}

// ---------------------------------------------------------------------------
// storage (needs the SD card)
// ---------------------------------------------------------------------------
static bool file_has_text(const char *path, const char *needle)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        return false;
    }
    char line[256];
    bool found = false;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, needle)) {
            found = true;
            break;
        }
    }
    fclose(f);
    return found;
}

static void storage_check(void)
{
    char path[96];
    const char *mp = storage_mount_point();

    check(storage_init() == ESP_OK, "storage starts");
    check(storage_owner() == CARD_FIRMWARE, "card mounted (is the SD card inserted?)");
    if (storage_owner() != CARD_FIRMWARE) {
        ESP_LOGE(TAG, "storage: mount failed with E%d, skipping the rest", storage_last_error());
        return;
    }

    uint64_t total = 0, freeb = 0;
    check(storage_space(&total, &freeb) == ESP_OK && total > (1ULL << 30) && freeb <= total,
          "space query works");
    ESP_LOGI(TAG, "card: %llu MB total, %llu MB free",
             (unsigned long long)(total >> 20), (unsigned long long)(freeb >> 20));

    snprintf(path, sizeof(path), "%s/storage_selftest.tmp", mp);
    static uint8_t buf[4096];
    bool io_ok = false;
    FILE *f = fopen(path, "wb");
    if (f) {
        io_ok = true;
        for (int blk = 0; blk < 16 && io_ok; blk++) {
            for (int i = 0; i < (int)sizeof(buf); i++) {
                buf[i] = (uint8_t)(blk * 31 + i);
            }
            io_ok = fwrite(buf, 1, sizeof(buf), f) == sizeof(buf);
        }
        fclose(f);
    }
    if (io_ok) {
        io_ok = false;
        f = fopen(path, "rb");
        if (f) {
            io_ok = true;
            for (int blk = 0; blk < 16 && io_ok; blk++) {
                io_ok = fread(buf, 1, sizeof(buf), f) == sizeof(buf);
                for (int i = 0; i < (int)sizeof(buf) && io_ok; i++) {
                    io_ok = buf[i] == (uint8_t)(blk * 31 + i);
                }
            }
            fclose(f);
        }
    }
    unlink(path);
    check(io_ok, "write and read back a 64 KB file with a long name (needs long filename support)");

    uint32_t next = storage_next_session_id();
    check(next >= 1, "next session number found");
    snprintf(path, sizeof(path), "%s/%06u_TEST.TMP", mp, (unsigned)(next + 5));
    f = fopen(path, "wb");
    if (f) {
        fclose(f);
    }
    check(storage_next_session_id() == next + 6, "the scan sees the highest existing number");
    unlink(path);
    check(storage_next_session_id() == next, "the scan follows a deleted file");

    logger_event("storage selftest marker 12345");
    check(logger_flush(2000), "log lines reach the sink");
    check(storage_log_sync() == ESP_OK, "the log file syncs on demand");
    snprintf(path, sizeof(path), "%s/rec_event.txt", mp);
    check(file_has_text(path, "storage selftest marker 12345"), "the line is in rec_event.txt");

    const app_hooks_t *h = session_hooks();
    storage_note_file_open();
    check(h->card_export() != 0 && storage_owner() == CARD_FIRMWARE, "export is refused while a file is open");
    storage_note_file_close();

    int64_t t0 = timebase_now_us();
    check(h->card_export() == 0 && storage_owner() == CARD_USB_HOST, "export unmounts the card");
    logger_event("storage selftest while exported");
    check(logger_pending_count() > 0, "log lines wait in RAM while the host owns the card");
    check(h->start() == ERR_SD_NOT_READY && !session_active(), "a session cannot start while the host owns the card");
    check(storage_mount_fs() == ESP_ERR_INVALID_STATE, "mounting is refused while the host owns the card");
    check(h->card_reclaim() == 0 && storage_owner() == CARD_FIRMWARE, "reclaim mounts the card again");
    ESP_LOGI(TAG, "export and reclaim took %d ms", (int)((timebase_now_us() - t0) / 1000));
    check(logger_flush(2000), "buffered log lines are delivered after reclaim");
    storage_log_sync();
    check(file_has_text(path, "storage selftest while exported"), "the line logged while exported is in rec_event.txt");

    check(h->start() == 0 && session_active(), "a session starts once the card is back");
    check(storage_session_id() >= 1, "the session has a number");
    ESP_LOGI(TAG, "session number %06u", (unsigned)storage_session_id());
    check(h->stop() == 0 && !session_active(), "and stops");
}

// ---------------------------------------------------------------------------
// media_buffer
// ---------------------------------------------------------------------------
static void buffer_check(void)
{
    media_buffer_config_t cfg = {
        .bytes = { [STREAM_MIC] = 32768, [STREAM_CONTACT] = 32768, [STREAM_VIDEO] = 65536 },
    };
    check(media_buffer_init(&cfg) == ESP_OK, "buffers allocate (small test sizes)");
    check(media_buffer_init(&cfg) == ESP_ERR_INVALID_STATE, "a second init is refused");

    uint8_t data[1024];
    for (int i = 0; i < (int)sizeof(data); i++) {
        data[i] = (uint8_t)i;
    }
    media_chunk_t c;
    media_buffer_stats_t st;

    // Round trip
    check(media_buffer_push(STREAM_MIC, 1234, MB_FLAG_BLANKED, data, sizeof(data)) == ESP_OK, "a chunk is accepted");
    bool popped = media_buffer_pop(STREAM_MIC, &c, 0);
    check(popped && c.stream == STREAM_MIC && c.t_us == 1234 && c.flags == MB_FLAG_BLANKED &&
          c.len == sizeof(data) && memcmp(c.data, data, sizeof(data)) == 0,
          "stamp, flags and data come back unchanged");
    if (popped) {
        media_buffer_release(STREAM_MIC, &c);
    }
    check(!media_buffer_pop(STREAM_MIC, &c, 0), "an empty buffer pops nothing");

    // Order
    for (int i = 0; i < 5; i++) {
        media_buffer_push(STREAM_CONTACT, i, 0, data, 100);
    }
    bool in_order = true;
    for (int i = 0; i < 5; i++) {
        if (media_buffer_pop(STREAM_CONTACT, &c, 0)) {
            if (c.t_us != i) {
                in_order = false;
            }
            media_buffer_release(STREAM_CONTACT, &c);
        } else {
            in_order = false;
        }
    }
    check(in_order, "chunks come out in the order they went in");

    // A chunk that can never fit
    uint8_t *big = heap_caps_calloc(1, 40000, MALLOC_CAP_SPIRAM);
    check(big != NULL && media_buffer_push(STREAM_MIC, 0, 0, big, 40000) == ESP_ERR_INVALID_SIZE,
          "a chunk larger than the buffer is refused");
    heap_caps_free(big);

    // Audio overflow: refused, counted, and the gap is reported on the next chunk
    media_buffer_reset();
    int accepted = 0, refused = 0;
    for (int i = 0; i < 100; i++) {
        if (media_buffer_push(STREAM_MIC, i, 0, data, sizeof(data)) == ESP_OK) {
            accepted++;
        } else {
            refused++;
        }
    }
    check(accepted > 10 && refused > 0, "a full audio buffer refuses new chunks");
    media_buffer_get_stats(STREAM_MIC, &st);
    check(st.dropped_chunks == (uint32_t)refused && st.dropped_bytes == (uint64_t)refused * sizeof(data),
          "the drops are counted");
    check(st.used_peak > 20000 && st.used_peak <= st.capacity, "peak usage is recorded");
    while (media_buffer_pop(STREAM_MIC, &c, 0)) {
        media_buffer_release(STREAM_MIC, &c);
    }
    check(media_buffer_push(STREAM_MIC, 999, 0, data, sizeof(data)) == ESP_OK, "pushing works again after draining");
    popped = media_buffer_pop(STREAM_MIC, &c, 0);
    check(popped && (c.flags & MB_FLAG_DISCONTINUITY) && c.lost_bytes == (uint32_t)refused * sizeof(data),
          "the next chunk reports how much was lost");
    if (popped) {
        media_buffer_release(STREAM_MIC, &c);
    }

    // Video overflow: frames are skipped until the next keyframe
    media_buffer_reset();
    int vrefused = 0;
    for (int i = 0; i < 100; i++) {
        if (media_buffer_push(STREAM_VIDEO, i, (i == 0) ? MB_FLAG_KEYFRAME : 0, data, sizeof(data)) != ESP_OK) {
            vrefused++;
        }
    }
    check(vrefused > 0, "a full video buffer refuses frames");
    check(media_buffer_push(STREAM_VIDEO, 1000, 0, data, 100) == ESP_ERR_INVALID_STATE,
          "after a loss, frames are skipped until a keyframe");
    while (media_buffer_pop(STREAM_VIDEO, &c, 0)) {
        media_buffer_release(STREAM_VIDEO, &c);
    }
    check(media_buffer_push(STREAM_VIDEO, 1001, 0, data, 100) == ESP_ERR_INVALID_STATE,
          "still skipped after draining, until a keyframe arrives");
    check(media_buffer_push(STREAM_VIDEO, 1002, MB_FLAG_KEYFRAME, data, 100) == ESP_OK, "a keyframe restarts the stream");
    check(media_buffer_push(STREAM_VIDEO, 1003, 0, data, 100) == ESP_OK, "and the frames after it are accepted");
    media_buffer_get_stats(STREAM_VIDEO, &st);
    check(st.resync_skipped >= 2, "skipped frames are counted separately");

    // Reset and shut down
    media_buffer_reset();
    media_buffer_get_stats(STREAM_MIC, &st);
    check(st.pushed == 0 && st.dropped_chunks == 0 && st.used_now == 0, "reset empties the buffer and clears the counters");
    media_buffer_deinit();
    check(media_buffer_push(STREAM_MIC, 0, 0, data, 100) == ESP_ERR_INVALID_STATE, "pushing after deinit is refused");
}

// ---------------------------------------------------------------------------
// writer: synthetic capture through the real buffers, writer and SD card
// ---------------------------------------------------------------------------
// A recognisable byte pattern: every byte can be recomputed from its stream and position.
static uint8_t pat(int stream, uint64_t off)
{
    return (uint8_t)(off * 131u + (uint64_t)stream * 17u + 7u);
}

static void fill(uint8_t *buf, size_t len, int stream, uint64_t off)
{
    for (size_t i = 0; i < len; i++) {
        buf[i] = pat(stream, off + i);
    }
}

typedef struct {
    uint64_t mic_off, ct_off;            // position in each audio stream (advances even if a chunk is lost)
    uint64_t mic_ok, ct_ok;              // audio bytes the buffers accepted
    uint64_t vid_ok;                     // video bytes the buffer accepted
    uint32_t vid_tried, vid_accepted;    // video frames offered and accepted
} produced_t;

// Pushes what the real capture tasks will push: every 10 ms a mic chunk (480 stereo 32-bit frames)
// and a contact chunk (480 mono 16-bit samples), and about 33 video frames a second (a 120 KB
// keyframe every 30 frames, 30 KB frames between), roughly 9 Mbps.
static void produce(int ms_total, produced_t *p, int stall_at_ms, uint32_t stall_ms)
{
    const size_t MIC = 3840, CT = 960, VP = 30000, VK = 120000;
    uint8_t *mic = heap_caps_malloc(MIC, MALLOC_CAP_SPIRAM);
    uint8_t *ct  = heap_caps_malloc(CT, MALLOC_CAP_SPIRAM);
    uint8_t *vid = heap_caps_malloc(VK, MALLOC_CAP_SPIRAM);
    if (!mic || !ct || !vid) {
        ESP_LOGE(TAG, "could not allocate the test buffers");
        s_fails++;
        heap_caps_free(mic);
        heap_caps_free(ct);
        heap_caps_free(vid);
        return;
    }

    for (int t = 0; t < ms_total / 10; t++) {
        if (stall_ms > 0 && t * 10 == stall_at_ms) {
            writer_test_stall(stall_ms);
        }
        int64_t now = timebase_now_us();

        fill(mic, MIC, STREAM_MIC, p->mic_off);
        if (media_buffer_push(STREAM_MIC, now, 0, mic, MIC) == ESP_OK) {
            p->mic_ok += MIC;
        }
        p->mic_off += MIC;

        fill(ct, CT, STREAM_CONTACT, p->ct_off);
        if (media_buffer_push(STREAM_CONTACT, now, 0, ct, CT) == ESP_OK) {
            p->ct_ok += CT;
        }
        p->ct_off += CT;

        if (t % 3 == 0) {
            bool key = (p->vid_tried % 30) == 0;
            size_t len = key ? VK : VP;
            fill(vid, len, STREAM_VIDEO, p->vid_ok);       // the pattern follows the bytes the file will hold
            if (media_buffer_push(STREAM_VIDEO, now, key ? MB_FLAG_KEYFRAME : 0, vid, len) == ESP_OK) {
                p->vid_ok += len;
                p->vid_accepted++;
            }
            p->vid_tried++;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    heap_caps_free(mic);
    heap_caps_free(ct);
    heap_caps_free(vid);
}

static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static bool wav_header_ok(const char *path, uint32_t rate, uint16_t ch, uint16_t bits, uint64_t data_bytes)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    uint8_t h[44];
    bool ok = fread(h, 1, sizeof(h), f) == sizeof(h);
    fclose(f);
    return ok && memcmp(h, "RIFF", 4) == 0 && memcmp(h + 8, "WAVEfmt ", 8) == 0 &&
           memcmp(h + 36, "data", 4) == 0 && rd16(h + 22) == ch && rd32(h + 24) == rate &&
           rd16(h + 34) == bits && rd32(h + 40) == (uint32_t)data_bytes &&
           rd32(h + 4) == (uint32_t)(36 + data_bytes);
}

// The file must hold exactly expect_bytes after the header, and every byte must match the pattern.
static bool verify_stream(const char *path, size_t header, uint64_t expect_bytes, int stream)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    fseek(f, 0, SEEK_END);
    bool ok = (uint64_t)ftell(f) == header + expect_bytes;
    fseek(f, (long)header, SEEK_SET);

    static uint8_t vbuf[4096];
    uint64_t off = 0;
    while (ok && off < expect_bytes) {
        size_t want = (expect_bytes - off < sizeof(vbuf)) ? (size_t)(expect_bytes - off) : sizeof(vbuf);
        if (fread(vbuf, 1, want, f) != want) {
            ok = false;
            break;
        }
        for (size_t i = 0; i < want; i++) {
            if (vbuf[i] != pat(stream, off + i)) {
                ok = false;
                break;
            }
        }
        off += want;
    }
    fclose(f);
    return ok;
}

static int count_lines_starting(const char *path, const char *prefix)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        return -1;
    }
    char line[160];
    int n = 0;
    size_t plen = strlen(prefix);
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, prefix, plen) == 0) {
            n++;
        }
    }
    fclose(f);
    return n;
}

static void run_session(const char *label, int ms, int stall_at_ms, uint32_t stall_ms, bool expect_video_loss)
{
    const app_hooks_t *h = session_hooks();
    produced_t p;
    memset(&p, 0, sizeof(p));

    ESP_LOGI(TAG, "---- writer test: %s ----", label);
    timebase_session_begin();
    check(h->start() == 0 && session_active(), "session starts (storage and writer stages)");
    uint32_t id = storage_session_id();

    produce(ms, &p, stall_at_ms, stall_ms);

    int64_t t0 = timebase_now_us();
    check(h->stop() == 0 && !session_active(), "session stops cleanly");
    ESP_LOGI(TAG, "draining and closing took %d ms", (int)((timebase_now_us() - t0) / 1000));
    timebase_session_end();

    writer_stats_t ws;
    media_buffer_stats_t bm, bc, bv;
    writer_get_stats(&ws);
    media_buffer_get_stats(STREAM_MIC, &bm);
    media_buffer_get_stats(STREAM_CONTACT, &bc);
    media_buffer_get_stats(STREAM_VIDEO, &bv);
    ESP_LOGI(TAG, "buffer peaks: mic %u of %u KB, contact %u of %u KB, video %u of %u KB; slowest write %d ms, writes over 100 ms: %u",
             (unsigned)(bm.used_peak >> 10), (unsigned)(bm.capacity >> 10),
             (unsigned)(bc.used_peak >> 10), (unsigned)(bc.capacity >> 10),
             (unsigned)(bv.used_peak >> 10), (unsigned)(bv.capacity >> 10),
             (int)ws.max_write_ms, (unsigned)ws.slow_writes);
    ESP_LOGI(TAG, "video: %u frames offered, %u accepted, %u dropped, %u skipped for a keyframe",
             (unsigned)p.vid_tried, (unsigned)p.vid_accepted, (unsigned)bv.dropped_chunks, (unsigned)bv.resync_skipped);

    check(bm.dropped_chunks == 0 && bc.dropped_chunks == 0, "no audio was lost");
    check(ws.write_failures == 0, "no write failed");
    check(ws.bytes[STREAM_MIC] == p.mic_ok && ws.bytes[STREAM_CONTACT] == p.ct_ok,
          "the writer wrote every accepted audio byte");

    char path[96];
    storage_session_path(id, "MIC.WAV", path, sizeof(path));
    check(wav_header_ok(path, 48000, 2, 32, p.mic_ok) && verify_stream(path, 44, p.mic_ok, STREAM_MIC),
          "MIC.WAV: correct header, every byte matches");
    unlink(path);

    storage_session_path(id, "CT.WAV", path, sizeof(path));
    check(wav_header_ok(path, 48000, 1, 16, p.ct_ok) && verify_stream(path, 44, p.ct_ok, STREAM_CONTACT),
          "CT.WAV: correct header, every byte matches");
    unlink(path);

    if (!expect_video_loss) {
        check(bv.dropped_chunks == 0, "no video was lost");
    } else {
        check(bv.dropped_chunks > 0, "video was dropped while the card stalled");
        check(bm.dropped_chunks == 0 && bc.dropped_chunks == 0, "audio survived the stall (video is dropped first)");
    }
    check(ws.bytes[STREAM_VIDEO] == p.vid_ok, "the writer wrote every accepted video byte");
    storage_session_path(id, "VID.264", path, sizeof(path));
    check(verify_stream(path, 0, p.vid_ok, STREAM_VIDEO), "VID.264: size and every byte match what was accepted");
    unlink(path);

    storage_session_path(id, "TIME.TXT", path, sizeof(path));
    check(count_lines_starting(path, "V ") == (int)ws.chunks[STREAM_VIDEO], "TIME.TXT has one V line per video frame written");
    check(count_lines_starting(path, "A M") >= 1 && count_lines_starting(path, "A C") >= 1, "TIME.TXT has audio anchors");
    unlink(path);
}

static void writer_check(void)
{
    if (storage_owner() != CARD_FIRMWARE) {
        ESP_LOGE(TAG, "the writer checks need the SD card, skipping");
        s_fails++;
        return;
    }
    check(writer_init(NULL) == ESP_OK, "writer starts (buffers, task and session stage)");
    run_session("8 s of steady recording", 8000, 0, 0, false);
#if CONFIG_EOC_SELFTEST_STRESS
    run_session("an 800 ms SD stall", 3000, 1000, 800, false);
    run_session("a 7 s SD stall (video must drop, audio must not)", 11000, 1000, 7000, true);
#endif
}

// ---------------------------------------------------------------------------
// video_capture: the real camera and encoder through the real buffers, writer and SD card
// ---------------------------------------------------------------------------
#define VIDEO_TEST_FPS 45                       // the sensor mode set in menuconfig (OV5647 1080p45)

static int nal_at(const uint8_t *d, size_t len, int type)
{
    for (size_t i = 0; i + 4 < len; i++) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            if ((d[i + 3] & 0x1F) == type) {
                return (int)((i > 0 && d[i - 1] == 0) ? i - 1 : i);
            }
            i += 2;
        }
    }
    return -1;
}

// A decodable raw H.264 file starts with a start code and an SPS, followed by an IDR slice.
static bool vid_starts_decodable(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    static uint8_t h[1024];
    size_t n = fread(h, 1, sizeof(h), f);
    fclose(f);
    int sps = nal_at(h, n, 7);
    int idr = nal_at(h, n, 5);
    return n >= 4 && sps == 0 && idr > sps;
}

static long file_size(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return -1;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fclose(f);
    return n;
}

typedef struct {
    int       n;
    long long first_us, last_us, max_gap_us;
} vtimes_t;

// Reads the V lines of TIME.TXT: "V frame time offset keyframe".
static bool read_video_times(const char *path, vtimes_t *vt)
{
    memset(vt, 0, sizeof(*vt));
    FILE *f = fopen(path, "r");
    if (!f) {
        return false;
    }
    char line[160];
    long long prev = 0;
    while (fgets(line, sizeof(line), f)) {
        // Parsed by hand: the C library's scanf may be built without long long (%lld) support
        if (strncmp(line, "V ", 2) != 0) {
            continue;
        }
        char *p = line + 2, *end;
        strtoul(p, &end, 10);                        // frame number
        if (end == p) {
            continue;
        }
        p = end;
        long long ts = strtoll(p, &end, 10);         // session time
        if (end == p) {
            continue;
        }
        if (vt->n == 0) {
            vt->first_us = ts;
        } else if (ts - prev > vt->max_gap_us) {
            vt->max_gap_us = ts - prev;
        }
        prev = ts;
        vt->n++;
    }
    vt->last_us = prev;
    fclose(f);
    return vt->n > 0;
}

// The real pause gate in app_state (IDLE accepts PAUSE and RESUME and arms the flag).
static void set_gate(bool paused)
{
    app_post_event(paused ? EVT_PAUSE : EVT_RESUME, 0);
    app_flush(1000);
}

typedef struct {
    uint32_t       id;
    writer_stats_t ws;
    video_stats_t  vs;
} vrun_t;

// One session through the session hooks: phase i lasts ms[i] with the gate set to paused[i].
static bool video_run(vrun_t *r, const bool *paused, const int *ms, int phases)
{
    const app_hooks_t *h = session_hooks();
    memset(r, 0, sizeof(*r));

    set_gate(paused[0]);
    timebase_session_begin();
    if (h->start() != 0) {
        timebase_session_end();
        set_gate(false);
        return false;
    }
    r->id = storage_session_id();
    for (int i = 0; i < phases; i++) {
        if (i > 0) {
            set_gate(paused[i]);
        }
        vTaskDelay(pdMS_TO_TICKS(ms[i]));
    }
    int stop = h->stop();
    timebase_session_end();
    set_gate(false);

    writer_get_stats(&r->ws);
    video_get_stats(&r->vs);
    ESP_LOGI(TAG, "session %06u: %u frames (%u live, %u blanked, %u keyframes), %u refused, %u skipped for a keyframe, %u dropped while paused",
             (unsigned)r->id, (unsigned)r->vs.pushed, (unsigned)r->vs.live_frames, (unsigned)r->vs.blanked_frames,
             (unsigned)r->vs.keyframes, (unsigned)r->vs.refused, (unsigned)r->vs.skipped_for_key,
             (unsigned)r->vs.blank_dropped);
    return stop == 0;
}

static void delete_session(uint32_t id, bool keep_video)
{
    static const char *const all[] = { "MIC.WAV", "CT.WAV", "VID.264", "TIME.TXT" };
    char path[96];
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        bool is_video = (strcmp(all[i], "VID.264") == 0 || strcmp(all[i], "TIME.TXT") == 0);
        if (keep_video && is_video) {
            continue;
        }
        storage_session_path(id, all[i], path, sizeof(path));
        unlink(path);
    }
}

static void video_check(void)
{
    const video_config_t def = VIDEO_CONFIG_DEFAULT();
    char path[96];
    video_stats_t vs;

    int64_t t0 = timebase_now_us();
    check(video_init(board_i2c_bus(), NULL) == ESP_OK, "camera and H.264 encoder start (is the OV5647 connected?)");
    if (!video_available()) {
        ESP_LOGE(TAG, "video: no camera (E%d), skipping the rest", video_last_error());
        return;
    }
    check(video_wait_ready(15000), "the camera warms up");
    ESP_LOGI(TAG, "warm-up took %d ms", (int)((timebase_now_us() - t0) / 1000));

    video_get_stats(&vs);
    ESP_LOGI(TAG, "camera %ux%u, slowest encode so far %d ms", (unsigned)vs.width, (unsigned)vs.height,
             (int)vs.max_encode_ms);
    check(vs.width > 0 && vs.height > 0, "the camera reports its frame size");
    check(vs.has_headers, "SPS/PPS seen and cached");

    uint32_t c0 = vs.frames_captured, e0 = vs.encode_errors, g0 = vs.seq_gaps;
    vTaskDelay(pdMS_TO_TICKS(2000));
    video_get_stats(&vs);
    int fps10 = (int)(vs.frames_captured - c0) * 10 / 2;
    ESP_LOGI(TAG, "idle: %d.%d fps, %u camera frames skipped", fps10 / 10, fps10 % 10, (unsigned)(vs.seq_gaps - g0));
    check(near(fps10, VIDEO_TEST_FPS * 10, 50), "the camera delivers the expected frame rate (within 5 fps)");
    check(vs.encode_errors == e0, "no encoder errors while idle");

    if (storage_owner() != CARD_FIRMWARE) {
        ESP_LOGE(TAG, "the rest of the video checks need the SD card, skipping");
        s_fails++;
        return;
    }

    // The real pause gate lives in app_state; put it in IDLE so PAUSE and RESUME just arm it
    app_state_test_reset();
    app_post_event(EVT_BOOT_DONE, 0);
    app_flush(2000);

    // 1. Live recording
    ESP_LOGI(TAG, "---- video test: 3 s live ----");
    vrun_t r;
    const bool live_p[] = { false };
    const int  live_ms[] = { 3000 };
    check(video_run(&r, live_p, live_ms, 1), "live session starts and stops");
    int min_frames = r.vs.force_key_ok ? 3 * VIDEO_TEST_FPS - 10 : 3 * VIDEO_TEST_FPS - def.gop - 10;
    if (!r.vs.force_key_ok) {
        ESP_LOGW(TAG, "the encoder cannot force keyframes: a recording starts at the next regular keyframe");
    }
    check((int)r.vs.pushed >= min_frames, "about 3 s of frames were recorded");
    check(r.vs.refused == 0, "the video buffer refused nothing");
    check(r.vs.blanked_frames == 0, "no frame was blanked");
    check(r.ws.chunks[STREAM_VIDEO] == r.vs.pushed && r.ws.bytes[STREAM_VIDEO] == r.vs.live_bytes,
          "the writer wrote every frame the camera pushed");
    if (r.vs.live_frames > 0) {
        ESP_LOGI(TAG, "average live frame %u bytes (%u kbps)", (unsigned)(r.vs.live_bytes / r.vs.live_frames),
                 (unsigned)(r.vs.live_bytes / r.vs.live_frames * 8 * VIDEO_TEST_FPS / 1000));
    }

    storage_session_path(r.id, "VID.264", path, sizeof(path));
    check(vid_starts_decodable(path), "VID.264 starts with SPS/PPS and a keyframe");
    check(file_size(path) == (long)r.ws.bytes[STREAM_VIDEO], "VID.264 holds every byte written");

    storage_session_path(r.id, "TIME.TXT", path, sizeof(path));
    vtimes_t vt;
    check(read_video_times(path, &vt) && vt.n == (int)r.vs.pushed, "TIME.TXT has one V line per frame");
    if (vt.n > 1) {
        long long avg = (vt.last_us - vt.first_us) / (vt.n - 1);
        ESP_LOGI(TAG, "first frame at %lld ms, average interval %lld us, longest gap %lld ms",
                 vt.first_us / 1000, avg, vt.max_gap_us / 1000);
        check(near(avg, 1000000 / VIDEO_TEST_FPS, 1000000 / VIDEO_TEST_FPS * 15 / 100),
              "frame timestamps step by one frame interval");
        check(vt.max_gap_us < 3 * 1000000 / VIDEO_TEST_FPS, "no gap longer than 3 frames");
        check(vt.first_us < (r.vs.force_key_ok ? 300000 : 1300000), "the first frame comes soon after the start");
    }
    delete_session(r.id, false);

    // 2. Pause in the middle: live, paused, live
    ESP_LOGI(TAG, "---- video test: 2 s live, 2 s paused, 2 s live (point the camera at something bright) ----");
    const bool pause_p[] = { false, true, false };
    const int  pause_ms[] = { 2000, 2000, 2000 };
    check(video_run(&r, pause_p, pause_ms, 3), "session with a pause in the middle starts and stops");
    check((int)r.vs.blanked_frames >= VIDEO_TEST_FPS && (int)r.vs.live_frames >= 2 * VIDEO_TEST_FPS,
          "frames were recorded live and paused");
    check(r.vs.refused == 0 && r.vs.blank_dropped == 0, "no frame was lost around the pause");
    uint32_t avg_live = r.vs.live_frames ? (uint32_t)(r.vs.live_bytes / r.vs.live_frames) : 0;
    uint32_t avg_blank = r.vs.blanked_frames ? (uint32_t)(r.vs.blanked_bytes / r.vs.blanked_frames) : 0;
    ESP_LOGI(TAG, "average frame: live %u bytes, blanked %u bytes", (unsigned)avg_live, (unsigned)avg_blank);
    check(avg_blank * 4 < avg_live, "blanked frames are a fraction of the size of live ones (black, not live)");
    storage_session_path(r.id, "TIME.TXT", path, sizeof(path));
    check(count_lines_starting(path, "B V ") == 2, "TIME.TXT marks where the pause starts and ends");
    storage_session_path(r.id, "VID.264", path, sizeof(path));
    check(vid_starts_decodable(path), "VID.264 starts with SPS/PPS and a keyframe");
    delete_session(r.id, true);
    ESP_LOGI(TAG, "kept %06u_VID.264 and %06u_TIME.TXT on the card: the middle 2 s must be uniformly black "
                  "(ffmpeg -framerate %d -i %06u_VID.264 -c copy pause.mp4, or tools/verify_privacy.py)",
             (unsigned)r.id, (unsigned)r.id, VIDEO_TEST_FPS, (unsigned)r.id);

    // 3. Fail closed: without a black frame, paused video is dropped, never encoded live
    ESP_LOGI(TAG, "---- video test: paused with no black frame ----");
    video_test_break_blank(true);
    const bool fc_p[] = { true };
    const int  fc_ms[] = { 1500 };
    check(video_run(&r, fc_p, fc_ms, 1), "session with a broken black frame starts and stops");
    video_test_break_blank(false);
    check(r.vs.pushed == 0 && r.vs.blank_dropped > 0, "paused frames were dropped, not sent live");
    check(r.ws.chunks[STREAM_VIDEO] == 0, "nothing reached the writer");
    storage_session_path(r.id, "VID.264", path, sizeof(path));
    check(file_size(path) < 0, "no video file was created");
    delete_session(r.id, false);

    video_get_stats(&vs);
    ESP_LOGI(TAG, "video totals: %u captured, %u encoded, %u encode errors, %u camera frames skipped, slowest encode %d ms",
             (unsigned)vs.frames_captured, (unsigned)vs.frames_encoded, (unsigned)vs.encode_errors,
             (unsigned)vs.seq_gaps, (int)vs.max_encode_ms);
}

// ---------------------------------------------------------------------------
// Demo: the real boot screens, driven by the button
// ---------------------------------------------------------------------------
static void demo_boot(void)
{
    app_state_test_reset();
    if (display_init(board_i2c_bus()) != ESP_OK) {
        logger_error(ERR_OLED_INIT_FAILED, NULL);
    }
    
    if (input_init(BOARD_REC_BUTTON_GPIO, BOARD_PRIVACY_BUTTON_GPIO) != ESP_OK) {
        logger_error(ERR_SELF_TEST_FAILED, "button init failed");
    }
    ESP_LOGI(TAG, "demo: WARMING UP for 3 s (presses are held), then READY");
    vTaskDelay(pdMS_TO_TICKS(3000));
    app_post_event(EVT_BOOT_DONE, 0);
}

void selftest_main(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);

    logger_init();
    logger_event("EoC Recorder self-test starting");
    logger_boot_reason();
    ESP_LOGI(TAG, "ESP-IDF %s, chip revision %d.%d, PSRAM %u KB", esp_get_idf_version(),
             chip.revision / 100, chip.revision % 100,
             (unsigned)(heap_caps_get_total_size(MALLOC_CAP_SPIRAM) / 1024));

    errors_check();
    timebase_check();
    logger_check();
    board_check();
    app_state_check();
    session_check();
    storage_check();
    buffer_check();
    writer_check();
    video_check();                              // after the writer tests, which push synthetic video

    if (s_fails == 0) {
        ESP_LOGI(TAG, "ALL CHECKS PASSED");
    } else {
        ESP_LOGE(TAG, "%d CHECK(S) FAILED", s_fails);
    }

    demo_boot();

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        char buf[32];
        timebase_wall_string(buf, sizeof(buf));
        ESP_LOGI(TAG, "alive, uptime %lld s, wall %s, free PSRAM %u KB",
                 (long long)(timebase_now_us() / 1000000LL), buf,
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    }
}