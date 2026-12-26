from __future__ import annotations

import hashlib
import json
import os
import shutil
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
import zipfile
from pathlib import Path

import pytest


ROOT = Path(__file__).resolve().parents[1]
JPM = ROOT / "jpm.py"
SERVER = ROOT / "package_server.py"
LOGSTATS = ROOT / "modules" / "logstats" / "main.py"
SYSMON = ROOT / "modules" / "sysmon" / "main.py"
JOJO_EXE = ROOT / "build" / "jojo.exe"


def run_jpm(module_dir: Path, repository: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(JPM), "pack", str(module_dir), "--repo", str(repository)],
        check=True,
        capture_output=True,
        text=True,
        timeout=20,
    )


def make_module(path: Path, name: str, source: str = "print('ok')\n") -> Path:
    path.mkdir(parents=True)
    (path / "module.pkg").write_text(
        f"module {name}\nversion 1.0.0\ndescription test module\nexec {name} python main.py\n",
        encoding="utf-8",
    )
    (path / "main.py").write_text(source, encoding="utf-8")
    return path


def test_jpm_writes_hash_and_string_only_index(tmp_path: Path) -> None:
    module = make_module(tmp_path / "sample", "sample")
    repository = tmp_path / "repo"

    run_jpm(module, repository)

    index = json.loads((repository / "packages.json").read_text(encoding="utf-8"))
    assert len(index) == 1
    package = index[0]
    assert all(isinstance(value, str) for value in package.values())
    archive = repository / package["filename"]
    assert package["sha256"] == hashlib.sha256(archive.read_bytes()).hexdigest()
    with zipfile.ZipFile(archive) as contents:
        assert "module.pkg" in contents.namelist()
        assert "main.py" in contents.namelist()


def test_jpm_rejects_symbolic_links(tmp_path: Path) -> None:
    module = make_module(tmp_path / "linked", "linked")
    external = tmp_path / "outside.py"
    external.write_text("print('outside')\n", encoding="utf-8")
    try:
        (module / "outside.py").symlink_to(external)
    except OSError:
        pytest.skip("Creating symlinks is not enabled for this Windows account.")

    result = subprocess.run(
        [sys.executable, str(JPM), "pack", str(module), "--repo", str(tmp_path / "repo")],
        capture_output=True,
        text=True,
        timeout=20,
    )
    assert result.returncode != 0
    assert "symbolic links are not packaged" in result.stderr


def test_package_server_serves_index_and_archive(tmp_path: Path) -> None:
    repository = tmp_path / "repo"
    module = make_module(tmp_path / "sample", "sample")
    run_jpm(module, repository)
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        port = listener.getsockname()[1]

    server = subprocess.Popen(
        [sys.executable, str(SERVER), "--host", "127.0.0.1", "--port", str(port),
         "--repository", str(repository)],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    base_url = f"http://127.0.0.1:{port}"
    try:
        deadline = time.monotonic() + 10
        while True:
            if server.poll() is not None:
                output = server.stdout.read() if server.stdout else ""
                pytest.fail(f"package server exited early: {output}")
            try:
                with urllib.request.urlopen(base_url + "/packages.json", timeout=1) as response:
                    index = json.loads(response.read().decode("utf-8"))
                break
            except (OSError, urllib.error.URLError):
                if time.monotonic() >= deadline:
                    pytest.fail("package server did not become ready")
                time.sleep(0.1)

        assert index[0]["url"] == f"{base_url}/packages/{index[0]['filename']}"
        with urllib.request.urlopen(index[0]["url"], timeout=3) as response:
            assert response.read().startswith(b"PK")
    finally:
        server.terminate()
        server.wait(timeout=5)


def test_logstats_counts_login_events(tmp_path: Path) -> None:
    history = tmp_path / "history.log"
    history.write_text(
        "[time] User 'roman' logged in.\n"
        "[time] A failed login attempt for user 'natalia'.\n"
        "[time] User 'natalia' logged out.\n",
        encoding="utf-8",
    )

    result = subprocess.run(
        [sys.executable, str(LOGSTATS), str(history)],
        check=True,
        capture_output=True,
        text=True,
        timeout=10,
    )
    assert "Successful logins: 1" in result.stdout
    assert "Failed login attempts: 1" in result.stdout


def test_sysmon_reports_cpu_and_memory() -> None:
    result = subprocess.run(
        [sys.executable, str(SYSMON)],
        check=True,
        capture_output=True,
        text=True,
        timeout=15,
    )
    assert "CPU:" in result.stdout
    assert "RAM:" in result.stdout


def temporary_jojo_copy(tmp_path: Path) -> Path:
    if os.name != "nt":
        pytest.skip("The JOJO executable and process runner are Windows-specific.")
    if not JOJO_EXE.is_file():
        pytest.skip("Run build.bat before the C++ integration tests.")
    if shutil.which("tar.exe") is None and shutil.which("tar") is None:
        pytest.skip("Windows tar.exe is required for module installation tests.")

    app = tmp_path / "jojo"
    app.mkdir()
    shutil.copy2(JOJO_EXE, app / "jojo.exe")
    shutil.copytree(ROOT / "repo", app / "repo")
    (app / "config").mkdir()
    shutil.copy2(ROOT / "src" / "jojo" / "config" / "startup.jojo", app / "config" / "startup.jojo")
    (app / "modules" / "installed").mkdir(parents=True)
    (app / "modules" / "cache").mkdir(parents=True)
    return app


def run_jojo(
    app: Path, commands: list[str], env: dict[str, str] | None = None
) -> str:
    result = subprocess.run(
        [str(app / "jojo.exe")],
        input="\n".join([*commands, "exit"]) + "\n",
        capture_output=True,
        text=True,
        cwd=app,
        env=env,
        timeout=40,
    )
    return result.stdout + result.stderr


def test_redirection_and_install_permissions_use_temporary_data(tmp_path: Path) -> None:
    app = temporary_jojo_copy(tmp_path)
    output = run_jojo(app, [
        "echo BLOCKED -to denied.txt",
        "login natalia 4321",
        "install logstats",
        "echo SAVED -to saved.txt",
    ])

    assert "Output redirection requires an active login" in output
    assert "Please login with a user with root/admin rights" in output
    assert not (app / "jojo" / "denied.txt").exists()
    assert (app / "jojo" / "saved.txt").read_text(encoding="utf-8").strip() == "SAVED"
    assert not (app / "modules" / "logstats").exists()


def test_no_preserve_root_separates_regular_and_privileged_access(tmp_path: Path) -> None:
    app = temporary_jojo_copy(tmp_path)

    regular_output = run_jojo(app, [
        "login natalia 4321",
        "cd /",
        "read ../jojo.exe",
    ])
    assert "access denied" in regular_output.lower()

    privileged_output = run_jojo(app, [
        "login roman 1234",
        "cd /",
        "ls",
    ])
    assert "jojo.exe" in privileged_output.lower()


def test_preserve_root_blocks_root_files_for_all_roles(tmp_path: Path) -> None:
    app = temporary_jojo_copy(tmp_path)
    output = run_jojo(app, [
        "login roman 1234",
        "jojo --preserve-root",
        "1234",
        "cd /",
        "read ../jojo.exe",
        "ls",
    ])

    assert "access denied" in output.lower()
    assert "jojo.exe" not in output.lower()


def test_root_installs_runs_and_uninstalls_python_module(tmp_path: Path) -> None:
    app = temporary_jojo_copy(tmp_path)
    history = app / "history with spaces.log"
    history.write_text(
        "[time] User 'custom' logged in.\n"
        "[time] User 'another' logged in.\n"
        "[time] A failed login attempt for user 'natalia'.\n",
        encoding="utf-8",
    )
    output = run_jojo(app, [
        "login roman 1234",
        "install logstats",
        f'logstats "{history}"',
        "uninstall logstats",
        "logstats",
    ])

    assert "Package 'logstats' installed" in output
    assert "Successful logins: 2" in output
    assert "Failed login attempts: 1" in output
    assert "Package 'logstats' has been uninstalled." in output
    assert "UNKNOWN_COMMAND" in output
    assert not (app / "modules" / "logstats").exists()


def test_python_module_runs_when_python_is_not_on_path(tmp_path: Path) -> None:
    alias = Path(os.environ.get("LOCALAPPDATA", "")) / "Microsoft" / "WindowsApps" / "python.exe"
    if not alias.is_file():
        pytest.skip("The Windows Python execution alias is not installed.")
    app = temporary_jojo_copy(tmp_path)
    env = os.environ.copy()
    env.pop("JOJO_PYTHON", None)
    env["PATH"] = str(Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32")

    output = run_jojo(app, ["login roman 1234", "install sysmon", "sysmon"], env)

    assert "Package 'sysmon' installed" in output
    assert "CPU:" in output
    assert "RAM:" in output


def test_pipes_history_and_manual_pages_work_in_subprocess(tmp_path: Path) -> None:
    app = temporary_jojo_copy(tmp_path)
    output = run_jojo(app, [
        "login natalia 4321",
        "echo alpha beta | grep -i BETA",
        "ps | grep -i jojo",
        "echo discarded -to upstream.txt | grep discarded",
        "man grep",
        "history",
    ])

    assert "alpha beta" in output
    assert "jojo.exe" in output.lower()
    assert "final command in a pipeline" in output
    assert not (app / "jojo" / "upstream.txt").exists()
    assert "Print input lines containing text" in output
    assert "login <credentials redacted>" in output


def test_background_module_jobs_can_be_killed(tmp_path: Path) -> None:
    app = temporary_jojo_copy(tmp_path)
    module = make_module(
        tmp_path / "slowmod",
        "slowmod",
        "import time\ntime.sleep(30)\nprint('finished')\n",
    )
    repository = tmp_path / "test-repo"
    run_jpm(module, repository)
    for path in repository.iterdir():
        shutil.copy2(path, app / "repo" / path.name)
    packages = json.loads((app / "repo" / "packages.json").read_text(encoding="utf-8"))
    existing = json.loads((ROOT / "repo" / "packages.json").read_text(encoding="utf-8"))
    (app / "repo" / "packages.json").write_text(
        json.dumps(existing + packages, indent=2) + "\n",
        encoding="utf-8",
    )

    output = run_jojo(app, [
        "login roman 1234",
        "install slowmod",
        "slowmod &",
        "jobs",
        "kill 1",
        "jobs",
        "install slowmod",
        "slowmod &",
        "uninstall slowmod",
        "jobs",
    ])

    assert "[1] started (PID " in output
    assert "Job 1 terminated." in output
    assert "[1] Done (exit 1)" in output
    assert "[2] started (PID " in output
    assert "Package 'slowmod' has been uninstalled." in output
    assert "[2] Done (exit 1)" in output
    assert not (app / "modules" / "slowmod").exists()


def test_installer_rejects_package_with_wrong_hash(tmp_path: Path) -> None:
    app = temporary_jojo_copy(tmp_path)
    packages_path = app / "repo" / "packages.json"
    packages = json.loads(packages_path.read_text(encoding="utf-8"))
    next(package for package in packages if package["name"] == "logstats")["sha256"] = "0" * 64
    packages_path.write_text(json.dumps(packages, indent=2) + "\n", encoding="utf-8")

    output = run_jojo(app, ["login roman 1234", "install logstats"])

    assert "SHA-256 verification failed" in output
    assert not (app / "modules" / "logstats").exists()


def test_installer_rejects_archive_path_traversal(tmp_path: Path) -> None:
    app = temporary_jojo_copy(tmp_path)
    archive_path = app / "repo" / "escape-1.0.0.zip"
    with zipfile.ZipFile(archive_path, "w") as archive:
        archive.writestr(
            "module.pkg",
            "module escape\nversion 1.0.0\ndescription unsafe archive\n"
            "exec escape python main.py\n",
        )
        archive.writestr("../escaped.txt", "outside the module directory")

    package = {
        "name": "escape",
        "version": "1.0.0",
        "filename": archive_path.name,
        "url": archive_path.name,
        "sha256": hashlib.sha256(archive_path.read_bytes()).hexdigest(),
        "description": "unsafe test package",
    }
    packages_path = app / "repo" / "packages.json"
    packages = json.loads(packages_path.read_text(encoding="utf-8"))
    packages.append(package)
    packages_path.write_text(json.dumps(packages, indent=2) + "\n", encoding="utf-8")

    output = run_jojo(app, ["login roman 1234", "install escape"])

    assert "path outside its module directory" in output.lower()
    assert not (tmp_path / "escaped.txt").exists()
    assert not (app / "modules" / "escape").exists()
