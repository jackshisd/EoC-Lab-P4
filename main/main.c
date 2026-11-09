// EoC Recorder: start-up sequence.
//
// Two builds share this file, chosen in menuconfig (EoC Recorder -> self-test firmware):
//   CONFIG_EOC_SELFTEST = y   run every component check, then a button and screen demo
//   CONFIG_EOC_SELFTEST = n   the product firmware: the boot sequence below

#include "sdkconfig.h"
#include "esp_log.h"
#include "app_config.h"
#include "board.h"
#include "errors.h"
#include "logger.h"
#include "app_state.h"
#include "session.h"
#include "storage.h"
#include "writer.h"
#include "input.h"
#include "display.h"
#include "selftest.h"

static void boot(void)
{
    logger_init();
    logger_event("%s v%s starting", APP_NAME, APP_VERSION);
    logger_boot_reason();

    // Shared I2C bus (OLED now; the contact codec and an RTC later)
    i2c_master_bus_handle_t bus = NULL;
    if (board_init() == ESP_OK) {
        bus = board_i2c_bus();
    } else {
        logger_error(ERR_SELF_TEST_FAILED, "I2C bus init failed");
    }

    // The state machine starts in BOOT, and the screen shows WARMING UP until BOOT_DONE.
    // Button presses during warm-up are held and applied afterwards.
    ESP_ERROR_CHECK(app_state_init(session_hooks()));

    if (bus != NULL && display_init(bus) != ESP_OK) {
        logger_error(ERR_OLED_INIT_FAILED, NULL);
    }
    if (input_init(BOARD_BUTTON_GPIO) != ESP_OK) {
        logger_error(ERR_SELF_TEST_FAILED, "button init failed");
    }

    // Session stages, in the order they start (they stop in the reverse order)
    if (storage_init() != ESP_OK) {          // 1. the card, the session number, the event log
        logger_error(ERR_SELF_TEST_FAILED, "storage init failed");
    }
    if (writer_init(NULL) != ESP_OK) {       // 2. the files and the single SD writer
        logger_error(ERR_SELF_TEST_FAILED, "writer init failed");
    }
    // 3. audio_init()   comes with the audio components
    // 4. video_init()   comes with the video components

    if (storage_owner() != CARD_FIRMWARE) {
        int code = storage_last_error() ? storage_last_error() : ERR_NO_SD_CARD;
        logger_error(code, "no usable SD card at boot");
    }

    app_post_event(EVT_BOOT_DONE, 0);
    logger_event("boot complete");
}

void app_main(void)
{
#if CONFIG_EOC_SELFTEST
    selftest_main();                         // does not return
#else
    boot();
#endif
}