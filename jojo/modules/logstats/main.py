from __future__ import annotations

import sys
from pathlib import Path


def count_login_events(history_file: Path) -> tuple[int, int]:
    """Count successful logins and rejected login attempts in history.log."""
    successful = 0
    failed = 0
    for line in history_file.read_text(encoding="utf-8", errors="replace").splitlines():
        if "A failed login attempt for user '" in line:
            failed += 1
        elif "User '" in line and " logged in." in line:
            successful += 1
    return successful, failed


def main() -> int:
    default_history = Path(__file__).resolve().parents[2] / "data" / "log" / "history.log"
    history_file = Path(sys.argv[1]) if len(sys.argv) > 1 else default_history
    if not history_file.is_file():
        print(f"logstats: history file not found: {history_file}", file=sys.stderr)
        return 1

    try:
        successful, failed = count_login_events(history_file)
    except OSError as error:
        print(f"logstats: cannot read history file: {error}", file=sys.stderr)
        return 1
    print(f"Successful logins: {successful}")
    print(f"Failed login attempts: {failed}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
