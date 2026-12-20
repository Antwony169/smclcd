# Stand-ins for the system commands devd/smclcd-attach runs, for
# tests/test-smclcd-attach.sh. Shell functions win over PATH, so the helper's
# fixed PATH does not bypass them. Sourced by each test case; W (the test's
# scratch directory) must be set first.
#
# Every call is appended to $W/calls. Behaviour is set with files in W:
#   usb.drivers   the kernel driver seen by each show_ifdrv call, one per line
#                 (line N for call N; empty or missing: no driver)
#   fail.chown    chown fails (as for a read-only or vanished node)
#   fail.detach   usbconfig detach_kernel_driver fails
# Users that exist: nobody.
#
# Not run directly: no shebang, no options.

#######################################
# Purpose:      Stand-in for chown(8).
# Arguments:    $@ - as chown.
# Outputs:      An error on stderr if W/fail.chown exists.
# Returns:      0, or 1 if W/fail.chown exists.
# Side effects: Appends the call to W/calls.
#######################################
chown() {
  echo "chown $*" >>"$W/calls"
  if [ -e "$W/fail.chown" ]; then
    echo "chown: $2: Operation not permitted" >&2
    return 1
  fi
  return 0
}

#######################################
# Purpose:      Stand-in for chmod(1).
# Arguments:    $@ - as chmod.
# Outputs:      None.
# Returns:      0.
# Side effects: Appends the call to W/calls.
#######################################
chmod() {
  echo "chmod $*" >>"$W/calls"
}

#######################################
# Purpose:      Stand-in for logger(1).
# Arguments:    $@ - as logger.
# Outputs:      None.
# Returns:      0.
# Side effects: Appends the call to W/calls.
#######################################
logger() {
  echo "logger $*" >>"$W/calls"
}

#######################################
# Purpose:      Stand-in for sleep(1): the detach loop runs without waiting.
# Arguments:    $1 - ignored.
# Outputs:      None.
# Returns:      0.
# Side effects: None.
#######################################
sleep() {
  return 0
}

#######################################
# Purpose:      Stand-in for id(1): "id -u USER" knows only nobody; any other
#               use goes to the real id.
# Arguments:    $@ - as id.
# Outputs:      The uid, or an error on stderr.
# Returns:      0, or 1 for an unknown user.
# Side effects: None.
#######################################
id() {
  if [ "${1:-}" != -u ] || [ -z "${2:-}" ]; then
    command id "$@"
    return
  fi
  if [ "$2" = nobody ]; then
    echo 65534
    return 0
  fi
  echo "id: $2: no such user" >&2
  return 1
}

#######################################
# Purpose:      Stand-in for usbconfig(8): show_ifdrv and detach_kernel_driver.
# Arguments:    $@ - as usbconfig ("-d DEV -i 0 COMMAND").
# Outputs:      show_ifdrv: lines in the real format (pfSense CE 2.7.2, FreeBSD 14.0).
# Returns:      0, or 1 for a failed detach.
# Side effects: Appends the call to W/calls; counts show_ifdrv calls in W/usb.n.
#######################################
usbconfig() {
  echo "usbconfig $*" >>"$W/calls"
  case "$*" in
    *show_ifdrv) stub_show_ifdrv "$2" ;;
    *detach_kernel_driver) stub_detach ;;
  esac
}

#######################################
# Purpose:      show_ifdrv: the device line, then the interface's driver line
#               if W/usb.drivers names one for this call.
# Arguments:    $1 - the device (ugenB.D).
# Outputs:      The lines on stdout.
# Returns:      0.
# Side effects: Updates the call counter W/usb.n.
#######################################
stub_show_ifdrv() {
  st_n=$(cat "$W/usb.n" 2>/dev/null || echo 0)
  st_n=$((st_n + 1))
  echo "$st_n" >"$W/usb.n"
  st_drv=$(sed -n "${st_n}p" "$W/usb.drivers" 2>/dev/null)
  echo "$1: <smclcd project smclcd for Supermicro LCD> at usbus0, cfg=0 md=HOST spd=FULL (12Mbps) pwr=ON (100mA)"
  if [ -n "$st_drv" ]; then
    echo "$1.0: $st_drv: <smclcd project smclcd for Supermicro LCD, class 0/0, rev 1.10/1.00, addr 2>"
  fi
}

#######################################
# Purpose:      detach_kernel_driver: succeeds unless W/fail.detach exists.
# Arguments:    None.
# Outputs:      An error on stderr when failing.
# Returns:      0, or 1 if W/fail.detach exists.
# Side effects: None.
#######################################
stub_detach() {
  if [ -e "$W/fail.detach" ]; then
    echo "usbconfig: could not detach kernel driver: Device busy" >&2
    return 1
  fi
  return 0
}
