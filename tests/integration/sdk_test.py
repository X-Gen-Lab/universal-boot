"""Install, relocate, build and run independent C and C++ consumers."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile


def main():
    cmake, build = sys.argv[1:]
    consumer = Path(__file__).resolve().parent / "consumer"
    with tempfile.TemporaryDirectory(prefix="uff-sdk-") as temp:
        dest = Path(temp)
        original = dest / "install"
        moved = dest / "relocated sdk"
        binary = dest / "consumer-build"
        commands = [
            [cmake, "--install", build, "--prefix", str(original)],
            [cmake, "-S", str(consumer), "-B", str(binary),
             "-DCMAKE_PREFIX_PATH=" + str(moved)],
            [cmake, "--build", str(binary)],
            [str(Path(cmake).with_name("ctest")), "--test-dir", str(binary),
             "--output-on-failure", "--no-tests=error"],
        ]
        env = os.environ.copy()
        # Preserve the sanitizer ABI when the installed archive is instrumented.
        cache = (Path(build) / "CMakeCache.txt").read_text()
        for line in cache.splitlines():
            for key, variable in (("CMAKE_C_FLAGS:STRING=", "CFLAGS"),
                                  ("CMAKE_CXX_FLAGS:STRING=", "CXXFLAGS"),
                                  ("CMAKE_EXE_LINKER_FLAGS:STRING=", "LDFLAGS"),
                                  ("CMAKE_C_COMPILER:FILEPATH=", "CC"),
                                  ("CMAKE_CXX_COMPILER:FILEPATH=", "CXX")):
                if line.startswith(key) and line[len(key):]:
                    env[variable] = line[len(key):]
        subprocess.run(commands[0], check=True)
        shutil.move(str(original), str(moved))
        for command in commands[1:]:
            subprocess.run(command, env=env, check=True)


if __name__ == "__main__":
    main()
