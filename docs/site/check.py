"""Check the English catalogs and build fresh Chinese and English HTML."""

import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import sys
import tempfile

import polib

SITE = Path(__file__).resolve().parent
CATALOGS = SITE / "locale/en/LC_MESSAGES"


def sphinx(builder, source, output, *settings):
    subprocess.run([sys.executable, "-m", "sphinx", "-q", "-n", "-W", "-a", "-E",
                    "-b", builder, *settings, str(source), str(output)], check=True)


def compile_translations(templates, destination):
    expected = {p.stem for p in templates.glob("*.pot")}
    actual = {p.stem for p in CATALOGS.glob("*.po")}
    if not expected or expected != actual:
        raise ValueError(f"catalog domains differ: extracted={expected}, translated={actual}")
    destination.mkdir(parents=True)
    for domain in sorted(expected):
        messages = polib.pofile(str(templates / f"{domain}.pot"), check_for_duplicates=True)
        po = polib.pofile(str(CATALOGS / f"{domain}.po"), check_for_duplicates=True)
        page_hash = hashlib.sha256((SITE / f"{domain}.md").read_bytes()).hexdigest()
        if (po.metadata.get("Language") != "en"
                or po.metadata.get("X-UFF-Source-SHA256") != page_hash
                or po.metadata_is_fuzzy
                or {m.msgid for m in messages} != {m.msgid for m in po}):
            raise ValueError(f"{domain}: source hash, language or message set changed")
        for entry in po:
            if entry.obsolete or "fuzzy" in entry.flags or not entry.msgstr.strip():
                raise ValueError(f"{domain}: incomplete translation of {entry.msgid!r}")
            for expression in (r"https?://[^ )]+", r"`[^`]+`"):
                if sorted(re.findall(expression, entry.msgid)) != sorted(re.findall(expression, entry.msgstr)):
                    raise ValueError(f"{domain}: translation changed a link or code literal")
        po.save_as_mofile(str(destination / f"{domain}.mo"))
    return expected


def build(output):
    output = output.resolve()
    if output == SITE or SITE in output.parents:
        raise ValueError("choose an output directory outside docs/site")
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output) as work:
        work = Path(work)
        templates = work / "gettext"
        sphinx("gettext", SITE, templates)
        locales = work / "locale"
        pages = compile_translations(templates, locales / "en/LC_MESSAGES")
        for language, other in (("zh_CN", "en"), ("en", "zh_CN")):
            dest = output / language
            sphinx("html", SITE, dest, "-D", f"language={language}", "-D", f"locale_dirs={locales}",
                   "-d", str(work / f"doctrees-{language}"))
            for page in pages:
                html = (dest / f"{page}.html").read_text()
                if f'href="../{other}/{page}.html"' not in html:
                    raise ValueError(f"{language}/{page}: missing alternate language navigation")
        english = (output / "en/index.html").read_text()
        chinese = (output / "zh_CN/index.html").read_text()
        if "Universal Boot handbook" not in english or "Universal Boot 使用手册" not in chinese:
            raise ValueError("localized index title was not rendered")
    print(f"Verified {len(pages)} bilingual pages in {output}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=SITE.parents[1] / "build/docs")
    args = parser.parse_args()
    try:
        build(args.output)
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")
