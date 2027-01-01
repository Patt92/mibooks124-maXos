#!/usr/bin/perl
# Control program of the WCN3990 Wi-Fi firmware on macOS. The kernel driver only moves messages (/dev/malum-wlan, malum-kext/mibooks/wlan_sc8180x.cpp);
# this speaks the firmware's protocols: HTC (service connections, credits) and WMI (commands and events as tagged fields). Layouts and order:
# Linux v6.12 drivers/net/wireless/ath/ath10k (htc.c, wmi-tlv.c, core.c). Every start switches the firmware off and on again.
#
#   malum-wland.pl [--device PATH] [--control PATH] [--address-file FILE] [--seconds N] [--scan | --serve] [--verbose]
#
# With --serve macOS gets its Wi-Fi interface and decides: this program carries out its requests to scan, join and leave (MalumStation.pm) and
# does the key exchange. --scan only lists the networks in reach.
use strict;
use warnings;
use Errno qw(EAGAIN EINTR ENOTCONN ENOBUFS);
use Fcntl qw(O_RDWR);
use FindBin;
use lib $FindBin::RealBin;
use Getopt::Long;
use IO::Socket::UNIX;
use MalumStation;
use MalumWpa;
use Time::HiRes ();

my ($device, $control, $seconds, $scan, $serve, $verbose, $address_file) = ('/dev/malum-wlan', '/var/run/malum-modemd.sock', 0, 0, 0, 0);
GetOptions('device=s' => \$device, 'control=s' => \$control, 'seconds=i' => \$seconds, 'scan' => \$scan, 'serve' => \$serve, 'verbose' => \$verbose,
    'address-file=s' => \$address_file) or exit 2;
use constant { DATA => 1, FRAME => 2, POWER => 0x10, START => 0x11, STOP => 0x12, RING => 0x13, STAGE => 0x14, LINK => 0x15,
    STATION => 0x20, VALUE => 0x21, EVENT => 0x22, REQUEST => 0x23 };
use constant { SVC_WMI => 0x100, SVC_HTT => 0x300 };
# Events, commands and field tags of WMI (wmi-tlv.h).
use constant { EV_SERVICE_READY => 1, EV_READY => 2, EV_SCAN => 0x3001, EV_MGMT_RX => 0x7001, EV_VDEV_START => 0x5001, EV_VDEV_STOPPED => 0x5002, EV_KEY_DONE => 0x5003, EV_VDEV_DELETED => 0x5006, EV_KICKOUT => 0x6001,
    EV_ROAM => 0xb001, EV_MGMT_SENT => 0x7006, EV_STATS => 0x1d004 };
use constant { CMD_INIT => 1, CMD_START_SCAN => 0x3001, CMD_STOP_SCAN => 0x3002, CMD_CHANNELS => 0x3003, CMD_VDEV_CREATE => 0x5001,
    CMD_VDEV_DELETE => 0x5002, CMD_VDEV_START => 0x5003, CMD_VDEV_STOP => 0x5006, CMD_VDEV_DOWN => 0x5007, CMD_PEER_DELETE => 0x6002,
    CMD_VDEV_UP => 0x5005, CMD_VDEV_PARAM => 0x5008, CMD_KEY => 0x5009, CMD_PEER_CREATE => 0x6001, CMD_PEER_PARAM => 0x6004, CMD_PEER_ASSOC => 0x6005,
    CMD_MGMT_TX => 0x7008, CMD_PS_MODE => 0x9001, CMD_STATS => 0x16001 };
use constant { WORDS => 16, BYTES => 17, STRUCTS => 18, FIXED => 19, SERVICE_READY => 32, REGULATORY => 33, READY => 35, SCAN_EVENT => 36, MGMT_RX => 44,
    SETUP => 74, RESOURCES => 75, START_SCAN => 77, STOP_SCAN => 78, CHANNEL_LIST => 79, CHANNEL => 80, VDEV_CREATE => 86, VDEV_DELETE => 87, VDEV_STOP => 93, VDEV_DOWN => 94, PEER_DELETE => 98, VDEV_STARTED => 40, ROAMING => 48,
    VDEV_START => 88, VDEV_UP => 92, VDEV_PARAM => 95, KEY => 96, PEER_CREATE => 97, PEER_PARAM => 100, PEER_ASSOC => 101, VHT_RATES => 102, PS_MODE => 108,
    MGMT_TX => 422, STATS_REQUEST => 143 };
$| = 1;
sub say_log { printf "%.3f %s\n", Time::HiRes::time(), join('', @_) }
sub hex_of { my ($d, $max) = @_; $max //= 64; return unpack('H*', substr($d, 0, $max)) . (length $d > $max ? '...' : '') }

my $dev;
if ($device =~ /^fd:(\d+)$/) { open $dev, '+<&=', $1 or die "$device: $!\n" }
else { sysopen $dev, $device, O_RDWR or die "$device: $!\n" }

# --- driver
sub order { my ($kind, $endpoint) = @_; return defined syswrite $dev, pack('V4', $kind, 0, $endpoint // 0, 0) }
sub inform { my ($kind, $number, $bytes) = @_; return defined syswrite $dev, pack('V4', $kind, $number, 0, length $bytes) . $bytes }
sub value { my ($id, $bytes) = @_; inform(VALUE, $id, $bytes) or say_log("macOS does not take answer $id: $!") }
sub event { my ($type, $bytes) = @_; inform(EVENT, $type, $bytes) or say_log(sprintf 'macOS does not take event 0x%x: %s', $type, $!) }
sub random_bytes { my ($n) = @_; open my $f, '<:raw', '/dev/urandom' or die "random numbers: $!\n"; read($f, my $d, $n) == $n or die "random numbers\n"; return $d }
sub send_pipe {
    my ($pipe, $endpoint, $bytes) = @_;
    my $record = pack('V4', DATA, $pipe, $endpoint, length $bytes) . $bytes;
    for (1 .. 100) {
        return if defined syswrite $dev, $record;
        die "pipe $pipe: $!\n" unless $! == ENOBUFS;
        Time::HiRes::sleep(0.01);
    }
    die "pipe $pipe stays full\n";
}
sub modemd {
    my ($order) = @_;
    my $s = IO::Socket::UNIX->new(Peer => $control) or die "$control: $!\n";
    print $s "$order\n";
    $s->flush;
    local $SIG{ALRM} = sub { die "no answer from malum-modemd to $order\n" };
    alarm 30;
    my $answer = <$s> // 'nothing';
    alarm 0;
    chomp $answer;
    die "malum-modemd: $order: $answer\n" unless $answer eq 'ok';
}

# --- HTC: 8 byte header, then the message, then records about credits
my @control;     # messages of endpoint 0
my %endpoint;    # number => { pipe, sequence, handler, credits (undef: not counted) }
my $credit_size = 0;
sub htc_send {
    my ($number, $message) = @_;
    my $e = $endpoint{$number};
    my $bytes = pack('CCvCCv', $number, defined $e->{credits} ? 1 : 0, length $message, 0, $e->{sequence}++ & 0xff, 0) . $message;
    if (defined $e->{credits}) {
        my $need = int((length($bytes) + $credit_size - 1) / $credit_size);
        wait_for(5, "$need credits", sub { $e->{credits} >= $need });
        $e->{credits} -= $need;
    }
    send_pipe($e->{pipe}, $number, $bytes);
}
sub htc_receive {
    my ($pipe, $bytes) = @_;
    return say_log("pipe $pipe: short message ", hex_of($bytes)) if length $bytes < 8;
    my ($number, $flags, $len, $trailer) = unpack 'CCvC', $bytes;
    return say_log("pipe $pipe: length $len does not fit ", hex_of($bytes)) if 8 + $len > length $bytes;
    my $message = substr $bytes, 8, $len;
    if ($flags & 2) {
        return say_log("pipe $pipe: bad trailer ", hex_of($bytes)) if $trailer > $len;
        my $records = substr $message, $len - $trailer, $trailer, '';
        while (length $records >= 4) {
            my ($id, $size) = unpack 'CC', substr($records, 0, 4, '');
            last if $size > length $records;
            my $record = substr $records, 0, $size, '';
            next if $id != 1;
            while (length $record >= 4) {
                my ($to, $credits) = unpack 'CC', substr($record, 0, 4, '');
                $endpoint{$to}{credits} += $credits if $endpoint{$to} && defined $endpoint{$to}{credits};
            }
        }
    }
    return if $message eq '';
    if ($number == 0) { push @control, $message }
    elsif ($endpoint{$number}) { $endpoint{$number}{handler}->($message) }
    else { say_log("endpoint $number, pipe $pipe: ", hex_of($message)) }
}
my (@keyframes, @stage);    # received key messages; number and address of a staged frame
my @requests;    # of macOS: [kind, argument, bytes]
my @ring;    # slots, bytes per buffer, addresses of ring, index and send table
sub receive {    # waits up to a second
    my $n = sysread $dev, my $record, 16 + 2048;
    if (!defined $n) { return if $! == EAGAIN || $! == EINTR; die "read: $!\n" }
    exit 0 if $n == 0;
    my ($kind, $pipe, $argument, $size) = unpack 'V4', $record;
    say_log("< pipe $pipe ", hex_of(substr($record, 16), 2048)) if $verbose && $kind != REQUEST;    # may hold a password
    if ($kind == DATA) { htc_receive($pipe, substr $record, 16, $size) }
    elsif ($kind == RING) { @ring = ($pipe, unpack('x8V', $record), unpack 'x16Q<3', $record) }
    elsif ($kind == FRAME) { push @keyframes, substr $record, 16, $size }
    elsif ($kind == REQUEST) { push @requests, [$pipe, $argument, substr $record, 16, $size] }
    elsif ($kind == STAGE) { @stage = ($pipe, unpack 'x16Q<', $record) }
}
sub wait_for {
    my ($limit, $what, $test) = @_;
    my $end = Time::HiRes::time() + $limit;
    until ($test->()) {
        die "$what: nothing within $limit s\n" if Time::HiRes::time() > $end;
        receive();
    }
}
sub htc_control {
    my ($want, $what) = @_;
    wait_for(5, $what, sub { @control > 0 });
    my $m = shift @control;
    my $id = unpack 'v', $m;
    die "$what: unexpected message $id: ", hex_of($m), "\n" if $id != $want;
    return substr $m, 2;
}
sub htc_connect {
    my ($service, $pipe, $credits, $handler) = @_;
    htc_send(0, pack 'v4', 2, $service, defined $credits ? $credits << 8 & 0xff00 : 8, 0);
    my ($got, $status, $number, $max) = unpack 'vCCv', htc_control(3, "service $service");
    die sprintf("service 0x%x refused: status %d\n", $service, $status) if $got != $service || $status != 0;
    $endpoint{$number} = { pipe => $pipe, sequence => 0, handler => $handler, credits => $credits };
    say_log(sprintf 'htc: service 0x%x is endpoint %d, messages up to %d bytes', $service, $number, $max);
    return $number;
}

# --- WMI
my ($wmi, %seen);
sub fields {    # list of [tag, bytes]
    my ($d) = @_;
    my @f;
    while (length $d >= 4) {
        my ($len, $tag) = unpack 'vv', substr($d, 0, 4, '');
        last if $len > length $d;
        push @f, [$tag, substr $d, 0, $len, ''];
    }
    return @f;
}
sub field { my ($tag, $bytes) = @_; return pack('vv', length $bytes, $tag) . $bytes }
sub wmi_send { my ($id, @fields) = @_; htc_send($wmi, pack('V', $id) . join '', @fields) }
sub find_field { my ($tag, @f) = @_; for (@f) { return $_->[1] if $_->[0] == $tag } return }
my %network;    # address => [signal above noise in dB, channel, name, elements, beacon interval, capabilities, elements as received, time]
my $found;      # called for every network a scan finds or finds stronger
my @frames;     # other management frames
sub management {    # a management frame; beacons and probe answers name a network
    my ($head, $frame) = @_;
    return if length $head < 20 || length $frame < 24;
    my ($channel, $snr, undef, undef, $size) = unpack 'V5', $head;
    return if $size > length $frame || $size < 24;
    $frame = substr $frame, 0, $size;
    my $type = ord($frame) & 0xfc;
    if ($type != 0x80 && $type != 0x50) { push @frames, $frame if @frames < 64; return }
    return if $size < 36;
    my ($interval, $cap) = unpack 'x32 v2', $frame;
    my $e = elements(substr $frame, 36);
    my $address = join ':', unpack '(H2)6', substr($frame, 16, 6);
    my ($old, $now) = ($network{$address}, Time::HiRes::time());
    return if $old && $old->[0] >= $snr && $now - $old->[7] < 5;
    $network{$address} = [$snr, $channel, $e->{0} // '', $e, $interval, $cap, whole_elements(substr $frame, 36), $now];
    $found->($address) if $found;
}
sub wmi_event {
    my ($m) = @_;
    return say_log('wmi: short event') if length $m < 4;
    my $id = unpack('V', $m) & 0xffffff;
    my @f = fields(substr $m, 4);
    $seen{$id} = \@f;
    if ($id == EV_MGMT_RX) {
        my ($head, $frame) = map { find_field($_, @f) } MGMT_RX, BYTES;
        return management($head, $frame) if defined $head && defined $frame;
    }
    return if !$verbose && ($id == EV_SCAN || $id == 0x4002 || $id == EV_STATS);    # frequent
    say_log(sprintf 'wmi: event 0x%x, %d bytes: %s', $id, length $m, join ' ', map { "$_->[0]:" . hex_of($_->[1], 32) } @f);
}

# --- start
order(STOP) or $! == ENOTCONN or die "stop: $!\n";
order(POWER) or die "power: $!\n";
say_log('supplies on');
modemd('mission');
say_log('firmware in mission mode');
order(START) or die "start: $!\n";
say_log('pipes running');
$endpoint{0} = { pipe => 0, sequence => 0 };
my $ready = htc_control(1, 'ready message');
my ($offered, $size, $endpoints) = unpack 'vvC', $ready;
die "no credits\n" unless $offered && $size;
$credit_size = $size;
say_log("htc: ready, $offered credits of $size bytes, $endpoints endpoints");
my $htt = htc_connect(SVC_HTT, 4, undef, sub { say_log('htt: ', hex_of($_[0])) });
$wmi = htc_connect(SVC_WMI, 3, 1, \&wmi_event);    # one command at a time, as Linux does on this chip
htc_send(0, pack 'vx2Vx4', 5, 0);
wait_for(5, 'service ready', sub { $seen{+EV_SERVICE_READY} });
say_log('WMI SERVICE READY');

# --- what the firmware may use; numbers as Linux gives them for this chip (wmi-tlv.c, gen_init; hw.h, TARGET_TLV_ and TARGET_HL_TLV_)
my @service = @{ $seen{+EV_SERVICE_READY} };
my @abi = (0x01000000, 53, 0x5f414351, 0x4c4d, 0, 0);
my $about = find_field(SERVICE_READY, @service) // '';
die "service ready without its fields\n" if length $about < 80;
my @about = unpack 'V20', $about;
die "firmware speaks another protocol version\n" if grep { $about[1 + $_] != $abi[$_] } 0, 2 .. 5;
die "the firmware wants $about[18] pieces of RAM, which this program cannot give yet\n" if $about[18];
wmi_send(CMD_INIT, field(SETUP, pack 'V7', @abi, 0),
    field(RESOURCES, pack 'V44', 4, 33, 4, 4, 2, 66, 16, 7, 7, 0x64, 0x64, 0x64, 0x28, 1, 4, 4, 4, 8, 0, 0, 0, 0x400, 2, 0, 0, 0, 0, 2, 1056, 2, 1, 0x20, 2, 5, 22, 6, 0,
        1, 1, 0, 0, 0, 0, 0x200),
    field(STRUCTS, ''));
wait_for(5, 'ready', sub { $seen{+EV_READY} });
my $state = find_field(READY, @{ $seen{+EV_READY} }) // '';
die "ready without its fields\n" if length $state < 36;
my ($address, $status) = (substr($state, 24, 6), unpack 'V', substr($state, 32, 4));
say_log("WMI READY, status $status, address ", join ':', unpack '(H2)6', $address);
if (ord($address) & 1 || $address eq "\0" x 6) {    # none of its own: one marked as locally chosen, the same every time
    $address = '';
    if (defined $address_file && open my $f, '<', $address_file) { $address = pack '(H2)6', split /:/, <$f> // '' }
    if (length $address != 6 || (ord($address) & 3) != 2) {
        $address = "\x02" . random_bytes(5);
        if (defined $address_file) { open my $f, '>', $address_file or die "$address_file: $!\n"; print $f join(':', unpack '(H2)6', $address), "\n"; close $f }
    }
    say_log('using ', join ':', unpack '(H2)6', $address);
}

# --- data path (htt_tx.c): version, table of frames to send, receive ring, sizes of aggregates
my $htt_version;
$endpoint{$htt}{handler} = sub {
    my ($type, $minor, $major) = unpack 'C3', $_[0];
    return $htt_version = "$major.$minor" if length $_[0] >= 4 && $type == 0;
    say_log('htt: ', hex_of($_[0]));
};
htc_send($htt, "\0" x 4);
wait_for(5, 'version of the data path', sub { defined $htt_version });
say_log("htt: version $htt_version");
order(RING, $htt) or die "receive ring: $!\n";
wait_for(5, 'receive ring', sub { @ring > 0 });
my ($slots, $bytes, $slots_at, $index_at, $table_at) = @ring;
htc_send($htt, pack('C4Q<4v8x12', 6, 0, 1, 72, $table_at, 0, 0, 0, 0, 1055, (0) x 6));
# Offsets in 4 byte units inside a buffer: header, frame, start and end of the transmission, of the frame, of the packet, flags, fragment.
htc_send($htt, pack('CCvQ<2v4v10', 2, 1, 0, $index_at, $slots_at, $slots, $bytes, 0xffff, $slots - 1, 74, 90, 27, 37, 4, 26, 7, 12, 1, 2));
htc_send($htt, pack('C4', 5, 64, 3, 0));

my @CHANNELS = (1 .. 13, (map { 32 + 4 * $_ } 1 .. 8), (map { 96 + 4 * $_ } 1 .. 11), map { 145 + 4 * $_ } 1 .. 5);
sub set_channels {
    wmi_send(CMD_CHANNELS, field(CHANNEL_LIST, pack 'V', scalar @CHANNELS), field(STRUCTS, join '', map {
        my $mhz = MalumStation::mhz($_);
        my $flags = ($_ < 15 ? 1 : 0) | 1 << 7 | 1 << 11 | 1 << 12 | ($_ >= 52 && $_ <= 140 ? 1 << 10 : 0);    # passive, HT, VHT, radar
        field(CHANNEL, pack 'V4C4C4', $mhz, $mhz, 0, $flags, 0, 40, 40, 0, 0, 40, 0, 0);
    } @CHANNELS));
}
# Listens without sending anything. $stop, asked all the time, ends it early. False: it did not end by itself.
sub scan {
    my ($channels, $stop) = @_;
    my @mhz = map { MalumStation::mhz($_) } @$channels;
    my ($done, $stopped) = (0, 0);
    delete $seen{+EV_SCAN};
    wmi_send(CMD_START_SCAN,
        field(START_SCAN, pack 'V21x16', 0xa000, 0xa001, 0, 1, 0x11f, 50, 150, 50, 500, 0, 0, 0, 20000, 5, 0x31, 0, scalar @mhz, 1, 0, 0, 3),
        field(WORDS, pack 'V*', @mhz), field(FIXED, ''), field(FIXED, "\xff" x 6 . "\0\0"), field(BYTES, ''));
    wait_for(25, 'end of the scan', sub {
        if (!$stopped && $stop && $stop->()) {
            $stopped = 1;
            wmi_send(CMD_STOP_SCAN, field(STOP_SCAN, pack 'V4', 0xa001, 0xa000, 0, 0));
        }
        my $e = find_field(SCAN_EVENT, @{ delete $seen{+EV_SCAN} // [] }) // return 0;
        return $done = unpack('V', $e) & 0x72;    # completed, dequeued, preempted, start failed
    });
    return !$stopped && $done & 2;
}
sub list_networks {
    say_log(scalar(keys %network), ' networks');
    for (sort { $network{$b}[0] <=> $network{$a}[0] } keys %network) {
        my ($snr, $channel, $name) = @{ $network{$_} };
        say_log(sprintf '  %s channel %d, %d dB: %s', $_, $channel, $snr, $name =~ s/[^ -~]/?/gr);
    }
}
# --- joining a network, open or WPA2-Personal (mac.c: vdev start, peer, association, keys)
my ($ap, $mac_ap, $keys);    # chosen network, its address, state of the key exchange
sub address_text { return join ':', unpack '(H2)6', $_[0] }
sub elements {    # information elements: number => first bytes; WMM under 'wmm'
    my ($d) = @_;
    my %e;
    while (length $d >= 2) {
        my ($id, $len) = unpack 'CC', substr($d, 0, 2, '');
        last if $len > length $d;
        my $value = substr $d, 0, $len, '';
        $e{ $id == 221 && substr($value, 0, 4) eq "\0\x50\xf2\2" ? 'wmm' : $id } //= $value;
    }
    return \%e;
}
sub whole_elements {    # without a cut off end
    my ($d) = @_;
    my $at = 0;
    $at += 2 + ord substr $d, $at + 1, 1 while $at + 2 <= length $d && $at + 2 + ord(substr $d, $at + 1, 1) <= length $d;
    return substr $d, 0, $at;
}
sub heard_there {    # whether a network was received on the channel it names, not beside it
    my ($n) = @_;
    my $named = $n->[3]{3} // $n->[3]{61} // return 1;
    return $named eq '' || ord $named == $n->[1];
}
sub usable_rsn {    # version, group cipher, pairwise ciphers, key managements, capabilities
    my ($rsn) = @_;
    return 0 unless defined $rsn && length $rsn >= 8;
    my ($version, $group, $n) = unpack 'v a4 v', $rsn;
    return 0 if $version != 1 || length $rsn < 10 + 4 * $n;
    my @pair = unpack "x8 (a4)$n", $rsn;
    my $m = unpack 'x' . (8 + 4 * $n) . ' v', $rsn;
    return 0 if length $rsn < 10 + 4 * ($n + $m);
    my @key = unpack 'x' . (10 + 4 * $n) . " (a4)$m", $rsn;
    my $cap = length $rsn >= 12 + 4 * ($n + $m) ? unpack 'x' . (10 + 4 * ($n + $m)) . ' v', $rsn : 0;
    my $ccmp = "\0\x0f\xac\4";
    return $group eq $ccmp && (grep { $_ eq $ccmp } @pair) && (grep { $_ eq "\0\x0f\xac\2" } @key) && !($cap & 0x40);    # 0x40: protected management only
}
my $RSN = pack 'v a4 v a4 v a4 v', 1, "\0\x0f\xac\4", 1, "\0\x0f\xac\4", 1, "\0\x0f\xac\2", 0;
sub element { my ($id, $value) = @_; return pack('CC', $id, length $value) . $value }

my $sequence = unpack('v', random_bytes(2)) & 0xfff;    # the access point drops a frame with the number of the one before
sub send_management {
    my ($type, $body) = @_;
    my $frame = pack('v2 a6 a6 a6 v', $type, 0, $mac_ap, $address, $mac_ap, ($sequence++ & 0xfff) << 4) . $body;
    @stage = ();
    syswrite($dev, pack('V4', STAGE, 0, 0, length $frame) . $frame) // die "management frame: $!\n";
    wait_for(2, 'memory for a management frame', sub { @stage > 0 });
    delete $seen{+EV_MGMT_SENT};
    my $start = substr $frame, 0, 64;
    $start .= "\0" x (-length($start) % 4);
    wmi_send(CMD_MGMT_TX, field(MGMT_TX, pack 'V3 Q< V2', 0, $stage[0], 0, $stage[1], length $frame, length $start), field(BYTES, $start));
}
sub answer_of {    # waits for a management frame of this type from the access point; returns what follows its header
    my ($type, $what) = @_;
    my $body;
    wait_for(1, $what, sub {
        while (my $f = shift @frames) {
            next if substr($f, 10, 6) ne $mac_ap || substr($f, 4, 6) ne $address;
            my $got = ord($f) & 0xfc;
            die sprintf("%s: the access point ends the connection, reason %d\n", $what, unpack 'x24 v', $f) if ($got == 0xc0 || $got == 0xa0) && length $f >= 26;
            return $body = substr $f, 24 if $got == $type;
        }
        return 0;
    });
    return $body;
}
sub ask {    # sends a frame and waits for its answer, three times at most
    my ($send, $body, $type, $what) = @_;
    for my $try (1 .. 3) {
        send_management($send, $body);
        my $answer = eval { answer_of($type, $what) };
        return $answer if defined $answer;
        die $@ if $try == 3 || $@ !~ /nothing within/;
    }
}
my ($joined, $started, $peer) = (0, 0, 0);    # known to the access point; to the firmware: channel, access point
my $first = 1;
sub leave {    # tells the access point, which would otherwise keep the old connection and ignore a new one
    return unless $joined;
    $joined = 0;
    eval { send_management(0xc0, pack 'v', 3); my $end = Time::HiRes::time() + 0.2; receive() while !$seen{+EV_MGMT_SENT} && Time::HiRes::time() < $end };
}

sub width {    # of the access point: center of the band used, phy mode, MHz
    my ($e, $mhz) = @_;
    my ($ht, $vht) = ($e->{61}, $e->{192});
    return ($mhz, 1, 20) if $mhz < 3000 && !(defined $e->{45} && defined $ht);
    return ($mhz, 5, 20) if $mhz < 3000;    # 40 MHz there disturbs the neighbours
    return ($mhz, 0, 20) unless defined $e->{45} && defined $ht && length $ht >= 2;
    return (5000 + 5 * ord(substr $vht, 1, 1), 10, 80) if defined $e->{191} && defined $vht && length $vht >= 3 && ord $vht && abs(5000 + 5 * ord(substr $vht, 1, 1) - $mhz) <= 30;
    my $side = ord(substr $ht, 1, 1) & 3;
    my $center = $side == 1 ? $mhz + 10 : $side == 3 ? $mhz - 10 : $mhz;
    my $wide = $center == $mhz ? 0 : 1;
    return ($center, defined $e->{191} ? 8 + $wide : $wide ? 6 : 4, $wide ? 40 : 20);
}

# The access point of a request: the first one macOS names that fits, otherwise the strongest with this name.
sub choose {
    my ($r) = @_;
    my $fits = sub {
        my $n = $network{ $_[0] } // return 0;
        return $n->[2] eq $r->{name} && ($r->{security} eq 'open' ? !defined $n->[3]{48} && !($n->[5] & 0x10) : usable_rsn($n->[3]{48}));
    };
    for my $round (1, 2) {
        for (map { address_text($_->[0]) } @{ $r->{points} }) { return $_ if $fits->($_) }
        my ($best) = sort { $network{$b}[0] <=> $network{$a}[0] } grep { $fits->($_) } keys %network;
        return $best if defined $best;
        my @channels = grep { defined } map { $_->[1] } @{ $r->{points} };
        scan(@channels ? \@channels : \@CHANNELS, \&interrupted) if $round == 1;
    }
    die "this network is not in reach\n";
}
my $connection;    # what macOS knows of it: address, channel
my ($next_statistics, $next_quality) = (0, 0);
sub interrupted { return grep { $_->[0] == MalumStation::LEAVE || $_->[0] == MalumStation::JOIN_ABORT || $_->[0] == MalumStation::POWER } @requests }

sub connect_network {
    my ($r) = @_;
    my $open = $r->{security} eq 'open';
    die "security of this kind is not supported\n" if $r->{security} eq 'other';
    my $pmk = $open ? '' : $r->{kind} eq 'pmk' && length $r->{key} == 32 ? $r->{key} : $r->{kind} eq 'password' ? MalumWpa::pmk($r->{key}, $r->{name}) : die "no key\n";
    my $chosen = choose($r);
    $ap = $network{$chosen};
    $mac_ap = pack '(H2)6', split /:/, $chosen;
    my ($snr, $channel, undef, $e, $interval, $cap, $raw) = @$ap;
    my $mhz = MalumStation::mhz($channel);
    my ($center, $mode, $width) = width($e, $mhz);
    say_log(sprintf 'join: %s, channel %d (%d MHz wide), %d dB', $chosen, $channel, $width, $snr);
    my $middle = $center > 3000 ? ($center - 5000) / 5 : $channel;
    value(MalumStation::V_NETWORK, MalumStation::network(address => $mac_ap, channel => $channel, center => $middle, width => $width, snr => $snr, name => $r->{name},
        interval => $interval, cap => $cap, raw => $raw, heard_there => heard_there($ap)));
    value(MalumStation::V_DETAILS, MalumStation::details($channel, $open ? '' : element(48, $RSN)));
    value(MalumStation::V_CHANNEL, MalumStation::channel($channel, $width));
    value(MalumStation::V_SIGNAL, MalumStation::signal($snr));
    value(MalumStation::V_RATE, MalumStation::rate({ 20 => 72, 40 => 200, 80 => 433 }->{$width}));    # until the firmware tells

    delete $seen{+EV_VDEV_START};
    wmi_send(CMD_VDEV_PARAM, field(VDEV_PARAM, pack 'V3', 0, 48, 1));    # frames come as 802.11 without QoS field
    wmi_send(CMD_PS_MODE, field(PS_MODE, pack 'V2', 0, 0));              # no power saving
    wmi_send(CMD_VDEV_START, field(VDEV_START, pack 'V5 x36 V4', 0, 0, $interval, 1, 0, 0, 0, 0, 0),
        field(CHANNEL, pack 'V4C4C4', $mhz, $center, 0, $mode, 0, 40, 40, 0, 0, 40, 0, 0), field(STRUCTS, ''));
    wait_for(5, 'answer to the channel', sub { $seen{+EV_VDEV_START} });
    my $result = unpack 'x12 V', find_field(VDEV_STARTED, @{ $seen{+EV_VDEV_START} }) // "\xff" x 16;
    die "the firmware refuses the channel, status $result\n" if $result;
    $started = 1;
    wmi_send(CMD_PEER_CREATE, field(PEER_CREATE, pack 'V a6 x2 V', 0, $mac_ap, 0));
    $peer = 1;

    if ($first) {    # ends what an earlier run may have left
        $first = 0;
        send_management(0xc0, pack 'v', 3);
        Time::HiRes::sleep(0.1);
        receive();
    }
    @frames = ();
    my $body = ask(0xb0, pack('v3', 0, 1, 0), 0xb0, 'authentication');
    my $status = length $body >= 6 ? unpack 'x4 v', $body : -1;
    die "the access point refuses the authentication, status $status\n" if $status;
    say_log('join: authenticated');

    # What this side can do: two streams, short pauses, LDPC, one STBC stream; 80 MHz.
    my @rates = ((map { chr } $mhz < 3000 ? (0x82, 0x84, 0x8b, 0x96) : ()), map { chr } 0x0c, 0x12, 0x18, 0x24, 0x30, 0x48, 0x60, 0x6c);
    my ($ht, $vht) = ($mode >= 4, $mode >= 8);
    my $ht_cap = 0x112d | ($width > 20 ? 0x42 : 0);
    my $request = pack('v2', ($open ? 1 : 0x11) | $cap & 0x0420, 1) . element(0, $r->{name}) . element(1, join '', @rates[0 .. 7]);
    $request .= element(50, join '', @rates[8 .. $#rates]) if @rates > 8;
    $request .= element(48, $RSN) unless $open;
    $request .= element(45, pack 'v C C2 x10 C x3 x2 x4 x', $ht_cap, 0x1b, 0xff, 0xff, 1) if $ht;
    $request .= element(191, pack 'V v4', 0x038001b2, 0xfffa, 0, 0xfffa, 0) if $vht;
    $request .= element(221, "\0\x50\xf2\2\0\1\0") if defined $e->{wmm};
    $body = ask(0, $request, 0x10, 'association');
    my ($number, $theirs);
    ($status, $number) = length $body >= 6 ? unpack 'x2 v2', $body : (-1, 0);
    die "the access point refuses the association, status $status\n" if $status;
    $number &= 0x3fff;
    $theirs = elements(substr $body, 6);
    say_log("join: associated, number $number");
    $joined = 1;

    my ($flags, $rate_flags, $max, $density, $streams, $caps_ht, $caps_vht) = ($open ? 1 : 1 | 4, 0, 0, 0, 1, 0, 0);    # 4: key exchange to come
    my ($ht_rates, $vht_rates) = ('', pack 'V4', 0, 0, 0, 0);
    $flags |= 2 if defined $theirs->{wmm};
    if ($ht && length($theirs->{45} // '') >= 26) {
        my ($info, $parameters, @sets) = unpack 'v C C2', $theirs->{45};
        $caps_ht = $info & ($ht_cap | 0x0c);
        $streams = $sets[1] ? 2 : 1;
        $max = (1 << 13 + ($parameters & 3)) - 1;
        $density = (0, 1, 1, 1, 2, 4, 8, 16)[$parameters >> 2 & 7];
        $flags |= 0x1000 | ($info & 1 ? 0x10000 : 0) | ($width > 20 ? 0x2000 : 0);
        $rate_flags = 8 | ($streams > 1 ? 1 : 0) | ($width > 20 ? 2 : 0) | ($info & 0x60 ? 4 : 0);
        $ht_rates = join '', map { chr } 0 .. 8 * $streams - 1;
        if ($vht && length($theirs->{191} // '') >= 12) {
            ($caps_vht, my ($rx, $rx_max, $tx, $tx_max)) = unpack 'V v4', $theirs->{191};
            my $longest = (1 << 13 + ($caps_vht >> 23 & 7)) - 1;
            $max = $longest if $longest > $max;
            $flags |= 0x02000000 | ($width == 80 ? 0x04000000 : 0);
            $streams = ($rx >> 2 & 3) == 3 ? 1 : 2;
            $vht_rates = pack 'V4', $rx_max, $rx | 0xfff0, $tx_max, $tx | 0xfff0;
            $caps_vht &= 0x038001b3;
        }
    }
    my $legacy = join '', @rates;
    wmi_send(CMD_PEER_ASSOC, field(PEER_ASSOC, pack('a6 x2 V13 x8 V2', $mac_ap, 0, 1, $number, $flags, $cap, 1, $caps_ht, $max, $density, $rate_flags, $streams,
            $caps_vht, $mode, length $legacy, length $ht_rates)),
        field(BYTES, $legacy), field(BYTES, $ht_rates), field(VHT_RATES, $vht_rates));
    $keys = $open ? { done => 1 } : { pmk => $pmk, replay => '', own => random_bytes(32) };
    wmi_send(CMD_VDEV_UP, field(VDEV_UP, pack 'V2 a6 x2', 0, $number, $mac_ap));
    wmi_send(CMD_PEER_PARAM, field(PEER_PARAM, pack 'V a6 x2 V2', 0, $mac_ap, 0xff, 1));
    $connection = { address => $mac_ap, channel => $channel };
    event(MalumStation::E_ASSOCIATED, MalumStation::associated($mac_ap, 0, 0));
    event(MalumStation::E_NAME_SET, MalumStation::name_set($mac_ap, 0, 0));
    event(MalumStation::E_LINK, MalumStation::link_state($mac_ap, 1, 0));
    wait_for(10, 'key exchange (wrong password?)', sub { check_connection(); die "macOS gives up\n" if interrupted(); return $keys->{done} });
    wmi_send(CMD_PEER_PARAM, field(PEER_PARAM, pack 'V a6 x2 V2', 0, $mac_ap, 3, 1));    # authorized
    inform(LINK, 0, $address . $mac_ap . "\1" . chr(($open ? 0 : 1) | ($flags & 2))) or die "link: $!\n";    # encrypted, with WMM
    event(MalumStation::E_CONNECTED, MalumStation::connected($mac_ap, 0, 0));
    $connection->{complete} = 1;
    ($next_statistics, $next_quality) = (Time::HiRes::time() + 2, 0);
    say_log('CONNECTED');
}

# Back to where a connection can begin. Dies if the firmware does not follow; then this program is started again.
sub disconnect {
    leave();
    inform(LINK, 0, $address . "\0" x 8) if $started;
    ($keys, $connection) = ();
    wmi_send(CMD_VDEV_DOWN, field(VDEV_DOWN, pack 'V', 0)) if $started;
    wmi_send(CMD_PEER_DELETE, field(PEER_DELETE, pack 'V a6 x2', 0, $mac_ap)) if $peer;
    if ($started) {
        delete $seen{+EV_VDEV_STOPPED};
        wmi_send(CMD_VDEV_STOP, field(VDEV_STOP, pack 'V', 0));
        wait_for(5, 'end of the connection', sub { $seen{+EV_VDEV_STOPPED} });
    }
    ($started, $peer) = (0, 0);
    delete @seen{ +EV_ROAM, +EV_KICKOUT };
    (@frames, @keyframes) = ();
    value($_, '') for MalumStation::V_NETWORK, MalumStation::V_DETAILS, MalumStation::V_SIGNAL, MalumStation::V_CHANNEL, MalumStation::V_RATE;
}

sub install_key {
    my ($index, $flags, $key) = @_;
    delete $seen{+EV_KEY_DONE};
    wmi_send(CMD_KEY, field(KEY, pack 'V a6 x2 V3 x56 V3', 0, $mac_ap, $index, $flags, 4, length $key, 0, 0), field(BYTES, $key));    # 4: AES-CCMP
    wait_for(3, 'key', sub { $seen{+EV_KEY_DONE} });
}
sub send_key_message {
    my ($info, $k, $nonce, $data) = @_;
    my $m = $mac_ap . $address . "\x88\x8e" . MalumWpa::key_message($info, $k->{replay}, $nonce, $data, $keys->{check});
    syswrite($dev, pack('V4', FRAME, $keys->{installed} ? 1 : 0, 0, length $m) . $m) // die "key message: $!\n";
}
# Runs for every key message, also for later changes of the group key.
sub key_frame {
    my ($frame) = @_;
    return if !$keys || !defined $keys->{pmk} || length $frame < 14 || substr($frame, 6, 6) ne $mac_ap;
    my $k = MalumWpa::parse_key_message(substr $frame, 14) or return say_log('keys: unreadable message');
    my $info = $k->{info};
    return say_log(sprintf 'keys: message type 0x%x not supported', $info) if ($info & 7) != 2 || !($info & 0x80);
    return if ($k->{replay} cmp $keys->{replay}) <= 0 && $keys->{replay} ne '';    # an old message again
    if (!($info & 0x100)) {    # 1 of 4: the nonce of the access point
        return if !($info & 8) || $keys->{done};    # anybody can send this one; a new exchange needs a new connection
        $keys->{theirs} = $k->{nonce};
        @$keys{qw(check wrap data)} = MalumWpa::ptk($keys->{pmk}, $mac_ap, $address, $k->{nonce}, $keys->{own});
        return send_key_message(0x10a, $k, $keys->{own}, element(48, $RSN));
    }
    return say_log('keys: message out of order') unless defined $keys->{check};
    return say_log('keys: wrong check sum') unless MalumWpa::mic_ok($k, $keys->{check});
    $keys->{replay} = $k->{replay};
    my $data = $info & 0x1000 ? MalumWpa::unwrap($keys->{wrap}, $k->{data}) : undef;
    return say_log('keys: no readable group key') unless defined $data;
    my ($group, $index, $rsn);
    while (length $data >= 2) {
        my ($id, $len) = unpack 'CC', substr($data, 0, 2, '');
        last if $len > length $data;
        my $value = substr $data, 0, $len, '';
        if ($id == 48) { $rsn //= $value }
        elsif ($id == 221 && substr($value, 0, 4) eq "\0\x0f\xac\1" && $len == 22) { ($index, $group) = (ord(substr $value, 4, 1) & 3, substr $value, 6) }
    }
    return say_log('keys: no group key') unless defined $group;
    if ($info & 8) {    # 3 of 4
        die "the access point names other security settings than in its beacon\n" if !defined $rsn || $rsn ne $ap->[3]{48} || $k->{nonce} ne $keys->{theirs};
        send_key_message(0x30a, $k, "\0" x 32, '');
        install_key(0, 0, $keys->{data}) unless $keys->{installed}++;    # never twice, or its counters would start again
    } else { send_key_message(0x302, $k, "\0" x 32, '') }
    install_key($index, 1, $group) if ($keys->{group} // '') ne $group;
    $keys->{group} = $group;
    say_log($keys->{done} ? 'keys: new group key' : 'keys: exchanged');
    $keys->{done} = 1;
}
sub statistics {    # asks for the state of the connection; passes on what came for the last question
    my $d = find_field(BYTES, @{ delete $seen{+EV_STATS} // [] }) // '';
    for (unpack '(a20)*', $d) {    # one entry per peer, this side is one too
        next if length $_ < 20 || substr($_, 0, 6) ne $mac_ap;
        my ($signal, $out, $in) = unpack 'x8 V3', $_;
        say_log(sprintf 'signal %d dB, sending with %.1f Mbit/s, receiving with %.1f Mbit/s', $signal, $out / 1000, $in / 1000) if $verbose;
        value(MalumStation::V_SIGNAL, MalumStation::signal($signal)) if $signal > 0 && $signal < 100;
        # The firmware listens for the beacons itself and only reports their absence (check_connection): at least one came since the last time.
        if ($signal > 0 && $signal < 100 && Time::HiRes::time() >= $next_quality) {
            event(MalumStation::E_QUALITY, MalumStation::quality($signal, 1));
            $next_quality = Time::HiRes::time() + 20;    # macOS gives up after 60
        }
        value(MalumStation::V_RATE, MalumStation::rate(int($out / 1000))) if $out >= 1000;
    }
    wmi_send(CMD_STATS, field(STATS_REQUEST, pack 'V2 a6 x2 x4', 1, 0, $mac_ap));    # 1: about the peer
}
sub check_connection {    # dies when the connection is over
    while (my $f = shift @keyframes) { key_frame($f) }
    my $roam = find_field(ROAMING, @{ delete $seen{+EV_ROAM} // [] }) // '';
    my $reason = length $roam >= 8 ? unpack 'x4 V', $roam : 0;
    die "the access point is out of reach\n" if $seen{+EV_KICKOUT} || $reason == 2 || $reason == 5;    # beacons missing, change failed
    while (my $f = shift @frames) {
        my $type = ord($f) & 0xfc;
        next if ($type != 0xc0 && $type != 0xa0) || length $f < 26 || substr($f, 10, 6) ne $mac_ap;
        $joined = 0;
        my $why = unpack 'x24 v', $f;
        $connection->{ended} = [$why, $type == 0xc0 ? 1 : 0] if $connection;
        die "the access point ends the connection, reason $why\n";
    }
}

# --- requests of macOS
sub create_interface { wmi_send(CMD_VDEV_CREATE, field(VDEV_CREATE, pack('V3', 0, 2, 0) . $address . "\0\0")) }    # a station
my ($wanted_address, $country) = (undef, '');
sub use_address {    # macOS may choose another one for every network
    return if !defined $wanted_address || $wanted_address eq $address;
    delete $seen{+EV_VDEV_DELETED};
    wmi_send(CMD_VDEV_DELETE, field(VDEV_DELETE, pack 'V', 0));
    wait_for(5, 'end of the old station', sub { $seen{+EV_VDEV_DELETED} });    # a new one before that stops the whole modem
    $address = $wanted_address;
    create_interface();
    $first = 1;
}
sub learn_country {    # the one most access points name
    my %votes;
    $votes{$_}++ for map { ($_->[3]{7} // '') =~ /^([A-Z]{2})/ ? $1 : () } values %network;
    my ($most) = sort { $votes{$b} <=> $votes{$a} || $a cmp $b } keys %votes;
    return if !defined $most || $most eq $country || $votes{$most} <= ($votes{$country} // 0) || $country ne '' && $votes{$most} < 3;
    say_log("country: $most");
    value(MalumStation::V_COUNTRY, MalumStation::country($country = $most));
}
sub lost {    # tells macOS why a connection or an attempt ended
    my ($c, $wanted) = @_;
    my ($why, $deauthenticated) = @{ $c->{ended} // [0, 0] };
    my $at = $c->{address};
    if (!$c->{started}) {
        event($_->[0], $_->[1]->($at, 1, $why || 1)) for [MalumStation::E_ASSOCIATED, \&MalumStation::associated], [MalumStation::E_NAME_SET, \&MalumStation::name_set],
            [MalumStation::E_CONNECTED, \&MalumStation::connected];
        return;
    }
    if (!$c->{complete}) { event(MalumStation::E_CONNECTED, MalumStation::connected($at, 1, $why || 15)) }    # 15: key exchange
    elsif (!$wanted) { event(MalumStation::E_ENDED, MalumStation::ended($at, $why || 4, $deauthenticated)) }    # 4: silence
    event(MalumStation::E_LINK, MalumStation::link_state($at, 0, $why));
}
sub end_connection { my ($wanted) = @_; my $c = $connection && { %$connection, started => 1 }; disconnect(); lost($c, $wanted) if $c }
sub serve_scan {
    my $r = MalumStation::scan_request($_[0]) or return event(MalumStation::E_SCAN_DONE, MalumStation::scan_done(1));
    my %usable = map { $_ => 1 } @CHANNELS;
    my @channels = grep { $usable{$_} } @{ $r->{channels} };
    @channels = @CHANNELS unless @{ $r->{channels} };
    my %names = map { $_ => 1 } @{ $r->{names} };
    my %told;
    $found = sub {
        my ($text) = @_;
        my $n = $network{$text};
        my $at = pack '(H2)6', split /:/, $text;
        return if $told{$text} || $n->[1] > 177 || defined $r->{address} && $r->{address} ne $at || %names && !$names{ $n->[2] };
        my ($center, undef, $width) = width($n->[3], MalumStation::mhz($n->[1]));
        $told{$text} = 1;
        event(MalumStation::E_BEACON, MalumStation::network(address => $at, channel => $n->[1], center => $center > 3000 ? ($center - 5000) / 5 : $n->[1], width => $width,
            snr => $n->[0], name => $n->[2], interval => $n->[4], cap => $n->[5], raw => $n->[6], heard_there => heard_there($n)));
    };
    my $complete = eval { !@channels || scan(\@channels, sub {
        check_connection() if $keys;
        return grep { $_->[0] != MalumStation::SCAN && $_->[0] != MalumStation::LINK_DONE } @requests;
    }) };
    my $error = $@;
    undef $found;
    my $old = Time::HiRes::time() - 60;
    $network{$_}[7] < $old && delete $network{$_} for keys %network;
    say_log(sprintf 'scan of %d channels: %d networks%s', scalar @channels, scalar keys %told, $complete ? '' : ', not complete');
    learn_country();
    event(MalumStation::E_SCAN_DONE, MalumStation::scan_done(!$complete));
    die $error if $error ne '';
}
sub serve_join {
    my $r = MalumStation::join_request($_[0]) or return say_log('join: unreadable request');
    end_connection(1) if $started || $connection;
    use_address();
    return if eval { connect_network($r); 1 };
    my $error = $@;
    chomp $error;
    say_log("join: $error");
    my $c = { address => $mac_ap // $r->{points}[0][0] // "\0" x 6, %{ $connection // {} }, started => defined $connection };
    disconnect();
    lost($c, 0);
}
sub serve_request {
    my ($kind, $argument, $bytes) = @{ shift @requests };
    my $named = { MalumStation::JOIN, 'join', MalumStation::JOIN_ABORT, 'end the attempt', MalumStation::LEAVE, 'leave', MalumStation::POWER, "power $argument" }->{$kind};
    say_log("macOS: $named") if defined $named;
    if ($kind == MalumStation::SCAN) { serve_scan($bytes) }
    elsif ($kind == MalumStation::JOIN) { serve_join($bytes) }
    elsif ($kind == MalumStation::LEAVE || $kind == MalumStation::JOIN_ABORT || $kind == MalumStation::POWER && !$argument) { end_connection(1) if $started || $connection }
    elsif ($kind == MalumStation::POWER) { inform(STATION, 0, $address) or say_log("Wi-Fi does not come back: $!") }    # macOS waits to hear that it is on
    elsif ($kind == MalumStation::ADDRESS && length $bytes == 6) { $wanted_address = $bytes }
}

if ($scan || $serve) { create_interface(); set_channels() }
if ($scan) { scan(\@CHANNELS); list_networks() }
if ($serve) {
    value(MalumStation::V_CAPABILITIES, MalumStation::capabilities());
    value(MalumStation::V_CHANNELS, MalumStation::channels(@CHANNELS));
    inform(STATION, 0, $address) or die "macOS does not get its Wi-Fi interface: $!\n";
    say_log('macOS has its Wi-Fi interface');
}
END { my $code = $?; leave(); $? = $code }
$SIG{TERM} = $SIG{INT} = sub { exit 0 };
my $end = $seconds ? Time::HiRes::time() + $seconds : 0;
while (!$end || Time::HiRes::time() < $end) {
    receive() unless @requests;
    if ($connection && !eval { check_connection(); 1 }) {
        print $@;
        end_connection(0);
    }
    serve_request() if @requests;
    if ($connection && $connection->{complete} && Time::HiRes::time() >= $next_statistics) { statistics(); $next_statistics = Time::HiRes::time() + 2 }
}
