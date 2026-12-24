"""The patch series (patches/) checked without fetching the decompilation.

Bugs these come from:
- Two branches each added a patch 0135 (#217, #218). In name order one went
  before the patches it was made on top of, 0141 no longer applied and every
  build stopped at bootstrap (#220).
- Hunk headers with line counts that didn't match their lines (2d35288,
  2bee191), which git refuses as a corrupt patch.

SparseTree applies a series knowing only what the patches themselves say of
the files: a line no patch has shown yet can be anything, one already seen
must be what the next patch expects there. The made-up series compare its
answer with git's. Random cases use fixed seeds: a failure repeats.
"""
from __future__ import annotations

import contextlib
import difflib
import io
import random
import re
import shutil
import subprocess
import tempfile
import unittest
import unittest.mock
from pathlib import Path

import bootstrap

ROOT = Path(__file__).resolve().parents[1]
SERIES = ["pokeplatinum", *bootstrap.SUBPROJECTS]
HUNK = re.compile(rb"@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@")
NAME = re.compile(r"(\d{4})-[\w.-]+\.patch")
SEARCH = 400        # how far from its stated line a hunk is looked for


class PatchError(Exception):
    pass


def file_name(line: bytes) -> str | None:
    name = line[4:].split(b"\t")[0].strip().decode()
    return None if name == "/dev/null" else name.split("/", 1)[1]


def parse_patch(data: bytes) -> list[tuple[str | None, str | None, list]]:
    """[(old name, new name, [(new start, [(b" ", b"-" or b"+", text)])])];
    PatchError if a hunk's counts aren't its lines'."""
    lines = data.split(b"\n")
    if lines[-1] == b"":
        lines.pop()
    changes: list = []
    i = 0
    while i < len(lines):
        if lines[i].startswith(b"--- ") and lines[i + 1:i + 2] and lines[i + 1].startswith(b"+++ "):
            changes.append((file_name(lines[i]), file_name(lines[i + 1]), []))
            i += 2
            continue
        m = HUNK.match(lines[i])
        if not m or not changes:
            i += 1
            continue
        header = lines[i].decode(errors="replace")
        old, new = (1 if m[g] is None else int(m[g]) for g in (2, 4))
        body = []
        i += 1
        while old > 0 or new > 0:
            if i >= len(lines) or lines[i] == b"-- ":       # (format-patch's signature)
                raise PatchError(f"{header}: fewer lines than it says")
            op, text = lines[i][:1] or b" ", lines[i][1:]
            i += 1
            if op == b"\\":                                 # "\ No newline at end of file"
                continue
            if op not in (b" ", b"-", b"+"):
                raise PatchError(f"{header}: fewer lines than it says")
            old -= op != b"+"
            new -= op != b"-"
            body.append((op, text))
        if old or new or (i < len(lines) and lines[i] != b"-- " and lines[i][:1] in (b" ", b"-", b"+")
                          and not lines[i].startswith(b"--- ")):
            raise PatchError(f"{header}: its counts aren't its lines'")
        changes[-1][2].append((int(m[3]), body))
    return changes


class SparseTree:
    def __init__(self):
        self.files: dict[str, list[bytes | None]] = {}      # None: a line not seen yet

    def apply(self, data: bytes) -> None:
        for old, new, hunks in parse_patch(data):
            lines = list(self.files.get(old, [])) if old else []
            moved = 0
            for start, body in hunks:
                before = [text for op, text in body if op != b"+"]
                after = [text for op, text in body if op != b"-"]
                at = (start - 1 if after else start) + moved
                if old:
                    lines += [None] * (at + len(before) + SEARCH - len(lines))
                place = self.find(lines, before, at)
                if place is None:
                    raise PatchError(f"{new or old}: the hunk at line {start} doesn't apply")
                moved += place - at
                lines[place:place + len(before)] = after
            if old:
                self.files.pop(old, None)
            if new:
                self.files[new] = lines

    @staticmethod
    def find(lines, before, at):
        def known(place):
            """How many seen lines agree there; -1 if one doesn't."""
            if place < 0 or place + len(before) > len(lines):
                return -1
            there = lines[place:place + len(before)]
            if any(have is not None and have != want for have, want in zip(there, before)):
                return -1
            return sum(have is not None for have in there)
        if known(at) >= 0:
            return at
        # (git looks nearby too; only a place with lines seen before counts)
        return next((p for d in range(1, SEARCH) for p in (at - d, at + d) if known(p) > 0), None)


def series_error(patches: list[bytes]) -> str | None:
    tree = SparseTree()
    for n, data in enumerate(patches):
        try:
            tree.apply(data)
        except PatchError as e:
            return f"patch {n + 1}: {e}"
    return None


def numbering_error(names: list[str]) -> str | None:
    numbers = []
    for name in names:
        m = NAME.fullmatch(name)
        if not m:
            return f"{name}: not NNNN-description.patch"
        numbers.append(int(m[1]))
    for want, (have, name) in enumerate(sorted(zip(numbers, names)), 1):
        if have != want:
            return f"{name}: expected number {want:04}"
    return None


class RealSeries(unittest.TestCase):
    def patches(self, name):
        found = sorted((ROOT / "patches" / name).glob("*.patch"))
        self.assertTrue(found, name)
        return found

    def test_each_number_used_once_with_no_gaps(self):
        for name in SERIES:
            with self.subTest(series=name):
                self.assertIsNone(numbering_error([p.name for p in self.patches(name)]))

    def test_applies_in_name_order(self):
        for name in SERIES:
            with self.subTest(series=name):
                tree = SparseTree()
                for patch in self.patches(name):
                    try:
                        tree.apply(patch.read_bytes())
                    except PatchError as e:
                        self.fail(f"{patch.name}: {e}")

    def test_a_wrong_line_count_is_noticed_in_any_hunk(self):
        rng = random.Random(0x2D35288)
        every = [p for name in SERIES for p in self.patches(name)]
        for case in range(300):
            patch = rng.choice(every)
            data = patch.read_bytes()
            m = rng.choice([m for m in re.finditer(rb"^" + HUNK.pattern, data, re.M) if m[2] and m[4]])
            side = rng.choice((2, 4))
            count = int(m[side])
            wrong = rng.choice([n for n in range(max(0, count - 3), count + 4) if n != count])
            broken = data[:m.start(side)] + str(wrong).encode() + data[m.end(side):]
            with self.subTest(case=case, patch=patch.name, hunk=m[0], count=wrong):
                with self.assertRaises(PatchError):
                    parse_patch(broken)


class Numbering(unittest.TestCase):
    def test_a_number_used_twice_or_left_out_is_noticed(self):
        rng = random.Random(220)
        for case in range(200):
            count = rng.randint(1, 150)
            names = [f"{n:04}-change-{rng.randrange(10**6)}.patch" for n in range(1, count + 1)]
            rng.shuffle(names)
            with self.subTest(case=case):
                self.assertIsNone(numbering_error(names))
                ours, theirs = (rng.randint(1, 5) for _ in range(2))
                merged = names + [f"{count + n:04}-{side}.patch"
                                  for side, added in (("ours", ours), ("theirs", theirs))
                                  for n in range(1, added + 1)]
                self.assertIsNotNone(numbering_error(merged))
                if count > 1:
                    lost = f"{rng.randint(1, count - 1):04}-"
                    gap = [name for name in names if not name.startswith(lost)]
                    self.assertIsNotNone(numbering_error(gap))


@unittest.skipUnless(shutil.which("git"), "needs git")
class MadeUpSeries(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.temp = Path(temp.name)

    @staticmethod
    def make_series(rng, *, resize):
        """A file, some patches each made on top of the last, the result."""
        fresh = iter(range(10**9))
        first = [f"line {next(fresh)}\n" for _ in range(rng.randint(20, 60))]
        now, patches = first, []
        for _ in range(rng.randint(2, 6)):
            then = list(now)
            for _ in range(rng.randint(1, 3)):
                at = rng.randrange(len(then))
                old, new = (rng.randint(0, 3), rng.randint(0, 3)) if resize else (1, 1)
                then[at:at + old] = [f"line {next(fresh)}\n" for _ in range(new)]
            if then != now and then:
                diff = difflib.unified_diff(now, then, "a/src/file.c", "b/src/file.c")
                patches.append("".join(diff).encode())
                now = then
        return "".join(first), patches, "".join(now)

    def bootstrap_applies(self, case, first, patches, rng):
        """The file after bootstrap.apply_patches on these patches (numbered
        in the order given), or None if git refused one."""
        repo, folder = self.temp / f"repo{case}", self.temp / f"patches{case}"
        (repo / "src").mkdir(parents=True)
        folder.mkdir()
        # (its own repository: git apply skips paths outside the one it's in)
        subprocess.run(["git", "init", "--quiet", str(repo)], check=True)
        (repo / "src" / "file.c").write_bytes(first.encode())
        # Written in any order: the names' numbers alone say the series'.
        for n, data in rng.sample(list(enumerate(patches, 1)), len(patches)):
            (folder / f"{n:04}-{rng.choice('abcxyz')}.patch").write_bytes(data)
        real_run = subprocess.run

        def quiet(*args, **options):            # (git's reasons for refusing, not shown)
            return real_run(*args, **{**options, "capture_output": True})
        with contextlib.redirect_stdout(io.StringIO()), \
                unittest.mock.patch.object(bootstrap.subprocess, "run", quiet):
            try:
                bootstrap.apply_patches(repo, folder)
            except SystemExit:
                return None
        return (repo / "src" / "file.c").read_bytes().decode()

    def test_a_series_in_order_applies(self):
        rng = random.Random(135)
        for case in range(25):
            first, patches, last = self.make_series(rng, resize=True)
            with self.subTest(case=case):
                self.assertIsNone(series_error(patches))
                self.assertEqual(self.bootstrap_applies(case, first, patches, rng), last)

    def test_any_other_order_gets_the_answer_git_gives(self):
        # (each line rewritten in place, so where a hunk goes is never in doubt)
        rng = random.Random(141)
        refused = 0
        for case in range(40):
            first, patches, _ = self.make_series(rng, resize=False)
            rng.shuffle(patches)
            with self.subTest(case=case):
                git_refuses = self.bootstrap_applies(case, first, patches, rng) is None
                self.assertEqual(series_error(patches) is not None, git_refuses)
                refused += git_refuses
        self.assertTrue(0 < refused < 40, f"{refused} of 40 refused: the cases show nothing")


if __name__ == "__main__":
    unittest.main()
