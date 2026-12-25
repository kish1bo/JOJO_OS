from __future__ import annotations

import psutil


def main() -> int:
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
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
