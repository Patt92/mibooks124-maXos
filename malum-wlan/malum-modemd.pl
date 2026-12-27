#!/usr/bin/perl
# First setup of the Wi-Fi firmware, which runs on the modem processor of a Qualcomm chip. The driver itself answers for the services the modem needs before
# macOS runs programs: storage, service locator, and the file server its Wi-Fi part loads its program from (malum-kext/qcom/). Runs as root on macOS and
# talks to the modem through /dev/malum-qrtr (malum-kext/qcom/port.hpp). Perl, because macOS brings it along.
#
#   malum-modemd.pl --firmware DIR [--control SOCKET] [--seconds N] [--verbose]
#
# Over SOCKET malum-wland.pl switches the Wi-Fi firmware on and off (one line: mission or off; answer: ok or error ...).
# DIR holds the device's own board-2.bin (and wlanmdsp.mbn, which the driver reads).
use strict;
use warnings;
use Errno qw(EAGAIN EINTR ENOTCONN);
use Fcntl qw(O_RDWR);
use Getopt::Long;
use IO::Select;
use IO::Socket::UNIX;

my ($device, $firmware, $control, $seconds, $verbose) = ('/dev/malum-qrtr', undef, undef, 0, 0);
GetOptions('device=s' => \$device, 'firmware=s' => \$firmware, 'control=s' => \$control, 'seconds=i' => \$seconds, 'verbose' => \$verbose)
    or exit 2;
die "--firmware is needed\n" unless defined $firmware && -d $firmware;

use constant { DATA => 1, HELLO => 2, BYE => 3, NEW_SERVER => 4, DEL_SERVER => 5, DEL_CLIENT => 6, NOTE => 0x100, CTRL => 0xfffffffe };
my $WIFI_PORT = 0x4005;
my ($MSA_ADDRESS, $MSA_SIZE) = (0x8bc00000, 0x180000);    # wlan-region of the Mi Book S (live.dts)
$| = 1;
sub say_log { printf "%.3f %s\n", Time::HiRes::time(), join('', @_) }
use Time::HiRes ();

my $dev;
if ($device =~ /^fd:(\d+)$/) { open $dev, '+<&=', $1 or die "$device: $!\n" }
else { sysopen $dev, $device, O_RDWR or die "$device: $!\n" }

sub send_packet {
    my ($type, $src_port, $dst_node, $dst_port, $payload) = @_;
    my $record = pack('V6', $type, 1, $src_port, $dst_node, $dst_port, length $payload) . $payload;
    my $n = syswrite $dev, $record;
    return 1 if defined $n && $n == length $record;
    say_log("send to $dst_node:$dst_port failed: $!") unless $! == ENOTCONN;
    return 0;
}

# --- Wi-Fi firmware control (WLFW, service 69): announces memory and board data. Order as in Linux ath10k/qmi.c.
sub tlv { my ($t, $v) = @_; return pack('Cv', $t, length $v) . $v }
sub qmi_parse {
    my ($data) = @_;
    return unless length($data) >= 7;
    my ($type, $txn, $msg, $len) = unpack 'Cvvv', $data;
    return unless length($data) == 7 + $len;
    my ($at, %tlv) = (7);
    while ($at < length $data) {
        return if $at + 3 > length $data;
        my ($t, $l) = unpack 'Cv', substr($data, $at, 3);
        return if $at + 3 + $l > length $data;
        $tlv{$t} = substr $data, $at + 3, $l;
        $at += 3 + $l;
    }
    return { type => $type, txn => $txn, msg => $msg, tlv => \%tlv };
}
# Board data for this chip out of ath10k's board-2.bin.
sub board_data {
    my ($board, $chip) = @_;
    open my $f, '<:raw', "$firmware/board-2.bin" or return;
    my $d = do { local $/; <$f> };
    my $at = 20;    # "QCA-ATH10K-BOARD", padded
    return unless substr($d, 0, 17) eq "QCA-ATH10K-BOARD\0";
    my $want = sprintf 'bus=snoc,qmi-board-id=%x,qmi-chip-id=%x', $board, $chip;
    while ($at + 8 <= length $d) {
        my ($id, $len) = unpack 'VV', substr($d, $at, 8);
        my ($in, $end, $hit) = ($at + 8, $at + 8 + $len, 0);
        last if $end > length $d;
        while ($id == 0 && $in + 8 <= $end) {
            my ($t, $l) = unpack 'VV', substr($d, $in, 8);
            last if $in + 8 + $l > $end;
            $hit = 1 if $t == 0 && substr($d, $in + 8, $l) eq $want;
            return substr($d, $in + 8, $l) if $t == 1 && $hit;
            $in += 8 + ($l + 3 & ~3);
        }
        $at = $end + 3 & ~3;
    }
    say_log("wifi: board-2.bin has nothing for $want");
    return;
}
my %wifi;
sub wifi_request {
    my ($name, $msg, $body, $then) = @_;
    $wifi{txn} = ($wifi{txn} // 0) % 0xffff + 1;
    @wifi{qw(waiting name then)} = ($msg, $name, $then);
    send_packet(DATA, $WIFI_PORT, $wifi{node}, $wifi{port}, pack('Cvvv', 0, $wifi{txn}, $msg, length $body) . $body);
}
sub wifi_start {
    my ($node, $port) = @_;
    %wifi = (node => $node, port => $port);
    wifi_request('register', 0x20, tlv(0x10, "\1") . tlv(0x13, "\1") . tlv(0x15, pack 'V', 0x4b4e454c), sub {
        my ($q) = @_;
        my $status = length($q->{tlv}{0x10} // '') == 8 ? unpack 'V', $q->{tlv}{0x10} : 0;
        say_log(sprintf 'wifi: status 0x%x', $status);
        return wifi_ready() if $status & 2;
        wifi_request('host', 0x34, tlv(0x10, pack 'V', 0), sub {
            wifi_request('memory', 0x2d, tlv(1, pack 'VV', $MSA_ADDRESS, 0) . tlv(2, pack 'V', $MSA_SIZE), sub {
                my ($q) = @_;
                my $m = $q->{tlv}{3} // "\0";
                for my $i (0 .. ord($m) - 1) {
                    last if length $m < 1 + ($i + 1) * 13;
                    my ($a, $hi, $size, $secure) = unpack 'VVVC', substr($m, 1 + $i * 13, 13);
                    say_log(sprintf 'wifi: region 0x%x size 0x%x secure %d', $a, $size, $secure);
                    return say_log('wifi: region outside the reserved memory, stop') if $hi || $a < $MSA_ADDRESS || $a + $size > $MSA_ADDRESS + $MSA_SIZE;
                }
                select undef, undef, undef, 0.02;
                wifi_request('memory ready', 0x2e, '', sub {
                    wifi_request('capabilities', 0x24, '', sub {
                        my ($t) = $_[0]{tlv};
                        @wifi{qw(chip board)} = (unpack('V', $t->{0x10} // "\xff\0\0\0"), unpack('V', $t->{0x11} // "\xff\0\0\0"));
                        say_log(sprintf 'wifi: chip 0x%x board 0x%x firmware %s', @wifi{qw(chip board)}, ($t->{0x14} // '') =~ s/[^ -~]//gr);
                        $wifi{known} = 1;
                        wifi_board() if $wifi{msa_ready};
                    });
                });
            });
        });
    });
}
sub wifi_board {
    my $data = board_data($wifi{board}, $wifi{chip}) or return;
    my ($total, $segment, $next) = (length $data, 0);
    $next = sub {
        my $part = substr $data, 0, 6144, '';
        my $last = length $data ? 0 : 1;
        wifi_request("board data $segment", 0x25,
            tlv(1, "\1") . tlv(0x10, pack 'V', 0) . tlv(0x11, pack 'V', $total) . tlv(0x12, pack 'V', $segment++) . tlv(0x13, pack('v', length $part) . $part) . tlv(0x14, chr $last),
            $last ? sub { say_log("wifi: $total bytes of board data sent"); wifi_request('calibration', 0x26, tlv(1, "\0"), sub { say_log('wifi: waiting for the firmware') }) } : $next);
        $wifi{lenient} = $last;    # the firmware takes board data it calls malformed
    };
    $next->();
}
sub wifi_ready { say_log('wifi: FIRMWARE READY') unless $wifi{ready}++ }
sub wifi_packet {
    my ($p) = @_;
    my $q = qmi_parse($p->{data}) or return say_log('wifi: unreadable message');
    return if !defined $wifi{port} || $p->{port} != $wifi{port};
    if ($q->{type} == 4) {
        if ($q->{msg} == 0x2b) { say_log('wifi: memory accepted'); $wifi{msa_ready} = 1; wifi_board() if $wifi{known} }
        elsif ($q->{msg} == 0x21) { wifi_ready() }
        else { say_log(sprintf 'wifi: indication 0x%x', $q->{msg}) }
        return;
    }
    return if $q->{type} != 2 || !$wifi{waiting} || $q->{txn} != $wifi{txn} || $q->{msg} != $wifi{waiting};
    my ($result, $error) = unpack 'vv', $q->{tlv}{2} // "\1\0\0\0";
    my ($name, $then, $lenient) = (@wifi{qw(name then)}, delete $wifi{lenient});
    delete @wifi{qw(waiting name then)};
    if ($result && !($lenient && $error == 1) && !($name eq 'host' && $error == 94)) {
        say_log("wifi: $name refused, error $error");
        return control_answer("error $name refused, code $error");
    }
    say_log("wifi: $name ok", $result ? " (error $error ignored)" : '') if $verbose;
    $then->($q);
}

# Mission mode with the layout of the message pipes, as in Linux ath10k/snoc.c: number, direction (1 to the host, 2 from it), entries, bytes, flags.
my @PIPES = ([0, 2, 32, 2048, 0], [1, 1, 32, 2048, 0], [2, 1, 64, 2048, 0], [3, 2, 32, 2048, 0], [4, 2, 256, 256, 8], [5, 2, 1024, 64, 8],
    [6, 3, 32, 16384, 0], [7, 4, 0, 0, 8], [8, 1, 32, 2048, 0], [9, 1, 32, 2048, 0], [10, 1, 32, 2048, 0], [11, 1, 32, 2048, 0]);
# Service, direction, pipe. The last entry ends the list.
my @SERVICES = ((map { ([$_, 2, 3], [$_, 1, 2]) } 0x104, 0x102, 0x101, 0x103, 0x100), [0x001, 2, 0], [0x001, 1, 2], [0xfe00, 2, 0], [0xfe00, 1, 2],
    [0x300, 2, 4], [0x300, 1, 1], [0xfe00, 2, 5], [0x301, 1, 9], [0x302, 1, 10], [0x600, 1, 11], [0, 0, 0]);
# Write positions that get a shadow: pipe, register.
my @SHADOWS = ((map { [$_, 0x3c] } 0, 3, 4, 5, 7), (map { [$_, 0x40] } 1, 2, 7, 8, 9, 10, 11));
sub wifi_mode { my ($mode, $then) = @_; wifi_request('mode', 0x22, tlv(1, pack 'V', $mode) . tlv(0x10, "\0"), $then) }
sub wifi_mission {
    my $list = sub { my ($format, @rows) = @_; return chr(@rows) . join '', map { pack $format, @$_ } @rows };
    wifi_request('pipes', 0x23, tlv(0x11, $list->('V5', @PIPES)) . tlv(0x12, $list->('V3', @SERVICES)) . tlv(0x13, $list->('v2', @SHADOWS)), sub {
        wifi_mode(0, sub { $wifi{mission} = 1; say_log('wifi: mission mode'); control_answer('ok') });
    });
}

my ($listen, $client);
if (defined $control) {
    unlink $control;
    my $mask = umask 077;
    $listen = IO::Socket::UNIX->new(Local => $control, Listen => 4) or die "$control: $!\n";
    umask $mask;
}
sub control_answer { my ($text) = @_; return unless $client; syswrite $client, "$text\n"; close $client; undef $client }
sub control_poll {
    return control_answer('error the firmware is gone') if $client && !$wifi{ready};
    return if $client || !$listen || !IO::Select->new($listen)->can_read(0);
    $client = $listen->accept or return;
    my $line = '';
    sysread $client, $line, 64 if IO::Select->new($client)->can_read(1);
    return control_answer('error not ready') if !$wifi{ready} || $wifi{waiting};
    my $off = sub { my ($then) = @_; wifi_mode(4, sub { delete $wifi{mission}; say_log('wifi: off'); $then->() }) };
    if ($line eq "mission\n") { $wifi{mission} ? $off->(\&wifi_mission) : wifi_mission() }
    elsif ($line eq "off\n") { $wifi{mission} ? $off->(sub { control_answer('ok') }) : control_answer('ok') }
    else { control_answer('error unknown order') }
}
local $SIG{PIPE} = 'IGNORE';

syswrite $dev, pack('V6', 0x101, 1, 0, 0, 0, 4) . 'info' if $verbose && $device !~ /^fd:/;    # the driver answers with its state

my $end = $seconds ? Time::HiRes::time() + $seconds : 0;
while (!$end || Time::HiRes::time() < $end) {
    control_poll();
    my $n = sysread $dev, my $record, 1048;
    if (!defined $n) { next if $! == EAGAIN || $! == EINTR; die "read: $!\n" }
    last if $n == 0;
    next if $n < 24;
    my ($type, $node, $port, undef, $to, $size) = unpack 'V6', $record;
    my $p = { node => $node, port => $port, data => substr($record, 24) };
    if ($type == NOTE) { say_log('driver: ', $p->{data} =~ s/\s+$//r) }
    elsif ($type == DATA && $to == $WIFI_PORT) { wifi_packet($p) }
    elsif ($type == HELLO) { say_log('modem says hello') }
    elsif (($type == NEW_SERVER || $type == DEL_SERVER) && $size >= 20) {
        my (undef, $service, $instance, $at, $on) = unpack 'V5', $p->{data};
        say_log(sprintf '%s service %d instance 0x%x at %d:%d%s', $type == NEW_SERVER ? 'new' : 'gone', $service, $instance, $at, $on, $service == 69 ? '  <- Wi-Fi' : '');
        if ($service == 69 && $type == NEW_SERVER) { wifi_start($at, $on) unless ($wifi{port} // -1) == $on }
        elsif ($service == 69) { %wifi = () }
    } elsif ($verbose || $type == DATA) { say_log(sprintf 'packet type %d from %d:%d to 0x%x: %s', $type, $node, $port, $to, unpack 'H*', substr($p->{data}, 0, 64)) }
}
