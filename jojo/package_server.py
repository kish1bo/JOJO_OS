#!/usr/bin/env python3
"""Serve JOJO ZIP packages and the repository's string-only JSON index."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import zipfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import unquote, urlsplit


ROOT = Path(__file__).resolve().parent
DEFAULT_REPOSITORY = ROOT / "repo"


def read_manifest(contents: str, filename: str) -> dict[str, str] | None:
    values: dict[str, str] = {}
    commands: list[str] = []
    for raw_line in contents.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        key, _, value = line.partition(" ")
        value = value.strip()
        if key in {"module", "version", "description"}:
            values[key] = value
        elif key == "command":
            command = value.split(maxsplit=1)
            if command:
                commands.append(command[0])
        elif key == "exec":
            command = value.split(maxsplit=1)
            if command:
                commands.append(command[0])

    if not values.get("module") or not values.get("version"):
        return None
    return {
        "name": values["module"],
        "version": values["version"],
        "description": values.get("description", ""),
        "entry": values["module"],
        "commands": ", ".join(commands),
        "filename": filename,
    }


def manifest_for_package(path: Path) -> dict[str, str] | None:
    try:
        if path.suffix.lower() == ".zip":
            with zipfile.ZipFile(path) as archive:
                manifest = archive.read("module.pkg").decode("utf-8")
        else:
            manifest = path.read_text(encoding="utf-8")
    except (OSError, UnicodeError, KeyError, zipfile.BadZipFile):
        return None
    return read_manifest(manifest, path.name)


def package_index(repository: Path, base_url: str) -> list[dict[str, str]]:
    index_path = repository / "packages.json"
    if index_path.is_file():
        loaded = json.loads(index_path.read_text(encoding="utf-8"))
        if not isinstance(loaded, list):
            raise ValueError("packages.json must contain an array")
        packages: list[dict[str, str]] = []
        for record in loaded:
            if not isinstance(record, dict) or any(
                not isinstance(key, str) or not isinstance(value, str)
                for key, value in record.items()
            ):
                raise ValueError("Every packages.json field must be a string")
            filename = record.get("filename", "")
            if not filename or Path(filename).name != filename or Path(filename).suffix.lower() not in {".zip", ".pkg"}:
                raise ValueError("packages.json contains an unsafe package filename")
            package = dict(record)
            package["url"] = f"{base_url}/packages/{filename}"
            packages.append(package)
        return packages

    packages = []
    if repository.is_dir():
        for path in sorted(repository.iterdir()):
            if path.is_file() and path.suffix.lower() in {".zip", ".pkg"}:
                manifest = manifest_for_package(path)
                if manifest is None:
                    continue
                manifest["sha256"] = hashlib.sha256(path.read_bytes()).hexdigest()
                manifest["url"] = f"{base_url}/packages/{path.name}"
                packages.append(manifest)
    return packages


def create_handler(repository: Path, public_url: str | None):
    class ModuleRepositoryHandler(BaseHTTPRequestHandler):
        server_version = "JOJO-Module-Repository/2.0"

        def send_bytes(self, status: int, content_type: str, body: bytes) -> None:
            self.send_response(status)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(body)

        def do_HEAD(self) -> None:
            self.do_GET()

        def do_GET(self) -> None:
            request_path = unquote(urlsplit(self.path).path)
            if request_path in {"/", "/index.json", "/packages.json"}:
                base_url = (public_url or
                            f"http://{self.headers.get('Host', '127.0.0.1')}").rstrip("/")
                try:
                    packages = package_index(repository, base_url)
                except (OSError, ValueError, json.JSONDecodeError) as error:
                    self.send_error(500, f"Could not read repository index: {error}")
                    return
                body = (json.dumps(packages, ensure_ascii=False, indent=2) + "\n").encode("utf-8")
                self.send_bytes(200, "application/json; charset=utf-8", body)
                return

            segments = request_path.split("/")
            if len(segments) == 3 and segments[1] in {"packages", "modules"}:
                filename = segments[2]
                if (not filename or Path(filename).name != filename or
                        Path(filename).suffix.lower() not in {".zip", ".pkg"}):
                    self.send_error(404, "Package not found")
                    return
                package = repository / filename
                if not package.is_file():
                    self.send_error(404, "Package not found")
                    return
                try:
                    self.send_bytes(200, "application/octet-stream", package.read_bytes())
                except OSError:
                    self.send_error(500, "Could not read package")
                return

            self.send_error(404, "Not found")

        def log_message(self, fmt: str, *args: object) -> None:
            print(f"[{self.log_date_time_string()}] {fmt % args}")

    return ModuleRepositoryHandler


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default=os.environ.get("JOJO_PACKAGE_HOST", "127.0.0.1"))
    parser.add_argument("--port", type=int, default=int(os.environ.get("JOJO_PACKAGE_PORT", "8080")))
    parser.add_argument("--repository", "--modules", dest="repository", type=Path,
                        default=DEFAULT_REPOSITORY)
    parser.add_argument(
        "--public-url",
        default=os.environ.get("JOJO_PACKAGE_PUBLIC_URL"),
        help="Public HTTP(S) base URL used in generated package download links.",
    )
    args = parser.parse_args()
    repository = args.repository.resolve()
    repository.mkdir(parents=True, exist_ok=True)
    server = ThreadingHTTPServer(
        (args.host, args.port), create_handler(repository, args.public_url)
    )
    print(f"JOJO module index: http://{args.host}:{args.port}/packages.json")
    print(f"Serving packages from: {repository}")
    if args.host not in {"127.0.0.1", "::1", "localhost"}:
        print("Warning: network binding enabled; use a trusted network and HTTPS reverse proxy.")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nStopping JOJO module repository.")
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
