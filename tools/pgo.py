#!/usr/bin/env python3
"""Build release-pgo targets and Linux wheels with GCC profile data."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
BUILD_DIR = ROOT / "build" / "release-pgo"
PROFILE_DIR = BUILD_DIR / "pgo-data"
MANIFEST = BUILD_DIR / "pgo-training.json"
EXCLUDED_CACHE_KEYS = {
    "CMAKE_CACHEFILE_DIR",
    "CMAKE_HOME_DIRECTORY",
    "HG_PGO_MODE",
    "CMAKE_INSTALL_PREFIX",
    "CMAKE_STAGING_PREFIX",
    "_GNUInstallDirs_LAST_CMAKE_INSTALL_PREFIX",
    "SKBUILD_METADATA_DIR",
    "SKBUILD_NULL_DIR",
    "SKBUILD_PLATLIB_DIR",
    "SKBUILD_HEADERS_DIR",
    "SKBUILD_DATA_DIR",
    "SKBUILD_SCRIPTS_DIR",
}
TOOLCHAIN_FILE_KEYS = {
    "CMAKE_TOOLCHAIN_FILE",
    "CMAKE_PROJECT_INCLUDE",
    "CMAKE_PROJECT_INCLUDE_BEFORE",
    "CMAKE_USER_MAKE_RULES_OVERRIDE",
    "CMAKE_USER_MAKE_RULES_OVERRIDE_CXX",
}
SOURCE_CACHE_DIR_NAMES = {".git", ".lanes", "__pycache__", ".pytest_cache", ".mypy_cache", ".ruff_cache"}


def run(command: list[str], cwd: Path = ROOT, environment: dict[str, str] | None = None) -> None:
    print("+", " ".join(command), flush=True)
    result = subprocess.run(command, cwd=cwd, env=environment, check=False)
    if result.returncode:
        raise SystemExit(result.returncode)


def source_fingerprint(source_root: Path | None = None, excluded_paths: set[Path] | None = None) -> str:
    root = (source_root or ROOT).resolve()
    excluded = {path.resolve() for path in excluded_paths or set()}
    digest = hashlib.sha256()

    def is_excluded(path: Path) -> bool:
        resolved = path.resolve()
        return any(resolved == directory or directory in resolved.parents for directory in excluded)

    paths: list[Path] = []
    try:
        repository = subprocess.run(
            ["git", "rev-parse", "--show-toplevel"],
            cwd=root,
            check=False,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
        )
    except FileNotFoundError:
        repository = None
    if repository and repository.returncode == 0 and Path(os.fsdecode(repository.stdout).strip()).resolve() == root:
        tracked = subprocess.run(
            ["git", "ls-files", "--cached", "--others", "--exclude-standard", "-z"],
            cwd=root,
            check=True,
            stdout=subprocess.PIPE,
        ).stdout.split(b"\0")
        paths = [root / os.fsdecode(path) for path in tracked if path]
    else:
        for directory, names, filenames in os.walk(root):
            current = Path(directory)
            names[:] = sorted(
                name
                for name in names
                if name not in SOURCE_CACHE_DIR_NAMES
                and not name.endswith(".egg-info")
                and not is_excluded(current / name)
            )
            paths.extend(current / name for name in filenames)

    for path in sorted(paths, key=lambda item: item.relative_to(root).as_posix()):
        if not path.is_file() or path.is_symlink() or path.suffix == ".pyc" or is_excluded(path):
            continue
        if any(part in SOURCE_CACHE_DIR_NAMES or part.endswith(".egg-info") for part in path.relative_to(root).parts):
            continue
        relative_path = path.relative_to(root).as_posix().encode()
        digest.update(relative_path)
        digest.update(b"\0")
        with path.open("rb") as source:
            while chunk := source.read(1024 * 1024):
                digest.update(chunk)

    return digest.hexdigest()


def cmake_cache(build_dir: Path | None = None) -> dict[str, str]:
    cache_file = (build_dir or BUILD_DIR) / "CMakeCache.txt"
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


def compiler_identity(values: dict[str, str], source_root: Path | None = None) -> dict[str, object]:
    compiler = values.get("CMAKE_CXX_COMPILER")
    if not compiler:
        raise SystemExit("CMake cache does not contain CMAKE_CXX_COMPILER")

    command = [compiler, *shlex.split(values.get("CMAKE_CXX_COMPILER_ARG1", "")), "--version"]
    result = subprocess.run(command, cwd=source_root or ROOT, check=True, stdout=subprocess.PIPE, text=True)
    return {"command": command[:-1], "version": result.stdout.strip()}


def toolchain_fingerprints(values: dict[str, str], source_root: Path | None = None) -> dict[str, str]:
    fingerprints = {}
    for key in TOOLCHAIN_FILE_KEYS:
        for filename in values.get(key, "").split(";"):
            if not filename:
                continue
            path = Path(filename)
            if not path.is_absolute():
                path = (source_root or ROOT) / path
            if path.is_file():
                fingerprints[f"{key}:{path.resolve()}"] = hashlib.sha256(path.read_bytes()).hexdigest()
    return fingerprints


def configuration_fingerprint(
    cmake: str,
    build_dir: Path | None = None,
    source_root: Path | None = None,
) -> tuple[str, dict[str, object]]:
    root = source_root or ROOT
    values = cmake_cache(build_dir)
    configuration = {
        "cache": values,
        "compiler": compiler_identity(values, root),
        "cmake_version": subprocess.run(
            [cmake, "--version"], cwd=root, check=True, stdout=subprocess.PIPE, text=True
        ).stdout.strip(),
        "toolchain_files": toolchain_fingerprints(values, root),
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

    wheel = commands.add_parser("wheel", help="build a wheel with trained GCC profile data")
    add_common_options(wheel)
    wheel.add_argument("--source-dir", type=Path, default=ROOT)
    wheel.add_argument("--build-dir", type=Path, required=True)
    wheel.add_argument("--wheel-dir", type=Path, required=True)
    wheel.add_argument("--config-setting", action="append", default=[], metavar="KEY=VALUE")
    wheel.add_argument("--training-library-dir", type=Path)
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


def wheel_config_settings(args: argparse.Namespace, build_dir: Path, profile_dir: Path, mode: str) -> list[str]:
    return [
        *args.config_setting,
        f"build-dir={build_dir}",
        "cmake.define.CMAKE_BUILD_TYPE=Release",
        "cmake.define.CMAKE_C_COMPILER_LAUNCHER=",
        "cmake.define.CMAKE_CXX_COMPILER_LAUNCHER=",
        "cmake.define.HG_ENABLE_LTO=ON",
        f"cmake.define.HG_PGO_MODE={mode}",
        f"cmake.define.HG_PGO_PROFILE_DIR={profile_dir}",
    ]


def build_wheel_phase(
    args: argparse.Namespace,
    source_dir: Path,
    build_dir: Path,
    output_dir: Path,
    profile_dir: Path,
    mode: str,
) -> None:
    command = [
        sys.executable,
        "-m",
        "build",
        "--wheel",
        "--no-isolation",
        "--outdir",
        str(output_dir),
    ]
    for setting in wheel_config_settings(args, build_dir, profile_dir, mode):
        command.extend(("--config-setting", setting))
    command.append(str(source_dir))

    environment = os.environ.copy()
    environment["CMAKE_BUILD_PARALLEL_LEVEL"] = str(args.jobs)
    environment["SCCACHE_DISABLE"] = "1"
    run(command, source_dir, environment)


def training_environment(args: argparse.Namespace, site_dir: Path) -> dict[str, str]:
    environment = os.environ.copy()
    python_paths = [str(site_dir)]
    if environment.get("PYTHONPATH"):
        python_paths.append(environment["PYTHONPATH"])
    environment["PYTHONPATH"] = os.pathsep.join(python_paths)

    if args.training_library_dir:
        library_paths = [str(args.training_library_dir.resolve())]
        if environment.get("LD_LIBRARY_PATH"):
            library_paths.append(environment["LD_LIBRARY_PATH"])
        environment["LD_LIBRARY_PATH"] = os.pathsep.join(library_paths)
    return environment


def wheel(args: argparse.Namespace) -> None:
    if args.jobs < 1:
        raise SystemExit("--jobs must be at least 1")

    source_dir = args.source_dir.resolve()
    build_dir = args.build_dir.resolve()
    wheel_dir = args.wheel_dir.resolve()
    if not (source_dir / "pyproject.toml").is_file():
        raise SystemExit(f"--source-dir does not contain pyproject.toml: {source_dir}")
    if any(wheel_dir.glob("*.whl")):
        raise SystemExit(f"--wheel-dir already contains a wheel: {wheel_dir}")

    profile_dir = build_dir / "pgo-data"
    generation_wheel_dir = build_dir / "pgo-generation-wheel"
    profile_use_wheel_dir = build_dir / "pgo-profile-use-wheel"
    training_site_dir = build_dir / "pgo-training-site"
    if build_dir == source_dir or build_dir in source_dir.parents:
        raise SystemExit("--build-dir must not contain --source-dir")
    if wheel_dir == source_dir or wheel_dir in source_dir.parents:
        raise SystemExit("--wheel-dir must not contain --source-dir")
    if (
        build_dir == wheel_dir
        or build_dir in wheel_dir.parents
        or wheel_dir in build_dir.parents
    ):
        raise SystemExit("--build-dir and --wheel-dir must not overlap")
    excluded_paths = {build_dir.resolve(), wheel_dir.resolve()}
    build_dir.mkdir(parents=True, exist_ok=True)
    wheel_dir.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(profile_dir, ignore_errors=True)
    shutil.rmtree(generation_wheel_dir, ignore_errors=True)
    shutil.rmtree(profile_use_wheel_dir, ignore_errors=True)
    shutil.rmtree(training_site_dir, ignore_errors=True)
    generation_wheel_dir.mkdir(parents=True)

    source_before = source_fingerprint(source_dir, excluded_paths)
    build_wheel_phase(args, source_dir, build_dir, generation_wheel_dir, profile_dir, "GENERATE")
    if source_fingerprint(source_dir, excluded_paths) != source_before:
        raise SystemExit("Source contents changed while building the instrumented wheel; restart the PGO build")

    config_fingerprint, _ = configuration_fingerprint(args.cmake, build_dir, source_dir)
    generated_wheels = sorted(generation_wheel_dir.glob("*.whl"))
    if len(generated_wheels) != 1:
        raise SystemExit(f"Expected one instrumented wheel, found {len(generated_wheels)}")

    training_site_dir.mkdir(parents=True)
    run(
        [
            sys.executable,
            "-m",
            "pip",
            "install",
            "--no-deps",
            "--target",
            str(training_site_dir),
            str(generated_wheels[0]),
        ],
        source_dir,
    )
    trainer = source_dir / "tools" / "pgo_train.py"
    if not trainer.is_file():
        raise SystemExit(f"Training workload is missing from --source-dir: {trainer}")
    run(
        [sys.executable, str(trainer), "--source-dir", str(source_dir)],
        source_dir,
        training_environment(args, training_site_dir),
    )

    profiles = sorted(profile_dir.rglob("*.gcda"))
    if not any(profile.stat().st_size for profile in profiles):
        raise SystemExit("The training workload produced no non-empty GCC profiles")
    if source_fingerprint(source_dir, excluded_paths) != source_before:
        raise SystemExit("Source contents changed during profile training; restart the PGO build")
    config_after_fingerprint, _ = configuration_fingerprint(args.cmake, build_dir, source_dir)
    if config_after_fingerprint != config_fingerprint:
        raise SystemExit("Effective build configuration changed during profile training; restart the PGO build")

    shutil.rmtree(generation_wheel_dir, ignore_errors=True)
    shutil.rmtree(training_site_dir, ignore_errors=True)
    profile_use_wheel_dir.mkdir(parents=True)
    build_wheel_phase(args, source_dir, build_dir, profile_use_wheel_dir, profile_dir, "USE")
    final_wheels = sorted(profile_use_wheel_dir.glob("*.whl"))
    if len(final_wheels) != 1:
        raise SystemExit(f"Expected one profile-use wheel, found {len(final_wheels)}")

    if source_fingerprint(source_dir, excluded_paths) != source_before:
        raise SystemExit("Source contents changed while building the profile-use wheel; restart the PGO build")
    config_after_fingerprint, _ = configuration_fingerprint(args.cmake, build_dir, source_dir)
    if config_after_fingerprint != config_fingerprint:
        raise SystemExit("Compiler or build configuration changed after profile training; restart the PGO build")
    final_wheel = wheel_dir / final_wheels[0].name
    if final_wheel.exists():
        raise SystemExit(f"Profile-use wheel already exists: {final_wheel}")
    shutil.move(str(final_wheels[0]), final_wheel)
    print(f"Built {final_wheel} with {len(profiles)} GCC profiles")


def main() -> None:
    args = parser().parse_args()
    if args.action == "train":
        train(args)
    elif args.action == "profile-use":
        profile_use(args)
    else:
        wheel(args)


if __name__ == "__main__":
    main()
