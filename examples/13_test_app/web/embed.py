"""Compress the web page into a C header: embed.py index.html web_page.h"""
import gzip
import sys

data = gzip.compress(open(sys.argv[1], "rb").read(), 9, mtime=0)
rows = [", ".join(map(str, data[i:i + 20])) for i in range(0, len(data), 20)]
open(sys.argv[2], "w").write("static const unsigned char web_page[] = {\n" + ",\n".join(rows) + "};\n")
