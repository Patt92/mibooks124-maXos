#!/usr/bin/perl
# Brings up the Adreno 680 of the Mi Book S through /dev/malum-gpu (boot-arg malum_gpu_port=1), stage by stage: clocks, address translation, the
# power controller (GMU) and its messages. Order and values: Linux v6.12 drivers/gpu/drm/msm/adreno (a6xx_gmu.c, a6xx_hfi.c), gpucc-sm8150.c, and the
# registers of this device while Linux ran the GPU (2026-12-26). Will move into the kernel driver.
use strict;
use warnings;
no warnings qw(portable once);
my $FIRMWARE = $ARGV[0] // '/usr/local/malum/gpu-firmware';
open my $dev, '+<:raw', '/dev/malum-gpu' or die "/dev/malum-gpu: $!\n";
$| = 1;
use constant { GPU => 0, GMU => 1, PDC => 2, PDCSEQ => 3, GPUCC => 4, SMMU => 5, GCC => 6, VOTES => 7 };
use constant { READ => 1, WRITE => 2, WAIT => 3, PAUSE => 4, BUFFER => 5, IN => 6, OUT => 7, BARRIER => 8 };

sub call { my ($bytes, $answer) = @_; defined syswrite $dev, $bytes or die "write: $!\n"; return '' unless $answer; defined sysread($dev, my $d, $answer) or die "read: $!\n"; return $d }
my @step;
sub add { my ($op, $window, $offset, $value, $mask) = @_; push @step, pack 'V4', $op | $window << 8, $offset, $value // 0, $mask // 0; run() if @step == 1000 }
sub run { my $what = shift // 'steps'; return () unless @step; my $n = @step; my ($done, $error, @v) = unpack 'V*', call(join('', splice @step), 8192); die "$what: step $done of $n: error $error, last value " . sprintf("0x%08x\n", $v[-1] // 0) if $error; return @v }
sub wr { my ($w, $o, $v) = @_; add(WRITE, $w, $o, $v) }
sub rd { my ($w, $o) = @_; run(); add(READ, $w, $o); return (run())[0] }
sub wait_for { my ($what, $w, $o, $value, $mask) = @_; add(WAIT, $w, $o, $value, $mask); my @v = run($what); printf "  %s: 0x%08x\n", $what, $v[-1] }
sub or_bits { my ($w, $o, $bits) = @_; wr($w, $o, rd($w, $o) | $bits); run() }
sub gmu { my ($r, $v) = @_; wr(GMU, $r << 2, $v) }
sub gmu_rd { return rd(GMU, $_[0] << 2) }
sub rscc { my ($r, $v) = @_; wr(GMU, 0x23000 + ($r << 2), $v) }
sub buffer { my ($pages) = @_; run(); my ($number, $lo, $hi) = unpack 'V3', call(pack('V4', BUFFER, $pages, 0, 0), 12); return ($number, $lo | $hi << 32) }
sub copy_in { my ($number, $offset, $bytes) = @_; run(); $bytes .= "\0" x (-length($bytes) & 3); while (length $bytes) { my $part = substr $bytes, 0, 65536, ''; call(pack('V4', IN, $number, $offset, length $part) . $part); $offset += length $part } }
sub copy_out { my ($number, $offset, $size) = @_; run(); return call(pack('V4', OUT, $number, $offset, $size), $size) }
sub slurp { my ($p) = @_; open my $f, '<:raw', $p or die "$p: $!\n"; local $/; return <$f> }

# --- clocks and power of the block (CX)
print "clocks\n";
or_bits(GCC, 0x004, 1);          # GCC_GPU_CFG_AHB_CLK
or_bits(VOTES, 4, 3 << 15);      # GPLL0 and GPLL0/2 for the GPU
or_bits(GCC, 0x028, 3);
or_bits(GPUCC, 0x1078, 1);       # AHB
if (rd(GPUCC, 0x106c) & 1 << 31) {    # left on by an earlier run: all of it off once, or the GMU does not start the core
    gmu(0x5000, 1);
    wr(GPUCC, 0x1508, rd(GPUCC, 0x1508) | 1);    # GX: outputs held, then its power
    or_bits(GPUCC, 0x100c, 1);
    add(PAUSE, 0, 0, 1000);
    or_bits(GPUCC, 0x106c, 1);
    wait_for('CX power domain off', GPUCC, 0x106c, 0, 0x80000000);
    add(PAUSE, 0, 0, 1000);
    wr(GPUCC, 0x100c, rd(GPUCC, 0x100c) & ~1);
    wr(GPUCC, 0x1508, rd(GPUCC, 0x1508) & ~1);
}
wr(GPUCC, 0x106c, rd(GPUCC, 0x106c) & ~1);
wait_for('CX power domain', GPUCC, 0x106c, 0x80000000, 0x80000000);
or_bits(GCC, $_, 1) for 0x00c, 0x018, 0x154;    # memory NoC, DVM, AXI
wr(GPUCC, 0x1124, 0x602);        # GMU clock: GPLL0/2 / 1.5 = 200 MHz
wr(GPUCC, 0x1120, 1);
wait_for('GMU clock source', GPUCC, 0x1120, 0, 1);
or_bits(GPUCC, 0x109c, 1);       # CXO
wr(GPUCC, 0x1098, 0x6221);       # CX GMU, with Linux' wake and sleep delays
wait_for('GMU clock', GPUCC, 0x1098, 0, 0x80000000);
printf "  GMU registers: general7 0x%x, reset 0x%x, sptprac 0x%x\n", map { gmu_rd($_) } 0x51cc, 0x5000, 0x50d0;

gmu(0x5000, 1);                  # an earlier run may have left it running
run();

# --- memory of the GMU and its translation (stream 5, context bank 1)
our ($mem, $at) = buffer(256);
printf "memory: buffer %d at 0x%x\n", $mem, $at;
my %part = (icache => [0x10000, 0x3c000, 0x4000], dcache => [0x4c000, 0x3c000, 0x44000], dummy => [0x88000, 0x1000, 0x60000000], log => [0x89000, 0x4000, 0x60001000],
    hfi => [0x8d000, 0x4000, 0x60005000]);
my %table = (0 => {});           # page of the buffer => { index => entry }; page 0: level 0
my $next = 1;
sub map_page {
    my ($iova, $phys, $any) = @_;    # any: also for the GPU's unprivileged accesses
    my $t = 0;
    for my $shift (39, 30, 21) {
        my $i = $iova >> $shift & 511;
        $table{$t}{$i} //= do { $table{$next} = {}; ($at + 0x1000 * $next++) | 3 };
        $t = (($table{$t}{$i} & ~0xfff) - $at) >> 12;
    }
    $table{$t}{ $iova >> 12 & 511 } = $phys | 1 << 11 | 1 << 10 | 2 << 8 | ($any ? 1 << 6 : 0) | 3;    # not global, accessed, outer shareable, not cached
}
for my $p (values %part) { my ($offset, $size, $iova) = @$p; map_page($iova + $_ * 4096, $at + $offset + $_ * 4096) for 0 .. $size / 4096 - 1 }
for my $t (keys %table) { copy_in($mem, 0x1000 * $t, join '', map { pack 'Q<', $table{$t}{$_} // 0 } 0 .. 511) }
sub context {
    my ($bank, $table, $asid, $tcr, $sctlr) = @_;
    my $base = 0x8000 + 0x1000 * $bank;
    wr(SMMU, $base, 0);
    wr(SMMU, 0x1800 + 4 * $bank, 1);
    wr(SMMU, 0x1000 + 4 * $bank, 0x0001f300);
    wr(SMMU, $base + 0x10, 0x00038075);
    wr(SMMU, $base + 0x30, $tcr);
    wr(SMMU, $base + 0x20, $table & 0xffffffff);
    wr(SMMU, $base + 0x24, $table >> 32 | $asid << 16);
    wr(SMMU, $base + 0x28, 0);
    wr(SMMU, $base + 0x2c, $asid << 16);
    wr(SMMU, $base + 0x38, 0xf404ff44);
    wr(SMMU, $base + 0x3c, 0xffffffff);
    wr(SMMU, $base + 0x58, 0xffffffff);
    wr(SMMU, $base, $sctlr);
}
printf "  SMMU before: sCR0 0x%x, ID 0x%x 0x%x\n", map { rd(SMMU, $_) } 0, 0x20, 0x24;
for (0 .. 7) { wr(SMMU, 0x800 + 4 * $_, 0); wr(SMMU, 0xc00 + 4 * $_, 0x20000) }    # nothing passes unless named below
context(1, $at, 1, 0x00802010, 0x167);
wr(SMMU, 0xc04, 1);
wr(SMMU, 0x804, 0x8c000005);
wr(SMMU, 0x10, 0x51c);
wr(SMMU, 0x68, 0xffffffff);
wr(SMMU, 0x70, 0xffffffff);
wait_for('SMMU invalidation', SMMU, 0x74, 0, 1);
wr(SMMU, 0, 0x002b1c06);
add(BARRIER, 0, 0);
run('SMMU');
sub faults { my ($bank) = @_; my $b = 0x8000 + 0x1000 * $bank; return sprintf 'bank %d: fault 0x%x at 0x%x%08x, global 0x%x', $bank, rd(SMMU, $b + 0x58), rd(SMMU, $b + 0x64), rd(SMMU, $b + 0x60), rd(SMMU, 0x48) }

# --- sequences for the power manager (a6xx_gmu_rpmh_init)
print "power sequences\n";
rscc(4, 1 << 24);
rscc(@$_) for [0x0b, 1], [0x0e, 0], [0x0d, 0], [0x10, 0], [0x0f, 0], [0x12, 0x80000000], [0x11, 0], [0x100, 0], [8, 0x4520], [9, 0x4510], [0x0a, 0x4514],
    [0x180, 0xa7a506a0], [0x181, 0xa1e6a6e7], [0x182, 0xa2e081e1], [0x183, 0xe9a982e2], [0x184, 0x0020e8a8];
my @seq = (0xfebea1e1, 0xa5a4a3a2, 0x8382a6e0, 0xbce3e284, 0x002081fc);
wr(PDCSEQ, 4 * $_, $seq[$_]) for 0 .. 4;
sub pdc { my ($r, $v) = @_; wr(PDC, $r << 2, $v) }
for ([0x1572, 1, 0, 0], [0x15d6, 2, 3, 3]) {
    my ($base, @data) = @$_;
    pdc($base + 1, 7);
    pdc($base + 2, 0);
    pdc($base, 0);
    my @address = (0x30010, 0x30000, 0x30090);
    for my $i (0 .. 2) { pdc($base + 3 + 4 * $i, 0x10108); pdc($base + 4 + 4 * $i, $address[$i]); pdc($base + 5 + 4 * $i, $data[$i]) }
}
pdc(0x1148, 0);
pdc(0x1140, 0x80000001);
add(BARRIER, 0, 0);
gmu(0x9307, 1);
wait_for('power manager off', GMU, 0x23000 + (4 << 2), 1 << 16, 1 << 16);
gmu(0x9307, 0);

# --- start of the GMU firmware (a6xx_gmu_fw_start)
print "GMU firmware\n";
gmu(0x9304, 0xffffffff);
gmu(0x9306, 0xffffffff);
gmu(0x51cc, 1);
gmu(0x9307, 2);
wait_for('power manager on', GMU, 0x9308 << 2, 2, 2);
wait_for('its sequence', GMU, 0x23000 + (0x101 << 2), 0, 0xffffffff);
gmu(0x9307, 0);
my $fw = slurp("$FIRMWARE/a680_gmu.bin");
while (length $fw >= 16) {
    my ($to, $size, $type) = unpack 'V3', substr $fw, 0, 16, '';
    my $data = substr $fw, 0, $size, '';
    next unless $size;
    if ($to < 0x4000) { my $r = 0xc00 + ($to >> 2); gmu($r++, $_) for unpack 'V*', $data }
    elsif ($to >= 0x40000 && $to < 0x44000) { my $r = 0x1c00 + ($to - 0x40000 >> 2); gmu($r++, $_) for unpack 'V*', $data }
    else {
        my ($hit) = grep { $to >= $_->[2] && $to + $size <= $_->[2] + $_->[1] } values %part or die sprintf "firmware block for 0x%x\n", $to;
        copy_in($mem, $hit->[0] + $to - $hit->[2], $data);
    }
}
run('firmware');
gmu(0x501c, 0);
gmu(0x5001, 2);
my $hfi = $part{hfi};
sub queue { my ($iova, $id) = @_; return pack 'V12', 1, $iova, 10 << 8 | $id, 0x400, 0, 0, 1, 1, 1, 0, 0, 0 }    # as Linux: status, address, type, words, message size, ...
copy_in($mem, $hfi->[0], pack('V6', 0, 0x78, 6, 12, 2, 2) . queue(0x60006000, 0) . queue(0x60007000, 1));
gmu(0x5185, $hfi->[2]);
gmu(0x5184, 1);
gmu(0x9311, 1 << 31 | 0xa << 18 | 0xa0);
gmu(0x502d, 0x4052);
gmu(0x5182, 0x06080100);          # chip number in the GMU's notation: 6.8.0.1
gmu(0x5100, $part{log}[2] | 3);
gmu(0x4c0f, 1);
gmu(0x4c00, 1);
gmu(0x4c01, 1);
gmu(0x50c0, 0x09c40400);
gmu(0x50e8, gmu_rd(0x50e8) | 0xf11);
run();
my $version = gmu_rd(0x1c00 + 0xff8);
printf "  firmware 0x%x\n", $version;
gmu(0x5000, 1);
gmu(0x5101, 0);
gmu(0x5000, 0);
eval { $version <= 0x20010004 ? wait_for('GMU runs', GMU, 0x501c << 2, 0xbabeface, 0xffffffff) : wait_for('GMU runs', GMU, 0x501c << 2, 0x100, 0x1ff); 1 }
    or die $@, '  ', faults(1), "\n";
gmu(0x5186, 1);
eval { wait_for('message queues', GMU, 0x5180 << 2, 1, 1); 1 } or die $@, '  ', faults(1), "\n";

# --- messages (a6xx_hfi.c)
my ($write, $read, $sequence) = (0, 0, 0);
sub message {
    my ($name, $id, @words) = @_;
    my $serial = ++$sequence % 0xfff;
    my @m = ($serial << 20 | (1 + @words) << 8 | $id, @words);
    push @m, 0xfafafafa while @m % 4;
    copy_in($mem, $hfi->[0] + 0x1000 + 4 * $write, pack 'V*', @m);
    $write += @m;
    copy_in($mem, $hfi->[0] + 24 + 4 * 11, pack 'V', $write);
    gmu(0x5194, 1);
    eval { add(WAIT, GMU, 0x5192 << 2, 1, 1); run($name); 1 } or die $@, '  ', faults(1), "\n";
    gmu(0x5191, 1);
    my $top = unpack 'V', copy_out($mem, $hfi->[0] + 72 + 4 * 11, 4);
    while ($read < $top) {
        my ($head, @r) = unpack 'V4', copy_out($mem, $hfi->[0] + 0x2000 + 4 * $read, 16);
        printf "  %s: answer 0x%x to 0x%x, error %d\n", $name, $head, $r[0], $r[1];
        die "refused\n" if ($r[0] >> 20) == $serial && $r[1];
        $read += ($head >> 8 & 0xff) + 3 & ~3;
    }
    copy_in($mem, $hfi->[0] + 72 + 4 * 10, pack 'V', $read);
}
print "messages\n";
my @gx = ([0, 0], [0x400203, 235000], [0x800204, 315000], [0xc00305, 392000], [0x1000406, 530000], [0x1400507, 595000], [0x1800608, 625000], [0x1a00709, 670000]);
my @cx = ([0, 0], [0x400202, 200000], [0xc00304, 500000]);
message('performance levels', 4, 8, 3, (map { $_ < @gx ? ($gx[$_][0], 0xffffffff, $gx[$_][1]) : (0, 0, 0) } 0 .. 15), map { $_ < @cx ? @{ $cx[$_] } : (0, 0) } 0 .. 3);
my @bw = (1, 3, 3, 1, 1, 0x50034, 0x5007c, 0x5004c, 0, 0, 0, 0x40000000, 0, 0x40000000, 0, 0, 0, 0x60000001, 0x20000001, 0x60000001, 0, 0, 0, 0x50000, 0x5003c, 0x5000c,
    0, 0, 0, 0, 0, 0x40000000, 0x40000000, 0x40000000);
message('bandwidth', 3, @bw, (0) x (159 - @bw));
message('core start', 14, 0);
message('start', 10);
message('530 MHz', 30, 1, 4, 0);
printf "GMU is up. power state 0x%x, sptprac 0x%x, %s\n", gmu_rd(0x50ec), gmu_rd(0x50d0), faults(1);
# --- the GPU itself (a6xx_gpu.c, hw_init): its own translation (stream 0, context bank 0), registers, microcode, ring
print "GPU core\n";
use FindBin;
use lib $FindBin::RealBin;
require A680Tables;
sub core { my ($r, $v) = @_; wr(GPU, $r << 2, $v) }
sub core64 { my ($r, $v) = @_; core($r, $v & 0xffffffff); core($r + 1, $v >> 32) }
sub core_rd { return rd(GPU, $_[0] << 2) }
my ($gpu_mem, $gpu_at) = buffer(256);
# tables in the first 64 KiB, then microcode, ring (32 KiB), a page for results; seen by the GPU from 4 GiB on
my ($SQE, $RING, $RESULT, $BASE) = (0x10000, 0x20000, 0x28000, 0x100000000);
{
    local ($mem, $at) = ($gpu_mem, $gpu_at);
    %table = (0 => {});
    $next = 1;
    map_page($BASE + $_ * 4096, $at + $_ * 4096, 1) for 0 .. 255;
    for my $t (keys %table) { copy_in($mem, 0x1000 * $t, join '', map { pack 'Q<', $table{$t}{$_} // 0 } 0 .. 511) }
}
context(0, $gpu_at, 0, 0x00802010, 0x1e7);
wr(SMMU, 0xc00, 0);
wr(SMMU, 0x800, 0x8c010000);
wr(SMMU, 0x8618, 0);
wr(SMMU, 0x68, 0xffffffff);
wr(SMMU, 0x70, 0xffffffff);
add(BARRIER, 0, 0);
wait_for('SMMU invalidation', SMMU, 0x74, 0, 1);
sub state {
    return sprintf "  status 0x%x, interrupts 0x%x, CP interrupts 0x%x, hardware fault 0x%x, protection 0x%x, ring %d of %d, %s, %s\n",
        (map { core_rd($_) } 0x210, 0x201, 0x823, 0x821, 0x824, 0x806, 0x807), faults(0), faults(1);
}
gmu(0x5194, 1 << 30);                # keep the GPU on while it is set up
wait_for('GPU held on', GMU, 0x5192 << 2, 1 << 31, 1 << 31);
gmu(0x5191, 1 << 31);
core($_, 0) for 0x3c45, 0x16, 0xf803;
core64(0xf800, 0);
core(0xf802, 0);
core($_, 1) for 0x842, 0xc01, 0x8601, 0x8e05, 0x9e01, 0xbe05, 0xa601, 0x9601, 0xe00, 0xae01, 0xb601, 0xf810;
core(@$_) for @A680Tables::GATING;
core(0xae, 0x8aa8aa82);
core($_, 0x00071620) for 0x3c03 .. 0x3c06;
core(0x11, 3);
core(0x50b, 0xffffffff);
core64(0xe05, 0x0001ffffffffffc0);
core64(0xe09, 0x0001fffffffff000);
core64(0xe07, 0x0001fffffffff000);
core64(0xe0b, 0x200000);             # 2 MiB of tile memory
core64(0xe0d, 0x3fffff);
core(@$_) for [0xe18, 0x804], [0xe17, 4], [0x8c2, 0x02000140], [0x8c1, 0x8040362c], [0x8c3, 128], [0x9e00, 0x00200200], [0x98d, 1], [0x500, 1], [0x8d0, 0],
    [0x8e08, 0x14], [0xb604, 4], [0xae02, 4], [0xe01, 0x400000], [0x534, 1], [0x1f, 0x401fffff], [0xe19, 0x81], [0x84f, 0xb];
core(0x850 + $_, $A680Tables::PROTECT[$_]) for 0 .. $#A680Tables::PROTECT;
core(0x38, 0);                       # no interrupts yet
run('GPU registers');
printf "  CP 0x%x, %s", core_rd(0x842), state();
my $sqe = slurp("$FIRMWARE/a680_sqe.fw");
copy_in($gpu_mem, $SQE, substr $sqe, 4);
core64(0x830, $BASE + $SQE);
core64(0x800, $BASE + $RING);
core(0x802, 0x0800020c);
core(0x808, 1);
my $tail = 0;
sub odd { my ($v) = @_; return 1 ^ (unpack('%32b*', pack 'V', $v) & 1) }
sub packet { my ($code, @d) = @_; return (7 << 28 | @d | odd(scalar @d) << 15 | $code << 16 | odd($code) << 23, @d) }
sub submit {
    my ($name, @words) = @_;
    copy_in($gpu_mem, $RING + 4 * $tail, pack 'V*', @words);
    $tail += @words;
    core(0x807, $tail);
    eval { add(WAIT, GPU, 0x806 << 2, $tail, 0xffffffff); add(WAIT, GPU, 0x210 << 2, 0, 0xfffffffe); run($name); 1 } or die $@, state();
    print "  $name: done\n";
}
submit('command processor starts', packet(0x48, 0x2f, 3, 0x20000000, 0, 0, 0, 0, 0));
core(0xf400, 0);                     # out of the secure mode
my $r = $BASE + $RESULT;
submit('writes memory', packet(0x3d, $r & 0xffffffff, $r >> 32, 0x4d414c55));
submit('time stamp', packet(0x46, 4, ($r + 8) & 0xffffffff, ($r + 8) >> 32, 0x12345678));
my @got = unpack 'V4', copy_out($gpu_mem, $RESULT, 16);
printf "RESULT: 0x%08x 0x%08x %s\n", $got[0], $got[2], $got[0] == 0x4d414c55 && $got[2] == 0x12345678 ? 'the GPU executes commands' : 'WRONG';
print state();
gmu(0x5194, 1 << 31);                # the GMU may switch the GPU off again
run();

# --- orderly end (a6xx_gmu_shutdown, then GX before CX): without it the power manager keeps the votes of this run and the next core start hangs
print "shutdown\n";
wait_for('GMU idle', GMU, 0x50ec << 2, 0, 0xffffffff);
for my $mask (1, 2) { core(0x3c45, $mask); wait_for("bus halt $mask", GPU, 0x3c46 << 2, $mask, $mask) }
core(0x3c45, 0);
gmu(0x5040, 0);                      # power counter
message('prepare slumber', 33, 0, 0);
gmu(0x9310, 0);
wait_for('GPU quiet', GMU, 0x930c << 2, 0, 1 << 23);
gmu($_, 0xffffffff) for 0x9306, 0x5193;
gmu(0x9307, 1);
wait_for('power manager off', GMU, 0x23000 + (4 << 2), 1 << 16, 1 << 16);
gmu(0x9307, 0);
or_bits(GPUCC, 0x100c, 1);
wait_for('GX power domain off', GPUCC, 0x100c, 0, 0x80000000);
or_bits(GPUCC, 0x1508, 1);
gmu(0x5000, 1);
wr(GPUCC, 0x1098, rd(GPUCC, 0x1098) & ~1);
or_bits(GPUCC, 0x106c, 1);
wait_for('CX power domain off', GPUCC, 0x106c, 0, 0x80000000);
