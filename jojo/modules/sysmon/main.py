from __future__ import annotations

import argparse
import os
import sys
import time

import psutil


def collect() -> None:
    cpu_percent = psutil.cpu_percent(interval=0.2)
    memory = psutil.virtual_memory()
    print(f"CPU: {cpu_percent:.1f}%")
    print(f"RAM: {memory.percent:.1f}% ({memory.used // (1024 * 1024)} MiB / "
          f"{memory.total // (1024 * 1024)} MiB)")

    for partition in psutil.disk_partitions(all=False):
        try:
            usage = psutil.disk_usage(partition.mountpoint)
        except OSError as error:
            print(f"Disk {partition.mountpoint}: unavailable ({error})")
            continue
        print(f"Disk {partition.mountpoint}: {usage.percent:.1f}% used "
              f"({usage.used // (1024 * 1024)} MiB / {usage.total // (1024 * 1024)} MiB)")


def live_mode(interval: float) -> int:
    msvcrt = None
    if os.name == "nt":
        try:
            import msvcrt as windows_msvcrt
            msvcrt = windows_msvcrt
        except ImportError:
            pass

    print("Press Q or ESC to stop live monitor.")
    sys.stdout.flush()
    try:
        while True:
            if msvcrt is not None and msvcrt.kbhit():
                key = msvcrt.getwch()
                if key.lower() in ("q", "\x1b"):
                    break

            if os.name == "nt":
                os.system("cls")
            else:
                sys.stdout.write("\033[2J\033[H")
                sys.stdout.flush()

            collect()
            sys.stdout.flush()
            time.sleep(interval)
    except KeyboardInterrupt:
        pass

    print("\nLive monitor stopped.")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--live", "-l", action="store_true")
    parser.add_argument("--once", action="store_true")
    parser.add_argument("--interval", type=float, default=1.0)
    args = parser.parse_args()

    if args.interval < 0.1:
        print("Interval must be at least 0.1 seconds.")
        return 2
    if args.live:
        return live_mode(args.interval)

    collect()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
