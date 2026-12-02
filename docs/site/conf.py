"""Sphinx configuration for the operator and maintainer handbook."""

from pathlib import Path

project = "Universal Boot"
author = "X-Gen-Lab"
copyright = "2026, X-Gen-Lab"
release = (Path(__file__).resolve().parents[2] / "VERSION").read_text().strip()
language = "zh_CN"
extensions = ["myst_parser"]
source_suffix = {".md": "markdown"}
root_doc = "index"
exclude_patterns = ["README.md", "locale/**"]
locale_dirs = ["locale"]
gettext_compact = False
gettext_location = False
gettext_auto_build = False
html_theme = "alabaster"
html_title = f"{project} {release}"
html_show_sourcelink = False
html_show_sphinx = False
templates_path = ["templates"]
html_sidebars = {"**": ["about.html", "languages.html", "navigation.html", "searchbox.html"]}
