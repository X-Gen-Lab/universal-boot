"""Check first-party C and C++ files using the repository's formatter."""
from pathlib import Path
import shutil
import subprocess

root = Path(__file__).resolve().parents[2]
formatter = shutil.which("clang-format-18")
if not formatter:
    raise SystemExit("Install clang-format-18 to run the repository style check")
files = subprocess.check_output(["git", "ls-files", "-z"], cwd=root).decode()
suffixes = {".c", ".h", ".cpp", ".hpp"}
paths = [name for name in files.split("\0") if name and Path(name).suffix in suffixes]
if not paths:
    raise SystemExit("No tracked first-party C sources")
subprocess.run([formatter, "--dry-run", "--Werror", *paths], cwd=root, check=True)
