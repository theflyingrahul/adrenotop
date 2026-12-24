#!/usr/bin/env python3
"""nvtop on a made-up Adreno X2-85: the files that Linux's msm driver, devfreq, the thermal zones and qcom_spel have, in a
mount namespace of its own.

    msmTreeTests.py NVTOP FAKE_LIBDRM_DIRECTORY

Three processes hold the render node. Their fdinfo is written as drivers/gpu/drm/msm/msm_gpu.c (msm_gpu_show_fdinfo) and
drm_show_memory_stats() print it; a thread moves the engine times and the energy counter on as a real load would.
"""
import json
import os
import subprocess
import sys
import tempfile
import threading
import time

SKIP = 77
INSIDE = "NVTOP_MSM_TREE_INSIDE"


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + ".new", "w") as file:
        file.write(text)
    os.replace(path + ".new", path)


def fdinfo(client, engine_ns, total, shared, resident):
    text = "pos:\t0\nflags:\t02400002\nmnt_id:\t26\nino:\t640\n"
    text += f"drm-driver:\tmsm\ndrm-client-id:\t{client}\n"
    text += f"drm-engine-gpu:\t{engine_ns} ns\ndrm-cycles-gpu:\t{engine_ns // 2}\ndrm-maxfreq-gpu:\t1700000000 Hz\n"
    text += f"drm-total-memory:\t{total}\ndrm-shared-memory:\t{shared}\n"
    if resident is not None:
        text += f"drm-active-memory:\t0\ndrm-resident-memory:\t{resident}\ndrm-purgeable-memory:\t0\n"
    return text


class Load(threading.Thread):
    """Each client's share of the time, and the GPU's power, as counters that go on"""

    def __init__(self, info, energy, clients, watts, energy_from, energy_range):
        super().__init__(daemon=True)
        self.info, self.energy, self.clients, self.watts = info, energy, clients, watts
        self.energy_from, self.energy_range, self.began = energy_from, energy_range, time.monotonic()
        self.step()

    def step(self):
        gone = time.monotonic() - self.began
        for path, (client, share, total, shared, resident) in self.clients.items():
            write(os.path.join(self.info, path), fdinfo(client, 5_000_000_000 + int(gone * share * 1e9), total, shared, resident))
        if self.energy:
            write(self.energy, f"{(self.energy_from + int(gone * self.watts * 1e6)) % (self.energy_range + 1)}\n")

    def run(self):
        while True:
            self.step()
            time.sleep(0.004)


def tree(sysfs, energy=True):
    gpu = "3d00000.gpu"
    write(f"{sysfs}/devices/{gpu}/of_node/compatible", "qcom,adreno-44070031\0qcom,adreno\0")
    write(f"{sysfs}/class/devfreq/{gpu}/cur_freq", "760000000\n")
    os.symlink(f"/sys/devices/{gpu}", f"{sysfs}/class/devfreq/{gpu}/device")
    write(f"{sysfs}/class/devfreq/kgsl-busmon/cur_freq", "1\n")
    for zone, (kind, now) in enumerate((("cpu-0-0-top-thermal", 91000), ("gpuss-0-thermal", 51300), ("gpuss-4-thermal", 54700))):
        path = f"{sysfs}/class/thermal/thermal_zone{zone}"
        write(f"{path}/type", kind + "\n")
        write(f"{path}/temp", f"{now}\n")
        write(f"{path}/trip_point_0_type", "passive\n")
        write(f"{path}/trip_point_0_temp", "95000\n")
        write(f"{path}/trip_point_1_type", "critical\n")
        write(f"{path}/trip_point_1_temp", "115000\n")
    if energy:
        for number, name in enumerate(("cl0", "igpu")):
            zone = f"{sysfs}/class/powercap/qcom-spel:0:0:{number}"
            write(f"{zone}/name", name + "\n")
            write(f"{zone}/max_energy_range_uj", "262143328850\n")
            write(f"{zone}/energy_uj", "1\n")


checks = failures = 0


def check(what, got, want):
    global checks, failures
    checks += 1
    good = want(got) if callable(want) else got == want
    if not good:
        failures += 1
        print(f"FAIL {what}: {got!r}")


def near(value, by):
    return lambda got: got is not None and abs(got - value) <= by


def run(nvtop, *arguments):
    result = subprocess.run([nvtop, *arguments], capture_output=True, text=True, timeout=60)
    check(f"exit code of {arguments}", result.returncode, 0)
    if result.returncode:
        print(result.stderr)
    return result.stdout


def main(nvtop):
    base = tempfile.mkdtemp()
    subprocess.run(["mount", "-t", "tmpfs", "tmpfs", base], check=True)
    info, sysfs = f"{base}/fdinfo", f"{base}/sys"
    tree(sysfs)
    holders = [subprocess.Popen(["sleep", "300"], stdin=open("/dev/full"), stdout=subprocess.DEVNULL) for _ in range(3)]
    mib = 1024
    clients = {
        f"{holders[0].pid}/0": (11, 0.40, f"{400 * mib} KiB", f"{100 * mib} KiB", f"{300 * mib} KiB"),
        f"{holders[1].pid}/0": (12, 0.15, f"{80 * mib} KiB", f"{100 * mib} KiB", f"{150 * mib} KiB"),
        f"{holders[2].pid}/0": (13, 0.0, "0", "0", None),
    }
    wrap = 262143328850
    # The counter starts again at 0 during the first run
    Load(info, f"{sysfs}/class/powercap/qcom-spel:0:0:1/energy_uj", clients, 7.5, wrap - 3_000_000, wrap).start()
    for holder in holders:
        subprocess.run(["mount", "--bind", f"{info}/{holder.pid}", f"/proc/{holder.pid}/fdinfo"], check=True)
    subprocess.run(["mount", "--bind", sysfs, "/sys"], check=True)
    try:
        for name, arguments in (("first", ("-s", "-d", "10")), ("second", ("-s", "-d", "10"))):
            device = json.loads(run(nvtop, *arguments))["devices"][0]
            check("name", device.get("device_name"), "Adreno (TM) X2-85")
            check("clock", device.get("gpu_clock"), 760000000)
            check("highest clock", device.get("gpu_clock_max"), 1700000000)
            check("temperature, the hottest of the GPU's zones", device.get("temp"), 54000 + 273150)
            check("slowdown", device.get("temp_slowdown_threshold"), 95000 + 273150)
            check(f"power, {name} run", device.get("power_draw"), near(7500, 400))
            check("load, the sum of the processes", device.get("gpu_util"), near(55, 4))
            check("memory: what each has alone and the largest shared part once", device.get("mem_used"), 350 * mib * 1024)
            processes = {process["pid"]: process for process in device["processes"]}
            check("processes", sorted(processes), sorted(holder.pid for holder in holders))
            busy, less, idle = (processes[holder.pid] for holder in holders)
            check("load of the first", busy.get("gpu_usage"), near(40, 3))
            check("load of the second", less.get("gpu_usage"), near(15, 3))
            check("load of the third", idle.get("gpu_usage"), 0)
            check("memory of the first", busy.get("gpu_mem_bytes_alloc"), 300 * mib * 1024)
            check("a client without buffers", idle.get("gpu_mem_bytes_alloc"), 0)
        table = run(nvtop, "-T")
        print(table)
        for part in ("Adreno (TM) X2-85", "Clock  760 of 1700 MHz", "54 C (slowdown 95 C)", "sleep 300"):
            check(f"the table has {part!r}", part in table, True)
        check("no line is longer than 80 columns", max(len(line) for line in table.splitlines()), lambda width: width <= 80)
        # As for a user who may not read the energy counter, and a kernel without devfreq and thermal zones
        for path in ("class/powercap", "class/devfreq", "class/thermal"):
            os.rename(f"{sysfs}/{path}", f"{sysfs}/{path}.away")
        device = json.loads(run(nvtop, "-s", "-d", "10"))["devices"][0]
        for key in ("power_draw", "gpu_clock", "temp"):
            check(f"{key} without its source", device.get(key), None)
        table = run(nvtop, "-T", "-P")
        check("what is not known is N/A", all(part in table for part in ("Temperature  N/A", "Power  N/A", "Clock  N/A of 1700 MHz")), True)
        print(table)
    finally:
        for holder in holders:
            holder.kill()
    print(f"{checks} checks, {failures} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    if os.environ.get(INSIDE):
        sys.exit(main(sys.argv[1]))
    unshare = ["unshare", "--user", "--map-root-user", "--mount"]
    if subprocess.run([*unshare, "true"], capture_output=True).returncode:
        print("no user namespaces here")
        sys.exit(SKIP)
    environment = dict(os.environ, **{INSIDE: "1"})
    environment["LD_LIBRARY_PATH"] = os.path.abspath(sys.argv[2])
    environment["ASAN_OPTIONS"] = "detect_leaks=0"
    sys.exit(subprocess.run([*unshare, sys.executable, os.path.abspath(__file__), os.path.abspath(sys.argv[1])], env=environment).returncode)
