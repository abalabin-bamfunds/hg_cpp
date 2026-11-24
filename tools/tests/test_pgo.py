import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import pgo


class PGOProvenanceTests(unittest.TestCase):
    def test_source_fingerprint_tracks_content_not_git_index_state(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            subprocess.run(["git", "init", "-q"], cwd=root, check=True)
            (root / ".gitignore").write_text("build/\n.lanes/\n")
            source = root / "source.cpp"
            source.write_text("int value = 1;\n")
            build_output = root / "build" / "generated.o"
            build_output.parent.mkdir()
            build_output.write_text("generated")
            lane_output = root / ".lanes" / "other-lane" / "source.cpp"
            lane_output.parent.mkdir(parents=True)
            lane_output.write_text("another checkout")

            with patch.object(pgo, "ROOT", root):
                before_staging = pgo.source_fingerprint()
                subprocess.run(["git", "add", "source.cpp"], cwd=root, check=True)
                after_staging = pgo.source_fingerprint()
                build_output.write_text("changed build output")
                lane_output.write_text("changed other checkout")
                after_ignored_output = pgo.source_fingerprint()
                source.write_text("int value = 2;\n")
                after_edit = pgo.source_fingerprint()

            self.assertEqual(before_staging, after_staging)
            self.assertEqual(after_staging, after_ignored_output)
            self.assertNotEqual(after_staging, after_edit)

    def test_source_archive_fingerprint_ignores_generated_workspaces(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / "source.cpp"
            source.write_text("int value = 1;\n")
            build_output = root / "build" / "CMakeFiles" / "result.o"
            build_output.parent.mkdir(parents=True)
            build_output.write_text("generated")
            lane_output = root / ".lanes" / "other-lane" / "result.cpp"
            lane_output.parent.mkdir(parents=True)
            lane_output.write_text("another checkout")
            pycache = root / "__pycache__" / "module.pyc"
            pycache.parent.mkdir()
            pycache.write_bytes(b"compiled")

            before = pgo.source_fingerprint(root, {root / "build"})
            build_output.write_text("changed build output")
            lane_output.write_text("changed other checkout")
            pycache.write_bytes(b"changed compiled output")
            after_generated_changes = pgo.source_fingerprint(root, {root / "build"})
            source.write_text("int value = 2;\n")
            after_source_change = pgo.source_fingerprint(root, {root / "build"})

        self.assertEqual(before, after_generated_changes)
        self.assertNotEqual(after_generated_changes, after_source_change)

    def test_configuration_fingerprint_ignores_phase_but_tracks_link_flags_and_compiler(self):
        with tempfile.TemporaryDirectory() as temporary:
            cache = Path(temporary) / "CMakeCache.txt"
            cache.write_text(
                "CMAKE_CXX_COMPILER:FILEPATH=/usr/bin/g++\n"
                "CMAKE_BUILD_TYPE:STRING=Release\n"
                "CMAKE_EXE_LINKER_FLAGS:STRING=-Wl,-O2\n"
                "CMAKE_SHARED_LINKER_FLAGS:STRING=-Wl,-O2\n"
                "HG_ENABLE_LTO:BOOL=ON\n"
                "SKBUILD_DEBUG:BOOL=OFF\n"
                "SKBUILD_PLATLIB_DIR:PATH=/tmp/wheel-one\n"
                "SKBUILD_METADATA_DIR:PATH=/tmp/wheel-one/metadata\n"
                "SKBUILD_NULL_DIR:PATH=/tmp/wheel-one/null\n"
                "_GNUInstallDirs_LAST_CMAKE_INSTALL_PREFIX:PATH=/tmp/wheel-one/platlib\n"
                "HG_PGO_MODE:STRING=GENERATE\n"
                "HG_HAS__flto_auto:INTERNAL=ON\n"
            )
            compiler = {"command": ["/usr/bin/g++"], "version": "GCC 14.3"}
            with (
                patch.object(pgo, "BUILD_DIR", Path(temporary)),
                patch.object(pgo, "compiler_identity", side_effect=lambda values, source_root=None: dict(compiler)),
                patch.object(pgo, "toolchain_fingerprints", return_value={}),
                patch(
                    "pgo.subprocess.run",
                    return_value=type("Result", (), {"stdout": "cmake version 4.3"})(),
                ),
            ):
                trained, configuration = pgo.configuration_fingerprint("cmake")
                cache.write_text(
                    cache.read_text()
                    .replace("HG_PGO_MODE:STRING=GENERATE", "HG_PGO_MODE:STRING=USE")
                    .replace("HG_HAS__flto_auto:INTERNAL=ON", "HG_HAS__flto_auto:INTERNAL=OFF")
                    .replace("SKBUILD_PLATLIB_DIR:PATH=/tmp/wheel-one", "SKBUILD_PLATLIB_DIR:PATH=/tmp/wheel-two")
                    .replace("/tmp/wheel-one/metadata", "/tmp/wheel-two/metadata")
                    .replace("/tmp/wheel-one/null", "/tmp/wheel-two/null")
                    .replace(
                        "_GNUInstallDirs_LAST_CMAKE_INSTALL_PREFIX:PATH=/tmp/wheel-one/platlib",
                        "_GNUInstallDirs_LAST_CMAKE_INSTALL_PREFIX:PATH=/tmp/wheel-two/platlib",
                    )
                )
                same_build = pgo.configuration_fingerprint("cmake")[0]
                cache.write_text(cache.read_text().replace("-Wl,-O2", "-Wl,-O1"))
                changed_link_flags = pgo.configuration_fingerprint("cmake")[0]
                cache.write_text(cache.read_text().replace("SKBUILD_DEBUG:BOOL=OFF", "SKBUILD_DEBUG:BOOL=ON"))
                changed_scikit_build_setting = pgo.configuration_fingerprint("cmake")[0]
                compiler["version"] = "GCC 15.1"
                changed_compiler = pgo.configuration_fingerprint("cmake")[0]

        self.assertIn("CMAKE_EXE_LINKER_FLAGS", configuration["cache"])
        self.assertEqual(trained, same_build)
        self.assertNotEqual(trained, changed_link_flags)
        self.assertNotEqual(changed_link_flags, changed_scikit_build_setting)
        self.assertNotEqual(changed_scikit_build_setting, changed_compiler)


class PGOUseRefusalTests(unittest.TestCase):
    def assert_profile_use_refuses(self, actual_source, actual_configuration, message):
        with tempfile.TemporaryDirectory() as temporary:
            manifest = Path(temporary) / "pgo-training.json"
            trained_configuration = {
                "cache": {"CMAKE_EXE_LINKER_FLAGS": "-Wl,-O2"},
                "compiler": {"version": "GCC 14.3"},
                "cmake_version": "cmake version 4.3",
                "toolchain_files": {},
            }
            manifest.write_text(
                json.dumps(
                    {
                        "schema": 1,
                        "source_fingerprint": "trained-source",
                        "configuration_fingerprint": "trained-config",
                        "configuration": trained_configuration,
                        "targets": ["hg"],
                    }
                )
            )
            with (
                patch.object(pgo, "MANIFEST", manifest),
                patch.object(pgo, "source_fingerprint", return_value=actual_source),
                patch.object(pgo, "configure") as configure,
                patch.object(
                    pgo,
                    "configuration_fingerprint",
                    return_value=("changed-config", actual_configuration),
                ),
                patch.object(pgo, "build") as build,
            ):
                with self.assertRaisesRegex(SystemExit, message):
                    pgo.profile_use(SimpleNamespace(jobs=1, cmake="cmake"))

            build.assert_not_called()
            return configure

    def test_changed_source_refuses_profile_use_before_configure_or_build(self):
        configure = self.assert_profile_use_refuses("changed-source", {}, "Source contents changed")
        configure.assert_not_called()

    def test_changed_build_settings_refuse_profile_use_before_build(self):
        configuration = {
            "cache": {"CMAKE_EXE_LINKER_FLAGS": "-Wl,-O1"},
            "compiler": {"version": "GCC 14.3"},
            "cmake_version": "cmake version 4.3",
            "toolchain_files": {},
        }
        configure = self.assert_profile_use_refuses("trained-source", configuration, "CMAKE_EXE_LINKER_FLAGS")
        configure.assert_called_once_with("cmake", "USE")

    def test_changed_compiler_refuses_profile_use_before_build(self):
        configuration = {
            "cache": {"CMAKE_EXE_LINKER_FLAGS": "-Wl,-O2"},
            "compiler": {"version": "GCC 15.1"},
            "cmake_version": "cmake version 4.3",
            "toolchain_files": {},
        }
        configure = self.assert_profile_use_refuses("trained-source", configuration, "compiler")
        configure.assert_called_once_with("cmake", "USE")


class PGOIntegrationTests(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("HG_RUN_PGO_INTEGRATION") == "1", "opt-in GCC/LTO build")
    def test_full_lto_profile_workflow_and_strict_profile_errors(self):
        cmake = os.environ.get("CMAKE") or shutil.which("cmake")
        compiler = os.environ.get("CXX") or shutil.which("g++")
        if not cmake or not compiler:
            self.skipTest("CMake and GCC are required")
        compiler_version = subprocess.run([compiler, "--version"], check=True, text=True, capture_output=True).stdout
        if not re.search(r"\bgcc\b|\bg\+\+", compiler_version, re.IGNORECASE):
            self.skipTest("The PGO integration fixture requires GCC")

        module = Path(__file__).resolve().parents[2] / "cmake" / "BuildOptimizations.cmake"
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / "source"
            source.mkdir()
            build_dir = root / ("b" * 120) / ("c" * 120) / "build"
            mangled_profile_name = str(build_dir / "CMakeFiles/trained.dir/trained.cpp.gcda").replace(os.sep, "#")
            self.assertGreater(len(mangled_profile_name), 255)
            profiles = build_dir / "profiles"
            (source / "CMakeLists.txt").write_text(
                f"""cmake_minimum_required(VERSION 3.31)
project(pgo_fixture LANGUAGES CXX)
option(HG_ENABLE_LTO "" ON)
set(HG_PGO_MODE OFF CACHE STRING "")
set(HG_PGO_PROFILE_DIR "${{CMAKE_BINARY_DIR}}/profiles" CACHE PATH "")
include("{module.as_posix()}")
add_subdirectory(dependency)
add_executable(trained trained.cpp)
target_link_libraries(trained PRIVATE training_dependency)
add_executable(untrained untrained.cpp)
"""
            )
            dependency = source / "dependency"
            dependency.mkdir()
            (dependency / "CMakeLists.txt").write_text(
                "add_library(training_dependency STATIC used.cpp unused.cpp)\n"
            )
            (dependency / "used.cpp").write_text("int dependency_value() { return 1; }\n")
            (dependency / "unused.cpp").write_text("int unused_dependency_value() { return 2; }\n")
            trained_source = source / "trained.cpp"
            trained_source.write_text(
                """int dependency_value();
__attribute__((noinline)) int evaluate(int value) {
    if (value > 0) return value + 1;
    return value - 1;
}
int main() { return evaluate(5) + dependency_value() == 7 ? 0 : 1; }
"""
            )
            (source / "untrained.cpp").write_text(
                """__attribute__((noinline)) int evaluate(int value) {
    if (value > 0) return value + 1;
    return value - 1;
}
int main() { return evaluate(5) == 6 ? 0 : 1; }
"""
            )

            def invoke(*command: str, success: bool = True) -> subprocess.CompletedProcess[str]:
                result = subprocess.run(
                    [cmake, *command], cwd=source, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT
                )
                self.assertEqual(result.returncode == 0, success, result.stdout)
                return result

            missing_profiles = invoke(
                "-S",
                str(source),
                "-B",
                str(root / "missing"),
                f"-DCMAKE_CXX_COMPILER={compiler}",
                "-DCMAKE_BUILD_TYPE=Release",
                "-DHG_ENABLE_LTO=ON",
                "-DHG_PGO_MODE=USE",
                f"-DHG_PGO_PROFILE_DIR={root / 'missing-profiles'}",
                success=False,
            )
            self.assertIn("requires GCC .gcda profiles", missing_profiles.stdout)

            invoke(
                "-S",
                str(source),
                "-B",
                str(build_dir),
                f"-DCMAKE_CXX_COMPILER={compiler}",
                "-DCMAKE_BUILD_TYPE=Release",
                "-DHG_ENABLE_LTO=ON",
                "-DHG_PGO_MODE=GENERATE",
                f"-DHG_PGO_PROFILE_DIR={profiles}",
            )
            invoke("--build", str(build_dir), "--target", "trained", "untrained", "--parallel", "2")
            subprocess.run([str(build_dir / "trained")], cwd=source, check=True)
            self.assertTrue(list(profiles.rglob("*.gcda")))
            self.assertFalse(list(profiles.rglob("*unused.cpp.gcda")))

            invoke("-S", str(source), "-B", str(build_dir), "-DHG_PGO_MODE=USE")
            invoke("--build", str(build_dir), "--target", "trained", "--parallel", "2")
            missing_target_profile = invoke(
                "--build", str(build_dir), "--target", "untrained", "--parallel", "2", success=False
            )
            self.assertIn("missing-profile", missing_target_profile.stdout)

            trained_source.write_text(
                """__attribute__((noinline)) int evaluate(int value) {
    if (value > 0) {
        if (value > 1) return value + 2;
        return value + 1;
    }
    return value - 1;
}
int main() { return evaluate(5) == 7 ? 0 : 1; }
"""
            )
            invoke("-S", str(source), "-B", str(build_dir), "-DHG_PGO_MODE=USE")
            coverage_mismatch = invoke(
                "--build", str(build_dir), "--target", "trained", "--parallel", "2", success=False
            )
            self.assertIn("coverage-mismatch", coverage_mismatch.stdout)


if __name__ == "__main__":
    unittest.main()
