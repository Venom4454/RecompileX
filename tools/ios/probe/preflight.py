import argparse
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path


FRAMEWORK_HEADERS = {
    "UIKit/UIKit.h": "UIKit",
    "CoreGraphics/CoreGraphics.h": "CoreGraphics",
    "UniformTypeIdentifiers/UniformTypeIdentifiers.h": "UniformTypeIdentifiers",
}
FRAMEWORK_SYMBOLS = {
    "CGRectGetMidX": "CoreGraphics",
    "CGRectGetMidY": "CoreGraphics",
}
FRAMEWORKS = {"UIKit", "Foundation", "CoreGraphics", "UniformTypeIdentifiers"}
KNOWN_BUILD_DIAGNOSTICS = (
    (re.compile(r"property\s+['`‘’]?data['`‘’]?\s+not found on object of type\s+['`‘’]?UTType", re.I), "Objective-C UTType.data API mismatch"),
    (re.compile(r"use of undeclared identifier\s+['`‘’]?sender", re.I), "out-of-scope sender captured by asynchronous UI code"),
    (re.compile(r"Undefined symbols for architecture\s+arm64[\s\S]{0,1200}_CGRectGetMidX"), "missing CoreGraphics CGRectGetMidX link dependency"),
    (re.compile(r"Undefined symbols for architecture\s+arm64[\s\S]{0,1200}_CGRectGetMidY"), "missing CoreGraphics CGRectGetMidY link dependency"),
    (re.compile(r"\*\* BUILD FAILED \*\*"), "Xcode build failed; inspect the captured log for the first compiler or linker error"),
)
ADVISORY_BUILD_DIAGNOSTICS = (
    (re.compile(r"ignoring duplicate libraries:\s*['`]?(-lobjc)['`]?", re.I), "duplicate Objective-C runtime linkage (-lobjc); advisory unless the linker exits unsuccessfully"),
)


def cmake_commands(source, name):
    pattern = re.compile(r"\b" + re.escape(name) + r"\s*\(", re.I)
    commands = []
    for match in pattern.finditer(source):
        cursor = match.end()
        start = cursor
        depth = 1
        quoted = False
        escaped = False
        while cursor < len(source) and depth:
            character = source[cursor]
            if escaped:
                escaped = False
            elif character == "\\" and quoted:
                escaped = True
            elif character == '"':
                quoted = not quoted
            elif not quoted and character == "(":
                depth += 1
            elif not quoted and character == ")":
                depth -= 1
            cursor += 1
        if depth:
            raise ValueError(f"unterminated CMake {name} command")
        commands.append(shlex.split(source[start:cursor - 1], posix=True))
    return commands


def linked_libraries(source, target):
    libraries = []
    for arguments in cmake_commands(source, "target_link_libraries"):
        if arguments and arguments[0] == target:
            libraries.extend(arguments[1:])
    return libraries


def linked_frameworks(libraries):
    frameworks = set()
    index = 0
    while index < len(libraries):
        item = libraries[index]
        if item == "-framework" and index + 1 < len(libraries):
            frameworks.add(libraries[index + 1])
            index += 2
            continue
        if item.startswith("-framework "):
            frameworks.add(item.split(None, 1)[1])
        index += 1
    return frameworks


def xcode_objects(text):
    objects = {}
    starts = re.finditer(r"(?m)^\s*([A-Fa-f0-9]{24})(?:\s*/\*.*?\*/)?\s*=\s*\{", text)
    for match in starts:
        start = text.find("{", match.start(), match.end())
        depth = 0
        quoted = False
        escaped = False
        end = None
        for index in range(start, len(text)):
            character = text[index]
            if escaped:
                escaped = False
            elif character == "\\" and quoted:
                escaped = True
            elif character == '"':
                quoted = not quoted
            elif not quoted and character == "{":
                depth += 1
            elif not quoted and character == "}":
                depth -= 1
                if depth == 0:
                    end = index + 1
                    break
        if end is None:
            return None
        objects[match.group(1)] = text[start:end]
    return objects


def pbx_value(obj, key):
    match = re.search(r"(?:^|[;{])\s*" + re.escape(key) + r"\s*=\s*(?:\"((?:\\.|[^\"])*)\"|([^;]+))\s*;", obj, re.M)
    if not match:
        return None
    value = match.group(1) if match.group(1) is not None else match.group(2)
    value = value.replace('\\"', '"').replace('\\\\', '\\')
    return re.sub(r"/\*.*?\*/", "", value).strip()


def pbx_array(obj, key):
    match = re.search(r"(?s)\b" + re.escape(key) + r"\s*=\s*\((.*?)\);", obj)
    if not match:
        return None
    return re.findall(r"\b([A-Fa-f0-9]{24})\b", match.group(1))


def xcode_target_link_inputs(project_text, target_name="RxProbe"):
    objects = xcode_objects(project_text)
    if objects is None:
        return None
    target_objects = [obj for obj in objects.values()
                      if pbx_value(obj, "isa") == "PBXNativeTarget" and pbx_value(obj, "name") == target_name]
    if len(target_objects) != 1:
        return None
    phases = pbx_array(target_objects[0], "buildPhases")
    if phases is None:
        return None
    frameworks = set()
    found_framework_phase = False
    for identifier in phases:
        phase = objects.get(identifier)
        if phase is None:
            return None
        if pbx_value(phase, "isa") != "PBXFrameworksBuildPhase":
            continue
        found_framework_phase = True
        build_files = pbx_array(phase, "files")
        if build_files is None:
            return None
        for build_file_id in build_files:
            build_file = objects.get(build_file_id)
            if build_file is None:
                return None
            file_reference_id = pbx_value(build_file, "fileRef")
            file_reference = objects.get(file_reference_id or "")
            if file_reference is None:
                return None
            name = pbx_value(file_reference, "name") or pbx_value(file_reference, "path")
            if not name:
                return None
            name = name.rsplit("/", 1)[-1]
            if name.endswith(".framework"):
                frameworks.add(name[:-len(".framework")])
            elif name in ("libz.tbd", "libz.dylib"):
                frameworks.add("zlib")
    if not found_framework_phase:
        return set()
    return frameworks


def normalized_version(value):
    match = re.fullmatch(r"\s*(\d+(?:\.\d+){0,2})\s*", value)
    if not match:
        return None
    parts = [int(part) for part in match.group(1).split(".")]
    while len(parts) > 1 and parts[-1] == 0:
        parts.pop()
    return tuple(parts)


def sdk_version_from_setting(value):
    match = re.search(r"(?i)iphoneos(\d+(?:\.\d+){0,2})(?:\.sdk)?/?$", value.strip())
    return normalized_version(match.group(1)) if match else None


def audit_project(root):
    root = Path(root)
    cmake_path = root / "tools/ios/probe/CMakeLists.txt"
    source_path = root / "tools/ios/probe/Main.mm"
    probe_path = root / "tools/ios/probe/Probe.cpp"
    archive_path = root / "tools/ios/probe/IpaArchive.cpp"
    build_path = root / "tools/ios/build-rx-probe.sh"
    package_path = root / "tools/ios/package-unsigned-ipa.sh"
    app_packager_path = root / "tools/ios/package-rx-probe-app.sh"
    host_tests_path = root / "tools/ios/probe/test-host.sh"
    artifact_validator_path = root / "tools/ios/probe/verify_artifacts.py"
    app_provenance_path = root / "tools/ios/probe/app_provenance.py"
    recovery_archive_path = root / "tools/ios/probe/recovery_archive.py"
    build_directory_path = root / "tools/ios/probe/build-directory.sh"
    build_directory_test_path = root / "tools/ios/probe/test_build_directory.py"
    recovery_archive_test_path = root / "tools/ios/probe/test_recovery_archive.py"
    local_build_path = root / "tools/ios/build-local.sh"
    local_build_installer_path = root / "tools/ios/install-local-build-launcher.sh"
    local_build_driver_path = root / "tools/ios/probe/local_build.py"
    local_build_test_path = root / "tools/ios/probe/test_local_build.py"
    host_preflight_path = root / "tools/ios/preflight-rxprobe.sh"
    github_workflow_path = root / ".github/workflows/rx-probe.yml"
    github_toolchain_workflow_path = root / ".github/workflows/rx-probe-toolchain.yml"
    codemagic_path = root / "codemagic.yaml"
    errors = []
    required_paths = (cmake_path, source_path, probe_path, archive_path, build_path, package_path, app_packager_path,
                      host_tests_path, artifact_validator_path, app_provenance_path, recovery_archive_path,
                      build_directory_path, build_directory_test_path, recovery_archive_test_path,
                      local_build_path, local_build_installer_path, local_build_driver_path, local_build_test_path,
                      host_preflight_path, github_workflow_path, github_toolchain_workflow_path, codemagic_path)
    missing = [str(path.relative_to(root)) for path in required_paths if not path.is_file()]
    if missing:
        return ["required RxProbe build source is missing: " + ", ".join(missing)]

    cmake = cmake_path.read_text()
    main = source_path.read_text()
    build = build_path.read_text()
    package = package_path.read_text()
    app_packager = app_packager_path.read_text()
    recovery_archive = recovery_archive_path.read_text()
    github_workflow = github_workflow_path.read_text()
    github_toolchain_workflow = github_toolchain_workflow_path.read_text()
    codemagic = codemagic_path.read_text()
    app_libraries = linked_libraries(cmake, "RxProbe")
    image_libraries = linked_libraries(cmake, "probe_image")
    frameworks = linked_frameworks(app_libraries)
    required_frameworks = {"Foundation"}
    for header, framework in FRAMEWORK_HEADERS.items():
        if f"#import <{header}>" in main:
            required_frameworks.add(framework)
    for symbol, framework in FRAMEWORK_SYMBOLS.items():
        if re.search(r"\b" + re.escape(symbol) + r"\s*\(", main):
            required_frameworks.add(framework)
    for framework in sorted(required_frameworks - frameworks):
        errors.append(f"RxProbe target uses {framework} APIs but does not link -framework {framework}")

    if not re.search(r"\bproject\s*\(\s*RxProbe\s+LANGUAGES\s+CXX\s*\)", cmake):
        errors.append("RxProbe CMake project must enable C++ before configuring Apple Objective-C++")
    if not re.search(r"\benable_language\s*\(\s*OBJCXX\s*\)", cmake):
        errors.append("iOS CMake target does not enable Objective-C++")
    if not re.search(r"\badd_executable\s*\(\s*RxProbe\s+MACOSX_BUNDLE\s+Main\.mm\s*\)", cmake):
        errors.append("RxProbe app target is not built from Main.mm as an application bundle")
    if "probe_image" not in app_libraries:
        errors.append("RxProbe app does not link the native probe_image library")
    if "z" not in image_libraries:
        errors.append("probe_image does not link the system zlib dependency")
    if "XCODE_EMBED_FRAMEWORKS RxReference" not in cmake or "XCODE_EMBED_FRAMEWORKS_CODE_SIGN_ON_COPY YES" not in cmake:
        errors.append("RxReference is not configured to be embedded in the RxProbe app")
    if "XCODE_ATTRIBUTE_CLANG_ENABLE_OBJC_ARC YES" not in cmake:
        errors.append("RxProbe Objective-C++ ARC setting is missing")
    if 'XCODE_ATTRIBUTE_LD_RUNPATH_SEARCH_PATHS "@executable_path/Frameworks"' not in cmake:
        errors.append("RxProbe app does not explicitly configure the embedded framework runtime search path")
    if "CLANG_LINK_OBJC_RUNTIME NO" in cmake:
        errors.append("RxProbe must preserve Xcode's existing Objective-C runtime linkage")
    if not re.search(r"\bOBJCXX_STANDARD\s+20\b", cmake):
        errors.append("RxProbe Objective-C++ target does not request C++20")
    if "UTType.data" in main:
        errors.append("Main.mm uses the Swift-style UTType.data spelling instead of Objective-C UTTypeData")
    if "UTTypeData" not in main:
        errors.append("Main.mm does not use the Objective-C UTTypeData constant")
    if not re.search(r"IOS_TARGET_ARCH:-arm64", build) or not re.search(r"IOS_DEPLOYMENT_TARGET:-18\.0", build):
        errors.append("RxProbe build defaults do not target ARM64 and iOS 18.0")
    if 'bash "$script_dir/probe/test-host.sh"' not in build:
        errors.append("RxProbe build does not run the portable regression and strict-warning preflight")
    if "RXPROBE_HOST_PREFLIGHT_STAMP" not in build or "--verify-host-preflight-stamp" not in build:
        errors.append("RxProbe build does not verify a source-bound host preflight stamp before skipping duplicate host tests")
    if "--write-host-preflight-stamp" not in host_preflight_path.read_text():
        errors.append("RxProbe standalone preflight does not issue a source-bound stamp after validation")
    if ("verify_artifacts.py" not in app_packager or "app_provenance.py" not in app_packager or
            "--verify" not in app_packager or "app_provenance.py" not in build or "--record" not in build):
        errors.append("RxProbe build does not validate IPA, ZIP, binary and toolchain provenance")
    if '"${candidate_ipa%.ipa}-manifest.json"' not in app_packager:
        errors.append("RxProbe build does not produce the validated unsigned artifact manifest")
    if "RxProbe-unsigned-manifest.json" not in github_workflow:
        errors.append("GitHub RxProbe workflow does not upload its verified artifact manifest")
    if "RxProbe-unsigned-manifest.json" not in codemagic:
        errors.append("Codemagic RxProbe workflow does not expose its verified artifact manifest")
    if "if: failure()" not in github_workflow or "RxProbe-unvalidated-diagnostics" not in github_workflow:
        errors.append("GitHub RxProbe workflow does not retain a separately named failure diagnostic artifact")
    if "rxprobe-xcodebuild.log" not in codemagic or "unvalidated-candidate." not in codemagic:
        errors.append("Codemagic RxProbe workflow does not retain build and failed-package diagnostics")
    if "rxprobe-app-provenance.json" not in github_workflow or "rxprobe-app-provenance.json" not in codemagic:
        errors.append("RxProbe workflows do not retain compiled-app provenance for package-only recovery")
    if ("RxProbe-compiled-recovery-not-installable.tar.gz" not in github_workflow or
            "RxProbe-compiled-recovery-not-installable.tar.gz" not in codemagic or
            "RxProbe-compiled-recovery-not-installable.tar.gz" not in build or
            "not installable" not in github_workflow):
        errors.append("RxProbe workflows do not retain a separately identified non-installable compiled-app recovery archive")
    if ("--create" not in build or "--extract" not in recovery_archive or
            "verify_app_provenance" not in recovery_archive or "tarfile" not in recovery_archive):
        errors.append("RxProbe compiled-app recovery archive is missing source-bound create, safe extraction or provenance verification")
    if "prepare_rxprobe_build_directory \"$build_dir\"" not in build:
        errors.append("RxProbe build does not explicitly create its build directory before opening the CMake log")
    elif (build.find('prepare_rxprobe_build_directory "$build_dir"') > build.find('configure_log="$build_dir/rxprobe-cmake-configure.log"') or
          build.find('prepare_rxprobe_build_directory "$build_dir"') > build.find('2>&1 | tee "$configure_log"')):
        errors.append("RxProbe build directory creation occurs after CMake configuration logging starts")
    if any(marker not in github_workflow or marker not in codemagic
           for marker in ("rxprobe-target-settings.log", "rxreference-target-settings.log")):
        errors.append("RxProbe workflows do not retain target-scoped Xcode settings diagnostics")
    for script_name in ("build-rx-probe.sh", "build-directory.sh", "build-local.sh", "install-local-build-launcher.sh",
                        "package-rx-probe-app.sh", "package-unsigned-ipa.sh",
                        "probe/test-host.sh", "preflight-rxprobe.sh", "build-llvm-ios.sh", "fetch-llvm-source.sh"):
        if script_name not in build:
            errors.append(f"RxProbe build does not syntax-check {script_name}")
    if "CODE_SIGNING_ALLOWED=NO" not in build or "CODE_SIGNING_REQUIRED=NO" not in build:
        errors.append("RxProbe build does not explicitly disable signing")
    if '"$app/_CodeSignature"' not in build or '"$app/embedded.mobileprovision"' not in build:
        errors.append("RxProbe post-build checks do not reject signed or provisioned app bundles")
    if "package-rx-probe-app.sh" not in build:
        errors.append("RxProbe build does not use the reusable validated application packager")
    if "unzip -tq \"$zip_path\"" not in package or "cmp \"$ipa_path\" -" not in package:
        errors.append("LiveContainer ZIP validation does not verify byte-for-byte IPA preservation")
    for marker, description in (
        ("unvalidated-candidate.", "failed package candidates are not retained for inspection"),
        ("verification.log", "package verification diagnostics are not retained"),
        ("refusing to replace an existing RxProbe output", "package helper does not protect existing validated outputs"),
    ):
        if marker not in app_packager:
            errors.append(description)
    if "-showBuildSettings" not in build or "--build-settings" not in build:
        errors.append("RxProbe build does not validate effective Xcode target settings before compilation")
    elif build.find("-showBuildSettings") > build.find(" build 2>&1 | tee \"$build_log\""):
        errors.append("RxProbe generated Xcode settings are checked after compilation has started")
    if "--sdk-version \"$sdk_version\"" not in build:
        errors.append("RxProbe preflight does not compare effective target SDKs with xcrun's selected iPhoneOS SDK version")
    if "xcrun --find clang++" not in build:
        errors.append("RxProbe macOS host tests do not explicitly select Xcode's Clang compiler")
    if "for shell_script in" not in build or "for shell_script in" not in (root / "tools/ios/probe/test-host.sh").read_text():
        errors.append("RxProbe build does not syntax-check each pipeline script individually")
    errors.extend(codemagic_stage_errors(codemagic))
    errors.extend(github_toolchain_stage_errors(github_toolchain_workflow))
    if "--app" not in app_packager or "verify_artifacts.py" not in app_packager:
        errors.append("RxProbe package-only revalidation path is missing")
    if "status --porcelain --untracked-files=all" not in build or "source changed during the build" not in build:
        errors.append("RxProbe build provenance is not bound to an unchanged clean source checkout")

    return errors


def audit_build_directory(build_directory):
    directory = Path(build_directory)
    cache_path = directory / "CMakeCache.txt"
    project_path = directory / "RxProbe.xcodeproj/project.pbxproj"
    if not cache_path.is_file() or not project_path.is_file():
        return ["generated RxProbe Xcode project or CMake cache is missing"]
    cache = {}
    for line in cache_path.read_text().splitlines():
        if line and not line.startswith("//") and not line.startswith("#") and "=" in line:
            key, value = line.split("=", 1)
            key = key.split(":", 1)[0]
            cache[key] = value
    expected = {
        "CMAKE_GENERATOR": "Xcode",
        "CMAKE_SYSTEM_NAME": "iOS",
        "CMAKE_OSX_ARCHITECTURES": "arm64",
        "CMAKE_OSX_DEPLOYMENT_TARGET": "18.0",
    }
    errors = []
    for key, value in expected.items():
        actual = cache.get(key)
        if key == "CMAKE_OSX_DEPLOYMENT_TARGET":
            matches = normalized_version(actual or "") == normalized_version(value)
        else:
            matches = actual == value
        if not matches:
            errors.append(f"generated CMake cache {key}={actual!r}, expected {value!r}")
    if "iphoneos" not in cache.get("CMAKE_OSX_SYSROOT", "").lower():
        errors.append("generated CMake cache does not select the iPhoneOS SDK")
    return errors


def parse_build_settings(text, target, configuration="Release"):
    sections = re.split(r"(?m)(?=^Build settings for action .+ and target .+:\s*$)", text)
    for section in sections:
        header = re.search(r"(?m)^Build settings for action .+ and target (.+):\s*$", section)
        if not header or header.group(1) != target:
            continue
        values = {}
        for line in section[header.end():].splitlines():
            match = re.match(r"^\s*([A-Za-z0-9_]+)\s*=\s*(.*?)\s*$", line)
            if match:
                values[match.group(1)] = match.group(2)
        if values.get("CONFIGURATION") == configuration:
            return values
    return None


def audit_build_settings(build_settings, xcode_project=None, advisories=None, sdk_version=None):
    if isinstance(build_settings, Path):
        text = build_settings.read_text(errors="replace")
    else:
        text = str(build_settings)
    errors = []
    app = parse_build_settings(text, "RxProbe")
    if app is None:
        return ["xcodebuild -showBuildSettings has no RxProbe Release target section"]
    expected = {
        "ARCHS": "arm64",
        "IPHONEOS_DEPLOYMENT_TARGET": "18.0",
        "CODE_SIGNING_ALLOWED": "NO",
        "CODE_SIGNING_REQUIRED": "NO",
        "CLANG_ENABLE_OBJC_ARC": "YES",
        "GENERATE_INFOPLIST_FILE": "YES",
        "INFOPLIST_KEY_UIApplicationSceneManifest_Generation": "YES",
        "PRODUCT_BUNDLE_IDENTIFIER": "com.recompilex.RxProbe",
        "MACH_O_TYPE": "mh_execute",
    }
    for key, value in expected.items():
        actual = app.get(key, "").strip()
        if key == "IPHONEOS_DEPLOYMENT_TARGET":
            matches = normalized_version(actual) == normalized_version(value)
        else:
            matches = actual.lower() == value.lower()
        if not matches:
            errors.append(f"RxProbe Release effective setting {key}={actual!r}, expected {value!r}")
    runtime_link = app.get("CLANG_LINK_OBJC_RUNTIME", "").strip()
    if runtime_link.lower() in ("no", "false", "0"):
        errors.append("RxProbe Release effective setting CLANG_LINK_OBJC_RUNTIME disables Objective-C runtime linkage")
    elif runtime_link and runtime_link.lower() not in ("yes", "true", "1") and advisories is not None:
        advisories.append(f"RxProbe Release Objective-C runtime setting is {runtime_link!r}; confirm Xcode's default runtime linkage is preserved")
    elif not runtime_link and advisories is not None:
        advisories.append("RxProbe Release does not print CLANG_LINK_OBJC_RUNTIME; Xcode's default is relied on and post-link Objective-C dependency verification remains required")
    app_sdk = app.get("SDKROOT", "")
    if "iphoneos" not in app_sdk.lower():
        errors.append(f"RxProbe Release effective SDKROOT is not iPhoneOS: {app.get('SDKROOT', '')!r}")
    elif sdk_version:
        actual_sdk = sdk_version_from_setting(app_sdk)
        if actual_sdk is None and advisories is not None:
            advisories.append(f"RxProbe Release SDKROOT {app_sdk!r} omits a version; build command selects iPhoneOS SDK {sdk_version}")
        elif actual_sdk != normalized_version(sdk_version):
            errors.append(f"RxProbe Release SDKROOT resolves to {app_sdk!r}, expected iPhoneOS SDK {sdk_version}")
    runpaths = shlex.split(app.get("LD_RUNPATH_SEARCH_PATHS", ""))
    if "@executable_path/Frameworks" not in runpaths:
        errors.append("RxProbe Release effective runpaths omit @executable_path/Frameworks")
    flags = shlex.split(app.get("OTHER_LDFLAGS", ""))
    linked_frameworks = {flags[index + 1] for index, item in enumerate(flags[:-1]) if item == "-framework"}
    linked_libraries = {flags[index + 1] for index, item in enumerate(flags[:-1]) if item == "-l"}
    project_link_inputs = None
    if xcode_project is not None:
        try:
            project_text = (Path(xcode_project).read_text(errors="replace")
                            if isinstance(xcode_project, Path) else str(xcode_project))
            project_link_inputs = xcode_target_link_inputs(project_text)
        except (OSError, ValueError):
            project_link_inputs = None
    for framework in sorted(FRAMEWORKS):
        if framework not in linked_frameworks and (project_link_inputs is None or framework not in project_link_inputs):
            if project_link_inputs is None and advisories is not None:
                advisories.append(f"RxProbe Release OTHER_LDFLAGS omits {framework}; generated target framework phase could not be parsed, so dependency representation is uncertain until post-link Mach-O verification")
            else:
                errors.append(f"RxProbe Release effective settings and RxProbe framework build phase omit required {framework}")
    if "-lz" not in flags and "z" not in linked_libraries and (project_link_inputs is None or "zlib" not in project_link_inputs):
        if project_link_inputs is None and advisories is not None:
            advisories.append("RxProbe Release OTHER_LDFLAGS omits zlib; generated target framework phase could not be parsed, so dependency representation is uncertain until post-link Mach-O verification")
        else:
            errors.append("RxProbe Release effective settings and RxProbe framework build phase omit required zlib")
    reference = parse_build_settings(text, "RxReference")
    if reference is None:
        errors.append("xcodebuild -showBuildSettings has no RxReference Release target section")
    else:
        reference_expected = {
            "ARCHS": "arm64",
            "IPHONEOS_DEPLOYMENT_TARGET": "18.0",
            "CODE_SIGNING_ALLOWED": "NO",
            "CODE_SIGNING_REQUIRED": "NO",
            "MACH_O_TYPE": "mh_dylib",
            "LD_DYLIB_INSTALL_NAME": "@rpath/RxReference.framework/RxReference",
            "PRODUCT_BUNDLE_IDENTIFIER": "com.recompilex.RxProbe.RxReference",
        }
        for key, value in reference_expected.items():
            actual = reference.get(key, "").strip()
            if key == "IPHONEOS_DEPLOYMENT_TARGET":
                matches = normalized_version(actual) == normalized_version(value)
            else:
                matches = actual.lower() == value.lower()
            if not matches:
                errors.append(f"RxReference Release effective setting {key}={actual!r}, expected {value!r}")
        reference_sdk = reference.get("SDKROOT", "")
        if "iphoneos" not in reference_sdk.lower():
            errors.append("RxReference Release effective SDKROOT is not iPhoneOS")
        elif sdk_version:
            actual_sdk = sdk_version_from_setting(reference_sdk)
            if actual_sdk is None and advisories is not None:
                advisories.append(f"RxReference Release SDKROOT {reference_sdk!r} omits a version; build command selects iPhoneOS SDK {sdk_version}")
            elif actual_sdk != normalized_version(sdk_version):
                errors.append(f"RxReference Release SDKROOT resolves to {reference_sdk!r}, expected iPhoneOS SDK {sdk_version}")
    return errors


def audit_build_log(build_log):
    if isinstance(build_log, Path):
        text = build_log.read_text(errors="replace")
    elif isinstance(build_log, str) and "\n" not in build_log and Path(build_log).is_file():
        text = Path(build_log).read_text(errors="replace")
    else:
        text = str(build_log)
    return [description for pattern, description in KNOWN_BUILD_DIAGNOSTICS if pattern.search(text)]


def build_log_advisories(build_log):
    if isinstance(build_log, Path):
        text = build_log.read_text(errors="replace")
    elif isinstance(build_log, str) and "\n" not in build_log and Path(build_log).is_file():
        text = Path(build_log).read_text(errors="replace")
    else:
        text = str(build_log)
    return [description for pattern, description in ADVISORY_BUILD_DIAGNOSTICS if pattern.search(text)]


def repository_revision(root):
    result = subprocess.run(["git", "-C", str(root), "rev-parse", "--verify", "HEAD^{commit}"],
                            capture_output=True, text=True, check=False)
    if result.returncode != 0:
        raise RuntimeError("cannot identify the preflight source revision: " + result.stderr.strip())
    return result.stdout.strip()


def repository_is_clean(root):
    result = subprocess.run(["git", "-C", str(root), "status", "--porcelain", "--untracked-files=all"],
                            capture_output=True, text=True, check=False)
    if result.returncode != 0:
        raise RuntimeError("cannot verify the preflight source checkout: " + result.stderr.strip())
    return not result.stdout.strip()


def write_host_preflight_stamp(root, stamp_path):
    root = Path(root).resolve()
    stamp_path = Path(stamp_path)
    if not repository_is_clean(root):
        return ["host preflight stamp requires a clean source checkout"]
    temporary_path = None
    try:
        payload = {"schema": 1, "revision": repository_revision(root)}
        stamp_path.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=stamp_path.parent,
                                         prefix=stamp_path.name + ".", suffix=".tmp", delete=False) as temporary:
            temporary.write(json.dumps(payload, sort_keys=True) + "\n")
            temporary_path = Path(temporary.name)
        os.replace(temporary_path, stamp_path)
    except (OSError, RuntimeError) as error:
        return [f"cannot write host preflight stamp: {error}"]
    finally:
        if temporary_path is not None and temporary_path.exists():
            temporary_path.unlink()
    return []


def verify_host_preflight_stamp(root, stamp_path):
    root = Path(root).resolve()
    stamp_path = Path(stamp_path)
    try:
        if stamp_path.is_symlink() or not stamp_path.is_file():
            return ["host preflight stamp is missing or is not a regular file"]
        payload = json.loads(stamp_path.read_text(encoding="utf-8"))
        if payload != {"schema": 1, "revision": repository_revision(root)}:
            return ["host preflight stamp does not match the current source revision"]
        if not repository_is_clean(root):
            return ["host preflight stamp cannot be reused with a modified source checkout"]
    except (OSError, ValueError, RuntimeError) as error:
        return [f"cannot verify host preflight stamp: {error}"]
    return []


def codemagic_stage_errors(text):
    errors = []
    start = text.find("  rxprobe-toolchain-ipa:")
    end = text.find("\n  recompilex-ios-libraries:", start + 1) if start >= 0 else -1
    workflow = text[start:end] if start >= 0 and end > start else ""
    preflight_position = workflow.find("bash tools/ios/preflight-rxprobe.sh")
    zydis_position = workflow.find("git submodule update --init --recursive --depth 1 3rdparty/zydis")
    llvm_fetch_position = workflow.find("bash tools/ios/fetch-llvm-source.sh")
    llvm_position = workflow.find("bash tools/ios/build-llvm-ios.sh")
    build_position = workflow.find('bash tools/ios/build-rx-probe.sh "$CM_BUILD_DIR/RxProbe-unsigned.ipa"')
    if not (0 <= preflight_position < zydis_position < llvm_fetch_position < llvm_position < build_position):
        errors.append("Codemagic must run RxProbe preflight before Zydis and fetch/build LLVM sources before the app build")
    if 'RXPROBE_HOST_PREFLIGHT_STAMP="$CM_BUILD_DIR/rxprobe-host-preflight.json"' not in workflow:
        errors.append("Codemagic integrated workflow does not bind the build to its earlier host preflight stamp")
    return errors


def github_toolchain_stage_errors(text):
    preflight_position = text.find("bash tools/ios/preflight-rxprobe.sh")
    zydis_position = text.find("git submodule update --init --recursive --depth 1 3rdparty/zydis")
    llvm_fetch_position = text.find("bash tools/ios/fetch-llvm-source.sh")
    llvm_position = text.find("bash tools/ios/build-llvm-ios.sh")
    build_position = text.find("bash tools/ios/build-rx-probe.sh")
    errors = []
    if not (0 <= preflight_position < zydis_position < llvm_fetch_position < llvm_position < build_position):
        errors.append("GitHub toolchain workflow must preflight before Zydis/LLVM and build RxProbe after LLVM")
    if "RXPROBE_HOST_PREFLIGHT_STAMP: ${{ runner.temp }}/rxprobe-host-preflight.json" not in text:
        errors.append("GitHub toolchain workflow does not pass its source-bound host preflight stamp to RxProbe")
    if '--stamp "$RUNNER_TEMP/rxprobe-host-preflight.json"' not in text:
        errors.append("GitHub toolchain workflow does not create the host preflight stamp outside the checkout")
    return errors


def main():
    parser = argparse.ArgumentParser(description="Run local RxProbe source and generated-build preflight checks")
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[3])
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--build-log", type=Path)
    parser.add_argument("--build-settings", type=Path)
    parser.add_argument("--xcode-project", type=Path)
    parser.add_argument("--sdk-version")
    parser.add_argument("--write-host-preflight-stamp", type=Path)
    parser.add_argument("--verify-host-preflight-stamp", type=Path)
    arguments = parser.parse_args()
    if arguments.write_host_preflight_stamp and arguments.verify_host_preflight_stamp:
        parser.error("choose only one host preflight stamp operation")
    errors = audit_project(arguments.root)
    if arguments.build_dir:
        errors.extend(audit_build_directory(arguments.build_dir))
    if arguments.build_log:
        errors.extend(audit_build_log(arguments.build_log))
        for advisory in build_log_advisories(arguments.build_log):
            print(f"RxProbe advisory: {advisory}", file=sys.stderr)
    if arguments.build_settings:
        advisories = []
        errors.extend(audit_build_settings(arguments.build_settings, arguments.xcode_project,
                                           advisories, arguments.sdk_version))
        for advisory in advisories:
            print(f"RxProbe advisory: {advisory}", file=sys.stderr)
    if arguments.write_host_preflight_stamp:
        errors.extend(write_host_preflight_stamp(arguments.root, arguments.write_host_preflight_stamp))
    if arguments.verify_host_preflight_stamp:
        errors.extend(verify_host_preflight_stamp(arguments.root, arguments.verify_host_preflight_stamp))
    if errors:
        print("RxProbe preflight failed:", file=sys.stderr)
        for error in errors:
            print(f"- {error}", file=sys.stderr)
        return 1
    print("RxProbe source, dependency, packaging and requested generated-build preflight checks passed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
