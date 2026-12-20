#!/bin/sh
# Install, update or remove the smclcd LCDd driver for the Supermicro USB LCD
# panel on pfSense (CE 2.7.0+ / Plus 23.01+). Run it as root from the unpacked
# bundle:
#
# Usage: sh install.sh [--dry-run] [--uninstall]
#
#   sh install.sh                          install or update
#   sh install.sh --dry-run                show what would change, change nothing
#   sh install.sh --uninstall              remove everything it installed
#   sh install.sh --uninstall --dry-run    show what would be removed
#
# Needs the LCDproc and System Patches packages (System > Package Manager).
#
# Install / update:
#   1. checks pfSense and the two packages; copies the bundle into a new private
#      folder in /tmp and checks every file against SHA256SUMS there, so all
#      later steps use checked files no other user can change
#   2. stops LCDproc if it is running (started again at the end)
#   3. installs the driver to /usr/local/lib/lcdproc/smclcd.so (a different
#      existing one is backed up under /root/smclcd-backup/)
#   4. installs the devd rule and helper, restarts devd, and prepares a panel
#      that is already plugged in (LCDd runs as nobody)
#   5. installs the firmware flash tools, root-only: smclcd-flash in
#      /usr/local/sbin, its smclcd-dfu helper and the panel firmware
#      (/usr/local/share/smclcd/firmware.hex); see smclcd-flash --help
#   6. adds/updates and applies the GUI patch through System Patches (Auto Apply on)
#   7. starts LCDproc again if it was running, and checks that LCDd has the panel open
# Uninstall reverses 3-6 (the GUI patch is reverted and deleted; firmware backups in
# /root/smclcd-firmware-backups are kept) and stops LCDproc if it is set to the
# smclcd driver (it cannot run without the driver).
#
# Every run writes a log in a new folder /tmp/smclcd-install.XXXXXX/ (only root
# can read it); its path is printed at the start and the end.
# Exit status: 0 done, 1 failed, 2 usage error, 130 interrupted.

# Production script: not in --help on purpose. --debug shows the debug lines on the
# console, --trace writes a shell trace next to the log, --log-dir DIR moves the log
# (troubleshooting only); --execute is accepted and changes nothing (applying is the
# default); --check is the older name of --dry-run.
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (c) 2026 Tony Bowers <tony@bowerssystems.net>

PATH=/sbin:/bin:/usr/sbin:/usr/bin:/usr/local/sbin:/usr/local/bin
SC_NAME=smclcd-install
SC_PRODUCTION=1
SC_CMDLINE="$0 $*"

# >>> script-common (canonical: bin/lib/script-common.sh; embedded copies are kept
# identical by tests/check-script-common.sh; edit here, then re-embed)
#
# The runtime contract for this project's scripts: options, log and trace
# files, a progress spinner, dry run, error counts and the summary line.
# POSIX sh (FreeBSD/pfSense /bin/sh, dash) and bash.
#
# Before including: SC_NAME=<script name>; SC_CMDLINE="$0 $*"; SC_CHANGES=0 for a
# script that only reads (no mode line, no dry run); SC_PRODUCTION=1 for a
# production script: it applies its changes unless --dry-run is given (RUN_ENV
# is not consulted).
#   sc_parse_opt "$1"     returns 0 if it took the argument: --debug, --trace,
#                         --dry-run, --execute, --log-dir DIR, --help
#   sc_options_done "$0"  after the option loop: --help prints the script's header
#                         comment and exits 0; a dangling --log-dir is a usage error;
#                         resolves the mode (dry run or execute)
#   sc_usage_error MSG    prints MSG and exits 2
#   sc_init [DIR]         log file DIR/SC_NAME_YYYYmmdd_HHMMSS_PID.log (--log-dir wins;
#                         no DIR: /var/log/SC_NAME as root, else
#                         ${XDG_STATE_HOME:-~/.local/state}/SC_NAME; $SC_LOGFILE if set,
#                         appended); trace file next to it with --trace; mode line; traps
#   say MSG / note MSG    info: stdout / stderr, and the log
#   dbg MSG               the log; stderr too with --debug
#   warn MSG / err MSG    stderr and the log; counted for the summary line
#   sc_run WHAT CMD...    run CMD with a spinner; output to the log (streamed with
#                         --debug); on failure the last lines are shown
#   sc_change WHAT CMD... like sc_run, but a dry run only logs "would run: CMD"
#   sc_dry_run            true (status 0) in a dry run
#   sc_spin_start WHAT / sc_spin_stop   around other long, silent work
#   sc_pause SECONDS WHAT               a long sleep with the spinner
# Optional: SC_CLEANUP=<function> runs on exit; SC_STILL_EVERY (default 30) seconds
# between "still running" lines; SC_RUN_KEEP=<file> makes the next sc_run also copy
# its output there (for callers that need to inspect it).
# Console messages go to fd 3 (stderr), so they still reach the terminal when
# --trace under plain sh redirects fd 2 to the trace file.

SC_DEBUG=${SC_DEBUG:-0}
SC_TRACE=${SC_TRACE:-0}
SC_CHANGES=${SC_CHANGES:-1}
SC_MODE=
SC_DRY_RUN=1
SC_MODE_REASON=
SC_LOG_DIR=
SC_HELP=0
SC_PENDING=
SC_ERRORS=0
SC_WARNINGS=0
SC_ERR_COUNTED=0
SC_LOG=
SC_TRACEFILE=
SC_SPIN_PID=
SC_TTY=0
SC_STILL_EVERY=${SC_STILL_EVERY:-30}
SC_T0=$(date +%s)
exec 3>&2

#######################################
# Purpose:      Take one command-line argument if it is a common option.
# Arguments:    $1 - the argument.
# Outputs:      None.
# Returns:      0 if taken (the caller moves on), 1 if not.
# Side effects: Sets SC_DEBUG, SC_TRACE, SC_MODE, SC_LOG_DIR, SC_HELP or
#               SC_PENDING; a --log-dir value that looks like an option exits 2.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_parse_opt() {
  if [ -n "$SC_PENDING" ]; then
    case "${1:-}" in
      '' | -*) sc_usage_error "--log-dir needs a directory, not '${1:-}'" ;;
    esac
    SC_LOG_DIR=$1
    SC_PENDING=
    return 0
  fi
  case "${1:-}" in
    --debug) SC_DEBUG=1 ;;
    --trace) SC_TRACE=1 ;;
    --dry-run) SC_MODE=dry-run ;;
    --execute) SC_MODE=execute ;;
    --log-dir) SC_PENDING=log-dir ;;
    --log-dir=*) SC_LOG_DIR=${1#--log-dir=} ;;
    --help | -h) SC_HELP=1 ;;
    *) return 1 ;;
  esac
  return 0
}

#######################################
# Purpose:      Finish option handling: help, missing values, the mode.
# Arguments:    $1 - the script's path ($0), whose header comment is the help.
# Outputs:      With --help, the help text on stdout.
# Returns:      0; exits 0 after the help, 2 on a usage error.
# Side effects: Sets SC_DRY_RUN and SC_MODE_REASON.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_options_done() {
  [ -z "$SC_PENDING" ] || sc_usage_error "--log-dir needs a directory"
  if [ "$SC_HELP" = 1 ]; then
    sc_help "$1"
    exit 0
  fi
  sc_resolve_mode
}

#######################################
# Purpose:      Print a script's header comment as its help text.
# Arguments:    $1 - the script's path.
# Outputs:      The comment lines after the shebang, without "# ", on stdout.
# Returns:      0.
# Side effects: None.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_help() {
  awk 'NR == 1 && /^#!/ { next }
       /^# >>> / || !/^#/ { exit }
       { sub(/^# ?/, ""); print }' "$1"
}

#######################################
# Purpose:      Report a usage error and stop.
# Arguments:    $1 - what was wrong.
# Outputs:      The message on stderr.
# Returns:      Does not return (exit 2).
# Side effects: Exits the script.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_usage_error() {
  printf '%s: %s (see --help)\n' "$SC_NAME" "$1" >&3
  exit 2
}

#######################################
# Purpose:      Decide between dry run and execute: an explicit flag wins;
#               otherwise a production script (SC_PRODUCTION=1) or
#               RUN_ENV=production executes and anything else (or unset) is a
#               dry run.
# Arguments:    None.
# Outputs:      None.
# Returns:      0.
# Side effects: Sets SC_DRY_RUN and SC_MODE_REASON.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_resolve_mode() {
  case "$SC_MODE" in
    execute)
      SC_DRY_RUN=0
      SC_MODE_REASON="--execute given"
      ;;
    dry-run)
      SC_DRY_RUN=1
      SC_MODE_REASON="--dry-run given"
      ;;
    *)
      if [ "${SC_PRODUCTION:-0}" = 1 ]; then
        SC_DRY_RUN=0
        SC_MODE_REASON="production script: applies by default; pass --dry-run to preview"
      elif [ "${RUN_ENV:-}" = production ]; then
        SC_DRY_RUN=0
        SC_MODE_REASON="RUN_ENV=production: production default; pass --dry-run to preview"
      else
        SC_DRY_RUN=1
        SC_MODE_REASON="RUN_ENV ${RUN_ENV:-unset}: development default; pass --execute to apply"
      fi
      ;;
  esac
}

#######################################
# Purpose:      Tell whether this run only previews changes.
# Arguments:    None.
# Outputs:      None.
# Returns:      0 in a dry run, 1 when changes are applied.
# Side effects: None.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_dry_run() {
  [ "$SC_DRY_RUN" = 1 ]
}

#######################################
# Purpose:      Append a line to the log file.
# Arguments:    $1 - level; $2 - message.
# Outputs:      None.
# Returns:      0.
# Side effects: Writes the log file (once it exists).
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_log() {
  [ -n "$SC_LOG" ] && printf '%s [%s] %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$1" "$2" >>"$SC_LOG"
  return 0
}

#######################################
# Purpose:      Clear the spinner's line before a message.
# Arguments:    None.
# Outputs:      An erase-line sequence on fd 3 while a spinner runs on a tty.
# Returns:      0.
# Side effects: None.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_clear_line() {
  [ -n "$SC_SPIN_PID" ] && [ "$SC_TTY" = 1 ] && printf '\r\033[K' >&3
  return 0
}

#######################################
# Purpose:      Log and show messages at their level.
# Arguments:    $* - the message.
# Outputs:      say: stdout; note, warn, err: stderr (fd 3); dbg: fd 3 with --debug.
# Returns:      0.
# Side effects: Writes the log; warn and err count for the summary line.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
say() {
  sc_log INFO "$*"
  sc_clear_line
  printf '%s\n' "$*"
}
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
note() {
  sc_log INFO "$*"
  sc_clear_line
  printf '%s\n' "$*" >&3
}
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
dbg() {
  sc_log DEBUG "$*"
  if [ "$SC_DEBUG" = 1 ]; then
    sc_clear_line
    printf '%s: debug: %s\n' "$SC_NAME" "$*" >&3
  fi
  return 0
}
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
warn() {
  SC_WARNINGS=$((SC_WARNINGS + 1))
  sc_log WARN "$*"
  sc_clear_line
  printf '%s: WARNING: %s\n' "$SC_NAME" "$*" >&3
}
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
err() {
  # A failed sc_run already counted this failure; the caller's message about
  # the same failure is not a second error.
  if [ "$SC_ERR_COUNTED" = 1 ]; then
    SC_ERR_COUNTED=0
  else
    SC_ERRORS=$((SC_ERRORS + 1))
  fi
  sc_log ERROR "$*"
  sc_clear_line
  printf '%s: ERROR: %s\n' "$SC_NAME" "$*" >&3
}

# shellcheck disable=SC2120 # the directory is optional (see the top)
#######################################
# Purpose:      Start logging: choose and create the log file, set up tracing,
#               show where the log is and the mode, install the exit traps.
# Arguments:    $1 - directory for the log file (optional; see the top).
# Outputs:      The log path (and trace path, mode) on stderr.
# Returns:      0; exits 1 if no log file can be written anywhere.
# Side effects: Creates the log directory and file; may redirect fd 2 under
#               --trace; sets traps for EXIT, INT and TERM.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_init() {
  if [ -n "${SC_LOGFILE:-}" ]; then
    SC_LOG=$SC_LOGFILE
  else
    _sc_dir=${SC_LOG_DIR:-${1:-$(sc_default_log_dir)}}
    mkdir -p "$_sc_dir" 2>/dev/null
    SC_LOG="$_sc_dir/${SC_NAME}_$(date +%Y%m%d_%H%M%S)_$$.log"
  fi
  sc_open_log
  [ -t 3 ] && SC_TTY=1
  note "$SC_NAME: log: $SC_LOG"
  sc_log DEBUG "started: ${SC_CMDLINE:-$SC_NAME}; host $(uname -n); uid $(id -u); debug=$SC_DEBUG trace=$SC_TRACE tty=$SC_TTY"
  # Only scripts that call sc_options_done have a mode (SC_MODE_REASON set).
  if [ "$SC_CHANGES" = 1 ] && [ -n "$SC_MODE_REASON" ]; then
    if sc_dry_run; then
      note "$SC_NAME: mode: DRY RUN ($SC_MODE_REASON)"
    else
      note "$SC_NAME: mode: EXECUTE ($SC_MODE_REASON)"
    fi
  fi
  trap 'sc__on_exit' EXIT
  trap 'sc__on_signal INT' INT
  trap 'sc__on_signal TERM' TERM
  [ "$SC_TRACE" = 1 ] && sc_start_trace
  return 0
}

#######################################
# Purpose:      The contract's default log directory.
# Arguments:    None.
# Outputs:      The directory on stdout.
# Returns:      0.
# Side effects: None.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_default_log_dir() {
  if [ "$(id -u)" -eq 0 ]; then
    printf '%s\n' "/var/log/$SC_NAME"
  else
    printf '%s\n' "${XDG_STATE_HOME:-$HOME/.local/state}/$SC_NAME"
  fi
}

#######################################
# Purpose:      Make sure the log file can be written; fall back to a new
#               private directory in TMPDIR.
# Arguments:    None.
# Outputs:      A warning (fallback) or an error (none writable) on stderr.
# Returns:      0; exits 1 if no log file can be written.
# Side effects: Creates the file; may create a 0700 directory in TMPDIR and
#               change SC_LOG (the trace file follows SC_LOG).
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_open_log() {
  # "true", not ":": a failed redirection on a special builtin exits dash and FreeBSD sh.
  { true >>"$SC_LOG"; } 2>/dev/null && return 0
  _sc_bad=$SC_LOG
  # mktemp -d, not a fixed name in TMPDIR: root would follow a link planted there.
  _sc_tmpd=$(mktemp -d "${TMPDIR:-/tmp}/$SC_NAME.log.XXXXXX") || _sc_tmpd=
  SC_LOG="${_sc_tmpd:-/nonexistent}/${SC_NAME}_$(date +%Y%m%d_%H%M%S)_$$.log"
  if [ -z "$_sc_tmpd" ] || ! { true >>"$SC_LOG"; } 2>/dev/null; then
    printf '%s: ERROR: cannot write a log file (%s, or a new directory in %s)\n' "$SC_NAME" "$_sc_bad" "${TMPDIR:-/tmp}" >&3
    exit 1
  fi
  printf '%s: WARNING: cannot write %s; logging to %s\n' "$SC_NAME" "$_sc_bad" "$SC_LOG" >&3
  dbg "log fallback: private directory from mktemp -d"
}

#######################################
# Purpose:      Start --trace: commands traced to a file next to the log,
#               readable only by its owner (it can hold values).
# Arguments:    None.
# Outputs:      The trace path on stderr.
# Returns:      0.
# Side effects: Creates the trace file; bash: fd 7 and BASH_XTRACEFD; plain
#               sh: fd 2 goes to the trace file; set -x.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_start_trace() {
  SC_TRACEFILE="${SC_LOG%.log}.trace"
  (umask 077 && : >>"$SC_TRACEFILE")
  note "$SC_NAME: trace: $SC_TRACEFILE"
  if [ -n "${BASH_VERSION:-}" ]; then
    exec 7>>"$SC_TRACEFILE"
    BASH_XTRACEFD=7
    PS4='+ ${BASH_SOURCE##*/}:${LINENO}:${FUNCNAME[0]:-main}: '
  else
    # FreeBSD sh expands LINENO in PS4 as 1, so the trace shows commands
    # without line numbers (bash shows file:line:function).
    note "$SC_NAME: (plain sh: no line numbers in the trace, and error output of commands also goes to the trace file)"
    exec 2>>"$SC_TRACEFILE"
    PS4="+ $SC_NAME: "
  fi
  set -x
}

#######################################
# Purpose:      Exit trap: stop the spinner, clean up, write the summary line.
#               A run that logged an error ends with exit 1 even if the
#               script exited 0 (the house rule: any error logged = exit 1).
# Arguments:    None (reads the exit status).
# Outputs:      "finished: exit N, E error(s), W warning(s). Log: PATH" on stderr.
# Returns:      Exits with the script's status, or 1 if it was 0 with errors.
# Side effects: Runs SC_CLEANUP; writes the log.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc__on_exit() {
  _sc_st=$?
  set +x
  sc_spin_stop
  [ -n "${SC_CLEANUP:-}" ] && "$SC_CLEANUP"
  if [ "$_sc_st" = 0 ] && [ "${SC_ERRORS:-0}" -gt 0 ]; then
    sc_log DEBUG "exit status 0 with $SC_ERRORS error(s) logged: exiting 1"
    _sc_st=1
  fi
  [ -n "$SC_LOG" ] || exit "$_sc_st"
  _sc_summary="exit $_sc_st, $SC_ERRORS error(s), $SC_WARNINGS warning(s), after $(($(date +%s) - SC_T0)) s"
  sc_log INFO "finished: $_sc_summary"
  printf '%s: finished: %s. Log: %s%s\n' "$SC_NAME" "$_sc_summary" "$SC_LOG" \
    "${SC_TRACEFILE:+ (trace: $SC_TRACEFILE)}" >&3
  exit "$_sc_st"
}

#######################################
# Purpose:      INT/TERM trap: report the interruption and exit 130.
# Arguments:    $1 - the signal name.
# Outputs:      An error line on stderr.
# Returns:      Does not return (exit 130; the EXIT trap writes the summary).
# Side effects: Counts an error.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc__on_signal() {
  err "interrupted ($1)"
  exit 130
}

#######################################
# Purpose:      Show that slow work is still running: a spinner on a tty
#               (after 2 s), else a "still running" line every SC_STILL_EVERY s.
# Arguments:    $1 - what is running.
# Outputs:      The spinner or the lines on fd 3.
# Returns:      0.
# Side effects: Starts a background process (SC_SPIN_PID); writes the log.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_spin_start() {
  sc_spin_stop
  SC_SPIN_WHAT=$1
  _sc_t0=$(date +%s)
  sc__spin_loop &
  SC_SPIN_PID=$!
}

#######################################
# Purpose:      The spinner process's loop (runs in the background).
# Arguments:    None (reads SC_SPIN_WHAT, _sc_t0).
# Outputs:      See sc_spin_start().
# Returns:      Never (it is killed).
# Side effects: Writes the log.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc__spin_loop() {
  trap - EXIT INT
  set +x
  i=0
  last=0
  while :; do
    sleep 0.25 2>/dev/null || sleep 1
    n=$(($(date +%s) - _sc_t0))
    [ "$n" -lt 2 ] && continue
    sc__spin_draw "$n"
    [ "$n" -ge $((last + SC_STILL_EVERY)) ] || continue
    last=$n
    if [ "$SC_TTY" != 1 ] || [ "$SC_DEBUG" = 1 ]; then
      printf '%s: still running after %ss: %s\n' "$SC_NAME" "$n" "$SC_SPIN_WHAT" >&3
    fi
    sc_log INFO "still running after ${n}s: $SC_SPIN_WHAT"
  done
}

#######################################
# Purpose:      Draw the spinner's next frame, on a terminal and without
#               --debug only.
# Arguments:    $1 - seconds since the work started.
# Outputs:      The spinner line on the console (fd 3).
# Returns:      0.
# Side effects: Advances the frame counter (i).
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc__spin_draw() {
  if [ "$SC_TTY" != 1 ] || [ "$SC_DEBUG" = 1 ]; then
    return 0
  fi
  # shellcheck disable=SC1003 # '\' is the spinner's backslash glyph, not an escape
  case $((i % 4)) in 0) c='-' ;; 1) c='\' ;; 2) c='|' ;; *) c='/' ;; esac
  printf '\r  [%s] %s (%ss)\033[K' "$c" "$SC_SPIN_WHAT" "$1" >&3
  i=$((i + 1))
}

#######################################
# Purpose:      Stop the spinner and clear its line.
#               KILL, not TERM: the spinner has nothing to clean up, and a
#               TERM sent right after the fork can be lost in dash (the child
#               still runs the parent's TERM trap), which hung the wait.
# Arguments:    None.
# Outputs:      An erase-line sequence on a tty.
# Returns:      0.
# Side effects: Kills and reaps SC_SPIN_PID; logs at debug level.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_spin_stop() {
  [ -n "$SC_SPIN_PID" ] || return 0
  kill -KILL "$SC_SPIN_PID" 2>/dev/null
  wait "$SC_SPIN_PID" 2>/dev/null
  sc_log DEBUG "spinner $SC_SPIN_PID stopped"
  SC_SPIN_PID=
  if [ "$SC_TTY" = 1 ] && [ "$SC_DEBUG" != 1 ]; then printf '\r\033[K' >&3; fi
  return 0
}

#######################################
# Purpose:      Sleep with the spinner showing what is awaited.
# Arguments:    $1 - seconds; $2 - what is happening.
# Outputs:      See sc_spin_start().
# Returns:      0.
# Side effects: Logs at debug level.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_pause() {
  dbg "waiting $1 s: $2"
  sc_spin_start "$2"
  sleep "$1"
  sc_spin_stop
}

#######################################
# Purpose:      Run a command with the spinner, its output to the log.
#               The command gets no fd 3 and no stdin: a daemon it starts
#               (e.g. "service devd restart") would otherwise keep our
#               console fd open and hang an ssh session that ran this script.
# Arguments:    $1 - description; then the command and its arguments.
# Outputs:      With --debug the output streams to fd 3; on failure an error
#               and the output's last lines on fd 3.
# Returns:      The command's exit status.
# Side effects: Runs the command; writes the log; a failure counts one error.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_run() {
  _sc_what=$1
  shift
  SC_ERR_COUNTED=0
  dbg "run ($_sc_what): $*"
  _sc_out=$(mktemp "${TMPDIR:-/tmp}/$SC_NAME.out.XXXXXX") || {
    err "mktemp failed"
    return 1
  }
  # Its own mktemp, not "$_sc_out.status": root would follow a link planted at that name.
  _sc_stf=$(mktemp "${TMPDIR:-/tmp}/$SC_NAME.status.XXXXXX") || {
    rm -f "$_sc_out"
    err "mktemp failed"
    return 1
  }
  dbg "run: output and status files from mktemp"
  sc_spin_start "$_sc_what"
  if [ "$SC_DEBUG" = 1 ]; then
    {
      "$@" </dev/null 3>&- 2>&1
      echo $? >"$_sc_stf"
    } | tee "$_sc_out" >&3
    _sc_rc=$(cat "$_sc_stf")
    # The file now always exists: empty means the status was never written.
    [ -n "$_sc_rc" ] || _sc_rc=1
  else
    "$@" </dev/null >"$_sc_out" 2>&1 3>&-
    _sc_rc=$?
  fi
  sc_spin_stop
  sc__run_done "$@"
  return "$_sc_rc"
}

#######################################
# Purpose:      After sc_run: log the output, keep a copy if asked, report a
#               failure (counted once: the caller's own message about it is
#               not counted again).
# Arguments:    $@ - the command that ran (reads _sc_out, _sc_rc, _sc_what).
# Outputs:      On failure an error and the output's last lines on fd 3.
# Returns:      0.
# Side effects: Writes the log; may copy to SC_RUN_KEEP; removes temp files.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc__run_done() {
  {
    printf -- '--- output of: %s\n' "$*"
    cat "$_sc_out"
    printf -- '--- exit status %s\n' "$_sc_rc"
  } >>"$SC_LOG"
  if [ -n "${SC_RUN_KEEP:-}" ]; then
    cp "$_sc_out" "$SC_RUN_KEEP" || err "could not keep the output in $SC_RUN_KEEP"
    SC_RUN_KEEP=
  fi
  if [ "$_sc_rc" != 0 ]; then
    err "$_sc_what failed (exit status $_sc_rc): $*"
    SC_ERR_COUNTED=1
    if [ "$SC_DEBUG" != 1 ]; then
      printf -- '--- last lines of its output (all of it is in the log):\n' >&3
      tail -20 "$_sc_out" >&3
    fi
  fi
  rm -f "$_sc_out" "$_sc_stf"
  return 0
}

#######################################
# Purpose:      Run a command that changes something, or in a dry run only
#               log what would run.
# Arguments:    $1 - description; then the command and its arguments.
# Outputs:      In a dry run "would run: CMD" on fd 3.
# Returns:      0 in a dry run, else the command's exit status.
# Side effects: See sc_run(); nothing in a dry run.
#######################################
# shellcheck disable=SC2317 # library function: not every script calls it (or a trap does)
sc_change() {
  if sc_dry_run; then
    shift
    note "would run: $*"
    return 0
  fi
  sc_run "$@"
}
# <<< script-common

#######################################
# Purpose:      Install, check or uninstall the driver, devd rule, helper and GUI patch.
# Arguments:    $@ - the command line (see the top).
# Outputs:      Progress and results on the console.
# Returns:      Exits 0 on success, 1 on any error, 2 on a usage error.
# Side effects: Installs or removes files under /usr/local, restarts devd and LCDproc,
#               changes System Patches and config.xml (none of it in a dry run).
#######################################
main() {
  parse_args "$@"
  set -u
  set_paths
  require_root
  # The installer's log is for checking a run for errors, so it goes to /tmp, not
  # /var/log. A new mktemp -d folder (0700), never a fixed name there: root would
  # follow a link another user planted at a fixed name.
  [ -n "$SC_LOG_DIR" ] || SC_LOG_DIR=$(mktemp -d /tmp/smclcd-install.XXXXXX) || die "cannot create a private log folder in /tmp"
  # shellcheck disable=SC2119 # the directory comes from SC_LOG_DIR (above or --log-dir)
  sc_init
  # The System Patches helper logs into the same folder.
  SYSTEMPATCHES_LOG_DIR=${SC_LOG%/*}
  export SYSTEMPATCHES_LOG_DIR
  dbg "log folder: --log-dir, or a private mktemp -d folder in /tmp; the helper logs there too"
  SC_CLEANUP=restore_lcdproc
  check_system
  stage_bundle
  check_bundle
  note_lcdproc_state
  if [ "$MODE" = uninstall ]; then
    uninstall
    exit 0
  fi
  compare_installed
  if [ "$MODE" = check ]; then
    preview_install
    exit 0
  fi
  install_all
}

#######################################
# Purpose:      Read the command line.
# Arguments:    $@ - the command line.
# Outputs:      The help, or a usage error.
# Returns:      0; exits 0 after the help, 2 on a usage error.
# Side effects: Sets MODE (install, check, uninstall) and the library's option
#               globals.
#######################################
parse_args() {
  MODE=install
  for a; do
    sc_parse_opt "$a" && continue
    case "$a" in
      --check) SC_MODE=dry-run ;; # the older name of --dry-run
      --uninstall) MODE=uninstall ;;
      *) sc_usage_error "unknown option '$a'" ;;
    esac
  done
  sc_options_done "$0"
  # A dry run of an install is the --check report.
  if [ "$MODE" = install ] && sc_dry_run; then
    MODE=check
  fi
}

#######################################
# Purpose:      The paths and state the steps share.
# Arguments:    None.
# Outputs:      None.
# Returns:      0.
# Side effects: Sets BUNDLE, the install paths, the old (pre-rename) paths, BACKUP_DIR
#               and the state flags.
#######################################
set_paths() {
  BUNDLE=$(cd "$(dirname "$0")" && pwd)
  WORK=""
  MODULE_DST=/usr/local/lib/lcdproc/smclcd.so
  DEVD_DIR=/usr/local/etc/devd
  DEVD_CONF=$DEVD_DIR/smclcd.conf
  HELPER_DST=/usr/local/libexec/smclcd-attach
  # The firmware flash tools: root-only, as they can rewrite the panel.
  FLASH_DST=/usr/local/sbin/smclcd-flash
  DFU_DST=/usr/local/libexec/smclcd-dfu
  FW_DIR=/usr/local/share/smclcd
  FW_DST=$FW_DIR/firmware.hex
  # Installs from before 2026-12-15 used the driver name "supermicro" (renamed to
  # smclcd: "Supermicro" may only describe the hardware). They are migrated, not
  # kept working under the old name: these are the only places it may appear.
  OLD_DRIVER=supermicro
  OLD_MODULE=/usr/local/lib/lcdproc/supermicro.so
  OLD_DEVD_CONF=$DEVD_DIR/supermicro-lcd.conf
  OLD_HELPER=/usr/local/libexec/supermicro-lcd-attach
  MIGRATED=0
  RC=/usr/local/etc/rc.d/lcdproc.sh
  BACKUP_DIR=/root/smclcd-backup/$(date +%Y%m%d-%H%M%S)
  PHP=/usr/local/bin/php
  LCDPROC_WAS_RUNNING=0
  CHANGED=0
}

#######################################
# Purpose:      Stop unless running as root.
# Arguments:    None.
# Outputs:      An error if not root.
# Returns:      0; exits 1 if not root.
# Side effects: None.
#######################################
require_root() {
  [ "$(id -u)" -eq 0 ] || {
    echo "$SC_NAME: must run as root" >&2
    exit 1
  }
}

#######################################
# Purpose:      Report an error and stop.
# Arguments:    $* - the message.
# Outputs:      The error on the console.
# Returns:      Does not return (exit 1).
# Side effects: Counts an error.
#######################################
die() {
  err "$*"
  exit 1
}

#######################################
# Purpose:      Exit trap: if we stopped LCDproc and then failed, start it again so the
#               panel is not left dark; remove the work directory.
# Arguments:    None.
# Outputs:      A note when LCDproc is started.
# Returns:      0.
# Side effects: May start LCDproc; deletes WORK.
#######################################
restore_lcdproc() {
  if [ "$LCDPROC_WAS_RUNNING" = 1 ] && ! pgrep -x LCDd >/dev/null 2>&1 && [ -x "$RC" ]; then
    note "$SC_NAME: starting LCDproc again"
    "$RC" start </dev/null >>"$SC_LOG" 2>&1 3>&-
  fi
  [ -n "$WORK" ] && rm -rf "$WORK"
  return 0
}

#######################################
# Purpose:      Check that this is a pfSense 2.7.0+ with the LCDproc package.
# Arguments:    None.
# Outputs:      The versions found.
# Returns:      0; exits 1 if not.
# Side effects: None.
#######################################
check_system() {
  say "== checks"
  [ -f /etc/version ] || die "this does not look like pfSense (/etc/version missing)"
  say "pfSense $(cat /etc/version), FreeBSD $(uname -r)"
  case "$(uname -r)" in
    [0-9].* | 1[0-3].*) die "FreeBSD $(uname -r) is older than 14: this driver is built for pfSense CE 2.7.0+ / Plus 23.01+" ;;
  esac
  pkg info -e pfSense-pkg-LCDproc || die "the LCDproc package is not installed (System > Package Manager > Available Packages > LCDproc)"
  say "LCDproc package: $(pkg info pfSense-pkg-LCDproc | head -1 | awk '{print $1}')"
}

#######################################
# Purpose:      Copy the bundle into a new private folder and check each copy
#               against SHA256SUMS there, so every later step uses checked files
#               that no other user can change (the unpacked bundle may sit in a
#               folder others can write).
# Arguments:    None (reads BUNDLE, the unpacked bundle).
# Outputs:      The checksum result.
# Returns:      0; exits 1 if a file is missing, damaged, misnamed or cannot be copied.
# Side effects: Creates WORK with mktemp -d (removed at exit); sets BUNDLE to it.
#######################################
stage_bundle() {
  sb_src=$BUNDLE
  [ -f "$sb_src/SHA256SUMS" ] || die "bundle file missing: $sb_src/SHA256SUMS"
  WORK=$(mktemp -d /tmp/smclcd-stage.XXXXXX) || die "cannot create a private folder in /tmp for the bundle"
  dbg "staging the bundle from $sb_src in a private mktemp -d folder"
  cp "$sb_src/SHA256SUMS" "$WORK/SHA256SUMS" || die "could not copy $sb_src/SHA256SUMS"
  while read -r sb_sum sb_name; do
    [ -n "$sb_name" ] || continue
    # Plain file names only: a path could copy a file outside the private folder.
    case "$sb_name" in
      */* | .*) die "unexpected file name in SHA256SUMS: $sb_name" ;;
    esac
    [ -f "$sb_src/$sb_name" ] || die "bundle file missing: $sb_src/$sb_name"
    cp "$sb_src/$sb_name" "$WORK/$sb_name" || die "could not copy $sb_src/$sb_name"
    [ "$(sha256 -q "$WORK/$sb_name")" = "$sb_sum" ] || die "checksum mismatch for $sb_name (damaged or edited bundle)"
  done <"$WORK/SHA256SUMS"
  say "bundle checksums OK ($(grep -c . "$WORK/SHA256SUMS") files, checked in a private copy)"
  BUNDLE=$WORK
}

#######################################
# Purpose:      For install and check: the System Patches package, and that the
#               checked bundle copy has every file the install needs.
# Arguments:    None.
# Outputs:      An error naming what is missing.
# Returns:      0; exits 1 if something is missing.
# Side effects: None.
#######################################
check_bundle() {
  [ "$MODE" != uninstall ] || return 0
  pkg info -e pfSense-pkg-System_Patches || die "the System Patches package is not installed (System > Package Manager > Available Packages > System_Patches); it applies the GUI patch"
  for f in smclcd.so smclcd.conf smclcd-attach systempatches.php pfSense-pkg-LCDproc-smclcd.diff \
    smclcd-flash smclcd-dfu firmware.hex; do
    [ -f "$BUNDLE/$f" ] || die "bundle file missing or not in SHA256SUMS: $f"
  done
}

#######################################
# Purpose:      Whether LCDproc runs now (it is started again at the end if so).
# Arguments:    None.
# Outputs:      The state at debug level.
# Returns:      0.
# Side effects: Sets LCDPROC_WAS_RUNNING.
#######################################
note_lcdproc_state() {
  pgrep -x LCDd >/dev/null 2>&1 && LCDPROC_WAS_RUNNING=1
  dbg "LCDd running: $LCDPROC_WAS_RUNNING; installed module: $(sha256 -q "$MODULE_DST" 2>/dev/null || echo none)"
  return 0
}

#######################################
# Purpose:      Stop LCDproc if it runs.
# Arguments:    None.
# Outputs:      A warning if stopping reported an error.
# Returns:      0; exits 1 if LCDd is still running afterwards.
# Side effects: Stops LCDproc.
#######################################
lcdproc_stop() {
  if pgrep -x LCDd >/dev/null 2>&1; then
    sc_run "stop LCDproc" "$RC" stop || warn "stopping LCDproc reported an error (see the log)"
    pgrep -x LCDd >/dev/null 2>&1 && die "LCDd is still running after stopping LCDproc"
  fi
}

#######################################
# Purpose:      The GUI patch's state in System Patches.
# Arguments:    None.
# Outputs:      applied, not applied or not configured, on stdout.
# Returns:      PHP's status.
# Side effects: None (reads config.xml).
#######################################
patch_status() { "$PHP" "$BUNDLE/systempatches.php" status 2>>"$SC_LOG"; }

#######################################
# Purpose:      Read the driver chosen in Services > LCDproc.
# Arguments:    None.
# Outputs:      The saved driver name on stdout (empty if none).
# Returns:      PHP's status.
# Side effects: None (reads config.xml).
#######################################
saved_driver() {
  "$PHP" -r 'require_once("config.inc"); echo config_get_path("installedpackages/lcdproc/config/0/driver", "");' 2>>"$SC_LOG"
}

#######################################
# Purpose:      Back up and remove the files of an install from before the
#               rename (module, devd rule, helper).
# Arguments:    None.
# Outputs:      A line per removed file.
# Returns:      0; stops the script if a file cannot be backed up or removed.
# Side effects: Copies the files to $BACKUP_DIR and deletes them; sets MIGRATED.
#######################################
remove_old_files() {
  for rof_file in "$OLD_MODULE" "$OLD_DEVD_CONF" "$OLD_HELPER"; do
    [ -e "$rof_file" ] || continue
    mkdir -p "$BACKUP_DIR" || die "could not create $BACKUP_DIR"
    cp -p "$rof_file" "$BACKUP_DIR/" || die "could not back up $rof_file"
    rm -f "$rof_file" || die "could not remove $rof_file"
    say "removed $rof_file from before the rename to smclcd (copy kept in $BACKUP_DIR)"
    MIGRATED=1
  done
}

#######################################
# Purpose:      Move a saved LCDproc driver setting from the old name to smclcd.
# Arguments:    None.
# Outputs:      A line when the setting changed.
# Returns:      0; stops the script if the setting cannot be saved.
# Side effects: Rewrites config.xml (write_config) when needed; sets MIGRATED.
#######################################
migrate_saved_driver() {
  msd_driver=$(saved_driver)
  dbg "saved LCDproc driver: '$msd_driver'"
  [ "$msd_driver" = "$OLD_DRIVER" ] || return 0
  sc_run "move the saved LCDproc driver setting from $OLD_DRIVER to smclcd" "$PHP" -r \
    'require_once("config.inc"); config_set_path("installedpackages/lcdproc/config/0/driver", "smclcd"); write_config("smclcd install: LCDproc driver renamed to smclcd");' \
    || die "could not save the LCDproc driver setting as smclcd"
  say "Services > LCDproc: driver setting moved from $OLD_DRIVER to smclcd"
  MIGRATED=1
}

#######################################
# Purpose:      After a migration, have the LCDproc package rewrite LCDd.conf
#               (Driver=smclcd, [smclcd] section) and restart LCDd if enabled.
# Arguments:    None.
# Outputs:      Progress lines.
# Returns:      0; stops the script if the package's sync fails.
# Side effects: Rewrites /usr/local/etc/LCDd.conf; may restart LCDproc.
#######################################
resync_lcdproc() {
  [ "$MIGRATED" = 1 ] || return 0
  sc_run "rewrite LCDd.conf with the new driver name" "$PHP" -r \
    'require_once("config.inc"); require_once("/usr/local/pkg/lcdproc.inc"); sync_package_lcdproc();' \
    || die "the LCDproc package could not rewrite LCDd.conf (see the log)"
  if grep -q "^Driver=$OLD_DRIVER" /usr/local/etc/LCDd.conf 2>/dev/null; then
    die "LCDd.conf still names the old driver after the rewrite; save Services > LCDproc once"
  fi
}

#######################################
# Purpose:      Show what an install would change (dry run / --check).
# Arguments:    None (reads need_mod, have_mod, want_mod, need_devd, st).
# Outputs:      The planned changes on stdout.
# Returns:      0.
# Side effects: None (reads config.xml through saved_driver).
#######################################
preview_install() {
  say "== would change (run without --dry-run to apply):"
  if [ "$need_mod" = 1 ]; then
    say "  driver: $have_mod -> $want_mod"
  else
    say "  driver: up to date"
  fi
  if [ "$need_devd" = 1 ]; then
    say "  devd rule/helper: install or update (then restart devd)"
  else
    say "  devd rule/helper: up to date"
  fi
  say "  GUI patch: currently '$st' (add/update and apply as needed)"
  say "  firmware flash tools: $(flash_tools_plan)"
  for pi_file in "$OLD_MODULE" "$OLD_DEVD_CONF" "$OLD_HELPER"; do
    if [ -e "$pi_file" ]; then
      say "  $pi_file: from before the rename to smclcd; backed up and removed"
    fi
  done
  if [ "$(saved_driver)" = "$OLD_DRIVER" ]; then
    say "  Services > LCDproc driver setting: $OLD_DRIVER -> smclcd, then LCDd.conf rewritten"
  fi
  if [ "$LCDPROC_WAS_RUNNING" = 1 ]; then
    say "  LCDproc: running; stopped and started again"
  else
    say "  LCDproc: not running; left stopped"
  fi
}

#######################################
# Purpose:      The flash tools' part of the install preview, in words.
# Arguments:    None (reads need_flash).
# Outputs:      One line on stdout.
# Returns:      0.
# Side effects: None.
#######################################
flash_tools_plan() {
  if [ "$need_flash" = 1 ]; then
    echo "install or update $FLASH_DST, $DFU_DST, $FW_DST"
  else
    echo "up to date"
  fi
}

#######################################
# Purpose:      Show what an uninstall would remove (dry run).
# Arguments:    None.
# Outputs:      The planned removals on stdout.
# Returns:      0.
# Side effects: None (reads config.xml and the System Patches status).
#######################################
preview_uninstall() {
  say "== would uninstall (run without --dry-run to apply):"
  pu_driver=$(saved_driver)
  if [ "$pu_driver" = smclcd ] || [ "$pu_driver" = "$OLD_DRIVER" ]; then
    say "  LCDproc: set to this driver; stopped"
  fi
  pu_status=$(patch_status)
  if [ "$pu_status" != "not configured" ]; then
    say "  GUI patch: currently '$pu_status'; reverted and removed"
  fi
  for pu_file in "$DEVD_CONF" "$HELPER_DST" "$OLD_DEVD_CONF" "$OLD_HELPER" "$FLASH_DST" "$DFU_DST" "$FW_DST"; do
    if [ -e "$pu_file" ]; then
      say "  $pu_file: removed"
    fi
  done
  for pu_file in "$MODULE_DST" "$OLD_MODULE"; do
    if [ -e "$pu_file" ]; then
      say "  $pu_file: removed (a copy kept in $BACKUP_DIR)"
    fi
  done
}

#######################################
# Purpose:      Uninstall, or show what an uninstall would remove (dry run).
# Arguments:    None.
# Outputs:      Progress.
# Returns:      0; exits 1 if a step fails.
# Side effects: Stops LCDproc if it uses this driver; removes the GUI patch, the devd
#               files and the driver (backed up).
#######################################
uninstall() {
  if sc_dry_run; then
    preview_uninstall
    return 0
  fi
  say "== uninstall"
  uninstall_stop_lcdproc
  remove_gui_patch
  remove_devd
  remove_flash_tools
  remove_module
  remove_old_files
  say "== uninstalled"
}

#######################################
# Purpose:      Stop LCDproc if it is set to this driver (it cannot run without it).
# Arguments:    None.
# Outputs:      A warning to choose another driver.
# Returns:      0; exits 1 if LCDd keeps running.
# Side effects: Stops LCDproc; clears LCDPROC_WAS_RUNNING.
#######################################
uninstall_stop_lcdproc() {
  driver=$(saved_driver)
  dbg "LCDproc driver setting: '$driver'"
  if [ "$driver" = smclcd ] || [ "$driver" = "$OLD_DRIVER" ]; then
    lcdproc_stop
    LCDPROC_WAS_RUNNING=0
    warn "LCDproc is set to the smclcd driver and was stopped; choose another driver or disable it in Services > LCDproc"
  fi
}

#######################################
# Purpose:      Revert and remove the GUI patch.
# Arguments:    None.
# Outputs:      Progress.
# Returns:      0; exits 1 if it cannot be removed.
# Side effects: Changes System Patches (config.xml, the LCDproc package's PHP files).
#######################################
remove_gui_patch() {
  st=$(patch_status)
  dbg "GUI patch status: $st"
  if [ "$st" != "not configured" ]; then
    sc_run "remove the GUI patch" "$PHP" "$BUNDLE/systempatches.php" remove || die "could not remove the GUI patch"
    say "GUI patch reverted and removed"
  fi
}

#######################################
# Purpose:      Remove the devd rule and helper and restart devd.
# Arguments:    None.
# Outputs:      Progress.
# Returns:      0; exits 1 if they cannot be removed.
# Side effects: Deletes the files; restarts devd.
#######################################
remove_devd() {
  if [ -e "$DEVD_CONF" ] || [ -e "$HELPER_DST" ]; then
    rm -f "$DEVD_CONF" "$HELPER_DST" || die "could not remove the devd files"
    sc_run "restart devd" service devd restart || warn "devd restart reported an error (see the log)"
    say "devd rule and helper removed"
  fi
}

#######################################
# Purpose:      Remove the firmware flash tools (the firmware backups in /root
#               are kept).
# Arguments:    None.
# Outputs:      Progress.
# Returns:      0; exits 1 if they cannot be removed.
# Side effects: Deletes the three files and the image's directory if empty.
#######################################
remove_flash_tools() {
  [ -e "$FLASH_DST" ] || [ -e "$DFU_DST" ] || [ -e "$FW_DST" ] || return 0
  rm -f "$FLASH_DST" "$DFU_DST" "$FW_DST" || die "could not remove the firmware flash tools"
  rmdir "$FW_DIR" 2>/dev/null || true # kept if something else is in it
  say "firmware flash tools removed (firmware backups in /root/smclcd-firmware-backups are kept)"
}

#######################################
# Purpose:      Remove the driver, keeping a copy.
# Arguments:    None.
# Outputs:      Progress.
# Returns:      0; exits 1 on failure.
# Side effects: Copies the driver to BACKUP_DIR and deletes it.
#######################################
remove_module() {
  if [ -e "$MODULE_DST" ]; then
    mkdir -p "$BACKUP_DIR" || die "could not create $BACKUP_DIR"
    cp -p "$MODULE_DST" "$BACKUP_DIR/" || die "could not back up $MODULE_DST"
    rm -f "$MODULE_DST" || die "could not remove $MODULE_DST"
    say "driver removed (copy kept in $BACKUP_DIR)"
  fi
}

#######################################
# Purpose:      Compare what is installed with the bundle.
# Arguments:    None.
# Outputs:      The comparison at debug level.
# Returns:      0.
# Side effects: Sets want_mod, have_mod, need_mod, need_devd and st.
#######################################
compare_installed() {
  want_mod=$(sha256 -q "$BUNDLE/smclcd.so")
  have_mod=$(sha256 -q "$MODULE_DST" 2>/dev/null || echo none)
  need_mod=0
  [ "$want_mod" != "$have_mod" ] && need_mod=1
  need_devd=0
  cmp -s "$BUNDLE/smclcd.conf" "$DEVD_CONF" 2>/dev/null || need_devd=1
  cmp -s "$BUNDLE/smclcd-attach" "$HELPER_DST" 2>/dev/null || need_devd=1
  st=$(patch_status)
  compare_flash_tools
  dbg "module have $have_mod want $want_mod; devd change needed: $need_devd; GUI patch: $st;" \
    "flash tools change needed: $need_flash"
}

#######################################
# Purpose:      Whether the bundle's firmware flash tools differ from the
#               installed ones.
# Arguments:    None.
# Outputs:      None.
# Returns:      0.
# Side effects: Sets need_flash.
#######################################
compare_flash_tools() {
  need_flash=0
  cmp -s "$BUNDLE/smclcd-flash" "$FLASH_DST" 2>/dev/null || need_flash=1
  cmp -s "$BUNDLE/smclcd-dfu" "$DFU_DST" 2>/dev/null || need_flash=1
  cmp -s "$BUNDLE/firmware.hex" "$FW_DST" 2>/dev/null || need_flash=1
}

#######################################
# Purpose:      Install or update everything, then check that LCDd has the panel.
# Arguments:    None.
# Outputs:      Progress.
# Returns:      0; exits 1 if a step fails.
# Side effects: See the steps: driver, devd rule and helper, the panel's device node,
#               GUI patch, LCDproc.
#######################################
install_all() {
  say "== install"
  if [ -e "$OLD_MODULE" ] || [ "$(saved_driver)" = "$OLD_DRIVER" ]; then
    lcdproc_stop
  fi
  remove_old_files
  migrate_saved_driver
  install_module
  install_devd
  install_flash_tools
  prepare_panel
  install_gui_patch
  start_lcdproc_again
  check_lcdd_has_panel
  say "== installed$([ $CHANGED = 0 ] && echo ' (nothing needed changing)')"
}

#######################################
# Purpose:      Install the driver if it differs from the bundle's (old one backed up).
# Arguments:    None.
# Outputs:      Progress.
# Returns:      0; exits 1 on failure.
# Side effects: Stops LCDproc; copies the old driver to BACKUP_DIR; installs the new one.
#######################################
install_module() {
  if [ $need_mod = 1 ]; then
    lcdproc_stop
    if [ "$have_mod" != none ]; then
      mkdir -p "$BACKUP_DIR" || die "could not create $BACKUP_DIR"
      cp -p "$MODULE_DST" "$BACKUP_DIR/" || die "could not back up $MODULE_DST"
      say "previous driver backed up to $BACKUP_DIR/smclcd.so"
    fi
    install -m 755 -o root -g wheel "$BUNDLE/smclcd.so" "$MODULE_DST" || die "could not install $MODULE_DST"
    [ "$(sha256 -q "$MODULE_DST")" = "$want_mod" ] || die "checksum of the installed driver does not match the bundle"
    say "driver installed ($(echo "$want_mod" | cut -c1-12))"
    CHANGED=1
  else
    say "driver already up to date ($(echo "$want_mod" | cut -c1-12))"
  fi
}

#######################################
# Purpose:      Install the devd rule and helper if they differ, and restart devd.
# Arguments:    None.
# Outputs:      Progress.
# Returns:      0; exits 1 on failure.
# Side effects: Installs the files; restarts devd.
#######################################
install_devd() {
  if [ $need_devd = 1 ]; then
    install -d -m 755 "$DEVD_DIR" || die "could not create $DEVD_DIR"
    install -m 644 -o root -g wheel "$BUNDLE/smclcd.conf" "$DEVD_CONF" || die "could not install $DEVD_CONF"
    install -m 755 -o root -g wheel "$BUNDLE/smclcd-attach" "$HELPER_DST" || die "could not install $HELPER_DST"
    sc_run "restart devd" service devd restart || die "devd restart failed (see the log)"
    pgrep -x devd >/dev/null || die "devd is not running after the restart"
    say "devd rule and helper installed; devd restarted"
    CHANGED=1
  else
    say "devd rule and helper already up to date"
  fi
}

#######################################
# Purpose:      Install the firmware flash tools from the bundle, root-only:
#               smclcd-flash, its smclcd-dfu helper and the firmware image.
# Arguments:    None (reads need_flash).
# Outputs:      Progress.
# Returns:      0; exits 1 if a file cannot be installed.
# Side effects: Installs the three files.
#######################################
install_flash_tools() {
  if [ "$need_flash" = 0 ]; then
    say "firmware flash tools already up to date"
    return 0
  fi
  install -d -m 755 "$FW_DIR" || die "could not create $FW_DIR"
  install -m 700 -o root -g wheel "$BUNDLE/smclcd-flash" "$FLASH_DST" || die "could not install $FLASH_DST"
  install -m 700 -o root -g wheel "$BUNDLE/smclcd-dfu" "$DFU_DST" || die "could not install $DFU_DST"
  install -m 644 -o root -g wheel "$BUNDLE/firmware.hex" "$FW_DST" || die "could not install $FW_DST"
  say "firmware flash tools installed: $FLASH_DST (see smclcd-flash --help), $FW_DST"
  CHANGED=1
}

#######################################
# Purpose:      A panel plugged in before the rule existed still needs the helper once.
# Arguments:    None.
# Outputs:      Progress, or a warning if no panel is plugged in.
# Returns:      0.
# Side effects: Runs the helper (chown/chmod, kernel driver detach) for the panel.
#######################################
prepare_panel() {
  # By name (any firmware), or by USB ID: after a firmware update without a replug
  # FreeBSD lists the panel as "vendor 0x15d9 product 0x1133".
  panel=$(usbconfig 2>/dev/null | grep -iE 'SuperMicro LCD|vendor 0x15d9 product 0x1133' | cut -d: -f1 | head -1)
  if [ -n "$panel" ]; then
    sc_run "prepare the connected panel ($panel)" "$HELPER_DST" "$panel" nobody || warn "the devd helper reported an error for $panel (see the log)"
    say "panel $panel prepared for LCDd (owner nobody)"
  else
    warn "no Supermicro LCD is plugged in right now; it will be prepared automatically when it is"
  fi
}

#######################################
# Purpose:      Add or update the GUI patch in System Patches and apply it; then, after
#               a migration, have the package rewrite LCDd.conf.
# Arguments:    None.
# Outputs:      Progress.
# Returns:      0; exits 1 if the patch is not applied afterwards.
# Side effects: Changes System Patches and the LCDproc package's PHP files; may
#               rewrite LCDd.conf.
#######################################
install_gui_patch() {
  DIFF="$BUNDLE/pfSense-pkg-LCDproc-smclcd.diff"
  SP="$BUNDLE/systempatches.php"
  match=$("$PHP" "$SP" matches "$DIFF" 2>>"$SC_LOG")
  dbg "GUI patch: status '$st', compared with the bundle: '$match'"
  if [ "$match" = same ] && [ "$st" = applied ]; then
    say "GUI patch already up to date and applied"
  else
    # System Patches can only revert the text it applied, so an applied
    # entry with different text is reverted before it is replaced.
    if [ "$st" = applied ] && [ "$match" != same ]; then
      sc_run "revert the old GUI patch" "$PHP" "$SP" revert || die "could not revert the old GUI patch"
    fi
    if [ "$match" != same ]; then
      sc_run "save the GUI patch" "$PHP" "$SP" add "$DIFF" || die "could not save the GUI patch in System Patches"
    fi
    sc_run "apply the GUI patch" "$PHP" "$SP" apply || die "could not apply the GUI patch"
    CHANGED=1
  fi
  st=$(patch_status)
  [ "$st" = applied ] || die "the GUI patch is '$st' after installing, not 'applied'"
  resync_lcdproc
  say "GUI patch: applied (Services > LCDproc offers driver 'smclcd', Auto Apply on)"
}

#######################################
# Purpose:      Start LCDproc again if it was running.
# Arguments:    None.
# Outputs:      None.
# Returns:      0; exits 1 if it does not start.
# Side effects: Starts LCDproc.
#######################################
start_lcdproc_again() {
  if [ "$LCDPROC_WAS_RUNNING" = 1 ] && ! pgrep -x LCDd >/dev/null 2>&1; then
    sc_run "start LCDproc" "$RC" start || die "LCDproc did not start (see the log)"
  fi
}

#######################################
# Purpose:      Check that a running LCDd opened the panel; else say how to enable it.
# Arguments:    None.
# Outputs:      The result, or how to enable LCDproc.
# Returns:      0.
# Side effects: None.
#######################################
check_lcdd_has_panel() {
  if pgrep -x LCDd >/dev/null 2>&1; then
    pid=$(pgrep -x LCDd)
    sc_spin_start "waiting for LCDd to open the panel"
    i=0
    while [ $i -lt 20 ] && ! fstat -p "$pid" 2>/dev/null | grep -q " usb/"; do
      sleep 0.5
      i=$((i + 1))
    done
    sc_spin_stop
    if fstat -p "$pid" 2>/dev/null | grep -q " usb/"; then
      say "LCDd (as $(ps -o user= -p "$pid" | tr -d ' ')) has the panel open"
    else
      warn "LCDd is running but has not opened the panel within 10 s; check Status > System Logs"
    fi
  else
    say "LCDproc is not running. To use the panel: Services > LCDproc: Enable, COM port 'USB, auto-detected"
    say "by the driver (smclcd)', Display size 2 rows 16 columns, Driver 'smclcd', Save."
  fi
}

main "$@"
