<?php

// Keep transcripts (which can include credentials) out of logs and the cache.
function ont_monitor_telnet_wait($stream, $pattern, $deadline) {
	$buffer = '';
	while (($left = $deadline - hrtime(true)) > 0) {
		$read = [$stream];
		$write = $except = null;
		$ready = @stream_select($read, $write, $except, intdiv($left, 1000000000), intdiv($left % 1000000000, 1000));
		if ($ready !== 1) {
			return null;
		}
		$chunk = fread($stream, 4096);
		if ($chunk === false || $chunk === '') {
			return null;
		}
		$buffer = substr($buffer . str_replace("\r", '', $chunk), -8192);
		if (preg_match($pattern, $buffer, $match)) {
			return $match[1] ?? '';
		}
	}
	return null;
}

function ont_monitor_telnet($settings, $command) {
	// script supplies the real Telnet client with a pseudo-terminal.
	$argv = [
		'/usr/bin/timeout', '-k', '1', '16', '/usr/bin/script', '-q', '/dev/null',
		'/usr/bin/telnet',
	];
	if ($settings['source_address'] !== '') {
		array_push($argv, '-s', $settings['source_address']);
	}
	$argv[] = $settings['host'];
	$process = @proc_open($argv, [['pipe', 'r'], ['pipe', 'w'], ['redirect', 1]], $pipes, null, ['TERM' => 'vt100']);
	if (!is_resource($process)) {
		return 'telnet_unavailable';
	}
	$deadline = hrtime(true) + 14000000000;
	$marker = 'ont_monitor_' . bin2hex(random_bytes(6));
	$logged_in = false;
	try {
		if (ont_monitor_telnet_wait($pipes[1], '/login:\h*$/i', $deadline) === null) {
			return 'management_unreachable';
		}
		$steps = [
			['root', '/password:\h*$/i'],
			[$settings['telnet_password'], '~^/ #\h*$~m'],
			[$command . '; printf "\\n%s:%s\\n" ' . $marker . ' "$?"',
			    '/^' . $marker . ':([0-9]+)$/m'],
		];
		foreach ($steps as $index => [$line, $expect]) {
			if (@fwrite($pipes[0], $line . "\r") !== strlen($line) + 1) {
				return 'telnet_failed';
			}
			$result = ont_monitor_telnet_wait($pipes[1], $expect, $deadline);
			if ($result === null) {
				return $index === 2 ? 'command_unconfirmed' : 'login_failed';
			}
			if ($index === 1) {
				$logged_in = true;
			}
		}
		return (int)$result;
	} finally {
		if ($logged_in) {
			@fwrite($pipes[0], "exit\r");
		}
		fclose($pipes[0]);
		fclose($pipes[1]);
		proc_close($process);
	}
}

function ont_monitor_recover($settings) {
	$command = <<<'SH'
		if grep -Eiq '[[:xdigit:]]+:2394[[:space:]]+[[:xdigit:]]+:[[:xdigit:]]+[[:space:]]+0A[[:space:]]' /proc/net/tcp /proc/net/tcp6 2>/dev/null; then exit 10; fi;
		test -x /Plugin/metrics || exit 11;
		for p in /proc/[0-9]*/exe; do test "$p" -ef /Plugin/metrics && exit 10; done;
		trap '' HUP; /Plugin/metrics BIND_IP </dev/null >/dev/null 2>&1 &
	SH;
	$command = str_replace('BIND_IP', escapeshellarg($settings['host']), $command);
	$result = ont_monitor_telnet($settings, 'sh -c ' . escapeshellarg(str_replace("\n", ' ', $command)));
	return match ($result) {
		0 => 'starting',
		10 => 'listener_already_present',
		11 => 'binary_missing',
		default => is_string($result) ? $result : 'start_failed',
	};
}

function ont_monitor_hardware($settings, $boot, $control, $action, $background = false) {
	$guard = '[ "$(cat /proc/sys/kernel/random/boot_id)" = ' . escapeshellarg($boot) . ' ] || exit 12; ' .
		'test -x /Plugin/hardware || exit 11; ';
	$command = '/Plugin/hardware ' . escapeshellarg($control) . ' ' . escapeshellarg($action);
	if ($background) {
		$command = 'trap "" HUP; ' . $command . ' </dev/null >/dev/null 2>&1 &';
	}
	return ont_monitor_telnet($settings, 'sh -c ' . escapeshellarg($guard . $command));
}

function ont_monitor_sync_cpu1($settings, $boot, &$state) {
	$enabled = !empty($settings['cpu1']);
	$previous = $state['control_results']['cpu1'] ?? [];
	if (($previous['boot_id'] ?? null) === $boot &&
	    ($previous['desired_online'] ?? null) === $enabled &&
	    ($previous['check_after'] ?? 0) > time()) {
		return;
	}

	$result = ont_monitor_hardware($settings, $boot, 'cpu1', $enabled ? 'online' : 'offline');
	$status = match ($result) {
		0 => $enabled ? 'online' : 'offline',
		11 => 'helper_missing',
		12 => 'device_changed',
		default => is_string($result) ? $result : 'control_failed',
	};
	$state['control_results']['cpu1'] = [
		'boot_id' => $boot,
		'desired_online' => $enabled,
		'status' => $status,
		'check_after' => time() + 60,
	];
	ont_monitor_write_state($state);
	if (($previous['status'] ?? null) !== $status) {
		ont_monitor_log("cpu1: $status");
	}
}

function ont_monitor_apply_controls($settings, &$state) {
	$boot = $state['sample']['device']['boot_id'] ?? null;
	if (!is_string($boot) || !preg_match('/\A[0-9a-f-]{36}\z/', $boot) ||
	    ($state['sample']['device']['software'] ?? null) !== 'V3.0.10P2N6') {
		return;
	}
	ont_monitor_sync_cpu1($settings, $boot, $state);

	$enabled = !empty($settings['flow_control']);
	$previous = $state['control_results']['flow_control'] ?? [];
	if (($previous['boot_id'] ?? null) === $boot) {
		// Older cache entries only existed for the enabled setting.
		$same_setting = ($previous['desired_enabled'] ?? true) === $enabled;
		$verify_at = $previous['verify_at'] ?? null;
		if ($verify_at !== null && time() < $verify_at) {
			return;
		}
		if ($same_setting && $verify_at !== null) {
			$result = ont_monitor_hardware($settings, $boot, 'flowcontrol', $enabled ? 'verify' : 'verify-restored');
			$status = match ($result) {
				0 => $enabled ? 'enabled' : 'disabled',
				11 => 'helper_missing',
				12 => 'device_changed',
				default => $enabled ? 'negotiation_unconfirmed' : 'restore_unconfirmed',
			};
			unset($previous['verify_at']);
			$previous['status'] = $status;
			$state['control_results']['flow_control'] = $previous;
			ont_monitor_write_state($state);
			ont_monitor_log("flow_control: $status");
		}
		if ($same_setting) {
			return;
		}
	}
	// Record before sending the command: a link bounce may cut the session
	// before acknowledgement. Exporter recovery must not retry a write.
	$state['control_results']['flow_control'] = [
		'boot_id' => $boot,
		'desired_enabled' => $enabled,
		'status' => 'awaiting_verification',
		'verify_at' => time() + 10,
	];
	ont_monitor_write_state($state);
	$result = ont_monitor_hardware($settings, $boot, 'flowcontrol', $enabled ? 'enable' : 'restore', true);
	$status = 'awaiting_verification';
	if ($result !== 0 && $result !== 'command_unconfirmed') {
		$status = match ($result) {
			11 => 'helper_missing',
			12 => 'device_changed',
			default => is_string($result) ? $result : 'control_failed',
		};
		$state['control_results']['flow_control']['status'] = $status;
		unset($state['control_results']['flow_control']['verify_at']);
	}
	ont_monitor_write_state($state);
	ont_monitor_log("flow_control: $status");
}
