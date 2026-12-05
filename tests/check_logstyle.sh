#!/bin/bash
# Static check of the log style: see check_logstyle.py and local/LOG-STYLE.md.
exec python3 -I "$(dirname "$0")/check_logstyle.py"
