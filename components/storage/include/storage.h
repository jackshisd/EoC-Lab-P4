#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

// The SD card: power, mount, free space, session numbering, and the event log file.
//
// Mounts the card as FAT at STORAGE_MOUNT_POINT in 4-bit mode at 40 MHz. The card has one
// owner at a time (design doc section 16):
//
//   CARD_NONE       no card, or the mount failed
//   CARD_FIRMWARE   filesystem mounted; recording, the log and file scanning work
//   CARD_USB_HOST   filesystem unmounted, handed over to a USB host
//
// The USB handoff here is bookkeeping only: it unmounts the filesystem and records that the
// host owns the card. The USB mass storage driver (usb_msc) takes the card from there.
//
// Storage also:
//   - registers the "storage" session stage (checks the card and free space, picks the session
//     number) and the card export / reclaim hooks, so session and app_state can use it;
//   - attaches the logger to rec_event.txt on the card whenever the filesystem is mounted, and
//     detaches it (flushing first) before an unmount. While the card is away, log lines wait in RAM.
//
// Requires FAT long filename support (CONFIG_FATFS_LFN_HEAP). Never formats the card.

#define STORAGE_MOUNT_POINT  "/sdcard"

typedef enum {
    CARD_NONE,
    CARD_FIRMWARE,
    CARD_USB_HOST,
} card_owner_t;

// Register with session and try to mount the card. Returns ESP_OK even when there is no card
// (check storage_owner()), so the rest of the system can still come up and show the error.
esp_err_t storage_init(void);

// Mount or unmount the filesystem. Mounting while the USB host owns the card is refused.
esp_err_t storage_mount_fs(void);
esp_err_t storage_unmount_fs(void);

card_owner_t storage_owner(void);
const char  *storage_mount_point(void);

// Error code (ERR_xxx) of the most recent mount failure, 0 if the last mount worked.
int storage_last_error(void);

// Total and free bytes on the card. Needs CARD_FIRMWARE.
esp_err_t storage_space(uint64_t *total_bytes, uint64_t *free_bytes);

// Scan the card for files named NNNNNN_* and return the next unused number (1 to 999999), or 0
// if the card is not mounted or the numbers are used up. Always rescans, because a laptop may
// have deleted or renamed files while it held the card.
uint32_t storage_next_session_id(void);

// Number chosen by the storage stage for the current session (0 before the first start).
uint32_t storage_session_id(void);

// Builds "/sdcard/000042_MIC.WAV" from an id and a suffix such as "MIC.WAV".
void storage_session_path(uint32_t id, const char *suffix, char *out, size_t out_len);

// Make everything logged so far visible on the card: flush the logger, then sync rec_event.txt.
// The log also syncs itself within about a second of the last line, and before every unmount.
esp_err_t storage_log_sync(void);

// Writers call these around every open file. Handing the card to a USB host is refused while any
// file is open.
void storage_note_file_open(void);
void storage_note_file_close(void);