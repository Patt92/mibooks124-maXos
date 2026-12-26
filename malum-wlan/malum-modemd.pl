#!/usr/bin/perl
# File server for the modem processor of a Qualcomm chip, which loads the Wi-Fi firmware from it, and the first setup of that firmware. The driver itself answers for storage and the
# service locator (malum-kext/qcom/qmi.hpp), as the modem needs them before macOS runs programs. Runs as root on macOS and talks to the modem through /dev/malum-qrtr (malum-kext/qcom/port.hpp). Perl, because macOS brings it along.
#
#   malum-modemd.pl --firmware DIR --state DIR [--seconds N] [--verbose]
#
# DIR holds the device's own wlanmdsp.mbn and board-2.bin. Protocol as in linux-msm/tqftpserv.
use strict;
use warnings;
use Errno qw(EAGAIN EINTR ENOTCONN);
use Fcntl qw(O_RDWR O_RDONLY O_WRONLY O_CREAT SEEK_SET);
use Getopt::Long;

my ($device, $firmware, $state, $seconds, $verbose) = ('/dev/malum-qrtr', undef, undef, 0, 0);
GetOptions('device=s' => \$device, 'firmware=s' => \$firmware, 'state=s' => \$state, 'seconds=i' => \$seconds, 'verbose' => \$verbose)
    or exit 2;
die "--firmware and --state are needed\n" unless defined $firmware && -d $firmware && defined $state;
mkdir $state, 0700 unless -d $state;

use constant { DATA => 1, HELLO => 2, BYE => 3, NEW_SERVER => 4, DEL_SERVER => 5, DEL_CLIENT => 6, NOTE => 0x100, CTRL => 0xfffffffe };
my ($TFTP_PORT, $WIFI_PORT) = (0x4002, 0x4005);
my ($MSA_ADDRESS, $MSA_SIZE) = (0x8bc00000, 0x180000);    # wlan-region of the Mi Book S (live.dts)
my $next_port = 0x4100;
my %session;    # local port => file transfer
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
sub publish { my ($service, $instance, $port) = @_; send_packet(NEW_SERVER, CTRL, 0, CTRL, pack('V5', NEW_SERVER, $service, $instance, 1, $port)) }

# --- file server: TFTP with block size, window, range and offset
sub tftp_error { my ($s, $code, $text) = @_; send_packet(DATA, $s->{local}, $s->{node}, $s->{port}, pack('nn', 5, $code) . "$text\0") }
sub tftp_open {
    my ($path, $write) = @_;
    return if $path =~ m{(^|/)\.\.(/|$)|//|[^ -~]};
    if ($path =~ s{^/readwrite/}{}) {
        return if $path eq '' || $path =~ m{^/};
        my $dir = $state;
        my @part = split m{/}, $path;
        pop @part;
        for (@part) { $dir .= "/$_"; mkdir $dir, 0700 if $write && !-d $dir }
        sysopen my $f, "$state/$path", $write ? O_WRONLY | O_CREAT : O_RDONLY, 0600 or return;
        return $f;
    }
    return if $write;
    return unless $path =~ s{^/readonly/(?:firmware/image|vendor/firmware_mnt/image|vendor/firmware)/}{};
    sysopen my $f, "$firmware/$path", O_RDONLY or return;
    return -f $f ? $f : undef;
}
sub tftp_block {
    my ($s, $block) = @_;    # false: nothing left
    my $from = ($block - 1) * $s->{blksize};
    my $want = $s->{blksize};
    if ($s->{rsize}) {
        my $left = $s->{rsize} - $from;
        return 0 if $left < 0;
        $want = $left if $left < $want;
    }
    sysseek $s->{file}, $s->{seek} + $from, SEEK_SET;
    my $data = '';
    if ($want) { my $n = sysread $s->{file}, $data, $want; return tftp_error($s, 0, 'read error') && 0 unless defined $n }
    send_packet(DATA, $s->{local}, $s->{node}, $s->{port}, pack('nn', 3, $block & 0xffff) . $data);
    $s->{sent} += length $data;
    if (length $data < $s->{blksize}) { $s->{last} = $block; return 0 }
    return 1;
}
sub tftp_request {
    my ($p) = @_;
    my $op = length $p->{data} >= 2 ? unpack 'n', $p->{data} : 0;
    my %s = (node => $p->{node}, port => $p->{port}, local => $next_port, blksize => 512, wsize => 1, rsize => 0, seek => 0, sent => 0, timeoutms => 1000);
    $next_port = $next_port >= 0x7fff ? 0x4100 : $next_port + 1;
    if ($op == 5) { return say_log('files: the modem reports: ', substr($p->{data}, 4) =~ s/[^ -~]/./gr) }
    return say_log("files: unexpected operation $op") unless $op == 1 || $op == 2;
    my ($name, $mode, @opt) = split /\0/, substr($p->{data}, 2), -1;
    pop @opt if @opt % 2;    # what follows the last NUL
    return tftp_error(\%s, 4, 'Only octet mode supported') unless defined $mode && lc $mode eq 'octet';
    my %opt = @opt;
    for (qw(blksize wsize rsize seek timeoutms)) {
        next unless defined $opt{$_};
        return tftp_error(\%s, 8, 'Option negotiation failed') unless $opt{$_} =~ /^\d{1,9}$/;
        $s{$_} = $opt{$_} + 0;
    }
    return tftp_error(\%s, 8, 'Option negotiation failed') if $s{blksize} < 8 || $s{blksize} > 8188 || $s{wsize} < 1 || $s{wsize} > 64;
    my $f = tftp_open($name, $op == 2);
    say_log('files: ', $op == 2 ? 'write ' : 'read ', $name, ' ', join(' ', map { "$_=$opt{$_}" } sort keys %opt), $f ? '' : ' -> not there');
    return tftp_error(\%s, $op == 2 ? 2 : 1, $op == 2 ? 'Access violation' : 'file not found') unless $f;
    @s{qw(file write name expected)} = ($f, $op == 2, $name, 1);
    $session{ $s{local} } = \%s;
    if (@opt) {
        my $ack = pack 'n', 6;
        $ack .= "blksize\0$s{blksize}\0timeoutms\0$s{timeoutms}\0";
        $ack .= "tsize\0" . ($op == 2 ? $opt{tsize} : -s $f) . "\0" if defined $opt{tsize};
        $ack .= "wsize\0$s{wsize}\0";
        $ack .= "rsize\0$s{rsize}\0" if $s{rsize};
        $ack .= "seek\0$s{seek}\0" if defined $opt{seek};
        send_packet(DATA, $s{local}, $s{node}, $s{port}, $ack);
    } elsif ($op == 1) { tftp_block(\%s, 1) }
    else { send_packet(DATA, $s{local}, $s{node}, $s{port}, pack 'nn', 4, 0) }
}
sub tftp_transfer {
    my ($s, $p) = @_;
    return if $p->{node} != $s->{node} || $p->{port} != $s->{port} || length $p->{data} < 4;
    my ($op, $block) = unpack 'nn', $p->{data};
    my $done = 0;
    if ($op == 5) {    # 9: the modem only wanted the size
        say_log("files: $s->{name}: modem ends the transfer, code $block ", substr($p->{data}, 4) =~ s/[^ -~]/./gr) if $block != 9 || $verbose;
        $done = 1;
    } elsif ($op == 4 && !$s->{write}) {
        $block += 0x10000 while $block + 0x8000 < ($s->{acked} // 0);    # block numbers wrap
        $s->{acked} = $block;
        if (defined $s->{last} && $block >= $s->{last}) { say_log("files: $s->{name}: $s->{sent} bytes sent"); $done = 1 }
        else { for my $b ($block + 1 .. $block + $s->{wsize}) { tftp_block($s, $b) or last } }
    } elsif ($op == 3 && $s->{write}) {
        if ($block != ($s->{expected} & 0xffff)) { tftp_error($s, 4, 'Block number out of sequence'); $done = 1 }
        else {
            my $data = substr $p->{data}, 4;
            sysseek $s->{file}, $s->{seek} + ($s->{expected} - 1) * $s->{blksize}, SEEK_SET;
            my $short = length $data < $s->{blksize};
            if (length $data && (syswrite($s->{file}, $data) // -1) != length $data) { tftp_error($s, 3, 'Disk full or write error'); $done = 1 }
            else { send_packet(DATA, $s->{local}, $s->{node}, $s->{port}, pack 'nn', 4, $block) if $short || $s->{expected} % $s->{wsize} == 0 }
            $s->{expected}++;
            $done ||= $short;
        }
    } else { tftp_error($s, 4, 'Unexpected operation'); $done = 1 }
    delete $session{ $s->{local} } if $done;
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
    if ($result && !($lenient && $error == 1) && !($name eq 'host' && $error == 94)) { return say_log("wifi: $name refused, error $error") }
    say_log("wifi: $name ok", $result ? " (error $error ignored)" : '') if $verbose;
    $then->($q);
}

my $announced = 0;    # possible once driver and modem have greeted each other
sub announce {
    $announced = publish(4096, 1, $TFTP_PORT);
    say_log('file server announced') if $announced;
}
announce();
syswrite $dev, pack('V6', 0x101, 1, 0, 0, 0, 4) . 'info' if $verbose && $device !~ /^fd:/;    # the driver answers with its state

my $end = $seconds ? Time::HiRes::time() + $seconds : 0;
while (!$end || Time::HiRes::time() < $end) {
    announce() unless $announced;
    my $n = sysread $dev, my $record, 1048;
    if (!defined $n) { next if $! == EAGAIN || $! == EINTR; die "read: $!\n" }
    last if $n == 0;
    next if $n < 24;
    my ($type, $node, $port, undef, $to, $size) = unpack 'V6', $record;
    my $p = { node => $node, port => $port, data => substr($record, 24) };
    if ($type == NOTE) { say_log('driver: ', $p->{data} =~ s/\s+$//r) }
    elsif ($type == DATA && $to == $TFTP_PORT) { tftp_request($p) }
    elsif ($type == DATA && $to == $WIFI_PORT) { wifi_packet($p) }
    elsif ($type == DATA && $session{$to}) { tftp_transfer($session{$to}, $p) }
    elsif ($type == HELLO) {    # the modem came up again and has forgotten the services
        say_log('modem says hello');
        %session = ();
        announce();
    } elsif (($type == NEW_SERVER || $type == DEL_SERVER) && $size >= 20) {
        my (undef, $service, $instance, $at, $on) = unpack 'V5', $p->{data};
        say_log(sprintf '%s service %d instance 0x%x at %d:%d%s', $type == NEW_SERVER ? 'new' : 'gone', $service, $instance, $at, $on, $service == 69 ? '  <- Wi-Fi' : '');
        if ($service == 69 && $type == NEW_SERVER) { wifi_start($at, $on) unless ($wifi{port} // -1) == $on }
        elsif ($service == 69) { %wifi = () }
    } elsif ($verbose || $type == DATA) { say_log(sprintf 'packet type %d from %d:%d to 0x%x: %s', $type, $node, $port, $to, unpack 'H*', substr($p->{data}, 0, 64)) }
}
