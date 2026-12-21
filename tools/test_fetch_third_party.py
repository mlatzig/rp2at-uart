"""Tests for fetch_third_party.py, offline: small ZIP archives made by the test stand in for FreeDOS and GW-BASIC, the
real table is only checked for its form."""
import contextlib
import hashlib
import http.client
import io
import os
import pathlib
import re
import tempfile
import unittest
import zipfile

import fetch_third_party as ftp

BOOT = b"boot disk" * 100
DSK1 = b"install disk" * 50
GWB = b"MZ gw-basic" * 30
SRC = b"PK source package stand-in" * 10


def _sha(data):
    return hashlib.sha256(data).hexdigest()


def _zip(path, members):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for name, data in members.items():
            z.writestr(name, data)
    with open(path, "rb") as f:
        return f.read()


class FetchTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = self._tmp.name
        self.store = os.path.join(self.tmp, "store", "deep")
        os.makedirs(self.store)
        self.dest = os.path.join(self.tmp, "third_party")
        fd = _zip(os.path.join(self.store, "FD-TEST.ZIP"),
                  {"144m/x86BOOT.img": BOOT, "144m/x86DSK01.img": DSK1, "readme.txt": b"x",
                   "../evil.txt": b"must never be written"})
        gw = _zip(os.path.join(self.store, "gw.zip"), {"DEVEL/GWBASIC/GWBASICA.EXE": GWB})
        with open(os.path.join(self.store, "src.zip"), "wb") as f:
            f.write(SRC)
        self.archives = [
            {"name": "fd-test.zip", "url": "https://invalid.example/fd-test.zip", "size": len(fd), "sha256": _sha(fd),
             "extract": [("144m/x86BOOT.img", "freedos/144m/x86BOOT.img", len(BOOT), _sha(BOOT)),
                         ("144m/x86DSK01.img", "freedos/144m/x86DSK01.img", len(DSK1), _sha(DSK1))]},
            {"name": "gw.zip", "url": "https://invalid.example/gw.zip", "size": len(gw), "sha256": _sha(gw),
             "extract": [("DEVEL/GWBASIC/GWBASICA.EXE", "gwbasic/GWBASICA.EXE", len(GWB), _sha(GWB))]},
        ]
        self.sources = [{"name": "src.zip", "url": "https://invalid.example/src.zip", "size": len(SRC),
                         "sha256": _sha(SRC)}]

    def tearDown(self):
        self._tmp.cleanup()

    def fetch(self, *args):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = ftp.run(["fetch_third_party.py", "--dest", self.dest] + list(args), self.archives, self.sources)
        return rc, out.getvalue() + err.getvalue()

    def read(self, rel):
        with open(os.path.join(self.dest, *rel.split("/")), "rb") as f:
            return f.read()

    def written(self):
        return sorted(p.relative_to(self.dest).as_posix() for p in pathlib.Path(self.dest).rglob("*") if p.is_file())

    def test_from_dir_extracts_only_the_expected_files(self):
        rc, out = self.fetch("--from", os.path.join(self.tmp, "store"))
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.read("freedos/144m/x86BOOT.img"), BOOT)
        self.assertEqual(self.read("freedos/144m/x86DSK01.img"), DSK1)
        self.assertEqual(self.read("gwbasic/GWBASICA.EXE"), GWB)
        self.assertEqual(self.written(), ["downloads/fd-test.zip", "downloads/gw.zip", "freedos/144m/x86BOOT.img",
                                          "freedos/144m/x86DSK01.img", "gwbasic/GWBASICA.EXE"])
        self.assertFalse(os.path.exists(os.path.join(self.tmp, "evil.txt")))

    def test_second_run_uses_the_kept_archives(self):
        self.assertEqual(self.fetch("--from", self.store)[0], 0)
        os.remove(os.path.join(self.dest, "gwbasic", "GWBASICA.EXE"))
        rc, out = self.fetch()             # no --from, no network: the archives in downloads/ are used
        self.assertEqual(rc, 0, out)
        self.assertIn("present, SHA-256 ok", out)
        self.assertEqual(self.read("gwbasic/GWBASICA.EXE"), GWB)

    def test_wrong_checksum_stops_and_writes_nothing(self):
        self.archives[1]["sha256"] = "0" * 64
        rc, out = self.fetch("--from", self.store)
        self.assertEqual(rc, 1)
        self.assertIn("gw.zip: not found with the expected SHA-256", out)
        self.assertFalse(os.path.exists(os.path.join(self.dest, "gwbasic")))

    def test_tampered_kept_archive_is_replaced(self):
        self.assertEqual(self.fetch("--from", self.store)[0], 0)
        with open(os.path.join(self.dest, "downloads", "gw.zip"), "r+b") as f:
            f.write(b"XX")
        rc, out = self.fetch("--from", self.store)
        self.assertEqual(rc, 0, out)
        self.assertIn("gw.zip: copied from", out)

    def test_wrong_member_checksum(self):
        rel, member = self.archives[0]["extract"][1][1], self.archives[0]["extract"][1]
        self.archives[0]["extract"][1] = (member[0], rel, member[2], "1" * 64)
        rc, out = self.fetch("--from", self.store)
        self.assertEqual(rc, 1)
        self.assertIn("x86DSK01.img: wrong SHA-256", out)
        self.assertFalse(os.path.exists(os.path.join(self.dest, "freedos")))

    def test_missing_member(self):
        self.archives[1]["extract"][0] = ("DEVEL/GWBASIC/NONE.EXE", "gwbasic/NONE.EXE", 1, "2" * 64)
        rc, out = self.fetch("--from", self.store)
        self.assertEqual(rc, 1)
        self.assertIn("member DEVEL/GWBASIC/NONE.EXE missing", out)

    def test_url_base_download(self):
        mirror = os.path.join(self.tmp, "mirror")
        os.makedirs(mirror)
        for src, name in (("FD-TEST.ZIP", "fd-test.zip"), ("gw.zip", "gw.zip"), ("src.zip", "src.zip")):
            with open(os.path.join(self.store, src), "rb") as f, open(os.path.join(mirror, name), "wb") as g:
                g.write(f.read())
        rc, out = self.fetch("--sources", "--url-base", pathlib.Path(mirror).as_uri())
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.read("gwbasic/GWBASICA.EXE"), GWB)
        self.assertEqual(self.read("freedos-sources/src.zip"), SRC)

    def test_download_too_long_is_refused(self):
        self.sources[0]["size"] -= 1
        mirror = os.path.join(self.tmp, "mirror")
        os.makedirs(mirror)
        with open(os.path.join(mirror, "src.zip"), "wb") as f:
            f.write(SRC)
        self.archives = []
        rc, out = self.fetch("--sources", "--url-base", pathlib.Path(mirror).as_uri())
        self.assertEqual(rc, 1)
        self.assertIn("more than the expected", out)
        self.assertFalse(os.path.exists(os.path.join(self.dest, "freedos-sources", "src.zip")))

    def test_sources_from_dir(self):
        rc, out = self.fetch("--sources", "--from", self.store)
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.read("freedos-sources/src.zip"), SRC)

    def test_usage_errors(self):
        self.assertEqual(self.fetch("--bogus")[0], 2)
        self.assertEqual(self.fetch("--from")[0], 2)
        self.assertEqual(self.fetch("--from", os.path.join(self.tmp, "nonexistent"))[0], 2)
        self.assertEqual(self.fetch("--from", self.store, "--url-base", "https://x")[0], 2)

    def test_bad_url_base_is_a_clean_error(self):
        rc, out = self.fetch("--url-base", "no-scheme-mirror")
        self.assertEqual(rc, 1)
        self.assertIn("download failed", out)
        self.assertNotIn("Traceback", out)

    def test_truncated_download_is_a_clean_error(self):
        class Truncated:
            def __enter__(self):
                return self

            def __exit__(self, *a):
                return False

            def read(self, n):
                raise http.client.IncompleteRead(b"partial", 100)

        saved = ftp.urllib.request.urlopen
        ftp.urllib.request.urlopen = lambda req, timeout=None: Truncated()
        try:
            rc, out = self.fetch("--url-base", "https://mirror.invalid")
        finally:
            ftp.urllib.request.urlopen = saved
        self.assertEqual(rc, 1)
        self.assertIn("download failed: IncompleteRead", out)
        self.assertNotIn("Traceback", out)

    def test_mismatch_suggests_the_release_zip(self):
        mirror = os.path.join(self.tmp, "mirror")
        os.makedirs(mirror)
        with open(os.path.join(mirror, "fd-test.zip"), "wb") as f:
            f.write(b"x" * 10)        # an upstream file that changed
        rc, out = self.fetch("--url-base", pathlib.Path(mirror).as_uri())
        self.assertEqual(rc, 1)
        self.assertIn("wrong size or SHA-256", out)
        self.assertIn("--from", out)

    def test_quiet(self):
        rc, out = self.fetch("-q", "--from", self.store)
        self.assertEqual(rc, 0)
        self.assertEqual(out, "")


class TableTest(unittest.TestCase):
    def test_real_table_form(self):
        names = set()
        for e in ftp.ARCHIVES + ftp.SOURCE_ARCHIVES:
            self.assertRegex(e["sha256"], r"^[0-9a-f]{64}$")
            self.assertTrue(e["url"].startswith("https://"), e["url"])
            self.assertTrue(e["url"].endswith("/" + e["name"]), e["url"])
            self.assertGreater(e["size"], 0)
            self.assertNotIn(e["name"].lower(), names)
            names.add(e["name"].lower())
            for member, rel, size, sha in e.get("extract", []):
                self.assertRegex(sha, r"^[0-9a-f]{64}$")
                self.assertFalse(rel.startswith("/") or ".." in rel.split("/"), rel)
        rels = [rel for e in ftp.ARCHIVES for _, rel, _, _ in e["extract"]]
        self.assertIn("freedos/144m/x86BOOT.img", rels)
        self.assertEqual(sum(bool(re.fullmatch(r"freedos/144m/x86DSK0[1-6]\.img", r)) for r in rels), 6)
        self.assertIn("gwbasic/GWBASICA.EXE", rels)
        self.assertEqual(sorted(e["name"] for e in ftp.SOURCE_ARCHIVES),
                         ["chkdsk.zip", "dfp100s.zip", "edit.zip", "fdisk.zip", "format.zip", "freecom.zip",
                          "kernel.zip", "mem.zip"])


if __name__ == "__main__":
    unittest.main()
