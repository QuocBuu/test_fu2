# GSafe G6 board bring-up examples

Test firmware for the GSafe G6 Rev1.2 main board, MCU GT32U2086 (product name FU2, Cortex-M0).

- `GSafe_G6_Handover_Rev1.2/`: board handover files, not in git. Read only.
- `examples/`: one example per board module. Plan, pin facts and status: `examples/PLAN.md`.
- SDK: `~/Desktop/neon_mdf/neon-mdf`, branch `main`. Read only: never edit, switch branch or pull it.
  Reference code: `~/Desktop/neon_mdf/examples`, docs: `~/Desktop/neon_mdf/guide`.

## Build

```sh
cd examples
./build.sh          # all examples, UART + XIP images -> build/images/
./build.sh 01 05    # selected examples
./flash.sh 01       # program the UART image through J4, then monitor
python3 13_test_app/selftest.py      # test app on simulated boards, about 40 s
python3 13_test_app/server.py --sim  # simulated board with web page and local MQTT broker
./uart.py            # UART console, sends each key at once (--sim: simulated 14_cmd_test)
python3 14_cmd_test/selftest.py      # one-key test firmware on simulated boards, about 45 s
```

Call CMake only through `build.sh`: the machine has CMake 3.22 and the SDK presets need 3.25.
A change is done when `./build.sh` prints OK with 0 warnings for every image. That proves the build
only. Say "tested on the board" only when a person ran it on the board.

## Rules for example code

- Each example is `NN_name/` with `CMakeLists.txt` and `main.c`, uses `common/board.h`, calls
  `board_init("NN_name")` first, and runs without a key press. Results print as `[PASS]`/`[FAIL]`.
- Pins come from `common/board.h`, which was checked against the PCB netlist. SDK comments and docs
  use other package pin numbers: go by port names (PA5), not pin numbers.
- SRAM accepts aligned 32-bit accesses only. Use `uint32_t` for variables, arrays and struct fields.
  No `uint8_t`/`uint16_t` objects in RAM. Pack bytes into words at the driver call, as the SDK
  `I2C_EEPROM` example does.
- `printf` has no floating point. Print millivolts, not volts. UART0 is 19200 8N1.
- Configure GPIO through `board_output`/`board_input`, not `neon_gpio_init`: they work around an SDK
  bug that changes the pull settings of other pads. PF2/PF3 are read with `board_read_pf`.
- PD0..PD5 are the QSPI bus in the XIP build. An example that needs them has a `UART_ONLY` file whose
  first line gives the reason.
- Every wait has a timeout. No interrupts are needed; the boot ROM hands over with them masked.
- Commit and push only when asked. The repository is public: never add the board handover files.
- `13_test_app`: board access goes only through `src/hal.h`; `sim/hal_sim.c` implements it on a PC. Change both
  when the interface changes, and run `selftest.py` after every change. Usage: `13_test_app/PLAN.md`.
- `14_cmd_test` shares `hal_board.c`, `hal_sim.c`, `w5500.c` and `text.c` with `13_test_app`: after a change there, run
  both self tests.
