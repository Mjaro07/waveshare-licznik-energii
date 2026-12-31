# Pakuje web/index.html (gzip) do naglowka C++, zeby strona byla czescia firmware'u.
import gzip
import os

Import("env")  # noqa: F821

root = env.subst("$PROJECT_DIR")  # noqa: F821
src = os.path.join(root, "web", "index.html")
dst = os.path.join(root, "src", "index_html_gz.h")

with open(src, "rb") as f:
    data = gzip.compress(f.read(), 9, mtime=0)

rows = [", ".join(str(b) for b in data[i:i + 24]) for i in range(0, len(data), 24)]
out = ("// Plik generowany z web/index.html, nie edytowac\n#pragma once\n#include <stdint.h>\n"
       "static const uint8_t INDEX_HTML_GZ[] = {\n" + ",\n".join(rows) + "};\n")

old = open(dst).read() if os.path.exists(dst) else None
if old != out:
    with open(dst, "w") as f:
        f.write(out)
