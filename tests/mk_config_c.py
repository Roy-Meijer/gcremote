#!/usr/bin/env python3
"""Makes the C file with the default config.ini for the host build, like the Makefile does for the console.
usage: mk_config_c.py <package/config-example.ini> <output .c>"""
import sys
data = open(sys.argv[1], "rb").read() + b"\0"
open(sys.argv[2], "w").write("const char config_example_ini[] = {\n" + ",".join(str(b) for b in data) + "\n};\n")
