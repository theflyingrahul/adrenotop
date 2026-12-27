# adrenotop on a Snapdragon X2 (Adreno X2-85): Linux, macOS and Windows

One tool on the three systems of the HP OmniBook 5. `adrenotop` is the live view, `adrenotop -T` prints a table once, like
`nvidia-smi`, and `adrenotop -s` the same as JSON. A value without a source is `N/A` in the table and absent in the JSON.

| | Linux (`msm`) | macOS (the Adreno driver of xnu-msm) | Windows |
|---|---|---|---|
| Load | sum of the processes' `drm-engine-gpu` | `PerformanceStatistics`, `Device Utilization %`: the time that packages were on the ring, of the last second | counter `GPU Engine`, the busiest engine |
| Clock | devfreq `cur_freq` | `Core Clock(MHz)`: what the GMU was last asked for, 0 while the GPU is off | `D3DKMTQueryAdapterInfo`, node 0 |
| Temperature | the hottest `gpu*` thermal zone | mean of the SMC keys `Tg..`, else `Temperature(C)` | ACPI zone `QCOM0F91` ("GPU Thermal Zone") |
| Power | powercap zone `igpu` of `qcom_spel`; root only, see below | IOReport `Energy Model` / `GPU Energy`, there after `sudo sysctl kern.qcom_spel=1` | counter `Energy Meter(gpu)` |
| Fan | N/A | SMC key `F0Ac`, the machine's only fan | N/A: no interface of Windows has it, the driver says 0 |
| Memory in use | the processes' resident memory, shared buffers once | `Alloc system memory` | counter `GPU Adapter Memory` |
| Engines | N/A | N/A | counter `GPU Engine`: 3D, compute, video |
| Video unit (Iris) | on or off, and the programs that have its decoder and encoder open; no load, see below | N/A | in `Engines`, the busiest of its engines |
| Limit by heat | N/A | N/A | counter `Thermal Zone Information`, `% Passive Limit` |
| Power of the computer | N/A | N/A | counter `Energy Meter(system)` |
| Load of a process | `drm-engine-gpu` | `AppUsage`, `accumulatedGPUTime` | counter `GPU Engine` |
| Memory of a process | `drm-resident-memory` | `ResourceBytes` + `SurfaceBytes` of its client | counter `GPU Process Memory`, local and non-local usage |

The power is the SoC's own count of energy (SPEL) in all three cases.

## The video unit on Linux

`Video on  decode mpv  encode ffmpeg`, in the live view and in `-T` (not in the JSON, whose format is nvtop's). On or off is the driver's
`power/runtime_status`; the programs are those that have the devices `qcom-iris-decoder` and `qcom-iris-encoder` open, looked for only while the unit is on.
Programs of other users need root to be seen. The unit stays on for a moment after the last picture, and a program can have it open and wait: neither is a
load. The driver counts none.

## Power on Linux without root

The kernel lets only root read `energy_uj`, since a fast energy counter can give away what other programs compute. Who
accepts that on a machine of one person can allow it for the GPU alone (a proposal, not tried on the laptop yet):

```
SUBSYSTEM=="powercap", KERNEL=="qcom-spel:*", ATTR{name}=="igpu", RUN+="/bin/chmod 0444 /sys%p/energy_uj"
```

## Building

- Linux: as in the README. For the Adreno alone, turn the other backends off (`-DNVIDIA_SUPPORT=OFF` and so on).
- Windows: MSYS2, `clangarm64` (or `clang64`), packages `clang cmake ninja ncurses`: `cmake -S . -B build -G Ninja && ninja -C build`.
  `build/src/adrenotop.exe` runs without MSYS2. No replay mode, and "Kill" only ends a process.
- macOS: as in the README, or cross-built on Linux with `clang -target arm64-apple-macosx13.0`, the macOS SDK and ld64.

## Tests

`tests/msmTreeTests.py` runs adrenotop on made-up files of the `msm` driver in a mount namespace (`ctest -R Msm`), and
`tests/tableTests.c` checks the table.
