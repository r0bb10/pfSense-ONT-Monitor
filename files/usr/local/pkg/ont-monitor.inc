<?php

require_once('functions.inc');
require_once('globals.inc');

const ONT_MONITOR_CONFIG = 'installedpackages/ontmonitor/config/0';
const ONT_MONITOR_STATE = '/var/run/ont-monitor/state.json';
const ONT_MONITOR_RC = '/usr/local/etc/rc.d/ont_monitor';
const ONT_MONITOR_POLL_SECONDS = 5;
const ONT_MONITOR_OPTIONS = [
	'cpu1' => false,
	'flow_control' => false,
	'host' => '192.168.1.1',
	'source_address' => '',
	'telnet_password' => 'Zte521',
];

function ont_monitor_install() {
	// pfSense adds menu entries on install but keeps sections removed by upgrades.
	$menus = config_get_path('installedpackages/menu', []);
	foreach ($menus as $index => $menu) {
		if (($menu['configfile'] ?? '') === 'ont-monitor.xml' &&
		    (($menu['section'] ?? '') !== 'Services' ||
		     ($menu['url'] ?? '') !== '/ont-monitor/status.php')) {
			config_del_path("installedpackages/menu/$index");
		}
	}

	$old = (array)config_get_path(ONT_MONITOR_CONFIG, []);
	$options = array_intersect_key($old, ONT_MONITOR_OPTIONS);
	if ($old !== $options) {
		config_set_path(ONT_MONITOR_CONFIG, $options);
	}
}

function ont_monitor_resync() {
	mwexec(ONT_MONITOR_RC . ' restart', false, true);
}

function ont_monitor_deinstall() {
	mwexec(ONT_MONITOR_RC . ' stop', true, true);
	@unlink(ONT_MONITOR_STATE);
	config_del_path('installedpackages/ontmonitor');
	write_config('Removed ONT Monitor package configuration.');
}

function ont_monitor_settings() {
	$saved = (array)config_get_path(ONT_MONITOR_CONFIG, []);
	$settings = array_replace(ONT_MONITOR_OPTIONS, array_intersect_key($saved, ONT_MONITOR_OPTIONS));
	foreach (['host', 'source_address'] as $key) {
		if (!filter_var($settings[$key], FILTER_VALIDATE_IP, FILTER_FLAG_IPV4)) {
			$settings[$key] = ONT_MONITOR_OPTIONS[$key];
		}
	}
	if (!ont_monitor_valid_telnet_password($settings['telnet_password'])) {
		$settings['telnet_password'] = ONT_MONITOR_OPTIONS['telnet_password'];
	}
	return $settings;
}

function ont_monitor_valid_telnet_password($password) {
	return is_string($password) && trim($password, ' ') !== '' && strlen($password) <= 128 &&
		preg_match('/\A[^\x00-\x1f\x7f]+\z/u', $password) === 1;
}

function ont_monitor_log($message, $priority = LOG_NOTICE) {
	syslog($priority, 'ONT Monitor: ' . $message);
}

function ont_monitor_escape($value) {
	return htmlspecialchars((string)$value, ENT_QUOTES | ENT_SUBSTITUTE, 'UTF-8');
}

function ont_monitor_snapshot() {
	$state = json_decode((string)@file_get_contents(ONT_MONITOR_STATE), true);
	return is_array($state) ? $state : [];
}

function ont_monitor_fetch() {
	$state = ont_monitor_snapshot();
	$age = isset($state['sample_at']) ? max(0, time() - $state['sample_at']) : null;
	$health = $state['health'] ?? 'waiting';
	if (time() - ($state['checked_at'] ?? time()) > 75) {
		$health = 'worker_stale';
	} elseif ($health === 'healthy' && $age > 2 * ONT_MONITOR_POLL_SECONDS) {
		$health = 'sample_stale';
	}
	return [
		'health' => $health,
		'age_seconds' => $age,
		'stale' => $health !== 'healthy',
		'sample' => $state['sample'] ?? null,
		'ethernet_rates' => $health === 'healthy' ? ($state['ethernet_rates'] ?? null) : null,
		'controls' => $state['control_results'] ?? [],
	];
}

function ont_monitor_value($value, $unit = '') {
	if (is_bool($value)) {
		return $value ? gettext('Yes') : gettext('No');
	}
	return is_scalar($value) && $value !== '' ? ont_monitor_escape($value) . $unit : '—';
}

function ont_monitor_traffic_gb($bytes) {
	return is_numeric($bytes) ? sprintf('%.2f', $bytes / 1000000000) : null;
}

function ont_monitor_ethernet_label($sample) {
	$ethernet = $sample['ethernet'] ?? [];
	return match ($ethernet['link_up'] ?? null) {
		true => isset($ethernet['speed_mbps']) && is_int($ethernet['speed_mbps'])
			? sprintf(gettext('Up · %d Mbps'), $ethernet['speed_mbps']) : gettext('Up'),
		false => gettext('Down'),
		default => gettext('Unavailable'),
	};
}

function ont_monitor_gpon_label($state) {
	return match ($state) {
		'O1' => gettext('Initial'),
		'O2' => gettext('Standby'),
		'O3' => gettext('Serial number'),
		'O4' => gettext('Ranging'),
		'O5' => gettext('Operational'),
		'O6' => gettext('POPUP'),
		'O7' => gettext('Emergency stop'),
		default => gettext('Unavailable'),
	};
}
