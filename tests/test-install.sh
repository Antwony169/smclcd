#!/bin/sh
# Tests for install.sh (bin/ or pfsense/) as a production script: with no flag
# it applies (whatever RUN_ENV says), --dry-run previews, --execute is still
# accepted, --help shows none of the troubleshooting options; and it installs
# from a private copy of the bundle whose checksums were checked in that copy.
#
# Usage: tests/test-install.sh [shell]     (default: sh; run as an ordinary user)
# The script's functions are loaded without its last line (main "$@"); only
# parse_args and stage_bundle run, against a scratch bundle. Nothing on the
# machine is touched apart from the private /tmp/smclcd-stage.* folders the
# checks create and remove.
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
  echo "== install.sh under: $SH ($(command -v "$SH"))"
  t_modes
  t_help
  t_stage_good
  t_stage_tampered
  t_stage_bad_name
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
      echo "test-install: unknown option '$1' (see --help)" >&2
      exit 2
      ;;
  esac
  SH=${1:-sh}
}

#######################################
# Purpose:      The script's functions without its main call, and a scratch bundle
#               with a SHA256SUMS like the bundle's.
# Arguments:    None.
# Outputs:      An error if the script is missing or changed shape.
# Returns:      0; exits 2 if it cannot run.
# Side effects: Creates the work directory (W); sets the exit trap, SCRIPT, fails.
#######################################
setup() {
  fails=0
  here=$(cd "$(dirname "$0")/.." && pwd)
  SCRIPT="$here/bin/install.sh"
  [ -f "$SCRIPT" ] || SCRIPT="$here/pfsense/install.sh"
  [ -f "$SCRIPT" ] || {
    echo "test-install: ERROR: install.sh not found" >&2
    exit 2
  }
  if [ "$(tail -n 1 "$SCRIPT")" != 'main "$@"' ]; then
    echo "test-install: ERROR: the last line of $SCRIPT is not: main \"\$@\"" >&2
    exit 2
  fi
  W=$(mktemp -d "${TMPDIR:-/tmp}/installtest.XXXXXX") || exit 2
  trap 'rm -rf "$W"' EXIT
  sed '$d' "$SCRIPT" >"$W/install-lib.sh"
  mkdir "$W/bundle"
  for f in smclcd.so smclcd.conf smclcd-attach; do
    echo "content of $f" >"$W/bundle/$f"
  done
  (cd "$W/bundle" && sum_files smclcd.so smclcd.conf smclcd-attach >SHA256SUMS)
  echo "not listed" >"$W/bundle/extra"
}

#######################################
# Purpose:      SHA-256 lines ("sum  name") for files in the current directory.
# Arguments:    $@ - the file names.
# Outputs:      One line per file on stdout.
# Returns:      0.
# Side effects: None.
#######################################
sum_files() {
  for sf_file; do
    if command -v sha256 >/dev/null; then
      printf '%s  %s\n' "$(sha256 -q "$sf_file")" "$sf_file"
    else
      sha256sum "$sf_file"
    fi
  done
}

pass() { echo "  ok    $1"; }
bad() {
  echo "  FAIL  $1"
  fails=$((fails + 1))
}

#######################################
# Purpose:      Run some of the script's functions in a fresh shell.
# Arguments:    $1 - the shell commands to run after loading the functions.
# Outputs:      None (stdout, stderr and status go to W/run.*).
# Returns:      0.
# Side effects: Runs the script's functions.
#######################################
run_case() {
  {
    echo ". '$W/install-lib.sh'"
    # FreeBSD's sha256 on Linux, for the checksum step.
    echo "command -v sha256 >/dev/null || sha256() { sha256sum \"\$2\" | cut -d' ' -f1; }"
    echo "$1"
  } >"$W/case.sh"
  (
    export RUN_ENV=development
    cd "$W" && "$SH" "$W/case.sh" >"$W/run.out" 2>"$W/run.err"
    echo $? >"$W/run.rc"
  )
}

#######################################
# Purpose:      The mode parse_args chooses for a command line.
# Arguments:    $@ - the command line.
# Outputs:      "MODE DRY_RUN" on stdout, e.g. "install 0".
# Returns:      0.
# Side effects: Runs parse_args in a fresh shell.
#######################################
mode_of() {
  run_case "parse_args $*; echo \"\$MODE \$SC_DRY_RUN\""
  cat "$W/run.out"
}

#######################################
# Test: no flag applies (RUN_ENV development is ignored); --dry-run previews;
# --execute is accepted; --uninstall applies unless --dry-run is given.
# Arguments: None. Outputs: ok/FAIL lines. Returns: 0. Side effects: none.
#######################################
t_modes() {
  for tm_case in ":install 0" "--dry-run:check 1" "--check:check 1" "--execute:install 0" \
    "--uninstall:uninstall 0" "--uninstall --dry-run:uninstall 1"; do
    tm_args=${tm_case%%:*}
    tm_want=${tm_case#*:}
    tm_got=$(mode_of "$tm_args")
    if [ "$tm_got" = "$tm_want" ]; then
      pass "'${tm_args:-no flag}' -> $tm_want (MODE, dry run)"
    else
      bad "'${tm_args:-no flag}' -> '$tm_got', want '$tm_want'"
    fi
  done
}

#######################################
# Test: --help shows usage, --dry-run and --uninstall; none of the troubleshooting
# options and no licence lines.
# Arguments: None. Outputs: ok/FAIL lines. Returns: 0. Side effects: runs the script.
#######################################
t_help() {
  "$SH" "$SCRIPT" --help >"$W/help.out" 2>&1
  if grep -q -- '--dry-run' "$W/help.out" && grep -q -- '--uninstall' "$W/help.out" \
    && ! grep -qE -- '--(debug|trace|execute|log-dir|check)' "$W/help.out" \
    && ! grep -qE 'SPDX|Copyright' "$W/help.out"; then
    pass "--help: --dry-run and --uninstall only, no licence lines"
  else
    bad "--help ($(grep -E -- '--[a-z]|SPDX|Copyright' "$W/help.out" | tr '\n' ' '))"
  fi
}

#######################################
# Test: stage_bundle copies the listed files into a new private folder, checks
# them there and points BUNDLE at it; an unlisted file is not copied.
# Arguments: None. Outputs: ok/FAIL lines. Returns: 0. Side effects: a stage folder,
# removed here.
#######################################
t_stage_good() {
  run_case "BUNDLE='$W/bundle'; WORK=''; stage_bundle >/dev/null; echo \"\$BUNDLE\"; ls -ld \"\$BUNDLE\" | cut -c1-10; ls \"\$BUNDLE\""
  tg_dir=$(sed -n 1p "$W/run.out")
  if [ "$(cat "$W/run.rc")" = 0 ] && [ "$tg_dir" != "$W/bundle" ] \
    && [ "$(sed -n 2p "$W/run.out")" = "drwx------" ] \
    && [ "$(sed -n '3,$p' "$W/run.out" | tr '\n' ' ')" = "SHA256SUMS smclcd-attach smclcd.conf smclcd.so " ]; then
    pass "stage: listed files only, in a new 0700 folder; BUNDLE points there"
  else
    bad "stage (rc $(cat "$W/run.rc"); $(tr '\n' ' ' <"$W/run.out"); $(tail -2 "$W/run.err"))"
  fi
  case "$tg_dir" in /tmp/smclcd-stage.*) rm -rf "$tg_dir" ;; esac
}

#######################################
# Test: a file that does not match SHA256SUMS stops the run.
# Arguments: None. Outputs: ok/FAIL lines. Returns: 0. Side effects: edits and
# restores a scratch bundle file.
#######################################
t_stage_tampered() {
  cp "$W/bundle/smclcd.so" "$W/smclcd.so.orig"
  echo "edited" >>"$W/bundle/smclcd.so"
  run_case "BUNDLE='$W/bundle'; WORK=''; trap 'rm -rf \"\$WORK\"' EXIT; stage_bundle"
  if [ "$(cat "$W/run.rc")" = 1 ] && grep -q "checksum mismatch for smclcd.so" "$W/run.err"; then
    pass "stage: an edited file stops the run"
  else
    bad "stage: an edited file stops the run (rc $(cat "$W/run.rc"); $(tail -2 "$W/run.err"))"
  fi
  mv "$W/smclcd.so.orig" "$W/bundle/smclcd.so"
}

#######################################
# Test: a name with a path in SHA256SUMS stops the run before anything is copied
# outside the stage folder.
# Arguments: None. Outputs: ok/FAIL lines. Returns: 0. Side effects: edits and
# restores the scratch SHA256SUMS.
#######################################
t_stage_bad_name() {
  # sub/SHA256SUMS names ../escape, a real file with the right sum: only the name
  # check can stop it being copied to the stage folder's parent (/tmp).
  mkdir "$W/bundle/sub"
  echo "x" >"$W/bundle/escape"
  (cd "$W/bundle" && sum_files escape) | sed 's|escape$|../escape|' >"$W/bundle/sub/SHA256SUMS"
  run_case "BUNDLE='$W/bundle/sub'; WORK=''; trap 'rm -rf \"\$WORK\"' EXIT; stage_bundle"
  if [ "$(cat "$W/run.rc")" = 1 ] && grep -q "unexpected file name in SHA256SUMS" "$W/run.err"; then
    pass "stage: a path in SHA256SUMS stops the run"
  else
    bad "stage: a path in SHA256SUMS stops the run (rc $(cat "$W/run.rc"); $(tail -2 "$W/run.err"))"
  fi
  rm -rf "$W/bundle/sub" "$W/bundle/escape"
}

main "$@"
