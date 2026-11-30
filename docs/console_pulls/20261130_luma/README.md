# Supervisor install bricks game boot, 2026-11-30

Dev build #747 (`a5373b9a`) was started with `devupdate svinstall`. Log: `boot: supervisor ensure: 00000000`, then the console died.
Every later TTYD launch kills the console: `ctrdk_supervisor_ensure()` at boot launches the now-installed supervisor
(0004013000FD8A02) and Luma's loader faults.

Luma ARM11 dumps (one per boot, today): process `loader`, undefined instruction, core 1, pc 0x14001900, lr 0x14001e94,
sp 0x0ffffe08 (`crash_dump_00000023.dmp`, `_24.dmp`, format v1.3).

Recovery on the console: FBI -> Titles -> NAND -> 0004013000FD8A02 -> Delete Title. Then TTYD boots again
(ensure does nothing when the supervisor is not installed).
