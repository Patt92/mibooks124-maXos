# Background services

The image builder disables selected background jobs that depend on unavailable Apple hardware
or consume CPU time during login. Review the settings before building if you use iCloud,
Siri, Photos or other affected services.

## Base policy and profile overrides

The base policy uses two lists, `IDLE_DAEMONS` (system LaunchDaemons) and `IDLE_AGENTS` (per-user LaunchAgents) in `malum-xlate/build_nvme_image.py`. Both are launchd labels.

- **New images:** `build_nvme_image.py` writes the labels into launchd's disabled overrides when it builds the image: `disabled.plist` for daemons, `disabled.501.plist` for the first user's agents. Nothing else is needed.
- **Running installs:** `scripts/malum-quiet.sh` reads the same two tuples out of `build_nvme_image.py` and runs `launchctl disable system/<label>` / `launchctl disable gui/<uid>/<label>`. Use it on an image built before the lists existed or changed, or with `--undo` to re-enable them for an A/B benchmark.

For a new image, add release-specific labels to `services.disabled` in the
[build profile](../INSTALL.md#build-profile). The image builder adds matching labels to the base
policy and reports missing ones. An empty list leaves the base policy in place.
`malum-quiet.sh` only handles the base policy. It does not import profile overrides or save
changes from a running installation back to the profile.

To change the base policy, edit `IDLE_DAEMONS` / `IDLE_AGENTS`; `tests/test_malum_quiet.py` checks that the script targets exactly those lists.

## Usage

Copy the repo's `scripts/` and `malum-xlate/` (or pass `--source <path to build_nvme_image.py>`) to the device, then:

```sh
./scripts/malum-quiet.sh --list            # labels, domain, and which plist declares each
./scripts/malum-quiet.sh --dry-run         # print the launchctl commands only
sudo ./scripts/malum-quiet.sh              # disable everything in the lists
sudo ./scripts/malum-quiet.sh --only com.apple.rapportd,com.apple.parsecd
sudo ./scripts/malum-quiet.sh --undo       # re-enable everything in the lists
sudo ./scripts/malum-quiet.sh --uid 502    # agents for another console user (default: auto, else 501)
```

Overrides are persistent (`/var/db/com.apple.xpc.launchd/disabled.*.plist`). Reboot, or log out and back in for agents, for running instances to stop.

## Protected services

The script refuses any label that matches its denylist, even if it appears in the lists, and exits non-zero before calling `launchctl`:

- **Display, session, init, logging, Spotlight:** WindowServer, loginwindow, launchd, logd, mds, mds_stores, mdworker, Dock, Finder, SystemUIServer, cfprefsd, distnoted, UserEventAgent, notifyd, fseventsd, diskarbitrationd, coreaudiod, powerd, thermald, watchdogd, kernelmanagerd, kextd, syspolicyd
- **Networking:** configd, mDNSResponder, networkd, netbiosd, discoveryd, airportd, wifid, WiFiAgent, symptomsd, nehelper, nesessionmanager, racoon, bootpd, dhcpd, IPConfiguration, sshd
- **Auth and keychain:** opendirectoryd, securityd, secd, SecurityAgent, authd, authorizationhost, trustd, akd, ctkd, usermanagerd, coreauthd, accountsd, tccd, amfid, endpointsecurityd, sandboxd

## Choosing additional services

Check the effective profile first. The example already includes labels for services such as
`com.apple.photoanalysisd`. Measure CPU use under the same workload
before and after each change. Use the plist's `Label` in `/System/Library/LaunchDaemons` or
`/System/Library/LaunchAgents`. An on-demand XPC process such as `VTDecoderXPCService`
has no standalone launchd label to add.
