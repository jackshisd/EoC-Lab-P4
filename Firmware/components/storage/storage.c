#include <stdio.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_host.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "storage.h"
#include "board.h"
#include "errors.h"
#include "logger.h"
#include "timebase.h"
#include "session.h"

#define LOG_FILE_NAME      "rec_event.txt"
#define MOUNT_RETRIES      3
#define MOUNT_RETRY_MS     200
#define MAX_OPEN_FILES     8
#define MIN_FREE_BYTES     (256ULL * 1024 * 1024)       // below this, recording is refused (E206)
#define LOW_FREE_BYTES     (1024ULL * 1024 * 1024)      // below this, warn but record (E206)

static SemaphoreHandle_t s_mutex;               // guards the card state below
static sdmmc_card_t     *s_card;
static card_owner_t      s_owner = CARD_NONE;
static int               s_last_error;
static int               s_open_files;
static uint32_t          s_session_id;

#if BOARD_SD_USE_ONCHIP_LDO
static sd_pwr_ctrl_handle_t s_pwr;              // created once, reused across remounts
#endif

static FILE   *s_log;                           // rec_event.txt, open while mounted
static bool    s_log_dirty;                     // lines written but not yet synced to the card
static int64_t s_last_sync_us;
static SemaphoreHandle_t s_log_lock;            // guards s_log between the logger task and other callers

// ---------------------------------------------------------------------------
// Log file (the logger's sink)
// ---------------------------------------------------------------------------
static void log_sink(const char *line)
{
    if (s_log == NULL) {
        return;
    }

    xSemaphoreTake(s_log_lock, portMAX_DELAY);
    if (line != NULL) {
        fputs(line, s_log);
        fputc('\n', s_log);
        s_log_dirty = true;
    }

    // The logger calls with line == NULL when its buffer is empty, and at least every 500 ms.
    // That is the moment to push to the card, at most 4 times a second, so the tail of the log
    // is never left unsynced and logging does not compete with a recording.
    int64_t now = timebase_now_us();
    if (line == NULL && s_log_dirty && (now - s_last_sync_us) >= 250000) {
        fflush(s_log);
        fsync(fileno(s_log));
        s_last_sync_us = now;
        s_log_dirty = false;
    }
    xSemaphoreGive(s_log_lock);
}

static void log_attach(void)
{
    char path[64];
    snprintf(path, sizeof(path), "%s/%s", STORAGE_MOUNT_POINT, LOG_FILE_NAME);

    s_log = fopen(path, "a");
    if (s_log == NULL) {
        logger_error(ERR_FILE_OPEN_FAILED, "cannot open the event log file");
        return;
    }
    s_log_dirty = false;
    s_last_sync_us = timebase_now_us();
    logger_set_sink(log_sink);                  // delivers everything buffered so far
}

static void log_detach(void)
{
    if (s_log == NULL) {
        return;
    }
    logger_flush(1000);
    logger_set_sink(NULL);                      // waits for a delivery in progress

    xSemaphoreTake(s_log_lock, portMAX_DELAY);
    fflush(s_log);
    fsync(fileno(s_log));
    fclose(s_log);
    s_log = NULL;
    s_log_dirty = false;
    xSemaphoreGive(s_log_lock);
}

// ---------------------------------------------------------------------------
// Mount and unmount (call with s_mutex held)
// ---------------------------------------------------------------------------
static int code_for(esp_err_t err)
{
    switch (err) {
    case ESP_FAIL:              return ERR_SD_MOUNT_FAILED;    // the card answered, the filesystem is bad
    case ESP_ERR_TIMEOUT:
    case ESP_ERR_NOT_FOUND:     return ERR_NO_SD_CARD;         // nothing answered
    default:                    return ERR_SD_INIT_FAILED;
    }
}

static esp_err_t mount_locked(void)
{
#if BOARD_SD_USE_ONCHIP_LDO
    if (s_pwr == NULL) {
        sd_pwr_ctrl_ldo_config_t ldo = { .ldo_chan_id = BOARD_SD_LDO_CHAN };
        esp_err_t lerr = sd_pwr_ctrl_new_on_chip_ldo(&ldo, &s_pwr);
        if (lerr != ESP_OK) {
            s_pwr = NULL;
            s_last_error = ERR_SD_INIT_FAILED;
            logger_error(ERR_SD_INIT_FAILED, "SD power (on-chip LDO) failed");
            return lerr;
        }
    }
#endif

    esp_err_t err = ESP_FAIL;
    for (int attempt = 1; attempt <= MOUNT_RETRIES; attempt++) {
        sdmmc_host_t host = SDMMC_HOST_DEFAULT();
        host.max_freq_khz = BOARD_SD_FREQ_KHZ;
#if BOARD_SD_USE_ONCHIP_LDO
        host.pwr_ctrl_handle = s_pwr;
#endif

        sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
        slot.width = 4;
        slot.clk = BOARD_SD_CLK_GPIO;
        slot.cmd = BOARD_SD_CMD_GPIO;
        slot.d0  = BOARD_SD_D0_GPIO;
        slot.d1  = BOARD_SD_D1_GPIO;
        slot.d2  = BOARD_SD_D2_GPIO;
        slot.d3  = BOARD_SD_D3_GPIO;

        esp_vfs_fat_mount_config_t cfg = {
            .format_if_mount_failed = false,        // never format a card automatically
            .max_files = MAX_OPEN_FILES,
            .allocation_unit_size = 0,
        };

        s_card = NULL;
        err = esp_vfs_fat_sdmmc_mount(STORAGE_MOUNT_POINT, &host, &slot, &cfg, &s_card);
        if (err == ESP_OK) {
            break;
        }
        s_card = NULL;
        if (err == ESP_FAIL) {
            break;                                  // a bad filesystem will not fix itself by retrying
        }
        vTaskDelay(pdMS_TO_TICKS(MOUNT_RETRY_MS));
    }

    if (err != ESP_OK) {
        s_owner = CARD_NONE;
        s_last_error = code_for(err);
        logger_error(s_last_error, esp_err_to_name(err));
        return err;
    }

    s_owner = CARD_FIRMWARE;
    s_last_error = 0;

    uint64_t mb = ((uint64_t)s_card->csd.capacity * (uint64_t)s_card->csd.sector_size) / (1024 * 1024);
    logger_event("storage: card %s, %llu MB, %d kHz", s_card->cid.name,
                 (unsigned long long)mb, (int)s_card->max_freq_khz);

    log_attach();
    return ESP_OK;
}

static esp_err_t unmount_locked(void)
{
    if (s_owner != CARD_FIRMWARE) {
        return ESP_ERR_INVALID_STATE;
    }

    log_detach();                               // flush the log, then stop writing to the card
    esp_err_t err = esp_vfs_fat_sdcard_unmount(STORAGE_MOUNT_POINT, s_card);
    s_card = NULL;
    s_owner = CARD_NONE;

    if (err != ESP_OK) {
        logger_error(ERR_SD_NOT_READY, "unmount failed");
    } else {
        logger_event("storage: card unmounted");
    }
    return err;
}

// ---------------------------------------------------------------------------
// Card hooks for app_state (through session)
// ---------------------------------------------------------------------------
static int card_export_hook(void)
{
    int code = 0;
    xSemaphoreTake(s_mutex, portMAX_DELAY);

    if (s_owner == CARD_USB_HOST) {
        code = 0;                                   // already exported
    } else if (s_owner != CARD_FIRMWARE || s_open_files > 0) {
        code = ERR_SD_NOT_READY;                    // nothing to hand over, or a file is still open
    } else if (unmount_locked() == ESP_OK) {
        s_owner = CARD_USB_HOST;
    } else {
        code = ERR_SD_NOT_READY;
    }

    xSemaphoreGive(s_mutex);
    return code;
}

static int card_reclaim_hook(void)
{
    int code = 0;
    xSemaphoreTake(s_mutex, portMAX_DELAY);

    if (s_owner != CARD_FIRMWARE) {
        s_owner = CARD_NONE;
        code = (mount_locked() == ESP_OK) ? 0 : s_last_error;
    }

    xSemaphoreGive(s_mutex);
    return code;
}

// ---------------------------------------------------------------------------
// Session stage
// ---------------------------------------------------------------------------
static int stage_start(void)
{
    if (storage_owner() != CARD_FIRMWARE) {
        return ERR_SD_NOT_READY;
    }

    uint64_t total = 0, freeb = 0;
    if (storage_space(&total, &freeb) != ESP_OK) {
        return ERR_SD_NOT_READY;
    }
    if (freeb < MIN_FREE_BYTES) {
        logger_error(ERR_SD_LOW_OR_FULL, "not enough free space to record");
        return ERR_SD_LOW_OR_FULL;
    }
    if (freeb < LOW_FREE_BYTES) {
        logger_error(ERR_SD_LOW_OR_FULL, "free space is low");     // warn, but record
    }

    uint32_t id = storage_next_session_id();
    if (id == 0) {
        logger_error(ERR_FILENAME_COLLISION, "no free session number");
        return ERR_FILENAME_COLLISION;
    }
    s_session_id = id;
    logger_event("storage: session %06u, %llu MB free", (unsigned)id,
                 (unsigned long long)(freeb / (1024 * 1024)));
    return 0;
}

static int stage_stop(void)
{
    return 0;                                   // the writer closes its own files
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
esp_err_t storage_init(void)
{
    if (s_mutex != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    s_mutex = xSemaphoreCreateMutex();
    if (s_mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }

    s_log_lock = xSemaphoreCreateMutex();
    if (s_log_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    static const session_stage_t stage = { "storage", stage_start, stage_stop };
    esp_err_t err = session_register_stage(&stage);
    if (err != ESP_OK) {
        return err;
    }
    session_register_card_ops(card_export_hook, card_reclaim_hook);

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    mount_locked();                             // a failure leaves the owner at CARD_NONE
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

esp_err_t storage_mount_fs(void)
{
    if (s_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_owner == CARD_USB_HOST) {
        err = ESP_ERR_INVALID_STATE;
    } else if (s_owner == CARD_FIRMWARE) {
        err = ESP_OK;
    } else {
        err = mount_locked();
    }
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t storage_unmount_fs(void)
{
    if (s_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    esp_err_t err = unmount_locked();
    xSemaphoreGive(s_mutex);
    return err;
}

card_owner_t storage_owner(void)
{
    return s_owner;
}

const char *storage_mount_point(void)
{
    return STORAGE_MOUNT_POINT;
}

int storage_last_error(void)
{
    return s_last_error;
}

esp_err_t storage_space(uint64_t *total_bytes, uint64_t *free_bytes)
{
    if (s_owner != CARD_FIRMWARE) {
        return ESP_ERR_INVALID_STATE;
    }
    uint64_t total = 0, freeb = 0;
    esp_err_t err = esp_vfs_fat_info(STORAGE_MOUNT_POINT, &total, &freeb);
    if (err == ESP_OK) {
        if (total_bytes) *total_bytes = total;
        if (free_bytes)  *free_bytes = freeb;
    }
    return err;
}

uint32_t storage_next_session_id(void)
{
    if (s_owner != CARD_FIRMWARE) {
        return 0;
    }
    DIR *dir = opendir(STORAGE_MOUNT_POINT);
    if (dir == NULL) {
        return 0;
    }

    uint32_t max_id = 0;
    struct dirent *e;
    while ((e = readdir(dir)) != NULL) {
        const char *n = e->d_name;
        if (strlen(n) < 7 || n[6] != '_') {
            continue;
        }
        uint32_t id = 0;
        bool digits = true;
        for (int i = 0; i < 6; i++) {
            if (n[i] < '0' || n[i] > '9') {
                digits = false;
                break;
            }
            id = id * 10 + (uint32_t)(n[i] - '0');
        }
        if (digits && id > max_id) {
            max_id = id;
        }
    }
    closedir(dir);

    return (max_id >= 999999) ? 0 : max_id + 1;
}

uint32_t storage_session_id(void)
{
    return s_session_id;
}

void storage_session_path(uint32_t id, const char *suffix, char *out, size_t out_len)
{
    snprintf(out, out_len, "%s/%06u_%s", STORAGE_MOUNT_POINT, (unsigned)id, suffix);
}

void storage_note_file_open(void)
{
    if (s_mutex) xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_open_files++;
    if (s_mutex) xSemaphoreGive(s_mutex);
}

void storage_note_file_close(void)
{
    if (s_mutex) xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_open_files > 0) {
        s_open_files--;
    }
    if (s_mutex) xSemaphoreGive(s_mutex);
}

esp_err_t storage_log_sync(void)
{
    if (s_owner != CARD_FIRMWARE || s_log == NULL || s_log_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    logger_flush(1000);                         // get every buffered line into the file first

    xSemaphoreTake(s_log_lock, portMAX_DELAY);
    if (s_log != NULL) {
        fflush(s_log);
        fsync(fileno(s_log));
        s_last_sync_us = timebase_now_us();
        s_log_dirty = false;
    }
    xSemaphoreGive(s_log_lock);
    return ESP_OK;
}