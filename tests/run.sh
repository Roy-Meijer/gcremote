#!/bin/bash
# Build the Linux version of gcremote (fake cards, fake network) and run the protocol tests against it.
# usage: run.sh <parent dir for a fresh temp run dir>
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
PARENT=${1:?parent dir for the run dir}
PORT=${FTP_PORT:-2121}
SAN=${SAN:-address,undefined}        # SAN=thread,undefined for the data-race run
SSHLIB=$HERE/libgcssh_host.a; [ "$SAN" = address,undefined ] || SSHLIB=$HERE/libgcssh_host_tsan.a
[ -f "$SSHLIB" ] || SAN=$SAN "$HERE/build_ssh_host.sh" || exit 2
# rebuilt when a libsmb2 patch changed
[ -f "$HERE/libsmb2_host.a" ] && [ -z "$(find "$HERE/../tools/patches" -name 'libsmb2-*.patch' -newer "$HERE/libsmb2_host.a")" ] || "$HERE/build_smb_host.sh" || exit 2
rm -f "$HERE/gcremote_host"
export LSAN_OPTIONS=suppressions=$HERE/lsan.supp     # a small leak inside libsmb2 on repeated logins
python3 "$HERE/mk_config_c.py" "$HERE/../package/config-example.ini" "$HERE/config_example_host.c" || exit 2
VERSION_TEXT=$("$HERE/../tools/version.sh" version)        # the same mechanism as the console build: the nearest git tag
gcc -std=gnu11 -g -O1 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-format-truncation \
    -DVERSION="\"$VERSION_TEXT\"" -fsanitize=$SAN -fno-omit-frame-pointer -DHOST_CTRL_PORT=$PORT -DIDLE_KICK_MS=1500 -DSMB_QUIET_MS=4000 \
    -I "$HERE/shim" -I "$HERE/../source" "$HERE/../source/main.c" "$HERE/../source/dolcheck.c" "$HERE/../source/format.c" \
    "$HERE/../source/ssh_port.c" "$HERE/../source/tvscreen.c" "$HERE/../source/logfmt.c" -DGCREMOTE_HOST_BUILD -DWOLFSSL_USER_SETTINGS -DWOLFSSH_USER_SETTINGS \
    -I"$HERE/../lib/wolfssl" -I"$HERE/../lib/wolfssh" -I"$HERE/../lib/libsmb2/include" \
    "$HERE/fakeflippy.c" "$HERE/fakecard.c" "$HERE/fake_dolrun.c" "$HERE/fakegba.c" "$HERE/config_example_host.c" "$SSHLIB" "$HERE/libsmb2_host.a" \
    -Wl,--wrap=smb2_process_ioctl_request_variable -lz -lpthread -o "$HERE/gcremote_host" || { echo "HOST BUILD FAILED"; exit 2; }
RUN=$(mktemp -d "$PARENT/ftprun.XXXXXX") || exit 2
mkdir "$RUN/flippyroot" "$RUN/sda:" "$RUN/sd2:"
python3 -c "import calendar; print(calendar.timegm((2026, 7, 1, 12, 0, 0)))" > "$RUN/ntp_time"
python3 "$HERE/fake_ntp.py" $((PORT + 2)) "$RUN/ntp_time" & NTP=$!
( cd "$RUN" && TZ=UTC GCREMOTE_TEST_NTP=$((PORT + 2)) exec "$HERE/gcremote_host" > "$RUN/server.log" 2>&1 ) &
SRV=$!
for i in $(seq 50); do (exec 3<>/dev/tcp/127.0.0.1/$PORT) 2>/dev/null && break; sleep 0.1; done
FTP_PORT=$PORT python3 "$HERE/test_ftp.py" "$RUN"
RC=$?
FTP_PORT=$PORT python3 "$HERE/test_shell.py" "$RUN" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_ssh.py" "$RUN" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_screen.py" "$RUN" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_sftp.py" "$RUN" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_memcard.py" "$RUN" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_net.py" "$RUN" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_smb.py" "$RUN" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_smb_sessions.py" "$RUN" || RC=1
"$HERE/check_tvscreen.sh" "$PARENT" || RC=1
"$HERE/check_logfmt.sh" || RC=1
"$HERE/check_logstyle.sh" || RC=1
kill $NTP 2>/dev/null
kill -TERM $SRV 2>/dev/null
for i in $(seq 50); do kill -0 $SRV 2>/dev/null || break; sleep 0.1; done
kill -KILL $SRV 2>/dev/null && echo "SERVER DID NOT EXIT ON START BUTTON"
for i in $(seq 50); do (exec 3<>/dev/tcp/127.0.0.1/$PORT) 2>/dev/null || break; sleep 0.1; done
FTP_PORT=$PORT python3 "$HERE/test_web.py" "$HERE/gcremote_host" "$PARENT" "$HERE/../gcremote.dol" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_pcbackup.py" "$HERE/gcremote_host" "$PARENT" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_gba.py" "$HERE/gcremote_host" "$PARENT" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_savechange.py" "$HERE/gcremote_host" "$PARENT" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_gb.py" "$HERE/gcremote_host" "$PARENT" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_logstyle.py" "$HERE/gcremote_host" "$PARENT" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_dvd.py" "$HERE/gcremote_host" "$PARENT" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_hotplug.py" "$HERE/gcremote_host" "$PARENT" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_drop.py" "$HERE/gcremote_host" "$PARENT" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_dolphin.py" "$HERE/gcremote_host" "$PARENT" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_exit_force.py" "$HERE/gcremote_host" "$PARENT" || RC=1
FTP_PORT=$PORT python3 "$HERE/test_config.py" "$HERE/gcremote_host" "$PARENT" "$HERE/../gcremote.dol" || RC=1
echo "--- server log: problems"
grep -n -E "MISUSE|ERROR|runtime error|Sanitizer|SUMMARY|leak|WARNING: Thread|data race|SHIM sockets" "$RUN/server.log" | head -40
echo "--- server log: last lines"
tail -n 6 "$RUN/server.log"
echo "run dir: $RUN"
exit $RC
