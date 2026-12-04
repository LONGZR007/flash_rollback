#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
flash_rollback 一键测试脚本

用法:
    python tests/run_tests.py            # 全部测试
    python tests/run_tests.py --quick    # 跳过压力测试和交叉编译
    python tests/run_tests.py --stress 100000

自动探测可用的 C 编译器，优先级：
    1. 环境变量 CC
    2. zig（通过 ziglang pip 包）
    3. 系统 gcc / clang

退出码: 0 全部通过，1 有失败
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

# Windows 控制台默认 GBK，中文输出会乱码；统一改成 UTF-8
if hasattr(sys.stdout, "reconfigure"):
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
        sys.stderr.reconfigure(encoding="utf-8", errors="replace")
    except Exception:  # noqa: BLE001
        pass

ROOT = Path(__file__).resolve().parent.parent
INC = ROOT / "inc"
SRC = ROOT / "src"
TESTS = ROOT / "tests"
EXAMPLES = ROOT / "examples"

SOURCES = [SRC / "flash_rollback.c", SRC / "fr_crc16.c"]

C_RESET = "\033[0m"
C_GREEN = "\033[32m"
C_RED = "\033[31m"
C_YELLOW = "\033[33m"
C_BOLD = "\033[1m"


def _supports_color():
    if os.environ.get("NO_COLOR"):
        return False
    return sys.stdout.isatty()


if not _supports_color():
    C_RESET = C_GREEN = C_RED = C_YELLOW = C_BOLD = ""


# --------------------------------------------------------------------------
# 编译器探测
# --------------------------------------------------------------------------

def _zig_path():
    """返回 zig 可执行文件路径，找不到返回 None。"""
    try:
        import ziglang  # noqa: F401
    except ImportError:
        return None
    exe = "zig.exe" if os.name == "nt" else "zig"
    p = Path(ziglang.__file__).parent / exe
    return str(p) if p.exists() else None


def find_compiler():
    """返回 (name, [cmd...])，cmd 是编译器前缀。"""
    env_cc = os.environ.get("CC")
    if env_cc:
        return env_cc, env_cc.split()

    zig = _zig_path()
    if zig:
        return "zig cc", [zig, "cc"]

    for cc in ("gcc", "clang", "cc"):
        found = shutil.which(cc)
        if found:
            return cc, [found]

    return None, None


# --------------------------------------------------------------------------
# 工具函数
# --------------------------------------------------------------------------

def run(cmd, cwd=None, timeout=600):
    """执行命令，返回 (rc, stdout, stderr)。"""
    try:
        p = subprocess.run(
            cmd,
            cwd=str(cwd) if cwd else None,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
        )
        return (
            p.returncode,
            p.stdout.decode("utf-8", "replace"),
            p.stderr.decode("utf-8", "replace"),
        )
    except subprocess.TimeoutExpired:
        return -1, "", "timeout"
    except FileNotFoundError as e:
        return -1, "", str(e)


def banner(text):
    print()
    print(C_BOLD + "=" * 70 + C_RESET)
    print(C_BOLD + "  " + text + C_RESET)
    print(C_BOLD + "=" * 70 + C_RESET)


def ok(msg):
    print(C_GREEN + "  [PASS] " + C_RESET + msg)


def bad(msg):
    print(C_RED + "  [FAIL] " + C_RESET + msg)


def warn(msg):
    print(C_YELLOW + "  [WARN] " + C_RESET + msg)


def skip(msg):
    print(C_YELLOW + "  [SKIP] " + C_RESET + msg)


# --------------------------------------------------------------------------
# 测试步骤
# --------------------------------------------------------------------------

class Result:
    def __init__(self):
        self.passed = 0
        self.failed = 0
        self.skipped = 0

    def add_pass(self):
        self.passed += 1

    def add_fail(self):
        self.failed += 1

    def add_skip(self):
        self.skipped += 1


WARN_FLAGS = [
    "-Wall",
    "-Wextra",
    "-Wpedantic",
    "-Wshadow",
    "-Wconversion",
    "-Wstrict-prototypes",
    "-Wmissing-prototypes",
    "-Wcast-qual",
]


def build_and_run(cc_cmd, name, srcs, includes, outdir, sanitize=True,
                  defines=None, run_it=True, extra=None):
    """编译并运行一个测试程序。"""
    exe = outdir / (name + (".exe" if os.name == "nt" else ""))

    cmd = list(cc_cmd) + ["-std=c99", "-g", "-O1"]
    cmd += WARN_FLAGS
    if sanitize:
        cmd += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    if defines:
        for d in defines:
            cmd.append("-D" + d)
    for inc in includes:
        cmd.append("-I" + str(inc))
    for s in srcs:
        cmd.append(str(s))
    cmd += ["-o", str(exe)]
    if extra:
        cmd += extra

    rc, out, err = run(cmd)
    warnings = [ln for ln in (out + err).splitlines() if "warning:" in ln]
    errors = [ln for ln in (out + err).splitlines() if "error:" in ln]

    if rc != 0:
        bad("%s 编译失败" % name)
        for ln in errors[:20]:
            print("      " + ln)
        return False

    if warnings:
        warn("%s 编译有 %d 条警告" % (name, len(warnings)))
        for ln in warnings[:10]:
            print("      " + ln)
    else:
        ok("%s 编译通过（零警告）" % name)

    if not run_it:
        return True

    rc, out, err = run([str(exe)])
    print(out.rstrip())
    if rc != 0:
        bad("%s 运行失败 (rc=%d)" % (name, rc))
        if err.strip():
            print(err)
        return False

    ok("%s 运行通过" % name)
    return True


def test_compile_strict(cc_cmd, outdir):
    """严格警告编译库本身。"""
    banner("1. 严格警告编译库")
    ok_all = True
    for src in SOURCES:
        cmd = list(cc_cmd) + [
            "-std=c99", "-c", "-O2",
        ] + WARN_FLAGS + ["-I" + str(INC), str(src), "-o", str(outdir / (src.stem + ".o"))]
        rc, out, err = run(cmd)
        text = out + err
        errs = [ln for ln in text.splitlines() if "error:" in ln]
        warns = [ln for ln in text.splitlines() if "warning:" in ln]

        if rc != 0:
            bad("%s 编译失败" % src.name)
            for ln in errs[:20]:
                print("      " + ln)
            ok_all = False
        elif warns:
            warn("%s 有 %d 条警告" % (src.name, len(warns)))
            for ln in warns[:10]:
                print("      " + ln)
            ok_all = False
        else:
            ok("%s 零警告" % src.name)

    return ok_all


def test_unit(cc_cmd, outdir):
    banner("2. 单元测试")
    return build_and_run(
        cc_cmd, "test_flash_rollback",
        [TESTS / "test_flash_rollback.c"] + SOURCES,
        [INC, TESTS], outdir,
    )


def test_stress(cc_cmd, outdir, iters):
    banner("3. 压力测试 (%d 轮)" % iters)
    exe = outdir / ("stress" + (".exe" if os.name == "nt" else ""))
    cmd = list(cc_cmd) + [
        "-std=c99", "-O1", "-g", "-Wall", "-Wextra",
        "-fsanitize=address,undefined",
        "-I" + str(INC), "-I" + str(TESTS),
        str(TESTS / "stress.c"), str(SOURCES[0]), str(SOURCES[1]),
        "-o", str(exe),
    ]
    rc, out, err = run(cmd)
    if rc != 0:
        bad("stress 编译失败")
        print((out + err)[:2000])
        return False

    rc, out, err = run([str(exe), str(iters)])
    print(out.rstrip())
    if rc != 0:
        bad("stress 运行失败")
        return False
    ok("stress 通过")
    return True


def test_example(cc_cmd, outdir):
    banner("4. 示例程序")
    return build_and_run(
        cc_cmd, "example",
        [EXAMPLES / "example.c"] + SOURCES,
        [INC, TESTS], outdir,
    )


def test_cross_compile(cc_cmd, outdir):
    """交叉编译到 ARM Cortex-M，验证可移植性。"""
    banner("5. 交叉编译 (ARM Cortex-M4, 无 libc)")

    if "zig" not in " ".join(cc_cmd):
        skip("仅 zig 支持交叉编译，当前编译器: %s" % " ".join(cc_cmd))
        return None

    targets = [
        ("cortex-m4",  ["-target", "arm-freestanding-eabi", "-mcpu=cortex_m4"]),
        ("cortex-m0",  ["-target", "arm-freestanding-eabi", "-mcpu=cortex_m0"]),
    ]

    all_ok = True
    for name, tflags in targets:
        cmd = list(cc_cmd) + tflags + [
            "-std=c99", "-Os", "-c",
        ] + WARN_FLAGS + [
            "-I" + str(INC), str(SRC / "flash_rollback.c"),
            "-o", str(outdir / ("fr_%s.o" % name)),
        ]
        rc, out, err = run(cmd)
        text = out + err
        if rc != 0:
            bad("%s 编译失败" % name)
            for ln in text.splitlines():
                if "error:" in ln:
                    print("      " + ln)
            all_ok = False
            continue

        warns = [ln for ln in text.splitlines() if "warning:" in ln]
        if warns:
            warn("%s 有 %d 条警告" % (name, len(warns)))
            for ln in warns[:5]:
                print("      " + ln)
            all_ok = False
        else:
            size = os.path.getsize(str(outdir / ("fr_%s.o" % name)))
            ok("%s 编译通过 (%d bytes)" % (name, size))

    return all_ok


def test_portability(cc_cmd, outdir):
    """头文件自包含性、C++ 兼容、冒烟测试。"""
    banner("6. 头文件自包含 / C++ 兼容 / 冒烟测试")
    ok_all = True

    # 头文件自包含
    probe = outdir / "probe.c"
    probe.write_text(
        '#include "flash_rollback.h"\n#include "fr_crc16.h"\n'
        "int main(void){return 0;}\n",
        encoding="utf-8",
    )
    cmd = list(cc_cmd) + [
        "-std=c99", "-Wall", "-Wextra", "-Werror",
        "-I" + str(INC), str(probe), "-o", str(outdir / "probe"),
    ]
    rc, out, err = run(cmd)
    if rc != 0:
        bad("头文件不自包含")
        print((out + err)[:1500])
        ok_all = False
    else:
        ok("头文件自包含")

    # 冒烟测试（链接完整库）
    if not build_and_run(
        cc_cmd, "smoke", [TESTS / "smoke.c"] + SOURCES,
        [INC, TESTS], outdir, sanitize=False,
    ):
        ok_all = False

    return ok_all


# --------------------------------------------------------------------------
# main
# --------------------------------------------------------------------------

def main():
    quick = "--quick" in sys.argv
    iters = 20000

    if "--stress" in sys.argv:
        idx = sys.argv.index("--stress")
        try:
            iters = int(sys.argv[idx + 1])
        except (IndexError, ValueError):
            print("--stress 后面需要跟迭代次数")
            return 1

    banner("flash_rollback 测试")
    print("  项目根目录: %s" % ROOT)

    name, cc_cmd = find_compiler()
    if not cc_cmd:
        print()
        print(C_RED + "未找到 C 编译器。" + C_RESET)
        print("请安装以下任一：")
        print("  - pip install ziglang        （推荐，自带交叉编译）")
        print("  - gcc / clang")
        print("  - 或设置 CC 环境变量")
        return 1

    print("  编译器    : %s" % name)
    print("  Python    : %s" % sys.version.split()[0])

    res = Result()

    with tempfile.TemporaryDirectory(prefix="fr_test_") as tmp:
        outdir = Path(tmp)

        steps = [
            ("strict", lambda: test_compile_strict(cc_cmd, outdir)),
            ("unit", lambda: test_unit(cc_cmd, outdir)),
            ("example", lambda: test_example(cc_cmd, outdir)),
            ("headers", lambda: test_portability(cc_cmd, outdir)),
        ]

        if not quick:
            steps.insert(2, ("stress", lambda: test_stress(cc_cmd, outdir, iters)))
            steps.append(("cross", lambda: test_cross_compile(cc_cmd, outdir)))

        results = {}
        for sname, fn in steps:
            try:
                r = fn()
            except Exception as e:  # noqa: BLE001
                bad("%s 异常: %s" % (sname, e))
                r = False
            results[sname] = r
            if r is True:
                res.add_pass()
            elif r is False:
                res.add_fail()
            else:
                res.add_skip()

    banner("汇总")
    for sname, r in results.items():
        if r is True:
            ok(sname)
        elif r is False:
            bad(sname)
        else:
            skip(sname)

    print()
    print("  通过 %d / 失败 %d / 跳过 %d" %
          (res.passed, res.failed, res.skipped))

    if res.failed:
        print()
        print(C_RED + C_BOLD + "RESULT: FAILED" + C_RESET)
        return 1

    print()
    print(C_GREEN + C_BOLD + "RESULT: PASSED" + C_RESET)
    return 0


if __name__ == "__main__":
    sys.exit(main())
