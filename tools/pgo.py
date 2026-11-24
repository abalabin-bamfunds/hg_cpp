#!/usr/bin/env python3
"""Train and use GCC profile data for the release-pgo CMake preset."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess


ROOT = Path(__file__).resolve().parents[1]
BUILD_DIR = ROOT / "build" / "release-pgo"
PROFILE_DIR = BUILD_DIR / "pgo-data"
MANIFEST = BUILD_DIR / "pgo-training.json"
EXCLUDED_CACHE_KEYS = {
    "CMAKE_CACHEFILE_DIR",
    "CMAKE_HOME_DIRECTORY",
    "HG_PGO_MODE",
}
TOOLCHAIN_FILE_KEYS = {
    "CMAKE_TOOLCHAIN_FILE",
    "CMAKE_PROJECT_INCLUDE",
    "CMAKE_PROJECT_INCLUDE_BEFORE",
    "CMAKE_USER_MAKE_RULES_OVERRIDE",
    "CMAKE_USER_MAKE_RULES_OVERRIDE_CXX",
}


def run(command: list[str]) -> None:
    print("+", " ".join(command), flush=True)
    result = subprocess.run(command, cwd=ROOT, check=False)
    if result.returncode:
        raise SystemExit(result.returncode)


def source_fingerprint() -> str:
    paths = subprocess.run(
        ["git", "ls-files", "--cached", "--others", "--exclude-standard", "-z"],
        cwd=ROOT,
        check=True,
        stdout=subprocess.PIPE,
    ).stdout.split(b"\0")
    digest = hashlib.sha256()

    for encoded_path in sorted(set(paths)):
        if not encoded_path:
            continue
        relative_path = os.fsdecode(encoded_path)
        path = ROOT / relative_path
        if not path.is_file():
            continue

        digest.update(encoded_path)
        digest.update(b"\0")
        with path.open("rb") as source:
            while chunk := source.read(1024 * 1024):
                digest.update(chunk)

    return digest.hexdigest()


def cmake_cache() -> dict[str, str]:
    cache_file = BUILD_DIR / "CMakeCache.txt"
    if not cache_file.is_file():
        raise SystemExit(f"CMake did not create {cache_file}")

    values = {}
    for line in cache_file.read_text().splitlines():
        if not line or line.startswith("//") or line.startswith("#"):
            continue
        key, separator, value = line.partition("=")
        if not separator:
            continue
        key = key.split(":", 1)[0]
        if key not in EXCLUDED_CACHE_KEYS and not key.startswith("HG_HAS_"):
            values[key] = value
    return values


def compiler_identity(values: dict[str, str]) -> dict[str, object]:
    compiler = values.get("CMAKE_CXX_COMPILER")
    if not compiler:
        raise SystemExit("CMake cache does not contain CMAKE_CXX_COMPILER")

    command = [compiler, *shlex.split(values.get("CMAKE_CXX_COMPILER_ARG1", "")), "--version"]
    result = subprocess.run(command, cwd=ROOT, check=True, stdout=subprocess.PIPE, text=True)
    return {"command": command[:-1], "version": result.stdout.strip()}


def toolchain_fingerprints(values: dict[str, str]) -> dict[str, str]:
    fingerprints = {}
    for key in TOOLCHAIN_FILE_KEYS:
        for filename in values.get(key, "").split(";"):
            if not filename:
                continue
            path = Path(filename)
            if not path.is_absolute():
                path = ROOT / path
            if path.is_file():
                fingerprints[f"{key}:{path.resolve()}"] = hashlib.sha256(path.read_bytes()).hexdigest()
    return fingerprints


def configuration_fingerprint(cmake: str) -> tuple[str, dict[str, object]]:
    values = cmake_cache()
    configuration = {
        "cache": values,
        "compiler": compiler_identity(values),
        "cmake_version": subprocess.run(
            [cmake, "--version"], cwd=ROOT, check=True, stdout=subprocess.PIPE, text=True
        ).stdout.strip(),
        "toolchain_files": toolchain_fingerprints(values),
    }
    serialized = json.dumps(configuration, sort_keys=True, separators=(",", ":")).encode()
    return hashlib.sha256(serialized).hexdigest(), configuration


def configure(cmake: str, mode: str) -> None:
    run(
        [
            cmake,
            "--preset",
            "release-pgo",
            f"-DHG_PGO_MODE={mode}",
            f"-DHG_PGO_PROFILE_DIR={PROFILE_DIR}",
        ]
    )


def build(cmake: str, targets: list[str], jobs: int) -> None:
    run(
        [
            cmake,
            "--build",
            str(BUILD_DIR),
            "--target",
            *targets,
            "--parallel",
            str(jobs),
        ]
    )


def add_common_options(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--cmake", default=os.environ.get("CMAKE", "cmake"))
    parser.add_argument("--jobs", type=int, default=8)


def parser() -> argparse.ArgumentParser:
    result = argparse.ArgumentParser(description=__doc__)
    commands = result.add_subparsers(dest="action", required=True)

    train = commands.add_parser("train", help="build instrumented targets and run a training workload")
    add_common_options(train)
    train.add_argument("--target", action="append", required=True, help="CMake target to build and optimize")
    train.add_argument("workload", nargs=argparse.REMAINDER, help="workload argv after --")

    profile_use = commands.add_parser("profile-use", help="build the trained targets with GCC profile data")
    add_common_options(profile_use)
    return result


def train(args: argparse.Namespace) -> None:
    workload = args.workload
    if workload and workload[0] == "--":
        workload = workload[1:]
    if not workload:
        raise SystemExit("train requires a workload command after --")
    if args.jobs < 1:
        raise SystemExit("--jobs must be at least 1")
    if len(args.target) != len(set(args.target)):
        raise SystemExit("each --target may appear only once")

    source_before = source_fingerprint()
    shutil.rmtree(PROFILE_DIR, ignore_errors=True)
    PROFILE_DIR.mkdir(parents=True)
    MANIFEST.unlink(missing_ok=True)

    configure(args.cmake, "GENERATE")
    build(args.cmake, args.target, args.jobs)
    if source_fingerprint() != source_before:
        raise SystemExit("Source contents changed while configuring or building; restart the PGO workflow")
    config_fingerprint, config = configuration_fingerprint(args.cmake)

    run(workload)

    profiles = sorted(PROFILE_DIR.rglob("*.gcda"))
    nonempty_profiles = [profile for profile in profiles if profile.stat().st_size]
    if not nonempty_profiles:
        raise SystemExit(
            "The training command produced no non-empty GCC .gcda profiles. "
            "Run a workload that loads and exercises the selected targets, and exit normally."
        )

    source_after = source_fingerprint()
    if source_after != source_before:
        raise SystemExit("Source or build configuration changed during training; restart the PGO workflow")
    config_after_fingerprint, _ = configuration_fingerprint(args.cmake)
    if config_after_fingerprint != config_fingerprint:
        raise SystemExit("Effective build configuration changed during training; restart the PGO workflow")

    metadata = {
        "schema": 1,
        "source_fingerprint": source_after,
        "configuration_fingerprint": config_fingerprint,
        "configuration": config,
        "targets": args.target,
        "workload": workload,
        "profile_count": len(profiles),
    }
    MANIFEST.write_text(json.dumps(metadata, indent=2) + "\n")
    print(f"Recorded {len(profiles)} GCC profiles for targets: {', '.join(args.target)}")


def profile_use(args: argparse.Namespace) -> None:
    if args.jobs < 1:
        raise SystemExit("--jobs must be at least 1")
    if not MANIFEST.is_file():
        raise SystemExit("No PGO training record. Run tools/pgo.py train before profile-use.")

    metadata = json.loads(MANIFEST.read_text())
    if metadata.get("schema") != 1:
        raise SystemExit(f"Unsupported PGO training record schema in {MANIFEST}")
    if source_fingerprint() != metadata["source_fingerprint"]:
        raise SystemExit("Source contents changed after training; rerun tools/pgo.py train before profile-use")

    configure(args.cmake, "USE")
    config_fingerprint, config = configuration_fingerprint(args.cmake)
    if config_fingerprint != metadata["configuration_fingerprint"]:
        old_config = metadata["configuration"]
        changed = [
            key
            for key in sorted(set(old_config["cache"]) | set(config["cache"]))
            if old_config["cache"].get(key) != config["cache"].get(key)
        ]
        changed.extend(
            key
            for key in ("compiler", "cmake_version", "toolchain_files")
            if old_config[key] != config[key]
        )
        raise SystemExit(
            "Compiler or build configuration changed after training; restart the PGO workflow. "
            "Changed settings: "
            + ", ".join(changed)
        )

    build(args.cmake, metadata["targets"], args.jobs)


def main() -> None:
    args = parser().parse_args()
    if args.action == "train":
        train(args)
    else:
        profile_use(args)


if __name__ == "__main__":
    main()
