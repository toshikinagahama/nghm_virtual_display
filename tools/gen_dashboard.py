#!/usr/bin/env python3
"""shared/dashboard.html is the single source of the dashboard page.

Run after editing it: regenerates the Swift copy embedded in the Mac host.
(The Windows host embeds the HTML at build time through CMake, so it needs no step.)
"""
import pathlib
root = pathlib.Path(__file__).resolve().parent.parent
html = (root / "shared/dashboard.html").read_text(encoding="utf-8").rstrip("\n")
assert '"""#' not in html
out = root / "host-mac/Sources/QVDHost/DashboardHTML.swift"
out.write_text(
    "// GENERATED from shared/dashboard.html by tools/gen_dashboard.py — edit that file, not this one.\n"
    "// Served at http://127.0.0.1:47801/.\n"
    'let dashboardHTML = #"""\n' + html + '\n"""#\n', encoding="utf-8")
print("wrote", out.relative_to(root))
