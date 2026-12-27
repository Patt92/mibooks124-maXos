package MalumWpa;
# Key derivation and key messages of WPA2-Personal (IEEE 802.11-2020, 12.7) with AES-CCMP, for malum-wland.pl. Perl alone, as macOS brings no
# library for it. Tests: tests/test_wlan_wpa.py.
use strict;
use warnings;
use Digest::SHA qw(hmac_sha1);
use Exporter 'import';
our @EXPORT_OK = qw(pmk ptk unwrap key_message parse_key_message mic_ok);

# Pairwise master key: PBKDF2-HMAC-SHA1, 4096 rounds, 32 bytes. 64 hexadecimal digits are the key itself.
sub pmk {
    my ($password, $ssid) = @_;
    return pack 'H*', $password if $password =~ /^[0-9a-fA-F]{64}$/;
    die "a WPA2 password has 8 to 63 characters\n" if length $password < 8 || length $password > 63;
    my $key = '';
    for my $block (1, 2) {
        my $u = hmac_sha1($ssid . pack('N', $block), $password);
        my $t = $u;
        for (2 .. 4096) { $u = hmac_sha1($u, $password); $t ^= $u }
        $key .= $t;
    }
    return substr $key, 0, 32;
}

# (key for check sums, key for keys, key for data), 16 bytes each.
sub ptk {
    my ($pmk, $ap, $own, $ap_nonce, $own_nonce) = @_;
    my $data = join('', sort $ap, $own) . join('', sort $ap_nonce, $own_nonce);
    my $out = join '', map { hmac_sha1("Pairwise key expansion\0" . $data . chr $_, $pmk) } 0 .. 2;
    return unpack 'a16 a16 a16', $out;
}

# --- AES-128 decryption (FIPS 197), only used for a few key blocks
my (@sbox, @inverse);
sub times2 { my ($x) = @_; return ($x << 1 ^ ($x & 0x80 ? 0x1b : 0)) & 0xff }
sub multiply { my ($x, $y) = @_; my $r = 0; while ($y) { $r ^= $x if $y & 1; $x = times2($x); $y >>= 1 } return $r }
{
    my ($p, $q) = (1, 1);
    do {    # q is the inverse of p
        $p ^= times2($p);
        $q ^= $q << 1; $q ^= $q << 2; $q ^= $q << 4; $q &= 0xff;
        $q ^= 0x09 if $q & 0x80;
        my $x = $q;
        $x ^= ($q << $_ | $q >> 8 - $_) & 0xff for 1 .. 4;
        $sbox[$p] = $x ^ 0x63;
    } while ($p != 1);
    $sbox[0] = 0x63;
    $inverse[ $sbox[$_] ] = $_ for 0 .. 255;
}
my @mul = map { my $f = $_; [map { multiply($_, $f) } 0 .. 255] } 14, 11, 13, 9;
sub key_schedule {
    my @w = unpack 'C16', $_[0];
    my $round = 1;
    for my $i (4 .. 43) {
        my @t = @w[$i * 4 - 4 .. $i * 4 - 1];
        if ($i % 4 == 0) { @t = map { $sbox[$_] } @t[1, 2, 3, 0]; $t[0] ^= $round; $round = times2($round) }
        push @w, map { $w[$i * 4 - 16 + $_] ^ $t[$_] } 0 .. 3;
    }
    return \@w;
}
sub decrypt_block {
    my ($w, $block) = @_;
    my @s = unpack 'C16', $block;
    $s[$_] ^= $w->[160 + $_] for 0 .. 15;
    for my $round (reverse 0 .. 9) {
        @s = map { $inverse[ $s[$_] ] } 0, 13, 10, 7, 4, 1, 14, 11, 8, 5, 2, 15, 12, 9, 6, 3;
        $s[$_] ^= $w->[$round * 16 + $_] for 0 .. 15;
        next if $round == 0;
        @s = map {
            my @c = @s[$_ * 4 .. $_ * 4 + 3];
            map { my $r = $_; $mul[0][ $c[$r] ] ^ $mul[1][ $c[($r + 1) % 4] ] ^ $mul[2][ $c[($r + 2) % 4] ] ^ $mul[3][ $c[($r + 3) % 4] ] } 0 .. 3
        } 0 .. 3;
    }
    return pack 'C16', @s;
}
# AES key wrap (RFC 3394), backwards. undef: wrong key or damaged.
sub unwrap {
    my ($key, $data) = @_;
    return if length $data < 24 || length($data) % 8;
    my $w = key_schedule($key);
    my ($a, @r) = unpack '(a8)*', $data;
    for my $j (reverse 0 .. 5) {
        for my $i (reverse 1 .. @r) {
            my $t = pack 'NN', 0, @r * $j + $i;
            ($a, $r[$i - 1]) = unpack 'a8 a8', decrypt_block($w, ($a ^ $t) . $r[$i - 1]);
        }
    }
    return $a eq "\xa6" x 8 ? join('', @r) : undef;
}

# --- key messages (EAPOL-Key, 12.7.2). info: bit 3 pairwise, 6 install, 7 answer wanted, 8 check sum, 9 secure, 12 data encrypted
sub key_message {
    my ($info, $replay, $nonce, $data, $kck) = @_;
    my $body = pack('C n n a8 a32 x16 x8 x8 x16 n', 2, $info, 0, $replay, $nonce, length $data) . $data;
    my $message = pack('C C n', 1, 3, length $body) . $body;
    substr $message, 81, 16, substr hmac_sha1($message, $kck), 0, 16;
    return $message;
}
sub parse_key_message {
    my ($m) = @_;
    return if length $m < 99;
    my (undef, $type, $len, $kind, $info, undef, $replay, $nonce, $mic, $size) = unpack 'C C n C n n a8 a32 x16 x8 x8 a16 n', $m;
    return if $type != 3 || $kind != 2 || 4 + $len > length $m || 95 + $size > $len;
    return { info => $info, replay => $replay, nonce => $nonce, mic => $mic, data => substr($m, 99, $size), bytes => substr($m, 0, 4 + $len) };
}
sub mic_ok {
    my ($k, $kck) = @_;
    my $m = $k->{bytes};
    substr $m, 81, 16, "\0" x 16;
    return substr(hmac_sha1($m, $kck), 0, 16) eq $k->{mic};
}
1;
