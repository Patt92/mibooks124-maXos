#!/usr/bin/perl
# Sets the Bluetooth chip (WCN3998) of the Mi Book S up through /dev/malum-bt: afterwards it speaks plain HCI (H4) at 3.2 MBaud on /dev/cu.BLTH.
# malum-bluetool runs this whenever bluetoothd wants the chip booted. Order and messages: Linux v6.12 drivers/bluetooth/hci_qca.c and btqca.c. The chip's sleep protocol stays off; bluetoothd does not know it.
# malum-bluetooth.pl [--firmware DIR] [--address-file FILE] [--verbose]
use strict; use warnings; use Getopt::Long; use Time::HiRes qw(time sleep);
use constant { FLOW => 0x80044d02, SPEED => 0x80085402, RTS_ON => 0x8004746c, RTS_OFF => 0x8004746b, DRAIN => 0x2000745e, FLUSH => 0x80047410, PUBLISH => 0x20004d01,
    BAUD => 3200000, BAUD_CODE => 17, SEGMENT => 243 };

my ($dir, $address_file, $verbose) = ('/usr/local/malum/bluetooth-firmware', '/usr/local/malum/bluetooth-address');
our ($line, $rest) = (undef, '');

sub note { printf "%s %s\n", scalar localtime, sprintf shift, @_ }
sub control { my ($request, $value) = @_; $value //= pack 'V', 0; ioctl($line, $request, $value) // die sprintf "request 0x%x: %s\n", $request, $! }
sub speed { control(SPEED, pack 'Q<', shift) }
sub quiet { control(FLOW, pack 'V', 0); control(RTS_OFF, pack 'V', 4) }    # neither side waits for the other, and the chip may not send
sub talk { control(FLOW, pack 'V', 1); control(RTS_ON, pack 'V', 4) }
sub out { my ($bytes) = @_; my $n = syswrite $line, $bytes; die "write: $!\n" unless defined $n && $n == length $bytes }

# The first whole event in the bytes: code and body. Bytes that start no event are dropped.
sub event { my ($buffer) = @_;
    while (length $$buffer) {
        if (ord($$buffer) != 4) { note('skipped byte %02x', ord $$buffer) if $verbose; substr($$buffer, 0, 1, ''); next }
        return if length $$buffer < 3; my ($code, $n) = unpack 'xCC', $$buffer; return if length $$buffer < 3 + $n;
        my $body = substr $$buffer, 3, $n; substr($$buffer, 0, 3 + $n, ''); return ($code, $body) }
    return }
sub next_event { my ($seconds) = @_; my $end = time + $seconds;
    while (1) { my ($code, $body) = event(\$rest); if (defined $code) { note('event %02x: %s', $code, unpack 'H*', $body) if $verbose; return ($code, $body) }
        my $left = $end - time; return if $left <= 0; my $set = ''; vec($set, fileno $line, 1) = 1; next unless select($set, undef, undef, $left) > 0;
        sysread($line, my $more, 4096) or die "read: $!\n"; $rest .= $more } }
sub command { my ($op, $body) = @_; pack('CvC', 1, $op, length $body) . $body }
# Sends a command; the body of the vendor event (vendor => 1) or of the command's completion, without its header.
sub ask { my ($op, $body, %o) = @_; out(command($op, $body)); my $end = time + ($o{seconds} // 2);
    while ((my $left = $end - time) > 0) { my ($code, $answer) = next_event($left) or last;
        return $answer if $o{vendor} && $code == 0xff; next if $o{vendor} || $code != 0x0e || unpack('xv', $answer) != $op; return substr $answer, 3 }
    my $unread = pack 'l', 0; ioctl $line, 0x4004667f, $unread; die sprintf "no answer to command 0x%04x (%d bytes unread, %d without meaning)\n", $op, unpack('l', $unread), length $rest }

sub slurp { my ($path) = @_; open my $f, '<:raw', $path or die "$path: $!\n"; local $/; <$f> }
# Fits the chip's settings to this line: its rate; no sleep protocol, no deep sleep.
sub fit_settings { my ($nvm) = @_; my ($type, $at) = (unpack('V', $nvm), 4); if (($type & 255) == 4) { $type = unpack 'x4 V', $nvm; $at = 8 } die "settings: unknown type\n" if ($type & 255) != 2;
    my $end = $at + ($type >> 8); die "settings: cut off\n" if $end > length $nvm;
    while ($at + 12 <= $end) { my ($tag, $n) = unpack 'vv', substr $nvm, $at, 4; my $data = $at + 12; die "settings: tag $tag too long\n" if $data + $n > $end;
        if ($tag == 17 && $n >= 3) { substr($nvm, $data, 1) = chr(ord(substr $nvm, $data, 1) & 0x7f); substr($nvm, $data + 2, 1) = chr BAUD_CODE }
        substr($nvm, $data, 1) = chr(ord(substr $nvm, $data, 1) & 0xfe) if $tag == 27 && $n >= 1;
        $at = $data + $n }
    $nvm }
sub download { my ($what, $bytes, $silent) = @_; my $start = time;    # silent: only the last piece is confirmed
    for (my $at = 0; $at < length $bytes; $at += SEGMENT) { my $piece = substr $bytes, $at, SEGMENT; my $c = pack('CC', 0x1e, length $piece) . $piece;
        if ($silent && $at + SEGMENT < length $bytes) { out(command(0xfc00, $c)); next }
        my $answer = ask(0xfc00, $c, vendor => 1, seconds => 5); my ($kind, $type, $result) = unpack 'CCC', $answer . "\0" x 3;
        die sprintf "%s refused at %d: %s\n", $what, $at, unpack 'H*', $answer if $kind != 0 || $type != 4 || $result != 0 }
    note('%s: %d bytes in %.2f s', $what, length $bytes, time - $start) }

sub wake { quiet(); speed(2400); out("\xc0"); control(DRAIN); sleep 0.01;    # off, by a pulse of its own length on the line
    speed(115200); out("\xfc"); control(DRAIN); sleep 0.1; control(FLUSH); $rest = ''; talk() }
sub set_up { my ($address) = @_; wake();
    my $v = ask(0xfc00, "\x19", vendor => 1); my ($kind, $type, $product, $patch, $rom, $soc) = unpack 'CC V vv V', $v; die 'version: ' . unpack('H*', $v) . "\n" unless defined $soc && $kind == 0 && $type == 2;
    note('chip 0x%x, ROM 0x%x, patch 0x%x', $soc, $rom, $patch);
    my $program = slurp("$dir/crbtfw21.tlv"); my $settings = fit_settings(slurp("$dir/crnv21.bin")); die "no firmware for this chip\n" unless $soc == 0x40010224 && $rom == 0x1001;
    quiet(); out(command(0xfc48, chr BAUD_CODE)); control(DRAIN); sleep 0.005; speed(BAUD); talk(); 1 while next_event(0.1);    # an unasked vendor event
    download('program', $program, ord(substr $program, 14, 1) & 1); sleep 0.01; download('settings', $settings, 0);
    ask(0x0c03, ''); ask(0xfc17, "\x14\0");    # the chip's own log would come as data of a connection that is not there
    ask(0xfc14, pack('C6', map { hex } split /:/, $address)) if $address;
    my ($status, @a) = unpack 'C C6', ask(0x1009, ''); my $now = join ':', map { sprintf '%02x', $_ } reverse @a; note('address %s', $now);
    die "address not accepted\n" if $address && lc $address ne $now; $now }

unless (caller) { $| = 1; alarm 40;
    GetOptions('firmware=s' => \$dir, 'address-file=s' => \$address_file, 'verbose' => \$verbose) or exit 2;
    my $address; if (open my $f, '<', $address_file) { $address = <$f>; chomp $address; die "$address_file: no address\n" unless $address =~ /^([0-9a-f]{2}:){5}[0-9a-f]{2}$/i }
    sysopen $line, '/dev/malum-bt', 2 or die "/dev/malum-bt: $!\n"; my $done;
    for my $try (1 .. 5) { $done = eval { set_up($address) }; last if $done; chomp(my $why = $@); note('try %d: %s', $try, $why); sleep 2 }
    exit 1 unless $done; control(PUBLISH); close $line; }
1;
