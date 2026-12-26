# Time (NTP) and local names (mDNS / Bonjour)

Malum has no driver for a real-time clock, so macOS starts with a wrong date until it reaches a time server.
[malum-time-mdns.sh](../scripts/malum-time-mdns.sh) sets that up and gives the machine a `.local` name. New disk images already
have network time turned on (`build_nvme_image.py --ntp-server`, off with `--no-ntp`).

What the script does once `en0` has an address:

1. Enables `timed`, sets the time server and steps the clock once with `sntp -sS`.
2. Runs `networksetup -detectnewhardware` so configd manages `en0`.
3. Enables mDNSResponder and clears `NoMulticastAdvertisements`.
4. Sets `ComputerName`, `LocalHostName` and `HostName` (`--hostname`, or `malum` if none is set).

```bash
bash scripts/malum-time-mdns.sh --status                              # read only, no root
bash scripts/malum-time-mdns.sh --dry-run --hostname malum            # show the steps
sudo bash scripts/malum-time-mdns.sh --apply --hostname malum
sudo bash scripts/malum-time-mdns.sh --install-daemon --hostname malum   # at every start
sudo bash scripts/malum-time-mdns.sh --uninstall-daemon
```

Check from another machine on the same network: `dns-sd -G v4v6 malum.local` or `ping malum.local`.
