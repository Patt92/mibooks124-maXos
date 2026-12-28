/* Speakers and microphones of the Mi Book S: two sound devices of macOS (IOAudioFamily) in front of the audio processor, SLIMbus, codec and amplifiers.
 * A thread of its own sets everything up once and then feeds the audio processor. Boot-arg: malum_audio=0 leaves the processor to programs
 * (/dev/malum-adsp). The IOAudioFamily part follows Pectin's HDMI audio driver (github.com/Cosmo/pectin, 60541f9), used with permission.
 *
 * The audio processor's clock and this machine's timebase come from the same crystal (48 kHz, 19.2 MHz), so the position in the ring is a matter
 * of time alone: 400 ticks per frame from the start. The thread hands block n over when the position reaches it; macOS has to be kLead frames ahead.
 * Recording works the same way: the audio processor fills its ring all the time, with silence while the microphones are off. They are on only while
 * macOS records.
 * The audio processor may read a block until it gives it back, so only then is it cleared, not when macOS thinks it has been played. */

#include "audio_sc8180x.hpp"
#include "adsp_sc8180x.hpp"
#include "audio_clock.hpp"
#include "audio_place.hpp"
#include "qcom/float_pcm.hpp"
#include "qcom/qrtr.hpp"
#include "qcom/slimbus.hpp"
#include "qcom/wcd934x.hpp"
#include "vma2_kpi.hpp"

namespace ravyn {
/* Kernel.framework IOAudioTypes.h, with Darwin's alignment. */
struct _IOAudioStreamFormat {
    uint32_t channels, format, representation;
    uint8_t depth, width, alignment, byte_order, mixable;
    uint32_t driver_tag;
};
struct _IOAudioSampleRate {
    uint32_t whole, fraction;
};
static_assert(sizeof(_IOAudioStreamFormat) == 24 && offsetof(_IOAudioStreamFormat, driver_tag) == 20);
} // namespace ravyn

namespace {
using namespace ravyn;
using namespace ravyn::qcom;
namespace adsp = ravyn::sc8180x_adsp;

constexpr uint32_t kRate = 48000u, kTicksPerFrame = 400u, kBlockFrames = 512u, kBlocks = 64u, kRingFrames = kBlockFrames * kBlocks;
/* What macOS writes into. Its sound server takes 24 MHz for the timebase until time stamps, one per round, correct it (27.3.1): with rounds of
 * 16384 frames every second write came too late to be accepted. */
constexpr uint32_t kRound = 8192u;
constexpr uint32_t kFrameBytes = 4u, kBlockBytes = kBlockFrames * kFrameBytes, kRingBytes = kRingFrames * kFrameBytes;
/* Blocks waiting at the audio processor, 85 ms: with 4 the sound broke off when the thread was held up for 45 ms while a video played, at real-time
 * priority too (2026-12-28). kLead: 75 ms, for the sound server once woke 23 ms late (2026-12-27). */
constexpr uint32_t kAhead = 8u, kLead = 3584u;
constexpr uint32_t kInBlocks = kRound / kBlockFrames, kInWaiting = 4u; /* recording: blocks of its ring, blocks being filled */
constexpr uint32_t kInAt = 0x60000u, kInBytes = kRound * kFrameBytes;
constexpr uint32_t kInLead = 1024u;        /* macOS reads that far behind the newest sound */
constexpr uint32_t kSettle = kRate / 4u;   /* the first sound of a microphone is a bang */
constexpr uint32_t kRingAt = 0x40000u;                      /* in the shared memory, behind the SLIMbus */
static_assert(Slimbus<MmioRegion, int>::kMemory <= kRingAt && kRingBytes % 4096u == 0u && kRingAt + kRingBytes <= kInAt);

constexpr int32_t kSpeakers = 0x6973706b /* ispk */, kHeadphones = 0x6864706e /* hdpn */;

struct Sleep {
    static void wait(uint32_t us) noexcept {
        if (us >= 1000u) kpi_IOSleep((us + 999u) / 1000u);
        else udelay(us);
    }
};

/* Services of the audio processor and their messages (Linux v6.12 sound/soc/qcom/qdsp6). */
enum : uint8_t { kAfe = 4u, kAsm = 7u, kAdm = 8u };
enum : uint32_t {
    kResult = 0x110e8u, kPortSetting = 0x100efu, kPortStart = 0x100e5u, kMapMemory = 0x10d92u, kMapped = 0x10d93u, kOpenWrite = 0x10db3u, kFormat = 0x10d98u,
    kRun = 0x10daau, kWrite = 0x10dabu, kWritten = 0x10d99u, kOpenMixer = 0x10326u, kMixerOpen = 0x10329u,
    kRoute = 0x10325u,
    kOpenRead = 0x10db4u, kEncoding = 0x10c10u, kRead = 0x10dacu, kFilled = 0x10d9au
};
constexpr uint16_t kSpeakerPort = 0x4000u, kStream = 0x0101u; /* first SLIMbus port to the codec; session and stream 1 */
constexpr uint16_t kMicrophonePort = 0x4001u, kInStream = 0x0201u;

struct Audio {
    IOLock *lock;
    volatile bool feeding, running, ending, failed; /* feeding: start is valid and the ring is being handed over */
    uint64_t start; /* time of ring position 0 */
    uint64_t base;  /* position where the first round of macOS began */
    uint64_t handed, loops, returned, cleared;
    uint32_t fewest, most; /* blocks at the audio processor while playing */
    uint64_t slowest;      /* longest delay of a hand-over, in frames */
    uint32_t delays, missed; /* hand-overs more than a block late; writes of macOS into blocks that had been played */
    uint64_t look;           /* longest look at the jack, in ticks */
    /* What macOS writes: where the last write ended; frames it left out and how often; writes that go back; the shortest time a write came ahead of
     * its place, in frames; silences of 1 ms to 0.5 s inside the sound, and the current one. */
    struct {
        uint64_t end, skipped;
        uint32_t skips, repeats, silences, silent;
        int64_t margin;
        bool sounding;
    } from;
    uint32_t late, gain, applied; /* gain: 65536 is full scale; applied follows it in small steps */
    bool muted;
    int32_t level;
    IOAudioEngine *engine;

    /* Recording */
    struct {
        IOAudioEngine *engine;
        volatile bool wanted, on;
        uint64_t start; /* time of ring position 0, as the end of the blocks shows it */
        uint64_t filled, asked, rounds, silent_until;
        uint32_t memory_handle, gain;
        int32_t level;
        bool muted;
        uint64_t sum[2], frames; /* to report how loud it was */
    } mic;

    /* The headphone jack: polled, as the codec's interrupt line is not used. */
    struct {
        IOAudioControl *selector; /* shows macOS where the sound goes */
        uint64_t next;
        bool wanted, taken, moving, headphones, wish; /* wish: where the sound shall go, by the contact or the user */
    } jack;

    adsp::Blocks blocks;
    volatile uint32_t *ring;
    uint32_t router, apr, node, bus_port, transaction, memory_handle;
    bool router_open, apr_open, answered;
    uint8_t record[adsp::kRecord], out[adsp::kRecord];
    uint32_t record_size;
    struct {
        uint8_t service;
        uint32_t op, token, word[4];
    } reply;
    uint16_t bus_result;
    uint8_t codec_address;
    Slimbus<MmioRegion, Sleep> bus;
    Wcd934x<Slimbus<MmioRegion, Sleep>, Sleep> codec;

    bool say(uint32_t channel, uint32_t size) noexcept { /* out + 8: the message */
        qrtr::put32(out, adsp::kMessage);
        qrtr::put32(out + 4, channel);
        return adsp::put(out, 8u + size) == 0;
    }
    bool say_router(const qrtr::Packet &p) noexcept {
        const uint32_t n = qrtr::build(out + 8, sizeof(out) - 8u, p);
        return n && say(router, n);
    }
    void greet() noexcept {
        const uint32_t n = qrtr::build_control(out + 8, sizeof(out) - 8u, qrtr::kHello, node, {qrtr::kHello, 0u, 0u, 0u, 0u});
        if (n) (void)say(router, n);
    }
    static bool same(const uint8_t *text, uint32_t size, const char *name) noexcept {
        uint32_t i = 0;
        while (i < size && name[i] && text[i] == static_cast<uint8_t>(name[i]))
            ++i;
        return i == size && !name[i];
    }
    /* Takes one message, waiting up to that long. */
    bool next(uint32_t milliseconds) noexcept {
        const uint32_t size = adsp::take(record, sizeof(record), milliseconds);
        if (size < 8u) return false;
        const uint32_t kind = qrtr::le(record, 4), channel = qrtr::le(record + 4, 4), n = size - 8u;
        const uint8_t *body = record + 8;
        if (kind == adsp::kName) {
            const bool is_router = same(body, n, "IPCRTR"), is_apr = same(body, n, "apr_audio_svc");
            if (is_router) router = channel;
            if (is_apr) apr = channel;
            if (is_router || is_apr) {
                qrtr::put32(out, adsp::kAccept);
                qrtr::put32(out + 4, channel);
                (void)adsp::put(out, 8u);
            }
        } else if (kind == adsp::kReady) {
            if (channel == router) router_open = true;
            if (channel == apr) apr_open = true;
        } else if (kind == adsp::kClosed) {
            if (channel == apr || channel == router) failed = true;
        } else if (kind == adsp::kMessage && channel == router) {
            from_router(body, n);
        } else if (kind == adsp::kMessage && channel == apr && n >= 20u) {
            from_apr(body, n);
        }
        return true;
    }
    void from_router(const uint8_t *body, uint32_t n) noexcept {
        qrtr::Packet p{};
        qrtr::Control c{};
        if (!qrtr::parse(body, n, p)) return;
        if (p.type == qrtr::kHello) {
            node = p.src_node;
            greet();
        } else if (p.type == qrtr::kNewServer && qrtr::control(p, c) && c.a == 0x301u) {
            node = c.c;
            bus_port = c.d;
        } else if (p.type == qrtr::kData && p.size >= 14u && p.payload[0] == 2u && qrtr::le(p.payload + 1, 2) == transaction) {
            bus_result = static_cast<uint16_t>(qrtr::le(p.payload + 10, 2));
            answered = true;
        }
    }
    void from_apr(const uint8_t *body, uint32_t n) noexcept {
        const uint32_t header = (body[0] >> 4) * 4u, op = qrtr::le(body + 16, 4);
        if (op == kFilled) {
            const uint64_t now = kpi_mach_absolute_time(), begin = now - ++mic.filled * kBlockFrames * kTicksPerFrame;
            if (mic.filled == 1u || begin < mic.start) mic.start = begin; /* messages only come late */
            return;
        }
        if (op == kWritten) {
            ++returned;
            const uint32_t waiting = static_cast<uint32_t>(handed - returned);
            if (waiting < fewest) fewest = waiting;
            if (waiting > most) most = waiting;
            return;
        }
        reply.service = body[4];
        reply.op = op;
        reply.token = qrtr::le(body + 12, 4);
        for (uint32_t i = 0; i < 4u; ++i)
            reply.word[i] = header + 4u * i + 4u <= n ? qrtr::le(body + header + 4u * i, 4) : 0u;
        answered = true;
    }

    bool tell(uint8_t service, uint16_t from, uint16_t to, uint32_t token, uint32_t op, const uint32_t *words, uint32_t count) noexcept {
        const uint32_t size = 20u + 4u * count;
        uint8_t *m = out + 8;
        qrtr::put32(m, 0x250u | size << 16);
        qrtr::put32(m + 4, service | 5u << 8 | static_cast<uint32_t>(from) << 16);
        qrtr::put32(m + 8, service | 4u << 8 | static_cast<uint32_t>(to) << 16);
        qrtr::put32(m + 12, token);
        qrtr::put32(m + 16, op);
        for (uint32_t i = 0; i < count; ++i)
            qrtr::put32(m + 20u + 4u * i, words[i]);
        return say(apr, size);
    }
    /* Sends a command and waits for the answer: wanted_op, or the general result of the command. */
    bool ask(const char *what, uint8_t service, uint16_t from, uint16_t to, uint32_t token, uint32_t op, const uint32_t *words, uint32_t count,
             uint32_t wanted_op = kResult) noexcept {
        answered = false;
        if (tell(service, from, to, token, op, words, count)) {
            const uint64_t end = kpi_mach_absolute_time() + 2u * 19200000u;
            while (kpi_mach_absolute_time() < end) {
                (void)next(2u);
                if (feeding) feed();
                if (!answered) continue;
                answered = false;
                const bool general = reply.op == kResult && reply.word[0] == op;
                if (general && reply.word[1] == 0u && wanted_op == kResult) return true;
                if (general && reply.word[1] != 0u) {
                    klog("[AUDIO] %s refused: %u\n", what, reply.word[1]);
                    return false;
                }
                if (reply.op == wanted_op && wanted_op != kResult) return true;
            }
        }
        klog("[AUDIO] %s: no answer\n", what);
        return false;
    }
    /* One request to the service that switches the SLIMbus. */
    bool bus_request(uint16_t message, const uint8_t *body, uint32_t size) noexcept {
        uint8_t m[32] = {0u, static_cast<uint8_t>(++transaction), static_cast<uint8_t>(transaction >> 8), static_cast<uint8_t>(message), 0u, static_cast<uint8_t>(size), 0u};
        for (uint32_t i = 0; i < size && i < sizeof(m) - 7u; ++i)
            m[7u + i] = body[i];
        answered = false;
        if (!say_router({qrtr::kData, qrtr::kLocalNode, 0x4100u, node, bus_port, false, m, 7u + size})) return false;
        for (uint32_t i = 0; i < 200u && !answered; ++i)
            (void)next(10u);
        klog("[AUDIO] SLIMbus request 0x%x: %s %u\n", message, answered ? "result" : "no answer", bus_result);
        return answered && bus_result == 0u;
    }

    bool prepare() noexcept {
        router = apr = ~0u;
        node = qrtr::kAnyNode;
        for (uint32_t i = 0; i < 400u && !(router_open && apr_open); ++i)
            (void)next(50u);
        if (!router_open || !apr_open) return why("channels");
        for (uint32_t i = 0; i < 400u && !bus_port; ++i) {
            if (i == 20u && node == qrtr::kAnyNode) greet(); /* the processor greets first, unless someone was here before */
            (void)next(50u);
        }
        if (!bus_port) return why("SLIMbus service");
        const uint8_t select[] = {1u, 4u, 0u, 0u, 0u, 0u, 0u, 0x10u, 4u, 0u, 2u, 0u, 0u, 0u}, on[] = {1u, 4u, 0u, 2u, 0u, 0u, 0u};
        if (!bus_request(0x20u, select, sizeof(select)) || !bus_request(0x21u, on, sizeof(on))) return why("SLIMbus power");
        if (const uint32_t step = adsp::prepare(blocks)) {
            klog("[AUDIO] supplies and memory: step %u failed\n", step);
            return false;
        }
        ring = blocks.memory + kRingAt / 4u;
        bus.start(*blocks.slimbus, *blocks.dma, blocks.memory, blocks.memory_phys);
        if (!bus.connect()) return why("SLIMbus master");
        blocks.reset->wr32(4u, 0u);
        blocks.reset->wr32(0u, 0x200u);
        kpi_IOSleep(20u);
        blocks.reset->wr32(4u, 2u);
        kpi_IOSleep(50u);
        uint8_t interface = 0u, chip = 0u;
        for (uint32_t i = 0; i < 40u && !(interface && chip); ++i) {
            if (!interface) interface = bus.address(0u, 0u, 0x250u, 0x217u);
            if (!chip) chip = bus.address(0u, 1u, 0x250u, 0x217u);
            kpi_IOSleep(25u);
        }
        if (!interface || !chip) return why("codec");
        if (!codec.start(bus, interface, chip)) return why(codec.reason());
        codec_address = chip;
        const uint32_t setting[] = {0x00300000u | kSpeakerPort, 0u, 0u, 0u, 0x1020cu, 0x10212u, 0x24u, 1u, 0x00100000u, 0x00020000u, 0x9190u, 0u, kRate, 0u, 0u, 0u};
        if (!ask("speaker port", kAfe, 0u, 0u, 2u, kPortSetting, setting, 16u)) return false;
        /* Channels 144 and 145 to ports 16 and 17 of the codec: 16 bits, 48 kHz. */
        for (uint8_t i = 0; i < 2u; ++i) {
            const uint8_t sink[] = {chip, static_cast<uint8_t>(16u + i), static_cast<uint8_t>(144u + i), 0u};
            if (!bus.request(bus.kConnectSink, sink, sizeof(sink), 3u)) return why("SLIMbus port");
        }
        const uint8_t define[] = {chip, 0x24u, 0x20u, 0x83u, 0u, 144u, 145u}, apply[] = {0u, chip};
        if (!bus.request(bus.kDefineChannels, define, sizeof(define), 4u) || !bus.request(bus.kApply, apply, sizeof(apply), 0u)) return why("SLIMbus channels");
        const uint32_t port = kSpeakerPort;
        if (!ask("speaker start", kAfe, 0u, 0u, 2u, kPortStart, &port, 1u)) return false;
        const uint32_t in_setting[] = {0x00300000u | kMicrophonePort, 0u, 0u, 0u, 0x1020cu, 0x10212u, 0x24u, 1u, 0x00100000u, 0x00020000u, 0x8180u, 0u, kRate, 0u, 0u, 0u};
        if (!ask("microphone port", kAfe, 0u, 0u, 3u, kPortSetting, in_setting, 16u)) return false;
        const uint32_t in_port = kMicrophonePort;
        if (!ask("microphone start", kAfe, 0u, 0u, 3u, kPortStart, &in_port, 1u)) return false;
        const uint32_t in_memory[] = {0x00010003u, 0u, blocks.memory_phys + kInAt, 1u, kInBytes};
        if (!ask("microphone memory", kAsm, 0u, 0u, 0x200u, kMapMemory, in_memory, 5u, kMapped)) return false;
        mic.memory_handle = reply.word[0];
        const uint32_t memory[] = {0x00010003u, 0u, blocks.memory_phys + kRingAt, 1u, kRingBytes}; /* upper word 1: the stream of the address translation */
        if (!ask("memory", kAsm, 0u, 0u, 0x100u, kMapMemory, memory, 5u, kMapped)) return false;
        memory_handle = reply.word[0];
        return codec.unmute() || why("amplifiers"); /* the port plays silence by now */
    }
    bool why(const char *what) noexcept {
        klog("[AUDIO] stopped at: %s\n", what);
        return false;
    }

    void hand_over() noexcept {
        const uint32_t n = static_cast<uint32_t>(handed % kBlocks);
        const uint32_t words[] = {blocks.memory_phys + kRingAt + n * kBlockBytes, 1u, memory_handle, kBlockBytes, static_cast<uint32_t>(handed), 0u, 0u, 0u};
        if (!tell(kAsm, kStream, kStream, kBlockBytes << 16 | n, kWrite, words, 8u)) ++late;
        ++handed;
    }
    /* Opening the stream is audible as a click, so it runs from here on, with silence while macOS plays nothing. */
    bool begin() noexcept {
        for (uint32_t i = 0; i < kRingFrames; ++i)
            ring[i] = 0u;
        platform::dsb_sy();
        const uint32_t open[] = {0u, 0x00100000u, 0x10c68u, 0x10da5u};
        const uint32_t mix[] = {0x00010000u, kSpeakerPort, 0x10312u, 0x00100002u, kRate, 0x0201u, 0u};
        const uint32_t format[] = {0x14u, 0x00100002u, kRate, 1u, 0x0201u, 0u}, now[] = {0u, 0u, 0u};
        if (!ask("stream", kAsm, kStream, kStream, 1u, kOpenWrite, open, 4u)) return false;
        if (!ask("mixer", kAdm, kSpeakerPort, kSpeakerPort, 0x20000u, kOpenMixer, mix, 7u, kMixerOpen)) return false;
        const uint16_t mixer = static_cast<uint16_t>(reply.word[1]);
        const uint32_t route[] = {0u, 1u, 0x00010001u, mixer};
        if (!ask("route", kAdm, 0u, 0u, 0u, kRoute, route, 4u) || !ask("format", kAsm, kStream, kStream, 1u, kFormat, format, 6u)) return false;
        handed = returned = cleared = 0u;
        for (uint32_t i = 0; i < kAhead; ++i)
            hand_over();
        if (!ask("run", kAsm, kStream, kStream, 1u, kRun, now, 3u)) return false;
        start = kpi_mach_absolute_time() - static_cast<uint64_t>(kAhead) * kBlockFrames * kTicksPerFrame;
        feeding = true;
        return true;
    }
    void ask_block() noexcept {
        const uint32_t n = static_cast<uint32_t>(mic.asked % kInBlocks);
        const uint32_t words[] = {blocks.memory_phys + kInAt + n * kBlockBytes, 1u, mic.memory_handle, kBlockBytes, static_cast<uint32_t>(mic.asked)};
        if (!tell(kAsm, kInStream, kInStream, n, kRead, words, 5u)) ++late;
        ++mic.asked;
    }
    bool begin_recording() noexcept {
        volatile uint32_t *in = blocks.memory + kInAt / 4u;
        for (uint32_t i = 0; i < kRound; ++i)
            in[i] = 0u;
        const uint32_t open[] = {0u, 0u, 0x10c68u, 0x10da5u, 16u};
        const uint32_t mix[] = {0x00020000u, kMicrophonePort, 0x10312u, 0x00100002u, kRate, 0x0201u, 0u};
        const uint32_t coding[] = {0x10da3u, 0x1cu, 0u, 0x14u, 0x00100002u, kRate, 1u, 0x0201u, 0u}, now[] = {0u, 0u, 0u};
        if (!ask("recording", kAsm, kInStream, kInStream, 2u, kOpenRead, open, 5u)) return false;
        if (!ask("recording mixer", kAdm, kMicrophonePort, kMicrophonePort, 0x30000u, kOpenMixer, mix, 7u, kMixerOpen)) return false;
        const uint32_t route[] = {1u, 1u, 0x00010002u, reply.word[1] & 0xffffu};
        if (!ask("recording route", kAdm, 0u, 0u, 0u, kRoute, route, 4u) || !ask("recording format", kAsm, kInStream, kInStream, 2u, kEncoding, coding, 9u)) return false;
        while (mic.asked < kInWaiting)
            ask_block();
        return ask("record", kAsm, kInStream, kInStream, 2u, kRun, now, 3u);
    }
    /* The microphone and its channels, 128 and 129 from ports 0 and 1 of the codec. A port connected before the microphone runs gives zeros for good. */
    bool listen(bool on) noexcept {
        bool good = !on || codec.listen(true);
        for (uint8_t i = 0; i < 2u; ++i) {
            const uint8_t source[] = {codec_address, i, static_cast<uint8_t>(128u + i), 0u}, off[] = {codec_address, i, 0u};
            good = (on ? bus.request(bus.kConnectSource, source, sizeof(source), 3u) : bus.request(bus.kDisconnect, off, sizeof(off), 2u)) && good;
        }
        if (!on) return codec.listen(false) && good;
        const uint8_t define[] = {codec_address, 0x24u, 0x20u, 0x83u, 0u, 128u, 129u}, apply[] = {0u, codec_address};
        return good && bus.request(bus.kDefineChannels, define, sizeof(define), 4u) && bus.request(bus.kApply, apply, sizeof(apply), 0u);
    }
    uint64_t in_position() const noexcept { return (kpi_mach_absolute_time() - mic.start) / kTicksPerFrame; }
    void feed_recording() noexcept {
        while (mic.asked < mic.filled + kInWaiting)
            ask_block();
        if (mic.wanted != mic.on) {
            const bool now = mic.wanted;
            const uint64_t before = kpi_mach_absolute_time();
            const bool good = listen(now);
            klog("[AUDIO] microphones %s%s, %llu us\n", now ? "on" : "off", good ? "" : ": no answer from codec or bus", (kpi_mach_absolute_time() - before) * 10u / 192u);
            if (now) {
                mic.silent_until = in_position() + kSettle;
                mic.sum[0] = mic.sum[1] = mic.frames = 0u;
            } else if (mic.frames) {
                klog("[AUDIO] recorded %llu frames, mean square left %llu, right %llu\n", mic.frames, mic.sum[0] / mic.frames, mic.sum[1] / mic.frames);
            }
            platform::dsb_sy(); /* silent_until before on */
            mic.on = now;
        }
        kpi_IOLockLock(lock);
        while (mic.wanted && (mic.rounds + 1u) * kRound <= in_position()) {
            uint64_t when = mic.start + ++mic.rounds * kRound * kTicksPerFrame;
            kpi_IOAudioEngine_takeTimeStamp(mic.engine, true, &when);
        }
        kpi_IOLockUnlock(lock);
    }
    /* Called by macOS. The first round is the one the ring is in. */
    bool capture(bool on) noexcept {
        kpi_IOLockLock(lock);
        const bool good = !failed && mic.filled != 0u;
        if (on && good) {
            mic.rounds = in_position() / kRound;
            uint64_t when = mic.start + mic.rounds * kRound * kTicksPerFrame;
            kpi_IOAudioEngine_takeTimeStamp(mic.engine, false, &when);
        }
        mic.wanted = on && good;
        kpi_IOLockUnlock(lock);
        return good || !on;
    }
    /* What macOS has written ahead fades out within the next block; the rest of it goes. */
    void fade_out() noexcept {
        for (uint32_t i = 0; i < kBlockFrames; ++i) {
            volatile uint32_t &frame = ring[(handed * kBlockFrames + i) % kRingFrames];
            const auto fade = [left = static_cast<int32_t>(kBlockFrames - 1u - i)](uint32_t half) {
                return static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(half) * left / static_cast<int32_t>(kBlockFrames)));
            };
            const uint32_t v = frame;
            frame = fade(v & 0xffffu) | fade(v >> 16) << 16;
        }
        for (uint32_t i = kBlockFrames; i < 2u * kRound; ++i) /* macOS may be more than a round ahead */
            ring[(handed * kBlockFrames + i) % kRingFrames] = 0u;
        platform::dsb_sy();
    }
    uint64_t position() const noexcept { return (kpi_mach_absolute_time() - start) / kTicksPerFrame; }
    /* Looks four times a second and moves the sound in two steps, so that the audio processor is supplied in between. */
    void watch_jack() noexcept {
        const uint64_t at = position();
        if (at < jack.next) return;
        if (jack.moving) {
            const bool good = jack.headphones ? codec.to_headphones(true) : codec.to_speakers(true);
            jack.moving = false;
            klog("[AUDIO] sound goes to the %s%s\n", jack.headphones ? "headphones" : "speakers", good ? "" : ": no answer from the codec");
            if (jack.selector) (void)kpi_IOAudioControl_setValue(jack.selector, jack.headphones ? kHeadphones : kSpeakers);
        } else {
            using Jack = decltype(codec)::Jack;
            const Jack now = codec.jack();
            if (now != Jack::same) {
                /* What it says right after the start does not count: on 2026-12-28 the contact stuck at "taken" with nothing in the jack, under
                 * GooglebookOS too, and the speakers must not stay silent for that. */
                jack.taken = now == Jack::taken;
                const bool counts = at > 3u * kRate;
                if (counts) __atomic_store_n(&jack.wish, jack.taken, __ATOMIC_RELAXED);
                klog("[AUDIO] headphone jack %s%s\n", jack.taken ? "taken" : "empty", counts ? "" : " at the start");
            } else if (const bool wish = __atomic_load_n(&jack.wish, __ATOMIC_RELAXED); wish != jack.headphones) { /* the contact has been quiet for one look */
                jack.headphones = wish;
                (void)(jack.headphones ? codec.to_headphones(false) : codec.to_speakers(false));
                jack.moving = true;
            }
        }
        jack.next = at + (jack.moving ? kRate / 40u : kRate / 4u);
    }

    /* The life of the thread after the setup. */
    void serve() noexcept {
        /* Up to 2 ms of work every 10 ms. At normal priority a busy machine held the thread up for 46 ms while a video played, longer than
         * the kAhead blocks last (2026-12-28). */
        if (const int refused = make_current_thread_realtime(10000u, 2000u)) klog("[AUDIO] no real-time priority: %d\n", refused);
        failed = failed || !begin();
        if (jack.wanted) codec.jack_start();
        const bool recording = !failed && begin_recording();
        if (!recording) klog("[AUDIO] no recording\n");
        while (!failed) {
            feed();
            if (recording) feed_recording();
            if (jack.wanted) {
                const uint64_t before = kpi_mach_absolute_time();
                watch_jack();
                if (const uint64_t took = kpi_mach_absolute_time() - before; took > look) look = took;
            }
            (void)next(2u);
        }
        running = false;
        klog("[AUDIO] stopped for good\n");
    }
    /* Keeps the audio processor supplied; also while a command waits for its answer. */
    void feed() noexcept {
        const uint64_t at = position();
        if (handed * kBlockFrames < at && at - handed * kBlockFrames > slowest) slowest = at - handed * kBlockFrames;
        if (handed * kBlockFrames + kBlockFrames < at) ++delays;
        while (handed <= at / kBlockFrames)
            hand_over();
        for (; cleared < returned; ++cleared)
            for (uint32_t i = 0; i < kBlockFrames; ++i)
                ring[cleared % kBlocks * kBlockFrames + i] = 0u;
        if (handed - returned > kBlocks - 2u * kRound / kBlockFrames) {
            klog("[AUDIO] the audio processor has stopped taking blocks (%llu of %llu)\n", returned, handed);
            failed = true;
        }
        kpi_IOLockLock(lock);
        while (running && (loops + 1u) * kRound <= at - base) {
            uint64_t when = time_of(++loops);
            kpi_IOAudioEngine_takeTimeStamp(engine, true, &when);
        }
        if (ending) fade_out();
        ending = false;
        kpi_IOLockUnlock(lock);
    }
    uint64_t time_of(uint64_t round) const noexcept { return start + (base + round * kRound) * kTicksPerFrame; }
    /* Called by macOS. Its rounds begin in the past, so that the first time stamp follows soon. */
    bool play(bool on) noexcept {
        kpi_IOLockLock(lock);
        for (uint32_t i = 0; i < 100u && ending && !failed; ++i) {
            kpi_IOLockUnlock(lock);
            kpi_IOSleep(1u);
            kpi_IOLockLock(lock);
        }
        const bool good = !failed && feeding;
        if (on && good) {
            base = position() - (kRound - 1536u);
            loops = slowest = look = 0u;
            delays = missed = 0u;
            from = {};
            from.margin = kRound;
            fewest = ~0u;
            most = 0u;
            uint64_t when = time_of(0u);
            kpi_IOAudioEngine_takeTimeStamp(engine, false, &when);
        }
        if (!on && running) {
            ending = true;
            klog("[AUDIO] macOS left out %llu frames in %u places, went back %u times, came %lld frames ahead at least, %u short silences\n", from.skipped, from.skips,
                 from.repeats, from.margin, from.silences);
            klog("[AUDIO] played %llu rounds; blocks waiting %u to %u, slowest hand-over %llu frames, %u more than a block late, %u writes missed, look at the jack up to %llu us, %u lost\n",
                 loops, fewest, most, slowest, delays, missed, look * 10u / 192u, late);
        }
        running = on && good;
        kpi_IOLockUnlock(lock);
        return good || !on;
    }
    /* Position in the round of macOS. */
    uint32_t place() const noexcept { return static_cast<uint32_t>((position() - base) % kRound); }
};
Audio *s_audio = nullptr;

/* ---- the sound device ---- */

using Format = _IOAudioStreamFormat;
using Rate = _IOAudioSampleRate;
constexpr Format kPcm{2u, 0x6c70636du /* lpcm */, 0x73696e74u /* sint */, 16u, 16u, 1u, 1u, 1u, 0u};
constexpr uint32_t kDeviceSize = 0xe0u, kEngineSize = 0x118u, kStreamSize = 0x150u, kBuiltIn = 0x626c746eu;
constexpr char kFamily[] = "com.apple.iokit.IOAudioFamily", kDeviceName[] = "Mi Book S", kOutputName[] = "Lautsprecher", kInputName[] = "Mikrofon";
/* -48 to 0 dB in steps of 1.5 dB; the lowest is silence. */
constexpr uint32_t kGain[33] = {0,    310,  369,  438,  521,  619,   735,   874,   1039,  1234,  1467,  1744,  2072,  2463,  2927,  3479, 4135,
                                4915, 5841, 6942, 8250, 9806, 11654, 13851, 16462, 19565, 23253, 27636, 32846, 39037, 46396, 55142, 65536};
constexpr int32_t kLoudest = 32, kFirstLevel = 24, kFirstInLevel = 28;

CustomMetaClass s_device_meta{}, s_engine_meta{};
uint64_t *s_device_methods, *s_engine_methods;
int16_t *s_pcm, *s_in_pcm;

template <typename Object> void release(Object *object) noexcept {
    if (object) kpi_OSObject_release(reinterpret_cast<const OSObject *>(object));
}
OSObject *no_factory(const OSMetaClass *) noexcept { return nullptr; }
const OSMetaClass *device_meta(IOAudioDevice *) noexcept { return s_device_meta.as_meta(); }
const OSMetaClass *engine_meta(IOAudioEngine *) noexcept { return s_engine_meta.as_meta(); }
void destroy_device(IOAudioDevice *d) noexcept {
    kpi_IOAudioDevice_dtor(d);
    kpi_IOFreeData(d, kDeviceSize);
}
void destroy_engine(IOAudioEngine *e) noexcept {
    kpi_IOAudioEngine_dtor(e);
    kpi_IOFreeData(e, kEngineSize);
}

bool usable(const Format &f) noexcept {
    return f.channels == kPcm.channels && f.format == kPcm.format && f.representation == kPcm.representation && f.depth == kPcm.depth && f.width == kPcm.width;
}
IOReturn change_format(IOAudioEngine *, IOAudioStream *, const Format *f, const Rate *r) noexcept {
    return (f && !usable(*f)) || (r && (r->whole != kRate || r->fraction != 0u)) ? kIOReturnUnsupported : kIOReturnSuccess;
}
IOReturn change_format_extended(IOAudioEngine *e, IOAudioStream *s, const Format *f, const void *, const Rate *r) noexcept { return change_format(e, s, f, r); }

IOReturn clip(IOAudioEngine *, const void *mix, void *, uint32_t first, uint32_t count, const Format *f, IOAudioStream *) noexcept {
    if (!mix || !f || !usable(*f) || first >= kRound || count > kRound - first) return kIOReturnBadArgument;
    if (!s_audio->running) return kIOReturnSuccess;
    const auto *bits = static_cast<const uint32_t *>(mix);
    const uint32_t gain = __atomic_load_n(&s_audio->gain, __ATOMIC_RELAXED);
    const uint64_t at = s_audio->position();
    const uint64_t target = audio_place::target(at, s_audio->base, first, s_audio->from.end, kRound, kBlockFrames, (kAhead - 2u) * kBlockFrames);
    if (target < s_audio->returned * kBlockFrames) ++s_audio->missed;
    auto &from = s_audio->from;
    if (from.end && target > from.end) {
        from.skipped += target - from.end;
        ++from.skips;
    } else if (target < from.end) {
        ++from.repeats;
    }
    from.end = target + count;
    if (const int64_t margin = static_cast<int64_t>(target) - static_cast<int64_t>(at); margin < from.margin) from.margin = margin;
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t i = first + k;
        if ((bits[2u * i] | bits[2u * i + 1u]) << 1 == 0u) {
            ++from.silent;
        } else {
            if (from.sounding && from.silent >= kRate / 1000u && from.silent <= kRate / 2u) ++from.silences;
            from.silent = 0u;
            from.sounding = true;
        }
        uint32_t &now = s_audio->applied;
        now = now + 32u < gain ? now + 32u : gain + 32u < now ? now - 32u : gain;
        s_audio->ring[(target + k) % kRingFrames] =
            static_cast<uint16_t>(pcm16(bits[2u * i], now)) | static_cast<uint32_t>(static_cast<uint16_t>(pcm16(bits[2u * i + 1u], now))) << 16;
    }
    platform::dsb_sy();
    return kIOReturnSuccess;
}
IOReturn erase(IOAudioEngine *e, const void *mix, void *pcm, uint32_t first, uint32_t count, const Format *f, IOAudioStream *s) noexcept {
    if (first >= kRound || count > kRound - first) return kIOReturnBadArgument;
    return kpi_IOAudioEngine_eraseOutputSamples(e, mix, pcm, first, count, f, s); /* not the ring, see above */
}
IOReturn convert(IOAudioEngine *, const void *, void *out, uint32_t first, uint32_t count, const Format *f, IOAudioStream *) noexcept {
    if (!out || !f || !usable(*f) || first >= kRound || count > kRound - first) return kIOReturnBadArgument;
    const volatile uint32_t *in = s_audio->blocks.memory + kInAt / 4u;
    auto *to = static_cast<uint32_t *>(out);
    auto &mic = s_audio->mic;
    const uint32_t gain = !mic.on || s_audio->in_position() < mic.silent_until ? 0u : __atomic_load_n(&mic.gain, __ATOMIC_RELAXED);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t v = in[first + i];
        for (uint32_t c = 0; c < 2u; ++c) {
            const int16_t s = static_cast<int16_t>(v >> (16u * c));
            to[2u * i + c] = float32(s, gain);
            if (gain) mic.sum[c] += static_cast<uint64_t>(static_cast<int64_t>(s) * s);
        }
    }
    if (gain) mic.frames += count;
    return kIOReturnSuccess;
}
bool is_input(const IOAudioEngine *e) noexcept { return e == s_audio->mic.engine; }
uint32_t current_frame(IOAudioEngine *e) noexcept {
    if (is_input(e)) return s_audio->mic.wanted ? static_cast<uint32_t>(s_audio->in_position() % kRound) : 0u;
    return s_audio->running ? s_audio->place() : 0u;
}
bool no_fine_intervals(IOAudioEngine *) noexcept { return false; }
/* The program whose request the kernel is working on. */
struct Caller {
    bool read(uint64_t at, void *out, size_t size) const noexcept { return kpi_copyin(at, out, size) == 0; }
    bool write(uint64_t at, const uint32_t (&w)[2]) const noexcept {
        if ((at & (audio_clock::kPage - 1u)) > audio_clock::kPage - 8u) return false;
        uint64_t par = 1u;
        __asm__ volatile("at s1e0r, %1\nisb\nmrs %0, par_el1" : "=r"(par) : "r"(at) : "memory");
        if (par & 1u) return false;
        const uint64_t phys = (par & 0x0000fffffffff000ULL) | (at & 0xfffu);
        kpi_ml_phys_write(phys, w[0]);
        kpi_ml_phys_write(phys + 4u, w[1]);
        kpi_flush_dcache(phys, 8u, 1);
        __asm__ volatile("dsb ish\nic ialluis\ndsb ish\nisb" ::: "memory");
        return true;
    }
};
void correct_clock() noexcept {
    static uint64_t s_cache = 0u;
    static bool s_other = false, s_told = false;
    if (s_other) return;
    char name[33] = {};
    kpi_proc_selfname(name, sizeof(name));
    constexpr char kServer[] = "coreaudiod";
    for (uint32_t i = 0; i < sizeof(kServer); ++i)
        if (name[i] != kServer[i]) return;
    if (!s_cache) s_cache = audio_clock::find_cache(Caller{});
    s_other = s_cache == 0u;
    const auto o = s_other ? audio_clock::Outcome{} : audio_clock::apply(Caller{}, s_cache);
    if (s_told && o.replaced == 0u && o.refused == 0u) return;
    klog("[AUDIO] CoreAudio's clock: %s, %u places corrected, %u already, %u refused\n", s_other ? "another build" : "known build", o.replaced, o.already, o.refused);
    s_told = true;
}
using OpenClient = IOReturn (*)(IOAudioEngine *, void *, void *, uint32_t, void *, void **);
OpenClient s_open_client;
IOReturn open_client(IOAudioEngine *e, void *task, void *token, uint32_t type, void *properties, void **client) noexcept {
    correct_clock();
    return s_open_client(e, task, token, type, properties, client);
}
IOReturn start_client(IOAudioEngine *e, IOAudioEngineUserClient *client) noexcept {
    correct_clock();
    return kpi_IOAudioEngine_startClient(e, client);
}
IOReturn start_engine(IOAudioEngine *e) noexcept { return (is_input(e) ? s_audio->capture(true) : s_audio->play(true)) ? kIOReturnSuccess : kIOReturnIOError; }
IOReturn stop_engine(IOAudioEngine *e) noexcept { return (is_input(e) ? s_audio->capture(false) : s_audio->play(false)) ? kIOReturnSuccess : kIOReturnIOError; }

void set_gain() noexcept {
    const int32_t l = s_audio->level;
    __atomic_store_n(&s_audio->gain, s_audio->muted || l < 0 || l > kLoudest ? 0u : kGain[l], __ATOMIC_RELAXED);
}
int change_level(OSObject *, IOAudioControl *, int32_t, int32_t now) noexcept {
    s_audio->level = now;
    set_gain();
    return 0;
}
int change_mute(OSObject *, IOAudioControl *, int32_t, int32_t now) noexcept {
    s_audio->muted = now != 0;
    set_gain();
    return 0;
}
int change_in_level(OSObject *, IOAudioControl *, int32_t, int32_t now) noexcept {
    auto &mic = s_audio->mic;
    mic.level = now;
    __atomic_store_n(&mic.gain, mic.muted || now < 0 || now > kLoudest ? 0u : kGain[now], __ATOMIC_RELAXED);
    return 0;
}
int change_in_mute(OSObject *o, IOAudioControl *c, int32_t, int32_t now) noexcept {
    s_audio->mic.muted = now != 0;
    return change_in_level(o, c, 0, s_audio->mic.level);
}
/* The output chosen in macOS. The thread moves the sound; the contact's next report may move it again. */
int change_route(OSObject *, IOAudioControl *, int32_t, int32_t now) noexcept {
    if (now != kHeadphones && now != kSpeakers) return static_cast<int>(kIOReturnUnsupported);
    __atomic_store_n(&s_audio->jack.wish, now == kHeadphones, __ATOMIC_RELAXED);
    return 0;
}
void add_route(IOAudioEngine *e) noexcept {
    IOAudioControl *c = kpi_IOAudioSelectorControl_createOutputSelector(kSpeakers, 0u, "All", 2u);
    if (!c) return;
    (void)kpi_IOAudioSelectorControl_addAvailableSelection(c, kSpeakers, kOutputName);
    (void)kpi_IOAudioSelectorControl_addAvailableSelection(c, kHeadphones, "Kopfhörer");
    kpi_IOAudioControl_setValueChangeHandler(c, change_route, reinterpret_cast<OSObject *>(e));
    if (kpi_IOAudioEngine_addDefaultAudioControl(e, c) == kIOReturnSuccess) s_audio->jack.selector = c; /* kept: the thread uses it */
    else release(c);
}
bool add_control(IOAudioEngine *e, IOAudioControl *c, int (*changed)(OSObject *, IOAudioControl *, int32_t, int32_t)) noexcept {
    if (!c) return false;
    kpi_IOAudioControl_setValueChangeHandler(c, changed, reinterpret_cast<OSObject *>(e));
    const bool ok = kpi_IOAudioEngine_addDefaultAudioControl(e, c) == kIOReturnSuccess;
    release(c);
    return ok;
}

bool engine_hardware(IOAudioEngine *e, IOService *provider) noexcept {
    if (!kpi_IOAudioEngine_initHardware(e, provider)) return false;
    const Rate rate{kRate, 0u};
    const bool input = is_input(e);
    const char *name = input ? kInputName : kOutputName;
    int16_t *&buffer = input ? s_in_pcm : s_pcm;
    kpi_IOAudioEngine_setDescription(e, name);
    kpi_IOAudioEngine_setSampleRate(e, &rate);
    kpi_IOAudioEngine_setNumSampleFramesPerBuffer(e, kRound);
    kpi_IOAudioEngine_setSampleOffset(e, input ? kInLead : kLead);
    if (!input) kpi_IOAudioEngine_setOutputSampleLatency(e, kAhead * kBlockFrames);
    buffer = static_cast<int16_t *>(kpi_IOMallocData(kRound * kFrameBytes)); /* macOS wants a buffer of its own kind; the sound goes to the shared ring */
    if (!buffer) return false;
    mem_zero(buffer, kRound * kFrameBytes);
    IOAudioStream *s = kpi_IOAudioStream_alloc(&kpi_gMetaClass_IOAudioStream);
    if (!s) return false;
    bool ok = kpi_IOAudioStream_initWithAudioEngine(s, e, input ? 1u : 0u, 1u, name, nullptr);
    if (ok) {
        kpi_IOAudioStream_setSampleBuffer(s, buffer, kRound * kFrameBytes);
        kpi_IOAudioStream_addAvailableFormat(s, &kPcm, &rate, &rate, nullptr, 0u);
        ok = kpi_IOAudioStream_setFormat(s, &kPcm, false) == kIOReturnSuccess && kpi_IOAudioEngine_addAudioStream(e, s) == kIOReturnSuccess;
    }
    release(s);
    /* Decibels in 16.16; channel 0 stands for all; usage 'outp'. */
    constexpr uint32_t kOutput = 0x6f757470u, kInput = 0x696e7074u; /* 'inpt' */
    if (input)
        return ok && add_control(e, kpi_IOAudioLevelControl_createVolumeControl(kFirstInLevel, 0, kLoudest, -48 * 65536, 0, 0u, "All", 0u, kInput), change_in_level) &&
               add_control(e, kpi_IOAudioToggleControl_createMuteControl(false, 0u, "All", 1u, kInput), change_in_mute);
    if (ok && s_audio->jack.wanted) add_route(e);
    return ok && add_control(e, kpi_IOAudioLevelControl_createVolumeControl(kFirstLevel, 0, kLoudest, -48 * 65536, 0, 0u, "All", 0u, kOutput), change_level) &&
           add_control(e, kpi_IOAudioToggleControl_createMuteControl(false, 0u, "All", 1u, kOutput), change_mute);
}
bool make_engine(IOAudioDevice *d, IOAudioEngine *&place) noexcept;
bool device_hardware(IOAudioDevice *d, IOService *provider) noexcept {
    if (!kpi_IOAudioDevice_initHardware(d, provider)) return false;
    kpi_IOAudioDevice_setDeviceName(d, kDeviceName);
    kpi_IOAudioDevice_setManufacturerName(d, "Xiaomi");
    kpi_IOAudioDevice_setDeviceModelName(d, "WCD934x, WSA881x");
    kpi_IOAudioDevice_setDeviceTransportType(d, kBuiltIn);
    if (!make_engine(d, s_audio->engine)) return false;
    if (!make_engine(d, s_audio->mic.engine)) klog("[AUDIO] no device for the microphones\n");
    return true;
}
bool make_engine(IOAudioDevice *d, IOAudioEngine *&place) noexcept {
    auto *e = static_cast<IOAudioEngine *>(kpi_IOMallocData(kEngineSize));
    if (!e) return false;
    mem_zero(e, kEngineSize);
    kpi_IOAudioEngine_ctor(e, s_engine_meta.as_meta());
    install_vptr(e, s_engine_methods);
    kpi_OSMetaClass_instanceConstructed(s_engine_meta.as_meta());
    place = e;
    const bool ok = kpi_IOAudioEngine_init(e, nullptr) && kpi_IOAudioDevice_activateAudioEngine(d, e) == kIOReturnSuccess;
    release(e);
    return ok;
}

bool make_classes() noexcept {
    const int loaded = kpi_OSKextLoadKextWithIdentifier(kFamily);
    const uint32_t device = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOAudioDevice), engine = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOAudioEngine),
                   stream = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOAudioStream);
    if (loaded != 0 || device != kDeviceSize || engine != kEngineSize || stream != kStreamSize) {
        klog("[AUDIO] IOAudioFamily: load 0x%x, sizes 0x%x 0x%x 0x%x\n", loaded, device, engine, stream);
        return false;
    }
    void *module = kpi_OSMetaClass_preModLoad(kFamily);
    if (!module) return false;
    const bool classes = s_device_meta.init("MalumAudioDevice", &kpi_gMetaClass_IOAudioDevice, kDeviceSize, no_factory) &&
                         s_engine_meta.init("MalumAudioEngine", &kpi_gMetaClass_IOAudioEngine, kEngineSize, no_factory);
    if (kpi_OSMetaClass_postModLoad(module) != 0 || !classes) return false;
    s_device_methods = clone_vtable(kpi_vtable_IOAudioDevice, kpi::kVtableSlotsIOAudioDevice);
    s_engine_methods = clone_vtable(kpi_vtable_IOAudioEngine, kpi::kVtableSlotsIOAudioEngine);
    if (!s_device_methods || !s_engine_methods) return false;
    set_vslot(s_device_methods, kpi::kSlotDtorD0, destroy_device);
    set_vslot(s_device_methods, kpi::kSlotGetMetaClass, device_meta);
    set_vslot(s_device_methods, kpi::kSlotAudioDeviceInitHardware, device_hardware);
    s_open_client = reinterpret_cast<OpenClient>(s_engine_methods[kpi::kSlotNewUserClient5]);
    set_vslot(s_engine_methods, kpi::kSlotNewUserClient5, open_client);
    set_vslot(s_engine_methods, kpi::kSlotAudioStartClient, start_client);
    set_vslot(s_engine_methods, kpi::kSlotDtorD0, destroy_engine);
    set_vslot(s_engine_methods, kpi::kSlotGetMetaClass, engine_meta);
    set_vslot(s_engine_methods, kpi::kSlotAudioEngineInitHardware, engine_hardware);
    set_vslot(s_engine_methods, kpi::kSlotAudioCurrentFrame, current_frame);
    set_vslot(s_engine_methods, kpi::kSlotAudioHiRes, no_fine_intervals);
    set_vslot(s_engine_methods, kpi::kSlotAudioStartEngine, start_engine);
    set_vslot(s_engine_methods, kpi::kSlotAudioStopEngine, stop_engine);
    set_vslot(s_engine_methods, kpi::kSlotAudioFormat, change_format);
    set_vslot(s_engine_methods, kpi::kSlotAudioFormatExtended, change_format_extended);
    set_vslot(s_engine_methods, kpi::kSlotAudioClip, clip);
    set_vslot(s_engine_methods, kpi::kSlotAudioErase, erase);
    set_vslot(s_engine_methods, kpi::kSlotAudioConvertInput, convert);
    return true;
}
bool publish_device() noexcept {
    IOService *resources = kpi_IOService_getResourceService();
    if (!resources || !make_classes()) return false;
    auto *d = static_cast<IOAudioDevice *>(kpi_IOMallocData(kDeviceSize));
    if (!d) return false;
    mem_zero(d, kDeviceSize);
    kpi_IOAudioDevice_ctor(d, s_device_meta.as_meta());
    install_vptr(d, s_device_methods);
    kpi_OSMetaClass_instanceConstructed(s_device_meta.as_meta());
    auto *service = reinterpret_cast<IOService *>(d);
    if (!kpi_IOAudioDevice_init(d, nullptr) || !kpi_IOService_attach(service, resources)) {
        release(d);
        return false;
    }
    kpi_IORegistryEntry_setName(service, "MalumAudioDevice", nullptr);
    if (!kpi_IOAudioDevice_start(d, resources)) {
        kpi_IOService_detach(service, resources);
        release(d);
        return false;
    }
    kpi_IOService_registerService(service, 0u);
    return true;
}

void audio_thread(void *) {
    if (adsp::claim()) {
        const bool ready = s_audio->prepare();
        const bool published = ready && publish_device();
        klog("[AUDIO] %u ms: speakers %s\n", static_cast<uint32_t>(now_usec() / 1000u), published ? "ready" : ready ? "ready, but no sound device" : "not available");
        if (published) s_audio->serve();
        adsp::unclaim();
    }
    kpi_IOExitThread();
}
} // namespace

namespace ravyn::sc8180x_audio {
bool start() noexcept {
    int wanted = 1;
    (void)kpi_PE_parse_boot_argn("malum_audio", &wanted, sizeof(wanted));
    if (wanted == 0) return false;
    auto *a = static_cast<Audio *>(kpi_IOMallocData(sizeof(Audio)));
    if (!a) return false;
    mem_zero(a, sizeof(*a));
    a->lock = kpi_IOLockAlloc();
    if (!a->lock) return false;
    a->level = kFirstLevel;
    int jack = 1;
    (void)kpi_PE_parse_boot_argn("malum_jack", &jack, sizeof(jack));
    a->jack.wanted = jack == 1;
    a->gain = kGain[kFirstLevel];
    a->mic.level = kFirstInLevel;
    a->mic.gain = kGain[kFirstInLevel];
    s_audio = a;
    return kpi_IOCreateThread(audio_thread, nullptr) != nullptr;
}
} // namespace ravyn::sc8180x_audio
