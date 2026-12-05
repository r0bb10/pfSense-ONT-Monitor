# ZTE F6005 V3 ONT binaries

`metrics` and `hardware` are user-space programs for TIM firmware `V3.0.10P2N6`.

## Build and install

With Zig 0.15.2, GNU Make, and binutils:

```sh
make -C ont
sh ont/check-abi.sh build/ont/metrics build/ont/hardware
```

Transfer both binaries to `/Plugin`, verify the transfer, and set their modes to `700`. pfSense starts `metrics` on demand at the configured management IP. To start it manually, run `/Plugin/metrics <management-ip>`; the default bind address is `192.168.1.1`. Verify `http://<management-ip>:9108/metrics`. Keep HTTP and Telnet on a trusted management network: both are plaintext, and HTTP has no authentication.

`/Plugin/hardware cpu1 status` and `/Plugin/hardware flowcontrol status` read the current state. Use pfSense Settings to apply hardware changes. Changing PHY PAUSE advertisement can interrupt Ethernet and PPPoE.

## Telemetry

`/metrics` returns indented schema `1` JSON. Unavailable readings are `null`.

| Group | Source and interpretation |
|---|---|
| `device` | Model from stock `DevInfo`; firmware from `/etc/zte_ver_num`. Boot ID stays stable across exporter restarts. |
| `system` | Kernel release and present/online CPU counts from procfs and sysfs. CPU utilization uses successive `/proc/stat` samples and needs an unchanged set of online cores. RAM is Linux-usable memory in bytes; used RAM is `MemTotal − MemAvailable`. |
| `gpon` | `/dev/gpondrv_dev` operations 17 (activation) and 27 (LOS). O5 means operational. |
| `optics` | `/dev/optical_dev` operation 14. Raw units: 0.1 µW, 1/256 °C, 100 µV, and 2 µA. Zero power words and RX during LOS are unavailable. `laser_driver` remains `null` pending automatic detection. |
| `ethernet` | Switch link operation 22. Flow control is read through the locked hardware helper every five seconds while up: `symmetric`, `off`, or `null` when unconfirmed. |
| `counters` | FEC, downstream/upstream TC, and selected GEM use native GPON operations 14, 54/55, and 13. Ethernet hardware totals use switch operation 58, logical port 0: ONT TX is download toward the router; RX is upload. Linux `eth0` totals do not account for all hardware forwarding. Counters may reset or wrap. |
| `olt` | Locally cached OLT-G record (class 131), read at most once per minute in O5 without LOS. Raw IDs and firmware hex are retained. The firmware decoder accepts padded ASCII; unknown formats return `null` for the decoded version. No OMCI messages are sent to the OLT. |
| `provisioning` | Stock shared database views `GEMPORT` and `TCONT`. Reports GEM mappings and assigned T-CONTs during O5 without LOS. If `cspd` replaces its shared segment, restart the exporter to reattach. |

Native driver and database reads are gated on the tested firmware version. Hardware offsets and validation checks live next to the corresponding reads in the C source.
