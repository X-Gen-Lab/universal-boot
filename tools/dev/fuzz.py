"""Run bounded libFuzzer campaigns seeded from valid public wire bytes."""
import argparse
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import zlib


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("--runs", type=int, default=12000)
    args = parser.parse_args()
    if args.runs <= 0:
        parser.error("--runs must be positive")
    root = Path(__file__).resolve().parents[2]
    # Pull a genuine signed vector directly from the checked source fixture.
    fixture = (root / "tests/behavior/image_vector.h").read_text()
    arrays = re.findall(r"\{\s*((?:0x[0-9A-Fa-f]{2}\s*,?\s*)+)\}", fixture)
    vectors = [bytes(int(v, 16) for v in re.findall(r"0x[0-9A-Fa-f]{2}", a))
               for a in arrays]
    images = [v for v in vectors if v.startswith(b"UFI1")]
    if not images:
        raise SystemExit("Signed UFI1 seed missing")
    # The encoder and host agree on the exact magic, version and CRC.
    body = struct.pack("<4sBBHI", b"UFF1", 2, 0, 0, 1)
    frame = body + struct.pack("<I", zlib.crc32(body) & 0xffffffff)
    with tempfile.TemporaryDirectory(prefix="uff-fuzz-") as tmp:
        for target, seeds in (("image", images + [b"1.0.0-rc.1"]),
                              ("frame", [frame])):
            corpus = Path(tmp) / target
            corpus.mkdir()
            for i, seed in enumerate(seeds):
                (corpus / str(i)).write_bytes(seed)
            exe = args.build.resolve() / "tests" / "fuzz" / ("uff_fuzz_" + target)
            subprocess.run([str(exe), str(corpus), "-seed=9019",
                            "-max_len=2128", f"-runs={args.runs}"], check=True)


if __name__ == "__main__":
    main()
