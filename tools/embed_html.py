#!/usr/bin/env python3
"""Embed shared/dashboard.html into a C header (used by the Windows build)."""
import sys, pathlib
src, dst = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
data = src.read_bytes()
rows = [", ".join(str(b) for b in data[i:i + 32]) for i in range(0, len(data), 32)]
dst.write_text("// GENERATED from shared/dashboard.html - do not edit\n#pragma once\n#include <cstddef>\n"
               "static const unsigned char kDashboardHtml[] = {\n" + ",\n".join(rows) + "\n};\n"
               f"static const size_t kDashboardHtmlSize = {len(data)};\n")
