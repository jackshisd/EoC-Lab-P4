#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "display.h"
#include "oled.h"
#include "app_state.h"
#include "errors.h"
#include "logger.h"
#include "timebase.h"

#define REFRESH_MS    250
#define ROTATE_US     (2 * 1000000LL)     // the second line rotates every 2 s
#define BLINK_US      500000LL            // recording dot: 0.5 s on, 0.5 s off


static bool s_started;
static char s_last_sig[96];
static int  s_fail_count;

typedef struct {
    char line1[24];
    int  scale1;
    char line2[40];
    bool warn;      // draw the "!" marker
    int  dot;       // 0 none, 1 recording dot on, 2 recording dot off, 3 pause bars
} screen_t;

static void copy_text(char *dst, size_t n, const char *src)
{
    snprintf(dst, n, "%s", src);
}

// Decide what to show for the current status.
static void build_screen(const app_status_t *st, int64_t now, screen_t *sc)
{
    memset(sc, 0, sizeof(*sc));
    sc->scale1 = 2;
    sc->warn = st->warning;

    switch (st->state) {
    case APP_BOOT:
        copy_text(sc->line1, sizeof(sc->line1), "WARMING UP");
        copy_text(sc->line2, sizeof(sc->line2), "PLEASE WAIT");
        break;

    case APP_IDLE:
        if (now < st->blocked_until_us) {
            snprintf(sc->line1, sizeof(sc->line1), "E%d", ERR_RECORD_BLOCKED_BY_USB);
            copy_text(sc->line2, sizeof(sc->line2), err_name(ERR_RECORD_BLOCKED_BY_USB));
        } else if (st->usb_host) {
            copy_text(sc->line1, sizeof(sc->line1), "USB MODE");
            copy_text(sc->line2, sizeof(sc->line2), "DRIVE MOUNTED");
        } else if (now < st->saved_until_us) {
            int sec = (int)(st->last_rec_us / 1000000);
            copy_text(sc->line1, sizeof(sc->line1), "SAVED");
            snprintf(sc->line2, sizeof(sc->line2), "SESSION %u %02d:%02d:%02d",
                     (unsigned)st->session_count, sec / 3600, (sec / 60) % 60, sec % 60);
        } else if (st->paused) {
            copy_text(sc->line1, sizeof(sc->line1), "READY");
            copy_text(sc->line2, sizeof(sc->line2), "PRIVACY ON");
            sc->dot = 3;                                   // pause bars, as while recording
        } else {
            copy_text(sc->line1, sizeof(sc->line1), "READY");

            // Second line rotates through whatever is worth saying
            char err_text[40];
            const char *msgs[3];
            int n = 0;
            msgs[n++] = "HOLD REC TO START";
            if (!timebase_wall_valid()) {
                msgs[n++] = "TIME NOT SET";
            }
            if (st->warning && st->err_code != 0) {
                snprintf(err_text, sizeof(err_text), "E%d %s", st->err_code, err_name(st->err_code));
                msgs[n++] = err_text;
            }
            copy_text(sc->line2, sizeof(sc->line2), msgs[(now / ROTATE_US) % n]);
        }
        break;

    case APP_STARTING:
        copy_text(sc->line1, sizeof(sc->line1), "STARTING");
        copy_text(sc->line2, sizeof(sc->line2), "OPENING FILES");
        break;

    case APP_RECORDING: {
        int sec = (int)(st->rec_elapsed_us / 1000000);
        snprintf(sc->line1, sizeof(sc->line1), "%02d:%02d:%02d", sec / 3600, (sec / 60) % 60, sec % 60);
        if (st->paused) {
            copy_text(sc->line2, sizeof(sc->line2), "PAUSED");
            sc->dot = 3;
        } else {
            copy_text(sc->line2, sizeof(sc->line2), "RECORDING");
            sc->dot = ((now / BLINK_US) % 2 == 0) ? 1 : 2;
        }
        break;
    }

    case APP_STOPPING:
        copy_text(sc->line1, sizeof(sc->line1), "SAVING...");
        copy_text(sc->line2, sizeof(sc->line2), "DO NOT REMOVE");
        break;

    case APP_ERROR:
        copy_text(sc->line1, sizeof(sc->line1), "ERROR");
        if ((now / ROTATE_US) % 2 == 0) {
            snprintf(sc->line2, sizeof(sc->line2), "E%d %s", st->err_code, err_name(st->err_code));
        } else {
            copy_text(sc->line2, sizeof(sc->line2), "HOLD BUTTON TO REBOOT");
        }
        break;
    }
}

static esp_err_t draw(const screen_t *sc)
{
    oled_clear();
    oled_text(0, 0, sc->line1, sc->scale1);
    oled_text(0, 20, sc->line2, 1);
    if (sc->warn) {
        oled_text(112, 0, "!", 2);
    }
    if (sc->dot == 1) {
        oled_fill_rect(116, 20, 8, 8);                 // recording dot
    } else if (sc->dot == 3) {
        oled_fill_rect(116, 20, 3, 8);                 // pause bars
        oled_fill_rect(121, 20, 3, 8);
    }
    return oled_flush();
}

static void display_task(void *arg)
{
    (void)arg;
    while (1) {
        app_status_t st;
        app_get_status(&st);

        screen_t sc;
        build_screen(&st, timebase_now_us(), &sc);

        // Redraw only when something on screen changed
        char sig[96];
        snprintf(sig, sizeof(sig), "%s|%d|%s|%d|%d", sc.line1, sc.scale1, sc.line2, sc.warn, sc.dot);

        if (strcmp(sig, s_last_sig) != 0) {
            esp_err_t err = draw(&sc);
            if (err == ESP_OK) {
                s_fail_count = 0;
                snprintf(s_last_sig, sizeof(s_last_sig), "%s", sig);
            } else {
                // Report the first failure and then every 60th, so a dead display does not flood the log
                s_fail_count++;
                if (s_fail_count == 1 || s_fail_count % 60 == 0) {
                    logger_error(ERR_OLED_UPDATE_FAILED, esp_err_to_name(err));
                }
                s_last_sig[0] = '\0';                  // force a redraw on the next pass
            }
        }

        vTaskDelay(pdMS_TO_TICKS(REFRESH_MS));
    }
}

esp_err_t display_init(i2c_master_bus_handle_t bus)
{
    if (s_started) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = oled_init(bus);
    if (err != ESP_OK) {
        return err;
    }
    if (xTaskCreate(display_task, "display", 4096, NULL, 2, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_started = true;
    logger_event("display ready");
    return ESP_OK;
}