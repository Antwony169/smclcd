<?php
declare(ticks=1);	/* lets --trace record every statement of this file */
/*
 * Manage the smclcd GUI patch through pfSense's System Patches package,
 * storing it exactly as the GUI's patch editor does.
 *
 * Usage (as root on pfSense):
 *   php systempatches.php [--debug] [--trace] add <patch-file>   add (or update) the entry, Auto Apply on
 *   php systempatches.php [--debug] [--trace] apply              test, then apply
 *   php systempatches.php [--debug] [--trace] revert             test, then revert
 *   php systempatches.php [--debug] [--trace] status             show whether it is applied
 *   php systempatches.php [--debug] [--trace] remove             revert if applied, then delete the entry
 *   php systempatches.php [--debug] [--trace] matches <file>     exit 0 if the entry already equals <file>
 *                                                                (current name, same text, Auto Apply on)
 *
 * --debug (or SYSTEMPATCHES_DEBUG=1): step-by-step detail on stderr.
 * --trace: every statement of this script (file:line:function) into a trace file next to the log.
 * Every run writes a new systempatches-YYYYmmdd-HHMMSS-PID.log (DEBUG level) in
 * SYSTEMPATCHES_LOG_DIR (the installer's private log folder), or in the temp
 * directory (/tmp) when run by hand; the path is printed at the start and end.
 * Results go to stdout, messages to stderr.
 * Exit status 0 on success, 1 on any failure (with the reason on stderr and in the log).
 */
/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (c) 2026 Tony Bowers <tony@bowerssystems.net>
 */

/* ---- logging, --debug, --trace: same behaviour as the shell scripts' library ---- */
$DEBUG = in_array('--debug', $argv, true) || getenv('SYSTEMPATCHES_DEBUG') === '1';
$TRACE = in_array('--trace', $argv, true);
$argv = array_values(array_filter($argv, function ($a) { return $a !== '--debug' && $a !== '--trace'; }));
$EXIT_STATUS = 0;
$T0 = time();

/**
 * Create this run's log file.
 *
 * Inputs/Outputs: reads SYSTEMPATCHES_LOG_DIR; returns [path, file handle]; exits 1
 * with an error on stderr if the file cannot be created.
 *
 * Side effects: creates one new file in that folder, or in the temp directory.
 */
function open_log() {
	$name = 'systempatches-' . date('Ymd-His') . '-' . getmypid() . '.log';
	$dir = getenv('SYSTEMPATCHES_LOG_DIR') ?: sys_get_temp_dir();
	$path = rtrim($dir, '/') . "/{$name}";
	/* 'x' (O_CREAT|O_EXCL): a new file only. The name is predictable, and 'a' would
	 * follow a link another user planted there in /tmp. */
	$fh = @fopen($path, 'x');
	if ($fh === false) {
		fwrite(STDERR, "systempatches: ERROR: cannot create a new log file {$path} (it exists, or the folder is not writable)\n");
		exit(1);
	}
	return [$path, $fh];
}
list($LOG, $LOGFH) = open_log();

function logline($level, $msg) {
	global $LOGFH;
	fwrite($LOGFH, date('Y-m-d H:i:s') . " [{$level}] {$msg}\n");
}
function say($msg)  { logline('INFO', $msg); echo $msg, "\n"; }
function note($msg) { logline('INFO', $msg); fwrite(STDERR, "{$msg}\n"); }
function dbg($msg) {
	global $DEBUG;
	logline('DEBUG', $msg);
	if ($DEBUG) {
		fwrite(STDERR, "systempatches: debug: {$msg}\n");
	}
}
function warn($msg) { logline('WARN', $msg); fwrite(STDERR, "systempatches: WARNING: {$msg}\n"); }
function finish($code) {
	global $EXIT_STATUS;
	$EXIT_STATUS = $code;
	exit($code);
}
function fail($msg) {
	logline('ERROR', $msg);
	fwrite(STDERR, "systempatches: ERROR: {$msg}\n");
	finish(1);
}

note("systempatches: log: {$LOG}");
logline('DEBUG', 'started: php ' . implode(' ', $argv) . '; uid '
    . (function_exists('posix_geteuid') ? posix_geteuid() : '?')
    . '; debug=' . (int)$DEBUG . ' trace=' . (int)$TRACE);
dbg(getenv('SYSTEMPATCHES_LOG_DIR') ? 'log folder: given by the caller' : 'log folder: the temp directory (none given)');

$TRACEFILE = null;
$TRACEFH = null;
if ($TRACE) {
	$TRACEFILE = preg_replace('/\.log$/', '.trace', $LOG);
	/* 'x' for the same reason as the log. */
	$TRACEFH = @fopen($TRACEFILE, 'x');
	if ($TRACEFH === false) {
		fail("cannot create a new trace file {$TRACEFILE} (it exists, or the folder is not writable)");
	}
	note("systempatches: trace: {$TRACEFILE}");
	register_tick_function(function () use ($TRACEFH) {
		$bt = debug_backtrace(DEBUG_BACKTRACE_IGNORE_ARGS, 2);
		$fn = $bt[1]['function'] ?? 'main';
		fwrite($TRACEFH, '+ ' . basename($bt[0]['file'] ?? '?') . ':' . ($bt[0]['line'] ?? '?') . ":{$fn}\n");
	});
}

/* End-of-run summary, also after a PHP fatal error (which skips finish()). */
register_shutdown_function(function () {
	global $EXIT_STATUS, $LOG, $TRACEFILE, $T0;
	$e = error_get_last();
	if ($e !== null && in_array($e['type'], [E_ERROR, E_PARSE, E_CORE_ERROR, E_COMPILE_ERROR], true)) {
		logline('ERROR', "PHP fatal error: {$e['message']} in {$e['file']}:{$e['line']}");
		fwrite(STDERR, "systempatches: ERROR: PHP fatal error: {$e['message']} ({$e['file']}:{$e['line']})\n");
		$EXIT_STATUS = 255;
	}
	logline('INFO', "finished, exit status {$EXIT_STATUS}, after " . (time() - $T0) . " s");
	$trace = $TRACEFILE ? " (trace: {$TRACEFILE})" : '';
	fwrite(STDERR, $EXIT_STATUS === 0 ? "systempatches: done. Log: {$LOG}{$trace}\n"
	    : "systempatches: FAILED (exit status {$EXIT_STATUS}). Log: {$LOG}{$trace}\n");
});

require_once("config.inc");
require_once("util.inc");
require_once("patches.inc");

const DESCR = 'LCDproc: smclcd driver';
/*
 * Descriptions earlier versions saved the entry under. An entry with one of
 * these is treated as ours: 'add' rewrites it with the current DESCR, and
 * apply/revert/status/remove find it.
 */
const LEGACY_DESCRS = [
	/* 2026-11-11 to 2026-12-19, renamed with the dropdown label. */
	'LCDproc: Supermicro USB LCD driver',
	'LCDproc: Supermicro USB LCD driver (MCP-210-00007-01)',
	/* A name used when the entry was added by hand in the GUI. */
	'Supermicro USB LCD driver for LCDproc',
];

function is_our_descr($descr) {
	return $descr === DESCR || in_array($descr, LEGACY_DESCRS, true);
}

/*
 * System Patches 2.2.8 (pfSense CE 2.7.0) does not define
 * LOG_PREFIX_PKG_SYSTEMPATCHES; newer versions do. Using the constant
 * unconditionally made 'add' and 'remove' die with a PHP fatal error on 2.7.0
 * (before anything was written). Fall back to the text the package logs with.
 */
$LOG_PREFIX = defined('LOG_PREFIX_PKG_SYSTEMPATCHES') ? LOG_PREFIX_PKG_SYSTEMPATCHES : 'System Patches';
dbg("pfSense " . trim(@file_get_contents('/etc/version')) . ", log prefix '{$LOG_PREFIX}'"
    . (defined('LOG_PREFIX_PKG_SYSTEMPATCHES') ? '' : ' (fallback: package does not define LOG_PREFIX_PKG_SYSTEMPATCHES)'));

/* Fail clearly if the installed System Patches package lacks a function we use. */
foreach (['patch_test_apply', 'patch_test_revert', 'patch_apply', 'patch_revert',
    'patch_add_shellcmd', 'patchlog', 'patch_descr'] as $fn) {
	if (!function_exists($fn)) {
		fail("the installed System Patches package has no {$fn}(); install or update "
		    . "pfSense-pkg-System_Patches");
	}
}

/*
 * The patch list as saved in config.xml, read back from disk. CE 2.7.0 has
 * parse_config(); Plus 26.07 no longer does (calling it there was a fatal
 * error after write_config() had already saved the entry). parse_xml_config()
 * exists on both, so it is the fallback.
 */
function saved_patch_items() {
	global $g;

	if (function_exists('parse_config')) {
		dbg("re-reading config with parse_config(true)");
		$c = parse_config(true);
	} elseif (function_exists('parse_xml_config')) {
		$file = "{$g['conf_path']}/config.xml";
		dbg("re-reading {$file} with parse_xml_config() (no parse_config() on this version)");
		$c = parse_xml_config($file, $g['xml_rootobj']);
	} else {
		fail("cannot re-read the saved configuration: neither parse_config() nor "
		    . "parse_xml_config() exists on this pfSense version");
	}
	$items = $c['installedpackages']['patches']['item'] ?? [];
	dbg("saved config has " . (is_array($items) ? count($items) : 0) . " patch item(s)");
	return is_array($items) ? $items : [];
}

function find_patch() {
	foreach (config_get_path('installedpackages/patches/item', []) as $id => $p) {
		if (is_array($p) && is_our_descr($p['descr'] ?? '')) {
			if ($p['descr'] !== DESCR) {
				dbg("found entry id {$id} under an older description '{$p['descr']}'");
			}
			return [$id, $p];
		}
	}
	return [null, null];
}

function show_detail($patch, $action) {
	/* Re-run as a dry run with full output so the user sees why it failed. */
	$out = ($action == 'apply') ? patch_test_apply($patch, true) : patch_test_revert($patch, true);
	logline('INFO', "dry-run output:\n{$out}");
	fwrite(STDERR, $out . "\n");
}

$cmd = $argv[1] ?? '';
list($id, $patch) = find_patch();
dbg("command '{$cmd}', " . ($patch === null ? "no entry of ours" : "our entry is id {$id} '{$patch['descr']}'"));

switch ($cmd) {
case 'add':
	$file = $argv[2] ?? '';
	if (!is_readable($file)) {
		fail("cannot read patch file '{$file}'");
	}
	$entry = [
		'descr' => DESCR,
		'location' => '',
		'patch' => base64_encode(file_get_contents($file)),
		'pathstrip' => '1',
		'basedir' => '/',
		'ignorewhitespace' => true,
		'autoapply' => true,
		'uniqid' => $patch['uniqid'] ?? uniqid(),
	];
	/*
	 * Replacing the text of a patch that is currently applied would leave
	 * System Patches unable to revert what is on disk. Make the user revert
	 * the old one first.
	 */
	if ($patch !== null && ($patch['patch'] ?? '') !== $entry['patch'] && patch_test_revert($patch)) {
		fail("the existing entry '{$patch['descr']}' is applied and its text differs from '{$file}'; "
		    . "run 'php systempatches.php revert' first, then 'add' and 'apply'");
	}
	dbg(($id === null ? "creating new" : "updating existing (id {$id})") . " entry, uniqid {$entry['uniqid']}, "
	    . strlen($entry['patch']) . " bytes of base64 patch from '{$file}'");

	/*
	 * Read the whole list, change it, write it back. An earlier version
	 * appended with config_set_path('.../item/', ...), which newer pfSense
	 * treats as "append" but pfSense 2.7.0's array_set_path() treats as
	 * "replace item": the entry overwrote the list and came back from
	 * config.xml as loose strings. Anything in the list that is not an
	 * array is such debris (never a valid patch entry) and is dropped.
	 */
	$items = config_get_path('installedpackages/patches/item', []);
	if (!is_array($items)) {
		warn("installedpackages/patches/item was a " . gettype($items) . ", not a list; starting a new list");
		$items = [];
	}
	$clean = [];
	foreach ($items as $k => $p) {
		if (is_array($p)) {
			$clean[] = $p;
		} else {
			warn("dropping non-entry item [{$k}] = " . substr(var_export($p, true), 0, 60));
		}
	}
	$replaced = false;
	foreach ($clean as $i => $p) {
		if (is_our_descr($p['descr'] ?? '')) {
			dbg("replacing entry [{$i}] '{$p['descr']}'");
			$clean[$i] = $entry;
			$replaced = true;
		}
	}
	if (!$replaced) {
		$clean[] = $entry;
	}
	dbg(count($clean) . " patch entr" . (count($clean) == 1 ? "y" : "ies") . " after "
	    . ($replaced ? "replacing" : "appending") . " ours");
	config_set_path('installedpackages/patches/item', $clean);
	write_config("{$LOG_PREFIX}: saved patch " . DESCR);
	dbg("config written");

	/* Re-read what was saved instead of assuming it worked. */
	$id_after = null;
	foreach (saved_patch_items() as $i => $p) {
		if (is_array($p) && ($p['descr'] ?? '') === DESCR && ($p['patch'] ?? '') === $entry['patch']) {
			$id_after = $i;
		}
	}
	if ($id_after === null) {
		fail("the patch entry is not in the saved configuration after write_config(); "
		    . "check Diagnostics > Backup & Restore > Config History and re-run with --debug");
	}
	dbg("verified saved entry at id {$id_after}");
	patch_add_shellcmd();
	say(($id === null ? "added" : "updated") . " patch entry '" . DESCR . "' (uniqid {$entry['uniqid']})");
	break;

case 'apply':
case 'revert':
	if ($patch === null) {
		fail("no patch entry '" . DESCR . "'; run 'add' first");
	}
	$can = ($cmd == 'apply') ? patch_test_apply($patch) : patch_test_revert($patch);
	dbg("dry run for {$cmd}: " . ($can ? "clean" : "would fail"));
	if (!$can) {
		show_detail($patch, $cmd);
		fail("patch cannot be " . ($cmd == 'apply' ? 'applied' : 'reverted') . " cleanly (dry-run output above)");
	}
	$ok = ($cmd == 'apply') ? patch_apply($patch) : patch_revert($patch);
	if (!$ok) {
		fail("{$cmd} failed after a successful dry run");
	}
	patchlog(($cmd == 'apply' ? "Patch applied successfully" : "Patch reverted successfully") . patch_descr($patch));
	say("{$cmd}: OK");
	break;

case 'status':
	if ($patch === null) {
		say("not configured");
		break;
	}
	if (patch_test_revert($patch)) {
		say("applied");
	} elseif (patch_test_apply($patch)) {
		say("not applied (can apply)");
	} else {
		say("UNKNOWN: can neither apply nor revert cleanly");
		finish(1);
	}
	break;

case 'matches':
	/*
	 * Exit 0 if our entry exists under the current name, holds exactly the
	 * text of <patch-file> and has Auto Apply on (so 'add' would change
	 * nothing); 1 otherwise, with the reason. Used by install.sh to avoid
	 * rewriting the configuration on every run.
	 */
	$file = $argv[2] ?? '';
	if (!is_readable($file)) {
		fail("cannot read patch file '{$file}'");
	}
	if ($patch === null) {
		say("different: not configured");
		finish(1);
	}
	$why = [];
	if (($patch['descr'] ?? '') !== DESCR) {
		$why[] = "named '{$patch['descr']}'";
	}
	if (($patch['patch'] ?? '') !== base64_encode(file_get_contents($file))) {
		$why[] = "patch text differs from '{$file}'";
	}
	/* A ticked checkbox is stored as an empty element: present means on. */
	if (!isset($patch['autoapply'])) {
		$why[] = "Auto Apply is off";
	}
	if ($why) {
		say("different: " . implode('; ', $why));
		finish(1);
	}
	say("same");
	break;

case 'remove':
	if ($patch === null) {
		say("not configured");
		break;
	}
	if (patch_test_revert($patch) && !patch_revert($patch)) {
		fail("revert before removal failed");
	}
	dbg("deleting entry id {$id}");
	config_del_path("installedpackages/patches/item/{$id}");
	write_config("{$LOG_PREFIX}: deleted patch " . DESCR);
	say("removed");
	break;

default:
	fail("usage: php systempatches.php [--debug] [--trace] add <patch-file> | apply | revert | status | remove | matches <patch-file>");
}
finish(0);
