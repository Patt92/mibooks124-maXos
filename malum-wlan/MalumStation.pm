package MalumStation;
# What macOS' Wi-Fi (IO80211Family of macOS 27) and malum-wland.pl tell each other through the kernel driver: requests, answers, events
# (malum-kext/wifi_messages.hpp). Layouts from Pectin (github.com/Cosmo/pectin, 60541f9) by Cosmo, used with permission.
use strict;
use warnings;

use constant { SCAN => 1, SCAN_ABORT => 2, JOIN => 3, JOIN_ABORT => 4, LEAVE => 5, POWER => 6, ADDRESS => 7, LINK_DONE => 8 };
use constant { V_CAPABILITIES => 0, V_COUNTRY => 1, V_NETWORK => 2, V_DETAILS => 3, V_SIGNAL => 4, V_CHANNEL => 5, V_RATE => 6, V_CHANNELS => 7 };
use constant { E_QUALITY => 0x27, E_BEACON => 0xc9, E_ENDED => 0xcb, E_ASSOCIATED => 0xd3, E_NAME_SET => 0xd4, E_CONNECTED => 0xd5, E_LINK => 0xd8, E_SCAN_DONE => 0xed };
use constant { NOISE => -95, ELEMENTS_MOST => 1980 };    # dBm, as ath10k assumes; bytes

sub mhz { my ($channel) = @_; return $channel == 14 ? 2484 : $channel < 14 ? 2407 + 5 * $channel : 5000 + 5 * $channel }
sub signal_dbm { my ($snr) = @_; my $dbm = $snr + NOISE; return $dbm > -1 ? -1 : $dbm < -127 ? -127 : $dbm }

# Channel, center of the band in use and width in Broadcom's 16 bits, which macOS uses for every radio.
sub chanspec {
    my ($channel, $center, $width) = @_;
    my ($code, $below) = @{ { 20 => [2, 0], 40 => [3, 2], 80 => [4, 6] }->{$width} // die "width $width\n" };
    return ($channel > 14 ? 0xc000 : 0) | $code << 11 | ($channel - $center + $below) / 4 << 8 | $center;
}
sub chanspec_channel {    # undef: not one
    my ($spec) = @_;
    my ($center, $code, $side) = ($spec & 0xff, $spec >> 11 & 7, $spec >> 8 & 7);
    return if $code < 2 || $code > 4 || $side >= 1 << $code - 2;
    my $channel = $center + 4 * $side - 2 * ((1 << $code - 2) - 1);
    return $channel >= 1 && $channel <= 196 ? $channel : undef;
}

# --- answers
# AES-CCMP; short slots and preambles, WPA2; WMM, short pauses; bit 46: a scan ends with an event; the last two are Apple's own base flags.
sub capabilities { return pack 'V C10 x14', 1, 0x0c, 0x46, 0x61, 0, 0, 0x40, 0, 0, 1, 2 }
sub country { my ($two) = @_; return pack 'V a2 x', 1, $two }
sub channels { return join '', map { pack 'v2', $_, 0x02 | ($_ > 14 ? 0x10 : 0x08) | ($_ >= 52 && $_ <= 144 ? 0x100 : 0x80) } @_ }
# A network: address, channel, center, width, snr, name, beacon interval, capabilities, elements as received; heard_there: on its own channel, as
# macOS ignores the signal of others. Also the event E_BEACON. Marks 0x1000, 0x2000, 0x4000: noise, distance and signal are known.
sub network {
    my (%n) = @_;
    my $elements = $n{raw};
    while (length $elements > ELEMENTS_MOST) {    # whole elements only
        my ($at, $cut) = (0, 0);
        while ($at + 2 <= length $elements) { $at += 2 + ord substr $elements, $at + 1, 1; last if $at > ELEMENTS_MOST; $cut = $at }
        $elements = substr $elements, 0, $cut;
    }
    my $signal = signal_dbm($n{snr});
    return pack('V v a32 C2 x a6 x l< s<2 v2 x4 V', length $elements, chanspec(@n{qw(channel center width)}), $n{name}, length $n{name}, $n{channel},
        $n{address}, $signal, NOISE, $signal - NOISE, @n{qw(interval cap)}, 0x7002 | ($n{heard_there} ? 0x40 : 0)) . $elements;
}
sub details {    # what the connection can do; the security element as sent
    my ($channel, $rsn) = @_;
    return pack('V v x2', 1, 8) . join('', map { pack 'V3', 1, $_, 0 } 6, 9, 12, 18, 24, 36, 48, 54) . "\0" x 84
        . pack('V C2 x10 V v x78', 1, 0xff, 0xff, $channel > 14 ? (1, 0xfffa) : (0, 0)) . pack 'a260', $rsn;
}
sub signal { my ($snr) = @_; my $s = signal_dbm($snr); return pack 'V2 x4 l< x12 l< x20', 1, 1, $s, $s }
sub channel {
    my ($channel, $width) = @_;
    return pack 'V4', 1, 1, $channel, ($channel > 14 ? 0x10 : 0x08) | { 20 => 2, 40 => 4, 80 => 0x400 }->{$width};
}
sub rate { my ($mbit) = @_; return pack 'V3 x12', 1, 1, $mbit }

# --- events; $why: 0 or an 802.11 reason
sub status { my ($base, $code) = @_; return $code ? $base + $code : 0 }
sub associated { my ($address, $failed, $why) = @_; return pack 'v2 C a6 x9 V2', $failed, $why, 1, $address, status(0xe0820400, $failed), status(0xe0821000, $why) }
sub name_set { my ($address, $failed, $why) = @_; return pack 'v2 a6 x2 V2', $failed, $why, $address, status(0xe0820400, $failed), status(0xe0821000, $why) }
sub connected { my ($address, $failed, $why) = @_; return pack 'v2 a6 x154', $failed, $why, $address }
sub link_state { my ($address, $up, $why) = @_; return pack 'a6 C x V x4', $address, $up, $why >= 1 && $why <= 9 ? $why - 1 : 0xff }
sub ended { my ($address, $why, $deauthenticated) = @_; return pack 'x8 v a6 C x3', $why, $address, $deauthenticated }
# Only what WCLNetManager::handleLqmUpdate (26C91) needs to see that the access point is still there: beacons received since the last event, both
# marks that the counters are valid; and the signal. Everything else stays marked as not known. airportd hears of every one (RSSI_CHANGED).
sub quality {
    my ($snr, $beacons) = @_;
    my $d = pack 'C x3 l< x584', 1, signal_dbm($snr);
    substr($d, 0x78, 4) = pack 'V', $beacons;
    substr($d, 0x80, 1) = "\1";
    substr($d, 0x230, 2) = "\1\1";
    return $d;
}
sub scan_done { my ($failed) = @_; return pack 'V', $failed ? 0xe0820401 : 0 }

# --- requests
sub scan_request {    # address or undef, channels, names
    my ($d) = @_;
    return if length $d < 20;
    my (undef, $address, $channels, $names) = unpack 'V a6 x2 V2', $d;
    return if $channels > 256 || $names > 10 || length $d != 20 + 4 * $channels + 36 * $names;
    my %seen;
    my @channels = grep { $_ >= 1 && $_ <= 177 && !$seen{$_}++ } unpack 'x20 ' . 'vx2' x $channels, $d;
    my @names = map { my ($n, $name) = unpack 'V a32', substr $d, 20 + 4 * $channels + 36 * $_, 36; substr $name, 0, $n <= 32 ? $n : 32 } 0 .. $names - 1;
    return { address => $address eq "\0" x 6 || $address eq "\xff" x 6 ? undef : $address, channels => \@channels, names => [grep { $_ ne '' } @names] };
}
sub join_request {    # name, security (open, wpa2, other), key and its kind, access points as [address, channel]
    my ($d) = @_;
    return if length $d != 0x6fc;
    my ($security, $length, $name) = unpack 'x20 V x4 V a32', $d;
    my ($key_length, $kind) = unpack 'x68 V2', $d;
    my $count = unpack 'x532 V', $d;
    return if $length < 1 || $length > 32 || $count > 10 || $key_length > 64;
    my @points = map { my ($address, $spec) = unpack 'x4 a6 x6 v', substr $d, 0x218 + 18 * $_, 18; [$address, chanspec_channel($spec)] } 0 .. $count - 1;
    return { name => substr($name, 0, $length), security => $security <= 1 ? 'open' : $security & 0x18a ? 'wpa2' : 'other',
        key => substr($d, 0x50, $key_length), kind => { 6 => 'pmk', 9 => 'password' }->{$kind} // 'none', points => \@points };
}
1;
