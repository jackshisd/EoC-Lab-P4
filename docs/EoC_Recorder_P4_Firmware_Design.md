# EoC Recorder (ESP32-P4): Firmware Design Reference

State machine, audio and sync architecture, OLED screens, and error code system for the P4 rewrite of the helmet-mounted recorder.

**Status:** design draft, revision 4. Items marked `*` in the error tables are new (not in the old ESP32-S3 guide).

**Revision 2 changes:** audio path updated to the real parts (2x ICS-43434 digital mics plus the existing ES8388 contact board, 3 channels, no ES7210). Added the audio clock and sync architecture, sample-rate decision, time handling without an RTC, file naming, contact-board power switching, new error codes (E312, E313), and an open-items list.

**Revision 3 changes:** added USB mass storage reader mode (section 16): in idle, with a laptop attached, the device acts as an SD card reader. This adds an explicit SD card owner (firmware or USB host), a rule that recording is refused while the host holds the card, read-write export, hardware requirements for the USB port (High-speed, VBUS sense), new events, two OLED screens, error code E508, and new open items.

**Revision 4 changes:** two buttons instead of one. The record button (hold) starts and stops a recording; the privacy button (press) pauses and resumes it, and in idle arms a pause that the next recording starts with. Updated the transitions, the input rules, and the Ready screen (screen 6).

**Hardware assumed:**
- ESP32-P4 plus a C6 radio (ESP-Hosted)
- 2x ICS-43434 I2S MEMS microphones
- Existing ES8388 contact-mic board (I2S slave, needs MCLK, I2C control, no reset pin)
- MIPI-CSI camera (sensor not yet chosen)
- SD card (SDMMC 4-bit), SSD1306 OLED, two buttons: record and privacy
- USB device port to a laptop (High-speed preferred, with VBUS sensing), used in idle for SD card reader mode (section 16)
- RTC optional

---

## 1. Contents

1. [Contents](#1-contents)
2. [Core design rules](#2-core-design-rules)
3. [Audio and sync architecture](#3-audio-and-sync-architecture)
4. [Time, naming, and files](#4-time-naming-and-files)
5. [State machine](#5-state-machine)
6. [Pause behavior](#6-pause-behavior)
7. [Stall and overrun handling](#7-stall-and-overrun-handling)
8. [OLED screens](#8-oled-screens)
9. [Error code system](#9-error-code-system)
10. [Error tables](#10-error-tables)
11. [Codes possible per state](#11-codes-possible-per-state)
12. [Escalation rules](#12-escalation-rules)
13. [Log and display formats](#13-log-and-display-formats)
14. [Old bugs and how this design avoids them](#14-old-bugs-and-how-this-design-avoids-them)
15. [Open items to verify](#15-open-items-to-verify)
16. [USB mass storage (SD card reader mode)](#16-usb-mass-storage-sd-card-reader-mode)

---

## 2. Core design rules

- **One writer.** Capture tasks never touch the SD card. They fill ring buffers in PSRAM, and a single writer task drains them.
- **One timeline.** Every audio block and video frame carries a timestamp on the same master timeline (section 3.5).
- **One clock for audio.** The P4 drives MCLK, BCLK, and WS to every audio device, so all three channels sample on the same clock.
- **One gate.** Pause is enforced at a single point before the ring buffers. Every audio channel and the video go through it.
- **One event queue.** The buttons, BLE, and the watchdog all post events. Only the state machine task changes state.
- **Fail closed.** If the pause flag or the blanking path is in doubt, blank the output.
- **Never overwrite.** Existing files are never truncated or replaced. Cards are never auto-formatted.
- **One owner for the SD card.** Either the firmware (filesystem mounted) or a USB host (raw sectors exported) owns the card, never both at once (section 16).
- **Display only listens.** The OLED reads state, it never changes it. If the display fails, recording continues.

---

## 3. Audio and sync architecture

### 3.1 Channels

| Channel | Source | Interface |
|---|---|---|
| Mic L | ICS-43434 (L/R pin low) | I2S, left slot |
| Mic R | ICS-43434 (L/R pin high) | I2S, right slot |
| Contact | ES8388 contact board | I2S (slave), I2C for control |

Three channels in total. The old design used separate paths with separate clocks, which is the situation this design removes.

### 3.2 Clock plan

The P4 is the clock master for everything.

| Signal | Driven by | Goes to |
|---|---|---|
| MCLK | P4 | ES8388 (required). The mics do not use MCLK |
| BCLK | P4 (I2S controller A, master) | Both mics, ES8388, and the clock input of controller B |
| WS (LRCK) | P4 (I2S controller A, master) | Both mics, ES8388, and the clock input of controller B |
| Mic data | Both mics (shared line) | Data-in of controller A |
| Contact data | ES8388 | Data-in of controller B |

```
                  P4 I2S controller A (master)            P4 I2S controller B (slave)
 MCLK ───────────────────────────────► ES8388                      ▲
 BCLK ──┬──────────────► ICS-43434 L/R mics, ES8388                │
 WS   ──┴──────────────►                                           │ (same BCLK/WS lines
 Mic data (L+R) ───────► controller A data-in                      │  routed to B's clock inputs)
 ES8388 data out ────────────────────────────────────► controller B data-in
```

Why two controllers: the two mics already occupy both slots of one I2S data line, and the ES8388 has its own data-out pin. One controller reads one data-in line, so the contact codec needs its own controller, listening to the same clock lines.

Routing the clock to controller B (internally through the GPIO matrix, or with an external jumper from the BCLK/WS output pins to B's clock-input pins) needs confirmation in the P4 Technical Reference Manual. Plan for an external jumper on the devkit if internal routing is not possible, and put the connection on the custom board layout.

### 3.3 Sample rate

The lab expects 16 kHz and has said higher rates can be considered.

**Concern:** I believe the ICS-43434 datasheet specifies a sample-rate range starting well above 16 kHz (roughly 23 kHz to 51 kHz, but verify). If so, 16 kHz is outside the mic's specified range, even if the old unit worked at that rate.

**Recommendation:** run the whole audio path at **48 kHz** and make 16 kHz a derived output.

| Item | 48 kHz native | 16 kHz native |
|---|---|---|
| MCLK (256 x fs) | 12.288 MHz | 4.096 MHz |
| BCLK (64 x fs, 32-bit slots) | 3.072 MHz | 1.024 MHz |
| ICS-43434 within spec | Yes (verify) | Possibly not |
| Conversion to 16 kHz | Exact 3:1 decimation | None needed |
| Data rate (2 mics 32-bit + contact 16-bit mono) | about 0.48 MB/s, about 1.7 GB/hour | about 0.16 MB/s, about 0.58 GB/hour |

- Produce 16 kHz files offline with a proper anti-alias low-pass and decimate (for example, `tools/make_16k.py`). Do not just drop samples.
- If the datasheet confirms 16 kHz is in spec and storage matters more than headroom, keep `AUDIO_RATE` as a build-time config and run 16 kHz natively.
- Store mic samples as 24-bit PCM (they are 24-bit data in 32-bit slots), or keep 32-bit containers for simplicity. Contact audio stays 16-bit mono.
- Ring buffer sizing at 48 kHz: 4 seconds of audio is about 2 MB, which is small compared to PSRAM.

### 3.4 Starting the two controllers

The clocks run continuously, so each controller begins capturing at the next frame boundary after it is enabled. The two streams may therefore start a sample or two apart.

- Enable both controllers back to back, from the same task.
- Measure the offset once with a click or clap that all three channels hear. At 48 kHz one sample is about 21 µs.
- Store the measured offset (in samples) as a constant and apply it in firmware. Because the clock is shared, the offset stays constant for the whole session, which means there is no drift to correct.
- Re-measure after any hardware change, and log the offset in each file header or event log.

### 3.5 Master timeline

| Stream | How it is timed |
|---|---|
| Mics (controller A) | Sample count divided by sample rate is the master timeline |
| Contact (controller B) | Same timeline, shifted by the measured start offset |
| Video | Stamped with `esp_timer_get_time()` on arrival, then converted onto the audio timeline |

To convert video timestamps: at each audio block, record the pair (audio sample count, `esp_timer` time). Any video timestamp then maps to a position on the audio timeline. The muxer places each frame by that position, not by when it reached the SD card.

Why audio is the master: the audio crystal and the CPU clock run at slightly different rates, so over hours they drift apart. Anchoring to the sample count means audio never drifts against itself, and video gets corrected against it.

Fixed offsets to calibrate once (clap or LED-plus-click test):
- Audio is stamped when a DMA block completes, not when its first sample was taken.
- Video is stamped after exposure and readout.

Pause does not break sync: blanked audio and black frames carry normal timestamps.

### 3.6 Contact board power

The ES8388 contact board has no reset pin, and the old guide traces its stalled-start problem to residual charge after a fast power cycle. A reset GPIO cannot fix that, so:

- Put a **GPIO-controlled power switch** (load switch or LDO enable) on the contact board supply.
- Add a **bleed resistor** so the supply drains quickly when switched off.
- Firmware power-cycles the board during boot recovery and mid-session recovery (E301, E311, E313), with a minimum off time long enough to drain it (set from measurement).
- Port the old firmware's working ES8388 register init sequence first. Check whether `esp_codec_dev` supports the chip before relying on it.
- Do not use the contact board until MCLK is running and stable.

### 3.7 Channel pause blanking

All three channels (mic L, mic R, contact) are zeroed by the same gate while paused. See section 6.

---

## 4. Time, naming, and files

### 4.1 Without an RTC

Everything in section 3 uses relative time, so sync between channels and between audio and video is unaffected by having no RTC. What is lost is the wall-clock time of each session. `esp_timer` restarts at zero on every boot.

| Item | With RTC | Without RTC |
|---|---|---|
| Channel and audio/video sync | Unchanged | Unchanged |
| Time within a session | Relative | Relative |
| Date and time of a session | From RTC | Only if BLE-synced since boot, otherwise unknown |
| File names | Time plus counter | Counter scanned from the card |
| Filesystem timestamps | Correct | Wrong unless synced |

Handling it:
1. **BLE time sync.** When a phone connects it writes the current time. The firmware stores an offset (wall time minus `esp_timer`). It is lost at power-off, so a sync is needed after every boot.
2. **Name files by scanning the card.** On boot, find the highest existing session ID and start from the next one. This fixes the old overwrite bug.
3. **Log time since boot** for every session, so wall times can be reconstructed later from a lab log or a known sync event.
4. **Show it on the OLED** (`Time not set`, screen 5) and mark each session's time as valid or invalid in the log (E602).
5. **Never block recording** because the time is unknown.

If the lab needs reliable absolute timestamps, add an RTC. A coin cell is a swallowing risk on an infant-worn device, so a supercapacitor or a fixed internal cell needs a safety review.

### 4.2 File naming

The old docs show two naming schemes (`mic_0001.wav` and `CT0001.WAV` in one, `<prefix>S<letter>.WAV` in the guide). Confirm which one the lab's analysis scripts expect.

Use **one shared session ID** for every file in a session, so files always pair up even if one fails to open:

| File | Contents |
|---|---|
| `<ID>_MIC.WAV` | Mics, 2 channels (left and right) |
| `<ID>_CT.WAV` | Contact mic, mono |
| `<ID>_VID.<ext>` | Video (only if the camera started) |

- Segments after a recovery add a letter: `<ID>_MIC_B.WAV`, etc.
- `<ID>` is a session counter found by scanning the card, optionally prefixed with the date when the time is valid.
- If the lab needs the old 8.3 names, keep them but still use one shared counter. Long names need FAT long-file-name support enabled.
- Never open an existing file for writing (E211).
- Other files: `rec_event.txt` (event log, appended), and a per-session header or sidecar with the measured start offset, sample rate, and time validity.

---

## 5. State machine

### 5.1 States

| State | What is happening |
|---|---|
| **BOOT** | Initialize peripherals, power up the contact board, mount SD, read RTC, check codec and camera. Goes to IDLE or ERROR. |
| **IDLE** | Not recording. The firmware owns the SD card, unless a USB host is attached, in which case the card is exported to the host (section 16). |
| **STARTING** | Open files and start capture. The firmware must own the card first (a start is refused while a USB host holds it, E508). Inputs are queued or ignored. |
| **RECORDING / ACTIVE** | Live audio and video are written. |
| **RECORDING / PAUSED** | Capture keeps running, but all audio channels write silence and video writes black frames. |
| **STOPPING** | Drain buffers, finalize files, return the SD card to USB. Inputs are ignored. |
| **ERROR** | Fatal fault. Shows the code, logs it, waits for a long press or reset. |

PAUSED is a sub-state of RECORDING, not a separate top-level state. Pausing does not close files, stop capture, or create a new segment.

### 5.2 Transitions

| From | Event | To | Notes |
|---|---|---|---|
| BOOT | init OK | IDLE | |
| BOOT | init fail | ERROR | Log the cause |
| IDLE | record button (long press) or BLE start | STARTING | |
| IDLE | privacy button | IDLE | Arms or clears the pause that the next recording starts with |
| IDLE | record button or BLE start, USB host holds the card | IDLE | Refused (E508). Allowed again after the host ejects the drive or the cable is unplugged |
| IDLE | USB host attached | IDLE | Unmount the filesystem and export the card (card owner becomes USB_HOST) |
| IDLE | USB host detached or drive ejected | IDLE | Remove the medium from the host, remount the filesystem, check it (E210), card owner becomes FIRMWARE |
| ACTIVE or PAUSED | USB host attached | same state | The card is not exported while recording. It is exported after STOPPING if the host is still attached |
| STARTING | files and capture ready | RECORDING / ACTIVE | Or PAUSED if pause was armed before start |
| STARTING | fail, retries left | IDLE | Show the reason, count the failure |
| STARTING | fail, retries exhausted | ERROR | |
| ACTIVE | privacy button or BLE pause | PAUSED | Takes effect at the next block boundary |
| PAUSED | privacy button or BLE resume | ACTIVE | |
| ACTIVE or PAUSED | stall or overrun | same state | Recover internally, pause flag untouched |
| ACTIVE or PAUSED | record button or BLE stop | STOPPING | |
| ACTIVE or PAUSED | fatal error | STOPPING, then ERROR | Save what can be saved |
| STOPPING | files closed, SD released | IDLE | Shows "Saved" |
| ERROR | record button (long press) or reset | BOOT | Hardware faults will re-trigger, which is correct |

### 5.3 Input rules

How to read this table: it says what each input does in each state. Every input becomes an event in the same queue, so a button press and a BLE command are handled identically.

The two buttons:
- **Record button:** acts when held for 500 ms (`EVT_LONG_PRESS`), while still held. A shorter press does nothing, so a bump cannot end a recording.
- **Privacy button:** acts as soon as it is pressed (`EVT_SHORT_PRESS`), so blanking starts with the least delay.

| Input | IDLE | STARTING / STOPPING | ACTIVE | PAUSED |
|---|---|---|---|---|
| Record button (long press) | Start | Ignore (or queue) | Stop | Stop |
| Privacy button | Arm or clear pause | Ignore (or queue) | Pause | Resume |
| BLE start | Start | Ignore | Nothing | Nothing |
| BLE stop | Nothing | Ignore | Stop | Stop |
| BLE pause | Nothing | Ignore | Pause | Nothing |
| BLE resume | Nothing | Ignore | Nothing | Resume |

Also: BOOT holds button and BLE input (up to 4 events) and applies it once boot is done, so a privacy press during warm-up arms the pause. ERROR accepts only the record button, which clears the error and returns to BOOT.

- BLE uses **explicit** pause and resume commands, never a toggle. Repeating an explicit command is harmless, while a repeated toggle can leave the phone and device disagreeing. Only the physical privacy button toggles, because the user can see the OLED.
- Stop works from PAUSED, so a user never has to resume just to end a session.
- STARTING and STOPPING ignore input because files are opening or closing. A reasonable middle path: queue only a stop that arrives during STARTING, and ignore everything else.
- Ignore repeated BLE signals within about 500 ms.
- A start request (long press or BLE start) while a USB host holds the card is refused with E508 and the state stays IDLE.
- Allow starting in the paused state: the privacy button (or BLE pause) in IDLE arms the pause flag, so the first frame of the next recording is already blank. The pause clears when a session ends, so every recording ends with privacy off.

### 5.4 Internal structure

```
RECORDING
 ├─ ACTIVE / PAUSED     (user visible, changed only by button or BLE)
 └─ recovering (bool)   (internal, changed only by the recovery handler)

IDLE
 └─ card_owner = FIRMWARE | USB_HOST   (changed only by storage, on USB attach, detach or eject)
```

While `recovering` is true, button and BLE events are **queued**, then processed after recovery ends.

### 5.5 Skeleton

```c
typedef enum { ST_BOOT, ST_IDLE, ST_STARTING, ST_RECORDING, ST_STOPPING, ST_ERROR } state_t;

typedef struct {
    state_t     state;
    atomic_bool paused;      // read directly by the capture gate, never via the queue
    bool        recovering;  // internal to RECORDING
    uint8_t     segment;     // 0 = 'A', 1 = 'B', ...
    uint8_t     stall_count;
} app_t;
```

---

## 6. Pause behavior

When paused, every channel is blanked **before** data enters the ring buffers:

| Channel | While paused |
|---|---|
| Mic L and Mic R | Zeros of the same length |
| Contact mic | Zeros of the same length (fixes the old firmware, which kept recording it) |
| Video | A pre-made black frame is fed to the encoder |

Rules:

- **Timestamps never stop.** Blanked data carries normal timestamps, so sync is preserved and files have no gaps.
- **Blank before the encoder, not after.** Encoded output from a real frame already contains the image.
- **Block boundary.** The flag takes effect at the next block boundary. Anything already queued or sitting in the encoder from before the press is discarded or blanked.
- **Raw capture buffers.** The DMA and ISP write live data into their own capture buffers before the gate. Those are volatile and overwritten continuously. The rule is that nothing past the gate (ring buffers, encoder output, writer, SD card) contains live content while paused.
- **Both audio controllers use the same gate and the same flag.** A restart of either one must not produce live data while paused.
- **Verify it.** Record while paused in a loud, bright, moving scene and check that all audio is exactly zero and all video frames are uniformly black. Toggle repeatedly and check the transitions.

---

## 7. Stall and overrun handling

Stalls and overruns are **events inside RECORDING**, not states. They never change ACTIVE or PAUSED.

- **Overrun:** a ring buffer filled because the writer could not drain it (usually an SD latency spike).
- **Stall:** no forward progress for too long (writer, either audio controller, or camera), detected by per-task heartbeats.

### 7.1 Escalation ladder

| Level | Trigger | Response |
|---|---|---|
| 1 | Minor overrun | Drop per policy, write silence or a gap marker so the timeline stays aligned, log it |
| 2 | Repeated overruns | Reduce load (lower video fps), set `degraded`, log it |
| 3 | Stall | Restart only the stuck task, mark a discontinuity |
| 4 | Stall recurs | Close the segment, open a new one (letter A to B), same session |
| 5 | Fatal | STOPPING, then ERROR |

**Drop policy:** drop video frames first, audio last. When audio is lost, write silence of the exact missing length so channels stay aligned.

**Audio restart caution:** restarting one I2S controller changes the start offset between the two audio streams. After any restart of controller A or B, either restart both together and re-apply the calibrated offset, or roll to a new segment and record the new offset.

### 7.2 ACTIVE vs PAUSED

| | ACTIVE | PAUSED |
|---|---|---|
| Data lost in an overrun | Live content | Blank data only |
| Pause flag during recovery | OFF, unchanged | ON, unchanged |
| First output after a task restart | Live data | Blank data |
| Likelihood of overrun | Higher | Lower (black frames encode tiny) |
| OLED afterward | Recording | Paused |

**Critical rule:** a restarted capture task must read the pause flag **before** producing its first block or frame, so it comes up blanked if paused. Recovery code never writes the pause flag.

### 7.3 Recovery handler

```c
static void on_stall(app_t *a, stall_info_t *info)
{
    log_event("stall", info, atomic_load(&a->paused));

    if (++a->stall_count > MAX_STALLS) {
        a->state = ST_STOPPING;
        post_event(EVT_FATAL);
        return;
    }

    a->recovering = true;
    stop_capture_tasks();
    // do NOT touch a->paused here

    if (a->stall_count >= SEGMENT_ROLL_THRESHOLD) {
        close_segment(a->segment);
        a->segment++;
        open_segment(a->segment);
    }

    start_capture_tasks();   // tasks read a->paused before first output
    a->recovering = false;
    drain_queued_events(a);
}
```

---

## 8. OLED screens

Assumes a 128x64 SSD1306 at I2C address 0x3C. Confirm for your module.

| # | Screen | When | Line 1 | Line 2 |
|---|---|---|---|---|
| 1 | Boot | Power-on, about 1.5 s | `Boot` | Reset reason (`POWERON`, `PANIC`, `BROWNOUT`, ...) |
| 2 | Init progress | BOOT | `Starting...` | Current step (`codec init`, `camera init`, `BLE init`) |
| 3 | No SD card | Card missing | `No SD card` | `Insert card` |
| 4 | SD error | Mount fails | `SD error` | `mount failed` / `not FAT32` |
| 5 | Time not set | No valid time | `Ready` | `Time not set` |
| 6 | Ready | IDLE | `Ready` | Rotating hint (`HOLD REC TO START`, `TIME NOT SET`, last error). `PRIVACY ON` with pause bars while a pause is armed |
| 7 | Starting | STARTING | `Starting...` | |
| 8 | Recording | ACTIVE | `HH:MM:SS` | `Recording` |
| 9 | Paused | PAUSED | `HH:MM:SS` | `Paused` |
| 10 | Saving | STOPPING | `Saving...` | `Do not remove` |
| 11 | Saved | After STOPPING, a few seconds | `Saved` | Duration and session ID |
| 12 | Start failed | STARTING fails | `Start failed` | Reason |
| 13 | Fatal error | ERROR | `E<code>` | Short reason, `Hold to clear` |
| 14 | USB mode | IDLE, host holds the card | `USB MODE` | `DRIVE MOUNTED` |
| 15 | Start blocked | IDLE, start refused (E508) | `E508` | `EJECT TO RECORD` (shown for a few seconds, then screen 14) |

**Overlays** (small icons in a corner of screens 6, 8, 9; the pause bars also appear on screen 6 while a pause is armed): BLE connected, warning marker `!` after an overrun or stall, degraded marker, low battery.

Design notes:

- Make Recording and Paused unmistakably different: an inverted banner or different icons (filled dot vs `||`), not just a changed word.
- Draw from the **same atomic flag** that gates the data, never a separate copy.
- Update once per second for the timer, immediately on any state change.
- Dim or turn off the screen after some idle time to limit OLED burn-in. Keep it on while recording.
- Initialize the display before STARTING proceeds, and log if it fails.
- Consider a dedicated recording LED that does not depend on the OLED or display firmware, for consent and visibility.

---

## 9. Error code system

**Format:** `E` + category digit + two-digit item, for example `E204`. The first digit is the subsystem, not the state, because the same fault can occur in several states. Never reuse a retired number.

| Range | Category |
|---|---|
| E1xx | System / boot |
| E2xx | Storage (SD, filesystem) |
| E3xx | Audio (mics, contact codec, I2S) |
| E4xx | Video (camera, encoder) |
| E5xx | Connectivity (BLE, radio, USB) |
| E6xx | Input / display / clock |
| E7xx | Pipeline / runtime |
| E8xx | Power |
| E9xx | Internal firmware |

**Severity (S column)**

| Code | Meaning |
|---|---|
| I | Info: log only |
| W | Warning: keep going, show `!`, log |
| R | Recoverable: auto-recover, possibly dropping data, then continue |
| F | Fatal: go to ERROR (via the stop sequence if recording) |

**Where column:** BOOT, IDLE, STRT (starting), ACT (recording active), PAU (recording paused), STOP (finalizing, the transient step between recording and idle).

`*` after a name means the code is new and was not in the old docs.

**Applies to every code:** log it with the timestamp, state, pause flag, and relevant counters. Errors in ACT or PAU **never change the pause flag**.

---

## 10. Error tables

### E1xx: System / boot

| Code | Name | Where | Trigger | S | Action |
|---|---|---|---|---|---|
| E101 | Reset: panic | BOOT | Reset reason PANIC | W | Show reason, log. 3 abnormal resets in a row, then ERROR |
| E102 | Reset: watchdog | BOOT | INT_WDT / TASK_WDT / WDT reset | W | Same as E101. Log last known task and state if saved |
| E103 | Reset: brownout | BOOT | BROWNOUT reset | W | Check battery and power. Repeats, see E801 |
| E104 | Reset: other | BOOT | SDIO / UNKNOWN / DEEPSLEEP | I | Log only |
| E110 | PSRAM init failed* | BOOT | PSRAM not detected or memory test fails | F | ERROR. Cannot buffer video or audio |
| E111 | Config corrupt* | BOOT | Saved settings (NVS) invalid | W | Load defaults, log |
| E112 | Self-test failed* | BOOT | Boot checks fail | F | ERROR with the failing check in the log |

### E2xx: Storage

| Code | Name | Where | Trigger | S | Action |
|---|---|---|---|---|---|
| E201 | No SD card | BOOT, IDLE | No card, or removed while idle | W | Show `No SD card`, repeat every about 3 s, recording locked |
| E202 | SD init failed | BOOT, STRT | SDMMC controller will not start | R | Retry 3 times, then ERROR |
| E203 | SD mount failed | BOOT, STRT | Card detected but filesystem unreadable or not FAT32 | W | Recording locked. Never auto-format |
| E204 | SD not ready | STRT | Card not handed back from USB in time | R | Wait and retry (2 s, up to 3 times), then count as a start failure |
| E205 | Card removed during recording* | ACT, PAU, STOP | Card disappears mid-session | F | Stop, close what is possible, ERROR, note data at risk in the log |
| E206 | SD low / full* | IDLE, STRT, ACT, PAU | Free space below warning or minimum | W / F | Warn in IDLE. Refuse to start at minimum. During recording, stop gracefully at minimum |
| E207 | SD write error | ACT, PAU | Write, flush, or seek fails | R | Retry once. Repeats, roll to a new segment. Persistent, fatal |
| E208 | File open/create failed | STRT, ACT, PAU | Cannot create a session or segment file | R | Retry. At start, count as a start failure. Mid-session, try the next segment |
| E209 | Slow write detected* | ACT, PAU | A single write exceeds the latency threshold | W | Log latency and buffer fill. Feeds E701 and E702 |
| E210 | Filesystem errors found* | BOOT, IDLE | Mount works but checks show corruption, including after a USB host detached without ejecting | W | Never auto-repair or format. Warn the operator |
| E211 | Filename collision* | STRT | Target file already exists | R | **Never overwrite.** Take the next free ID. If none, fail the start |
| E212 | Card write-protected* | STRT | Card is read-only | W | Recording locked, show `Card locked` |
| E213 | Finalize failed* | STOP | Closing files or writing the container index fails | W | Keep data written so far, mark the session `incomplete`, go to IDLE |

### E3xx: Audio

Channel names used in logs: `MIC_L`, `MIC_R`, `CONTACT`.

| Code | Name | Where | Trigger | S | Action |
|---|---|---|---|---|---|
| E301 | Contact codec not found | BOOT | ES8388 does not ACK on I2C after retries | F | **Power-cycle the contact board via its power switch** (respect the bleed time), retry 3 times, then ERROR |
| E302 | Codec retry | BOOT | ES8388 init needed extra attempts | I | Log the count and register |
| E303 | Audio start failed | STRT | Either I2S controller, MCLK, or the codec will not start | R | Retry, then count as a start failure. Log which part failed |
| E304 | Audio read failed | ACT, PAU | I2S read error on either controller | R | Restart the audio path per section 7.1, keep the pause flag, log a discontinuity |
| E305 | Audio DMA overrun* | ACT, PAU | DMA blocks missed | R | Fill the gap with silence of exact length so channels stay aligned |
| E306 | Audio stalled | ACT, PAU | No audio blocks within the stall timeout | R | Restart the audio path, new segment if repeated |
| E307 | Channel dead* | ACT | One channel (`MIC_L`, `MIC_R`, `CONTACT`) reads constant or zero for N seconds while live. Not checked in PAU | W | Log which channel. Likely a wiring, mic, or contact-board problem |
| E308 | Channel clipping* | ACT | Signal saturates repeatedly, most likely `CONTACT` | W | Log it. May need a gain change in the ES8388 settings |
| E309 | Channel slip* | ACT, PAU | Slot misalignment, or sample-clock loss on either controller | R | Restart audio, roll to a new segment, log the time |
| E310 | Audio alloc failed | STRT, ACT, PAU | Buffer or heap allocation fails | R | Retry at start. Mid-session, see E903 |
| E311 | Contact codec lost mid-session* | ACT, PAU | I2C health check or data stream from the ES8388 fails | R | Power-cycle the board via the switch, re-init, new segment. Failure, F |
| E312 | Stream drift or offset out of limits* | ACT, PAU | Sample counts of controller A and B diverge beyond the threshold, or the offset differs from the calibrated value | W | Log it. Roll a new segment and re-measure the offset. Persistent, treat as E309 |
| E313 | Contact board power fault* | BOOT, STRT, ACT, PAU | Power switch does not restore the rail, or power-good fails | R | Retry the power cycle. Failure at boot or start, F. Mid-session, continue without the contact channel (write silence, log it) |

### E4xx: Video

Whether video is required is a config choice (`REQUIRE_VIDEO`). The old unit kept recording audio when the camera failed, so the default below follows that.

| Code | Name | Where | Trigger | S | Action |
|---|---|---|---|---|---|
| E401 | Camera not found* | BOOT | Sensor does not respond on its control bus | W | Mark video unavailable, show `!`. If `REQUIRE_VIDEO`, F |
| E402 | Camera start failed | STRT | CSI/ISP/encoder will not start | R | Retry once, then continue audio-only (or fail if `REQUIRE_VIDEO`), log it |
| E403 | Frame timeout* | ACT, PAU | No frames within the timeout | R | Restart the camera pipeline, leave audio alone |
| E404 | Encoder error* | ACT, PAU | Encode fails | R | Drop the frame, restart the encoder if repeated |
| E405 | Video buffer overrun | ACT, PAU | Video ring buffer full | R | Drop video frames before audio |
| E406 | Blank-frame fault* | PAU | Black frame cannot be produced or fed to the encoder | R | **Fail closed:** drop video frames entirely until fixed. Never fall back to live frames |

### E5xx: Connectivity

| Code | Name | Where | Trigger | S | Action |
|---|---|---|---|---|---|
| E501 | Radio init failed* | BOOT | ESP-Hosted link to the C6 does not come up | W | Button control still works. Retry in the background |
| E502 | Radio lost* | any | Link to the C6 drops | W | Reconnect. Physical button unaffected |
| E503 | Bad BLE command* | any | Malformed or out-of-range command | I | Ignore and log |
| E504 | Time sync invalid* | any | BLE time value implausible | W | Reject it, keep the previous time source |
| E505 | USB init failed* | BOOT, IDLE | USB mass storage does not start | W | Recording works. Warn that files can only be retrieved by removing the card |
| E506 | USB handoff timeout | STRT, STOP | SD ownership does not switch within the limit | R | Wait for the explicit handshake, retry. A bare timing race is not a hardware failure |
| E507 | USB recovery toggle | IDLE, STRT | After 3 failed starts, USB is dropped and re-presented | I | Log it. Drive flicker on the computer is expected |
| E508 | Recording blocked by USB host* | IDLE | Start requested while a USB host holds the card | I | Ignore the start and show `EJECT TO RECORD`. Allowed again after the host ejects the drive or the cable is unplugged |

### E6xx: Input / display / clock

| Code | Name | Where | Trigger | S | Action |
|---|---|---|---|---|---|
| E601 | RTC not found* | BOOT | No RTC on I2C (only if an RTC is fitted) | W | Use scanned-counter naming, log it |
| E602 | Time not valid* | BOOT, IDLE | No RTC, oscillator-stop flag set, no BLE sync since boot, or implausible date | W | Show `Time not set`, allow recording, mark the session time as invalid |
| E610 | OLED init failed | BOOT | Display does not respond | W | Recording still allowed. Rely on the indicator LED if present, log it |
| E611 | OLED update failed | any | Display write errors at runtime | W | Keep recording, retry, log it |
| E620 | Button stuck* | any | Pressed for over 10 s | W | Ignore the button until released. BLE still works |
| E621 | Input queue full* | any | Event queue overflow | W | Drop the oldest non-critical event. Never drop STOP |

### E7xx: Pipeline / runtime

| Code | Name | Where | Trigger | S | Action |
|---|---|---|---|---|---|
| E701 | Ring buffer overrun | ACT, PAU | Buffer full after an SD latency spike | R | Drop per policy (video first), insert silence, log the gap |
| E702 | Repeated overruns | ACT, PAU | N overruns within a window | W | Set `degraded` (reduce video fps), log it |
| E703 | Task stall | ACT, PAU | Heartbeat missed | R | Restart only the stuck task. It checks the pause flag before its first output |
| E704 | Restart limit | ACT, PAU | Segment-roll limit reached | F | STOPPING, then ERROR. Power-cycle and reseat the card |
| E705 | Timestamp discontinuity* | ACT, PAU | Timestamps go backwards or jump | W | Log it, mark the affected range |
| E706 | Audio/video sync drift* | ACT, PAU | Audio/video offset exceeds the threshold | W | Log it. Persistent, roll a new segment |
| E707 | Muxer error* | ACT, PAU | Container write fails | R | Retry, then new segment, then F |
| E708 | Pause gate fault* | ACT, PAU | Pause flag unreadable or inconsistent with the OLED state | W | **Fail closed:** blank all output until verified, show `Paused` |

### E8xx: Power

| Code | Name | Where | Trigger | S | Action |
|---|---|---|---|---|---|
| E801 | Supply dip* | any | Voltage briefly below threshold without a reset | W | Log it. Likely a camera-start or radio inrush problem |
| E802 | Low battery* | IDLE, ACT, PAU | Below the warning level | W | Show the warning, log it |
| E803 | Critical battery* | ACT, PAU | Below the cutoff level | F | Graceful stop, then power down. Finalizing files has priority |
| E804 | Over-temperature* | any | Temperature above the limit | W / F | Warn, then stop recording at the hard limit. Relevant for a head-worn device |

### E9xx: Internal firmware

| Code | Name | Where | Trigger | S | Action |
|---|---|---|---|---|---|
| E901 | Invalid transition* | any | An event arrives that the current state cannot handle | W | Ignore it and log. Never crash |
| E902 | Unhandled fault* | any | Assertion or unexpected failure | F | ERROR with a stack or last-state dump in the log |
| E903 | Out of memory* | any | Heap or PSRAM allocation fails at runtime | R / F | Free optional buffers and retry. At STRT, fail the start. Mid-session, escalate |
| E904 | Task creation failed* | BOOT, STRT | FreeRTOS task cannot be created | F | ERROR |

---

## 11. Codes possible per state

| State | Codes |
|---|---|
| BOOT | E1xx, E201 to E203, E210, E301, E302, E313, E401, E501, E505, E601, E602, E610, E904 |
| IDLE | E201, E203, E206, E210, E505, E506, E507, E508, E602, E611, E620, E802 |
| STARTING | E202 to E204, E206, E208, E211, E212, E303, E310, E313, E402, E506, E507, E903, E904 |
| ACTIVE | E205 to E209, E304 to E313, E402 to E405, E701 to E708, E801 to E804 |
| PAUSED | Same as ACTIVE, except E307 and E308 (silence and blank data are expected), plus E406 |
| STOPPING | E205, E206, E213, E506, E707, E803 |

---

## 12. Escalation rules

- **Start failures:** 3 in a row triggers the recovery sequence (re-mount the SD card, toggle USB, power-cycle the contact board). If that also fails, ERROR.
- **Recoverable errors in a session:** a recovery counter that resets only on a clean stop. Too many R events within a window, or hitting E704, becomes F. This is stricter than the old unit, which only stopped after 26 segments.
- **Fail closed:** any fault in the blanking path (E406, E708) blanks output instead of letting live data through. In PAUSED, error handling never writes the pause flag.
- **Leaving ERROR:** a long press clears it and returns to BOOT.
- **No automatic formatting.** The old guide notes that cards can be formatted under some recovery conditions. For research data, rule that out entirely.
- **Card returned by a USB host:** if the remount fails (E203) or finds problems (E210), keep recording locked, show the error, and never repair or format. The operator copies the data off and decides.

---

## 13. Log and display formats

**OLED:** line 1 is `E204`, line 2 is a short plain-language name (max 16 characters), for example `SD not ready`. A small `!` marks W and R events during recording. F errors show the code plus `Hold to clear`.

**Log line:**

```
t=00:12:34 state=ACT paused=0 E306 audio stalled seg=B ring=87% sd_lat=412ms
```

Log every state transition and every pause and resume with a timestamp. Log boot reason codes. Log the sample rate, the measured start offset between audio controllers, and whether each session's wall-clock time was valid.

While a USB host owns the card, log lines cannot be written to `rec_event.txt`. They are kept in a RAM buffer and flushed to the file after the card is remounted. If the buffer fills, the oldest lines are dropped and one `log lines dropped` line is written.

---

## 14. Old bugs and how this design avoids them

| Old issue | Fix in this design |
|---|---|
| #1 Silent file overwrite across power cycles | Scan the card for the highest existing session ID. Never truncate existing files (E211) |
| #2 Button press lost during stall recovery | Recovery stays inside RECORDING. Inputs are queued while `recovering` |
| #2b Auto-restart silently un-pauses | Recovery never writes the pause flag. Restarted tasks come up blanked |
| #3 Contact mic not muted during pause | One gate in front of the ring buffers covers every channel |
| #4 SD/USB handoff race | Explicit SD owner (FIRMWARE or USB_HOST) with a handshake and one mutex (E204, E506, E508), see section 16 |
| Codec needs a 10 s wait between power cycles | GPIO power switch plus bleed resistor on the contact board, firmware-controlled (section 3.6) |
| Separate clocks for the two audio paths | P4 drives MCLK, BCLK, and WS to both, so the streams cannot drift apart |
| Stall cause never found | Log flag state, buffer fill, and SD latency with every event, and move SD access to a single writer task |

---

## 15. Open items to verify

| # | Item | Why it matters |
|---|---|---|
| 1 | ICS-43434 supported sample-rate range | Decides 48 kHz native with 16 kHz derived, or 16 kHz native |
| 2 | P4 I2S controller count and clock routing between controllers (GPIO matrix or external jumper) | The whole shared-clock plan depends on it |
| 3 | ES8388 MCLK pin and required MCLK ratio on the contact board connector | MCLK must be exposed and driven by the P4 |
| 4 | Whether `esp_codec_dev` supports the ES8388, or port the old init sequence | Saves bring-up time |
| 5 | Residual-charge drain time of the contact board supply | Sets the power-off time and bleed resistor value |
| 6 | Which file names and formats the lab's analysis scripts expect | Avoids breaking their pipeline |
| 7 | Whether absolute timestamps are required (RTC or BLE sync only) | Decides whether to add an RTC |
| 8 | `REQUIRE_VIDEO` default | Decides whether a camera failure blocks recording |
| 9 | Stall timeout, overrun thresholds, `MAX_STALLS`, `SEGMENT_ROLL_THRESHOLD`, low-space limit | Set from devkit measurements |
| 10 | Measured start offset between the two I2S controllers | Calibrate with a click test |
| 11 | Which USB port on the devkit is native and High-speed, and whether the devkit has VBUS sensing | The top USB-C appears to be a UART bridge. Check the schematic for the 4-pin USB header and the DM/DP pins |
| 12 | High-speed USB port and VBUS sense circuit on the custom board | Full-speed copying would be very slow for hour-long recordings (section 16.3) |
| 13 | esp_tinyusb version (the sd_card example pins 2.2.x, newer releases are 3.x) | The device event and configuration API differs between major versions. Pick one and stay on it |
| 14 | How to detect a host eject (SCSI start/stop unit) in the TinyUSB MSC callbacks | Lets recording resume while the cable is still attached |
| 15 | Behavior when the laptop pulls the cable without ejecting after writing | Measure what the remount reports (E210) and what the lab procedure should say |
| 16 | Whether the lab later wants `USB_EXPORT_READ_ONLY` | Current decision is read-write export (section 16.7) |

---

## 16. USB mass storage (SD card reader mode)

### 16.1 Requirement

When the device is idle and plugged into a laptop, it behaves like an SD card reader. The laptop sees the card as a drive and can read, copy, write, and delete files (read-write export, section 16.7). Recording is not possible while the laptop holds the card.

### 16.2 How it works

USB mass storage does not share files. It gives the laptop the card's raw sectors, and the laptop mounts the FAT filesystem itself. If the firmware also had the filesystem mounted, both sides would write to the same disk and corrupt it. So the card has exactly one owner at a time.

`esp_tinyusb` provides the mass storage class with SD/MMC as the storage medium, so the firmware supplies the ownership logic and the handoff, not the USB protocol.

### 16.3 Hardware requirements (custom board)

| Item | Requirement |
|---|---|
| USB data port | A dedicated connector wired to the P4's USB pins, separate from the UART or debug connection |
| Speed | Use the High-speed port. `esp_tinyusb` selects High-speed automatically when the hardware supports it. Full-speed gives roughly 1 MB/s in practice (an estimate, not a measurement), so copying an hour of 8 Mbps video (about 3.6 GB) would take about an hour. High-speed is limited by the SD card instead |
| VBUS sense | Required for a self-powered device. The valid VBUS range is 4.40 to 5.25 V. ESP pins are not 5 V tolerant, so use a resistor divider (its output should be at least 0.75 x Vdd at 4.4 V) or a comparator with hysteresis. TinyUSB uses this signal for attach and detach events, so it must be correct |
| Protection | ESD protection on D+ and D-, and the standard CC resistors on a USB-C device port |
| Debug access | Keep a UART or separate debug connection, so the device can be flashed and logged while USB is in use |
| Power | Decide whether VBUS from the laptop powers the device in idle, and how that interacts with the battery |

### 16.4 Card ownership

| Owner | Meaning | Who can touch the card |
|---|---|---|
| NONE | No card present | Nobody |
| FIRMWARE | Filesystem mounted | Recording, the logger, filename scanning |
| USB_HOST | Filesystem unmounted, raw sectors exported | Only the USB mass storage callbacks |

Interface sketch for `storage`:

```c
typedef enum { CARD_NONE, CARD_FIRMWARE, CARD_USB_HOST } card_owner_t;

esp_err_t    storage_mount_fs(void);      // owner becomes FIRMWARE
esp_err_t    storage_unmount_fs(void);    // flush and unmount, fails if any file is open
esp_err_t    storage_export_usb(void);    // owner becomes USB_HOST, only if the filesystem is unmounted
esp_err_t    storage_unexport_usb(void);  // remove the medium from the host
card_owner_t storage_owner(void);
```

Rules:
- All ownership changes go through one mutex.
- Export is refused while any file is open.
- The `usb_msc` callbacks read and write sectors only while the owner is USB_HOST. Otherwise they report "medium not present".
- The recorder and logger check the owner before touching the card, and treat anything other than FIRMWARE as E204 (not ready).

### 16.5 Behavior

| Situation | What happens |
|---|---|
| Cable plugged in while idle | Unmount, export the card, OLED shows `USB MODE` |
| Start requested while the host holds the card | Refused with E508, OLED shows `EJECT TO RECORD`, state stays IDLE |
| Host ejects the drive (cable still attached) | Remount the filesystem, recording is allowed again, the host sees no medium |
| Cable unplugged | Remount the filesystem, return to READY |
| Cable plugged in during a recording | Recording continues. The card is not exported and the host sees no medium. After STOPPING, the card is exported if the host is still attached |

Recording is refused while the host holds the card, because the host often has unwritten changes cached, and taking the card away mid-write can corrupt it. The old unit let you start anyway and the drive vanished.

The USB stack stays running during recording and simply reports "medium not present". It is not torn down and restarted, since that makes operating systems glitch.

### 16.6 Handoff sequences

**To the host** (after STOPPING with a host attached, or when a cable is plugged in while idle):

1. Make sure no file is open (everything closed and synced).
2. Flush buffered log lines to `rec_event.txt`.
3. Unmount the filesystem.
4. Set the owner to USB_HOST and report the medium present.
5. OLED shows `USB MODE`.

**Back to the firmware** (cable unplugged or drive ejected):

1. Report "medium not present" to the host.
2. Wait for any in-flight sector callbacks to finish (take the mutex).
3. Mount the filesystem. On failure raise E203. Never format.
4. Check the filesystem and free space (E210, E206).
5. Flush buffered log lines.
6. Set the owner to FIRMWARE. OLED shows `READY`.

**Start requested while the owner is USB_HOST:** refuse with E508 and do nothing else.

### 16.7 Read-write export (decision)

The card is exported read-write, so the lab can copy files off, and delete or organize them from the laptop. This has consequences, each with a mitigation:

| Consequence | Mitigation |
|---|---|
| The host can leave the filesystem dirty (cable pulled without ejecting) | Check on remount (E210), warn the operator, never auto-repair or format. Operator procedure: eject before unplugging |
| The host may delete or rename files, including `rec_event.txt` and earlier sessions | Rescan the card for the next free session ID at every start. Never cache the index across a USB session. Recreate the log file if it is missing |
| Operating systems write hidden files (indexes, trash folders) | Ignore files that do not match the session naming pattern when scanning |
| Free space changes while the host owns the card | Recheck free space after every remount (E206) |
| Accidental deletion of recordings | Operator procedure: copy first, then delete. A build-time option `USB_EXPORT_READ_ONLY` (default 0) can switch to read-only export if the lab later wants it. It makes the MSC writable callback report write-protected |

### 16.8 Events and state integration

- `usb_msc` posts `EVT_USB_ATTACHED`, `EVT_USB_DETACHED`, and `EVT_USB_EJECTED`. Attach and detach come from the `esp_tinyusb` device events. Eject comes from the SCSI start/stop unit command in the MSC callbacks.
- `app_state` handles them as in section 5.2 and keeps `card_owner` in the status snapshot, so the display and logger can read it.
- New OLED screens: 14 (`USB MODE`) and 15 (`EJECT TO RECORD`).
- New error code: E508. E204, E505, E506, E507, E203, and E210 cover the failure paths.
- While the card is exported, nothing in the firmware writes to it, including the logger (section 13).

### 16.9 Devkit test plan (bring-up step, before the board layout)

1. Find the native USB port on the devkit. The top USB-C appears to be a UART bridge (the console is on GPIO37 and GPIO38). Check the schematic for the 4-pin `USB` header and the DM/DP pins, and which of them is the High-speed port. You will probably need a breakout cable to a laptop.
2. Run the `esp_video` `image_storage/usb_msc` example, or the ESP-IDF TinyUSB MSC example, with the SD card. Confirm the drive appears and files are readable.
3. Measure the read speed copying a large file, and note whether the link is High-speed or Full-speed.
4. Test the handoff: attach, detach, eject, attach again. Confirm recording would be blocked and the filesystem stays intact.
5. Write a file from the laptop, then pull the cable without ejecting, and see what the remount reports.
6. Settle the `esp_tinyusb` version (the `sd_card` example pins 2.2.x, and newer releases are 3.x with a different configuration API).

### 16.10 Risks

| Risk | Mitigation |
|---|---|
| Both sides touch the card and corrupt it | One mutex, and the owner is checked in every callback and every file operation |
| SD driver access from the USB task and the firmware tasks at once | All card access serialized through `storage` |
| The USB port is Full-speed only | Slow retrieval. Choose the High-speed port before layout |
| No VBUS sense | Attach and detach cannot be detected reliably. Include the circuit on the board |
| Laptop writes leave the card dirty | E210 on remount, an operator procedure, and the optional read-only mode |