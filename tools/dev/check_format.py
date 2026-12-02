"""Check first-party C and C++ files using the repository's formatter."""
from pathlib import Path
import os
import re
import shutil
import subprocess

root = Path(__file__).resolve().parents[2]
override = os.environ.get("UFF_CLANG_FORMAT")
candidates = [override] if override else ["clang-format-18", "clang-format"]
formatter = None
for name in candidates:
    binary = shutil.which(name)
    if binary and re.search(r"\bversion 18\.1\.8\b", subprocess.check_output(
            [binary, "--version"], text=True)):
        formatter = binary
        break
if not formatter:
    raise SystemExit("Install clang-format==18.1.8 or set UFF_CLANG_FORMAT to its executable")
files = subprocess.check_output(["git", "ls-files", "-z"], cwd=root).decode()
suffixes = {".c", ".h", ".cpp", ".hpp"}
paths = [name for name in files.split("\0") if name and Path(name).suffix in suffixes]
if not paths:
    raise SystemExit("No tracked first-party C sources")
subprocess.run([formatter, "--dry-run", "--Werror", *paths], cwd=root, check=True)
