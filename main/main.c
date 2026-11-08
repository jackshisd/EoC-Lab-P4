// EoC Recorder: project shell.
// Components are added one at a time under components/ (see components/README.md).
// Currently wired in: errors, timebase, logger.

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "app_config.h"

#include "errors.h"
#include "timebase.h"
#include "logger.h"
#include "board.h"
#include "app_state.h"
#include "input.h"
#include "display.h"
#include "session.h"
#include "storage.h"

static const char *TAG = "main";

// ---------------------------------------------------------------------------
// Temporary checks. Remove once app_state and storage use these components.
// ---------------------------------------------------------------------------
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

static void errors_check(void)
{
    int problems = err_table_selftest();
    ESP_LOGI(TAG, "errors: %u codes, selftest %s", (unsigned)err_table_count(),
             problems == 0 ? "OK" : "FAILED");
    if (problems != 0) {
        s_fails++;
    }
}

static void timebase_check(void)
{
    char buf[32];

    // Monotonic clock
    int64_t a = timebase_now_us();
    vTaskDelay(pdMS_TO_TICKS(100));
    int64_t b = timebase_now_us();
    check(near(b - a, 100000, 10000), "monotonic advances ~100 ms");

    // Session time
    check(!timebase_session_active(), "no session active at start");
    check(timebase_session_us() == 0, "session time is 0 before begin");
    int64_t pre = timebase_now_us();                // stamp taken before the session
    vTaskDelay(pdMS_TO_TICKS(50));
    timebase_session_begin();
    check(timebase_session_active(), "session active after begin");
    vTaskDelay(pdMS_TO_TICKS(300));
    check(near(timebase_session_us(), 300000, 20000), "session time ~300 ms after 300 ms");
    int64_t stamp = timebase_now_us();              // pretend a video frame was stamped here
    vTaskDelay(pdMS_TO_TICKS(200));
    check(near(timebase_to_session_us(stamp), 300000, 20000), "earlier stamp converts to ~300 ms");
    check(timebase_to_session_us(pre) < 0, "stamp from before the session is negative");
    timebase_session_end();
    check(!timebase_session_active(), "session inactive after end");
    check(timebase_session_us() == 0, "session time is 0 after end");

    // Wall clock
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

    // Re-sync must not disturb session time
    timebase_session_begin();
    vTaskDelay(pdMS_TO_TICKS(100));
    int64_t s1 = timebase_session_us();
    timebase_set_wall_time(1794060000LL);
    int64_t s2 = timebase_session_us();
    check(s2 >= s1 && s2 - s1 < 10000, "re-sync leaves session time untouched");
    timebase_session_end();
}

// ---- logger checks ----
#define CAP_MAX 100
static char s_cap[CAP_MAX][LOGGER_LINE_MAX];
static volatile int s_cap_n;

static void cap_sink(const char *line)
{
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

    // Start from an empty buffer
    logger_set_sink(cap_sink);
    logger_flush(1000);
    logger_set_sink(NULL);

    // 1. Lines wait in RAM while no sink is attached
    logger_event("buffered one");
    logger_event("buffered two %d", 2);
    check(logger_pending_count() == 2, "2 lines wait in RAM while no sink is attached");

    // 2. Attaching a sink delivers them, in order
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

    // 3. Context hook
    logger_set_context(test_ctx);
    s_cap_n = 0;
    logger_event("with context");
    logger_flush(1000);
    check(s_cap_n == 1 && strstr(s_cap[0], "state=TEST paused=0 with context") != NULL,
          "context text appears before the message");
    logger_set_context(NULL);

    // 4. Error lines
    s_cap_n = 0;
    logger_error(ERR_SD_WRITE_ERROR, "retrying");
    logger_flush(1000);
    check(s_cap_n == 1 && strstr(s_cap[0], "E207 SD write error [R] - retrying") != NULL,
          "error line has code, name, severity and detail");

    // 5. Long messages are truncated, not overrun
    char big[300];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    s_cap_n = 0;
    logger_event("%s", big);
    logger_flush(1000);
    check(s_cap_n == 1 && strlen(s_cap[0]) < LOGGER_LINE_MAX, "a 300 character message is truncated safely");

    // 6. Detaching the sink buffers again
    logger_flush(1000);
    logger_set_sink(NULL);
    logger_event("after detach");
    check(logger_pending_count() == 1, "a line logged after detaching waits in RAM");

    // 7. Flush cannot finish with lines waiting and no sink
    check(!logger_flush(50), "flush times out when lines wait and no sink is attached");

    // 8. Overflow keeps the newest lines and reports the drops
    logger_set_sink(cap_sink);          // deliver the waiting line, then detach again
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

    // 9. Boot reason runs and logs something
    logger_set_sink(NULL);
    size_t before = logger_pending_count();
    logger_boot_reason();
    check(logger_pending_count() > before, "logger_boot_reason adds a line");

    // Leave the buffer empty for whoever comes next
    logger_set_sink(cap_sink);
    logger_flush(1000);
    logger_set_sink(NULL);
}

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

// ---- app_state checks ----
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

    st = post_and_get(EVT_LONG_PRESS, 0);
    check(st.state == APP_BOOT && s_start_calls == 0, "a long press during BOOT is ignored");
    st = post_and_get(EVT_BOOT_DONE, 0);
    check(st.state == APP_IDLE, "BOOT_DONE moves to IDLE");
    st = post_and_get(EVT_SHORT_PRESS, 0);
    check(st.state == APP_IDLE && !st.paused, "a short press in IDLE does nothing");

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

    // Commands that make no sense are ignored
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
    vTaskDelay(pdMS_TO_TICKS(50));                 // the start hook is now sleeping
    for (int i = 0; i < 30; i++) {
        app_post_event(EVT_SHORT_PRESS, 0);        // overflows the 16-event queue
    }
    stops = s_stop_calls;
    check(app_post_event(EVT_STOP, 0) == ESP_OK, "STOP is accepted even when the queue is full");
    app_flush(3000);
    app_get_status(&st);
    s_start_delay_ms = 0;
    check(st.state == APP_IDLE && s_stop_calls == stops + 1, "the STOP was processed, never dropped");
}

// ---- session checks ----
static char s_order[32];
static size_t s_order_n;
static int s_res_b;                  // start result of stage B
static int s_stop_res_c;             // stop result of stage C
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

    // A failing stage rolls back the ones before it
    s_res_b = ERR_SD_NOT_READY;
    order_clear();
    check(h->start() == ERR_SD_NOT_READY && !session_active(), "a failing stage fails the start with its code");
    check(strcmp(s_order, "abA") == 0, "started stages are stopped; the failing and later ones are not touched");
    s_res_b = 0;

    // A stage error on stop is reported, and every stage still stops
    h->start();
    s_stop_res_c = ERR_FINALIZE_FAILED;
    order_clear();
    check(h->stop() == ERR_FINALIZE_FAILED, "stop returns the first stage error");
    check(strcmp(s_order, "CBA") == 0 && !session_active(), "every stage still stops after an error");
    s_stop_res_c = 0;

    // Misuse
    h->start();
    order_clear();
    check(h->start() == ERR_INVALID_TRANSITION && s_order[0] == '\0', "a second start is refused without touching the stages");
    h->stop();
    order_clear();
    check(h->stop() == 0 && s_order[0] == '\0', "stop with no session does nothing");

    // Registration limit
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

    // Card hooks
    check(h->card_export() == 0 && h->card_reclaim() == 0, "card hooks succeed when none are registered");
    check(session_register_card_ops(card_stub, card_stub) == ESP_OK, "card ops register");
    h->card_export();
    h->card_reclaim();
    check(s_card_calls == 2, "card hooks call the registered functions");

    session_test_reset();
}

// ---- storage checks (needs the SD card inserted) ----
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

    // Write and read back 64 KB through a long file name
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

    // Session numbering follows the files on the card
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

    // The event log reaches the card
    logger_event("storage selftest marker 12345");
    check(logger_flush(2000), "log lines reach the sink");
    snprintf(path, sizeof(path), "%s/rec_event.txt", mp);
    check(file_has_text(path, "storage selftest marker 12345"), "the line is in rec_event.txt");

    // Handing the card over and taking it back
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
    check(file_has_text(path, "storage selftest while exported"), "the line logged while exported is in rec_event.txt");

    // The storage session stage
    check(h->start() == 0 && session_active(), "a session starts once the card is back");
    check(storage_session_id() >= 1, "the session has a number");
    ESP_LOGI(TAG, "session number %06u", (unsigned)storage_session_id());
    check(h->stop() == 0 && !session_active(), "and stops");
}


void app_main(void)
{
    logger_init();
    logger_event("%s v%s starting", APP_NAME, APP_VERSION);
    logger_boot_reason();

    esp_chip_info_t chip;
    esp_chip_info(&chip);
    ESP_LOGI(TAG, "ESP-IDF %s", esp_get_idf_version());
    ESP_LOGI(TAG, "chip: %d core(s), revision %d.%d",
             chip.cores, chip.revision / 100, chip.revision % 100);
    ESP_LOGI(TAG, "PSRAM: %u KB total", (unsigned)(heap_caps_get_total_size(MALLOC_CAP_SPIRAM) / 1024));

    errors_check();
    timebase_check();
    logger_check();
    board_check();
    app_state_check();
    session_check();
    storage_check();

    if (display_init(board_i2c_bus()) != ESP_OK) {
        logger_error(ERR_OLED_INIT_FAILED, NULL);
    }
    if (input_init(BOARD_BUTTON_GPIO) != ESP_OK) {
        logger_error(ERR_SELF_TEST_FAILED, "button init failed");
    }

    if (s_fails == 0) {
        ESP_LOGI(TAG, "ALL CHECKS PASSED");
    } else {
        ESP_LOGE(TAG, "%d CHECK(S) FAILED", s_fails);
    }

    // Heartbeat so you can see it running
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        char buf[32];
        timebase_wall_string(buf, sizeof(buf));
                ESP_LOGI(TAG, "alive, uptime %lld s, wall %s, free PSRAM %u KB",
                 (long long)(timebase_now_us() / 1000000LL), buf,
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    }
}