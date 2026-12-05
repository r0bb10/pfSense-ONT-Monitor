<?php

require_once('guiconfig.inc');

if (isset($_GET['ajax']) || isset($_GET['panels'])) {
	require __DIR__ . '/ont-monitor/status.php';
}
header('Location: /ont-monitor/status.php');
exit;
