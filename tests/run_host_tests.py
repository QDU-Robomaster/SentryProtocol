"""Compile and run SentryProtocol HS2 purchase regression against LibXR + Referee.

Production module headers are copied unchanged except private access is widened so
the test can step the actual UART parser and the periodic SentryProtocol worker.
The none backend's thread entry is disabled in a temporary copy of its header.
No source checkout is modified.
"""

import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess
import tempfile


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--libxr", type=Path, required=True)
    args = parser.parse_args()

    tests_dir = Path(__file__).resolve().parent
    module_dir = tests_dir.parent
    modules_root = module_dir.parent.parent
    referee_dir = modules_root / "QDU-Robomaster" / "Referee"
    libxr = args.libxr.resolve()

    module_include_dirs = [
        module_dir,
        referee_dir,
    ]

    libxr_include_dirs = [
        libxr / "src",
        libxr / "src/core",
        libxr / "src/core/assert",
        libxr / "src/core/print",
        libxr / "src/core/rw",
        libxr / "src/system",
        libxr / "src/utils",
        libxr / "src/structure",
        libxr / "src/structure/queue",
        libxr / "src/middleware",
        libxr / "src/middleware/database",
        libxr / "src/middleware/logger",
        libxr / "src/middleware/message",
        libxr / "src/middleware/ramfs",
        libxr / "src/middleware/terminal",
        libxr / "src/driver",
        libxr / "lib/Eigen",
    ]

    libxr_sources = [
        libxr / "src/libxr.cpp",
        libxr / "src/core/libxr_mem_cmp.cpp",
        libxr / "src/core/libxr_mem_o3.cpp",
        libxr / "src/core/print/writer_runtime.cpp",
        libxr / "src/core/rw/read_port.cpp",
        libxr / "src/core/rw/stdio.cpp",
        libxr / "src/core/rw/write_port.cpp",
        libxr / "src/core/rw/write_stream.cpp",
        libxr / "src/middleware/message/packet/packet.cpp",
        libxr / "src/middleware/message/publish.cpp",
        libxr / "src/middleware/message/server/server.cpp",
        libxr / "src/middleware/message/topic.cpp",
        libxr / "src/structure/list.cpp",
        libxr / "src/structure/lockfree_list.cpp",
        libxr / "src/structure/queue/queue_base.cpp",
        libxr / "src/system/async.cpp",
        libxr / "src/system/timer.cpp",
        libxr / "src/utils/crc_o3.cpp",
    ]

    common_flags = [
        "-std=c++20",
        "-fno-rtti",
        "-fno-exceptions",
        "-DEIGEN_NO_IO",
        "-DLIBXR_DEBUG_BUILD",
        "-DLIBXR_SINGLE_CORE=0",
        "-DLIBXR_SYSTEM_none=True",
        "-DLIBXR_DEFAULT_SCALAR=double",
        "-DLIBXR_LOG_LEVEL=4",
        "-DLIBXR_LOG_OUTPUT_LEVEL=4",
        "-DXR_LOG_MESSAGE_MAX_LEN=64",
        "-DLIBXR_PRINT_ENABLE_INTEGER=1",
        "-DLIBXR_PRINT_ENABLE_TEXT=1",
        "-DLIBXR_PRINT_ENABLE_POINTER=0",
        "-DLIBXR_PRINT_ENABLE_FLOAT=1",
        "-DLIBXR_PRINT_INTEGER_ENABLE_BASE8_16=1",
        "-DLIBXR_PRINT_INTEGER_ENABLE_64BIT=0",
        "-DLIBXR_PRINT_FLOAT_ENABLE_FIXED=1",
        "-DLIBXR_PRINT_FLOAT_ENABLE_DOUBLE=0",
        "-DLIBXR_PRINT_FLOAT_ENABLE_SCIENTIFIC=0",
        "-DLIBXR_PRINT_FLOAT_ENABLE_GENERAL=0",
        "-DLIBXR_PRINT_FLOAT_ENABLE_LONG_DOUBLE=0",
        "-DLIBXR_PRINT_ENABLE_WIDTH=1",
        "-DLIBXR_PRINT_ENABLE_PRECISION=1",
        "-DLIBXR_PRINT_ENABLE_ALTERNATE=0",
        "-DLIBXR_PRINT_ENABLE_EXPLICIT_ARGUMENT_INDEXING=0",
    ]
    strict_flags = ["-Wall", "-Wextra", "-Werror"]

    inc_args: list[str] = []
    for inc in module_include_dirs:
        inc_args += ["-I", str(inc)]
    for inc in libxr_include_dirs:
        inc_args += ["-isystem", str(inc)]

    with tempfile.TemporaryDirectory(prefix="sentry-purchase-") as tmpdir:
        tmp = Path(tmpdir)
        none_dir = tmp / "system_none"
        none_dir.mkdir()
        src_none = libxr / "system/none"
        for item in src_none.iterdir():
            if item.suffix in (".hpp", ".cpp"):
                text = item.read_text(encoding="utf-8")
                if item.name == "thread.hpp":
                    # system/none executes Thread::Create synchronously; keep it
                    # non-blocking so Referee's UART loop does not stall host tests.
                    text = text.replace(
                        "    function(arg);",
                        "    UNUSED(arg);\n    UNUSED(function);",
                    )
                (none_dir / item.name).write_text(text, encoding="utf-8")

        module_headers = tmp / "module_headers"
        module_headers.mkdir()
        for header in (
            referee_dir / "Referee.hpp",
            module_dir / "SentryProtocol.hpp",
        ):
            source = header.read_text(encoding="utf-8")
            (module_headers / header.name).write_text(
                source.replace(" private:", " public:"), encoding="utf-8"
            )

        all_inc_args = ["-I", str(module_headers), *inc_args, "-isystem", str(none_dir)]
        all_libxr_sources = [
            *libxr_sources,
            none_dir / "libxr_system.cpp",
            none_dir / "mutex.cpp",
            none_dir / "semaphore.cpp",
            none_dir / "thread.cpp",
        ]
        jobs: list[tuple[list[str], Path]] = []
        test_obj = tmp / "purchase_test.o"
        jobs.append((
            [args.cxx, *common_flags, *strict_flags, *all_inc_args, "-c",
             str(tests_dir / "purchase_test.cpp"), "-o", str(test_obj)],
            test_obj,
        ))

        for idx, src in enumerate(all_libxr_sources):
            obj = tmp / f"libxr_{idx}.o"
            jobs.append((
                [args.cxx, *common_flags, *all_inc_args, "-c", str(src), "-o", str(obj)],
                obj,
            ))

        with ThreadPoolExecutor(max_workers=6) as pool:
            futures = [pool.submit(subprocess.run, cmd, check=True) for cmd, _ in jobs]
            for fut in futures:
                fut.result()

        objs = [obj for _, obj in jobs]
        exe = tmp / "purchase_test"
        subprocess.run([args.cxx, *[str(o) for o in objs], "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=30)


if __name__ == "__main__":
    main()
