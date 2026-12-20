#!/bin/sh
# Tests for smclcd-flash.sh (bin/ or tools/) as a production script: with no flag it
# applies (and backs up before it erases), --dry-run changes nothing, --execute
# is still accepted, and --help shows none of the troubleshooting options.
#
# Usage: tests/test-smclcd-flash.sh [shell]     (default: sh)
# The script's functions are loaded without its last line (main "$@"); its
# paths point into a scratch directory, smclcd-dfu is a stand-in that records
# every call and plays a panel with development firmware, and the root check is
# skipped. Nothing on the machine is touched and no panel is needed.
# Exit status 0 if every check passes, 1 if any fails, 2 if it cannot run.

# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (c) 2026 Tony Bowers <tony@bowerssystems.net>

#######################################
# Purpose:      Run every check under the given shell and report.
# Arguments:    $@ - the command line (see the top).
# Outputs:      One ok/FAIL line per check, then the number of failures.
# Returns:      0 if every check passed, 1 if not; exits 2 on a usage error.
# Side effects: Creates and removes a temporary directory (W).
#######################################
main() {
  parse_args "$@"
  set -u
  setup
  echo "== smclcd-flash under: $SH ($(command -v "$SH"))"
  t_apply
  t_dry_run
  t_execute_accepted
  t_help
  echo "== $fails failure(s)"
  [ "$fails" = 0 ]
}

#######################################
# Purpose:      Read the command line: --help, a bad option, or the shell to test.
# Arguments:    $1 - the shell (default: sh), or an option.
# Outputs:      The help, or a usage error.
# Returns:      0; exits 0 after the help, 2 on a usage error.
# Side effects: Sets SH.
#######################################
parse_args() {
  case "${1:-}" in
    --help | -h)
      awk 'NR == 1 && /^#!/ { next } !/^#/ { exit } { sub(/^# ?/, ""); print }' "$0"
      exit 0
      ;;
    -*)
      echo "test-smclcd-flash: unknown option '$1' (see --help)" >&2
      exit 2
      ;;
  esac
  SH=${1:-sh}
}

#######################################
# Purpose:      The script's functions without its main call, the stand-in
#               smclcd-dfu and an image in a scratch directory.
# Arguments:    None.
# Outputs:      An error if the script is missing or changed shape.
# Returns:      0; exits 2 if it cannot run.
# Side effects: Creates the work directory (W); sets the exit trap, SCRIPT, fails.
#######################################
setup() {
  HERE=$(cd "$(dirname "$0")/.." && pwd)
  # bin/ in the development repository, tools/ in the public one.
  SCRIPT="$HERE/bin/smclcd-flash.sh"
  [ -f "$SCRIPT" ] || SCRIPT="$HERE/tools/smclcd-flash.sh"
  [ -f "$SCRIPT" ] || {
    echo "test-smclcd-flash: ERROR: $SCRIPT not found" >&2
    exit 2
  }
  # The tests load everything but the last line, so it must be the main call.
  if [ "$(tail -n 1 "$SCRIPT")" != 'main "$@"' ]; then
    echo "test-smclcd-flash: ERROR: the last line of $SCRIPT is not: main \"\$@\"" >&2
    exit 2
  fi
  test_dir=$(mktemp -d "${TMPDIR:-/tmp}/flashtest.XXXXXX") || exit 2
  trap 'rm -rf "$test_dir"' EXIT
  W=$test_dir
  sed '$d' "$SCRIPT" >"$W/flash-lib.sh"
  printf ':0400000001020304F2\n:00000001FF\n' >"$W/image.hex"
  write_fake_dfu
  fails=0
}

#######################################
# Purpose:      Write the stand-in smclcd-dfu: records each call in W/calls,
#               plays a development panel (W/mode: app or bootloader).
# Arguments:    None.
# Outputs:      None.
# Returns:      0.
# Side effects: Writes W/fake-dfu.
#######################################
write_fake_dfu() {
  {
    echo '#!/bin/sh'
    echo "W='$W'"
    cat <<'FAKE'
[ "$1" = --version ] && { echo "smclcd-dfu 1.3.0"; exit 0; }
[ "$1" = --log ] && shift 2
echo "$*" >>"$W/calls"
mode=$(cat "$W/mode" 2>/dev/null || echo app)
case "$1" in
  status)
    echo "mode=$mode"
    [ "$mode" = app ] && printf 'release=2.00\nserial=2.0.0-dev\n'
    [ "$mode" = bootloader ] && printf 'BSB=0xff\nSBV=0xff\nSSB=0xff\nEB=0xff\nHSB=0xff\n'
    ;;
  check) printf 'used=4\nrelease=2.00\n' ;;
  boot) echo bootloader >"$W/mode" ;;
  read) head -c 16384 /dev/zero >"$2" ;;
  get) echo "$2=0xff" ;;
  start) echo app >"$W/mode" ;;
esac
exit 0
FAKE
  } >"$W/fake-dfu"
  chmod 755 "$W/fake-dfu"
}

#######################################
# Purpose:      Record a passed or failed check.
# Arguments:    $1 - what was checked (and, for bad, what was seen).
# Outputs:      An ok or FAIL line.
# Returns:      0.
# Side effects: bad counts a failure.
#######################################
pass() { echo "  ok    $1"; }
bad() {
  echo "  FAIL  $1"
  fails=$((fails + 1))
}

#######################################
# Purpose:      Run the script's main with the scratch paths and stand-ins.
# Arguments:    $@ - the script's arguments.
# Outputs:      None (stdout, stderr and status go to W/run.*).
# Returns:      0.
# Side effects: Runs the script's functions; resets W/calls, W/mode, W/backups.
#######################################
run_flash() {
  rm -rf "$W/calls" "$W/mode" "$W/backups"
  {
    echo ". '$W/flash-lib.sh'"
    echo "set_paths() { DFU='$W/fake-dfu'; DEFAULT_IMAGE='$W/image.hex'; BACKUP_DIR='$W/backups';"
    echo "  FACTORY='$W/backups/factory-flash.bin'; RC='$W/no-rc'; LCDPROC_WAS_RUNNING=0; }"
    echo "require_root() { :; }"
    echo "pgrep() { return 1; }"
    echo "sleep() { :; }"
    echo 'main "$@"'
  } >"$W/case.sh"
  (
    export RUN_ENV=development
    cd "$W" && "$SH" "$W/case.sh" --log-dir "$W/logs" "$@" >"$W/run.out" 2>"$W/run.err"
    echo $? >"$W/run.rc"
  )
}

#######################################
# Purpose:      The order of the changing calls the script made.
# Arguments:    None.
# Outputs:      The commands (boot, read, erase, write, set, verify, start) in
#               order, space-separated.
# Returns:      0.
# Side effects: None.
#######################################
steps() {
  awk '$1 ~ /^(boot|read|erase|write|set|verify|start)$/ { printf "%s ", $1 }' "$W/calls" 2>/dev/null
}

#######################################
# Test: no flag (RUN_ENV development): applies; backs up before erasing.
# Arguments: None. Outputs: ok/FAIL lines. Returns: 0. Side effects: runs the script.
#######################################
t_apply() {
  run_flash flash
  if [ "$(cat "$W/run.rc")" = 0 ] && grep -q "mode: EXECUTE (production script" "$W/run.err"; then
    pass "no flag: applies (production script)"
  else
    bad "no flag: applies (rc $(cat "$W/run.rc"); $(tail -3 "$W/run.err"))"
  fi
  if [ "$(steps)" = "boot read erase write set set set verify start " ] && ls "$W"/backups/flash-*.bin >/dev/null 2>&1; then
    pass "backup read before the erase; write verified; firmware started"
  else
    bad "order of the steps ($(steps))"
  fi
}

#######################################
# Test: --dry-run shows the steps and makes no change.
# Arguments: None. Outputs: ok/FAIL lines. Returns: 0. Side effects: runs the script.
#######################################
t_dry_run() {
  run_flash --dry-run flash
  if [ "$(cat "$W/run.rc")" = 0 ] && grep -q "mode: DRY RUN (--dry-run given)" "$W/run.err" \
    && [ -z "$(steps)" ] && [ ! -d "$W/backups" ]; then
    pass "--dry-run changes nothing"
  else
    bad "--dry-run changes nothing (rc $(cat "$W/run.rc"); steps: $(steps))"
  fi
}

#######################################
# Test: --execute is still accepted and applies.
# Arguments: None. Outputs: ok/FAIL lines. Returns: 0. Side effects: runs the script.
#######################################
t_execute_accepted() {
  run_flash --execute flash
  if [ "$(cat "$W/run.rc")" = 0 ] && grep -q "mode: EXECUTE (--execute given)" "$W/run.err"; then
    pass "--execute accepted"
  else
    bad "--execute accepted (rc $(cat "$W/run.rc"); $(tail -2 "$W/run.err"))"
  fi
}

#######################################
# Test: --help shows usage and --dry-run, none of the troubleshooting options.
# Arguments: None. Outputs: ok/FAIL lines. Returns: 0. Side effects: runs the script.
#######################################
t_help() {
  "$SH" "$SCRIPT" --help >"$W/help.out" 2>&1
  if grep -q -- '--dry-run' "$W/help.out" && ! grep -qE -- '--(debug|trace|execute|log-dir)' "$W/help.out" \
    && ! grep -q 'SPDX' "$W/help.out"; then
    pass "--help: only --dry-run, no licence lines"
  else
    bad "--help ($(grep -E -- '--[a-z]' "$W/help.out" | tr '\n' ' '))"
  fi
}

main "$@"
