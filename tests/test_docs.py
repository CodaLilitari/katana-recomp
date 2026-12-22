"""The documentation holds together: links lead to files and headings that are there, and no code block is left open.

SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
"""

from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
PAGES = [*sorted(ROOT.glob("*.md")), *sorted((ROOT / "docs").rglob("*.md"))]
OURS = {"https://github.com/CodaLilitari/katana-recomp/blob/main/": ROOT}


def outside_code(text):
    """The lines that are not in a fenced code block, and the number of a fence that never closes, or None."""
    lines, opened = [], None
    for number, line in enumerate(text.splitlines(), 1):
        fence = re.match(r"\s*(```+|~~~+)", line)
        if fence and opened is None:
            opened = number, fence[1]
        elif fence and opened and fence[1].startswith(opened[1]):
            opened = None
        elif opened is None:
            lines.append(line)
    return lines, opened and opened[0]


def headings(text):
    """The names GitHub gives a page's headings."""
    names, times = set(), {}
    for line in outside_code(text)[0]:
        heading = re.match(r"#{1,6}\s+(.+?)\s*#*$", line)
        if heading:
            plain = re.sub(r"[`*]", "", re.sub(r"\[([^\]]*)\]\([^)]*\)", r"\1", heading[1])).lower()
            name = re.sub(r"[^\w\- ]", "", plain).replace(" ", "-")
            times[name] = times.get(name, -1) + 1
            names.add(f"{name}-{times[name]}" if times[name] else name)
    return names


def problems(page):
    lines, left_open = outside_code(page.read_text(encoding="utf-8"))
    if left_open:
        yield f"the code block at line {left_open} is never closed"
    for target in re.findall(r"\]\(([^)\s]+)", "\n".join(lines)):
        site = next((s for s in OURS if target.startswith(s)), None)
        if not site and re.match(r"[a-z][a-z+.-]*:", target):
            continue                                    # somebody else's
        path, _, heading = target[len(site or ""):].partition("#")
        there = (OURS[site] if site else page.parent) / path if path else page
        if not there.exists():
            yield f"{target}: there is no such file"
        elif heading and there.suffix == ".md" and heading not in headings(there.read_text(encoding="utf-8")):
            yield f"{target}: there is no such heading"


class DocumentationTest(unittest.TestCase):
    def test_links_and_code_blocks(self):
        self.assertGreater(len(PAGES), 5)
        wrong = [f"{page.relative_to(ROOT).as_posix()}: {what}" for page in PAGES for what in problems(page)]
        self.assertFalse(wrong, "\n" + "\n".join(wrong))

    def test_what_counts(self):
        text = "# One & `two`\n## A [link](x.md)\n## A link\n```sh\n# not a heading\n```\n"
        self.assertEqual(headings(text), {"one--two", "a-link", "a-link-1"})
        self.assertEqual(outside_code("a\n```\nb\n")[1], 2)


if __name__ == "__main__":
    unittest.main()
