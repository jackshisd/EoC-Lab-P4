# EoC Recorder (ESP32-P4)

Helmet-mounted infant speech recorder firmware: 2 digital mics + contact mic + camera to SD,
button / BLE control, OLED status.

Design: docs/EoC_Recorder_P4_Firmware_Design.md

## Build

1. Open this folder in VS Code (the folder that contains this README and CMakeLists.txt).
2. Command palette: "ESP-IDF: Set Espressif Device Target" -> esp32p4
3. "ESP-IDF: Select Port to Use" -> the /dev/cu.usbmodem... port
4. "ESP-IDF: Select Flash Method" -> UART
5. "ESP-IDF: Build, Flash and Monitor"

Exit the monitor with Ctrl+].

## Layout

    main/          startup only
    components/    one folder per module (see components/README.md)
    test/          bring-up programs (not built)
    docs/          design doc
    tools/         host-side scripts (later)
