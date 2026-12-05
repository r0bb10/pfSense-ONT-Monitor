<?php

if (PHP_SAPI !== 'cli') {
	exit(1);
}
require_once(__DIR__ . '/ont-monitor.inc');
require_once(__DIR__ . '/ont-monitor-telnet.inc');

function ont_monitor_poll($settings) {
	$body = '';
	$status = 'listener_down';
	$curl = curl_init('http://' . $settings['host'] . ':9108/metrics');
	$options = [
		CURLOPT_NOPROXY => '*',
		CURLOPT_CONNECTTIMEOUT_MS => 1000,
		CURLOPT_TIMEOUT_MS => 2000,
		CURLOPT_WRITEFUNCTION => static function ($curl, $chunk) use (&$body) {
			if (strlen($body) + strlen($chunk) > 32768) {
				return 0;
			}
			$body .= $chunk;
			return strlen($chunk);
		},
	];
	if ($settings['source_address'] !== '') {
		$options[CURLOPT_INTERFACE] = $settings['source_address'];
	}
	curl_setopt_array($curl, $options);
	$ok = curl_exec($curl);
	$error = curl_errno($curl);
	$http = curl_getinfo($curl, CURLINFO_RESPONSE_CODE);
	if ($ok && $http === 200) {
		$sample = ont_monitor_decode_sample($body);
		if ($sample !== null) {
			return ['healthy', $sample];
		}
	}
	// libcurl's CURLE_INTERFACE_FAILED is missing from some ext/curl builds.
	if ($error === 45) {
		return ['source_unavailable', null];
	}
	if ($error !== CURLE_COULDNT_CONNECT && $error !== CURLE_OPERATION_TIMEDOUT) {
		$status = 'invalid_response';
	} elseif ($http !== 0 || curl_getinfo($curl, CURLINFO_CONNECT_TIME) > 0) {
		$status = 'invalid_response';
	}
	return [$status, null];
}

function ont_monitor_decode_sample($body) {
	$data = json_decode($body, false, 16, JSON_BIGINT_AS_STRING);
	if (($data->schema_version ?? null) !== 1) {
		return null;
	}
	foreach (['device', 'gpon', 'optics', 'ethernet', 'counters', 'olt', 'provisioning'] as $section) {
		if (!property_exists($data, $section) ||
		    (!is_object($data->$section) &&
		     (!in_array($section, ['olt', 'provisioning'], true) || $data->$section !== null))) {
			return null;
		}
	}
	$uptime = $data->device->uptime_seconds ?? null;
	$state = $data->gpon->state ?? null;
	if (!property_exists($data->device, 'uptime_seconds') || !property_exists($data->gpon, 'state') ||
	    ($uptime !== null && (!is_int($uptime) || $uptime < 0)) ||
	    ($state !== null && (!is_string($state) || !preg_match('/\AO[1-7]\z/', $state)))) {
		return null;
	}
	foreach ([$data->gpon->los ?? null, $data->ethernet->link_up ?? null] as $flag) {
		if ($flag !== null && !is_bool($flag)) {
			return null;
		}
	}
	foreach (['rx_power_dbm', 'tx_power_dbm', 'temperature_c', 'voltage_v', 'bias_ma'] as $field) {
		$value = $data->optics->$field ?? null;
		if ($value !== null && ((!is_int($value) && !is_float($value)) || !is_finite($value))) {
			return null;
		}
	}
	if (isset($data->ethernet->speed_mbps) &&
	    (!is_int($data->ethernet->speed_mbps) || $data->ethernet->speed_mbps <= 0)) {
		return null;
	}
	foreach ([
		'linux_eth0' => ['rx_errors', 'tx_errors', 'rx_bytes', 'tx_bytes'],
		'ethernet_port' => ['rx_bytes', 'tx_bytes', 'rx_packets', 'tx_packets'],
	] as $group => $fields) {
		$counters = $data->counters->$group ?? null;
		if ($counters !== null && !is_object($counters)) {
			return null;
		}
		foreach ($fields as $field) {
			$value = $counters->$field ?? null;
			if ($value !== null && !(is_int($value) && $value >= 0) &&
			    !(is_string($value) && preg_match('/\A[0-9]{1,20}\z/', $value))) {
				return null;
			}
		}
	}
	return json_decode($body, true, 16, JSON_BIGINT_AS_STRING);
}

function ont_monitor_ethernet_rates($sample, $previous) {
	$boot = $sample['device']['boot_id'] ?? null;
	$start = $previous['device']['uptime_seconds'] ?? null;
	$end = $sample['device']['uptime_seconds'] ?? null;
	if (!is_string($boot) || $boot === '' || $boot !== ($previous['device']['boot_id'] ?? null) ||
	    ($sample['ethernet']['link_up'] ?? null) !== true ||
	    ($previous['ethernet']['link_up'] ?? null) !== true ||
	    !is_int($start) || !is_int($end) || $end <= $start ||
	    $end - $start > 2 * ONT_MONITOR_POLL_SECONDS) {
		return null;
	}

	$rates = [];
	// Physical port directions are relative to the ONT.
	foreach (['download_mbps' => 'tx_bytes', 'upload_mbps' => 'rx_bytes'] as $rate => $field) {
		$before = $previous['counters']['ethernet_port'][$field] ?? null;
		$after = $sample['counters']['ethernet_port'][$field] ?? null;
		if (!is_int($before) || !is_int($after) || $before < 0 || $after < $before) {
			return null;
		}
		$rates[$rate] = ($after - $before) * 8 / (($end - $start) * 1000000);
	}
	return $rates;
}

function ont_monitor_write_state($state) {
	$temp = ONT_MONITOR_STATE . '.tmp';
	$encoded = json_encode($state, JSON_INVALID_UTF8_SUBSTITUTE);
	if ($encoded === false || file_put_contents($temp, $encoded) !== strlen($encoded) ||
	    !rename($temp, ONT_MONITOR_STATE)) {
		throw new RuntimeException('Unable to publish worker snapshot.');
	}
}

function ont_monitor_log_sample(&$state, $sample) {
	$old = $state['sample'] ?? [];
	foreach ([
		'GPON state' => [$old['gpon']['state'] ?? null, $sample['gpon']['state'] ?? null],
		'Ethernet carrier' => [$old['ethernet']['link_up'] ?? null, $sample['ethernet']['link_up'] ?? null],
		'Ethernet speed (Mbps)' => [$old['ethernet']['speed_mbps'] ?? null, $sample['ethernet']['speed_mbps'] ?? null],
	] as $label => [$before, $after]) {
		if ($before !== $after) {
			ont_monitor_log("$label: " . json_encode($before) . ' -> ' . json_encode($after));
		}
	}
	$errors = [$sample['counters']['linux_eth0']['rx_errors'] ?? null, $sample['counters']['linux_eth0']['tx_errors'] ?? null];
	$previous = [$old['counters']['linux_eth0']['rx_errors'] ?? null, $old['counters']['linux_eth0']['tx_errors'] ?? null];
	if ($errors !== $previous && ((int)$errors[0] > 0 || (int)$errors[1] > 0) &&
	    time() - ($state['errors_logged_at'] ?? 0) >= 300) {
		ont_monitor_log("Linux eth0 errors: RX {$errors[0]}, TX {$errors[1]}", LOG_WARNING);
		$state['errors_logged_at'] = time();
	} elseif ($errors === [0, 0] && ((int)$previous[0] > 0 || (int)$previous[1] > 0)) {
		ont_monitor_log('Linux eth0 errors cleared.');
		unset($state['errors_logged_at']);
	}
}

function ont_monitor_worker($settings) {
	$lock = fopen(dirname(ONT_MONITOR_STATE) . '/worker.lock', 'c');
	if (!$lock || !flock($lock, LOCK_EX | LOCK_NB)) {
		return;
	}
	$state = ont_monitor_snapshot();
	$target = $settings['host'] . ' via ' . $settings['source_address'];
	if (($state['target'] ?? '') !== $target) {
		$state = ['target' => $target];
	}
	$failures = 0;
	$retry_at = 0;
	$recovery_delay = 10;
	$waiting_for_recovery = false;
	while (true) {
		[$health, $sample] = ont_monitor_poll($settings);
		$now = time();
		$interval = ONT_MONITOR_POLL_SECONDS;
		$state['ethernet_rates'] = $sample !== null && ($state['health'] ?? null) === 'healthy'
			? ont_monitor_ethernet_rates($sample, $state['sample'] ?? null) : null;
		if ($sample !== null) {
			ont_monitor_log_sample($state, $sample);
			$state['sample'] = $sample;
			$state['sample_at'] = $now;
			$failures = $retry_at = 0;
			$recovery_delay = 10;
			if ($waiting_for_recovery) {
				ont_monitor_log('Exporter recovery verified with a valid sample.');
				$waiting_for_recovery = false;
			}
		} elseif ($health === 'listener_down') {
			++$failures;
			if ($failures >= 2 && hrtime(true) >= $retry_at) {
				$result = ont_monitor_recover($settings);
				$waiting_for_recovery = $waiting_for_recovery || $result === 'starting';
				$health = $result;
				$retry_at = hrtime(true) + $recovery_delay * 1000000000;
				$recovery_delay = min($recovery_delay * 2, 60);
				$interval = $result === 'starting' ? 1 : min($recovery_delay, 30);
			} elseif ($failures > 2) {
				$health = $state['health'] ?? $health;
			}
		} else {
			$failures = 0;
			if ($health === 'source_unavailable') {
				$interval = 15;
			}
		}
		if (($state['health'] ?? null) !== $health) {
			ont_monitor_log('Exporter: ' . $health);
		}
		$state['health'] = $health;
		$state['checked_at'] = time();
		ont_monitor_write_state($state);
		if ($sample !== null) {
			ont_monitor_apply_controls($settings, $state);
		}
		sleep($interval);
	}
}

if (realpath($_SERVER['SCRIPT_FILENAME']) === __FILE__) {
	if (!function_exists('curl_init')) {
		ont_monitor_log('PHP cURL support is unavailable.', LOG_ERR);
		exit(1);
	}
	ont_monitor_worker(ont_monitor_settings());
}
