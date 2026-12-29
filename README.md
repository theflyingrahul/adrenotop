# adrenotop

Version 0.1: new, and tried on few machines so far (see [what is not there yet](#not-there-yet)).

What the GPU is doing and which program keeps it busy: load, clock, temperature, power and memory, with the processes below. One tool for Linux, macOS
(with the Adreno driver of xnu-msm) and Windows, made for the Adreno X2-85 of a Snapdragon X2 laptop.

![adrenotop](screenshot/adrenotop.png)

(made-up values: `panelsTests show 110 36`)

    adrenotop           live, in the terminal; h shows the keys
    adrenotop -T        the same once, without the graphs
    adrenotop -s        as JSON
    adrenotop --classic nvtop's own interface, with its settings, for whom it suits better

Where each value comes from on which system, and what is not there: [docs/snapdragon-x2.md](docs/snapdragon-x2.md).

## Made from nvtop

adrenotop is a changed version of [nvtop](https://github.com/Syllo/nvtop) 4.0.0 (f113b89, December 2026) by Maxime Schmitt and contributors. It is not
nvtop, and nvtop's authors have nothing to do with it: please do not send them reports about it. What was added:

- the GPUs of Windows, by its performance counters and `D3DKMT`,
- macOS with the Adreno driver of xnu-msm,
- the power and the resident memory of an Adreno on Linux,
- the screen: a frame of panels with bars, a history of the GPU beside that of the processors and the memory, and the processes; the live view and `-T`
  are drawn by the same code (`src/panels.c`). Its arrangement follows the main screen of [nvitop](https://github.com/XuehaiPan/nvitop) by Xuehai Pan;
  none of nvitop's code is in here.

nvtop's support for other GPUs is still in the source and is not tested here. Its manual is [docs/nvtop.md](docs/nvtop.md). Files, functions and build
targets keep nvtop's names so that its later changes can be merged; so does the format of the snapshots, which both programs read
([docs/snapshot-format.md](docs/snapshot-format.md)). The settings are adrenotop's own: `~/.config/adrenotop/interface.ini`.

## Not there yet

| | |
| --- | --- |
| Windows on Snapdragon X | no speed of the fan: Windows has none to give on these laptops. No signal but "end" for a process |
| Linux | works on an Adreno X2-85 (kernel 7.4, December 2026), no other tried; the power needs root; the video unit is on or off, without a load |
| macOS | the new screen was not run there yet |
| NPU | not shown |
| States of the GPU by name | neither Windows nor the drivers here have them: the clock tells |

## Building

CMake, a C and C++ compiler, ncurses:

    cmake -S . -B build && cmake --build build && ctest --test-dir build

(the tests with `-DBUILD_TESTING=ON`). Windows and macOS: [docs/snapdragon-x2.md](docs/snapdragon-x2.md).

## Credits and license

- [nvtop](https://github.com/Syllo/nvtop), Copyright (C) 2017-2026 Maxime Schmitt and contributors: what adrenotop is made from.
- [nvitop](https://github.com/XuehaiPan/nvitop) by Xuehai Pan: the model for the screen.
- The changes: Copyright (C) 2026 Rahul Pon.

GPL-3.0-or-later, as nvtop: [COPYING](COPYING). Bugs of adrenotop belong [here](https://github.com/theflyingrahul/adrenotop/issues), not to nvtop.
