# adrenotop

What the GPU is doing and which program keeps it busy: load, clock, temperature, power and memory, with the processes below. One tool for Linux, macOS
(with the Adreno driver of xnu-msm) and Windows, made for the Adreno X2-85 of a Snapdragon X2 laptop.

    adrenotop           live, in the terminal (F1: help, F2: settings)
    adrenotop -T        a table, once
    adrenotop -s        the same as JSON

Where each value comes from on which system, and what is not there: [docs/snapdragon-x2.md](docs/snapdragon-x2.md).

## Made from nvtop

adrenotop is a changed version of [nvtop](https://github.com/Syllo/nvtop) 4.0.0 (f113b89, December 2026) by Maxime Schmitt and contributors. It is not
nvtop, and nvtop's authors have nothing to do with it: please do not send them reports about it. What was added:

- the GPUs of Windows, by its performance counters and `D3DKMT`,
- macOS with the Adreno driver of xnu-msm,
- the power and the resident memory of an Adreno on Linux,
- `-T`, the table.

nvtop's support for other GPUs is still in the source and is not tested here. Its manual is [docs/nvtop.md](docs/nvtop.md). Files, functions and build
targets keep nvtop's names so that its later changes can be merged; so does the format of the snapshots, which both programs read
([docs/snapshot-format.md](docs/snapshot-format.md)). The settings are adrenotop's own: `~/.config/adrenotop/interface.ini`.

## Building

CMake, a C and C++ compiler, ncurses:

    cmake -S . -B build && cmake --build build && ctest --test-dir build

(the tests with `-DBUILD_TESTING=ON`). Windows and macOS: [docs/snapdragon-x2.md](docs/snapdragon-x2.md).

## License

GPL-3.0-or-later, as nvtop: [COPYING](COPYING).
