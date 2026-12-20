#!/bin/sh
# Unit tests for devd/smclcd-attach (the root helper devd runs when the panel
# is plugged in), under a given shell.
#
# Usage: tests/test-smclcd-attach.sh [shell]     (default: sh)
#   e.g. tests/test-smclcd-attach.sh dash        or, on FreeBSD: sh tests/test-smclcd-attach.sh sh
# The helper (devd/ or pfsense/devd/) is loaded without its last line (main "$@"); chown,
# chmod, id, logger, sleep and usbconfig are stand-ins
# (tests/fixtures/smclcd-attach-stubs.sh) and the device node is a file in a
# scratch directory, so nothing on the machine is touched and no root is needed.
# Exit status 0 if every check passes, 1 if any fails, 2 if it cannot run.

# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (c) 2026 Tony Bowers <tony@bowerssystems.net>

#######################################
# Purpose:      Run every helper test under the given shell and report.
# Arguments:    $@ - the command line (see the top).
# Outputs:      One ok/FAIL line per check, then the number of failures.
# Returns:      0 if every check passed, 1 if not; exits 2 on a usage error.
# Side effects: Creates and removes a temporary directory (W).
#######################################
main() {
  parse_args "$@"
  set -u
  setup
  echo "== smclcd-attach under: $SH ($(command -v "$SH"))"
  t_names_refused
  t_names_accepted
  t_args
  t_user
  t_dry_run
  t_apply
  t_chown_fails
  t_driver_name
  t_detach_once
  t_detach_stuck
  t_detach_fails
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
      echo "test-smclcd-attach: unknown option '$1' (see --help)" >&2
      exit 2
      ;;
  esac
  SH=${1:-sh}
}

#######################################
# Purpose:      The helper's functions without its main call, a scratch
#               directory with a fake device node, and the counters.
# Arguments:    None.
# Outputs:      An error if the helper or the stubs are missing or changed shape.
# Returns:      0; exits 2 if it cannot run.
# Side effects: Creates the work directory (W); sets the exit trap, HELPER,
#               STUBS, fails.
#######################################
setup() {
  HERE=$(cd "$(dirname "$0")/.." && pwd)
  # devd/ in the development repository, pfsense/devd/ in the public one.
  HELPER="$HERE/devd/smclcd-attach"
  [ -f "$HELPER" ] || HELPER="$HERE/pfsense/devd/smclcd-attach"
  STUBS="$HERE/tests/fixtures/smclcd-attach-stubs.sh"
  if [ ! -f "$HELPER" ] || [ ! -f "$STUBS" ]; then
    echo "test-smclcd-attach: ERROR: $HELPER or $STUBS not found" >&2
    exit 2
  fi
  # The tests load everything but the last line, so it must be the main call.
  if [ "$(tail -n 1 "$HELPER")" != 'main "$@"' ]; then
    echo "test-smclcd-attach: ERROR: the last line of $HELPER is not: main \"\$@\"" >&2
    exit 2
  fi
  test_dir=$(mktemp -d "${TMPDIR:-/tmp}/attachtest.XXXXXX") || exit 2
  trap 'rm -rf "$test_dir"' EXIT
  W=$test_dir
  sed '$d' "$HELPER" >"$W/attach-lib.sh"
  mkdir "$W/dev"
  : >"$W/dev/ugen0.2"
  fails=0
}

#######################################
# Purpose:      Record a passed check.
# Arguments:    $1 - what was checked.
# Outputs:      An ok line.
# Returns:      0.
# Side effects: None.
#######################################
pass() { echo "  ok    $1"; }

#######################################
# Purpose:      Record a failed check.
# Arguments:    $1 - what was checked (and what was seen).
# Outputs:      A FAIL line.
# Returns:      0.
# Side effects: Counts a failure.
#######################################
bad() {
  echo "  FAIL  $1"
  fails=$((fails + 1))
}

#######################################
# Purpose:      A test case: loads the helper's functions and the stand-ins,
#               points the log and the device directory into W, then runs BODY.
# Arguments:    $1 - the case's name; $2 - the body (shell code).
# Outputs:      None.
# Returns:      0.
# Side effects: Writes W/NAME.sh.
#######################################
mk_case() {
  {
    echo "W='$W'"
    echo ". '$W/attach-lib.sh'"
    echo ". '$STUBS'"
    echo "SC_LOGFILE='$W/$1.log'"
    echo "DEVDIR='$W/dev'"
    printf '%s\n' "$2"
  } >"$W/$1.sh"
}

#######################################
# Purpose:      Run a test case with fresh call records.
# Arguments:    $1 - the case's name; then its arguments.
# Outputs:      None (the case's stdout, stderr and status go to W/NAME.*).
# Returns:      0.
# Side effects: Runs the case; removes W/calls and W/usb.n first.
#######################################
run_case() {
  rc_name=$1
  shift
  rm -f "$W/calls" "$W/usb.n" "$W/$rc_name.log"
  (
    cd "$W" && "$SH" "$W/$rc_name.sh" "$@" >"$W/$rc_name.out" 2>"$W/$rc_name.err"
    echo $? >"$W/$rc_name.rc"
  )
}

#######################################
# Purpose:      Set how the stand-ins behave for the next case.
# Arguments:    $1 - the drivers show_ifdrv reports, one per call, space-separated
#               ("" for none); then the names of failures to switch on
#               (chown, detach).
# Outputs:      None.
# Returns:      0.
# Side effects: Rewrites W/usb.drivers; creates or removes W/fail.*.
#######################################
fixtures() {
  rm -f "$W/usb.drivers" "$W/fail.chown" "$W/fail.detach"
  for fx_drv in $1; do
    echo "$fx_drv" >>"$W/usb.drivers"
  done
  shift
  for fx_fail; do
    : >"$W/fail.$fx_fail"
  done
}

#######################################
# Purpose:      Small readers of a case's results.
# Arguments:    has: $1 - file, $2 - fixed text. rc_of: $1 - case name.
#               count_calls: $1 - fixed text.
# Outputs:      rc_of: the exit status; count_calls: the number of calls.
# Returns:      has: 0 if the file has the text, 1 if not (or no file).
# Side effects: None.
#######################################
has() { grep -qF -- "$2" "$1" 2>/dev/null; }
rc_of() { cat "$W/$1.rc"; }
# No calls file (nothing was called yet) counts 0: awk prints nothing for a missing file.
count_calls() { cat "$W/calls" 2>/dev/null | awk -v want="$1" 'index($0, want) { n++ } END { print n + 0 }'; }

#######################################
# Purpose:      Wait for the helper's background detach loop to finish, so it
#               does not write into the next case's records.
# Arguments:    $1 - the case's name.
# Outputs:      None.
# Returns:      0 when it finished, 1 after 20 s.
# Side effects: Sleeps.
#######################################
wait_detach() {
  wd_i=0
  while [ $wd_i -lt 20 ]; do
    has "$W/$1.log" "no kernel driver attached after" && return 0
    has "$W/$1.log" "is still attached" && return 0
    sleep 1
    wd_i=$((wd_i + 1))
  done
  return 1
}

#######################################
# Purpose:      Helper test: device names other than ugenB.D are refused before
#               any change (they are used in paths and commands as root).
# Arguments:    None.
# Outputs:      ok/FAIL lines.
# Returns:      0.
# Side effects: Writes test cases and their output under W; counts failures.
#######################################
t_names_refused() {
  mk_case names 'main "$@"'
  fixtures ""
  nl='
'
  for tn_dev in ../etc/passwd ugen0.2/../../etc/passwd ugen0.2x xugen0.2 ugen.2 ugen0. ugen0 \
    "ugen0.2 " "ugen0.2;id" "ugen0.2\$(id)" "ugen0.2${nl}x" "${nl}ugen0.2"; do
    tn_show=$(printf '%s' "$tn_dev" | tr '\n' '|')
    run_case names "$tn_dev"
    if [ "$(rc_of names)" = 1 ] && has "$W/names.err" "unexpected device name" && [ "$(count_calls chown)" = 0 ]; then
      pass "device name refused: '$tn_show'"
    else
      bad "device name refused: '$tn_show' (rc $(rc_of names); $(cat "$W/names.err"))"
    fi
  done
}

#######################################
# Purpose:      Helper test: well-formed names pass the pattern (a missing node
#               is then its own error).
# Arguments:    None.
# Outputs:      ok/FAIL lines.
# Returns:      0.
# Side effects: Writes test cases and their output under W; counts failures.
#######################################
t_names_accepted() {
  mk_case accepted 'main "$@"'
  fixtures ""
  run_case accepted --dry-run ugen0.2
  if [ "$(rc_of accepted)" = 0 ] && ! has "$W/accepted.err" "ERROR"; then
    pass "ugen0.2 accepted"
  else
    bad "ugen0.2 accepted (rc $(rc_of accepted); $(cat "$W/accepted.err"))"
  fi
  run_case accepted --dry-run ugen12.34
  if [ "$(rc_of accepted)" = 1 ] && has "$W/accepted.err" "$W/dev/ugen12.34 does not exist (panel unplugged again?)"; then
    pass "ugen12.34 passes the pattern; a missing node: exit 1"
  else
    bad "ugen12.34 / missing node (rc $(rc_of accepted); $(cat "$W/accepted.err"))"
  fi
}

#######################################
# Purpose:      Helper test: usage errors exit 2 (no device, too many
#               arguments, an unknown option).
# Arguments:    None.
# Outputs:      ok/FAIL lines.
# Returns:      0.
# Side effects: Writes test cases and their output under W; counts failures.
#######################################
t_args() {
  mk_case args 'main "$@"'
  fixtures ""
  run_case args
  if [ "$(rc_of args)" = 2 ] && has "$W/args.err" "missing the device name ugenB.D"; then
    pass "no device name: exit 2"
  else
    bad "no device name: exit 2 (rc $(rc_of args); $(cat "$W/args.err"))"
  fi
  run_case args ugen0.2 nobody extra
  if [ "$(rc_of args)" = 2 ] && has "$W/args.err" "too many arguments: 'extra'"; then
    pass "too many arguments: exit 2"
  else
    bad "too many arguments: exit 2 (rc $(rc_of args); $(cat "$W/args.err"))"
  fi
  run_case args --bogus ugen0.2
  if [ "$(rc_of args)" = 2 ] && has "$W/args.err" "unknown option '--bogus'" && [ "$(count_calls chown)" = 0 ]; then
    pass "unknown option: exit 2, nothing changed"
  else
    bad "unknown option: exit 2 (rc $(rc_of args); $(cat "$W/args.err"))"
  fi
}

#######################################
# Purpose:      Helper test: an unknown LCDd user is refused before any change.
# Arguments:    None.
# Outputs:      ok/FAIL lines.
# Returns:      0.
# Side effects: Writes test cases and their output under W; counts failures.
#######################################
t_user() {
  mk_case user 'main "$@"'
  fixtures ""
  run_case user ugen0.2 nosuchuser
  if [ "$(rc_of user)" = 1 ] && has "$W/user.err" "no such user 'nosuchuser'" && [ "$(count_calls chown)" = 0 ]; then
    pass "unknown user: exit 1, nothing changed"
  else
    bad "unknown user (rc $(rc_of user); $(cat "$W/user.err"))"
  fi
}

#######################################
# Purpose:      Helper test: --dry-run shows the changes and makes none, even
#               with RUN_ENV=production.
# Arguments:    None.
# Outputs:      ok/FAIL lines.
# Returns:      0.
# Side effects: Writes test cases and their output under W; counts failures.
#######################################
# shellcheck disable=SC2030,SC2031 # RUN_ENV is set in a subshell on purpose
t_dry_run() {
  mk_case dry 'main "$@"'
  fixtures "usbhid0"
  (
    export RUN_ENV=production
    run_case dry --dry-run ugen0.2
  )
  if [ "$(rc_of dry)" = 0 ] && has "$W/dry.err" "mode: DRY RUN (--dry-run given)" \
    && has "$W/dry.err" "would change: $W/dev/ugen0.2 to owner nobody, mode 0600" \
    && has "$W/dry.err" "would run: usbconfig -d ugen0.2 -i 0 detach_kernel_driver (driver usbhid0)"; then
    pass "--dry-run shows the changes"
  else
    bad "--dry-run shows the changes (rc $(rc_of dry); $(cat "$W/dry.err"))"
  fi
  if [ "$(count_calls chown)" = 0 ] && [ "$(count_calls chmod)" = 0 ] && [ "$(count_calls detach_kernel_driver)" = 0 ]; then
    pass "--dry-run changes nothing"
  else
    bad "--dry-run changes nothing ($(cat "$W/calls"))"
  fi
}

#######################################
# Purpose:      Helper test: with no flag (production script; RUN_ENV says
#               development) it gives the node to the user, mode 0600.
# Arguments:    None.
# Outputs:      ok/FAIL lines.
# Returns:      0.
# Side effects: Writes test cases and their output under W; counts failures.
#######################################
# shellcheck disable=SC2030,SC2031 # RUN_ENV is set in a subshell on purpose
t_apply() {
  mk_case apply 'main "$@"'
  fixtures ""
  (
    export RUN_ENV=development
    run_case apply ugen0.2
  )
  wait_detach apply || bad "background detach loop did not finish"
  if [ "$(rc_of apply)" = 0 ] && has "$W/apply.err" "mode: EXECUTE (production script" \
    && has "$W/calls" "chown nobody $W/dev/ugen0.2" && has "$W/calls" "chmod 0600 $W/dev/ugen0.2"; then
    pass "no flag: applies (chown nobody, chmod 0600)"
  else
    bad "no flag: applies (rc $(rc_of apply); $(cat "$W/apply.err"); $(cat "$W/calls"))"
  fi
  if has "$W/calls" "logger -t smclcd -p daemon.notice -- $W/dev/ugen0.2: read/write access for nobody"; then
    pass "success reported to syslog"
  else
    bad "success reported to syslog ($(cat "$W/calls"))"
  fi
}

#######################################
# Purpose:      Helper test: a failed chown is an error with the reason (exit 1),
#               on the console and in syslog.
# Arguments:    None.
# Outputs:      ok/FAIL lines.
# Returns:      0.
# Side effects: Writes test cases and their output under W; counts failures.
#######################################
t_chown_fails() {
  mk_case chown 'main "$@"'
  fixtures "" chown
  run_case chown ugen0.2
  wait_detach chown || bad "background detach loop did not finish"
  if [ "$(rc_of chown)" = 1 ] \
    && has "$W/chown.err" "could not give nobody access (chown: $W/dev/ugen0.2: Operation not permitted)" \
    && has "$W/calls" "logger -t smclcd -p daemon.err -- ERROR: $W/dev/ugen0.2: could not give nobody access"; then
    pass "chown failure: exit 1, reason on the console and in syslog"
  else
    bad "chown failure (rc $(rc_of chown); $(cat "$W/chown.err"))"
  fi
}

#######################################
# Purpose:      Helper test: the kernel driver's name is read from usbconfig's
#               interface line; no such line means no driver.
# Arguments:    None.
# Outputs:      ok/FAIL lines.
# Returns:      0.
# Side effects: Writes test cases and their output under W; counts failures.
#######################################
t_driver_name() {
  mk_case drvname 'DEV=ugen0.2; echo "driver=[$(kernel_driver)]"'
  fixtures "usbhid0"
  run_case drvname
  if has "$W/drvname.out" "driver=[usbhid0]"; then
    pass "driver name read from the interface line"
  else
    bad "driver name read ($(cat "$W/drvname.out"))"
  fi
  fixtures ""
  run_case drvname
  if has "$W/drvname.out" "driver=[]"; then
    pass "no interface line: no driver"
  else
    bad "no interface line: no driver ($(cat "$W/drvname.out"))"
  fi
}

#######################################
# Purpose:      Helper test: a driver seen once is detached once, and the loop
#               ends without an error.
# Arguments:    None.
# Outputs:      ok/FAIL lines.
# Returns:      0.
# Side effects: Writes test cases and their output under W; counts failures.
#######################################
t_detach_once() {
  mk_case detach1 'DEV=ugen0.2; sc_init; detach_kernel_driver_soon; exit 0'
  fixtures "usbhid0"
  run_case detach1
  if [ "$(count_calls detach_kernel_driver)" = 1 ] && has "$W/detach1.log" "detached kernel driver usbhid0 so LCDd can use the panel" \
    && ! has "$W/detach1.log" "ERROR"; then
    pass "driver detached once, no error"
  else
    bad "driver detached once ($(cat "$W/calls"); $(cat "$W/detach1.log"))"
  fi
}

#######################################
# Purpose:      Helper test: a driver that keeps coming back is detached on
#               each of the DETACH_TRIES tries, then reported as an error.
# Arguments:    None.
# Outputs:      ok/FAIL lines.
# Returns:      0.
# Side effects: Writes test cases and their output under W; counts failures.
#######################################
t_detach_stuck() {
  mk_case stuck 'DEV=ugen0.2; sc_init; detach_kernel_driver_soon; exit 0'
  fixtures "usbhid0 usbhid0 usbhid0 usbhid0 usbhid0 usbhid0"
  run_case stuck
  if [ "$(count_calls detach_kernel_driver)" = 5 ] \
    && has "$W/stuck.log" "kernel driver usbhid0 is still attached; LCDd will not be able to claim the panel"; then
    pass "driver still attached after 5 tries: error"
  else
    bad "driver still attached ($(count_calls detach_kernel_driver) detaches; $(cat "$W/stuck.log"))"
  fi
}

#######################################
# Purpose:      Helper test: a failed detach is reported with usbconfig's reason.
# Arguments:    None.
# Outputs:      ok/FAIL lines.
# Returns:      0.
# Side effects: Writes test cases and their output under W; counts failures.
#######################################
t_detach_fails() {
  mk_case detachfail 'DEV=ugen0.2; sc_init; detach_kernel_driver_soon; exit 0'
  fixtures "usbhid0" detach
  run_case detachfail
  if has "$W/detachfail.log" "could not detach kernel driver usbhid0: usbconfig: could not detach kernel driver: Device busy" \
    && has "$W/calls" "logger -t smclcd -p daemon.err -- ERROR: ugen0.2: could not detach kernel driver usbhid0"; then
    pass "failed detach reported with the reason (log and syslog)"
  else
    bad "failed detach reported ($(cat "$W/detachfail.log"))"
  fi
}

main "$@"
