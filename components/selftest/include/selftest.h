#pragma once

// Self-test firmware. Runs every component check, prints PASS or FAIL for each, then runs a
// demo of the real boot screens with the button. Never returns.
//
// Enabled with CONFIG_EOC_SELFTEST (menuconfig: EoC Recorder). The checks create and delete
// files on the SD card, so the card must be inserted.

void selftest_main(void);