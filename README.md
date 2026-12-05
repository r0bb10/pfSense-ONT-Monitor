# pfSense ONT Monitor

Native telemetry for the ZTE F6005 V3 (TIM `V3.0.10P2N6`) and a pfSense CE 2.8.x package. One background worker polls the ONT and shares readings with the dashboard widget and Status page.

## Features

- The ONT serves `/metrics` on port `9108` with firmware, uptime, GPON state, LOS, optics, Ethernet link, ecc ecc.
- pfSense polls every five seconds when healthy. It uses Telnet for recovery or optional controls. When the port stays down, it checks for an existing listener or process on the ONT before starting `/Plugin/metrics`, then verifies the JSON.
- CPU1 and MAC + PHY Ethernet flow control are independent opt-ins, both off by default. A PHY change restarts autonegotiation and can interrupt PPPoE.

## Install

1. Build and install the two ONT binaries, or download them from a release. See the [ONT build and install guide](ont/README.md).
2. Configure an address in the ONT management subnet on the pfSense interface facing the ONT, such as `192.168.1.2/24` for the default ONT address. The collector does not depend on WAN or PPPoE status.
3. Build the package or install the one in releases on pfSense with `/usr/local/sbin/pkg-static add /path/to/package.pkg`.
4. Open **Services > ONT Monitor > Settings > Advanced** if the ONT address or Telnet password differs from the defaults (`192.168.1.1` and the stock Hack GPON root password). If pfSense needs to bind to a specific management address, set the optional source IPv4 address there.

**Services > ONT Monitor** opens **Status**. The **Settings** tab contains the two optional controls. Add **ONT Monitor** from the Dashboard widget selector.
