"""Release attachment and public checksum contracts using a local GitHub stand-in."""

import hashlib
import io
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parents[1] / "tools/dev")]
import attach_release
import release_readback

REPO = "example/fixture"
TAG = "v1.0.0-rc.2"
MANIFEST = "SHA256SUMS"


class LocalRelease:
    """Store assets on disk and model immutable upload, interrupted ACK and GitHub metadata."""

    def __init__(self, directory):
        self.directory = directory
        self.directory.mkdir()
        self.uploads = []
        self.fail_after = None
        self.states = {}
        self.sizes = {}

    def check_output(self, argv, *, text):
        if argv != ["gh", "release", "view", TAG, "--repo", REPO, "--json", "assets"] or not text:
            raise AssertionError(argv)
        assets = [
            {"name": path.name,
             "state": self.states.get(path.name, "uploaded"),
             "size": self.sizes.get(path.name, path.stat().st_size)}
            for path in self.directory.iterdir()
        ]
        return json.dumps({"assets": assets})

    def run(self, argv, *, check):
        tool, verb, action, tag, option, repo, *rest = argv
        if (tool, verb, tag, option, repo) != ("gh", "release", TAG, "--repo", REPO) or not check:
            raise AssertionError(argv)
        if action == "download" and rest[::2] == ["--pattern", "--dir"]:
            self.fetch(repo, tag, rest[1], rest[3])
        elif action == "upload" and len(rest) == 1:
            source = Path(rest[0])
            target = self.directory / source.name
            if target.exists():
                raise AssertionError(f"attempted to replace published asset {target.name}")
            shutil.copyfile(source, target)
            self.uploads.append(target.name)
            if self.fail_after == target.name:
                raise subprocess.CalledProcessError(1, argv)
        else:
            raise AssertionError(argv)
        return subprocess.CompletedProcess(argv, 0)

    def fetch(self, repo, tag, name, destination):
        if (repo, tag) != (REPO, TAG):
            raise AssertionError((repo, tag))
        target = destination / name
        shutil.copyfile(self.directory / name, target)
        return target


class ReleaseAttachment(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name)
        self.release = LocalRelease(self.work / "release")
        self.checksums = self.release.directory / MANIFEST
        self.first = self.work / "a.bin"
        self.second = self.work / "b.bin"
        self.first.write_bytes(b"first build of A")
        self.second.write_bytes(b"first build of B")
        self.files = [self.second, self.first]

    def attach(self):
        with tempfile.TemporaryDirectory(dir=self.work) as staging:
            with patch.object(attach_release, "subprocess", self.release):
                attach_release.attach(REPO, TAG, MANIFEST, self.files, Path(staging))

    def read_public_assets(self):
        with patch.object(release_readback, "fetch", self.release.fetch):
            return release_readback.download(REPO, TAG, self.work / "downloads",
                                             {path.name for path in self.files})

    def test_first_attachment_sorts_names_seals_last_and_reads_back(self):
        self.attach()
        self.assertEqual(self.release.uploads, ["a.bin", "b.bin", MANIFEST])
        digests = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in (self.first, self.second)}
        self.assertEqual(self.checksums.read_text(), "".join(f"{v}  {k}\n" for k, v in digests.items()))
        self.assertEqual(self.read_public_assets(), digests)

    def test_repeat_retains_first_published_bytes_and_manifest(self):
        self.attach()
        original = self.checksums.read_bytes()
        self.release.uploads.clear()
        self.first.write_bytes(b"rebuilt with another timestamp")
        self.attach()
        self.assertEqual(self.checksums.read_bytes(), original)
        self.assertEqual(self.release.uploads, [])

    def test_retry_after_lost_upload_ack_seals_remote_and_new_assets(self):
        self.release.fail_after = "a.bin"
        with self.assertRaises(subprocess.CalledProcessError):
            self.attach()
        self.assertFalse(self.checksums.exists())
        self.release.fail_after = None
        self.first.write_bytes(b"second build of A")
        self.second.write_bytes(b"second build of B")
        self.attach()
        hashes = self.read_public_assets()
        self.assertEqual(hashes["a.bin"], hashlib.sha256(b"first build of A").hexdigest())
        self.assertEqual(hashes["b.bin"], hashlib.sha256(b"second build of B").hexdigest())
        self.assertEqual(self.release.uploads, ["a.bin", "b.bin", MANIFEST])

    def test_changed_asset_is_rejected_by_attachment_and_public_readback(self):
        self.attach()
        self.release.uploads.clear()
        (self.release.directory / self.first.name).write_bytes(b"different contents")
        with self.assertRaisesRegex(ValueError, "disagree"):
            self.attach()
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            self.read_public_assets()
        self.assertEqual(self.release.uploads, [])

    def test_corrupt_manifest_is_rejected_by_attachment_and_public_readback(self):
        self.attach()
        self.release.uploads.clear()
        self.checksums.write_bytes(self.checksums.read_bytes() * 2)
        with self.assertRaisesRegex(ValueError, "disagree"):
            self.attach()
        with self.assertRaisesRegex(ValueError, "malformed"):
            self.read_public_assets()
        self.assertEqual(self.release.uploads, [])

    def test_manifest_preceding_a_missing_asset_is_preserved(self):
        self.attach()
        original = self.checksums.read_bytes()
        self.release.uploads.clear()
        (self.release.directory / self.second.name).unlink()
        with self.assertRaisesRegex(ValueError, "precedes missing"):
            self.attach()
        self.assertEqual(self.checksums.read_bytes(), original)
        self.assertEqual(self.release.uploads, [])

    def test_empty_remote_asset_is_not_sealed(self):
        (self.release.directory / self.first.name).touch()
        with self.assertRaisesRegex(ValueError, "incomplete"):
            self.attach()
        self.assertFalse(self.checksums.exists())
        self.assertEqual(self.release.uploads, [])

    def test_incomplete_github_state_or_download_size_mismatch_is_rejected(self):
        name = self.first.name
        remote = self.release.directory / name
        shutil.copyfile(self.first, remote)
        self.release.states[name] = "starter"
        with self.assertRaisesRegex(ValueError, "incomplete"):
            self.attach()
        self.release.states[name] = "uploaded"
        self.release.sizes[name] = remote.stat().st_size + 1
        with self.assertRaisesRegex(ValueError, "download size mismatch"):
            self.attach()
        self.assertFalse(self.checksums.exists())
        self.assertEqual(self.release.uploads, [])

    def test_partial_source_archive_must_match_frozen_files_modes_and_symlinks(self):
        local = self.work / f"universal-boot-source-{TAG}.tar.gz"
        remote = self.release.directory / local.name
        self.files = [local]

        def write_source(path, *, payload=b"tracked source", mode=0o755, target="boot.c", repack=False):
            regular = tarfile.TarInfo("project/boot.c")
            regular.size = len(payload)
            regular.mode = mode
            link = tarfile.TarInfo("project/default.c")
            link.type = tarfile.SYMTYPE
            link.linkname = target
            entries = [(regular, io.BytesIO(payload)), (link, None)]
            if repack:
                entries.reverse()
            with tarfile.open(path, "w:gz") as archive:
                for member, data in entries:
                    member.mtime = 1720000000 if repack else 0
                    archive.addfile(member, data)

        write_source(local)
        for change in ({"payload": b"earlier source"}, {"mode": 0o644}, {"target": "legacy.c"}):
            with self.subTest(change=change):
                write_source(remote, **change)
                with self.assertRaisesRegex(ValueError, "published source differs"):
                    self.attach()
                self.assertEqual(self.release.uploads, [])
                self.assertFalse(self.checksums.exists())

        write_source(remote, repack=True)
        self.assertNotEqual(local.read_bytes(), remote.read_bytes())
        self.attach()
        self.assertEqual(self.release.uploads, [MANIFEST])
        self.assertEqual(self.read_public_assets()[local.name], hashlib.sha256(remote.read_bytes()).hexdigest())

    def test_truncated_gzip_footer_and_empty_tar_are_rejected_before_sealing(self):
        local = self.work / "firmware.tar.gz"
        remote = self.release.directory / local.name
        self.files = [local]
        with tarfile.open(local, "w:gz") as archive:
            member = tarfile.TarInfo("image.bin")
            member.size = 5
            archive.addfile(member, io.BytesIO(b"image"))
        remote.write_bytes(local.read_bytes()[:-5])
        with self.assertRaises((EOFError, OSError, tarfile.TarError)):
            self.attach()
        self.assertFalse(self.checksums.exists())
        with tarfile.open(remote, "w:gz"):
            pass
        with self.assertRaisesRegex(ValueError, "empty release archive"):
            self.attach()
        self.assertFalse(self.checksums.exists())
        shutil.copyfile(local, remote)
        self.attach()
        self.assertEqual(self.release.uploads, [MANIFEST])
        self.assertEqual(self.read_public_assets()[local.name], hashlib.sha256(local.read_bytes()).hexdigest())


if __name__ == "__main__":
    unittest.main(verbosity=2)
