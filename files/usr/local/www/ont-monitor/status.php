<?php

require_once('guiconfig.inc');
require_once('ont-monitor.inc');
require_once('ont-monitor-view.inc');

header('Cache-Control: no-store');
if (isset($_GET['ajax'])) {
	header('Content-Type: application/json');
	echo json_encode(ont_monitor_fetch(), JSON_INVALID_UTF8_SUBSTITUTE);
	exit;
}
if (isset($_GET['panels'])) {
	ont_monitor_status_panels(ont_monitor_fetch());
	exit;
}

$shortcut_section = 'ont_monitor';
$pgtitle = [gettext('Services'), gettext('ONT Monitor'), gettext('Status')];
include('head.inc');
?>
<link rel="stylesheet" href="/ont-monitor/status.css?v=<?=filemtime(__DIR__ . '/status.css')?>">
<?php
ont_monitor_tabs('status');
ont_monitor_overview();
include('foot.inc');
