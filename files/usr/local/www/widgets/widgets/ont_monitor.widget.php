<?php

require_once('guiconfig.inc');
require_once('ont-monitor.inc');

if (isset($_POST['widgetkey']) || isset($_GET['widgetkey'])) {
	$requested_widgetkey = $_POST['widgetkey'] ?? $_GET['widgetkey'];
	[$widget_name, $widget_id] = array_pad(explode('-', is_string($requested_widgetkey) ? $requested_widgetkey : '', 2), 2, null);
	if ($widget_name === basename(__FILE__, '.widget.php') && is_numericint($widget_id)) {
		$widgetkey = $requested_widgetkey;
	} else {
		print gettext('Invalid Widget Key');
		exit;
	}
}

if (!isset($widgetkey)) {
	print gettext('Missing Widget Key');
	exit;
}

function ont_monitor_widget_content() {
	$snapshot = ont_monitor_fetch();
	$data = $snapshot['stale'] ? null : $snapshot['sample'];
	$device = $data['device'] ?? [];
	$olt = $data['olt'] ?? [];

	$state = $data['gpon']['state'] ?? null;
	$icon = match ($state) {
		'O5' => 'fa-arrow-up text-success',
		'O6', 'O7' => 'fa-arrow-down text-danger',
		default => 'fa-arrow-right text-warning',
	};
	$gpon = $state === null
		? '<span class="sr-only">' . ont_monitor_escape(gettext('ONT readings unavailable')) . '</span>—<br>&nbsp;'
		: '<i class="fa ' . $icon . '" aria-hidden="true"></i> '
			. ont_monitor_value($state) . '<br>' . ont_monitor_escape(ont_monitor_gpon_label($state));
	$rx_errors = $data['counters']['linux_eth0']['rx_errors'] ?? null;
	$tx_errors = $data['counters']['linux_eth0']['tx_errors'] ?? null;
	$has_errors = (is_numeric($rx_errors) && (int)$rx_errors > 0) || (is_numeric($tx_errors) && (int)$tx_errors > 0);
	$error_class = $has_errors ? ' text-danger' : '';

	$rates = $data === null ? [] : ($snapshot['ethernet_rates'] ?? []);
	$download = $rates['download_mbps'] ?? null;
	$upload = $rates['upload_mbps'] ?? null;
	$port = $data['counters']['ethernet_port'] ?? [];
	$downloaded = $port['tx_bytes'] ?? null;
	$uploaded = $port['rx_bytes'] ?? null;
	$totals = sprintf(gettext('Downloaded %s · Uploaded %s'),
		ont_monitor_value(ont_monitor_traffic_gb($downloaded), ' GB'),
		ont_monitor_value(ont_monitor_traffic_gb($uploaded), ' GB'));

	return '<tr>'
		. '<td colspan="2" class="text-center"><strong>ONT:</strong> '
		. ont_monitor_value($device['model'] ?? null) . '</td>'
		. '<td colspan="2" class="text-center"><strong>OLT:</strong> '
		. ont_monitor_value($olt['vendor_name'] ?? $olt['vendor_id'] ?? null) . '</td>'
		. '</tr><tr>'
		. '<th class="text-center">' . gettext('GPON') . '</th><th class="text-center">' . gettext('Optics') . '</th><th class="text-center">' . gettext('Traffic') . '</th><th class="text-center">' . gettext('Errors') . '</th>'
		. '</tr><tr>'
		. '<td class="text-center">' . $gpon . '</td>'
		. '<td class="text-center"><strong>RX</strong> ' . ont_monitor_value($data['optics']['rx_power_dbm'] ?? null, ' dBm') . '<br><strong>TX</strong> ' . ont_monitor_value($data['optics']['tx_power_dbm'] ?? null, ' dBm') . '</td>'
		. '<td class="text-center">'
		. '<span title="' . ont_monitor_escape(gettext('Download')) . '">↓ '
		. ont_monitor_value(is_numeric($download) ? sprintf('%.2f', $download) : null, ' Mb/s') . '</span><br>'
		. '<span title="' . ont_monitor_escape(gettext('Upload')) . '">↑ '
		. ont_monitor_value(is_numeric($upload) ? sprintf('%.2f', $upload) : null, ' Mb/s') . '</span></td>'
		. '<td class="text-center' . $error_class . '"><strong>RX</strong> ' . ont_monitor_value($rx_errors) . '<br><strong>TX</strong> ' . ont_monitor_value($tx_errors) . '</td>'
		. '</tr><tr><td colspan="4" class="text-center text-muted">' . ont_monitor_escape($totals) . '</td></tr>';
}

if (isset($_POST['ajax'])) {
	header('Cache-Control: no-store');
	print ont_monitor_widget_content();
	exit;
}

?>
<div class="table-responsive">
	<table class="table table-striped table-hover table-condensed" style="table-layout: fixed;">
		<tbody id="<?=ont_monitor_escape($widgetkey)?>">
			<?=ont_monitor_widget_content()?>
		</tbody>
	</table>
</div>

<script type="text/javascript">
events.push(function() {
	function ontMonitorCallback(response) {
		const widget = document.getElementById(<?=json_encode($widgetkey, JSON_HEX_TAG)?>);
		if (widget) {
			widget.innerHTML = response;
		}
	}

	register_ajax({
		name: 'ont_monitor',
		url: '/widgets/widgets/ont_monitor.widget.php',
		callback: ontMonitorCallback,
		parms: {
			ajax: 'ajax',
			widgetkey: <?=json_encode($widgetkey, JSON_HEX_TAG)?>
		},
		freq: <?=ONT_MONITOR_POLL_SECONDS?>
	});
});
</script>
