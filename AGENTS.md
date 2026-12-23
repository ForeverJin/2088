# Repository Guidelines

## Project Structure

The 2088 firmware runs on a CIU32F032x8 with RT-Thread Nano. Start at `App/User/main.c`. Application logic and its public headers live in `App/User/`; board interfaces, hardware drivers, display backends and their headers live in `App/BSP/`. All application task entries, stacks and thread creation are in `main.c`; modules expose non-blocking init/service functions. Cross-layer configuration lives in `App/Include/` (`dps_board.h` for pin assignments and `rtconfig.h` for feature switches). Unbuilt historical drivers are kept in `App/Legacy/`.

`Drivers/`, `App/Middle/rtthread-nano/`, and `App/Middle/segger-rtt/` supply platform code. `App/u8g2/` is an optional external dependency for the ST7567 backend and is not part of the current LCM59020 build; restore its sources before building `2088_ST7567.uvprojx` or the `2088_ST7567` EIDE target. Python checks live in `tools/`, alongside display mockups in `tools/ui_design/mockups/`.

`Bootloader/` holds the standalone RS485 bootloader (Keil project `Bootloader/MDK/2088BL.uvprojx`, links at `0x08000000`, app runs from `0x08002000`; see `Bootloader/README.md` and `Bootloader/Include/bl_layout.h`). `host/` is the Tauri 2 desktop updater for encrypted `.enc` packages (see `host/README.md`).

## Build and Run

Run these PowerShell commands from the Git root (`Template/`). Adjust the Keil path for your installation.

```powershell
Push-Location App/MDK
& 'D:/keil_stm32/UV4/UV4.exe' -b 2088.uvprojx -j0 -o build_log.txt
Pop-Location
```

Check `App/MDK/build_log.txt` for `0 Error(s)`. Alternatively, open `eide/2088.code-workspace` in VS Code, select `2088`, and run the EIDE `build` task. Use `flash` to run firmware on the current LCM59020 board.

The bootloader is a separate image built from `Bootloader/MDK/2088BL.uvprojx` (`Push-Location Bootloader/MDK; & 'D:/keil_stm32/UV4/UV4.exe' -b 2088BL.uvprojx -j0 -o build_log.txt; Pop-Location`). The application is linked at `0x08002000`; see `Bootloader/README.md` for first-flash order (bootloader hex then app hex) and the 485 update flow.

**Do not flash `2088_ST7567` to the current board.** Its placeholder pins conflict with existing wiring. The LCM59020 project (`2088.uvprojx` and EIDE target `2088`) excludes all u8g2 sources; keep it buildable without `App/u8g2/`. When changing shared display code and u8g2 is available, build both `2088` and `2088_ST7567` variants.

Register new C files in `App/MDK/2088.uvprojx` and both EIDE manifests, `eide/.eide/eide.yml` and `App/MDK/.eide/eide.yml`.

## Coding Style

Use C99, four spaces, and Linux-style braces per `App/MDK/.clang-format`. Use lowercase snake_case for functions and files, module prefixes for public functions, and uppercase macros. Allocate threads and buffers statically.

## Testing

No automated coverage threshold is configured. Run checks relevant to your change.

- `python -I tools/lcd_map_check.py` compares LCD mappings with the layout specification in the sibling `../DOC/` directory.
- `python tools/modbus_test.py --port COM5` runs an RS485 smoke test with pyserial. Substitute the port for your test board. Record P9 first because the test writes it to flash. Verify restoration if interrupted.

## Commits and Pull Requests

Follow recent history with a short imperative subject, such as `fix: correct LCD COM mapping`. Use `feat:` for features and `chore:` for maintenance. Describe behavior changes, link related issues, and list targets built and hardware checks performed. Include a display photo for visible changes.
