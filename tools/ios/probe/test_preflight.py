import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

import preflight


ROOT = Path(__file__).resolve().parents[3]


def build_settings(rxprobe_overrides="", reference_overrides=""):
    return "\n".join((
        "Build settings for action build and target RxProbe:",
        "    ARCHS = arm64",
        "    CODE_SIGNING_ALLOWED = NO",
        "    CODE_SIGNING_REQUIRED = NO",
        "    CLANG_LINK_OBJC_RUNTIME = YES",
        "    CLANG_ENABLE_OBJC_ARC = YES",
        "    CONFIGURATION = Release",
        "    GENERATE_INFOPLIST_FILE = YES",
        "    INFOPLIST_KEY_UIApplicationSceneManifest_Generation = YES",
        "    IPHONEOS_DEPLOYMENT_TARGET = 18.0",
        "    LD_RUNPATH_SEARCH_PATHS = @executable_path/Frameworks",
        "    MACH_O_TYPE = mh_execute",
        "    OTHER_LDFLAGS = -framework UIKit -framework Foundation -framework UniformTypeIdentifiers -framework CoreGraphics -lz",
        "    PRODUCT_BUNDLE_IDENTIFIER = com.recompilex.RxProbe",
        "    SDKROOT = iphoneos26.5",
        rxprobe_overrides,
        "Build settings for action build and target RxReference:",
        "    ARCHS = arm64",
        "    CODE_SIGNING_ALLOWED = NO",
        "    CODE_SIGNING_REQUIRED = NO",
        "    CONFIGURATION = Release",
        "    IPHONEOS_DEPLOYMENT_TARGET = 18.0",
        "    LD_DYLIB_INSTALL_NAME = @rpath/RxReference.framework/RxReference",
        "    MACH_O_TYPE = mh_dylib",
        "    PRODUCT_BUNDLE_IDENTIFIER = com.recompilex.RxProbe.RxReference",
        "    SDKROOT = iphoneos26.5",
        reference_overrides,
    ))


def xcode_project(link_inputs):
    target_id = "A" * 24
    phase_id = "B" * 24
    entries = []
    file_ids = []
    for index, input_name in enumerate(link_inputs, start=1):
        build_id = f"{index:024X}"
        reference_id = f"{index + 100:024X}"
        file_ids.append(build_id)
        entries.extend((
            f"{build_id} /* {input_name} in Frameworks */ = {{ isa = PBXBuildFile; fileRef = {reference_id} /* {input_name} */; }};",
            f"{reference_id} /* {input_name} */ = {{ isa = PBXFileReference; name = {input_name}; }};",
        ))
    return "\n".join((
        "{",
        f"{target_id} /* RxProbe */ = {{ isa = PBXNativeTarget; buildPhases = ({phase_id} /* Frameworks */,); name = RxProbe; }};",
        f"{phase_id} /* Frameworks */ = {{ isa = PBXFrameworksBuildPhase; files = ({', '.join(file_ids)}); }};",
        *entries,
        "}",
    ))


class RxProbePreflightTests(unittest.TestCase):
    def test_current_source_and_link_configuration_pass(self):
        self.assertEqual(preflight.audit_project(ROOT), [])

    def test_missing_coregraphics_link_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for relative in (
                "tools/ios/probe/CMakeLists.txt",
                "tools/ios/probe/Main.mm",
                "tools/ios/probe/Probe.cpp",
                "tools/ios/probe/IpaArchive.cpp",
                "tools/ios/build-rx-probe.sh",
                "tools/ios/package-rx-probe-app.sh",
                "tools/ios/package-unsigned-ipa.sh",
                "tools/ios/probe/test-host.sh",
                "tools/ios/probe/verify_artifacts.py",
                "tools/ios/probe/app_provenance.py",
                "tools/ios/probe/recovery_archive.py",
                "tools/ios/probe/build-directory.sh",
                "tools/ios/probe/test_build_directory.py",
                "tools/ios/probe/test_recovery_archive.py",
                "tools/ios/build-local.sh",
                "tools/ios/install-local-build-launcher.sh",
                "tools/ios/probe/local_build.py",
                "tools/ios/probe/test_local_build.py",
                "tools/ios/preflight-rxprobe.sh",
                ".github/workflows/rx-probe.yml",
                ".github/workflows/rx-probe-toolchain.yml",
                "codemagic.yaml",
            ):
                destination = root / relative
                destination.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(ROOT / relative, destination)
            cmake = root / "tools/ios/probe/CMakeLists.txt"
            cmake.write_text(cmake.read_text().replace('"-framework CoreGraphics"', '"-framework MissingGraphics"'))
            errors = preflight.audit_project(root)
            self.assertTrue(any("does not link -framework CoreGraphics" in error for error in errors))

    def test_duplicate_objc_runtime_link_warning_is_advisory(self):
        warning = "warning: ignoring duplicate libraries: '-lobjc'"
        self.assertEqual(preflight.audit_build_log(warning), [])
        self.assertEqual(len(preflight.build_log_advisories(warning)), 1)
        self.assertTrue(preflight.audit_build_log(warning + "\n** BUILD FAILED **"))

    def test_generated_cache_checks_cmake_target_triplet(self):
        with tempfile.TemporaryDirectory() as directory:
            build = Path(directory)
            (build / "CMakeCache.txt").write_text(
                "CMAKE_GENERATOR:INTERNAL=Xcode\n"
                "CMAKE_SYSTEM_NAME:STRING=iOS\n"
                "CMAKE_OSX_ARCHITECTURES:STRING=arm64\n"
                "CMAKE_OSX_DEPLOYMENT_TARGET:STRING=18.0\n"
                "CMAKE_OSX_SYSROOT:PATH=/Xcode/iPhoneOS26.5.sdk\n"
            )
            project = build / "RxProbe.xcodeproj"
            project.mkdir()
            (project / "project.pbxproj").write_text("generated project")
            self.assertEqual(preflight.audit_build_directory(build), [])
            cache = build / "CMakeCache.txt"
            cache.write_text(cache.read_text().replace("CMAKE_OSX_DEPLOYMENT_TARGET:STRING=18.0",
                                                      "CMAKE_OSX_DEPLOYMENT_TARGET:STRING=18.0.0"))
            self.assertEqual(preflight.audit_build_directory(build), [])
            cache.write_text(cache.read_text().replace("arm64", "x86_64"))
            self.assertTrue(any("CMAKE_OSX_ARCHITECTURES" in error for error in preflight.audit_build_directory(build)))

    def test_effective_rxprobe_and_reference_release_settings_pass(self):
        self.assertEqual(preflight.audit_build_settings(build_settings()), [])

    def test_framework_dependencies_may_be_in_target_framework_build_phase(self):
        settings = build_settings().replace(
            "-framework UIKit -framework Foundation -framework UniformTypeIdentifiers -framework CoreGraphics -lz", "")
        inputs = ("UIKit.framework", "Foundation.framework", "UniformTypeIdentifiers.framework",
                  "CoreGraphics.framework", "libz.tbd")
        self.assertEqual(preflight.audit_build_settings(settings, xcode_project(inputs)), [])

    def test_confirmed_missing_framework_in_both_representations_is_rejected(self):
        settings = build_settings().replace("-framework CoreGraphics", "")
        inputs = ("UIKit.framework", "Foundation.framework", "UniformTypeIdentifiers.framework", "libz.tbd")
        errors = preflight.audit_build_settings(settings, xcode_project(inputs))
        self.assertTrue(any("framework build phase omit required CoreGraphics" in error for error in errors))

    def test_unparseable_dependency_representation_is_reported_as_advisory(self):
        settings = build_settings().replace(
            "-framework UIKit -framework Foundation -framework UniformTypeIdentifiers -framework CoreGraphics -lz", "")
        advisories = []
        self.assertEqual(preflight.audit_build_settings(settings, "not a generated project", advisories), [])
        self.assertTrue(any("dependency representation is uncertain" in item for item in advisories))

    def test_default_objc_runtime_and_normalized_deployment_version_are_accepted(self):
        settings = build_settings().replace("    CLANG_LINK_OBJC_RUNTIME = YES\n", "")
        settings = settings.replace("IPHONEOS_DEPLOYMENT_TARGET = 18.0", "IPHONEOS_DEPLOYMENT_TARGET = 18.0.0")
        advisories = []
        self.assertEqual(preflight.audit_build_settings(settings, advisories=advisories), [])
        self.assertTrue(any("Xcode's default is relied on" in item for item in advisories))

    def test_effective_sdk_is_compared_to_selected_xcode_sdk(self):
        settings = build_settings().replace("SDKROOT = iphoneos26.5", "SDKROOT = iphoneos26.4", 1)
        errors = preflight.audit_build_settings(settings, sdk_version="26.5")
        self.assertTrue(any("expected iPhoneOS SDK 26.5" in error for error in errors))
        settings = build_settings().replace("SDKROOT = iphoneos26.5", "SDKROOT = iphoneos", 1)
        advisories = []
        self.assertEqual(preflight.audit_build_settings(settings, advisories=advisories, sdk_version="26.5"), [])
        self.assertTrue(any("omits a version" in item for item in advisories))

    def test_unrelated_target_and_debug_settings_cannot_satisfy_release_audit(self):
        text = "\n".join((
            "Build settings for action build and target Unrelated:",
            "    ARCHS = arm64",
            "    CONFIGURATION = Release",
            "    SDKROOT = iphoneos",
            "Build settings for action build and target RxProbe:",
            "    ARCHS = x86_64",
            "    CONFIGURATION = Debug",
            "    SDKROOT = macosx",
            build_settings(),
        ))
        self.assertEqual(preflight.audit_build_settings(text), [])

    def test_effective_release_settings_reject_arch_sdk_signing_link_and_runpath(self):
        text = build_settings().replace("ARCHS = arm64", "ARCHS = x86_64", 1)
        text = text.replace("SDKROOT = iphoneos26.5", "SDKROOT = macosx", 1)
        text = text.replace("CODE_SIGNING_ALLOWED = NO", "CODE_SIGNING_ALLOWED = YES", 1)
        text = text.replace("CoreGraphics", "OtherFramework", 1)
        text = text.replace("@executable_path/Frameworks", "@loader_path/Frameworks", 1)
        errors = preflight.audit_build_settings(text)
        self.assertTrue(any("ARCHS" in error for error in errors))
        self.assertTrue(any("SDKROOT" in error for error in errors))
        self.assertTrue(any("CODE_SIGNING_ALLOWED" in error for error in errors))
        self.assertTrue(any("CoreGraphics" in error for error in errors))
        self.assertTrue(any("runpaths" in error for error in errors))

    def test_effective_settings_require_default_objc_runtime_and_framework_install_name(self):
        text = build_settings().replace("CLANG_LINK_OBJC_RUNTIME = YES", "CLANG_LINK_OBJC_RUNTIME = NO")
        text = text.replace("@rpath/RxReference.framework/RxReference", "@rpath/wrong.framework/wrong")
        errors = preflight.audit_build_settings(text)
        self.assertTrue(any("CLANG_LINK_OBJC_RUNTIME" in error for error in errors))
        self.assertTrue(any("LD_DYLIB_INSTALL_NAME" in error for error in errors))

    def test_previous_actual_compile_and_link_failures_are_fatal_but_duplicate_objc_is_not(self):
        previous_failure = "\n".join((
            "Main.mm:170: error: property ‘data’ not found on object of type ‘UTType’",
            "Main.mm:342: error: use of undeclared identifier ‘sender’",
            "Undefined symbols for architecture arm64:",
            '  "_CGRectGetMidX", referenced from:',
            '  "_CGRectGetMidY", referenced from:',
            "warning: ignoring duplicate libraries: '-lobjc'",
            "** BUILD FAILED **",
        ))
        findings = preflight.audit_build_log(previous_failure)
        self.assertEqual(len(findings), 5)
        self.assertTrue(any("UTType.data" in finding for finding in findings))
        self.assertTrue(any("sender" in finding for finding in findings))
        self.assertTrue(any("CGRectGetMidX" in finding for finding in findings))
        self.assertTrue(any("CGRectGetMidY" in finding for finding in findings))
        self.assertTrue(any("Xcode build failed" in finding for finding in findings))
        self.assertEqual(len(preflight.build_log_advisories(previous_failure)), 1)
        self.assertEqual(preflight.audit_build_log("** BUILD SUCCEEDED **"), [])

    def test_codemagic_preflight_precedes_llvm_and_required_sources_are_fetched(self):
        workflow = (ROOT / "codemagic.yaml").read_text()
        self.assertEqual(preflight.codemagic_stage_errors(workflow), [])
        without_preflight = workflow.replace(
            '      - name: Run paid-build preflight before LLVM preparation\n'
            '        script: bash tools/ios/preflight-rxprobe.sh --stamp "$CM_BUILD_DIR/rxprobe-host-preflight.json" --build-dir "$CM_BUILD_DIR/build-rxprobe-preflight"\n',
            "", 1)
        errors = preflight.codemagic_stage_errors(without_preflight)
        self.assertTrue(any("before Zydis and fetch/build LLVM sources" in error for error in errors))

    def test_github_toolchain_preflight_precedes_cache_and_llvm_stages(self):
        workflow = (ROOT / ".github/workflows/rx-probe-toolchain.yml").read_text()
        self.assertEqual(preflight.github_toolchain_stage_errors(workflow), [])
        without_stamp = workflow.replace("RXPROBE_HOST_PREFLIGHT_STAMP: ${{ runner.temp }}/rxprobe-host-preflight.json", "", 1)
        errors = preflight.github_toolchain_stage_errors(without_stamp)
        self.assertTrue(any("does not pass its source-bound host preflight stamp" in error for error in errors))

    def test_host_preflight_stamp_is_clean_and_bound_to_exact_revision(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory) / "checkout"
            root.mkdir()
            subprocess.run(["git", "init", "--quiet", str(root)], check=True)
            subprocess.run(["git", "-C", str(root), "config", "user.name", "RxProbe Test"], check=True)
            subprocess.run(["git", "-C", str(root), "config", "user.email", "rxprobe-test@example.invalid"], check=True)
            source = root / "source.txt"
            source.write_text("tested source\n")
            subprocess.run(["git", "-C", str(root), "add", "source.txt"], check=True)
            subprocess.run(["git", "-C", str(root), "commit", "--quiet", "-m", "fixture"], check=True)
            stamp = Path(directory) / "preflight.json"
            self.assertEqual(preflight.write_host_preflight_stamp(root, stamp), [])
            self.assertEqual(preflight.verify_host_preflight_stamp(root, stamp), [])
            source.write_text("changed source\n")
            self.assertTrue(any("modified source checkout" in error
                                for error in preflight.verify_host_preflight_stamp(root, stamp)))
            subprocess.run(["git", "-C", str(root), "checkout", "--", "source.txt"], check=True)
            subprocess.run(["git", "-C", str(root), "commit", "--quiet", "--allow-empty", "-m", "new revision"], check=True)
            self.assertTrue(any("does not match the current source revision" in error
                                for error in preflight.verify_host_preflight_stamp(root, stamp)))
            stamp.unlink()
            stamp.symlink_to(root / ".git/HEAD")
            self.assertTrue(any("not a regular file" in error
                                for error in preflight.verify_host_preflight_stamp(root, stamp)))


if __name__ == "__main__":
    unittest.main()
