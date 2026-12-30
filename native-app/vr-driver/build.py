from pathlib import Path
import subprocess, shutil, json, os, sys

root = Path(__file__).resolve().parents[2]
source = Path(__file__).resolve().parent
out = root / "build/openvr-driver"
binary = out / "bin/linux64/driver_vdlinux.so"
binary.parent.mkdir(parents=True, exist_ok=True)
subprocess.run([sys.executable, str(source / "compile_shader.py")], check=True)
includes = [
    "-I" + str(root / "build/deps/openvr/headers"),
    "-I" + str(root / "build/deps/Vulkan-Headers/include"),
]
flags = [
    os.getenv("CXX", "g++"),
    "-std=c++20",
    "-O2",
    "-fPIC",
    "-Wall",
    "-Wextra",
    "-Wno-unused-parameter",
    "-Wno-missing-field-initializers",
    *includes,
]
subprocess.run(
    [
        *flags,
        "-shared",
        "-fvisibility=hidden",
        str(source / "driver.cpp"),
        "-Wl,-z,defs",
        "-Wl,-soname,driver_vdlinux.so",
        "-ldl",
        "-pthread",
        "-o",
        str(binary),
    ],
    check=True,
)
needed = subprocess.check_output(["readelf", "-d", str(binary)], text=True)
assert "libvulkan" not in needed, "OpenVR driver must not inject a Vulkan loader into SteamVR"
pose_test = root / "build/vdvr-pose-selftest"
subprocess.run([*flags, str(source / "pose_selftest.cpp"), "-ldl", "-o", str(pose_test)], check=True)
pose_result = subprocess.check_output([str(pose_test)], text=True)
(source / "pose-selftest-result.json").write_text(pose_result)
recovery_test = root / "build/vdvr-recovery-selftest"
subprocess.run(
    [*flags, str(source / "recovery_selftest.cpp"), "-ldl", "-pthread", "-o", str(recovery_test)], check=True
)
(source / "recovery-selftest-result.json").write_text(
    subprocess.check_output([str(recovery_test)], text=True)
)
startup_test = root / "build/vdvr-startup-selftest"
subprocess.run(
    [*flags, str(source / "startup_selftest.cpp"), "-ldl", "-pthread", "-o", str(startup_test)], check=True
)
(source / "startup-selftest-result.json").write_text(subprocess.check_output([str(startup_test)], text=True))
projection_test = root / "build/vdvr-projection-selftest"
subprocess.run(
    [*flags, str(source / "projection_selftest.cpp"), "-ldl", "-pthread", "-o", str(projection_test)],
    check=True,
)
(source / "projection-selftest-result.json").write_text(
    subprocess.check_output([str(projection_test), str(root / "build/qa-vr-geometry/frame.bin")], text=True)
)
helper = root / "build/vdvr-capture-helper"
subprocess.run(
    [*flags, str(source / "capture_helper.cpp"), "-l:libvulkan.so.1", "-ldl", "-pthread", "-o", str(helper)],
    check=True,
)
if (root / "build/publish-native").is_dir():
    shutil.copy2(helper, root / "build/publish-native/vdvr-capture-helper")
selftest = root / "build/vdvr-selftest"
subprocess.run(
    [*flags, str(source / "selftest.cpp"), "-l:libvulkan.so.1", "-ldl", "-pthread", "-o", str(selftest)],
    check=True,
)
env = os.environ.copy()
env.pop("VK_INSTANCE_LAYERS", None)
env["VK_LOADER_LAYERS_DISABLE"] = "*validation*"
if "--gpu-test" in sys.argv:
    result = subprocess.run(
        [str(selftest), str(binary), "--helper", str(helper)],
        check=True,
        capture_output=True,
        text=True,
        env=env,
    )
    qa = json.loads(result.stdout)
    (source / "selftest-result.json").write_text(json.dumps(qa, indent=2) + "\n")
(out / "driver.vrdrivermanifest").write_text(
    json.dumps(
        {
            "alwaysActivate": True,
            "name": "vdlinux",
            "directory": "",
            "resourceOnly": False,
            "hmd_presence": ["*.*"],
        },
        indent=2,
    )
    + "\n"
)
settings = out / "resources/settings"
settings.mkdir(parents=True, exist_ok=True)
(settings / "default.vrsettings").write_text(
    json.dumps({"driver_vdlinux": {"enable": True}}, indent=2) + "\n"
)
licenses = out / "licenses"
licenses.mkdir(exist_ok=True)
shutil.copy2(root / "build/deps/openvr/LICENSE", licenses / "OpenVR-LICENSE")
(licenses / "NVIDIA-nvEncodeAPI.txt").write_text(
    (source / "vendor/ffnvcodec/nvEncodeAPI.h").read_text().split("*/", 1)[0] + "*/\n"
)
(licenses / "FFnvcodec-loader.txt").write_text(
    (source / "vendor/ffnvcodec/dynlink_loader.h").read_text().split("*/", 1)[0] + "*/\n"
)
shutil.copy2(root / "build/deps/Vulkan-Headers/LICENSE.md", licenses / "Vulkan-Headers-LICENSE.md")
shutil.copy2(root / "build/deps/Vulkan-Headers/LICENSES/MIT.txt", licenses / "Vulkan-Headers-MIT.txt")
shutil.copy2(
    root / "build/deps/Vulkan-Headers/LICENSES/Apache-2.0.txt", licenses / "Vulkan-Headers-Apache-2.0.txt"
)
print("Built driver and capture helper. Pose, recovery, startup and projection checks passed.")
