"""fetch_third_party.py - download the third-party files the boot floppy is built from (FreeDOS 1.4, GW-BASIC).

usage: python3 tools/fetch_third_party.py [--dest DIR] [--sources] [--from DIR]... [--url-base URL] [-q|--quiet]
       python3 tools/fetch_third_party.py --list
       python3 tools/fetch_third_party.py -h | --help
       (Windows: py instead of python3)

  --dest DIR      where to put the files (default: third_party/ in the repository root; the build looks there)
  --sources       also fetch the FreeDOS 1.4 package archives with the source code of the components on drive A:
                  (kernel, FreeCOM, FORMAT, FDISK, MEM, EDIT, CHKDSK) and the D-Flat+ library source used by EDIT
                  (dfp100s.zip) into DIR/freedos-sources/ - needed for a release, not for building
  --from DIR      offline: take the archives from DIR (searched with its subdirectories, names compared without case)
                  instead of downloading them; may be given more than once
  --url-base URL  download every archive from URL/<archive name> (a mirror holding the archives side by side)
                  instead of the original locations
  --list          print the archives with their URLs and SHA-256 values, then exit
  -q, --quiet     print errors only

What it writes (only these names; nothing else is taken from the archives):
  DIR/downloads/FD14-FloppyEdition.zip, GWB26A05.ZIP   the verified archives (kept, so a second run needs no network)
  DIR/freedos/144m/x86BOOT.img, x86DSK01.img ... x86DSK06.img   from the FreeDOS 1.4 floppy edition
  DIR/gwbasic/GWBASICA.EXE                              from TK Chia's GW-BASIC release 20261005
  DIR/freedos-sources/<package>.zip                     with --sources: the package archives, unchanged

Every archive is checked against the SHA-256 value below before it is used, every extracted file as well; a wrong
value stops the script and nothing from that archive is written. The files are only stored and read, never run.
An archive already in DIR with the right SHA-256 is not fetched again. If an upstream file changed (wrong SHA-256),
take the archives from an unpacked release ZIP (rp2at-uart-<version>-sources-and-licences.zip) with --from <dir>.

After a first run, re-run cmake (the configure step checks for the files).

Exit codes: 0 ok, 1 error (download failed, archive not found, wrong SHA-256, a member missing), 2 usage.
"""
import hashlib
import http.client
import os
import sys
import tempfile
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_DEST = os.path.join(HERE, "..", "third_party")

FREEDOS_FILES = "https://www.ibiblio.org/pub/micro/pc-stuff/freedos/files/"
FREEDOS_BASE = FREEDOS_FILES + "repositories/1.4/base/"

# name: the archive's file name (also its name below a --url-base mirror and in a --from directory);
# extract: (member in the archive, path below --dest, size, SHA-256) - read by name, never by the archive's own paths.
ARCHIVES = [
    {
        "name": "FD14-FloppyEdition.zip",
        "url": FREEDOS_FILES + "distributions/1.4/FD14-FloppyEdition.zip",
        "size": 23624258,
        "sha256": "45b1fa7c52dd996c3bfa5e352ffcd410781b952a6ad629f15a4c9ec4bbaefc5a",
        "extract": [
            ("144m/x86BOOT.img", "freedos/144m/x86BOOT.img", 1474560,
             "552f7cbb0625960c050a3e682a4d2121cc2ffdfa9dc9d592ccd49edf179333dc"),
            ("144m/x86DSK01.img", "freedos/144m/x86DSK01.img", 1474560,
             "b9dd5315f50a8b770b3d2ecb623b18ed067660e22f421504d199254f7f653516"),
            ("144m/x86DSK02.img", "freedos/144m/x86DSK02.img", 1474560,
             "4a951f15da8dd98e54ea84f07fe2a7802e914aa8e66942f646d2e11ca3943e59"),
            ("144m/x86DSK03.img", "freedos/144m/x86DSK03.img", 1474560,
             "fbfd172e1ac4bc4abb3f656cae94e2727d2b48b4d02cef0362564048f83f35da"),
            ("144m/x86DSK04.img", "freedos/144m/x86DSK04.img", 1474560,
             "894d49c4dfdd294e33878ca317e19a0322f267f639b247a6b2a669799b4720f8"),
            ("144m/x86DSK05.img", "freedos/144m/x86DSK05.img", 1474560,
             "0362e084497c5c995ccab1523c4e39f94b7139f988ffa3a4f7e871452c352f3c"),
            ("144m/x86DSK06.img", "freedos/144m/x86DSK06.img", 1474560,
             "7a93d1d4e47f5edd5d0a9f17d57c3417ae135052db9449a67aa374a3b4316d80"),
        ],
    },
    {
        "name": "GWB26A05.ZIP",
        "url": "https://codeberg.org/tkchia/GW-BASIC/releases/download/20261005/GWB26A05.ZIP",
        "size": 77327,
        "sha256": "077e4b36c079fecbd127cc85a01ce6b4d6ad9e8546c7e6a6d43e5c3a37243d6b",
        "extract": [
            ("DEVEL/GWBASIC/GWBASICA.EXE", "gwbasic/GWBASICA.EXE", 51760,
             "1a7b92b1aaf893e7f040190b8fa728e3c5b4dd82caaded8fefd0a471f669f7f7"),
        ],
    },
]

# The FreeDOS 1.4 package archives (binaries + SOURCE/) of the components on drive A:, stored unchanged in
# freedos-sources/. Where the repository keeps versions in subdirectories, the version whose binaries equal the ones of
# the floppy edition is pinned (fdisk and chkdsk have newer packages in base/ than the floppy edition).
SOURCE_ARCHIVES = [
    {"name": "kernel.zip", "url": FREEDOS_BASE + "kernel/20250409.9/kernel.zip", "size": 772692,
     "sha256": "43ed55fec6e795bb24e658302c7fae9eec9eb8dfeaba15734317b3f8302706d6"},
    {"name": "freecom.zip", "url": FREEDOS_BASE + "freecom.zip", "size": 2038253,
     "sha256": "3a7cfa03cce242031926cd67b69e1fd030d1c27127885d927629945f3137b6f0"},
    {"name": "format.zip", "url": FREEDOS_BASE + "format/20250409.9/format.zip", "size": 192359,
     "sha256": "9a92d833dae6f441f82bae50919f07f2abf57e34cbee8420ef26889c2124b5c2"},
    {"name": "fdisk.zip", "url": FREEDOS_BASE + "fdisk/20250316.0/fdisk.zip", "size": 289713,
     "sha256": "7bb9a4a4b01f5de9f25ec1212c96b19c86a7399baa99fc0b30d88e94573bade4"},
    {"name": "mem.zip", "url": FREEDOS_BASE + "mem.zip", "size": 106677,
     "sha256": "ec98eb5e7afa15f587e0f85f4a748611c398cbe88bf571b17e6341532b9b746d"},
    {"name": "edit.zip", "url": FREEDOS_BASE + "edit.zip", "size": 132858,
     "sha256": "6fc7bb68283f22387d0d5f310bf0cfc40af37324ad6bea7a574b57287bbb9841"},
    {"name": "chkdsk.zip", "url": FREEDOS_BASE + "chkdsk/20250316.0/chkdsk.zip", "size": 431989,
     "sha256": "81233b68ffa1ed5d64738bc8507641bfc015d83fd2384f329969364ea4f5714b"},
    # EDIT links the D-Flat+ library and its tools library DTOOL, whose source edit.zip lacks: D-Flat+ 1.0.0, the
    # closest upstream release, holds both (DTOOL: target dtoolslib of SOURCE/DFLATP/DFLATP.MAK); the exact library
    # version inside EDIT 0.9b cannot be confirmed
    {"name": "dfp100s.zip", "url": FREEDOS_FILES + "devel/libs/dflat/dfp100s.zip", "size": 164472,
     "sha256": "7616d1fe54a163f33cf27aa9ef46632040e24701053e7c9b30a3bbd388614911"},
]

CHUNK = 1 << 16
MISMATCH_HINT = ("if the upstream file changed, take the archives from an unpacked release ZIP "
                 "(rp2at-uart-<version>-sources-and-licences.zip) with --from <dir>")


class FetchError(Exception):
    pass


def _say(quiet, text):
    if not quiet:
        print(text)


def file_sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(CHUNK), b""):
            h.update(block)
    return h.hexdigest()


def _matches(path, entry):
    return os.path.isfile(path) and os.path.getsize(path) == entry["size"] and file_sha256(path) == entry["sha256"]


def _write_atomic(path, chunks):
    """Writes the byte chunks to path through a temporary file in the same directory (no half-written file)."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=".part-", dir=os.path.dirname(path))
    try:
        with os.fdopen(fd, "wb") as f:
            for c in chunks:
                f.write(c)
        os.replace(tmp, path)
    except BaseException:
        if os.path.exists(tmp):
            os.remove(tmp)
        raise


def _find_local(entry, from_dirs):
    """The first file named like the archive (any case) below one of from_dirs with the right size and SHA-256."""
    want = entry["name"].lower()
    for top in from_dirs:
        for root, dirs, files in os.walk(top):
            dirs.sort()
            for name in sorted(files):
                if name.lower() == want:
                    path = os.path.join(root, name)
                    if _matches(path, entry):
                        return path
    return None


def _download(url, entry):
    """The archive's bytes from url as a list of chunks: at most size bytes, size and SHA-256 checked."""
    h = hashlib.sha256()
    chunks = []
    total = 0
    try:
        req = urllib.request.Request(url, headers={"User-Agent": "rp2at-uart fetch_third_party.py"})
        with urllib.request.urlopen(req, timeout=60) as r:
            while True:
                block = r.read(CHUNK)
                if not block:
                    break
                total += len(block)
                if total > entry["size"]:
                    raise FetchError("%s: more than the expected %d bytes - %s"
                                     % (url, entry["size"], MISMATCH_HINT))
                h.update(block)
                chunks.append(block)
    except (OSError, http.client.HTTPException, ValueError) as e:
        # OSError: network/URLError/HTTPError; HTTPException: e.g. IncompleteRead; ValueError: a malformed URL
        raise FetchError("%s: download failed: %s" % (url, str(e) or type(e).__name__))
    if total != entry["size"] or h.hexdigest() != entry["sha256"]:
        raise FetchError("%s: wrong size or SHA-256 (got %d bytes, %s; expected %d bytes, %s) - %s"
                         % (url, total, h.hexdigest(), entry["size"], entry["sha256"], MISMATCH_HINT))
    return chunks


def obtain(entry, target, from_dirs, url_base, quiet):
    """Puts the verified archive at target: kept if already there, else copied from a --from directory (offline)
    or downloaded."""
    if _matches(target, entry):
        _say(quiet, "%s: present, SHA-256 ok" % entry["name"])
        return
    if from_dirs:
        src = _find_local(entry, from_dirs)
        if src is None:
            raise FetchError("%s: not found with the expected SHA-256 %s below %s (%s)"
                             % (entry["name"], entry["sha256"], ", ".join(from_dirs), MISMATCH_HINT))
        with open(src, "rb") as f:
            _write_atomic(target, iter(lambda: f.read(CHUNK), b""))
        _say(quiet, "%s: copied from %s" % (entry["name"], src))
    else:
        url = url_base.rstrip("/") + "/" + entry["name"] if url_base else entry["url"]
        _say(quiet, "%s: downloading %s" % (entry["name"], url))
        _write_atomic(target, _download(url, entry))
    if not _matches(target, entry):   # the copy itself is checked as well
        os.remove(target)
        raise FetchError("%s: SHA-256 mismatch after storing" % entry["name"])
    _say(quiet, "%s: SHA-256 ok" % entry["name"])


def extract(entry, archive, dest, quiet):
    """Writes the archive's expected members to their paths below dest (all checked first, then written)."""
    datas = []
    try:
        with zipfile.ZipFile(archive) as z:
            for member, rel, size, sha in entry["extract"]:
                try:
                    info = z.getinfo(member)
                except KeyError:
                    raise FetchError("%s: member %s missing" % (entry["name"], member))
                if info.file_size != size:
                    raise FetchError("%s: member %s has %d bytes, expected %d"
                                     % (entry["name"], member, info.file_size, size))
                with z.open(info) as f:
                    data = f.read(size + 1)
                if len(data) != size or hashlib.sha256(data).hexdigest() != sha:
                    raise FetchError("%s: member %s: wrong SHA-256" % (entry["name"], member))
                datas.append((rel, data))
    except zipfile.BadZipFile as e:
        raise FetchError("%s: not a valid ZIP archive: %s" % (entry["name"], e))
    for rel, data in datas:
        path = os.path.join(dest, *rel.split("/"))
        _write_atomic(path, [data])
        _say(quiet, "  -> %s" % os.path.relpath(path, dest).replace(os.sep, "/"))


def run(argv, archives=None, source_archives=None):
    archives = ARCHIVES if archives is None else archives
    source_archives = SOURCE_ARCHIVES if source_archives is None else source_archives
    dest = DEFAULT_DEST
    sources = False
    from_dirs = []
    url_base = None
    quiet = False
    args = list(argv[1:])
    while args:
        a = args.pop(0)
        if a in ("-h", "--help"):
            print(__doc__)
            return 0
        if a == "--list":
            for e in archives + source_archives:
                print("%s  %s\n    %s" % (e["sha256"], e["name"], e["url"]))
            return 0
        if a == "--sources":
            sources = True
        elif a in ("--quiet", "-q"):
            quiet = True
        elif a in ("--dest", "--from", "--url-base") and args:
            v = args.pop(0)
            if a == "--dest":
                dest = v
            elif a == "--from":
                if not os.path.isdir(v):
                    print("fetch_third_party: --from %s: not a directory" % v, file=sys.stderr)
                    return 2
                from_dirs.append(v)
            else:
                url_base = v
        else:
            print("fetch_third_party: bad argument %r (see --help)" % a, file=sys.stderr)
            return 2
    if from_dirs and url_base:
        print("fetch_third_party: --from and --url-base exclude each other", file=sys.stderr)
        return 2
    dest = os.path.abspath(dest)
    try:
        for e in archives:
            target = os.path.join(dest, "downloads", e["name"])
            obtain(e, target, from_dirs, url_base, quiet)
            extract(e, target, dest, quiet)
        if sources:
            for e in source_archives:
                obtain(e, os.path.join(dest, "freedos-sources", e["name"]), from_dirs, url_base, quiet)
    except (FetchError, OSError) as err:
        print("fetch_third_party: error: %s" % err, file=sys.stderr)
        return 1
    _say(quiet, "done: %s (re-run cmake to use it)" % dest)
    return 0


def main(argv):
    return run(argv)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
