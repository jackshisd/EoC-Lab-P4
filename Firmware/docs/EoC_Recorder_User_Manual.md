# EoC Recorder (ESP32-P4) — User Manual

Dec 1, 2026 · Archit

## About this stage

At this stage the recorder captures **video only**: 1080p H.264 from the OV5647 camera, saved to the SD card, started and stopped with a button, with a privacy button that blanks the picture. Audio, the contact mic and the rest of the planned features are not in the main firmware yet.

| Feature | Status |
| --- | --- |
| Video (OV5647, 1080p at 45 fps, H.264 at 8 Mbit/s) | Working |
| Record and privacy buttons | Working |
| OLED status screen | Working |
| SD card storage, session numbering, event log | Working |
| Self-test firmware | Working |
| Air mics (2 x ICS-43434) | Not yet: the audio files are created but stay empty |
| Contact mic (ES8388) | Not yet: tested on its own only |
| Temperature sensor | Not yet |
| USB card-reader mode | Not yet: take the card out to read files |
| Bluetooth control and time setting | Not yet: the clock is never set, so the screen says TIME NOT SET |
| Watchdog | Not yet |

## Hardware setup

You need the ESP32-P4 devkit, the OV5647 camera on the devkit's camera (MIPI CSI) connector, the SSD1306 OLED, two push buttons and a microSD card.

| Part | Connects to | Notes |
| --- | --- | --- |
| OLED SDA / SCL | GPIO7 / GPIO8 | Shared I2C bus with the camera's control lines, 100 kHz |
| Camera | Camera (CSI) connector | Control bus on the same GPIO7/8 pair |
| Record button | GPIO33 to GND | Internal pull-up, no resistor needed |
| Privacy button | GPIO47 to GND | Internal pull-up, no resistor needed |
| SD card | Devkit SD slot | 4-bit, 40 MHz |

**SD card:** format it on a computer before first use. FAT32 is recommended. The recorder never formats a card itself, so a card it cannot read shows an error instead of being wiped. Keep at least 1 GB free: below 1 GB the recorder warns, and below 256 MB it refuses to record.

**Power:** power the devkit over USB. There is no on/off switch in this stage; unplugging is how you turn it off (see Getting your files for when that is safe).

## Controls and screen

The recorder has two buttons: **hold** Record to start or stop, and **press** Privacy to pause or resume.

| Button | Action | What it does |
| --- | --- | --- |
| Record | Hold for 0.5 s | Starts recording when READY; stops it while recording; reboots from the ERROR screen. A shorter press does nothing. |
| Privacy | Press | Pauses or resumes while recording. On the READY screen it arms the pause for the next recording. Acts the moment you press, so blanking starts at once. |

Presses made while the screen says WARMING UP are not lost: they are applied, in order, as soon as warm-up ends. A button held for more than 10 seconds is reported as stuck (E620). A button held down while the recorder powers on is ignored until you release it.

**Screens.** The top line is large; the second line is smaller. A **!** in the top-right corner means a warning was logged (see Warnings and error codes).

| Top line | Second line | Meaning |
| --- | --- | --- |
| WARMING UP | PLEASE WAIT | Booting; the camera settles exposure for up to 10 s |
| READY | Rotates every 2 s: HOLD REC TO START, TIME NOT SET, and the last warning (for example E206 SD low or full) | Idle, ready to record |
| READY | PRIVACY ON (pause bars at right) | Idle, and the next recording will start paused |
| STARTING | OPENING FILES | Creating the session's files |
| 00:12:34 | RECORDING (blinking dot) | Recording; the timer counts up |
| 00:12:34 | PAUSED (pause bars) | Recording, with the picture blanked |
| SAVING... | DO NOT REMOVE | Closing the files. Do not unplug or remove the card |
| SAVED | SESSION 2 00:12:34 | Shown for 3 s after a recording: recordings since power-on and the length |
| E508 | Eject to record | Recording was blocked because a computer holds the card (USB mode, not active in this stage) |
| ERROR | Alternates the error code with HOLD BUTTON TO REBOOT | A fatal fault; hold Record to reboot |

The SESSION number on the SAVED screen counts recordings since power-on. It is not the number in the file names, which continues across power cycles.

## Recording a session

Hold Record for half a second to start, and hold it again to stop; every recording is saved as a new numbered session and nothing is ever overwritten.

1. Insert the SD card, then power on. Wait for READY (up to about 10 s of WARMING UP).
2. Hold **Record** until the screen changes to STARTING, then a running timer with a blinking dot.
3. To stop, hold **Record** again. The screen shows SAVING... DO NOT REMOVE, then SAVED with the length, then READY.

If a recording fails to start, the recorder logs the reason, shows **!** and returns to READY so you can try again. After three failed starts in a row it goes to the ERROR screen.

If the camera is missing or fails at boot, the recorder still boots and logs E401 or E402. Recordings would then contain no video, and since audio is not in this stage, the files would be empty. Fix the camera before recording.

If the card is removed or keeps failing during a recording, the recorder saves what it can and goes to the ERROR screen (E205).

## Privacy (pause)

Press Privacy during a recording and the video turns black until you press it again; the recording keeps running, so the timeline has no gap.

- **While recording:** each press toggles between RECORDING and PAUSED. While paused, the camera's live picture is replaced by a black frame before it is encoded, so no live image is stored.
- **Before recording:** press Privacy on the READY screen to arm the pause (READY / PRIVACY ON). The next recording then starts already paused. Press again to disarm.
- **After recording:** stopping a recording always clears the pause, armed or not.
- **Where it shows up:** every switch between live and blanked is written to the session's TIME.TXT (B lines) and to the event log.

If the black frame is ever unavailable, paused frames are dropped instead of stored live (E406). Paused time then shows as missing video, never as live video.

## Getting your files

Wait for READY, unplug the recorder, then take the card out and read it on a computer. There is no USB card-reader mode yet, and removing the card while the recorder is on and READY is not supported.

Each recording is a session with a six-digit number that keeps counting up across power cycles (000001, 000002, ...). All files sit in the root of the card.

| File | Contents | In this stage |
| --- | --- | --- |
| `000001_VID.264` | Raw H.264 video, 1080p, about 45 fps, 8 Mbit/s (about 3.6 GB per hour) | The recording |
| `000001_TIME.TXT` | Timing: one line per video frame with its time, plus pause (B) and audio (A, G) markers | Frame and pause lines only |
| `000001_MIC.WAV` | Air mics | Created, but empty (header only) |
| `000001_CT.WAV` | Contact mic | Created, but empty (header only) |
| `rec_event.txt` | Event log for every session and boot: states, button presses, warnings and errors | Appended, never cleared |

**Playing the video.** `.264` is raw video with no container, so some players guess the frame rate wrong. Wrap it into an MP4 with [ffmpeg](https://ffmpeg.org) (no re-encoding, takes seconds):

```
ffmpeg -framerate 45 -i 000001_VID.264 -c copy 000001.mp4
```

VLC also plays the `.264` file directly. For exact timing (for example, matching to audio later), use the frame times in TIME.TXT rather than a fixed 45 fps.

## Warnings and error codes

Every problem has a code like E206: the first digit is the area (2 = storage, 4 = video, 6 = buttons and screen), and every code is written to `rec_event.txt` with details.

- **! in the corner:** a warning. Recording keeps going. The READY screen shows the latest code in its rotating line. Starting a new recording clears the **!**.
- **ERROR screen:** a fatal fault. Any recording in progress is stopped and saved first. Hold Record to reboot.

Codes you can meet in this stage:

| Code | Screen text | Severity | What to do |
| --- | --- | --- | --- |
| E101 / E102 / E103 | Reset: panic / watchdog / brownout | Warning | The last power-on ended unexpectedly. A brownout means weak USB power: use a better cable or port |
| E112 | Self-test failed | Fatal | Part of the boot failed (I2C bus, buttons, storage or writer). Check wiring, then reboot |
| E201 | No SD card | Warning | Insert a card and power-cycle |
| E202 / E203 | SD init failed / SD mount failed | Warning | Card unreadable: reformat it on a computer (FAT32) |
| E204 | SD not ready | Recoverable | Card not available when recording started; check it is inserted |
| E205 | Card removed | Fatal | Writes kept failing during a recording. Reinsert or replace the card, reboot |
| E206 | SD low or full | Warning | Under 1 GB free: warning. Under 256 MB: recording refused. Free up space |
| E207 / E209 | SD write error / Slow SD write | Recoverable / Warning | Use a faster card (U3 / V30 or better) |
| E211 | Filename in use | Recoverable | Session numbers are used up (999999); move files off the card |
| E213 | Finalize failed | Warning | A file may be cut short at the end; the rest is usable |
| E401 / E402 | Camera not found / Cam start failed | Warning / Recoverable | Reseat the camera ribbon cable, reboot |
| E403 / E404 / E405 | Frame timeout / Encoder error / Video overrun | Recoverable | Brief video loss; frequent repeats point to a slow card or a loose camera cable |
| E406 | Blank frame err | Recoverable | Paused video was dropped instead of blanked (privacy still kept) |
| E602 | Time not set | Warning | Expected in this stage: there is no clock source yet. Files are named by number, so nothing breaks |
| E610 / E611 | OLED init failed / OLED update fail | Warning | Check the OLED wiring. Recording still works without the screen |
| E620 | Button stuck | Warning | A button was held over 10 s. Release it or check its wiring |
| E701 / E702 | Buffer overrun / Repeat overruns | Recoverable / Warning | The card could not keep up; use a faster card |

The audio (E3xx), connectivity (E5xx), power and temperature (E8xx) codes belong to features that are not in this stage.

## Troubleshooting

Most problems show up as a code on the screen; `rec_event.txt` on the card has the full story.

| Symptom | Likely cause | Fix |
| --- | --- | --- |
| Screen stays blank | OLED not wired or not powered (E610) | Check SDA on GPIO7, SCL on GPIO8, 3.3 V and GND. The recorder works without the screen |
| Stuck on WARMING UP | Boot is waiting for the camera (up to 10 s) | Wait. If it lasts longer, power-cycle and check the camera cable |
| Record does nothing | Pressed too briefly | Hold for at least half a second |
| READY with ! and E206 | Card nearly full | Free space or use another card |
| Recording will not start, E201 or E204 | No card, or the card was inserted after power-on | Insert the card, then power-cycle |
| Video file missing after a recording | Camera not running (E401 / E402) | Reseat the camera cable and reboot |
| Video is choppy or has gaps | Slow card (E209, E405, E701) | Use a U3 / V30 card |
| Video plays too fast or too slow | Player guessed the frame rate | Wrap it with the ffmpeg command in Getting your files |
| MIC.WAV and CT.WAV are tiny | Expected: audio is not in this stage | Nothing to fix |
| Screen always says TIME NOT SET | Expected: no clock source yet | Nothing to fix |

## For developers: building, flashing and self-test

One code base builds two firmwares, the recorder and a self-test, chosen in menuconfig.

1. Build and flash with ESP-IDF: `idf.py set-target esp32p4`, then `idf.py build flash monitor`.
2. The serial monitor shows every event and error as it happens, with the current state on each line.
3. To run the self-test, open `idf.py menuconfig`, go to **EoC Recorder**, and turn on **self-test firmware** (`CONFIG_EOC_SELFTEST`). Rebuild and flash.

The self-test checks every component and prints PASS or FAIL for each: the error table, pin map, I2C bus, state machine, buttons, display, storage, the writer (an 8 s test recording, byte-checked) and the camera. It then runs a demo of the real screens with the buttons. It needs the SD card inserted, and it creates and deletes its own test files. Turn on the stress option to also simulate SD stalls.

Set `CONFIG_EOC_SELFTEST` back off before using the device as a recorder.
