# Repository Guidelines

## Project Structure

The 2088 firmware runs on a CIU32F032x8 with RT-Thread Nano. Start at `App/Source/main.c`. Application logic lives in `app_*.c`, board interfaces in `bsp_*.c`, and display backends in `display_*.c`. Matching headers live in `App/Include/`. Keep pin assignments in `dps_board.h` and feature switches in `rtconfig.h`.

`Drivers/`, `rtthread-nano/`, `segger-rtt/`, and `App/u8g2/` supply platform and graphics code. Python checks live in `tools/`, alongside display mockups in `tools/ui_design/mockups/`.

## Build and Run

Run these PowerShell commands from the Git root (`Template/`). Adjust the Keil path for your installation.

```powershell
Push-Location App/MDK
& 'D:/keil_stm32/UV4/UV4.exe' -b 2088.uvprojx -j0 -o build_log.txt
Pop-Location
```

Check `App/MDK/build_log.txt` for `0 Error(s)`. Alternatively, open `eide/2088.code-workspace` in VS Code, select `2088`, and run the EIDE `build` task. Use `flash` to run firmware on the current LCM59020 board.

**Do not flash `2088_ST7567` to the current board.** Its placeholder pins conflict with existing wiring. Build both targets when changing shared display code.

Register new C files in `App/MDK/2088.uvprojx` and both EIDE manifests, `eide/.eide/eide.yml` and `App/MDK/.eide/eide.yml`.

## Coding Style

Use C99, four spaces, and Linux-style braces per `App/MDK/.clang-format`. Use lowercase snake_case for functions and files, module prefixes for public functions, and uppercase macros. Allocate threads and buffers statically.

## Testing

No automated coverage threshold is configured. Run checks relevant to your change.

- `python -I tools/lcd_map_check.py` compares LCD mappings with the layout specification in the sibling `../DOC/` directory.
- `python tools/modbus_test.py --port COM5` runs an RS485 smoke test with pyserial. Substitute the port for your test board. Record P9 first because the test writes it to flash. Verify restoration if interrupted.

## Commits and Pull Requests

Follow recent history with a short imperative subject, such as `fix: correct LCD COM mapping`. Use `feat:` for features and `chore:` for maintenance. Describe behavior changes, link related issues, and list targets built and hardware checks performed. Include a display photo for visible changes.
