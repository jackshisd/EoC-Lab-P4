# Contact mic (ES8388 + MCP6002) bring-up notes

Standalone tester: `contact_mic_test` (ESP-IDF, ESP32-P4). Working neck recordings: 2026-11-17.

## Wiring (final)
| J1 pin | Signal | P4 GPIO |
|---|---|---|
| 1, 3 | GND | GND (both wired) |
| 2 | SCLK / BCLK | 26 |
| 4 | LRCK / WS | 27 |
| 5 | ASDOUT | 32 |
| 6 | MCLK | 23 |
| 7 | CDATA / SDA | 4 (codec-only I2C bus, I2C_NUM_1) |
| 8 | CCLK / SCL | 5 (codec-only I2C bus) |
| 9 | +3.3V | 3V3 |

Board: record only (DSDIN not connected), no I2C pull-ups on the board, CE tied to GND.

## Findings
- **I2C address 0x10.**
- **The mic is on the LEFT ADC channel** (LINPUT1, `ADCCONTROL2 = 0x00`). Right channel is noise floor only. Main project captures mono, left slot.
- **Register sequence from the old mic_capture.c works**: slave mode, 16-bit I2S, MCLK/LRCK = 256 (MCLK 4.096 MHz at 16 kHz, 12.288 MHz at 48 kHz; same register value). Readback matches.
- **The ES8388 disturbs whatever I2C bus it is on while it streams.** With BCLK running, the shared bus dropped to about 60-70% probe success, including the devkit's own ES8311 (0x18). Not wiring: tidier wires, both grounds and unplugging MCLK did not help; unplugging BCLK or the codec's SDA/SCL did.
  - **Fix: the codec gets its own I2C bus** (I2C_NUM_1, GPIO4/5, 20 kHz on internal pull-ups; 100 kHz is fine with 4.7k pull-ups). Main bus stays 100/100 while recording. `board.h` must move the codec off the shared bus.
  - The codec's own bus is only about 20-90% reliable while streaming. **Configure the codec before the I2S clocks start**, and do not change codec settings mid-recording. Any write that must happen with clocks running needs retry + readback (`codec_write_verified`).
  - After clocks start, the state-machine restart (`0x02 = 0xF0` then `0x00`) must use verified writes: if the `0x00` write is lost, the codec stays in reset and the ADC outputs flat zeros.
  - Two I2C buses do not affect audio sync: I2C is control only, timing comes from the shared I2S clocks. Do the codec restart before both I2S controllers start capturing, and measure the start offset with that same startup order.
- **Gain: PGA 0x00 (0 dB) for the neck.** At +12 dB and above, voice at the larynx clipped heavily (over half the samples) and bled into the right channel. 0xBB/0x44 only make sense for weak sources like tapping a table.
- **Mounting:** hold with tape or a band, not fingers. Finger-held takes show large low-frequency swings (handling, pressure changes, swallowing). Place it a little to the side of the Adam's apple.
- **Sound is muffled by nature:** tissue removes high frequencies, and consonants are formed in the mouth, not the larynx. Sample rate is not the cause (16 kHz keeps everything up to 8 kHz). The air mics carry the clear speech.
- **Whispers are not recoverable:** the vocal cords do not vibrate when whispering, so the contact mic gets almost nothing. Gain, EQ or ALC cannot fix it; the air mics capture whispers.
- Tester gotcha: the IDF `i2c.master` driver logs every failed probe; mute it (`esp_log_level_set`) when probing the codec bus while it streams.
- **Bug in the old mic_capture.c**: peak_right / nonzero_right were written to the stats file but never computed, and capture was mono left only.

## Post-processing: tools/clean_throat_mic.py

PC script that makes neck recordings easier to listen to.

    pip install numpy scipy soundfile noisereduce
    python tools/clean_throat_mic.py input.wav output.wav [--channel 0] [--no-exciter]

**Why it helps.** In a raw neck recording almost all of the voice sits below 1 kHz; the 2-4 kHz range where consonants and clarity live is about 50 dB quieter, and there is barely anything above 4 kHz. The script reshapes what was captured so speech is easier to follow.

**What it does, in order:**
1. **Picks the left channel** (channel 0), where the mic is.
2. **Cuts rumble:** removes DC and everything below 90 Hz (pulse, swallowing, handling).
3. **Reduces background noise** with gentle spectral gating.
4. **EQ:** cuts the boomy 180 Hz and muddy 350 Hz ranges, boosts 1.2 kHz (vowels) and 2.5 kHz (consonants), high shelf from 3.5 kHz.
5. **Exciter (optional):** EQ alone mostly raises hiss, so this generates upper harmonics from the 500 Hz-2 kHz band the mic did capture. With it: brighter, can sound buzzy. With `--no-exciter`: clearer but darker. Compare both.
6. **Second, lighter noise pass** for hiss raised by the boost.
7. **Compresses and normalizes** (peaks at -1 dBFS) so quiet and loud passages are easier to hear.

Output: 16-bit mono WAV at the input's sample rate. Result: voice harmonics reach 3-4 kHz and consonants show up where there was almost nothing. It still won't sound like an air mic.

**Tuning:** too harsh or hissy, lower the `+8.0` boost at 2.5 kHz or the exciter's `mix` (0.15).

**Use with care:**
- **Listening and transcription only.** Keep the raw file as the record; write the cleaned file under a new name.
- **Don't measure levels on cleaned files:** compression and normalization change them.
- **Timing is preserved:** filters are zero-phase and noise reduction keeps the length, so a cleaned contact track still lines up with the air mics and video.
- **Slow on long files:** the compressor loops sample by sample in Python. Fine for clips; trim whole sessions first.