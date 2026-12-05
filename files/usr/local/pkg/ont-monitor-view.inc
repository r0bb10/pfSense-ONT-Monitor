<?php

function ont_monitor_tabs($active) {
	$tabs = [
		[gettext('Status'), $active === 'status', '/ont-monitor/status.php'],
		[gettext('Settings'), $active === 'settings', '/ont-monitor/settings.php'],
	];
	display_top_tabs($tabs);
}

function ont_monitor_uptime($seconds) {
	if (!is_int($seconds) || $seconds < 0) {
		return null;
	}
	if ($seconds < 60) {
		return sprintf(gettext('%d s'), $seconds);
	}

	$parts = [];
	foreach ([86400 => gettext('%d d'), 3600 => gettext('%d h'), 60 => gettext('%d min')] as $unit => $format) {
		$count = intdiv($seconds, $unit);
		if ($count > 0) {
			$parts[] = sprintf($format, $count);
			$seconds %= $unit;
		}
	}
	return implode(' ', $parts);
}

function ont_monitor_laser_panel($optics) {
	$gauges = [
		[gettext('RX power'), $optics['rx_power_dbm'] ?? null, -32, 0, -27, -8],
		[gettext('TX power'), $optics['tx_power_dbm'] ?? null, -2, 8, 0.5, 5],
	];
	?>
	<section class="panel panel-default ont-laser">
		<div class="panel-heading"><h2 class="panel-title"><?=gettext('Laser')?></h2></div>
		<div class="panel-body ont-laser-body">
			<?php foreach ($gauges as [$label, $reading, $min, $max, $bandMin, $bandMax]):
				$value = (is_int($reading) || is_float($reading)) && is_finite($reading) ? $reading : null;
				$span = $max - $min;
				$bandStart = 100 * ($bandMin - $min) / $span;
				$bandEnd = 100 * ($bandMax - $min) / $span;
				$tick = $value === null ? null : 100 * (min($max, max($min, $value)) - $min) / $span;
			?>
				<div class="ont-laser-gauge">
					<div class="ont-laser-reading">
						<strong><?=ont_monitor_escape($label)?></strong>
						<span class="ont-laser-value"><?=($value > 0 ? '+' : '') . ont_monitor_value($value, ' dBm')?></span>
					</div>
					<span class="sr-only"><?=ont_monitor_escape(sprintf(gettext('Class B+ reference: %s to %s dBm.'), $bandMin, $bandMax))?></span>
					<div class="ont-laser-scale" aria-hidden="true" style="--band-start: <?=$bandStart?>%; --band-end: <?=$bandEnd?>%;">
						<div class="ont-laser-track">
							<span class="ont-laser-band"></span>
							<?php if ($tick !== null): ?>
								<span class="ont-laser-tick" style="left: <?=$tick?>%;"></span>
							<?php endif; ?>
						</div>
						<div class="ont-laser-labels">
							<span><?=$min?></span>
							<span class="ont-laser-band-start"><?=$bandMin > 0 ? '+' : ''?><?=$bandMin?></span>
							<span class="ont-laser-band-end"><?=$bandMax > 0 ? '+' : ''?><?=$bandMax?></span>
							<span><?=$max > 0 ? '+' : ''?><?=$max?></span>
						</div>
					</div>
				</div>
			<?php endforeach; ?>
		</div>
	</section>
	<?php
}

function ont_monitor_status_panels($snapshot) {
	$data = $snapshot['sample'];
	$live = $snapshot['stale'] ? [] : ($data ?? []);
	$gpon = $live['gpon'] ?? [];
	$states = ['O1', 'O2', 'O3', 'O4', 'O5', 'O6', 'O7'];
	$current = array_search($gpon['state'] ?? null, $states, true);
	$los = ($gpon['los'] ?? null) === true;
	$confirmed = !$los && $current !== false && $current < 5
		? $current + ($current === 4 ? 1 : 0) : 0;
	$ethernet = $live['ethernet'] ?? [];
	$link = ont_monitor_ethernet_label($live);
	$duplex = match ($ethernet['duplex'] ?? null) {
		'full' => gettext('Full duplex'),
		'half' => gettext('Half duplex'),
		default => null,
	};
	if (($ethernet['link_up'] ?? null) === true && $duplex !== null) {
		$link .= ' · ' . $duplex;
	}
	$flow = ($ethernet['link_up'] ?? null) === true ? match ($ethernet['flow_control'] ?? null) {
		'symmetric' => gettext('RX + TX'),
		'off' => gettext('Off'),
		default => null,
	} : null;
	// ONT port TX goes toward the router; port RX comes from it.
	$port = $live['counters']['ethernet_port'] ?? [];
	$downloaded = $port['tx_bytes'] ?? null;
	$uploaded = $port['rx_bytes'] ?? null;

	$system = $live['system'] ?? [];
	$cpu = $system['cpu'] ?? [];
	$available = $cpu['cores_available'] ?? null;
	$present = $cpu['cores_present'] ?? null;
	$cores = is_int($available) && is_int($present) && $available >= 0 && $available <= $present && $present > 0
		? sprintf(gettext('%1$d of %2$d online'), $available, $present) : null;
	$load = $cpu['load_average'] ?? [];
	$load_label = isset($load['1m'], $load['5m'], $load['15m'])
		? sprintf('%.2f / %.2f / %.2f', $load['1m'], $load['5m'], $load['15m']) : null;
	$memory = $system['memory'] ?? [];
	$ram = isset($memory['used_bytes'], $memory['total_bytes']) &&
		is_int($memory['used_bytes']) && is_int($memory['total_bytes'])
		? sprintf(gettext('%.1f / %.1f MiB used'), $memory['used_bytes'] / 1048576, $memory['total_bytes'] / 1048576) : null;

	$sections = [
		gettext('Device') => [
			[gettext('Model'), $data['device']['model'] ?? null, ''],
			[gettext('Firmware'), $data['device']['software'] ?? null, ''],
			[gettext('Uptime'), ont_monitor_uptime($data['device']['uptime_seconds'] ?? null), ''],
			[gettext('CPU cores'), $cores, '', true],
			[gettext('CPU usage'), $cpu['utilization_percent'] ?? null, '%', true],
			[gettext('Load (1 / 5 / 15 min)'), $load_label, '', true],
			[gettext('RAM'), $ram, '', true],
		],
		gettext('Ethernet') => [
			[gettext('Link'), $link, '', true],
			[gettext('Flow control'), $flow, '', true],
			[gettext('MAC'), $data['ethernet']['mac'] ?? null, ''],
			[gettext('Linux eth0 RX errors'), $data['counters']['linux_eth0']['rx_errors'] ?? null, ''],
			[gettext('Linux eth0 TX errors'), $data['counters']['linux_eth0']['tx_errors'] ?? null, ''],
			[gettext('Downloaded'), ont_monitor_traffic_gb($downloaded), ' GB', true],
			[gettext('Uploaded'), ont_monitor_traffic_gb($uploaded), ' GB', true],
		],
		gettext('Optics') => [
			[gettext('Temperature'), $data['optics']['temperature_c'] ?? null, ' °C'],
			[gettext('Supply voltage'), $data['optics']['voltage_v'] ?? null, ' V'],
			[gettext('Laser bias'), $data['optics']['bias_ma'] ?? null, ' mA'],
		],
	];
	?>
	<section class="panel panel-default ont-activation">
		<div class="panel-heading">
			<h2 class="panel-title"><?=gettext('GPON activation')?>
				<small class="ont-activation-unavailable"<?=$current !== false ? ' hidden' : ''?>>
					<?=gettext('Unavailable')?>
				</small>
				<?php if ($current === false && $los): ?>
					<small class="ont-activation-los text-danger"><?=gettext('Loss of signal')?></small>
				<?php endif; ?>
			</h2>
		</div>
		<div class="panel-body">
			<ol class="ont-activation-stages" role="list">
				<?php foreach ($states as $index => $code):
					$active = $index === $current;
					$name = match ($code) {
						'O6' => gettext('Recovery'),
						'O7' => gettext('Emergency'),
						default => ont_monitor_gpon_label($code),
					};
					$tone = match (true) {
						$index < $confirmed => ' is-confirmed',
						$active && $code === 'O7' => ' is-emergency',
						$active => ' is-pending',
						default => '',
					};
					$link = match (true) {
						$index + 1 < $confirmed => ' link-confirmed',
						$index < 5 && $index + 1 === $current => ' link-pending',
						default => '',
					};
				?>
					<li class="ont-activation-stage<?=$tone . $link?>"<?=$active ? ' aria-current="step"' : ''?>>
						<span class="ont-activation-circle"><?=$code?></span>
						<span class="ont-activation-name"><?=ont_monitor_escape($name)?>
							<?php if ($active && $los): ?>
								<span class="ont-activation-los text-danger"><?=gettext('Loss of signal')?></span>
							<?php endif; ?>
						</span>
					</li>
				<?php endforeach; ?>
			</ol>
		</div>
	</section>
	<?php ont_monitor_laser_panel($live['optics'] ?? []); ?>
	<div class="row">
		<?php foreach ($sections as $heading => $rows): ?>
			<div class="col-md-4">
				<section class="panel panel-default">
					<div class="panel-heading"><h2 class="panel-title"><?=ont_monitor_escape($heading)?></h2></div>
					<table class="table table-condensed table-striped">
						<tbody>
						<?php foreach ($rows as $row):
							[$label, $value, $unit] = $row;
						?>
							<tr><th scope="row"><?=ont_monitor_escape($label)?></th><td<?=($row[3] ?? false) ? ' class="ont-monitor-live-value"' : ''?>><?=ont_monitor_value($value, $unit)?></td></tr>
						<?php endforeach; ?>
						</tbody>
					</table>
				</section>
			</div>
		<?php endforeach; ?>
	</div>
	<?php
}

function ont_monitor_overview() {
?>
<div id="ont-monitor-panels">
	<?php ont_monitor_status_panels(ont_monitor_fetch()); ?>
</div>
<script>
async function refreshOntMonitor() {
	try {
		const response = await fetch('/ont-monitor/status.php?panels=1', {cache: 'no-store'});
		if (!response.ok || response.redirected) {
			throw new Error('ONT Monitor refresh failed');
		}
		document.getElementById('ont-monitor-panels').innerHTML = await response.text();
	} catch (error) {
		const activation = document.querySelector('.ont-activation');
		for (const stage of activation.querySelectorAll('.ont-activation-stage')) {
			stage.className = 'ont-activation-stage';
			stage.removeAttribute('aria-current');
		}
		activation.querySelector('.ont-activation-los')?.remove();
		activation.querySelector('.ont-activation-unavailable').hidden = false;
		for (const value of document.querySelectorAll('.ont-laser-value, .ont-monitor-live-value')) {
			value.textContent = '—';
		}
		for (const tick of document.querySelectorAll('.ont-laser-tick')) {
			tick.remove();
		}
		console.warn(error);
	} finally {
		setTimeout(refreshOntMonitor, <?=ONT_MONITOR_POLL_SECONDS * 1000?>);
	}
}
setTimeout(refreshOntMonitor, <?=ONT_MONITOR_POLL_SECONDS * 1000?>);
</script>
<?php
}
