"""使用 VS2022 自带 MSVC 工具链直接编译客户端（不依赖 vcvars 脚本）。

用法：
    python build.py            # 编译 x64 Release
    python build.py x86
    python build.py x64 Debug
"""
import os
import subprocess
import sys

MSVC = r"E:\Microsoft Visual Studio\2022\Professional\VC\Tools\MSVC\14.44.35207"
SDK = r"E:\Windows Kits\10"
SDK_VER = "10.0.26100.0"
ROOT = os.path.dirname(os.path.abspath(__file__))


def build(arch="x64", config="Release"):
    msvc_arch = "x64" if arch == "x64" else "x86"
    host = "Hostx64"

    include = ";".join([
        os.path.join(MSVC, "include"),
        os.path.join(SDK, "Include", SDK_VER, "ucrt"),
        os.path.join(SDK, "Include", SDK_VER, "um"),
        os.path.join(SDK, "Include", SDK_VER, "shared"),
        os.path.join(SDK, "Include", SDK_VER, "winrt"),
    ])
    lib = ";".join([
        os.path.join(MSVC, "lib", msvc_arch),
        os.path.join(SDK, "Lib", SDK_VER, "ucrt", msvc_arch),
        os.path.join(SDK, "Lib", SDK_VER, "um", msvc_arch),
    ])
    path = ";".join([
        os.path.join(MSVC, "bin", host, msvc_arch),
        os.path.join(SDK, "bin", SDK_VER, "x86"),
        os.path.join(SDK, "bin", SDK_VER, "x64"),
        os.environ.get("PATH", ""),
    ])

    env = dict(os.environ)
    env.update({"INCLUDE": include, "LIB": lib, "PATH": path})

    out_dir = os.path.join(ROOT, "build", arch, config)
    obj_dir = os.path.join(ROOT, "build", "obj", arch, config)
    os.makedirs(out_dir, exist_ok=True)
    os.makedirs(obj_dir, exist_ok=True)

    res = os.path.join(obj_dir, "app.res")
    srcs = sorted(f for f in os.listdir(os.path.join(ROOT, "src")) if f.endswith(".cpp"))
    src_paths = [os.path.join("src", f) for f in srcs]

    rc_cmd = [os.path.join(SDK, "bin", SDK_VER, msvc_arch, "rc.exe"),
              "/nologo", "/c65001", "/fo", res, os.path.join("res", "app.rc")]
    print("[rc]", " ".join(rc_cmd))
    r = subprocess.run(rc_cmd, cwd=ROOT, env=env, capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stdout, r.stderr)
        return r.returncode

    flags = ["/nologo", "/utf-8", "/std:c++17", "/EHsc", "/W3", "/DNOMINMAX",
             "/DWIN32_LEAN_AND_MEAN", "/D_WIN32_WINNT=0x0A00", "/DWINVER=0x0A00",
             "/DUNICODE", "/D_UNICODE", "/DWIN32", "/D_WINDOWS", "/D_CRT_SECURE_NO_WARNINGS"]
    if config == "Release":
        flags += ["/O2", "/MT", "/DNDEBUG", "/GL"]
        link_flags = ["/LTCG"]
    else:
        flags += ["/Od", "/MTd", "/Zi", "/D_DEBUG"]
        link_flags = ["/DEBUG"]

    exe = os.path.join(out_dir, "AudioEndpointHost.exe")
    cmd = [os.path.join(MSVC, "bin", host, msvc_arch, "cl.exe")] + flags + \
          ["/Fo" + obj_dir + "\\", "/Fd" + os.path.join(obj_dir, "vc.pdb")] + \
          src_paths + [res] + \
          ["/link", "/SUBSYSTEM:WINDOWS", "/OUT:" + exe, "/PDB:" + os.path.join(out_dir, "AudioEndpointHost.pdb")] + \
          link_flags + ["ole32.lib", "oleaut32.lib", "propsys.lib", "user32.lib", "gdi32.lib",
                        "shell32.lib", "advapi32.lib", "ws2_32.lib", "comctl32.lib"]

    print("[cl]", " ".join(cmd))
    r = subprocess.run(cmd, cwd=ROOT, env=env, capture_output=True, text=True, errors="replace")
    print(r.stdout)
    if r.stderr:
        print(r.stderr)
    if r.returncode == 0:
        size = os.path.getsize(exe) if os.path.exists(exe) else 0
        print(f"BUILD OK -> {exe} ({size} bytes)")
    return r.returncode


if __name__ == "__main__":
    arch = sys.argv[1] if len(sys.argv) > 1 else "x64"
    config = sys.argv[2] if len(sys.argv) > 2 else "Release"
    sys.exit(build(arch, config))
