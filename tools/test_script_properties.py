"""Random cases for bugs once fixed in the build's scripts: no ROM, no
network, no decompilation.

- GitHub's API refusing a release's files for a moment stopped the website's
  deploy, without saying why (943b01d).
- The list of NitroSystem's headers had absolute MSYS2 paths, which a Windows
  compiler can't open, and ~1,100 objects went on one command line (acb2785).
- MSYS2 copies a folder where a link was asked for, and the next build
  stopped trying to remove it as a link (3635041).
- Text banks with no messages were refused (1fc442c).

Fixed seeds: a failure repeats, and names its case.
"""
from __future__ import annotations

import json
import os
import random
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import build_site
import make_game_wifi_stubs
import nns_inline_symbols
import prepare_game_dataproc
import prepare_game_text_bank_headers


class ScriptProperties(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.temp = Path(temp.name).resolve()

    def test_github_refusing_for_a_moment(self):
        rng = random.Random(0x943B01D)
        for case in range(100):
            refusals, raw = rng.randint(0, 8), rng.random() < 0.5
            answer = json.dumps({"n": rng.randrange(1000)}).encode()
            answers = [subprocess.CompletedProcess([], 1, b"", f"refused {n}".encode()) for n in range(refusals)]
            answers.append(subprocess.CompletedProcess([], 0, answer, b""))
            with self.subTest(case=case, refusals=refusals), \
                    mock.patch.object(build_site.subprocess, "run", side_effect=answers), \
                    mock.patch.object(build_site.time, "sleep") as sleep:
                if refusals < 5:
                    self.assertEqual(build_site.gh_api("x", raw=raw), answer if raw else json.loads(answer))
                    self.assertEqual(sleep.call_count, refusals)
                else:
                    with self.assertRaisesRegex(SystemExit, "refused 4"):   # (what GitHub said last)
                        build_site.gh_api("x", raw=raw)

    def test_header_list_opens_from_wherever_it_is_written(self):
        rng = random.Random(0xACB2785)
        for case in range(40):
            root = self.temp / str(case)
            nns = root / "build" / "NitroSystem"
            (nns / "include" / "nnsys").mkdir(parents=True)
            made = set()
            for n in range(rng.randint(1, 12)):
                folder = rng.choice(("include/nnsys", "include/nnsys/g2d", "libraries/g3d/include"))
                header = nns / folder / f"h{n}.h"
                header.parent.mkdir(parents=True, exist_ok=True)
                header.touch()
                made.add(header)
            out = root.joinpath(*rng.choices(("out", "a", "b c"), k=rng.randint(1, 4)), "all.c")
            with self.subTest(case=case, out=out), mock.patch.object(nns_inline_symbols, "NNS", nns), \
                    mock.patch.object(nns_inline_symbols.sys, "argv", ["nns_inline_symbols.py", str(out)]):
                self.assertEqual(nns_inline_symbols.main(), 0)
                listed = re.findall(r'^#include "(.+)"$', out.read_text(), re.M)
                self.assertFalse([p for p in listed if os.path.isabs(p) or "\\" in p])
                self.assertEqual({(out.parent / p).resolve() for p in listed}, made)

    def test_symbols_of_many_objects_in_short_commands(self):
        rng = random.Random(32768)
        for case in range(30):
            objects = [f"build/3ds/game/src/{'x' * rng.randint(0, 60)}{n}.o" for n in range(rng.randint(0, 1500))]
            defines = {o: f"def_{n}" for n, o in enumerate(objects)}
            uses = {o: f"use_{rng.randrange(50)}" for o in objects}

            def nm(command, **_options):
                self.assertLess(len(" ".join(command)), 32768)
                self.assertGreater(len(command), 1)     # (nm alone would read a.out)
                return subprocess.CompletedProcess(command, 0, "".join(
                    f"\n{o}:\n00000000 T {defines[o]}\n         U {uses[o]}\n" for o in command[1:]))
            with self.subTest(case=case, objects=len(objects)), \
                    mock.patch.object(make_game_wifi_stubs.subprocess, "run", nm):
                self.assertEqual(make_game_wifi_stubs.symbols("nm", objects),
                                 (set(defines.values()), set(uses.values())))

    def test_build_root_made_again_over_whatever_is_there(self):
        rng = random.Random(0x3635041)
        resources, constants, work = (self.temp / n for n in ("resources", "constants", "work"))
        (resources / "res").mkdir(parents=True)
        (constants / "generated").mkdir(parents=True)
        res = work / "buildroot" / "res"
        res.parent.mkdir(parents=True)
        for case in range(60):
            before = rng.choice(("as it was", "nothing", "a copy", "a file", "a broken link"))
            if before != "as it was":
                if res.is_symlink():
                    res.unlink()
                if before == "a copy":
                    shutil.copytree(resources / "res", res)
                elif before == "a file":
                    res.write_text("")
                elif before == "a broken link":
                    res.symlink_to(self.temp / "gone")
            (resources / "res" / f"{case}.naix").write_text(str(case))
            with self.subTest(case=case, before=before):
                prepare_game_dataproc.meson_build_root(constants, resources, work)
                self.assertEqual({p.name for p in res.iterdir()}, {f"{n}.naix" for n in range(case + 1)})
                # (the originals aren't what gets removed)
                self.assertEqual(len(list((resources / "res").iterdir())), case + 1)

    def test_text_bank_of_any_size_down_to_none(self):
        rng = random.Random(0x1FC442C)
        for case in range(100):
            ids = [f"Bank_Text_{n}" for n in rng.sample(range(1000), rng.choice((0, 1, rng.randint(2, 60))))]
            source = self.temp / f"bank_{case}.json"
            source.write_text(json.dumps({"messages": [{"id": i, "en_US": "made up"} for i in ids]}))
            with self.subTest(case=case, messages=len(ids)):
                text = prepare_game_text_bank_headers.render(source)
                defines = re.findall(r"^#define (\w+) (\d+)$", text, re.M)
                self.assertEqual(defines, [(name, str(n)) for n, name in enumerate(ids)]
                                 + [(f"TEXT_BANK_BANK_{case}_ENTRY_COUNT", str(len(ids)))])
                self.assertNotIn("made up", text)


if __name__ == "__main__":
    unittest.main()
