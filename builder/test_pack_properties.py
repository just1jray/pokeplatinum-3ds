"""Random and damaged input for the builder's parsers: made-up ROM images
and data packs, never game data.

Bugs these come from:
- The made-up ROM's file name table had wrong child offsets, directory IDs
  and a cut directory reference (c71a096, f1759c3, df24fd9): here every
  shape of folder tree is written and read back.
- --rom-sha1 went into the pack without the check --rom had (2ad58a7,
  905c2c7).
- The Python writer and the C reader on the 3DS have to agree on what a
  valid pack is (3ds_port/pak): the same damaged packs go to both.

Fixed seeds: a failure repeats, and names its case.
"""
import ctypes
import io
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from builder import verify_rom, web
from builder.extract_rom import extract, parse_nitrofs
from builder.pack import DEFAULT_BUILD_ID, HEADER, pack, read_pak, write_pak

PAK_C = Path(__file__).resolve().parents[1] / "3ds_port" / "pak"
SUPPORTED_SHA1 = sorted(verify_rom.SUPPORTED)[0]
NAME_CHARS = "abcdefghijklmnopqrstuvwxyzABCXYZ0123456789_-."


def random_tree(rng):
    """[{name: bytes or a folder's index}], folder 0 the root: every folder
    has one parent, made before it."""
    folders = [{}]
    for n in range(1, rng.randint(1, 8)):
        folders.append({})
        folders[rng.randrange(n)][f"dir{n}"] = n
    for n in range(rng.randint(1, 25)):
        name = f"{n}" + "".join(rng.choice(NAME_CHARS) for _ in range(rng.randint(0, 100)))
        rng.choice(folders)[name] = rng.randbytes(rng.choice((0, 1, 2, 3, 4, 5, rng.randint(6, 300))))
    return [dict(rng.sample(list(folder.items()), len(folder))) for folder in folders]


def make_rom(rng, folders):
    """(an NDS image holding these folders, {file ID: (path, bytes)}). The IDs
    start past some unnamed files, as a ROM's overlays take the first ones."""
    parents, paths = {0: len(folders)}, {0: ""}     # (the root's "parent" is the number of folders)
    for n, folder in enumerate(folders):
        for name, item in folder.items():
            if isinstance(item, int):
                parents[item] = 0xF000 + n
                paths[item] = f"{paths[n]}{name}/"
    table, names = b"", b""
    first = file_id = rng.randint(0, 5)
    files = {}
    for n, folder in enumerate(folders):
        table += struct.pack("<IHH", 8 * len(folders) + len(names), file_id, parents[n])
        for name, item in folder.items():
            raw = name.encode("ascii")
            if isinstance(item, int):
                names += bytes([0x80 | len(raw)]) + raw + struct.pack("<H", 0xF000 + item)
            else:
                names += bytes([len(raw)]) + raw
                files[file_id] = (paths[n] + name, item)
                file_id += 1
        names += b"\0"
    fnt = table + names
    fat_at = 0x200 + len(fnt) + rng.randint(0, 9)
    data_at = fat_at + 8 * file_id
    fat, data = b"\0" * 8 * first, b""
    for _, content in files.values():
        data += b"\xff" * rng.randint(0, 5)
        fat += struct.pack("<II", data_at + len(data), data_at + len(data) + len(content))
        data += content
    rom = bytearray(data_at)
    struct.pack_into("<IIII", rom, 0x40, 0x200, len(fnt), fat_at, len(fat))
    rom[0x200:0x200 + len(fnt)] = fnt
    rom[fat_at:data_at] = fat
    return bytes(rom) + data, files


def random_pak(rng, rom_sha1=SUPPORTED_SHA1):
    ids = rng.sample(range(rng.choice((40, 1 << 32))), rng.randint(0, 12))
    files = {i: rng.randbytes(rng.choice((0, 1, 2, 3, 4, rng.randint(5, 60)))) for i in ids}
    out = io.BytesIO()
    write_pak(out, list(files.items()), build_id=DEFAULT_BUILD_ID, rom_sha1=rom_sha1)
    return out.getvalue(), files


def damage(rng, data, spans):
    """data with a few changes: bytes and 32-bit numbers in the given spans,
    or cut short, or longer."""
    data = bytearray(data)
    for _ in range(rng.randint(1, 3)):
        start, end = rng.choice([s for s in spans if s[1] - s[0] >= 4])
        kind = rng.randrange(5)
        if kind == 0:
            at = rng.randrange(start, end)
            if at < len(data):
                data[at] ^= 1 << rng.randrange(8)
        elif kind in (1, 2):
            at = rng.randrange(start, end - 3) & ~3
            if at + 4 <= len(data):
                old = struct.unpack_from("<I", data, at)[0]
                new = rng.choice((0, 1, 0x7FFFFFFF, 0xFFFFFFFF, len(data), old + rng.randint(-9, 9)))
                struct.pack_into("<I", data, at, new & 0xFFFFFFFF)
        elif kind == 3:
            del data[rng.randrange(len(data) + 1):]
        else:
            data += rng.choice((b"\0", b"\0" * 4, rng.randbytes(rng.randint(1, 8))))
    return bytes(data)


class NitroFSProperties(unittest.TestCase):
    def test_any_tree_is_read_back_and_packed_the_same_way_twice(self):
        rng = random.Random(0xF000)
        for case in range(60):
            rom, files = make_rom(rng, random_tree(rng))
            with self.subTest(case=case), tempfile.TemporaryDirectory() as tmp:
                tmp = Path(tmp)
                (tmp / "made-up.nds").write_bytes(rom)
                entries = extract(tmp / "made-up.nds", tmp / "data", verify=False)
                self.assertEqual({e["id"]: e["path"] for e in entries}, {i: p for i, (p, _) in files.items()})
                for path, content in files.values():
                    self.assertEqual((tmp / "data" / path).read_bytes(), content, path)
                pack(tmp / "data", tmp / "out.pak", build_id=DEFAULT_BUILD_ID)
                decoded = read_pak(tmp / "out.pak")
                self.assertEqual(decoded["files"], {i: content for i, (_, content) in files.items()})
                # The website's way, in memory: the same bytes.
                in_memory = io.BytesIO()
                manifest = web.build_data(rom, in_memory, rom_sha1=decoded["rom_sha1"])
                self.assertEqual(in_memory.getvalue(), (tmp / "out.pak").read_bytes())
                self.assertEqual(manifest, (tmp / "data" / "manifest.json").read_text(encoding="utf-8"))

    def test_fuzz_a_damaged_rom_is_refused_or_read_within_its_bounds(self):
        rng = random.Random(0x40)
        refused = read = 0
        for case in range(4000):
            if case % 40 == 0:
                rom, _ = make_rom(rng, random_tree(rng))
                fnt, fnt_size, fat, fat_size = struct.unpack_from("<IIII", rom, 0x40)
            broken = damage(rng, rom, [(0x40, 0x50), (fnt, fnt + fnt_size), (fat, fat + fat_size)])
            with self.subTest(case=case):
                try:                            # (anything but a ValueError fails the test)
                    entries = parse_nitrofs(broken)
                except ValueError:
                    refused += 1
                    continue
                read += 1
                self.assertEqual(len({e["id"] for e in entries}), len(entries))
                for e in entries:
                    self.assertGreaterEqual(e["size"], 0)
                    self.assertLessEqual(e["offset"] + e["size"], len(broken))
                    self.assertFalse({"", ".", ".."} & set(e["path"].split("/")), e["path"])
                    self.assertNotRegex(e["path"], r"[\\:]")
        self.assertGreater(refused, 500)
        self.assertGreater(read, 500)


class PakProperties(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.temp = Path(temp.name)
        self.path = self.temp / "test.pak"

    def read(self, data):
        self.path.write_bytes(data)
        return read_pak(self.path)

    def test_only_a_supported_roms_hash_is_packed(self):
        rng = random.Random(0x2AD58A7)
        root = self.temp / "data"
        root.mkdir()
        for case in range(120):
            good = rng.choice(sorted(verify_rom.SUPPORTED))
            digits = list(good)
            digits[rng.randrange(40)] = rng.choice("0123456789abcdef")
            sha1 = "".join(rng.choice((c, c.upper())) for c in digits)
            in_manifest = rng.random() < 0.5
            (root / "manifest.json").write_text(
                '{"files": []%s}' % (f', "rom_sha1": "{sha1}"' if in_manifest else ""))
            self.path.unlink(missing_ok=True)
            with self.subTest(case=case, sha1=sha1, in_manifest=in_manifest):
                def run():
                    pack(root, self.path, build_id="test", rom_sha1=None if in_manifest else sha1,
                         supported=verify_rom.SUPPORTED)
                if sha1.lower() in verify_rom.SUPPORTED:
                    run()
                    self.assertEqual(read_pak(self.path)["rom_sha1"], sha1.lower())
                else:
                    with self.assertRaisesRegex(ValueError, "Unsupported ROM"):
                        run()
                    self.assertFalse(self.path.exists())

    def test_fuzz_a_pack_is_refused_or_exactly_what_the_writer_makes(self):
        rng = random.Random(0x504C4154)
        refused = 0
        for case in range(2500):
            data, files = random_pak(rng)
            self.assertEqual(self.read(data)["files"], files)
            broken = damage(rng, data, [(0, HEADER.size), (HEADER.size, max(HEADER.size + 4, len(data)))])
            with self.subTest(case=case):
                try:
                    got = self.read(broken)
                except ValueError:
                    refused += 1
                    continue
                again = io.BytesIO()
                write_pak(again, list(got["files"].items()), build_id=got["build_id"], rom_sha1=got["rom_sha1"])
                self.assertEqual(again.getvalue(), broken)
        self.assertGreater(refused, 1000)


@unittest.skipUnless(shutil.which("cc") and sys.platform != "win32", "needs a C compiler")
class CReaderProperties(unittest.TestCase):
    """The 3DS's reader (3ds_port/pak/src/pak.c), built for this computer."""

    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.path = Path(temp.name) / "test.pak"
        library = Path(temp.name) / "libpak.so"
        subprocess.run(["cc", "-std=c99", "-O1", "-shared", "-fPIC", "-I", str(PAK_C / "include"),
                        str(PAK_C / "src" / "pak.c"), "-o", str(library)], check=True)
        cls.lib = ctypes.CDLL(str(library))
        u32, handle = ctypes.c_uint32, ctypes.c_void_p
        cls.lib.pak_open.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.POINTER(handle)]
        cls.lib.pak_find.argtypes = [handle, u32, ctypes.POINTER(u32)]
        cls.lib.pak_read.argtypes = [handle, u32, u32, ctypes.c_void_p, ctypes.c_size_t]
        cls.lib.pak_close.argtypes = [handle]
        cls.lib.pak_close.restype = None

    def open(self, data):
        """The open pack, or None if it's refused."""
        self.path.write_bytes(data)
        pak = ctypes.c_void_p()
        result = self.lib.pak_open(str(self.path).encode(), DEFAULT_BUILD_ID.encode(), ctypes.byref(pak))
        self.assertEqual(result == 0, bool(pak.value))
        return pak if result == 0 else None

    def read_at(self, pak, file_id, offset, length):
        buffer = ctypes.create_string_buffer(length + 1)
        self.assertEqual(self.lib.pak_read(pak, file_id, offset, buffer, length), 0)
        return buffer.raw[:length]

    def test_fuzz_both_readers_give_the_same_answer(self):
        rng = random.Random(0xC99)
        accepted = 0
        for case in range(2500):
            data, _ = random_pak(rng)
            if case % 5:
                # (the build ID and the hash left alone: only the C reader
                # knows which ones the game takes)
                data = damage(rng, data, [(0, 12), (HEADER.size - 4, max(HEADER.size, len(data)))])
            with self.subTest(case=case):
                pak = self.open(data)
                try:
                    expected = read_pak(self.path)["files"]
                except ValueError:
                    expected = None
                try:
                    self.assertEqual(pak is not None, expected is not None)
                    for file_id, content in (expected or {}).items():
                        size = ctypes.c_uint32()
                        self.assertEqual(self.lib.pak_find(pak, file_id, ctypes.byref(size)), 0)
                        self.assertEqual(self.read_at(pak, file_id, 0, size.value), content)
                finally:
                    self.lib.pak_close(pak)
                accepted += expected is not None
        self.assertTrue(500 <= accepted < 2000, accepted)

    def test_any_read_gives_the_files_bytes_past_the_cache(self):
        # (more than the reader's 4 MB of blocks, so that some are let go;
        # reads longer than its 256 KB buffer too)
        rng = random.Random(8192)
        files = {i * 7: rng.randbytes((9, 5000, 8192, 70_001, 900_000)[i % 5]) for i in range(35)}
        self.assertGreater(sum(map(len, files.values())), 5 << 20)
        out = io.BytesIO()
        write_pak(out, list(files.items()), build_id=DEFAULT_BUILD_ID, rom_sha1=SUPPORTED_SHA1)
        pak = self.open(out.getvalue())
        self.assertIsNotNone(pak)
        try:
            for case in range(1500):
                file_id = rng.choice(list(files))
                size = len(files[file_id])
                offset = rng.randint(0, size)
                length = min(size - offset, rng.choice((0, 1, 200, 8192, 20_000, 600_000)))
                with self.subTest(case=case, file_id=file_id, offset=offset, length=length):
                    self.assertTrue(self.read_at(pak, file_id, offset, length)
                                    == files[file_id][offset:offset + length], "other bytes")
                    self.assertNotEqual(self.lib.pak_read(pak, file_id, offset, ctypes.create_string_buffer(8),
                                                          size - offset + 1), 0)
        finally:
            self.lib.pak_close(pak)


if __name__ == "__main__":
    unittest.main()
