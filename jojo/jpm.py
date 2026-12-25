#!/usr/bin/env python3
"""Package JOJO module directories and maintain the repository index."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import tempfile
import zipfile
from pathlib import Path


DEFAULT_REPOSITORY = Path(__file__).resolve().parent / "repo"


def read_manifest(module_dir: Path) -> dict[str, str]:
    """Read the simple key/value fields used by C++ and return strings only."""
    manifest = module_dir / "module.pkg"
    values: dict[str, str] = {}
    for raw_line in manifest.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        key, _, value = line.partition(" ")
        if key in {"module", "version", "description"}:
            values[key] = value.strip()

    if not values.get("module") or not values.get("version"):
        raise ValueError("module.pkg must declare both module and version")
    for field in ("module", "version"):
        value = values[field]
        if not value[0].isalnum() or any(
            not (character.isalnum() or character in "._-") for character in value
        ):
            raise ValueError(f"unsafe {field} value: {value!r}")
    return {
        "name": values["module"],
        "version": values["version"],
        "description": values.get("description", ""),
    }


def module_files(module_dir: Path) -> list[Path]:
    """Return regular module files, rejecting links and unsafe relative names."""
    files: list[Path] = []
    for path in module_dir.rglob("*"):
        relative = path.relative_to(module_dir)
        if any(part in {".git", "__pycache__"} for part in relative.parts):
            continue
        if path.is_symlink():
            raise ValueError(f"symbolic links are not packaged: {relative}")
        if path.is_file() and path.suffix != ".pyc":
            if relative.is_absolute() or ".." in relative.parts:
                raise ValueError(f"unsafe module path: {relative}")
            files.append(path)
    if module_dir / "module.pkg" not in files:
        raise ValueError("module directory must contain module.pkg")
    return sorted(files)


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def write_index(repo: Path, package: dict[str, str]) -> None:
    index_path = repo / "packages.json"
    packages: list[dict[str, str]] = []
    if index_path.exists():
        loaded = json.loads(index_path.read_text(encoding="utf-8"))
        if not isinstance(loaded, list) or any(
            not isinstance(entry, dict)
            or any(not isinstance(key, str) or not isinstance(value, str)
                   for key, value in entry.items())
            for entry in loaded
        ):
            raise ValueError("packages.json must be an array of string-valued objects")
        packages = loaded

    packages = [
        entry for entry in packages
        if (entry.get("name"), entry.get("version")) !=
        (package["name"], package["version"])
    ]
    packages.append(package)
    packages.sort(key=lambda entry: (entry["name"].lower(), entry["version"]))
    with tempfile.NamedTemporaryFile(
        "w", encoding="utf-8", newline="\n", dir=repo, delete=False
    ) as stream:
        temporary = Path(stream.name)
        json.dump(packages, stream, ensure_ascii=False, indent=2)
        stream.write("\n")
    os.replace(temporary, index_path)


def pack_module(module_dir: Path, repo: Path) -> Path:
    module_dir = module_dir.resolve()
    if not module_dir.is_dir():
        raise ValueError(f"not a module directory: {module_dir}")
    fields = read_manifest(module_dir)
    files = module_files(module_dir)
    repo.mkdir(parents=True, exist_ok=True)
    filename = f"{fields['name']}-{fields['version']}.zip"
    package_path = repo / filename

    with tempfile.NamedTemporaryFile(dir=repo, suffix=".zip", delete=False) as stream:
        temporary_package = Path(stream.name)
    try:
        with zipfile.ZipFile(temporary_package, "w", zipfile.ZIP_DEFLATED) as archive:
            for path in files:
                archive.write(path, path.relative_to(module_dir).as_posix())
        digest = sha256_file(temporary_package)
        package_path.parent.mkdir(parents=True, exist_ok=True)
        os.replace(temporary_package, package_path)
    finally:
        temporary_package.unlink(missing_ok=True)

    package = {
        "name": fields["name"],
        "version": fields["version"],
        "description": fields["description"],
        "entry": fields["name"],
        "filename": filename,
        "url": filename,
        "sha256": digest,
    }
    write_index(repo, package)
    return package_path


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest="action", required=True)
    pack_parser = subparsers.add_parser("pack", help="zip a module and update packages.json")
    pack_parser.add_argument("module_dir", type=Path)
    pack_parser.add_argument("--repo", type=Path, default=DEFAULT_REPOSITORY)
    args = parser.parse_args()

    try:
        package_path = pack_module(args.module_dir, args.repo.resolve())
    except (OSError, ValueError, json.JSONDecodeError, zipfile.BadZipFile) as error:
        parser.error(str(error))
    print(f"Created {package_path}")
    print(f"Updated {args.repo.resolve() / 'packages.json'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
