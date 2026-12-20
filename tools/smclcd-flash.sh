#!/bin/sh
# smclcd-flash: write, back up and restore the firmware of the Supermicro USB
# LCD panel (USB 15d9:1133) through its USB bootloader, on pfSense or FreeBSD
# (Linux works too). The safety around the smclcd-dfu helper:
#   - --dry-run checks the panel and the image and shows the steps, changing
#     nothing; without it the command is carried out;
#   - before any erase, the panel's flash and boot settings are saved in
#     /root/smclcd-firmware-backups/; the first backup of a panel running the
#     factory firmware is also kept as factory-flash.bin;
#   - LCDproc is stopped for the update and started again afterwards;
#   - the boot settings are put back after the erase and the write is verified.
#
# Usage: smclcd-flash [--dry-run] status | backup | flash [IMAGE] | restore [FILE]
#   status          where the panel is and which firmware it runs (reads only)
#   backup          save the panel's flash and boot settings
#   flash [IMAGE]   write IMAGE (Intel hex; default: the firmware that came with
#                   the package), verify it, start it
#   restore [FILE]  write a backup back with its boot settings (default: the
#                   factory backup, factory-flash.bin)
#
# Getting into the bootloader: a panel running our development firmware is
# asked to restart into it over USB. Any other panel (factory firmware, or our
# production firmware) needs the PSEN jumper fitted inside the panel and a
# replug; the tool waits up to 5 minutes for it, and afterwards asks for the
# jumper to be removed and the panel replugged.
#
# It runs the smclcd-dfu helper and takes the default image (firmware.hex) from
# its own directory when they are there (an unpacked bundle), so run it only
# from a directory that only root can write.
#
# Every run writes /var/log/smclcd-flash/smclcd-flash_DATE_TIME_PID.log.
# Exit status: 0 done, 1 failed, 2 usage error, 130 interrupted.

# Production script: not in --help on purpose. --debug shows the debug lines on the
# console, --trace writes a shell trace next to the log, --log-dir DIR moves the log
# (troubleshooting only); --execute is accepted and changes nothing (applying is the
# default).
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (c) 2026 Tony Bowers <tony@bowerssystems.net>

PATH=/sbin:/bin:/usr/sbin:/usr/bin:/usr/local/sbin:/usr/local/bin
SC_NAME=smclcd-flash
SC_CMDLINE="$0 $*"
SC_PRODUCTION=1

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
# Purpose:      Run the command (see the top).
# Arguments:    $@ - the command line.
# Outputs:      Progress and results on the console.
# Returns:      Exits 0 done, 1 failed, 2 usage error.
# Side effects: See the commands: the panel's flash and boot settings, backup
#               files, LCDproc (none in a dry run, apart from reading).
#######################################
main() {
  parse_args "$@"
  set -u
  set_paths
  require_root
  # shellcheck disable=SC2119 # no directory: the contract's default (/var/log/NAME as root)
  sc_init
  SC_CLEANUP=restart_lcdproc
  check_tool
  case "$COMMAND" in
    status) show_status ;;
    backup) take_backup ;;
    flash) flash_firmware ;;
    restore) restore_backup ;;
  esac
}

#######################################
# Purpose:      Read the command line.
# Arguments:    $@ - the command line.
# Outputs:      The help, or a usage error.
# Returns:      0; exits 0 after the help, 2 on a usage error.
# Side effects: Sets COMMAND, FILE_ARG and the library's option globals;
#               status has no mode line (it only reads).
#######################################
parse_args() {
  COMMAND=""
  FILE_ARG=""
  for a; do
    sc_parse_opt "$a" && continue
    case "$a" in
      -*) sc_usage_error "unknown option '$a'" ;;
    esac
    if [ -z "$COMMAND" ]; then
      COMMAND=$a
    elif [ -z "$FILE_ARG" ]; then
      FILE_ARG=$a
    else
      sc_usage_error "too many arguments: '$a'"
    fi
  done
  sc_options_done "$0"
  case "$COMMAND" in
    status | backup) [ -z "$FILE_ARG" ] || sc_usage_error "$COMMAND takes no file" ;;
    flash | restore) ;;
    '') sc_usage_error "no command (status, backup, flash or restore)" ;;
    *) sc_usage_error "unknown command '$COMMAND'" ;;
  esac
  [ "$COMMAND" != status ] || SC_CHANGES=0
}

#######################################
# Purpose:      The paths: the helper and the image next to this script (a
#               bundle) or installed, the backups, LCDproc's rc script.
# Arguments:    None.
# Outputs:      None.
# Returns:      0.
# Side effects: Sets DFU, DEFAULT_IMAGE, BACKUP_DIR, FACTORY, RC, LCDPROC_WAS_RUNNING.
#######################################
set_paths() {
  sp_dir=$(cd "$(dirname "$0")" && pwd)
  DFU=/usr/local/libexec/smclcd-dfu
  [ -x "$sp_dir/smclcd-dfu" ] && DFU="$sp_dir/smclcd-dfu"
  DEFAULT_IMAGE=/usr/local/share/smclcd/firmware.hex
  [ -f "$sp_dir/firmware.hex" ] && DEFAULT_IMAGE="$sp_dir/firmware.hex"
  BACKUP_DIR=/root/smclcd-firmware-backups
  FACTORY="$BACKUP_DIR/factory-flash.bin"
  RC=/usr/local/etc/rc.d/lcdproc.sh
  LCDPROC_WAS_RUNNING=0
}

#######################################
# Purpose:      Stop unless running as root (USB access, backups, LCDproc).
# Arguments:    None.
# Outputs:      An error if not root.
# Returns:      0; exits 1 if not root.
# Side effects: None.
#######################################
require_root() {
  [ "$(id -u)" -eq 0 ] && return 0
  echo "$SC_NAME: must run as root" >&2
  exit 1
}

#######################################
# Purpose:      Check that the smclcd-dfu helper is there and runs.
# Arguments:    None.
# Outputs:      An error if not.
# Returns:      0; exits 1 if it is missing.
# Side effects: Runs smclcd-dfu --version.
#######################################
check_tool() {
  if ! ct_ver=$("$DFU" --version 2>&1); then
    err "the flash helper $DFU is missing or does not run: $ct_ver (install the package again)"
    exit 1
  fi
  dbg "helper: $DFU ($ct_ver)"
}

#######################################
# Purpose:      Run the helper with its messages in this run's log.
# Arguments:    $@ - its command and arguments.
# Outputs:      Its output on stdout; its messages on stderr.
# Returns:      Its exit status.
# Side effects: See the command.
#######################################
dfu() {
  "$DFU" --log "$SC_LOG" "$@"
}

#######################################
# Purpose:      Where the panel is: sets PANEL_MODE (app, bootloader, none),
#               PANEL_RELEASE and PANEL_SERIAL (app only).
# Arguments:    None.
# Outputs:      None.
# Returns:      0; exits 1 if the helper fails.
# Side effects: USB access (reads only).
#######################################
read_panel() {
  if ! rp_out=$(dfu status); then
    err "cannot read the panel's state (see the messages above)"
    exit 1
  fi
  PANEL_MODE=$(printf '%s\n' "$rp_out" | sed -n 's/^mode=//p')
  PANEL_RELEASE=$(printf '%s\n' "$rp_out" | sed -n 's/^release=//p')
  PANEL_SERIAL=$(printf '%s\n' "$rp_out" | sed -n 's/^serial=//p')
  dbg "panel: $(printf '%s' "$rp_out" | tr '\n' ' ')"
}

#######################################
# Purpose:      The status command: where the panel is, what it runs, how it
#               can get into its bootloader.
# Arguments:    None.
# Outputs:      The panel's state.
# Returns:      0.
# Side effects: USB access (reads only).
#######################################
show_status() {
  read_panel
  case "$PANEL_MODE" in
    app)
      say "panel: running firmware, device release $PANEL_RELEASE, serial \"$PANEL_SERIAL\""
      say "  $(bootloader_way)"
      ;;
    bootloader)
      say "panel: in its bootloader (USB 03eb:2ffd); boot settings:"
      dfu status | grep -E '^(BSB|SBV|SSB|EB|HSB)=' | sed 's/^/  /'
      ;;
    *) say "panel: not connected" ;;
  esac
}

#######################################
# Purpose:      How this panel gets into its bootloader, in words.
# Arguments:    None (reads PANEL_SERIAL).
# Outputs:      One line on stdout.
# Returns:      0.
# Side effects: None.
#######################################
bootloader_way() {
  case "$PANEL_SERIAL" in
    *-dev) echo "development firmware: restarts into its bootloader over USB (no jumper)" ;;
    *) echo "factory or production firmware: the PSEN jumper and a replug are needed to update it" ;;
  esac
}

#######################################
# Purpose:      The backup command: save the flash and boot settings, then
#               start the firmware again.
# Arguments:    None.
# Outputs:      Progress.
# Returns:      0; exits 1 on a failure.
# Side effects: Stops and restarts LCDproc; the panel restarts; writes a backup.
#######################################
take_backup() {
  read_panel
  if sc_dry_run; then
    plan_entry
    note "would change: save the flash and boot settings in $BACKUP_DIR/"
    note "would run: start the panel's firmware and LCDproc again"
    return 0
  fi
  stop_lcdproc
  enter_bootloader
  save_backup
  start_firmware
}

#######################################
# Purpose:      The flash command: back up, then write our firmware with SBV
#               FFh (the bootloader's own loader if the firmware jumps to it;
#               the panels ship with 3Fh, which points into empty flash).
# Arguments:    None (FILE_ARG: the image, default DEFAULT_IMAGE).
# Outputs:      Progress.
# Returns:      0; exits 1 on a failure.
# Side effects: See update_firmware().
#######################################
flash_firmware() {
  ff_image=${FILE_ARG:-$DEFAULT_IMAGE}
  check_image "$ff_image"
  read_panel
  update_firmware "$ff_image" keep 0xff keep
}

#######################################
# Purpose:      The restore command: write a backup back with the boot
#               settings saved next to it.
# Arguments:    None (FILE_ARG: the backup, default the factory backup).
# Outputs:      Progress.
# Returns:      0; exits 1 on a failure.
# Side effects: See update_firmware().
#######################################
restore_backup() {
  rb_file=${FILE_ARG:-$FACTORY}
  rb_config="${rb_file%.bin}.config"
  [ -f "$rb_config" ] || {
    err "no boot settings next to $rb_file ($rb_config); a backup from smclcd-flash has them"
    exit 1
  }
  check_image "$rb_file"
  read_panel
  update_firmware "$rb_file" "$(config_value "$rb_config" BSB)" \
    "$(config_value "$rb_config" SBV)" "$(config_value "$rb_config" EB)"
}

#######################################
# Purpose:      Check an image with the helper (no panel needed).
# Arguments:    $1 - the image.
# Outputs:      Its size.
# Returns:      0; exits 1 if it is missing or not usable.
# Side effects: Reads the file.
#######################################
check_image() {
  if ! ci_out=$(dfu check "$1"); then
    err "$1 is not a usable firmware image (see the message above)"
    exit 1
  fi
  ci_used=$(printf '%s\n' "$ci_out" | sed -n 's/^used=//p')
  ci_release=$(printf '%s\n' "$ci_out" | sed -n 's/^release=//p')
  say "image: $1 ($ci_used bytes, sha256 $(sha256_of "$1")${ci_release:+, device release $ci_release})"
}

#######################################
# Purpose:      A file's sha256, first 16 digits (FreeBSD sha256 or sha256sum).
# Arguments:    $1 - the file.
# Outputs:      The digits on stdout ("?" if neither tool exists).
# Returns:      0.
# Side effects: None.
#######################################
sha256_of() {
  if command -v sha256 >/dev/null 2>&1; then
    sha256 -q "$1" | cut -c1-16
  elif command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | cut -c1-16
  else
    echo "?"
  fi
}

#######################################
# Purpose:      A boot setting from a backup's .config file ("BSB=0xff" or
#               "BSB 0xff").
# Arguments:    $1 - the file; $2 - the name.
# Outputs:      The value (0xNN) on stdout.
# Returns:      0; exits 1 if it is not there.
# Side effects: None.
#######################################
config_value() {
  cv_v=$(sed -n "s/^$2[= ]\\(0x[0-9a-fA-F][0-9a-fA-F]*\\).*/\\1/p" "$1" | head -1)
  [ -n "$cv_v" ] || {
    err "$1 has no $2 value"
    exit 1
  }
  echo "$cv_v"
}

#######################################
# Purpose:      Write an image: back up, erase, write, set the boot settings,
#               verify, start. A dry run shows the steps.
# Arguments:    $1 - the image; $2, $3, $4 - BSB, SBV, EB to set ("keep": as
#               before the erase).
# Outputs:      Progress.
# Returns:      0; exits 1 on a failure.
# Side effects: Stops and restarts LCDproc; erases and writes the panel's flash
#               and boot settings; writes a backup.
#######################################
update_firmware() {
  if sc_dry_run; then
    plan_entry
    note "would change: save the flash and boot settings in $BACKUP_DIR/"
    note "would change: erase the panel's flash, write $1, set BSB $2, SBV $3, EB $4 (keep = as before), verify"
    note "would run: start the panel's firmware and LCDproc again"
    return 0
  fi
  stop_lcdproc
  enter_bootloader
  save_backup
  write_image "$1" "$2" "$3" "$4"
  start_firmware
}

#######################################
# Purpose:      Dry run: what getting into the bootloader would take.
# Arguments:    None (reads PANEL_MODE, PANEL_SERIAL).
# Outputs:      The planned steps.
# Returns:      0; exits 1 if no panel is connected.
# Side effects: None.
#######################################
plan_entry() {
  [ "$PANEL_MODE" != none ] || {
    err "no panel connected (USB 15d9:1133 or its bootloader 03eb:2ffd)"
    exit 1
  }
  pgrep -x LCDd >/dev/null 2>&1 && note "would run: stop LCDproc (LCDd has the panel)"
  case "$PANEL_MODE:$PANEL_SERIAL" in
    bootloader:*) note "the panel is already in its bootloader" ;;
    app:*-dev) note "would run: $DFU boot (development firmware: no jumper needed)" ;;
    *) note "would wait up to 5 min for the PSEN jumper to be fitted and the panel replugged" ;;
  esac
}

#######################################
# Purpose:      Stop LCDproc while it has the panel (pfSense rc script, or
#               systemd's lcdproc service).
# Arguments:    None.
# Outputs:      Progress.
# Returns:      0; exits 1 if LCDd keeps running.
# Side effects: Stops LCDproc; sets LCDPROC_WAS_RUNNING.
#######################################
stop_lcdproc() {
  pgrep -x LCDd >/dev/null 2>&1 || return 0
  LCDPROC_WAS_RUNNING=1
  if [ -x "$RC" ]; then
    sc_change "stop LCDproc" "$RC" stop || true # checked just below
  elif command -v systemctl >/dev/null 2>&1; then
    sc_change "stop LCDproc" systemctl stop lcdproc || true # checked just below
  fi
  sleep 1
  if pgrep -x LCDd >/dev/null 2>&1; then
    err "LCDd is still running and holds the panel; stop it and run this again"
    exit 1
  fi
}

#######################################
# Purpose:      Exit trap: start LCDproc again if this run stopped it.
# Arguments:    None.
# Outputs:      A note.
# Returns:      0.
# Side effects: May start LCDproc.
#######################################
restart_lcdproc() {
  [ "$LCDPROC_WAS_RUNNING" = 1 ] || return 0
  pgrep -x LCDd >/dev/null 2>&1 && return 0
  note "$SC_NAME: starting LCDproc again"
  if [ -x "$RC" ]; then
    "$RC" start </dev/null >>"$SC_LOG" 2>&1 3>&-
  elif command -v systemctl >/dev/null 2>&1; then
    systemctl start lcdproc >>"$SC_LOG" 2>&1 3>&-
  fi
  return 0
}

#######################################
# Purpose:      Get the panel into its bootloader: a development build is
#               asked over USB; any other needs the PSEN jumper and a replug.
# Arguments:    None (reads PANEL_MODE, PANEL_SERIAL).
# Outputs:      Instructions and progress.
# Returns:      0; exits 1 if the bootloader does not appear.
# Side effects: The panel restarts into its bootloader.
#######################################
enter_bootloader() {
  case "$PANEL_MODE:$PANEL_SERIAL" in
    bootloader:*) return 0 ;;
    none:*)
      err "no panel connected (USB 15d9:1133 or its bootloader 03eb:2ffd)"
      exit 1
      ;;
    app:*-dev)
      sc_change "restart the panel into its bootloader" dfu boot || exit 1
      sc_run "waiting for the bootloader" dfu wait boot 15 || exit 1
      ;;
    *) wait_for_jumper ;;
  esac
}

#######################################
# Purpose:      Ask for the PSEN jumper and a replug, and wait for the
#               bootloader (up to 5 minutes).
# Arguments:    None.
# Outputs:      The instructions; the spinner while waiting.
# Returns:      0; exits 1 if it does not appear.
# Side effects: None (the person at the panel does it).
#######################################
wait_for_jumper() {
  say "This panel's firmware cannot be told to restart into its bootloader."
  say "Fit the PSEN jumper inside the panel, then unplug and replug its USB cable."
  if ! sc_run "waiting for the bootloader (PSEN jumper + replug), up to 5 min" dfu wait boot 300; then
    err "the bootloader did not appear: check the jumper and the cable, then run this again"
    exit 1
  fi
}

#######################################
# Purpose:      Save the flash and the boot settings: a dated backup, and the
#               factory backup when it holds the factory firmware (device
#               release below 2.00) and none is kept yet.
# Arguments:    None (reads PANEL_RELEASE, else the dump's descriptor).
# Outputs:      Where the backup went.
# Returns:      0; exits 1 if it cannot be saved (nothing is erased then).
# Side effects: Writes BACKUP_DIR (0700)/flash-DATE.bin and .config (0600); maybe
#               the factory backup.
#######################################
save_backup() {
  sb_file="$BACKUP_DIR/flash-$(date +%Y%m%d-%H%M%S).bin"
  if ! (umask 077 && mkdir -p "$BACKUP_DIR" && chmod 700 "$BACKUP_DIR"); then
    err "cannot create $BACKUP_DIR; nothing was erased"
    exit 1
  fi
  sc_run "read the flash" dfu read "$sb_file" || exit 1
  if ! dfu status | grep -E '^(BSB|SBV|SSB|EB|HSB)=' >"${sb_file%.bin}.config"; then
    err "cannot read the boot settings; nothing was erased"
    exit 1
  fi
  # Owner-only: a factory dump is the vendor's firmware.
  chmod 600 "$sb_file" "${sb_file%.bin}.config"
  say "backup: $sb_file (sha256 $(sha256_of "$sb_file")) and ${sb_file%.bin}.config"
  backup_release "$sb_file"
  case "$BACKUP_RELEASE" in
    0.* | 1.*) keep_factory "$sb_file" ;;
  esac
}

#######################################
# Purpose:      The firmware release a backup holds: the panel's answer if it
#               was running, else the USB descriptor inside the dump (a panel
#               found in its bootloader, e.g. with the PSEN jumper fitted).
# Arguments:    $1 - the backup.
# Outputs:      The release found in the dump, as a message.
# Returns:      0.
# Side effects: Reads the file; sets BACKUP_RELEASE (e.g. 1.00; empty if unknown).
#######################################
backup_release() {
  BACKUP_RELEASE=$PANEL_RELEASE
  if [ -n "$BACKUP_RELEASE" ]; then
    dbg "backup release: $BACKUP_RELEASE (from the running panel)"
    return 0
  fi
  BACKUP_RELEASE=$(dfu check "$1" | sed -n 's/^release=//p')
  dbg "backup release: ${BACKUP_RELEASE:-unknown} (from the descriptor in $1)"
  [ -z "$BACKUP_RELEASE" ] || say "the backup holds firmware with device release $BACKUP_RELEASE"
}

#######################################
# Purpose:      Keep a backup as the factory backup, if there is none yet.
# Arguments:    $1 - the backup.
# Outputs:      A line when it is kept.
# Returns:      0.
# Side effects: Copies the backup and its .config to factory-flash.*.
#######################################
keep_factory() {
  [ -f "$FACTORY" ] && return 0
  if ! cp -p "$1" "$FACTORY" || ! cp -p "${1%.bin}.config" "${FACTORY%.bin}.config"; then
    warn "could not keep $1 as the factory backup; it stays as $1"
    return 0
  fi
  say "kept as the factory backup: $FACTORY (smclcd-flash restore puts it back)"
}

#######################################
# Purpose:      Erase, write, set the boot settings, verify.
# Arguments:    $1 - the image; $2, $3, $4 - BSB, SBV, EB ("keep": as before).
# Outputs:      Progress.
# Returns:      0; exits 1 on a failure (the backup is there to restore).
# Side effects: Erases and writes the panel's flash and boot settings.
#######################################
write_image() {
  wi_bsb=$2
  wi_eb=$4
  [ "$wi_bsb" != keep ] || wi_bsb=$(dfu get BSB | sed 's/^BSB=//')
  [ "$wi_eb" != keep ] || wi_eb=$(dfu get EB | sed 's/^EB=//')
  sc_change "erase the flash" dfu erase || write_failed
  sc_change "write $1" dfu write "$1" || write_failed
  sc_change "set BSB to $wi_bsb" dfu set BSB "$wi_bsb" || write_failed
  sc_change "set SBV to $3" dfu set SBV "$3" || write_failed
  sc_change "set EB to $wi_eb" dfu set EB "$wi_eb" || write_failed
  sc_run "verify the flash" dfu verify "$1" || write_failed
  say "written and verified: $1"
}

#######################################
# Purpose:      A write step failed: say how to recover, and stop.
# Arguments:    None.
# Outputs:      The error.
# Returns:      Does not return (exit 1).
# Side effects: None.
#######################################
write_failed() {
  err "updating the firmware failed; the panel stays in its bootloader. The flash before this run is in $BACKUP_DIR/ (smclcd-flash restore FILE)"
  exit 1
}

#######################################
# Purpose:      Start the firmware and wait for the panel; with the PSEN
#               jumper still fitted it comes back as the bootloader, so ask
#               for the jumper to be removed and the panel replugged.
# Arguments:    None.
# Outputs:      Progress and instructions.
# Returns:      0; exits 1 if the panel does not come back.
# Side effects: The panel restarts.
#######################################
start_firmware() {
  sc_change "start the firmware" dfu start || exit 1
  if ! firmware_started 30; then
    say "The panel is still in its bootloader: remove the PSEN jumper (if fitted), then unplug"
    say "and replug its USB cable."
    sc_run "waiting for the panel (jumper removed + replug), up to 5 min" dfu wait app 300 || {
      err "the panel did not come back; remove the jumper and replug it"
      exit 1
    }
  fi
  read_panel
  say "panel back: device release $PANEL_RELEASE, serial \"$PANEL_SERIAL\""
}

#######################################
# Purpose:      Wait for the panel's firmware to show up after a start. Not
#               showing up is expected with the PSEN jumper still fitted, so
#               it is not an error: the caller asks for the jumper then.
# Arguments:    $1 - seconds to wait.
# Outputs:      A spinner while waiting.
# Returns:      0 if the firmware runs, 1 if the panel is not back in time.
# Side effects: USB access (reads only).
#######################################
firmware_started() {
  fs_left=$1
  sc_spin_start "waiting for the panel's firmware, up to ${1}s"
  while [ "$fs_left" -gt 0 ]; do
    fs_mode=$(dfu status 2>/dev/null | sed -n 's/^mode=//p') # mode=none is normal while it restarts
    if [ "$fs_mode" = app ]; then
      sc_spin_stop
      return 0
    fi
    sleep 1
    fs_left=$((fs_left - 1))
  done
  sc_spin_stop
  dbg "firmware not running after ${1}s (last mode: ${fs_mode:-none})"
  return 1
}

main "$@"
