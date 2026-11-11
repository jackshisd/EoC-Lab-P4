# Components

Each folder here is one ESP-IDF component with this layout:

    components/<name>/
        CMakeLists.txt
        include/<name>.h      (public interface)
        <name>.c

Components are added one at a time, in this order:

1. errors       error code table (enum, name, severity)   [DONE]
2. timebase     master clock, session time, wall-clock time   [DONE]
3. logger       event log, boot reason, later writes rec_event.txt to the SD card   [DONE]
4. board        pin map, shared I2C bus [DONE]
5. app_state    state machine and event queue [DONE]
6. input        button (short/long press) [DONE]
7. display      OLED [DONE]
8. session      start/stop sequencing (stub first) [DONE]
9. storage      SD mount (4-bit, 40 MHz), filename scan, free space, card owner
                (FIRMWARE or USB_HOST, see design doc section 16) [DONE]
10. usb_msc     SD card reader mode in idle (read-write export). Bring-up test on the
                devkit comes early, because it affects the board layout (High-speed
                port, VBUS sense). [TODO]
11. media_buffer / writer / muxer   PSRAM ring buffers, single SD writer [DONE]
12. video_capture   camera, ISP, H.264 encoder [DONE]
13. audio_mics / audio_contact / audio_sync [TODO]
14. gate        pause blanking [TODO]
15. watchdog, ble_ctrl [TODO]

Rules:
- Low-level components never call app_state. They return errors or post events.
- The SD card has one owner at a time: the firmware or the USB host, never both.