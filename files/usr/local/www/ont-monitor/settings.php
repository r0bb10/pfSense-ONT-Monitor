<?php

require_once('guiconfig.inc');
require_once('ont-monitor.inc');
require_once('ont-monitor-view.inc');

$settings = ont_monitor_settings();
$input_errors = [];
if (($_SERVER['REQUEST_METHOD'] ?? '') === 'POST') {
	$options = $settings;
	foreach (['cpu1', 'flow_control'] as $key) {
		$options[$key] = ($_POST[$key] ?? null) === 'on' ? 'on' : false;
	}
	foreach (['host' => gettext('ONT IPv4 address'), 'source_address' => gettext('pfSense source IPv4 address')] as $key => $label) {
		$value = $_POST[$key] ?? $settings[$key];
		$value = is_string($value) ? trim($value) : null;
		if ($value === '' || filter_var($value, FILTER_VALIDATE_IP, FILTER_FLAG_IPV4)) {
			$options[$key] = $value === '' ? ONT_MONITOR_OPTIONS[$key] : $value;
		} else {
			$input_errors[] = sprintf(gettext('%s must be a valid IPv4 address.'), $label);
		}
	}
	$password = $_POST['telnet_password'] ?? '';
	if ($password !== '') {
		if (ont_monitor_valid_telnet_password($password)) {
			$options['telnet_password'] = $password;
		} else {
			$input_errors[] = gettext('Enter a nonblank Telnet password of up to 128 bytes with no control characters.');
		}
	}
	if (!$input_errors && $settings !== $options) {
		config_set_path(ONT_MONITOR_CONFIG, array_diff_assoc($options, ONT_MONITOR_OPTIONS));
		if (!is_array(write_config('ONT Monitor: changed settings'))) {
			$input_errors[] = gettext('Unable to save ONT Monitor settings.');
		} else {
			ont_monitor_resync();
		}
	}
	if (!$input_errors) {
		header('Location: /ont-monitor/settings.php', true, 303);
		exit;
	}
}

$shortcut_section = 'ont_monitor';
$pgtitle = [gettext('Services'), gettext('ONT Monitor'), gettext('Settings')];
include('head.inc');
ont_monitor_tabs('settings');

if ($input_errors) {
	print_input_errors($input_errors);
}

$form = new Form();
$form->setAction('/ont-monitor/settings.php');
$section = new Form_Section(gettext('Optional ONT settings'));
$section->addInput(new Form_Checkbox(
	'cpu1',
	gettext('CPU1'),
	gettext('Enable CPU1'),
	!empty($settings['cpu1']),
	'on'
))->setHelp(gettext('Requires /Plugin/hardware. Keep CPU1 online when enabled and offline when disabled. The monitor verifies the applied state.'));
$section->addInput(new Form_Checkbox(
	'flow_control',
	gettext('Ethernet flow control'),
	gettext('Enable Ethernet flow control'),
	!empty($settings['flow_control']),
	'on'
))->setHelp(gettext('Requires /Plugin/hardware. Clearing this setting restores the stock MAC and PHY PAUSE settings. Either change can restart Ethernet autonegotiation and interrupt PPPoE.'));
$form->add($section);

$advanced = new Form_Section(gettext('Advanced'), 'ont-monitor-advanced',
	COLLAPSIBLE | ($input_errors ? 0 : SEC_CLOSED));
$advanced->addInput(new Form_Input('host', gettext('ONT IPv4 address'), 'text', $options['host'] ?? $settings['host'],
	['placeholder' => ONT_MONITOR_OPTIONS['host']]));
$advanced->addInput(new Form_Input('source_address', gettext('pfSense source IPv4 address'), 'text',
	$options['source_address'] ?? $settings['source_address']))
	->setHelp(gettext('Optional. Use the management address assigned to the pfSense interface facing the ONT. Leave blank to use normal routing.'));
$advanced->addInput(new Form_Input('telnet_password', gettext('Telnet password'), 'password', '',
	['autocomplete' => 'new-password', 'maxlength' => 128]))
	->setHelp(gettext('Password for the ONT root login, used for recovery and hardware controls. Leave blank to keep the current password.'));
$form->add($advanced);
print($form);
include('foot.inc');
