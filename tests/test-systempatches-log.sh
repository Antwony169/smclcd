#!/bin/sh
# Tests for where systempatches.php (bin/ or pfsense/) writes its log and trace:
# into the folder the installer gives it (SYSTEMPATCHES_LOG_DIR), and never
# through a link someone planted at the predictable file name.
#
# Usage: tests/test-systempatches-log.sh     (run as an ordinary user; needs php)
# The helper runs outside pfSense, so it stops at "config.inc" after opening its
# log: that is all these checks need. Links are planted only in this test's own
# scratch directory and point at a scratch file. Nothing else is touched.
# Exit status 0 if every check passes, 1 if any fails, 2 if it cannot run.

# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (c) 2026 Tony Bowers <tony@bowerssystems.net>

#######################################
# Purpose:      Run every check and report.
# Arguments:    $@ - the command line (see the top).
# Outputs:      One ok/FAIL line per check, then the number of failures.
# Returns:      0 if every check passed, 1 if not; exits 2 on a usage error.
# Side effects: Creates and removes a temporary directory (W).
#######################################
main() {
  parse_args "$@"
  set -u
  setup
  echo "== systempatches.php log: $(php -r 'echo PHP_VERSION;')"
  t_given_dir
  t_planted_link
  echo "== $fails failure(s)"
  [ "$fails" = 0 ]
}

#######################################
# Purpose:      Read the command line: --help or a bad option.
# Arguments:    $1 - an option, or nothing.
# Outputs:      The help, or a usage error.
# Returns:      0; exits 0 after the help, 2 on a usage error.
# Side effects: None.
#######################################
parse_args() {
  case "${1:-}" in
    '') ;;
    --help | -h)
      awk 'NR == 1 && /^#!/ { next } !/^#/ { exit } { sub(/^# ?/, ""); print }' "$0"
      exit 0
      ;;
    *)
      echo "test-systempatches-log: unknown argument '$1' (see --help)" >&2
      exit 2
      ;;
  esac
}

#######################################
# Purpose:      Copy the helper into a read-only scratch directory, so the old
#               code would have to use its /tmp fallback.
# Arguments:    None.
# Outputs:      An error if php or the helper is missing, or if run as root.
# Returns:      0; exits 2 if it cannot run.
# Side effects: Creates the work directory (W); sets the exit trap, HELPER, fails.
#######################################
setup() {
  fails=0
  command -v php >/dev/null || {
    echo "test-systempatches-log: ERROR: php not found" >&2
    exit 2
  }
  # Root ignores the read-only directory below, and must not plant links anyway.
  if [ "$(id -u)" -eq 0 ]; then
    echo "test-systempatches-log: ERROR: run as an ordinary user, not root" >&2
    exit 2
  fi
  here=$(cd "$(dirname "$0")/.." && pwd)
  src="$here/bin/systempatches.php"
  [ -f "$src" ] || src="$here/pfsense/systempatches.php"
  [ -f "$src" ] || {
    echo "test-systempatches-log: ERROR: systempatches.php not found" >&2
    exit 2
  }
  W=$(mktemp -d "${TMPDIR:-/tmp}/sptest.XXXXXX") || exit 2
  trap 'chmod -R u+w "$W"; rm -rf "$W"' EXIT
  mkdir "$W/ro" "$W/shared" "$W/logs"
  cp "$src" "$W/ro/systempatches.php"
  chmod 555 "$W/ro"
  HELPER="$W/ro/systempatches.php"
}

pass() { echo "  ok    $1"; }
bad() {
  echo "  FAIL  $1"
  fails=$((fails + 1))
}

#######################################
# Purpose:      Check: given SYSTEMPATCHES_LOG_DIR, the log is a new regular
#               file in that folder.
# Arguments:    None.
# Outputs:      ok/FAIL lines.
# Returns:      0.
# Side effects: Runs the helper (it stops at config.inc); writes W/logs.
#######################################
t_given_dir() {
  SYSTEMPATCHES_LOG_DIR="$W/logs" TMPDIR="$W/shared" \
    php -d date.timezone=UTC "$HELPER" status >"$W/out" 2>&1
  found=$(find "$W/logs" -type f -name 'systempatches-*.log' | wc -l | tr -d ' ')
  if [ "$found" = 1 ]; then
    pass "log written in the folder the installer gives"
  else
    bad "log written in the folder the installer gives ($found files there)"
  fi
}

#######################################
# Purpose:      Check: links planted at the predictable log and trace names
#               (this second and the next two, the helper's own PID) are not
#               followed; the file they point at stays as it was.
# Arguments:    None.
# Outputs:      ok/FAIL lines.
# Returns:      0.
# Side effects: Plants links in W/shared; runs the helper with --trace.
#######################################
t_planted_link() {
  echo "precious content" >"$W/victim"
  # exec keeps the shell's PID for php, so $$ is the PID the helper puts in its name.
  TMPDIR="$W/shared" sh -c '
    for s in 0 1 2; do
      t=$(date -u -v+"${s}"S +%Y%m%d-%H%M%S 2>/dev/null || date -u -d "+$s seconds" +%Y%m%d-%H%M%S)
      ln -s "$1" "$2/systempatches-$t-$$.log"
      ln -s "$1" "$2/systempatches-$t-$$.trace"
    done
    exec php -d date.timezone=UTC "$3" --trace status' sh "$W/victim" "$W/shared" "$HELPER" >"$W/out" 2>&1
  if [ "$(cat "$W/victim")" = "precious content" ]; then
    pass "planted log/trace links are not followed"
  else
    bad "planted log/trace links are not followed (the target was written)"
  fi
}

main "$@"
