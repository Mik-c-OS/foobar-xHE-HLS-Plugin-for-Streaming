// xHE/HLS Plugin for Streaming - foobar2000 component: Fraunhofer FDK AAC / xHE-AAC decoder, xHE-AAC encoder and generic streaming input (progressive fMP4/WebM, HLS, DASH, playlists; AAC/PCM/Opus/FLAC/Vorbis/MP3 pass-through to foobar2000 packet decoders)
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 MiC

// ---------------------------------------------------------------------------
// Header
static const char g_strName[]        = "xHE/HLS Plugin for Streaming";
static const char g_strDescription[] = "foobar2000 component: xHE/HLS Plugin for Streaming - FDK-AAC/xHE-AAC decoder, generic HLS/DASH streaming input and xHE-AAC encoder";
static const char g_strVersion[]     = "20261225-183700";
// ---------------------------------------------------------------------------

#ifdef FOOBAR_FDK_XHE_TEST
#include <stdexcept>
#define FB2K_THROW_IO_DATA(msg) throw std::runtime_error(msg)
#else
#include <SDK/foobar2000.h>
#include <SDK/input_file_type.h>
#define FB2K_THROW_IO_DATA(msg) throw exception_io_data(msg)
#endif

#ifdef FOOBAR_FDK_XHE_TEST
typedef float audio_sample;
#endif

#include <fdk-aac/aacdecoder_lib.h>

// xHE-AAC encoder header. The Windows FDK package uses pack(1) structs and
// __stdcall declarations when WIN32 is defined; mimic that for the include.
#if defined(_WIN32)
#ifndef WIN32
#define WIN32 1
#define FOOBAR_FDK_XHE_UNDEF_WIN32 1
#endif
#endif
#include <fdk-xhe-aac/xHEAACEnc.h>
#ifdef FOOBAR_FDK_XHE_UNDEF_WIN32
#undef WIN32
#undef FOOBAR_FDK_XHE_UNDEF_WIN32
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
// FDK AAC dynamic API (libfdk-aac-2.dll beside this component)
namespace {

typedef HANDLE_AACDECODER (*fn_aacDecoder_Open)(TRANSPORT_TYPE, UINT);
typedef void (*fn_aacDecoder_Close)(HANDLE_AACDECODER);
typedef AAC_DECODER_ERROR (*fn_aacDecoder_ConfigRaw)(HANDLE_AACDECODER, UCHAR *[], const UINT[]);
typedef AAC_DECODER_ERROR (*fn_aacDecoder_Fill)(HANDLE_AACDECODER, UCHAR *[], const UINT[], UINT *);
typedef AAC_DECODER_ERROR (*fn_aacDecoder_DecodeFrame)(HANDLE_AACDECODER, INT_PCM *, const INT, const UINT);
typedef CStreamInfo *(*fn_aacDecoder_GetStreamInfo)(HANDLE_AACDECODER);
typedef AAC_DECODER_ERROR (*fn_aacDecoder_SetParam)(const HANDLE_AACDECODER, const AACDEC_PARAM, const INT);

struct FdkApi {
    fn_aacDecoder_Open open = nullptr;
    fn_aacDecoder_Close close = nullptr;
    fn_aacDecoder_ConfigRaw configRaw = nullptr;
    fn_aacDecoder_Fill fill = nullptr;
    fn_aacDecoder_DecodeFrame decodeFrame = nullptr;
    fn_aacDecoder_GetStreamInfo getStreamInfo = nullptr;
    fn_aacDecoder_SetParam setParam = nullptr;

    bool loaded = false;
    std::string error;
};

FdkApi g_api;

bool getModuleDirectory(std::wstring &outDir) {
    HMODULE hMod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&getModuleDirectory), &hMod)) {
        return false;
    }
    wchar_t buf[32768];
    DWORD n = GetModuleFileNameW(hMod, buf, _countof(buf));
    if (n == 0 || n >= _countof(buf)) return false;
    std::wstring path(buf, n);
    size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return false;
    outDir.assign(path, 0, slash);
    return true;
}

bool loadFdkApi() {
    if (g_api.loaded) return true;
    if (!g_api.error.empty()) return false;

    std::wstring dir;
    if (!getModuleDirectory(dir)) {
        g_api.error = "cannot determine component directory";
        return false;
    }
    std::wstring dllPath = dir + L"\\libfdk-aac-2.dll";
    HMODULE h = LoadLibraryW(dllPath.c_str());
    if (h == nullptr) {
        g_api.error = "cannot load libfdk-aac-2.dll from the component directory";
        return false;
    }

    g_api.open = reinterpret_cast<fn_aacDecoder_Open>(GetProcAddress(h, "aacDecoder_Open"));
    g_api.close = reinterpret_cast<fn_aacDecoder_Close>(GetProcAddress(h, "aacDecoder_Close"));
    g_api.configRaw = reinterpret_cast<fn_aacDecoder_ConfigRaw>(GetProcAddress(h, "aacDecoder_ConfigRaw"));
    g_api.fill = reinterpret_cast<fn_aacDecoder_Fill>(GetProcAddress(h, "aacDecoder_Fill"));
    g_api.decodeFrame = reinterpret_cast<fn_aacDecoder_DecodeFrame>(GetProcAddress(h, "aacDecoder_DecodeFrame"));
    g_api.getStreamInfo = reinterpret_cast<fn_aacDecoder_GetStreamInfo>(GetProcAddress(h, "aacDecoder_GetStreamInfo"));
    g_api.setParam = reinterpret_cast<fn_aacDecoder_SetParam>(GetProcAddress(h, "aacDecoder_SetParam"));

    if (!g_api.open || !g_api.close || !g_api.configRaw || !g_api.fill || !g_api.decodeFrame ||
        !g_api.getStreamInfo || !g_api.setParam) {
        g_api.error = "libfdk-aac-2.dll: missing decoder exports";
        return false;
    }
    g_api.loaded = true;
    return true;
}

void requireFdkApi() {
    if (!loadFdkApi()) {
        FB2K_THROW_IO_DATA(g_api.error.c_str());
    }
}

// ---------------------------------------------------------------------------
// Small big-endian readers
constexpr uint32_t mk4(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return (a << 24) | (b << 16) | (c << 8) | d;
}
constexpr uint32_t boxMvhd = mk4('m','v','h','d');
constexpr uint32_t boxTrak = mk4('t','r','a','k');
constexpr uint32_t boxTkhd = mk4('t','k','h','d');
constexpr uint32_t boxEdts = mk4('e','d','t','s');
constexpr uint32_t boxElst = mk4('e','l','s','t');
constexpr uint32_t boxMdia = mk4('m','d','i','a');
constexpr uint32_t boxMdhd = mk4('m','d','h','d');
constexpr uint32_t boxHdlr = mk4('h','d','l','r');
constexpr uint32_t boxMinf = mk4('m','i','n','f');
constexpr uint32_t boxStbl = mk4('s','t','b','l');
constexpr uint32_t boxStsd = mk4('s','t','s','d');
constexpr uint32_t boxStts = mk4('s','t','t','s');
constexpr uint32_t boxStsc = mk4('s','t','s','c');
constexpr uint32_t boxStsz = mk4('s','t','s','z');
constexpr uint32_t boxStco = mk4('s','t','c','o');
constexpr uint32_t boxCo64 = mk4('c','o','6','4');
constexpr uint32_t boxStss = mk4('s','t','s','s');
constexpr uint32_t boxUdta = mk4('u','d','t','a');
constexpr uint32_t boxMeta = mk4('m','e','t','a');
constexpr uint32_t boxIlst = mk4('i','l','s','t');
constexpr uint32_t boxData = mk4('d','a','t','a');
constexpr uint32_t boxMean = mk4('m','e','a','n');
constexpr uint32_t boxName = mk4('n','a','m','e');
constexpr uint32_t boxEsds = mk4('e','s','d','s');
constexpr uint32_t boxWave = mk4('w','a','v','e');
constexpr uint32_t boxSinf = mk4('s','i','n','f');
constexpr uint32_t boxMp4a = mk4('m','p','4','a');
constexpr uint32_t boxEnca = mk4('e','n','c','a');
constexpr uint32_t boxIpcm = mk4('i','p','c','m');
constexpr uint32_t boxFpcm = mk4('f','p','c','m');
constexpr uint32_t boxOpus = mk4('O','p','u','s');
constexpr uint32_t boxFLAC = mk4('f','L','a','C');
constexpr uint32_t boxDops = mk4('d','O','p','s');
constexpr uint32_t boxDfla = mk4('d','f','L','a');
constexpr uint32_t boxPcmC = mk4('p','c','m','C');
constexpr uint32_t boxChnl = mk4('c','h','n','l');
constexpr uint32_t boxVrbs = mk4('v','r','b','s');  // synthetic WebM/Vorbis audio entry
constexpr uint32_t boxMp3 = mk4('m','p','3','s');   // synthetic raw MP3 HLS/DASH entry
constexpr uint32_t boxSoun = mk4('s','o','u','n');
constexpr uint32_t boxMvex = mk4('m','v','e','x');
constexpr uint32_t boxTrex = mk4('t','r','e','x');
constexpr uint32_t boxMoof = mk4('m','o','o','f');
constexpr uint32_t boxTraf = mk4('t','r','a','f');
constexpr uint32_t boxTfhd = mk4('t','f','h','d');
constexpr uint32_t boxTfdt = mk4('t','f','d','t');
constexpr uint32_t boxTrun = mk4('t','r','u','n');
constexpr uint32_t boxMdat = mk4('m','d','a','t');

class ByteReader {
public:
    ByteReader() : m_base(nullptr), m_end(0), m_pos(0) {}
    ByteReader(const uint8_t *base, size_t size, size_t pos = 0)
        : m_base(base), m_end(size), m_pos(pos) {}

    size_t pos() const { return m_pos; }
    size_t size() const { return m_end; }
    size_t remaining() const { return m_pos <= m_end ? m_end - m_pos : 0; }
    bool need(size_t n) const { return remaining() >= n; }
    bool ok() const { return m_pos <= m_end; }

    bool seek(size_t p) {
        if (p > m_end) return false;
        m_pos = p;
        return true;
    }

    const uint8_t *base() const { return m_base; }

    bool skip(size_t n) {
        if (!need(n)) return false;
        m_pos += n;
        return true;
    }

    uint8_t u8() {
        if (!need(1)) { m_pos = m_end + 1; return 0; }
        return m_base[m_pos++];
    }
    uint16_t u16() {
        if (!need(2)) { m_pos = m_end + 1; return 0; }
        uint16_t v = (uint16_t)((m_base[m_pos] << 8) | m_base[m_pos + 1]);
        m_pos += 2;
        return v;
    }
    uint32_t u32() {
        if (!need(4)) { m_pos = m_end + 1; return 0; }
        uint32_t v = ((uint32_t)m_base[m_pos] << 24) | ((uint32_t)m_base[m_pos + 1] << 16) |
                     ((uint32_t)m_base[m_pos + 2] << 8) | (uint32_t)m_base[m_pos + 3];
        m_pos += 4;
        return v;
    }
    uint64_t u64() {
        uint64_t hi = u32();
        uint64_t lo = u32();
        return (hi << 32) | lo;
    }
    uint64_t uintN(unsigned n) {
        uint64_t v = 0;
        for (unsigned i = 0; i < n; i++) v = (v << 8) | u8();
        return v;
    }
    const uint8_t *take(size_t n) {
        if (!need(n)) { m_pos = m_end + 1; return nullptr; }
        const uint8_t *p = m_base + m_pos;
        m_pos += n;
        return p;
    }
    ByteReader range(size_t offset, size_t length) const {
        size_t end = offset + length;
        if (end > m_end) end = m_end;
        if (offset > m_end) offset = m_end;
        return ByteReader(m_base, end, offset);
    }

private:
    const uint8_t *m_base;
    size_t m_end;
    size_t m_pos;
};

struct Box {
    uint32_t type = 0;
    size_t start = 0;
    size_t payload = 0;
    size_t payloadSize = 0;
    size_t end = 0;
};

bool nextBox(ByteReader &r, Box &out) {
    if (r.remaining() < 8) return false;
    size_t start = r.pos();
    uint64_t size = r.u32();
    uint32_t type = r.u32();
    uint64_t header = 8;
    if (size == 1) {
        if (!r.need(8)) return false;
        size = r.u64();
        header = 16;
    } else if (size == 0) {
        size = r.size() - start;
    }
    if (size < header || start + size > r.size()) return false;
    out.type = type;
    out.start = start;
    out.payload = start + (size_t)header;
    out.payloadSize = (size_t)size - (size_t)header;
    out.end = start + (size_t)size;
    r.seek(out.end);
    return true;
}

class BitReader {
public:
    BitReader(const uint8_t *data, size_t bytes) : m_data(data), m_bits(bytes * 8), m_pos(0) {}
    bool bits(unsigned n, uint32_t &out) {
        if (m_pos + n > m_bits) return false;
        uint32_t v = 0;
        for (unsigned i = 0; i < n; i++) {
            size_t bit = m_pos + i;
            v = (v << 1) | ((m_data[bit >> 3] >> (7 - (bit & 7))) & 1);
        }
        m_pos += n;
        out = v;
        return true;
    }
    uint32_t bits(unsigned n) {
        uint32_t v = 0;
        bits(n, v);
        return v;
    }
private:
    const uint8_t *m_data;
    size_t m_bits;
    size_t m_pos;
};

// SamplingFrequencyIndex table (5-bit USAC indices 15..27 extend the classic
// 4-bit table; see FDK SamplingRateTable).
const int g_aacRates[28] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                            22050, 16000, 12000, 11025, 8000, 7350, 0, 0, 57600,
                            51200, 40000, 38400, 34150, 28800, 25600, 20000,
                            19200, 17075, 14400, 12800, 9600};
const uint32_t g_usacFrameLength[8] = {768, 1024, 2048, 2048, 4096, 0, 0, 0};

struct AscInfo {
    int aot = 0;
    int sampleRate = 0;
    int channels = 0;
    uint32_t frameLength = 0;  // USAC output frame length in samples
    bool sbr = false;
    bool ps = false;
};

int sampleRateFromIndex(uint32_t idx, unsigned width) {
    if (idx < (uint32_t)(sizeof(g_aacRates) / sizeof(g_aacRates[0]))) return g_aacRates[idx];
    return 0;
}

bool parseAsc(const std::vector<uint8_t> &asc, AscInfo &out) {
    if (asc.empty()) return false;
    BitReader br(asc.data(), asc.size());
    uint32_t aot = br.bits(5);
    if (aot == 31) aot = 32 + br.bits(6);
    if (aot == 0) return false;

    // Generic AudioSpecificConfig header (ISO/IEC 14496-3): 4-bit sampling
    // frequency index plus 4-bit channel configuration. This header is also
    // present in front of the USAC payload.
    int rate = 0;
    uint32_t ch = 0;
    uint32_t sfi = br.bits(4);
    if (sfi == 15) rate = (int)br.bits(24);
    else rate = sampleRateFromIndex(sfi, 4);
    ch = br.bits(4);

    if (aot == 42) {
        // UsacConfig(): usacSamplingFrequencyIndex (5 bits) is the output
        // sampling rate, followed by coreSbrFrameLengthIndex (3 bits) and
        // channelConfigurationIndex (5 bits; FDK supports 1=mono, 2=stereo).
        uint32_t usfi = br.bits(5);
        int usacRate = 0;
        if (usfi == 31) usacRate = (int)br.bits(24);
        else usacRate = sampleRateFromIndex(usfi, 5);
        uint32_t frameIdx = br.bits(3);
        uint32_t cci = br.bits(5);
        if (usacRate > 0) rate = usacRate;
        if (cci == 1 || cci == 2) ch = cci;
        else if (cci != 0) return false;
        out.frameLength = frameIdx < 8 ? g_usacFrameLength[frameIdx] : 0;
        out.sbr = true;
    } else if (aot == 5 || aot == 29) {
        // Explicit hierarchical SBR signalling; extension rate is the
        // output rate. Keep the original AOT for profile naming.
        uint32_t esfi = br.bits(4);
        int extRate = 0;
        if (esfi == 15) extRate = (int)br.bits(24);
        else extRate = sampleRateFromIndex(esfi, 4);
        (void)br.bits(5);  // extension audio object type
        if (extRate > 0) rate = extRate;
        out.sbr = true;
        out.ps = (aot == 29);
    }

    if (rate <= 0) return false;
    out.aot = (int)aot;
    out.sampleRate = rate;
    out.channels = (int)ch;
    return true;
}

const char *profileName(int aot) {
    switch (aot) {
        case 2: return "LC";
        case 5: return "HE";
        case 29: return "HEv2";
        case 42: return "xHE-AAC";
        case 23: return "LD";
        case 39: return "ELD";
        default: return nullptr;
    }
}

// ---------------------------------------------------------------------------
// MP4 parser
struct Mp4Sample {
    uint64_t offset = 0;
    uint32_t size = 0;
    uint32_t duration = 0;
};

struct StscEntry {
    uint32_t firstChunk = 0;
    uint32_t samplesPerChunk = 0;
    uint32_t sampleDescIndex = 0;
};

struct SttsEntry {
    uint32_t count = 0;
    uint32_t delta = 0;
};

struct TagPair {
    std::string name;
    std::string value;
};

struct Mp4Track {
    uint32_t trackId = 0;
    uint32_t mediaTimescale = 0;
    uint64_t mediaDuration = 0;
    uint32_t sampleRateField = 0;
    uint32_t channelCountField = 0;
    uint32_t sampleSizeField = 0;
    uint8_t oti = 0;
    uint32_t avgBitrate = 0;
    bool isAudio = false;
    bool encrypted = false;
    bool hasEsds = false;
    std::vector<uint8_t> asc;
    uint32_t sampleEntry = 0;
    uint32_t pcmBits = 0;
    uint8_t pcmFormatFlags = 0;
    bool pcmBigEndian = false;
    std::vector<uint8_t> opusHead;
    std::vector<uint8_t> flacStreamInfo;
    std::vector<uint8_t> flacSetup;
    std::vector<uint8_t> vorbisPrivate;
    bool webm = false;
    bool rawMp3 = false;
    uint32_t webmTrackNumber = 0;

    uint32_t constantSampleSize = 0;
    uint32_t sampleCount = 0;
    std::vector<uint32_t> sampleSizes;
    std::vector<uint64_t> chunkOffsets;
    std::vector<StscEntry> stsc;
    std::vector<SttsEntry> stts;
    std::vector<uint32_t> syncSamples;

    // edit list (first non-empty entry)
    bool hasEdit = false;
    uint64_t editMediaTime = 0;
    uint64_t editDurationMovie = 0;

    std::vector<Mp4Sample> samples;
    std::vector<uint64_t> dts;
    std::vector<uint8_t> syncFlags;
    uint64_t mediaDurationFromSamples = 0;
};

struct Mp4File {
    uint32_t movieTimescale = 0;
    uint64_t movieDuration = 0;
    bool fragmented = false;
    bool haveMoov = false;
    bool haveAudio = false;
    Mp4Track track;
    std::vector<TagPair> tags;

    // MovieExtends defaults (mvex/trex), used by fragmented MP4 streams.
    bool haveTrex = false;
    uint32_t trexTrackId = 0;
    uint32_t trexSampleDescIndex = 0;
    uint32_t trexDuration = 0;
    uint32_t trexSize = 0;
    uint32_t trexFlags = 0;
};

bool readDescriptor(ByteReader &r, uint8_t &tag, size_t &length) {
    if (!r.need(1)) return false;
    tag = r.u8();
    length = 0;
    for (int i = 0; i < 4; i++) {
        uint8_t b = r.u8();
        if (!r.ok()) return false;
        length = (length << 7) | (b & 0x7F);
        if ((b & 0x80) == 0) return true;
    }
    return false;
}

bool parseEsds(const uint8_t *data, size_t size, Mp4Track &track) {
    ByteReader r(data, size);
    if (!r.need(4)) return false;
    r.skip(4);  // version/flags
    uint8_t tag = 0;
    size_t len = 0;
    if (!readDescriptor(r, tag, len)) return false;
    if (tag != 0x03) return false;
    if (len > r.remaining()) len = r.remaining();
    ByteReader es(data, r.pos() + len, r.pos());
    es.skip(2);  // ES_ID
    uint8_t flags = es.u8();
    if (flags & 0x80) es.skip(2);
    if (flags & 0x40) {
        uint8_t urlLen = es.u8();
        es.skip(urlLen);
    }
    if (flags & 0x20) es.skip(2);

    while (es.remaining() >= 2) {
        uint8_t t = 0;
        size_t l = 0;
        if (!readDescriptor(es, t, l)) break;
        if (l > es.remaining()) l = es.remaining();
        if (t == 0x04) {
            ByteReader dc(data, es.pos() + l, es.pos());
            track.oti = dc.u8();
            dc.skip(1 + 3 + 4 + 4);  // streamType, bufferSizeDB, maxBitrate, avgBitrate
            track.avgBitrate = 0;
            size_t avgPos = es.pos() + 1 + 1 + 3 + 4;
            if (avgPos + 4 <= dc.size()) {
                ByteReader tmp(data, avgPos + 4, avgPos);
                track.avgBitrate = tmp.u32();
            }
            while (dc.remaining() >= 2) {
                uint8_t t2 = 0;
                size_t l2 = 0;
                if (!readDescriptor(dc, t2, l2)) break;
                if (l2 > dc.remaining()) l2 = dc.remaining();
                if (t2 == 0x05) {
                    const uint8_t *p = dc.take(l2);
                    if (p) track.asc.assign(p, p + l2);
                    break;
                }
                dc.skip(l2);
            }
            es.skip(l);
        } else if (t == 0x05) {
            const uint8_t *p = es.take(l);
            if (p) track.asc.assign(p, p + l);
        } else {
            es.skip(l);
        }
    }
    if (!track.asc.empty()) track.hasEsds = true;
    /* MP3 in fMP4/CMAF (mp4a with esds OTI 0x6B/0x69) has no AudioSpecificConfig. */
    if (track.oti == 0x6B || track.oti == 0x69) track.hasEsds = true;
    return track.hasEsds;
}

bool parseAudioSampleEntry(const uint8_t *data, size_t size, Mp4Track &track, uint32_t entryType) {
    ByteReader e(data, size);
    track.sampleEntry = entryType;
    if (!e.need(28)) return false;
    e.skip(6);  // reserved
    e.skip(2);  // data reference index
    uint16_t version = e.u16();
    e.skip(2 + 4);  // revision, vendor
    uint16_t channels = e.u16();
    uint16_t sampleSize = e.u16();
    e.skip(2 + 2);  // compression id, packet size
    uint32_t rateFixed = e.u32();
    uint32_t rate = rateFixed >> 16;

    if (version == 1) {
        e.skip(16);
    } else if (version == 2) {
        e.skip(4);  // sizeOfStructOnly
        uint64_t dblBits = e.u64();
        dblBits = ((dblBits & 0x00000000000000FFULL) << 56) |
                  ((dblBits & 0x000000000000FF00ULL) << 40) |
                  ((dblBits & 0x0000000000FF0000ULL) << 24) |
                  ((dblBits & 0x00000000FF000000ULL) << 8) |
                  ((dblBits & 0x000000FF00000000ULL) >> 8) |
                  ((dblBits & 0x0000FF0000000000ULL) >> 24) |
                  ((dblBits & 0x00FF000000000000ULL) >> 40) |
                  ((dblBits & 0xFF00000000000000ULL) >> 56);
        double dblRate = 0;
        std::memcpy(&dblRate, &dblBits, 8);
        if (dblRate > 0 && dblRate < 1000000) rate = (uint32_t)llround(dblRate);
        channels = (uint16_t)e.u32();
        e.skip(4 + 4 + 4 + 4 + 4 + 4);  // reserved, bits, flags, bytes/packet, frames/packet
    }

    track.sampleRateField = rate;
    track.channelCountField = channels;
    track.sampleSizeField = sampleSize;

    Box b;
    while (nextBox(e, b)) {
        if (b.type == boxEsds) {
            parseEsds(data + b.payload, b.payloadSize, track);
        } else if (b.type == boxWave) {
            ByteReader w(data, b.payload + b.payloadSize, b.payload);
            Box wb;
            while (nextBox(w, wb)) {
                if (wb.type == boxEsds) parseEsds(data + wb.payload, wb.payloadSize, track);
            }
        } else if (b.type == boxSinf) {
            track.encrypted = true;
        } else if (b.type == boxPcmC) {
            const uint8_t *p = data + b.payload;
            if (b.payloadSize >= 6) {
                track.pcmFormatFlags = p[4];
                track.pcmBits = p[5];
                track.pcmBigEndian = ((p[4] & 1u) == 0);
            }
        } else if (b.type == boxDops) {
            // dOps stores pre-skip/rate/gain big-endian; foobar2000's Opus
            // decoder setup is a canonical OpusHead (little-endian fields).
            const uint8_t *p = data + b.payload;
            if (b.payloadSize >= 11 && p[1] > 0) {
                const uint32_t ch = p[1];
                const uint16_t preSkip = (uint16_t)(((uint16_t)p[2] << 8) | p[3]);
                const uint32_t inRate = ((uint32_t)p[4] << 24) | ((uint32_t)p[5] << 16) |
                                        ((uint32_t)p[6] << 8) | p[7];
                const uint16_t gain = (uint16_t)(((uint16_t)p[8] << 8) | p[9]);
                const uint8_t mapping = p[10];
                bool ok = true;
                if (mapping != 0 && b.payloadSize < 11 + 2 + ch) ok = false;
                if (ok) {
                    static const char magic[8] = {'O','p','u','s','H','e','a','d'};
                    std::vector<uint8_t> h(magic, magic + 8);
                    h.push_back(p[0]);
                    h.push_back((uint8_t)ch);
                    h.push_back((uint8_t)(preSkip & 0xff));
                    h.push_back((uint8_t)(preSkip >> 8));
                    h.push_back((uint8_t)(inRate & 0xff));
                    h.push_back((uint8_t)((inRate >> 8) & 0xff));
                    h.push_back((uint8_t)((inRate >> 16) & 0xff));
                    h.push_back((uint8_t)((inRate >> 24) & 0xff));
                    h.push_back((uint8_t)(gain & 0xff));
                    h.push_back((uint8_t)(gain >> 8));
                    h.push_back(mapping);
                    if (mapping != 0) h.insert(h.end(), p + 11, p + 11 + 2 + ch);
                    track.opusHead = std::move(h);
                    track.channelCountField = ch;
                }
            }
        } else if (b.type == boxDfla) {
            const uint8_t *p = data + b.payload;
            if (b.payloadSize >= 4 + 4 + 34) {
                const uint8_t *blk = p + 4;
                const size_t blkLen = b.payloadSize - 4;
                if ((blk[0] & 0x7f) == 0 && blkLen >= 4 + 34 &&
                    (((uint32_t)blk[1] << 16) | ((uint32_t)blk[2] << 8) | blk[3]) >= 34) {
                    track.flacStreamInfo.assign(blk + 4, blk + 4 + 34);
                    track.flacSetup.assign(blk, blk + blkLen);
                }
            }
        }
    }
    if (entryType == boxIpcm || entryType == boxFpcm)
        return track.pcmBits > 0 || track.sampleSizeField > 0;
    if (entryType == boxOpus)
        return !track.opusHead.empty();
    if (entryType == boxFLAC)
        return track.flacStreamInfo.size() == 34;
    return track.hasEsds;
}

void parseStsd(ByteReader r, Mp4Track &track) {
    if (!r.need(8)) return;
    r.skip(4);  // version/flags
    uint32_t count = r.u32();
    Box b;
    for (uint32_t i = 0; i < count && nextBox(r, b); i++) {
        if (b.type == boxMp4a || b.type == boxEnca) {
            if (b.type == boxEnca) track.encrypted = true;
            parseAudioSampleEntry(r.base() + b.payload, b.payloadSize, track, b.type);
        } else if (b.type == boxIpcm || b.type == boxFpcm || b.type == boxOpus || b.type == boxFLAC) {
            parseAudioSampleEntry(r.base() + b.payload, b.payloadSize, track, b.type);
        }
    }
}

enum TrackCodecKind { TRACK_UNKNOWN = 0, TRACK_AAC, TRACK_PCM, TRACK_OPUS, TRACK_FLAC, TRACK_VORBIS, TRACK_MP3 };

TrackCodecKind trackCodecKind(const Mp4Track &t) {
    if (t.sampleEntry == boxMp4a || t.sampleEntry == boxEnca) {
        if (t.oti == 0x6B || t.oti == 0x69) return TRACK_MP3;
        return TRACK_AAC;
    }
    if (t.sampleEntry == boxIpcm || t.sampleEntry == boxFpcm) return TRACK_PCM;
    if (t.sampleEntry == boxOpus) return TRACK_OPUS;
    if (t.sampleEntry == boxFLAC) return TRACK_FLAC;
    if (t.sampleEntry == boxVrbs) return TRACK_VORBIS;
    if (t.sampleEntry == boxMp3) return TRACK_MP3;
    return TRACK_UNKNOWN;
}

bool trackHasSupportedCodec(const Mp4Track &t) {
    switch (trackCodecKind(t)) {
        case TRACK_AAC: return t.hasEsds && !t.asc.empty();
        case TRACK_PCM: return (t.pcmBits > 0 || t.sampleSizeField > 0) && t.channelCountField > 0 &&
                               (t.sampleRateField > 0 || t.mediaTimescale > 0);
        case TRACK_OPUS: return !t.opusHead.empty();
        case TRACK_FLAC: return t.flacStreamInfo.size() == 34;
        case TRACK_VORBIS: return !t.vorbisPrivate.empty();
        case TRACK_MP3: return (t.rawMp3 || t.oti == 0x6B || t.oti == 0x69) &&
                               t.sampleRateField > 0 && t.channelCountField > 0;
        default: return false;
    }
}

void parseStts(ByteReader r, Mp4Track &track) {
    if (!r.need(8)) return;
    r.skip(4);
    uint32_t count = r.u32();
    track.stts.reserve(count);
    for (uint32_t i = 0; i < count && r.need(8); i++) {
        SttsEntry e;
        e.count = r.u32();
        e.delta = r.u32();
        track.stts.push_back(e);
    }
}

void parseStsc(ByteReader r, Mp4Track &track) {
    if (!r.need(8)) return;
    r.skip(4);
    uint32_t count = r.u32();
    track.stsc.reserve(count);
    for (uint32_t i = 0; i < count && r.need(12); i++) {
        StscEntry e;
        e.firstChunk = r.u32();
        e.samplesPerChunk = r.u32();
        e.sampleDescIndex = r.u32();
        track.stsc.push_back(e);
    }
}

void parseStsz(ByteReader r, Mp4Track &track) {
    if (!r.need(12)) return;
    r.skip(4);
    track.constantSampleSize = r.u32();
    track.sampleCount = r.u32();
    if (track.constantSampleSize == 0) {
        if (track.sampleCount > 20000000u) return;
        track.sampleSizes.reserve(track.sampleCount);
        for (uint32_t i = 0; i < track.sampleCount && r.need(4); i++) track.sampleSizes.push_back(r.u32());
    }
}

void parseChunkOffsets(ByteReader r, Mp4Track &track, bool wide) {
    if (!r.need(8)) return;
    r.skip(4);
    uint32_t count = r.u32();
    if (count > 20000000u) return;
    track.chunkOffsets.reserve(count);
    for (uint32_t i = 0; i < count; i++) {
        if (wide) {
            if (!r.need(8)) break;
            track.chunkOffsets.push_back(r.u64());
        } else {
            if (!r.need(4)) break;
            track.chunkOffsets.push_back(r.u32());
        }
    }
}

void parseStss(ByteReader r, Mp4Track &track) {
    if (!r.need(8)) return;
    r.skip(4);
    uint32_t count = r.u32();
    if (count > 20000000u) return;
    track.syncSamples.reserve(count);
    for (uint32_t i = 0; i < count && r.need(4); i++) track.syncSamples.push_back(r.u32());
}

void parseElst(ByteReader r, Mp4Track &track, uint32_t movieTimescale) {
    if (!r.need(8)) return;
    uint8_t version = r.u8();
    r.skip(3);
    uint32_t count = r.u32();
    (void)movieTimescale;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t segDuration = 0;
        int64_t mediaTime = 0;
        if (version == 1) {
            if (!r.need(20)) return;
            segDuration = r.u64();
            mediaTime = (int64_t)r.u64();
        } else {
            if (!r.need(12)) return;
            segDuration = r.u32();
            mediaTime = (int32_t)r.u32();
        }
        uint16_t rateInt = r.u16();
        uint16_t rateFrac = r.u16();
        (void)rateInt;
        (void)rateFrac;
        if (mediaTime >= 0 && !track.hasEdit) {
            track.hasEdit = true;
            track.editMediaTime = (uint64_t)mediaTime;
            track.editDurationMovie = segDuration;
        }
    }
}

void parseStbl(ByteReader r, Mp4Track &track) {
    Box b;
    while (nextBox(r, b)) {
        ByteReader s = r.range(b.payload, b.payloadSize);
        switch (b.type) {
            case boxStsd: parseStsd(s, track); break;
            case boxStts: parseStts(s, track); break;
            case boxStsc: parseStsc(s, track); break;
            case boxStsz: parseStsz(s, track); break;
            case boxStco: parseChunkOffsets(s, track, false); break;
            case boxCo64: parseChunkOffsets(s, track, true); break;
            case boxStss: parseStss(s, track); break;
            default: break;
        }
    }
}

void parseMdia(ByteReader r, Mp4Track &track) {
    Box b;
    while (nextBox(r, b)) {
        ByteReader s = r.range(b.payload, b.payloadSize);
        if (b.type == boxMdhd) {
            if (!s.need(4)) continue;
            uint8_t version = s.u8();
            s.skip(3);
            if (version == 1) {
                if (!s.need(28)) continue;
                s.skip(16);
                track.mediaTimescale = s.u32();
                track.mediaDuration = s.u64();
            } else {
                if (!s.need(16)) continue;
                s.skip(8);
                track.mediaTimescale = s.u32();
                track.mediaDuration = s.u32();
            }
        } else if (b.type == boxHdlr) {
            if (!s.need(12)) continue;
            s.skip(4);
            s.skip(4);
            track.isAudio = (s.u32() == boxSoun);
        } else if (b.type == boxMinf) {
            Box mb;
            while (nextBox(s, mb)) {
                if (mb.type == boxStbl) parseStbl(s.range(mb.payload, mb.payloadSize), track);
            }
        }
    }
}

void parseEdts(ByteReader r, Mp4Track &track, uint32_t movieTimescale) {
    Box b;
    while (nextBox(r, b)) {
        if (b.type == boxElst) parseElst(r.range(b.payload, b.payloadSize), track, movieTimescale);
    }
}

void parseTrak(ByteReader r, Mp4File &file) {
    Mp4Track t;
    Box b;
    while (nextBox(r, b)) {
        ByteReader s = r.range(b.payload, b.payloadSize);
        if (b.type == boxTkhd) {
            if (!s.need(4)) continue;
            uint8_t version = s.u8();
            s.skip(3);
            if (version == 1) {
                if (!s.need(24)) continue;
                s.skip(16);
                t.trackId = s.u32();
            } else {
                if (!s.need(12)) continue;
                s.skip(8);
                t.trackId = s.u32();
            }
        } else if (b.type == boxMdhd || b.type == boxHdlr || b.type == boxMinf) {
            // handled in parseMdia
        } else if (b.type == boxMdia) {
            parseMdia(s, t);
        } else if (b.type == boxEdts) {
            parseEdts(s, t, file.movieTimescale);
        }
    }

    if (!t.isAudio || t.encrypted || !trackHasSupportedCodec(t)) return;

    // Fragmented MP4 initialization segments (moov with mvex/trex) carry no
    // sample tables at all; keep the track (ASC, timing, channel fields) so
    // the fragment decoder can use it.
    const bool haveSampleTable = t.sampleCount > 0 && !t.chunkOffsets.empty() && !t.stsc.empty() &&
                                 (t.constantSampleSize != 0 || !t.sampleSizes.empty());
    if (!haveSampleTable) {
        if (!file.haveAudio) {
            file.track = std::move(t);
            file.haveAudio = true;
        }
        return;
    }

    t.samples.reserve(std::min<uint32_t>(t.sampleCount, 4000000u));
    uint32_t si = 0;
    for (size_t ci = 0; ci < t.chunkOffsets.size() && si < t.sampleCount; ci++) {
        uint32_t spc = t.stsc.front().samplesPerChunk;
        for (size_t k = 0; k < t.stsc.size(); k++) {
            if (t.stsc[k].firstChunk <= ci + 1) spc = t.stsc[k].samplesPerChunk;
            else break;
        }
        uint64_t off = t.chunkOffsets[ci];
        for (uint32_t k = 0; k < spc && si < t.sampleCount; k++, si++) {
            Mp4Sample s;
            s.offset = off;
            s.size = t.constantSampleSize ? t.constantSampleSize : t.sampleSizes[si];
            t.samples.push_back(s);
            off += s.size;
        }
    }
    if (t.samples.empty()) return;

    size_t idx = 0;
    for (size_t i = 0; i < t.stts.size() && idx < t.samples.size(); i++) {
        for (uint32_t k = 0; k < t.stts[i].count && idx < t.samples.size(); k++, idx++) {
            t.samples[idx].duration = t.stts[i].delta;
        }
    }
    uint32_t lastDelta = t.stts.empty() ? 0 : t.stts.back().delta;
    for (; idx < t.samples.size(); idx++) t.samples[idx].duration = lastDelta;

    t.dts.resize(t.samples.size() + 1);
    t.dts[0] = 0;
    for (size_t i = 0; i < t.samples.size(); i++) t.dts[i + 1] = t.dts[i] + t.samples[i].duration;
    t.mediaDurationFromSamples = t.dts.back();

    // No stss box means every sample is a sync sample (ISO/IEC 14496-12).
    t.syncFlags.assign(t.samples.size(), t.syncSamples.empty() ? 1 : 0);
    for (uint32_t s : t.syncSamples) {
        if (s >= 1 && s <= t.samples.size()) t.syncFlags[s - 1] = 1;
    }

    if (!file.haveAudio) {
        file.track = std::move(t);
        file.haveAudio = true;
    }
}

void parseUdta(ByteReader r, Mp4File &file);

void parseIlst(ByteReader r, Mp4File &file) {
    Box b;
    while (nextBox(r, b)) {
        ByteReader item = r.range(b.payload, b.payloadSize);
        std::string freeName;
        Box ib;
        while (nextBox(item, ib)) {
            if (ib.type == boxMean) continue;
            if (ib.type == boxName) {
                ByteReader n = item.range(ib.payload, ib.payloadSize);
                n.skip(4);
                size_t nameLen = n.remaining();
                const uint8_t *p = n.take(nameLen);
                if (p) freeName.assign((const char *)p, nameLen);
                continue;
            }
            if (ib.type != boxData) continue;
            ByteReader d = item.range(ib.payload, ib.payloadSize);
            if (!d.need(8)) continue;
            uint32_t typeInd = d.u32();
            d.skip(4);
            size_t len = d.remaining();
            const uint8_t *payload = d.take(len);
            if (!payload) continue;

            const char *name = nullptr;
            switch (b.type) {
                case mk4(0xA9,'n','a','m'): name = "TITLE"; break;
                case mk4(0xA9,'A','R','T'): name = "ARTIST"; break;
                case mk4('a','A','R','T'): name = "ALBUM ARTIST"; break;
                case mk4(0xA9,'a','l','b'): name = "ALBUM"; break;
                case mk4(0xA9,'d','a','y'): name = "DATE"; break;
                case mk4(0xA9,'g','e','n'): name = "GENRE"; break;
                case mk4(0xA9,'w','r','t'): name = "COMPOSER"; break;
                case mk4(0xA9,'c','m','t'): name = "COMMENT"; break;
                case mk4(0xA9,'l','y','r'): name = "LYRICS"; break;
                case mk4('t','m','p','o'): name = "BPM"; break;
                case mk4('c','p','i','l'): name = "COMPILATION"; break;
                case mk4('t','r','k','n'): name = "TRACKNUMBER"; break;
                case mk4('d','i','s','k'): name = "DISCNUMBER"; break;
                default: break;
            }

            if (b.type == mk4('t','r','k','n') || b.type == mk4('d','i','s','k')) {
                if (len >= 4) {
                    uint32_t num = ((uint32_t)payload[2] << 8) | payload[3];
                    uint32_t total = len >= 6 ? (((uint32_t)payload[4] << 8) | payload[5]) : 0;
                    if (num > 0) {
                        char buf[32];
                        snprintf(buf, sizeof(buf), "%u", num);
                        file.tags.push_back({(b.type == mk4('t','r','k','n')) ? "TRACKNUMBER" : "DISCNUMBER", buf});
                    }
                    if (total > 0) {
                        char buf[32];
                        snprintf(buf, sizeof(buf), "%u", total);
                        file.tags.push_back({(b.type == mk4('t','r','k','n')) ? "TRACKTOTAL" : "DISCTOTAL", buf});
                    }
                }
                continue;
            }

            if (typeInd == 1) {
                if (!name) name = freeName.empty() ? nullptr : freeName.c_str();
                if (name && len > 0) file.tags.push_back({name, std::string((const char *)payload, len)});
            } else if (typeInd == 21) {
                if (!name) name = freeName.empty() ? nullptr : freeName.c_str();
                if (name && len > 0 && len <= 8) {
                    uint64_t v = 0;
                    for (size_t i = 0; i < len; i++) v = (v << 8) | payload[i];
                    char buf[32];
                    snprintf(buf, sizeof(buf), "%llu", (unsigned long long)v);
                    file.tags.push_back({name, buf});
                }
            }
        }
    }
}

void parseMeta(ByteReader r, Mp4File &file) {
    if (!r.need(4)) return;
    r.skip(4);
    Box b;
    while (nextBox(r, b)) {
        if (b.type == boxIlst) parseIlst(r.range(b.payload, b.payloadSize), file);
    }
}

void parseUdta(ByteReader r, Mp4File &file) {
    Box b;
    while (nextBox(r, b)) {
        if (b.type == boxMeta) parseMeta(r.range(b.payload, b.payloadSize), file);
    }
}

void parseMoov(const uint8_t *data, size_t size, Mp4File &file) {
    ByteReader r(data, size);
    Box b;
    while (nextBox(r, b)) {
        ByteReader s = r.range(b.payload, b.payloadSize);
        switch (b.type) {
            case boxMvhd: {
                if (!s.need(4)) break;
                uint8_t version = s.u8();
                s.skip(3);
                if (version == 1) {
                    if (!s.need(28)) break;
                    s.skip(16);
                    file.movieTimescale = s.u32();
                    file.movieDuration = s.u64();
                } else {
                    if (!s.need(16)) break;
                    s.skip(8);
                    file.movieTimescale = s.u32();
                    file.movieDuration = s.u32();
                }
                break;
            }
            case boxTrak:
                parseTrak(s, file);
                break;
            case boxUdta:
                parseUdta(s, file);
                break;
            case boxMvex: {
                file.fragmented = true;
                Box mb;
                while (nextBox(s, mb)) {
                    if (mb.type != boxTrex) continue;
                    ByteReader t = s.range(mb.payload, mb.payloadSize);
                    if (!t.need(24)) continue;
                    t.skip(4);  // version/flags
                    file.trexTrackId = t.u32();
                    file.trexSampleDescIndex = t.u32();
                    file.trexDuration = t.u32();
                    file.trexSize = t.u32();
                    file.trexFlags = t.u32();
                    file.haveTrex = true;
                }
                break;
            }
            default:
                break;
        }
    }
}

// ---------------------------------------------------------------------------
// Shared decode core (used by the foobar2000 input class and the test harness)
struct StreamInfo {
    AscInfo asc;
    TrackCodecKind codec = TRACK_UNKNOWN;
    int outRate = 0;
    int outChannels = 0;
    int bitsPerSample = 16;
    bool floatPcm = false;
    bool pcmBigEndian = false;
    bool lossless = false;
    uint32_t mediaTimescale = 0;
    double duration = 0;
    uint64_t editMediaTime = 0;
    uint64_t skipSamples = 0;
    uint64_t totalSamples = UINT64_MAX;
    uint64_t bitrateKbps = 0;
};

bool parseOpusHeadInfo(const std::vector<uint8_t> &h, int &rate, int &channels) {
    static const char magic[8] = {'O','p','u','s','H','e','a','d'};
    if (h.size() < 19 || std::memcmp(h.data(), magic, 8) != 0) return false;
    channels = (int)h[9];
    if (channels < 1) return false;
    const uint8_t mapping = h[18];
    if (mapping != 0 && h.size() < 21u + (size_t)channels) return false;
    rate = 48000;  // Opus always decodes at 48 kHz
    return true;
}

bool parseFlacStreamInfo(const std::vector<uint8_t> &si, int &rate, int &channels, int &bits) {
    if (si.size() != 34) return false;
    uint64_t v = 0;
    for (int i = 10; i < 18; i++) v = (v << 8) | si[(size_t)i];
    rate = (int)((v >> 44) & 0xFFFFF);
    channels = (int)(((v >> 41) & 0x7) + 1);
    bits = (int)(((v >> 36) & 0x1F) + 1);
    return rate > 0 && channels > 0 && bits > 0;
}

struct Mp3FrameInfo {
    int bitrate = 0;
    int rate = 0;
    int channels = 0;
    size_t frameSize = 0;
};

bool mp3ParseHeader(const uint8_t *p, size_t n, Mp3FrameInfo &out) {
    out = Mp3FrameInfo();
    if (n < 4 || p[0] != 0xFF || (p[1] & 0xE0) != 0xE0) return false;
    const int verBits = (p[1] >> 3) & 3;   // 3 = MPEG1, 2 = MPEG2, 0 = MPEG2.5
    const int layer = (p[1] >> 1) & 3;     // 1 = Layer III
    if (verBits == 1 || layer != 1) return false;
    const int brIdx = (p[2] >> 4) & 0xF;
    const int srIdx = (p[2] >> 2) & 3;
    if (brIdx == 0 || brIdx == 15 || srIdx == 3) return false;
    static const int brMpeg1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    static const int brMpeg2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
    static const int srBase[3] = {44100, 48000, 32000};
    int rate = srBase[srIdx];
    if (verBits == 2) rate /= 2;
    else if (verBits == 0) rate /= 4;
    const int bitrate = (verBits == 3 ? brMpeg1[brIdx] : brMpeg2[brIdx]) * 1000;
    if (rate <= 0 || bitrate <= 0) return false;
    const int pad = (p[2] >> 1) & 1;
    const size_t frameSize = (size_t)((verBits == 3 ? 144 : 72) * bitrate / rate + pad);
    if (frameSize < 4 || frameSize > 4096) return false;
    const int chMode = (p[3] >> 6) & 3;
    out.bitrate = bitrate;
    out.rate = rate;
    out.channels = (chMode == 3) ? 1 : 2;
    out.frameSize = frameSize;
    return true;
}

bool findMp3FrameInfo(const uint8_t *data, size_t size, int &rate, int &channels) {
    if (data == nullptr) return false;
    for (size_t i = 0; i + 4 <= size && i < 8192; i++) {
        Mp3FrameInfo fi;
        if (mp3ParseHeader(data + i, size - i, fi)) {
            if (i + fi.frameSize > size) continue;
            rate = fi.rate;
            channels = fi.channels;
            return true;
        }
    }
    return false;
}

bool parseVorbisPrivateInfo(const std::vector<uint8_t> &priv, int &rate, int &channels) {
    // Matroska CodecPrivate for A_VORBIS: Xiph laced 3 headers (ident, comment, setup).
    if (priv.size() < 8 || priv[0] != 2) return false;
    size_t pos = 1;
    for (int i = 0; i < 2; i++) {
        for (;;) {
            if (pos >= priv.size()) return false;
            uint8_t v = priv[pos++];
            if (v < 255) break;
        }
    }
    if (pos + 16 > priv.size()) return false;
    const uint8_t *id = priv.data() + pos;
    if (id[0] != 1 || std::memcmp(id + 1, "vorbis", 6) != 0) return false;
    channels = (int)id[11];
    rate = (int)((uint32_t)id[12] | ((uint32_t)id[13] << 8) | ((uint32_t)id[14] << 16) | ((uint32_t)id[15] << 24));
    return channels > 0 && rate > 0;
}

const char *streamCodecName(const StreamInfo &info) {
    switch (info.codec) {
        case TRACK_AAC: return info.asc.aot == 42 ? "xHE-AAC" : "AAC";
        case TRACK_PCM: return "PCM";
        case TRACK_OPUS: return "Opus";
        case TRACK_FLAC: return "FLAC";
        case TRACK_VORBIS: return "Vorbis";
        case TRACK_MP3: return "MP3";
        default: return "";
    }
}

bool computeStreamInfo(const Mp4File &mp4, uint64_t fileSize, StreamInfo &out) {
    const Mp4Track &t = mp4.track;
    out = StreamInfo();
    out.codec = trackCodecKind(t);
    out.mediaTimescale = t.mediaTimescale;
    int rate = 0, channels = 0;
    switch (out.codec) {
        case TRACK_AAC:
            if (!parseAsc(t.asc, out.asc)) return false;
            rate = out.asc.sampleRate > 0 ? out.asc.sampleRate : (int)t.sampleRateField;
            channels = out.asc.channels > 0 ? out.asc.channels : (int)t.channelCountField;
            out.bitsPerSample = 16;
            break;
        case TRACK_PCM:
            rate = t.mediaTimescale > 0 ? (int)t.mediaTimescale : (int)t.sampleRateField;
            channels = (int)t.channelCountField;
            out.bitsPerSample = (int)(t.pcmBits > 0 ? t.pcmBits : t.sampleSizeField);
            out.floatPcm = (t.sampleEntry == boxFpcm);
            out.pcmBigEndian = t.pcmBigEndian;
            out.lossless = true;
            if (out.bitsPerSample <= 0) return false;
            break;
        case TRACK_OPUS:
            if (!parseOpusHeadInfo(t.opusHead, rate, channels)) return false;
            out.bitsPerSample = 16;
            break;
        case TRACK_FLAC: {
            int bits = 0;
            if (!parseFlacStreamInfo(t.flacStreamInfo, rate, channels, bits)) return false;
            out.bitsPerSample = bits;
            out.lossless = true;
            break;
        }
        case TRACK_VORBIS:
            if (!parseVorbisPrivateInfo(t.vorbisPrivate, rate, channels)) return false;
            out.bitsPerSample = 16;
            break;
        case TRACK_MP3:
            rate = (int)t.sampleRateField;
            channels = (int)t.channelCountField;
            out.bitsPerSample = 16;
            break;
        default:
            return false;
    }
    out.outRate = rate;
    out.outChannels = channels;
    if (out.outRate <= 0 || out.outChannels <= 0) return false;

    uint64_t mediaDuration = t.mediaDuration;
    if (mediaDuration == 0 || mediaDuration == 0xFFFFFFFFull) mediaDuration = t.mediaDurationFromSamples;

    double duration = 0;
    uint64_t editMediaTime = 0;
    if (t.hasEdit && t.editDurationMovie > 0 && mp4.movieTimescale > 0) {
        duration = (double)t.editDurationMovie / (double)mp4.movieTimescale;
        editMediaTime = t.editMediaTime;
    } else if (t.mediaTimescale > 0 && mediaDuration > 0) {
        duration = (double)mediaDuration / (double)t.mediaTimescale;
    } else if (mp4.movieTimescale > 0 && mp4.movieDuration > 0) {
        duration = (double)mp4.movieDuration / (double)mp4.movieTimescale;
    }

    out.duration = duration > 0 ? duration : 0;
    out.editMediaTime = editMediaTime;
    out.skipSamples = 0;
    if (t.mediaTimescale > 0 && editMediaTime > 0) {
        out.skipSamples = (uint64_t)llround((double)editMediaTime * (double)out.outRate / (double)t.mediaTimescale);
    }

    if (out.duration > 0) {
        // Edit list duration already describes the trimmed playback length;
        // skipSamples only aligns the decoder output to it (no second subtraction).
        out.totalSamples = (uint64_t)llround(out.duration * (double)out.outRate);
    } else {
        out.totalSamples = UINT64_MAX;
    }

    uint64_t bitrate = t.avgBitrate;
    if (bitrate == 0 && out.duration > 0 && fileSize > 0) {
        bitrate = (uint64_t)((double)fileSize * 8.0 / out.duration);
    }
    out.bitrateKbps = (bitrate + 500) / 1000;
    return true;
}

Mp4File makeRawMp3Init(int rate, int channels) {
    Mp4File f;
    Mp4Track &t = f.track;
    t.trackId = 1;
    t.sampleEntry = boxMp3;
    t.rawMp3 = true;
    t.isAudio = true;
    t.sampleRateField = (uint32_t)rate;
    t.channelCountField = (uint32_t)channels;
    t.mediaTimescale = (uint32_t)rate;
    t.mediaDuration = 0;
    f.haveMoov = true;
    f.haveAudio = true;
    return f;
}

struct SeekPlan {
    bool atEnd = false;
    size_t startIndex = 0;
    uint64_t discard = 0;
    uint64_t targetOut = 0;
    uint64_t remaining = 0;
};

SeekPlan computeSeekPlan(const Mp4Track &t, const StreamInfo &info, double seconds) {
    SeekPlan p;
    if (!(seconds > 0)) seconds = 0;
    p.targetOut = (uint64_t)llround(seconds * (double)info.outRate);
    if (info.totalSamples != UINT64_MAX && p.targetOut >= info.totalSamples) {
        p.atEnd = true;
        p.targetOut = info.totalSamples;
        p.remaining = 0;
        return p;
    }

    uint64_t targetMedia = info.editMediaTime;
    if (t.mediaTimescale > 0) {
        targetMedia += (uint64_t)llround(seconds * (double)t.mediaTimescale);
    }

    size_t i = 0;
    if (!t.dts.empty()) {
        auto it = std::upper_bound(t.dts.begin(), t.dts.end(), targetMedia);
        if (it != t.dts.begin()) i = (size_t)(it - t.dts.begin()) - 1;
        if (i >= t.samples.size()) i = t.samples.size() - 1;
    }

    size_t start = i;
    if (!t.syncFlags.empty()) {
        while (start > 0 && !t.syncFlags[start]) start--;
    } else if (start > 48) {
        start -= 48;
    }

    int64_t decodedStart = 0;
    if (t.mediaTimescale > 0 && start < t.dts.size()) {
        decodedStart = (int64_t)llround((double)t.dts[start] * (double)info.outRate / (double)t.mediaTimescale);
    }
    decodedStart -= (int64_t)info.skipSamples;
    int64_t discard = (int64_t)p.targetOut - decodedStart;
    if (discard < 0) discard = 0;

    p.startIndex = start;
    p.discard = (uint64_t)discard;
    p.remaining = (info.totalSamples == UINT64_MAX) ? UINT64_MAX : (info.totalSamples - p.targetOut);
    return p;
}

// Dynamic FDK AAC decoder handle (libfdk-aac-2.dll).
class FdkDecoder {
public:
    FdkDecoder() = default;
    ~FdkDecoder() { close(); }
    FdkDecoder(const FdkDecoder &) = delete;
    FdkDecoder &operator=(const FdkDecoder &) = delete;

    bool open(const std::vector<uint8_t> &asc, std::string &error) {
        close();
        if (!loadFdkApi()) {
            error = g_api.error;
            return false;
        }
        if (asc.empty()) {
            error = "FDK AAC: missing AudioSpecificConfig";
            return false;
        }
        m_dec = g_api.open(TT_MP4_RAW, 1);
        if (m_dec == nullptr) {
            error = "FDK AAC: aacDecoder_Open failed";
            return false;
        }
        g_api.setParam(m_dec, AAC_PCM_OUTPUT_CHANNEL_MAPPING, 1);

        UCHAR *ascPtr = const_cast<UCHAR *>(asc.data());
        UINT ascLen = (UINT)asc.size();
        AAC_DECODER_ERROR err = g_api.configRaw(m_dec, &ascPtr, &ascLen);
        if (err != AAC_DEC_OK) {
            close();
            error = "FDK AAC: invalid AudioSpecificConfig";
            return false;
        }
        // Local playback: keep the coded level (do not apply MPEG-D DRC /
        // loudness normalisation), use noise substitution for concealment.
        g_api.setParam(m_dec, AAC_UNIDRC_SET_EFFECT, -1);
        g_api.setParam(m_dec, AAC_DRC_REFERENCE_LEVEL, -1);
        g_api.setParam(m_dec, AAC_CONCEAL_METHOD, 1);
        m_pcm.assign(4096u * 32u, 0);
        return true;
    }

    void close() {
        if (m_dec != nullptr) {
            g_api.close(m_dec);
            m_dec = nullptr;
        }
    }

    bool isOpen() const { return m_dec != nullptr; }

    // Decodes one raw access unit. Returns true if a PCM frame was produced.
    bool decodeAu(const uint8_t *au, size_t auSize, int &frameSize, int &channels, int &rate) {
        if (m_dec == nullptr || au == nullptr || auSize == 0) return false;
        UCHAR *buf = const_cast<UCHAR *>(au);
        UINT size = (UINT)auSize;
        UINT valid = size;
        AAC_DECODER_ERROR err = g_api.fill(m_dec, &buf, &size, &valid);
        if (err != AAC_DEC_OK) return false;
        return decodeFrame(0, frameSize, channels, rate);
    }

    // Drains a delayed PCM frame at the end of the stream (AACDEC_FLUSH).
    bool flushAu(int &frameSize, int &channels, int &rate) {
        if (m_dec == nullptr) return false;
        return decodeFrame(AACDEC_FLUSH, frameSize, channels, rate);
    }

    const INT_PCM *pcm() const { return m_pcm.data(); }
    HANDLE_AACDECODER handle() const { return m_dec; }
    const CStreamInfo *streamInfo() const {
        return (m_dec != nullptr && g_api.getStreamInfo != nullptr) ? g_api.getStreamInfo(m_dec) : nullptr;
    }
    uint32_t outputDelay() const {
        const CStreamInfo *si = streamInfo();
        return si != nullptr ? si->outputDelay : 0;
    }

private:
    bool decodeFrame(UINT flags, int &frameSize, int &channels, int &rate) {
        AAC_DECODER_ERROR err = g_api.decodeFrame(m_dec, m_pcm.data(), (INT)m_pcm.size(), flags);
        if (err != AAC_DEC_OK) return false;
        CStreamInfo *si = g_api.getStreamInfo(m_dec);
        if (si == nullptr || si->frameSize <= 0 || si->numChannels <= 0 || si->sampleRate <= 0) return false;
        if (si->frameSize > 4096 || si->numChannels > 32) return false;
        frameSize = si->frameSize;
        channels = si->numChannels;
        rate = si->sampleRate;
        return true;
    }

    HANDLE_AACDECODER m_dec = nullptr;
    std::vector<INT_PCM> m_pcm;
};


// ---------------------------------------------------------------------------
// Decoded PCM view shared by the AAC (FDK) and pass-through (foobar2000 SDK
// packet_decoder) paths. Samples are 32-bit float (audio_sample), so PCM in
// 24-bit/32-bit/float containers is not reduced to 16 bit here.
struct PcmView {
    const audio_sample *data = nullptr;
    size_t frames = 0;
    unsigned rate = 0;
    unsigned channels = 0;
};

// Universal frame decoder: AAC/xHE through FDK AAC, PCM/Opus/FLAC handed to
// foobar2000's packet decoders (no own PCM/Opus/FLAC decoder in this plugin).
class GenericDecoder {
public:
    ~GenericDecoder() { close(); }

    bool open(const Mp4Track &track, const StreamInfo &info, std::string &error) {
        close();
        m_kind = info.codec;
        if (m_kind == TRACK_AAC) {
            if (!m_fdk.open(track.asc, error)) return false;
            m_open = true;
            return true;
        }
#ifndef FOOBAR_FDK_XHE_TEST
        if (m_kind == TRACK_PCM) {
            if (!openPcm(info, error)) return false;
        } else if (m_kind == TRACK_OPUS) {
            if (track.opusHead.empty()) {
                error = "Opus: missing OpusHead";
                return false;
            }
            try {
                if (track.webm) {
                    packet_decoder::matroska_setup setup = {};
                    setup.codec_id = "A_OPUS";
                    setup.sample_rate = (uint32_t)info.outRate;
                    setup.sample_rate_output = (uint32_t)info.outRate;
                    setup.channels = (uint32_t)info.outChannels;
                    setup.codec_private_size = track.opusHead.size();
                    setup.codec_private = track.opusHead.data();
                    packet_decoder::g_open(m_pd, true, packet_decoder::owner_matroska, 0, &setup, sizeof(setup), m_abort);
                } else {
                    packet_decoder::g_open(m_pd, true, packet_decoder::owner_MP4_Opus, 0, track.opusHead.data(),
                                           track.opusHead.size(), m_abort);
                }
            } catch (const std::exception &e) {
                error = e.what();
                return false;
            } catch (...) {
                error = "foobar2000 Opus decoder not available";
                return false;
            }
            if (!m_pd.is_valid()) {
                error = "foobar2000 Opus decoder not available";
                return false;
            }
        } else if (m_kind == TRACK_VORBIS) {
            if (track.vorbisPrivate.empty()) {
                error = "Vorbis: missing CodecPrivate";
                return false;
            }
            packet_decoder::matroska_setup setup = {};
            setup.codec_id = "A_VORBIS";
            setup.sample_rate = (uint32_t)info.outRate;
            setup.sample_rate_output = (uint32_t)info.outRate;
            setup.channels = (uint32_t)info.outChannels;
            setup.codec_private_size = track.vorbisPrivate.size();
            setup.codec_private = track.vorbisPrivate.data();
            try {
                packet_decoder::g_open(m_pd, true, packet_decoder::owner_matroska, 0, &setup, sizeof(setup), m_abort);
            } catch (const std::exception &e) {
                error = e.what();
                return false;
            } catch (...) {
                error = "foobar2000 Vorbis decoder not available";
                return false;
            }
            if (!m_pd.is_valid()) {
                error = "foobar2000 Vorbis decoder not available";
                return false;
            }
        } else if (m_kind == TRACK_MP3) {
            packet_decoder::matroska_setup setup = {};
            setup.codec_id = "A_MPEG/L3";
            setup.sample_rate = (uint32_t)info.outRate;
            setup.sample_rate_output = (uint32_t)info.outRate;
            setup.channels = (uint32_t)info.outChannels;
            setup.codec_private_size = 0;
            setup.codec_private = nullptr;
            try {
                packet_decoder::g_open(m_pd, true, packet_decoder::owner_matroska, 0, &setup, sizeof(setup), m_abort);
            } catch (const std::exception &e) {
                error = e.what();
                return false;
            } catch (...) {
                error = "foobar2000 MP3 decoder not available";
                return false;
            }
            if (!m_pd.is_valid()) {
                error = "foobar2000 MP3 decoder not available";
                return false;
            }
        } else if (m_kind == TRACK_FLAC) {
            if (track.flacStreamInfo.size() != 34) {
                error = "FLAC: missing STREAMINFO";
                return false;
            }
            buildFlacCandidates(track);
            bool flacOpened = false;
            for (size_t i = 0; i < m_flacCandidates.size(); i++) {
                std::string e2;
                if (openFlacCandidate(i, e2)) {
                    m_flacCandidate = i;
                    flacOpened = true;
                    break;
                }
                error = e2;
            }
            if (!flacOpened) return false;
        } else {
            error = "unsupported audio codec";
            return false;
        }
        m_open = true;
        return true;
#else
        error = "pass-through decoder unavailable in test build";
        return false;
#endif
    }

    void close() {
        m_fdk.close();
#ifndef FOOBAR_FDK_XHE_TEST
        m_pd.reset();
#endif
        m_open = false;
        m_flushed = false;
        m_flacConfirmed = false;
        m_flacCandidate = 0;
        m_flacCandidates.clear();
    }

    bool isOpen() const { return m_open; }
    TrackCodecKind kind() const { return m_kind; }
    uint32_t outputDelay() const { return m_kind == TRACK_AAC ? m_fdk.outputDelay() : 0; }

    // Decodes one access unit. Returns false on decoder failure; out.frames == 0
    // means "no output yet" (decoder delay), not an error.
    bool decodeAu(const uint8_t *au, size_t auSize, PcmView &out, std::string &error) {
        out = PcmView();
        if (!m_open) {
            error = "decoder not open";
            return false;
        }
        if (m_kind == TRACK_AAC) return decodeFdk(au, auSize, false, out);
#ifndef FOOBAR_FDK_XHE_TEST
        if (m_kind == TRACK_FLAC && !m_flacConfirmed) {
            for (;;) {
                bool ok = decodePacket(au, auSize, out, error);
                if (ok && out.frames > 0) {
                    m_flacConfirmed = true;
                    return true;
                }
                if (m_flacCandidate + 1 >= m_flacCandidates.size()) {
                    if (error.empty()) error = "FLAC: decoder rejected stream setup";
                    return false;
                }
                m_flacCandidate++;
                std::string e2;
                if (!openFlacCandidate(m_flacCandidate, e2)) {
                    error = e2;
                    return false;
                }
                out = PcmView();
                error.clear();
            }
        }
        return decodePacket(au, auSize, out, error);
#else
        error = "pass-through decoder unavailable in test build";
        return false;
#endif
    }

    bool flush(PcmView &out, std::string &error) {
        out = PcmView();
        if (!m_open) {
            error = "decoder not open";
            return false;
        }
        if (m_kind == TRACK_AAC) return decodeFdk(nullptr, 0, true, out);
        if (m_flushed) return true;
        m_flushed = true;
#ifndef FOOBAR_FDK_XHE_TEST
        if (m_kind == TRACK_FLAC && !m_flacConfirmed) return true;
        return decodePacket(nullptr, 0, out, error);
#else
        return true;
#endif
    }

private:
    bool decodeFdk(const uint8_t *au, size_t auSize, bool flush, PcmView &out) {
        int frameSize = 0, ch = 0, r = 0;
        bool got = flush ? m_fdk.flushAu(frameSize, ch, r) : m_fdk.decodeAu(au, auSize, frameSize, ch, r);
        if (!got) return true;
        if (frameSize <= 0 || ch <= 0 || r <= 0) return true;
        const size_t n = (size_t)frameSize * (size_t)ch;
        m_tmp.resize(n);
        const INT_PCM *pcm = m_fdk.pcm();
        for (size_t i = 0; i < n; i++) m_tmp[i] = (audio_sample)pcm[i] * (audio_sample)(1.0 / 32768.0);
        out.data = m_tmp.data();
        out.frames = (size_t)frameSize;
        out.rate = (unsigned)r;
        out.channels = (unsigned)ch;
        return true;
    }

    bool decodePacket(const uint8_t *au, size_t auSize, PcmView &out, std::string &error) {
#ifndef FOOBAR_FDK_XHE_TEST
        if (!m_pd.is_valid()) {
            error = "decoder not open";
            return false;
        }
        try {
            m_chunk.reset();
            m_pd->decode(auSize ? au : nullptr, auSize, m_chunk, m_abort);
        } catch (const std::exception &e) {
            error = e.what();
            return false;
        } catch (...) {
            error = "audio decoder failed";
            return false;
        }
        if (m_chunk.get_sample_count() > 0 && m_chunk.get_channels() > 0 && m_chunk.get_srate() > 0) {
            out.data = m_chunk.get_data();
            out.frames = m_chunk.get_sample_count();
            out.rate = m_chunk.get_srate();
            out.channels = m_chunk.get_channels();
        }
        return true;
#else
        (void)au; (void)auSize; (void)out; (void)error;
        return true;
#endif
    }

#ifndef FOOBAR_FDK_XHE_TEST
    bool openPcm(const StreamInfo &info, std::string &error) {
        packet_decoder::matroska_setup setup = {};
        setup.codec_id = info.floatPcm ? "A_PCM/FLOAT/IEEE"
                         : (info.pcmBigEndian ? "A_PCM/INT/BIG" : "A_PCM/INT/LIT");
        setup.sample_rate = (uint32_t)info.outRate;
        setup.sample_rate_output = (uint32_t)info.outRate;
        setup.channels = (uint32_t)info.outChannels;
        setup.codec_private_size = 0;
        setup.codec_private = nullptr;
        try {
            packet_decoder::g_open(m_pd, true, packet_decoder::owner_matroska, 0, &setup, sizeof(setup), m_abort);
        } catch (const std::exception &e) {
            error = e.what();
            return false;
        } catch (...) {
            error = "foobar2000 PCM decoder not available";
            return false;
        }
        if (!m_pd.is_valid()) {
            error = "foobar2000 PCM decoder not available";
            return false;
        }
        m_pd->set_stream_property(packet_decoder::property_samplerate, (t_size)info.outRate, nullptr, 0);
        m_pd->set_stream_property(packet_decoder::property_channels, (t_size)info.outChannels, nullptr, 0);
        m_pd->set_stream_property(packet_decoder::property_bitspersample, (t_size)info.bitsPerSample, nullptr, 0);
        m_pd->set_stream_property(packet_decoder::property_byteorder, info.pcmBigEndian ? 0 : 1, nullptr, 0);
        m_pd->set_stream_property(packet_decoder::property_signed, 1, nullptr, 0);
        return true;
    }

    void buildFlacCandidates(const Mp4Track &track) {
        m_flacCandidates.clear();
        std::vector<uint8_t> meta = track.flacSetup;
        if (meta.size() < 4 + 34 || (meta[0] & 0x7f) != 0) {
            meta.clear();
            meta.push_back(0x80); meta.push_back(0); meta.push_back(0); meta.push_back(34);
            meta.insert(meta.end(), track.flacStreamInfo.begin(), track.flacStreamInfo.end());
        }
        auto withMagic = [](std::vector<uint8_t> v) {
            std::vector<uint8_t> r = {'f','L','a','C'};
            r.insert(r.end(), v.begin(), v.end());
            return r;
        };
        m_flacCandidates.push_back(meta);              // dfLa metadata blocks (last flag as stored)
        m_flacCandidates.push_back(withMagic(meta));   // "fLaC" + metadata blocks
        std::vector<uint8_t> nonLast = meta;
        if (!nonLast.empty()) nonLast[0] &= 0x7f;
        m_flacCandidates.push_back(nonLast);
        m_flacCandidates.push_back(withMagic(nonLast));
        m_flacCandidates.push_back(track.flacStreamInfo);  // bare STREAMINFO (last resort)
    }

    bool openFlacCandidate(size_t idx, std::string &error) {
        m_pd.reset();
        if (idx >= m_flacCandidates.size()) {
            error = "FLAC: decoder setup unavailable";
            return false;
        }
        const std::vector<uint8_t> &setup = m_flacCandidates[idx];
        try {
            packet_decoder::g_open(m_pd, true, packet_decoder::owner_MP4_FLAC, 0, setup.data(), setup.size(), m_abort);
        } catch (const std::exception &e) {
            error = e.what();
            return false;
        } catch (...) {
            error = "foobar2000 FLAC decoder not available";
            return false;
        }
        if (!m_pd.is_valid()) {
            error = "foobar2000 FLAC decoder not available";
            return false;
        }
        m_flushed = false;
        return true;
    }
#endif

    TrackCodecKind m_kind = TRACK_UNKNOWN;
    bool m_open = false;
    bool m_flushed = false;
    bool m_flacConfirmed = false;
    size_t m_flacCandidate = 0;
    std::vector<std::vector<uint8_t>> m_flacCandidates;
    FdkDecoder m_fdk;
#ifndef FOOBAR_FDK_XHE_TEST
    service_ptr_t<packet_decoder> m_pd;
    audio_chunk_impl m_chunk;
    abort_callback_dummy m_abort;
#endif
    std::vector<audio_sample> m_tmp;
};

// ---------------------------------------------------------------------------
// Gapless playback session: turns media samples into PCM output samples.
// Handles container priming (edit list media_time via StreamInfo::skipSamples),
// the decoder's own outputDelay and the decoder tail drain (AACDEC_FLUSH).
// SDK-independent except for FB2K_THROW_IO_DATA, so the test harness can
// exercise the exact same code.
class DecoderSession {
public:
    void setStream(const Mp4Track &track, const StreamInfo &info) {
        m_track = &track;
        m_info = &info;
    }

    bool canSeek() const { return m_track != nullptr && !m_track->samples.empty(); }

    // (Re)start playback at the beginning of the stream.
    void reset() {
        m_decoder.close();
        m_cursor = 0;
        m_discard = m_info->skipSamples;
        m_remaining = m_info->totalSamples;
        m_outputPos = 0;
        m_flushLeft = 0;
        m_flushedOnce = false;
        m_delayPending = true;
        m_eof = false;
    }

    // Restart playback at p_seconds (output time).
    void seek(double p_seconds) {
        SeekPlan plan = computeSeekPlan(*m_track, *m_info, p_seconds);
        m_decoder.close();
        m_flushLeft = 0;
        m_flushedOnce = false;
        m_delayPending = true;
        m_eof = false;
        m_outputPos = plan.targetOut;
        if (plan.atEnd) {
            m_cursor = m_track->samples.size();
            m_discard = 0;
            m_remaining = 0;
            m_delayPending = false;
            m_eof = true;
            return;
        }
        openDecoder();
        m_cursor = plan.startIndex;
        m_discard = plan.discard;
        m_remaining = plan.remaining;
    }

    // Produces the next PCM chunk. fetch(index, buffer) must load the access
    // unit for media sample `index` into `buffer` (may throw on I/O errors).
    // out.data stays valid until the next call.
    template <class Fetch>
    bool next(Fetch &&fetch, PcmView &out) {
        out = PcmView();
        for (;;) {
            if (m_remaining == 0 || m_eof) return false;
            if (!m_decoder.isOpen()) {
                openDecoder();
                m_delayPending = true;
                m_flushLeft = 0;
            }

            PcmView v;
            std::string derr;
            bool got = false;
            bool flushing = false;
            const size_t count = m_track->samples.size();
            if (m_cursor < count) {
                size_t idx = m_cursor++;
                const Mp4Sample &s = m_track->samples[idx];
                if (s.size == 0) continue;
                if (!fetch(idx, m_au)) continue;
                if (!m_decoder.decodeAu(m_au.data(), m_au.size(), v, derr))
                    FB2K_THROW_IO_DATA(derr.empty() ? "decode error" : derr.c_str());
                got = v.frames > 0;
            } else if (m_flushLeft > 0 || (m_decoder.kind() != TRACK_AAC && !m_flushedOnce)) {
                // All access units consumed: drain the decoder's delayed tail.
                flushing = true;
                if (!m_decoder.flush(v, derr))
                    FB2K_THROW_IO_DATA(derr.empty() ? "decode flush error" : derr.c_str());
                if (m_decoder.kind() != TRACK_AAC) m_flushedOnce = true;
                got = v.frames > 0;
                if (!got) {
                    m_flushLeft = 0;
                    m_eof = true;
                    return false;
                }
            } else {
                m_eof = true;
                return false;
            }
            if (!got) continue;

            // The decoder's own output delay (CStreamInfo::outputDelay) shifts
            // decoded PCM relative to the container timeline. It is only known
            // after the first decoded frame, so add it once per decoder session.
            if (m_delayPending) {
                uint32_t od = m_decoder.outputDelay();
                if (od > 0) {
                    m_discard += (uint64_t)od;
                    m_flushLeft = (uint64_t)od;
                    m_delayPending = false;
                } else if (m_decoder.kind() != TRACK_AAC) {
                    m_delayPending = false;
                }
            }

            size_t fSize = v.frames;
            size_t nch = v.channels;
            if (flushing && m_decoder.kind() == TRACK_AAC) {
                size_t valid = std::min<size_t>(fSize, (size_t)m_flushLeft);
                m_flushLeft -= (uint64_t)valid;
                fSize = valid;  // AACDEC_FLUSH delivers only the delayed tail
            }

            size_t offset = 0;
            if (m_discard > 0) {
                size_t drop = (size_t)std::min<uint64_t>(m_discard, (uint64_t)fSize);
                m_discard -= (uint64_t)drop;
                offset = drop;
            }
            if (offset >= fSize) continue;

            size_t emit = fSize - offset;
            if (m_remaining != UINT64_MAX) {
                if (m_remaining == 0) return false;
                if ((uint64_t)emit > m_remaining) emit = (size_t)m_remaining;
                m_remaining -= (uint64_t)emit;
            }

            out.data = v.data + offset * nch;
            out.frames = emit;
            out.rate = v.rate;
            out.channels = v.channels;
            m_outputPos += (uint64_t)emit;
            return true;
        }
    }

    uint64_t outputPos() const { return m_outputPos; }

private:
    void openDecoder() {
        std::string err;
        if (!m_decoder.open(*m_track, *m_info, err)) FB2K_THROW_IO_DATA(err.c_str());
    }

    const Mp4Track *m_track = nullptr;
    const StreamInfo *m_info = nullptr;
    GenericDecoder m_decoder;
    std::vector<uint8_t> m_au;
    size_t m_cursor = 0;
    uint64_t m_discard = 0;
    uint64_t m_remaining = 0;
    uint64_t m_outputPos = 0;
    uint64_t m_flushLeft = 0;
    bool m_flushedOnce = false;
    bool m_delayPending = false;
    bool m_eof = false;
};

// ---------------------------------------------------------------------------
// Fragmented MP4 / CMAF live stream core (init + moof/mdat fragments)
struct LiveSample {
    const uint8_t *data = nullptr;
    size_t size = 0;
    uint32_t duration = 0;
    uint32_t flags = 0;
    uint64_t dts = 0;
};

struct LiveFragment {
    std::vector<LiveSample> samples;
    bool haveTfdt = false;
    uint64_t baseDecodeTime = 0;
};

// ---------------------------------------------------------------------------
// Minimal WebM/Matroska demux for Icecast HLS/DASH remuxer output
// (A_OPUS / A_VORBIS tracks, Cluster + SimpleBlock frames).
bool ebmlReadId(const uint8_t *&p, const uint8_t *end, uint32_t &id) {
    if (p >= end) return false;
    uint8_t b = *p;
    int len = 1;
    uint8_t mask = 0x80;
    while (len <= 4 && !(b & mask)) { mask >>= 1; len++; }
    if (len > 4 || p + len > end) return false;
    id = 0;
    for (int i = 0; i < len; i++) id = (id << 8) | *p++;
    return true;
}

bool ebmlReadSize(const uint8_t *&p, const uint8_t *end, uint64_t &size, bool &unknown) {
    if (p >= end) return false;
    uint8_t b = *p;
    int len = 1;
    uint8_t mask = 0x80;
    while (len <= 8 && !(b & mask)) { mask >>= 1; len++; }
    if (len > 8 || p + len > end) return false;
    size = (uint64_t)(b & (uint8_t)(mask - 1));
    p++;
    for (int i = 1; i < len; i++) size = (size << 8) | *p++;
    uint64_t maxv = (len >= 8) ? 0x00FFFFFFFFFFFFFFULL : ((1ULL << (7 * len)) - 1);
    unknown = (size == maxv);
    return true;
}

uint64_t ebmlUint(const uint8_t *p, size_t n) {
    uint64_t v = 0;
    for (size_t i = 0; i < n && i < 8; i++) v = (v << 8) | p[i];
    return v;
}

double ebmlFloat(const uint8_t *p, size_t n) {
    if (n == 4) {
        uint32_t u = (uint32_t)ebmlUint(p, 4);
        float f = 0;
        std::memcpy(&f, &u, 4);
        return (double)f;
    }
    if (n == 8) {
        uint64_t u = ebmlUint(p, 8);
        double d = 0;
        std::memcpy(&d, &u, 8);
        return d;
    }
    return 0;
}

void parseWebmAudioElement(const uint8_t *p, const uint8_t *end, double &sampleRate, uint64_t &channels,
                           uint64_t &bitDepth) {
    while (p < end) {
        uint32_t id = 0;
        uint64_t sz = 0;
        bool unk = false;
        if (!ebmlReadId(p, end, id) || !ebmlReadSize(p, end, sz, unk)) break;
        const uint8_t *body = p;
        const uint8_t *bodyEnd = unk ? end : (sz <= (uint64_t)(end - body) ? body + (size_t)sz : end);
        if (id == 0xB5) sampleRate = ebmlFloat(body, (size_t)(bodyEnd - body));
        else if (id == 0x78B5) { double r = ebmlFloat(body, (size_t)(bodyEnd - body)); if (r > 0) sampleRate = r; }
        else if (id == 0x9F) channels = ebmlUint(body, (size_t)(bodyEnd - body));
        else if (id == 0x6264) bitDepth = ebmlUint(body, (size_t)(bodyEnd - body));
        p = bodyEnd;
    }
}

void parseWebmTrackEntry(const uint8_t *p, const uint8_t *end, Mp4File &out) {
    uint64_t trackType = 0, trackNumber = 0, channels = 0, bitDepth = 0;
    double sampleRate = 0;
    std::string codec;
    std::vector<uint8_t> priv;
    while (p < end) {
        uint32_t id = 0;
        uint64_t sz = 0;
        bool unk = false;
        if (!ebmlReadId(p, end, id) || !ebmlReadSize(p, end, sz, unk)) break;
        const uint8_t *body = p;
        const uint8_t *bodyEnd = unk ? end : (sz <= (uint64_t)(end - body) ? body + (size_t)sz : end);
        if (id == 0xD7) trackNumber = ebmlUint(body, (size_t)(bodyEnd - body));
        else if (id == 0x83) trackType = ebmlUint(body, (size_t)(bodyEnd - body));
        else if (id == 0x86) codec.assign((const char *)body, (size_t)(bodyEnd - body));
        else if (id == 0x63A2) priv.assign(body, bodyEnd);
        else if (id == 0xE1) parseWebmAudioElement(body, bodyEnd, sampleRate, channels, bitDepth);
        p = bodyEnd;
    }
    while (!codec.empty() && codec.back() == '\0') codec.pop_back();
    if (trackType != 2 || out.track.isAudio) return;
    Mp4Track &t = out.track;
    if (codec == "A_OPUS") {
        if (priv.size() < 19 || std::memcmp(priv.data(), "OpusHead", 8) != 0) return;
        t.sampleEntry = boxOpus;
        t.opusHead = priv;
        t.channelCountField = priv[9] > 0 ? priv[9] : (uint32_t)channels;
        t.sampleRateField = 48000;
        t.mediaTimescale = 48000;
    } else if (codec == "A_VORBIS") {
        int rate = 0, ch = 0;
        if (!parseVorbisPrivateInfo(priv, rate, ch)) {
            return;
        }
        t.sampleEntry = boxVrbs;
        t.vorbisPrivate = priv;
        t.channelCountField = (uint32_t)ch;
        t.sampleRateField = (uint32_t)rate;
        t.mediaTimescale = (uint32_t)rate;
    } else {
        return;
    }
    t.webm = true;
    t.webmTrackNumber = (uint32_t)trackNumber;
    t.trackId = 1;
    t.isAudio = true;
    out.haveAudio = true;
    out.haveMoov = true;
}

void parseWebmTracks(const uint8_t *p, const uint8_t *end, Mp4File &out) {
    while (p < end) {
        uint32_t id = 0;
        uint64_t sz = 0;
        bool unk = false;
        if (!ebmlReadId(p, end, id) || !ebmlReadSize(p, end, sz, unk)) break;
        const uint8_t *body = p;
        const uint8_t *bodyEnd = unk ? end : (sz <= (uint64_t)(end - body) ? body + (size_t)sz : end);
        if (id == 0xAE) parseWebmTrackEntry(body, bodyEnd, out);
        p = bodyEnd;
    }
}

bool parseWebmInit(const uint8_t *data, size_t size, Mp4File &out) {
    out = Mp4File();
    const uint8_t *p = data;
    const uint8_t *end = data + size;
    while (p < end) {
        uint32_t id = 0;
        uint64_t sz = 0;
        bool unk = false;
        if (!ebmlReadId(p, end, id) || !ebmlReadSize(p, end, sz, unk)) break;
        const uint8_t *body = p;
        const uint8_t *bodyEnd = unk ? end : (sz <= (uint64_t)(end - body) ? body + (size_t)sz : end);
        if (id == 0x18538067) {
            const uint8_t *q = body;
            while (q < bodyEnd) {
                uint32_t cid = 0;
                uint64_t csz = 0;
                bool cunk = false;
                if (!ebmlReadId(q, bodyEnd, cid) || !ebmlReadSize(q, bodyEnd, csz, cunk)) break;
                const uint8_t *cs = q;
                const uint8_t *ce = cunk ? bodyEnd : (csz <= (uint64_t)(bodyEnd - cs) ? cs + (size_t)csz : bodyEnd);
                if (cid == 0x1654AE6B) parseWebmTracks(cs, ce, out);
                else if (cid == 0x1F43B675) break;  // clusters start here (init ended)
                q = ce;
            }
        }
        p = bodyEnd;
    }
    return out.haveAudio && trackHasSupportedCodec(out.track);
}

// Parses WebM clusters/SimpleBlocks from one chunk (or a combined webm buffer).
// Frame payloads are copied into `pending`.
bool parseWebmChunks(const uint8_t *data, size_t size, const Mp4File &init,
                     std::deque<std::vector<uint8_t>> &pending, std::string &error) {
    const uint8_t *p = data;
    const uint8_t *end = data + size;
    bool sawCluster = false;
    std::vector<const uint8_t *> stackEnd;
    (void)stackEnd;
    // iterative descent into Segment; clusters are handled where found
    while (p < end) {
        uint32_t id = 0;
        uint64_t sz = 0;
        bool unk = false;
        if (!ebmlReadId(p, end, id) || !ebmlReadSize(p, end, sz, unk)) {
            error = "WebM: truncated element header";
            return false;
        }
        const uint8_t *body = p;
        if (id == 0x1F43B675) {
            sawCluster = true;
            const uint8_t *limit = end;
            if (!unk) {
                if (sz > (uint64_t)(end - body)) { error = "WebM: truncated cluster"; return false; }
                limit = body + (size_t)sz;
            }
            const uint8_t *q = body;
            int64_t baseTc = 0;
            while (q < limit) {
                const uint8_t *save = q;
                uint32_t cid = 0;
                uint64_t csz = 0;
                bool cunk = false;
                if (!ebmlReadId(q, limit, cid) || !ebmlReadSize(q, limit, csz, cunk)) { q = limit; break; }
                if (cid == 0x1F43B675) { q = save; break; }  // next cluster (unknown-size cluster)
                const uint8_t *cs = q;
                if (!cunk && csz > (uint64_t)(limit - cs)) { error = "WebM: truncated cluster child"; return false; }
                const uint8_t *ce = cunk ? limit : cs + (size_t)csz;
                if (cid == 0xE7) {
                    baseTc = (int64_t)ebmlUint(cs, (size_t)(ce - cs));
                } else if (cid == 0xA3) {
                    // SimpleBlock: track number (VINT), int16 timecode, flags, frame bytes
                    const uint8_t *b = cs;
                    if (b >= ce) { q = ce; continue; }
                    uint8_t first = *b;
                    int tlen = 1;
                    uint8_t mask = 0x80;
                    while (tlen <= 8 && !(first & mask)) { mask >>= 1; tlen++; }
                    if (tlen > 4 || b + tlen + 3 > ce) { error = "WebM: invalid SimpleBlock"; return false; }
                    uint64_t track = first & (uint8_t)(mask - 1);
                    for (int i = 1; i < tlen; i++) track = (track << 8) | b[i];
                    b += tlen;
                    b += 2;  // relative timecode
                    uint8_t flags = *b++;
                    (void)flags;
                    size_t frameLen = (size_t)(ce - b);
                    if (frameLen > 0 && (init.track.webmTrackNumber == 0 || track == init.track.webmTrackNumber)) {
                        pending.emplace_back(b, ce);
                    }
                }
                q = ce;
            }
            p = q;
            continue;
        }
        if (id == 0x18538067) {
            // Segment wrapper (combined init+clusters): descend
            const uint8_t *limit = unk ? end : (sz <= (uint64_t)(end - body) ? body + (size_t)sz : end);
            // parse children inline: skip Info/Tracks, handle Cluster recursively via helper
            const uint8_t *q = body;
            while (q < limit) {
                uint32_t cid = 0;
                uint64_t csz = 0;
                bool cunk = false;
                if (!ebmlReadId(q, limit, cid) || !ebmlReadSize(q, limit, csz, cunk)) break;
                const uint8_t *cs = q;
                const uint8_t *ce = cunk ? limit : (csz <= (uint64_t)(limit - cs) ? cs + (size_t)csz : limit);
                if (cid == 0x1F43B675) {
                    // parse this cluster from its element start
                    size_t clen = (size_t)(ce == limit && cunk ? limit - cs : ce - cs);
                    // find the next cluster boundary inside an unknown-size cluster by calling helper on cs
                    std::string e2;
                    std::deque<std::vector<uint8_t>> tmp;
                    const uint8_t *saveQ = q;
                    // determine end: scan for next cluster at same level if unknown size
                    // simplest: if size known use ce; else helper stops at next cluster id
                    const uint8_t *scan = cs;
                    (void)saveQ; (void)clen;
                    // inline call parseWebmChunks on this single cluster region:
                    // for known size: [cs, ce); for unknown: [cs, limit)
                    std::string err2;
                    // temporary recursion on cluster: parseWebmChunks expects full element; pass at cs
                    if (!parseWebmChunks(cs, (size_t)((cunk ? limit : ce) - cs), init, pending, err2)) {
                        error = err2;
                        return false;
                    }
                    sawCluster = true;
                    // advance q past consumed cluster; if unknown, find next cluster id after body
                    if (!cunk) { q = ce; }
                    else {
                        // parseWebmChunks consumed until next cluster id; rescan to locate it
                        const uint8_t *r = cs;
                        uint32_t rid = 0; uint64_t rsz = 0; bool runk = false;
                        ebmlReadId(r, limit, rid); ebmlReadSize(r, limit, rsz, runk);
                        // Walk cluster children to find next cluster start (same logic as above)
                        const uint8_t *qq = r;
                        while (qq < limit) {
                            const uint8_t *sv = qq;
                            uint32_t aid = 0; uint64_t asz = 0; bool aunk = false;
                            if (!ebmlReadId(qq, limit, aid) || !ebmlReadSize(qq, limit, asz, aunk)) { qq = limit; break; }
                            if (aid == 0x1F43B675) { qq = sv; break; }
                            qq = aunk ? limit : qq + (size_t)asz;
                        }
                        q = qq;
                    }
                    continue;
                }
                q = ce;
            }
            p = limit;
            continue;
        }
        if (unk) { error = "WebM: unexpected unknown-size element"; return false; }
        if (sz > (uint64_t)(end - body)) { error = "WebM: truncated element"; return false; }
        p = body + (size_t)sz;
    }
    if (!sawCluster) {
        error = "WebM: no Cluster found";
        return false;
    }
    return true;
}

// Parses a fragmented MP4 initialization segment (ftyp + moov with mvex/trex).
bool parseInitBytes(const uint8_t *data, size_t size, Mp4File &out) {
    if (data != nullptr && size >= 4 && data[0] == 0x1A && data[1] == 0x45 && data[2] == 0xDF && data[3] == 0xA3)
        return parseWebmInit(data, size, out);
    out = Mp4File();
    if (data == nullptr || size < 8) return false;
    ByteReader r(data, size);
    Box b;
    bool haveMoov = false;
    while (nextBox(r, b)) {
        if (b.type == mk4('m','o','o','v')) {
            parseMoov(data + b.payload, b.payloadSize, out);
            haveMoov = true;
        }
    }
    if (!haveMoov || !out.haveAudio) return false;
    if (out.track.encrypted || !trackHasSupportedCodec(out.track)) return false;
    TrackCodecKind kind = trackCodecKind(out.track);
    if (kind == TRACK_AAC) {
        AscInfo ai;
        return parseAsc(out.track.asc, ai);
    }
    return true;
}

bool parseMoofAt(const uint8_t *seg, size_t segSize, size_t moofOff, size_t moofSize, const Mp4File &init,
                 LiveFragment &out, std::string &error) {
    if (moofSize < 8 || moofOff + moofSize > segSize) {
        error = "fMP4: invalid moof box";
        return false;
    }
    ByteReader mr(seg, moofOff + moofSize, moofOff + 8);
    Box tb;
    const uint32_t wantTrack = init.track.trackId;
    while (nextBox(mr, tb)) {
        if (tb.type != boxTraf) continue;
        ByteReader tr = mr.range(tb.payload, tb.payloadSize);

        // First pass: tfhd defaults and base data offset.
        bool haveTfhd = false;
        uint32_t trackId = 0;
        uint32_t tfFlags = 0;
        uint32_t defDuration = 0, defSize = 0, defFlags = 0;
        bool haveDefDuration = false, haveDefSize = false, haveDefFlags = false;
        uint64_t explicitBase = 0;
        bool haveExplicitBase = false;
        const uint8_t *trafBegin = tr.base() + tr.pos();
        size_t trafLen = tr.remaining();
        {
            ByteReader scan(trafBegin, trafLen);
            Box b;
            while (nextBox(scan, b)) {
                if (b.type != boxTfhd) continue;
                ByteReader f = scan.range(b.payload, b.payloadSize);
                if (!f.need(8)) break;
                f.skip(4);
                tfFlags = ((uint32_t)scan.base()[b.payload + 1] << 16) |
                          ((uint32_t)scan.base()[b.payload + 2] << 8) |
                          (uint32_t)scan.base()[b.payload + 3];
                trackId = f.u32();
                if (tfFlags & 0x000001) {
                    explicitBase = f.u64();
                    haveExplicitBase = true;
                }
                if (tfFlags & 0x000002) f.skip(4);  // sample_description_index
                if (tfFlags & 0x000008) { defDuration = f.u32(); haveDefDuration = true; }
                if (tfFlags & 0x000010) { defSize = f.u32(); haveDefSize = true; }
                if (tfFlags & 0x000020) { defFlags = f.u32(); haveDefFlags = true; }
                haveTfhd = true;
                break;
            }
        }
        if (!haveTfhd) continue;

        // Inherit missing defaults from mvex/trex of the initialization segment.
        if (init.haveTrex && (trackId == 0 || init.trexTrackId == trackId)) {
            if (!haveDefDuration) { defDuration = init.trexDuration; haveDefDuration = true; }
            if (!haveDefSize) { defSize = init.trexSize; haveDefSize = true; }
            if (!haveDefFlags) { defFlags = init.trexFlags; haveDefFlags = true; }
        }
        const bool isAudioTrack = (wantTrack == 0 || trackId == 0 || trackId == wantTrack);
        uint64_t base = haveExplicitBase ? explicitBase : (uint64_t)moofOff;
        if (haveExplicitBase && explicitBase > segSize) {
            error = "fMP4: base_data_offset outside segment";
            return false;
        }
        uint64_t dataPos = (uint64_t)moofOff + moofSize;  // fallback when trun has no data_offset
        uint64_t dts = out.baseDecodeTime;
        bool firstTraf = true;

        // Second pass: tfdt and truns (in file order).
        ByteReader trs(trafBegin, trafLen);
        Box b;
        while (nextBox(trs, b)) {
            if (b.type == boxTfdt) {
                ByteReader f = trs.range(b.payload, b.payloadSize);
                if (!f.need(8)) continue;
                uint8_t ver = f.u8();
                f.skip(3);
                uint64_t t = 0;
                if (ver == 1) {
                    if (!f.need(8)) continue;
                    t = f.u64();
                } else {
                    t = f.u32();
                }
                if (firstTraf) {
                    out.baseDecodeTime = t;
                    out.haveTfdt = true;
                    dts = t;
                }
                continue;
            }
            if (b.type != boxTrun) continue;
            firstTraf = false;
            ByteReader f = trs.range(b.payload, b.payloadSize);
            if (!f.need(8)) {
                error = "fMP4: truncated trun";
                return false;
            }
            uint8_t ver = f.u8();
            uint32_t flags = ((uint32_t)f.u8() << 16) | ((uint32_t)f.u8() << 8) | (uint32_t)f.u8();
            uint32_t count = f.u32();
            if (count > 1000000u) {
                error = "fMP4: trun sample count too large";
                return false;
            }
            if (flags & 0x000001) {
                if (!f.need(4)) { error = "fMP4: truncated trun data_offset"; return false; }
                int32_t dataOffset = (int32_t)f.u32();
                int64_t p = (int64_t)base + (int64_t)dataOffset;
                if (p < 0) { error = "fMP4: negative trun data offset"; return false; }
                dataPos = (uint64_t)p;
            }
            uint32_t firstFlags = defFlags;
            bool haveFirstFlags = false;
            if (flags & 0x000004) {
                if (!f.need(4)) { error = "fMP4: truncated trun first_sample_flags"; return false; }
                firstFlags = f.u32();
                haveFirstFlags = true;
            }
            for (uint32_t i = 0; i < count; i++) {
                uint32_t dur = defDuration;
                uint32_t ssize = defSize;
                uint32_t sflags = (i == 0 && haveFirstFlags) ? firstFlags : defFlags;
                if (flags & 0x000100) {
                    if (!f.need(4)) { error = "fMP4: truncated trun duration"; return false; }
                    dur = f.u32();
                }
                if (flags & 0x000200) {
                    if (!f.need(4)) { error = "fMP4: truncated trun size"; return false; }
                    ssize = f.u32();
                }
                if (flags & 0x000400) {
                    if (!f.need(4)) { error = "fMP4: truncated trun flags"; return false; }
                    sflags = f.u32();
                }
                if (flags & 0x000800) {
                    // composition time offset (version 1 signed, same width)
                    if (!f.need(ver == 1 ? 4 : 4)) { error = "fMP4: truncated trun cts"; return false; }
                    f.skip(4);
                }
                if (ssize > 0) {
                    if (dataPos + ssize > segSize) {
                        error = "fMP4: sample data outside segment";
                        return false;
                    }
                    if (isAudioTrack) {
                        LiveSample s;
                        s.data = seg + dataPos;
                        s.size = ssize;
                        s.duration = dur;
                        s.flags = sflags;
                        s.dts = dts;
                        out.samples.push_back(s);
                    }
                    dataPos += ssize;
                }
                if (dur <= (uint32_t)0x7fffffff) dts += dur;
            }
        }
    }
    return true;
}

// Parses all moof/mdat pairs in one CMAF segment buffer (or a fragment after
// the init segment). Sample data pointers reference `data`.
bool parseLiveFragment(const uint8_t *data, size_t size, const Mp4File &init, LiveFragment &out, std::string &error) {
    out.samples.clear();
    out.haveTfdt = false;
    out.baseDecodeTime = 0;
    if (data == nullptr || size < 8) return false;
    ByteReader r(data, size);
    Box b;
    bool sawMoof = false;
    while (nextBox(r, b)) {
        if (b.type != boxMoof) continue;
        sawMoof = true;
        size_t moofOff = b.start;
        size_t moofSize = b.end - b.start;
        if (!parseMoofAt(data, size, moofOff, moofSize, init, out, error)) return false;
    }
    if (!sawMoof) {
        error = "fMP4: no moof box found";
        return false;
    }
    return true;
}

// Sequential decoder for live fragmented MP4 streams (no seeking/gapless
// trimming; decodes every audio sample in presentation order).
class LiveDecoder {
public:
    bool setInit(const std::vector<uint8_t> &initBytes, std::string &error) {
        Mp4File parsed;
        if (!parseInitBytes(initBytes.data(), initBytes.size(), parsed)) {
            error = "fMP4: invalid initialization segment";
            return false;
        }
        StreamInfo info;
        if (!computeStreamInfo(parsed, 0, info)) {
            error = "fMP4: unsupported audio track";
            return false;
        }
        m_decoder.close();
        m_pending.clear();
        m_error.clear();
        m_init = std::move(parsed);
        m_info = info;
        m_haveInit = true;
        return true;
    }

    void resetForStart() {
        m_decoder.close();
        m_pending.clear();
        m_error.clear();
    }

    bool setRawMp3(int rate, int channels, std::string &error) {
        Mp4File parsed = makeRawMp3Init(rate, channels);
        StreamInfo info;
        if (!computeStreamInfo(parsed, 0, info)) {
            error = "MP3: invalid stream parameters";
            return false;
        }
        m_decoder.close();
        m_pending.clear();
        m_error.clear();
        m_init = std::move(parsed);
        m_info = info;
        m_haveInit = true;
        return true;
    }

    bool isRawMp3() const { return m_haveInit && m_init.track.rawMp3; }

    bool feedRawMp3Segment(const uint8_t *data, size_t size, std::string &error) {
        if (data == nullptr || size < 4) {
            error = "MP3: empty segment";
            return false;
        }
        size_t pos = 0;
        size_t frames = 0;
        while (pos + 4 <= size) {
            Mp3FrameInfo fi;
            if (!mp3ParseHeader(data + pos, size - pos, fi)) {
                pos++;
                continue;
            }
            if (pos + fi.frameSize > size) break;
            m_pending.emplace_back(data + pos, data + pos + fi.frameSize);
            pos += fi.frameSize;
            frames++;
        }
        if (frames == 0) {
            error = "MP3: no valid frames in segment";
            return false;
        }
        return true;
    }

    bool haveInit() const { return m_haveInit; }
    const StreamInfo &streamInfo() const { return m_info; }
    uint32_t mediaTimescale() const { return m_init.track.mediaTimescale; }
    int outRate() const { return m_info.outRate; }
    int outChannels() const { return m_info.outChannels; }
    uint32_t bitrate() const { return m_init.track.avgBitrate; }
    bool hasPending() const { return !m_pending.empty(); }

    bool feedSegment(const uint8_t *data, size_t size, std::string &error) {
        if (!m_haveInit) {
            error = "fMP4: no initialization segment";
            return false;
        }
        if (m_init.track.webm) {
            if (!parseWebmChunks(data, size, m_init, m_pending, error)) {
                return false;
            }
            return true;
        }
        if (m_init.track.rawMp3) return feedRawMp3Segment(data, size, error);
        LiveFragment frag;
        if (!parseLiveFragment(data, size, m_init, frag, error)) {
            return false;
        }
        for (const LiveSample &s : frag.samples) {
            if (s.size == 0 || s.data == nullptr) continue;
            m_pending.emplace_back(s.data, s.data + s.size);
        }
        return true;
    }

    bool decodeNext(PcmView &out, std::string &error) {
        out = PcmView();
        while (!m_pending.empty()) {
            std::vector<uint8_t> au = std::move(m_pending.front());
            m_pending.pop_front();
            if (!m_decoder.isOpen()) {
                if (!m_decoder.open(m_init.track, m_info, error)) {
                    return false;
                }
            }
            PcmView v;
            if (!m_decoder.decodeAu(au.data(), au.size(), v, error)) {
                return false;
            }
            if (v.frames == 0) continue;
            out = v;
            return true;
        }
        return false;
    }

private:
    Mp4File m_init;
    StreamInfo m_info;
    GenericDecoder m_decoder;
    std::deque<std::vector<uint8_t>> m_pending;
    bool m_haveInit = false;
    std::string m_error;
};

// ---------------------------------------------------------------------------
// xHE-AAC encoder core (libfdk-xhe-aac-0.dll beside this component)
struct FdkXheApi {
    decltype(&IIS_xHEAACEnc_Config_Open) configOpen = nullptr;
    decltype(&IIS_xHEAACEnc_Config_AddParamValueInt) configAddInt = nullptr;
    decltype(&IIS_xHEAACEnc_Config_AddParamValueFloat) configAddFloat = nullptr;
    decltype(&IIS_xHEAACEnc_Config_AddParamValuePointer) configAddPtr = nullptr;
    decltype(&IIS_xHEAACEnc_Config_Delete) configDelete = nullptr;
    decltype(&IIS_xHEAACEnc_Config_Finalize) configFinalize = nullptr;
    decltype(&IIS_xHEAACEnc_Loudness_Open) loudnessOpen = nullptr;
    decltype(&IIS_xHEAACEnc_Loudness_Measure) loudnessMeasure = nullptr;
    decltype(&IIS_xHEAACEnc_Loudness_Export) loudnessExport = nullptr;
    decltype(&IIS_xHEAACEnc_Loudness_Delete) loudnessDelete = nullptr;
    decltype(&IIS_xHEAACEnc_Open) encoderOpen = nullptr;
    decltype(&IIS_xHEAACEnc_Delete) encoderDelete = nullptr;
    decltype(&IIS_xHEAACEnc_EncodeFrame) encodeFrame = nullptr;
    decltype(&IIS_xHEAACEnc_GetParam) getParam = nullptr;
    decltype(&IIS_xHEAACEnc_GetEncoderState) getEncoderState = nullptr;
    decltype(&IIS_xHEAACEnc_GetAscInfo) getAscInfo = nullptr;

    bool loaded = false;
    std::string error;
};

FdkXheApi g_xheApi;

bool loadFdkXheApi() {
    if (g_xheApi.loaded) return true;
    if (!g_xheApi.error.empty()) return false;

    std::wstring dir;
    if (!getModuleDirectory(dir)) {
        g_xheApi.error = "cannot determine component directory";
        return false;
    }
    std::wstring dllPath = dir + L"\\libfdk-xhe-aac-0.dll";
    HMODULE h = LoadLibraryW(dllPath.c_str());
    if (h == nullptr) {
        g_xheApi.error = "cannot load libfdk-xhe-aac-0.dll from the component directory";
        return false;
    }

    g_xheApi.configOpen = reinterpret_cast<decltype(g_xheApi.configOpen)>(GetProcAddress(h, "IIS_xHEAACEnc_Config_Open"));
    g_xheApi.configAddInt = reinterpret_cast<decltype(g_xheApi.configAddInt)>(GetProcAddress(h, "IIS_xHEAACEnc_Config_AddParamValueInt"));
    g_xheApi.configAddFloat = reinterpret_cast<decltype(g_xheApi.configAddFloat)>(GetProcAddress(h, "IIS_xHEAACEnc_Config_AddParamValueFloat"));
    g_xheApi.configAddPtr = reinterpret_cast<decltype(g_xheApi.configAddPtr)>(GetProcAddress(h, "IIS_xHEAACEnc_Config_AddParamValuePointer"));
    g_xheApi.configDelete = reinterpret_cast<decltype(g_xheApi.configDelete)>(GetProcAddress(h, "IIS_xHEAACEnc_Config_Delete"));
    g_xheApi.configFinalize = reinterpret_cast<decltype(g_xheApi.configFinalize)>(GetProcAddress(h, "IIS_xHEAACEnc_Config_Finalize"));
    g_xheApi.loudnessOpen = reinterpret_cast<decltype(g_xheApi.loudnessOpen)>(GetProcAddress(h, "IIS_xHEAACEnc_Loudness_Open"));
    g_xheApi.loudnessMeasure = reinterpret_cast<decltype(g_xheApi.loudnessMeasure)>(GetProcAddress(h, "IIS_xHEAACEnc_Loudness_Measure"));
    g_xheApi.loudnessExport = reinterpret_cast<decltype(g_xheApi.loudnessExport)>(GetProcAddress(h, "IIS_xHEAACEnc_Loudness_Export"));
    g_xheApi.loudnessDelete = reinterpret_cast<decltype(g_xheApi.loudnessDelete)>(GetProcAddress(h, "IIS_xHEAACEnc_Loudness_Delete"));
    g_xheApi.encoderOpen = reinterpret_cast<decltype(g_xheApi.encoderOpen)>(GetProcAddress(h, "IIS_xHEAACEnc_Open"));
    g_xheApi.encoderDelete = reinterpret_cast<decltype(g_xheApi.encoderDelete)>(GetProcAddress(h, "IIS_xHEAACEnc_Delete"));
    g_xheApi.encodeFrame = reinterpret_cast<decltype(g_xheApi.encodeFrame)>(GetProcAddress(h, "IIS_xHEAACEnc_EncodeFrame"));
    g_xheApi.getParam = reinterpret_cast<decltype(g_xheApi.getParam)>(GetProcAddress(h, "IIS_xHEAACEnc_GetParam"));
    g_xheApi.getEncoderState = reinterpret_cast<decltype(g_xheApi.getEncoderState)>(GetProcAddress(h, "IIS_xHEAACEnc_GetEncoderState"));
    g_xheApi.getAscInfo = reinterpret_cast<decltype(g_xheApi.getAscInfo)>(GetProcAddress(h, "IIS_xHEAACEnc_GetAscInfo"));

    if (!g_xheApi.configOpen || !g_xheApi.configAddInt || !g_xheApi.configAddFloat ||
        !g_xheApi.configAddPtr || !g_xheApi.configDelete || !g_xheApi.configFinalize ||
        !g_xheApi.loudnessOpen || !g_xheApi.loudnessMeasure || !g_xheApi.loudnessExport ||
        !g_xheApi.loudnessDelete || !g_xheApi.encoderOpen || !g_xheApi.encoderDelete ||
        !g_xheApi.encodeFrame || !g_xheApi.getParam || !g_xheApi.getEncoderState || !g_xheApi.getAscInfo) {
        g_xheApi.error = "libfdk-xhe-aac-0.dll: missing encoder exports";
        return false;
    }
    g_xheApi.loaded = true;
    return true;
}

std::string xheCodeText(const char *what, int code) {
    return std::string("xHE encoder: ") + what + " failed (code " + std::to_string(code) + ")";
}

// Input sample rates accepted by the FDK USAC encoder (tested with 3.0.0).
bool xheInputRateSupported(uint32_t rate) {
    switch (rate) {
        case 8000: case 11025: case 16000: case 22050: case 24000:
        case 32000: case 44100: case 48000: case 96000:
            return true;
        default:
            return false;
    }
}

// First loudness measurement pass. The exported loudness envelope is passed
// to the encoder configuration (LOUDNESS_DATA) so no live leveler is needed.
class XheLoudness {
public:
    ~XheLoudness() { close(); }
    XheLoudness() = default;
    XheLoudness(const XheLoudness &) = delete;
    XheLoudness &operator=(const XheLoudness &) = delete;

    void close() {
        if (m_h && g_xheApi.loudnessDelete) g_xheApi.loudnessDelete(m_h);
        m_h = nullptr;
        m_frames = 0;
    }

    bool open(uint32_t rate, uint32_t channels, std::string &err) {
        if (!loadFdkXheApi()) {
            err = g_xheApi.error;
            return false;
        }
        close();
        IIS_XHEAACENC_LOUDNESS_SETUP ls;
        std::memset(&ls, 0, sizeof(ls));
        ls.sampleRate = rate;
        ls.channelConfig = channels == 1 ? IIS_XHEAACENC_CHANNELCONFIG_MONO : IIS_XHEAACENC_CHANNELCONFIG_STEREO;
        ls.audioInputLengthSamples = 0;
        ls.audioInputLengthAvailable = 0;
        IIS_XHEAACENC_RETURN_CODE r = g_xheApi.loudnessOpen(&m_h, ls);
        if (r != IIS_XHEAACENC_NO_ERROR) {
            m_h = nullptr;
            err = xheCodeText("loudness init", (int)r);
            return false;
        }
        m_rate = rate;
        m_channels = channels;
        m_frames = 0;
        return true;
    }

    // sampleCount = number of interleaved float samples (frames * channels).
    bool measure(const float *interleaved, size_t sampleCount, std::string &err) {
        if (!m_h) return true;
        if (sampleCount == 0) return true;
        const size_t maxChunk = (size_t)m_channels * std::max<size_t>(1, (size_t)m_rate / 10);  // 100 ms
        size_t done = 0;
        while (done < sampleCount) {
            size_t take = std::min<size_t>(sampleCount - done, maxChunk);
            IIS_XHEAACENC_RETURN_CODE r = g_xheApi.loudnessMeasure(m_h, interleaved + done, (int)take);
            if (r != IIS_XHEAACENC_NO_ERROR) {
                err = xheCodeText("loudness measurement", (int)r);
                return false;
            }
            done += take;
        }
        m_frames += sampleCount / (size_t)m_channels;
        return true;
    }

    bool exportData(const unsigned char *&data, unsigned int &bytes, std::string &err) {
        data = nullptr;
        bytes = 0;
        if (!m_h) {
            err = "xHE encoder: loudness measurement not initialized";
            return false;
        }
        IIS_XHEAACENC_RETURN_CODE r = g_xheApi.loudnessExport(m_h, &data, &bytes);
        if (r == IIS_XHEAACENC_ERROR_LOUDNESS_PROCESS_SAMPLES_TOO_FEW) {
            // Integrated loudness needs roughly 0.4 s of measured audio. For
            // shorter tracks pad the measurement pass with silence so a valid
            // loudness data chunk can still be exported; the audio itself is
            // not padded and the actual sample count is kept everywhere else.
            const uint64_t targetFrames = (uint64_t)m_rate * 2;
            const size_t chunkFrames = std::max<size_t>(1, (size_t)m_rate / 10);
            std::vector<float> zeros(chunkFrames * (size_t)m_channels, 0.0f);
            while (m_frames < targetFrames) {
                size_t take = (size_t)std::min<uint64_t>(targetFrames - m_frames, chunkFrames);
                IIS_XHEAACENC_RETURN_CODE pr =
                    g_xheApi.loudnessMeasure(m_h, zeros.data(), (int)(take * (size_t)m_channels));
                if (pr != IIS_XHEAACENC_NO_ERROR) {
                    err = xheCodeText("loudness pad", (int)pr);
                    return false;
                }
                m_frames += take;
            }
            r = g_xheApi.loudnessExport(m_h, &data, &bytes);
        }
        if (r != IIS_XHEAACENC_NO_ERROR || data == nullptr || bytes == 0) {
            err = xheCodeText("loudness export", (int)r);
            return false;
        }
        return true;
    }

    IIS_XHEAACENC_LOUDNESS_INSTANCE_HANDLE handle() const { return m_h; }

private:
    IIS_XHEAACENC_LOUDNESS_INSTANCE_HANDLE m_h = nullptr;
    uint32_t m_rate = 0;
    uint32_t m_channels = 2;
    uint64_t m_frames = 0;
};

struct EncAu {
    std::vector<uint8_t> data;
    uint32_t duration = 0;  // nominal frame duration in output samples
    uint32_t valid = 0;     // valid samples signaled by the encoder (auSamplesValid)
    bool sync = false;
};

struct XheEncoded {
    std::vector<uint8_t> asc;
    std::vector<EncAu> aus;
    uint32_t frameSamples = 0;
    uint32_t outRate = 0;      // decoder output rate = container timescale
    uint32_t inputRate = 0;
    uint32_t channels = 0;
    uint32_t bitrate = 0;      // bps
    uint32_t priming = 0;      // edit list media_time in output samples (0 for USAC)
    uint64_t validSamples = 0; // sum of AU valid samples = gapless duration
};

struct XheConfigHolder {
    IIS_XHEAACENC_CONFIG_INSTANCE_HANDLE h = nullptr;
    ~XheConfigHolder() {
        if (h && g_xheApi.configDelete) g_xheApi.configDelete(h);
    }
};

struct XheEncHolder {
    IIS_XHEAACENC_INSTANCE_HANDLE h = nullptr;
    ~XheEncHolder() {
        if (h && g_xheApi.encoderDelete) g_xheApi.encoderDelete(h);
    }
};

// Second pass: configures the encoder with the measured loudness data and
// encodes interleaved float PCM (range [-1, 1]) to raw USAC access units.
bool xheEncodeBuffer(uint32_t inRate, uint32_t channels, uint32_t bitrate, const float *pcm, size_t frames,
                     IIS_XHEAACENC_LOUDNESS_INSTANCE_HANDLE hLoudness, XheEncoded &out, std::string &err) {
    out = XheEncoded();
    if (!loadFdkXheApi()) {
        err = g_xheApi.error;
        return false;
    }
    if (channels != 1 && channels != 2) {
        err = "xHE encoder: mono or stereo input only";
        return false;
    }
    if (!xheInputRateSupported(inRate)) {
        err = "xHE encoder: unsupported input sample rate " + std::to_string((unsigned long long)inRate);
        return false;
    }
    if (frames == 0 || pcm == nullptr) {
        err = "xHE encoder: no input samples";
        return false;
    }
    if (hLoudness == nullptr) {
        err = "xHE encoder: no loudness data";
        return false;
    }

    XheConfigHolder cfg;
    IIS_XHEAACENC_CHANNELCONFIG cc = channels == 1 ? IIS_XHEAACENC_CHANNELCONFIG_MONO : IIS_XHEAACENC_CHANNELCONFIG_STEREO;
    IIS_XHEAACENC_RETURN_CODE r = g_xheApi.configOpen(&cfg.h, (int)inRate, cc);
    if (r != IIS_XHEAACENC_NO_ERROR) {
        err = xheCodeText("config open", (int)r);
        return false;
    }
    r = g_xheApi.configAddInt(cfg.h, IIS_XHEAACENC_PARAMETER_BITRATEMODE, IIS_XHEAACENC_BITRATEMODE_CBR);
    if (r != IIS_XHEAACENC_NO_ERROR) { err = xheCodeText("BITRATEMODE", (int)r); return false; }
    r = g_xheApi.configAddInt(cfg.h, IIS_XHEAACENC_PARAMETER_BITRATE, (int)bitrate);
    if (r != IIS_XHEAACENC_NO_ERROR) { err = xheCodeText("BITRATE", (int)r); return false; }
    r = g_xheApi.configAddInt(cfg.h, IIS_XHEAACENC_PARAMETER_AOT, IIS_XHEAACENC_AOT_USAC);
    if (r != IIS_XHEAACENC_NO_ERROR) { err = xheCodeText("AOT", (int)r); return false; }
    r = g_xheApi.configAddInt(cfg.h, IIS_XHEAACENC_PARAMETER_TRANSPORTFORMAT, IIS_XHEAACENC_TRANSPORTFORMAT_RAW);
    if (r != IIS_XHEAACENC_NO_ERROR) { err = xheCodeText("TRANSPORTFORMAT", (int)r); return false; }
    r = g_xheApi.configAddInt(cfg.h, IIS_XHEAACENC_PARAMETER_STREAMID, 0);
    if (r != IIS_XHEAACENC_NO_ERROR) { err = xheCodeText("STREAMID", (int)r); return false; }
    r = g_xheApi.configAddInt(cfg.h, IIS_XHEAACENC_PARAMETER_RAP_OCCURRENCE, IIS_XHEAACENC_RAP_OCCURRENCE_CONSTANT_INTERVAL);
    if (r != IIS_XHEAACENC_NO_ERROR) { err = xheCodeText("RAP_OCCURRENCE", (int)r); return false; }
    r = g_xheApi.configAddInt(cfg.h, IIS_XHEAACENC_PARAMETER_RAP_INTERVAL_MS, 1000);
    if (r != IIS_XHEAACENC_NO_ERROR) { err = xheCodeText("RAP_INTERVAL_MS", (int)r); return false; }
    r = g_xheApi.configAddPtr(cfg.h, IIS_XHEAACENC_PARAMETER_LOUDNESS_DATA, hLoudness);
    if (r != IIS_XHEAACENC_NO_ERROR) { err = xheCodeText("LOUDNESS_DATA", (int)r); return false; }
    r = g_xheApi.configFinalize(cfg.h);
    if (r >= IIS_XHEAACENC_ERROR_FIRST) { err = xheCodeText("config finalize", (int)r); return false; }

    XheEncHolder enc;
    r = g_xheApi.encoderOpen(&enc.h, cfg.h);
    g_xheApi.configDelete(cfg.h);
    cfg.h = nullptr;
    if (r != IIS_XHEAACENC_NO_ERROR) { err = xheCodeText("open", (int)r); return false; }

    int frameSamplesParam = 0;
    r = g_xheApi.getParam(enc.h, IIS_XHEAACENC_PARAMETER_FRAMESAMPLES, IIS_XHEAACENC_PARAM_INT, &frameSamplesParam, sizeof(frameSamplesParam));
    if (r != IIS_XHEAACENC_NO_ERROR || frameSamplesParam <= 0) { err = xheCodeText("GetParam FRAMESAMPLES", (int)r); return false; }
    int outRateParam = 0;
    r = g_xheApi.getParam(enc.h, IIS_XHEAACENC_PARAMETER_OUTSAMPLERATE, IIS_XHEAACENC_PARAM_INT, &outRateParam, sizeof(outRateParam));
    if (r != IIS_XHEAACENC_NO_ERROR || outRateParam <= 0) { err = xheCodeText("GetParam OUTSAMPLERATE", (int)r); return false; }

    IIS_XHEAACENC_ASCINFO ascInfo;
    std::memset(&ascInfo, 0, sizeof(ascInfo));
    r = g_xheApi.getAscInfo(enc.h, &ascInfo);
    if (r != IIS_XHEAACENC_NO_ERROR) { err = xheCodeText("GetAscInfo", (int)r); return false; }
    size_t ascBytes = ((size_t)ascInfo.ascSizeBits + 7) / 8;
    if (ascBytes == 0 || ascBytes > IIS_XHEAACENC_MAX_ASC_SIZE) {
        err = "xHE encoder: invalid ASC size";
        return false;
    }
    out.asc.assign(ascInfo.ascBuffer, ascInfo.ascBuffer + ascBytes);
    AscInfo parsedAsc;
    out.frameSamples = parseAsc(out.asc, parsedAsc) ? parsedAsc.frameLength : 0;
    if (out.frameSamples == 0) out.frameSamples = (uint32_t)frameSamplesParam;
    out.outRate = (uint32_t)outRateParam;
    out.inputRate = inRate;
    out.channels = channels;
    out.bitrate = bitrate;
    out.priming = 0;

    std::vector<uint8_t> outBuf(65536);
    auto pushAu = [&](const IIS_XHEAACENC_AUINFO &auinfo, int outBytes) -> bool {
        if (outBytes <= 0) return false;
        if (auinfo.auSize > 0 && (unsigned)auinfo.auSize < (unsigned)outBytes) outBytes = (int)auinfo.auSize;
        if (outBytes <= 0) return false;
        EncAu a;
        a.data.assign(outBuf.begin(), outBuf.begin() + outBytes);
        a.duration = out.frameSamples;
        a.valid = auinfo.auSamplesValid;
        a.sync = auinfo.isSyncFrame != IIS_XHEAACENC_SYNCFRAME_NO;
        out.aus.push_back(std::move(a));
        return true;
    };

    // SAMPLES_NEXT and the EncodeFrame nSamples argument count interleaved
    // samples (frames * channels), not frames. After the last input sample,
    // zero-input calls drive the encoder until it reports READY_TO_CLOSE.
    const size_t totalInterleaved = frames * (size_t)channels;
    size_t pos = 0;
    bool finished = false;
    for (uint64_t guard = 0; guard < 10000000ull && !finished; guard++) {
        int samplesNext = 0;
        r = g_xheApi.getParam(enc.h, IIS_XHEAACENC_PARAMETER_SAMPLES_NEXT, IIS_XHEAACENC_PARAM_INT, &samplesNext, sizeof(samplesNext));
        if (r != IIS_XHEAACENC_NO_ERROR) { err = xheCodeText("GetParam SAMPLES_NEXT", (int)r); return false; }

        size_t remain = totalInterleaved - pos;
        int numSamples = 0;
        const float *in = nullptr;
        if (remain > 0) {
            size_t want = samplesNext > 0 ? (size_t)samplesNext : (size_t)channels;
            size_t take = std::min<size_t>(remain, want);
            take -= take % (size_t)channels;  // whole frames only
            if (take > 0) {
                in = pcm + pos;
                pos += take;
                numSamples = (int)take;
            }
        }
        int outBytes = 0;
        IIS_XHEAACENC_AUINFO auinfo;
        std::memset(&auinfo, 0, sizeof(auinfo));
        r = g_xheApi.encodeFrame(enc.h, in, numSamples, outBuf.data(), &outBytes, (unsigned)outBuf.size(), &auinfo);
        if (r != IIS_XHEAACENC_NO_ERROR) { err = xheCodeText("EncodeFrame", (int)r); return false; }
        pushAu(auinfo, outBytes);

        IIS_XHEAACENC_ENCODER_STATE st = IIS_XHEAACENC_ENCODER_STATE_STARTUP;
        r = g_xheApi.getEncoderState(enc.h, &st);
        if (r != IIS_XHEAACENC_NO_ERROR) { err = xheCodeText("GetEncoderState", (int)r); return false; }
        if (numSamples == 0 && st == IIS_XHEAACENC_ENCODER_STATE_READY_TO_CLOSE) finished = true;
    }
    if (!finished) {
        err = "xHE encoder: encoding loop did not terminate";
        return false;
    }
    if (out.aus.empty()) {
        err = "xHE encoder: no access units produced";
        return false;
    }
    for (const EncAu &a : out.aus) out.validSamples += a.valid;
    if (out.validSamples == 0) {
        err = "xHE encoder: no valid samples produced";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// M4A muxer for encoder output (ftyp + moov + mdat, one chunk)
typedef std::vector<uint8_t> MuxBytes;

void mw8(MuxBytes &b, uint8_t v) { b.push_back(v); }
void mw16(MuxBytes &b, uint16_t v) { b.push_back((uint8_t)(v >> 8)); b.push_back((uint8_t)v); }
void mw24(MuxBytes &b, uint32_t v) { b.push_back((uint8_t)(v >> 16)); b.push_back((uint8_t)(v >> 8)); b.push_back((uint8_t)v); }
void mw32(MuxBytes &b, uint32_t v) { b.push_back((uint8_t)(v >> 24)); b.push_back((uint8_t)(v >> 16)); b.push_back((uint8_t)(v >> 8)); b.push_back((uint8_t)v); }
void mw64(MuxBytes &b, uint64_t v) { mw32(b, (uint32_t)(v >> 32)); mw32(b, (uint32_t)v); }
void mwZeros(MuxBytes &b, size_t n) { b.insert(b.end(), n, 0); }
void mwRaw(MuxBytes &b, const void *p, size_t n) { const uint8_t *q = (const uint8_t *)p; b.insert(b.end(), q, q + n); }
void mwBytes(MuxBytes &b, const MuxBytes &v) { b.insert(b.end(), v.begin(), v.end()); }
void mwStr(MuxBytes &b, const char *s) { mwRaw(b, s, std::strlen(s)); }

MuxBytes mwBox(uint32_t type, const MuxBytes &payload) {
    MuxBytes r;
    mw32(r, (uint32_t)(8 + payload.size()));
    mw32(r, type);
    mwBytes(r, payload);
    return r;
}

MuxBytes mwFullBox(uint32_t type, uint8_t version, uint32_t flags, const MuxBytes &payload) {
    MuxBytes p;
    mw32(p, ((uint32_t)version << 24) | (flags & 0xFFFFFF));
    mwBytes(p, payload);
    return mwBox(type, p);
}

MuxBytes mwDescriptor(uint8_t tag, const MuxBytes &payload) {
    uint32_t len = (uint32_t)payload.size();
    uint8_t tmp[5];
    int n = 0;
    do {
        tmp[n++] = (uint8_t)(len & 0x7F);
        len >>= 7;
    } while (len != 0);
    MuxBytes r;
    mw8(r, tag);
    for (int i = n - 1; i >= 0; i--) mw8(r, (uint8_t)(tmp[i] | (i > 0 ? 0x80 : 0)));
    mwBytes(r, payload);
    return r;
}

struct M4aMuxInput {
    uint32_t rate = 0;       // container timescale (= decoder output rate)
    uint32_t channels = 0;
    uint32_t bitrate = 0;    // bps (avg bitrate fields in esds)
    uint32_t priming = 0;    // edit list media_time in samples
    const std::vector<uint8_t> *asc = nullptr;
    const std::vector<EncAu> *aus = nullptr;
};

MuxBytes mwBuildEsds(const M4aMuxInput &m) {
    MuxBytes dsi = mwDescriptor(0x05, *m.asc);
    MuxBytes dcd;
    mw8(dcd, 0x40);   // objectTypeIndication: MPEG-4 audio
    mw8(dcd, 0x15);   // streamType: audio
    mw24(dcd, 0);     // bufferSizeDB
    mw32(dcd, m.bitrate);
    mw32(dcd, m.bitrate);
    mwBytes(dcd, dsi);
    MuxBytes slcfg;
    mw8(slcfg, 0x02);  // predefined: null SL packet
    MuxBytes es;
    mw16(es, 0);
    mw8(es, 0);
    mwBytes(es, mwDescriptor(0x04, dcd));
    mwBytes(es, mwDescriptor(0x06, slcfg));
    return mwFullBox(boxEsds, 0, 0, mwDescriptor(0x03, es));
}

MuxBytes mwBuildMoov(const M4aMuxInput &m, uint32_t chunkOffset) {
    const std::vector<EncAu> &aus = *m.aus;
    uint64_t mediaDuration = 0, editDuration = 0;
    for (const EncAu &a : aus) {
        mediaDuration += a.duration;
        editDuration += a.valid;
    }
    if (editDuration == 0) editDuration = mediaDuration - std::min<uint64_t>(m.priming, mediaDuration);
    const uint32_t editDur32 = (uint32_t)std::min<uint64_t>(editDuration, 0xFFFFFFFFull);

    MuxBytes mp4a;
    mwZeros(mp4a, 6);
    mw16(mp4a, 1);  // data reference index
    mw16(mp4a, 0);  // version
    mw16(mp4a, 0);  // revision
    mw32(mp4a, 0);  // vendor
    mw16(mp4a, (uint16_t)m.channels);
    mw16(mp4a, 16);
    mw16(mp4a, 0);
    mw16(mp4a, 0);
    mw32(mp4a, m.rate << 16);
    mwBytes(mp4a, mwBuildEsds(m));

    MuxBytes stsd;
    mw32(stsd, 1);
    mwBytes(stsd, mwBox(boxMp4a, mp4a));

    // stts: run-length encoded sample durations
    MuxBytes sttsEntries;
    uint32_t runs = 0;
    for (size_t i = 0; i < aus.size();) {
        size_t j = i;
        while (j < aus.size() && aus[j].duration == aus[i].duration) j++;
        mw32(sttsEntries, (uint32_t)(j - i));
        mw32(sttsEntries, aus[i].duration);
        runs++;
        i = j;
    }
    MuxBytes stts;
    mw32(stts, runs);
    mwBytes(stts, sttsEntries);

    // stsc: one chunk holding every sample
    MuxBytes stsc;
    mw32(stsc, 1);
    mw32(stsc, 1);
    mw32(stsc, (uint32_t)aus.size());
    mw32(stsc, 1);

    MuxBytes stsz;
    mw32(stsz, 0);
    mw32(stsz, (uint32_t)aus.size());
    for (const EncAu &a : aus) mw32(stsz, (uint32_t)a.data.size());

    MuxBytes stco;
    mw32(stco, 1);
    mw32(stco, chunkOffset);

    uint32_t syncCount = 0;
    for (const EncAu &a : aus) {
        if (a.sync) syncCount++;
    }
    MuxBytes stss;
    mw32(stss, syncCount);
    for (size_t i = 0; i < aus.size(); i++) {
        if (aus[i].sync) mw32(stss, (uint32_t)(i + 1));
    }

    MuxBytes stbl;
    mwBytes(stbl, mwFullBox(boxStsd, 0, 0, stsd));
    mwBytes(stbl, mwFullBox(boxStts, 0, 0, stts));
    mwBytes(stbl, mwFullBox(boxStsc, 0, 0, stsc));
    mwBytes(stbl, mwFullBox(boxStsz, 0, 0, stsz));
    mwBytes(stbl, mwFullBox(boxStco, 0, 0, stco));
    if (syncCount > 0 && syncCount != aus.size()) mwBytes(stbl, mwFullBox(boxStss, 0, 0, stss));

    MuxBytes smhd;
    mw16(smhd, 0);
    mw16(smhd, 0);

    MuxBytes dref;
    mw32(dref, 1);
    mwBytes(dref, mwFullBox(mk4('u', 'r', 'l', ' '), 0, 1, MuxBytes()));
    MuxBytes dinf = mwBox(mk4('d', 'i', 'n', 'f'), mwFullBox(mk4('d', 'r', 'e', 'f'), 0, 0, dref));

    MuxBytes minf;
    mwBytes(minf, mwFullBox(mk4('s', 'm', 'h', 'd'), 0, 0, smhd));
    mwBytes(minf, dinf);
    mwBytes(minf, mwBox(boxStbl, stbl));

    MuxBytes mdhd;
    mw32(mdhd, 0);
    mw32(mdhd, 0);
    mw32(mdhd, m.rate);
    mw32(mdhd, (uint32_t)std::min<uint64_t>(mediaDuration, 0xFFFFFFFFull));
    mw16(mdhd, 0x55C4);  // und
    mw16(mdhd, 0);

    MuxBytes hdlrName;
    mwStr(hdlrName, "SoundHandler");
    mw8(hdlrName, 0);
    MuxBytes hdlr;
    mw32(hdlr, 0);
    mw32(hdlr, boxSoun);
    mwZeros(hdlr, 12);
    mwBytes(hdlr, hdlrName);

    MuxBytes mdia;
    mwBytes(mdia, mwFullBox(boxMdhd, 0, 0, mdhd));
    mwBytes(mdia, mwFullBox(boxHdlr, 0, 0, hdlr));
    mwBytes(mdia, mwBox(boxMinf, minf));

    MuxBytes elst;
    mw32(elst, 1);
    mw32(elst, editDur32);
    mw32(elst, m.priming);
    mw16(elst, 1);
    mw16(elst, 0);
    MuxBytes edts = mwBox(boxEdts, mwFullBox(boxElst, 0, 0, elst));

    MuxBytes tkhd;
    mw32(tkhd, 0);
    mw32(tkhd, 0);
    mw32(tkhd, 1);  // track_ID
    mw32(tkhd, 0);
    mw32(tkhd, editDur32);
    mwZeros(tkhd, 8);
    mw16(tkhd, 0);
    mw16(tkhd, 0);
    mw16(tkhd, 0x0100);  // volume 1.0
    mw16(tkhd, 0);
    static const uint32_t unity[9] = {0x00010000, 0, 0, 0, 0x00010000, 0, 0, 0, 0x40000000};
    for (uint32_t v : unity) mw32(tkhd, v);
    mw32(tkhd, 0);
    mw32(tkhd, 0);

    MuxBytes trak;
    mwBytes(trak, mwFullBox(boxTkhd, 0, 7, tkhd));
    mwBytes(trak, edts);
    mwBytes(trak, mwBox(boxMdia, mdia));

    MuxBytes mvhd;
    mw32(mvhd, 0);
    mw32(mvhd, 0);
    mw32(mvhd, m.rate);
    mw32(mvhd, editDur32);
    mw32(mvhd, 0x00010000);
    mw16(mvhd, 0x0100);
    mwZeros(mvhd, 10);
    for (uint32_t v : unity) mw32(mvhd, v);
    mwZeros(mvhd, 24);
    mw32(mvhd, 2);

    MuxBytes moov;
    mwBytes(moov, mwFullBox(boxMvhd, 0, 0, mvhd));
    mwBytes(moov, mwBox(boxTrak, trak));
    return mwBox(mk4('m', 'o', 'o', 'v'), moov);
}

MuxBytes buildM4aFile(const M4aMuxInput &m) {
    if (m.rate == 0 || (m.channels != 1 && m.channels != 2) || !m.asc || m.asc->empty() || !m.aus || m.aus->empty())
        return MuxBytes();

    MuxBytes ftyp;
    mwStr(ftyp, "M4A ");
    mw32(ftyp, 0);
    mwStr(ftyp, "M4A ");
    mwStr(ftyp, "mp42");
    mwStr(ftyp, "isom");
    MuxBytes ftypBox = mwBox(mk4('f', 't', 'y', 'p'), ftyp);

    MuxBytes mdat;
    for (const EncAu &a : *m.aus) mwBytes(mdat, a.data);
    MuxBytes mdatBox = mwBox(mk4('m', 'd', 'a', 't'), mdat);

    MuxBytes moov0 = mwBuildMoov(m, 0);
    uint64_t chunkOffset = (uint64_t)ftypBox.size() + (uint64_t)moov0.size() + 8;
    if (chunkOffset > 0xFFFFFFFFull) return MuxBytes();
    MuxBytes moov = mwBuildMoov(m, (uint32_t)chunkOffset);

    MuxBytes file;
    file.reserve(ftypBox.size() + moov.size() + mdatBox.size());
    mwBytes(file, ftypBox);
    mwBytes(file, moov);
    mwBytes(file, mdatBox);
    return file;
}

} // namespace

#ifndef FOOBAR_FDK_XHE_TEST
// ---------------------------------------------------------------------------
// Input component: streaming support (native fMP4, HLS, DASH, M3U/M3U8/XSPF)
namespace {

std::string lowerAscii(std::string s) {
    for (char &c : s) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return s;
}

std::string trimStr(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') a++;
    while (b > a && (unsigned char)s[b - 1] <= ' ') b--;
    return s.substr(a, b - a);
}

bool startsWithStr(const std::string &s, const char *prefix) {
    size_t n = std::strlen(prefix);
    return s.size() >= n && std::memcmp(s.data(), prefix, n) == 0;
}

bool isHttpUrl(const std::string &s) {
    std::string l = lowerAscii(s.substr(0, std::min<size_t>(s.size(), 8)));
    return startsWithStr(l, "http://") || startsWithStr(l, "https://");
}

std::string stripQueryFragment(const std::string &url) {
    size_t p = url.find_first_of("?#");
    return p == std::string::npos ? url : url.substr(0, p);
}

std::string pathExtensionLower(const std::string &url) {
    std::string p = stripQueryFragment(url);
    size_t slash = p.find_last_of("/\\");
    size_t dot = p.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return "";
    return lowerAscii(p.substr(dot + 1));
}

std::string urlSchemeAuthority(const std::string &url) {
    size_t p = url.find("://");
    if (p == std::string::npos) return "";
    size_t e = url.find('/', p + 3);
    if (e == std::string::npos) return url;
    return url.substr(0, e);
}

std::string urlDirectory(const std::string &url) {
    std::string p = stripQueryFragment(url);
    size_t q = p.find_last_of('/');
    if (q == std::string::npos) return "";
    return p.substr(0, q + 1);
}

std::string resolveUrl(const std::string &base, const std::string &refIn) {
    std::string ref = trimStr(refIn);
    if (ref.empty()) return "";
    std::string l = lowerAscii(ref.substr(0, std::min<size_t>(ref.size(), 8)));
    if (startsWithStr(l, "http://") || startsWithStr(l, "https://") || startsWithStr(l, "file://"))
        return ref;

    if (isHttpUrl(base)) {
        std::string auth = urlSchemeAuthority(base);
        if (!ref.empty() && ref[0] == '/') return auth + ref;
        std::string dir = urlDirectory(base);
        if (dir.empty()) {
            // base has no path slash after authority
            size_t p = base.find("://");
            size_t e = base.find('/', p + 3);
            dir = (e == std::string::npos ? base + "/" : base.substr(0, e + 1));
        }
        return dir + ref;
    }

    // Local path (or file:// URL): resolve relative to directory.
    std::string b = base;
    if (startsWithStr(lowerAscii(b), "file://")) {
        // fall through: let filesystem resolve; only handle simple relative refs
        std::string dir = urlDirectory(b);
        return dir + ref;
    }
    if (!ref.empty() && (ref[0] == '/' || ref[0] == '\\')) return ref;
    size_t q = b.find_last_of("/\\");
    std::string dir = q == std::string::npos ? "" : b.substr(0, q + 1);
    std::string r = ref;
    for (char &c : r) {
        if (c == '/') c = '\\';
    }
    return dir + r;
}

std::string xmlUnescape(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] != '&') {
            out.push_back(s[i]);
            continue;
        }
        size_t semi = s.find(';', i + 1);
        if (semi == std::string::npos || semi - i > 10) {
            out.push_back(s[i]);
            continue;
        }
        std::string ent = s.substr(i + 1, semi - i - 1);
        if (ent == "amp") out.push_back('&');
        else if (ent == "lt") out.push_back('<');
        else if (ent == "gt") out.push_back('>');
        else if (ent == "quot") out.push_back('"');
        else if (ent == "apos") out.push_back('\'');
        else out.append(s, i, semi - i + 1);
        i = semi;
    }
    return out;
}

std::string xmlGetAttr(const std::string &tag, const char *name) {
    std::string key(name);
    size_t pos = 0;
    while ((pos = tag.find(key, pos)) != std::string::npos) {
        bool leftOk = (pos == 0) || (tag[pos - 1] == ' ' || tag[pos - 1] == '\t' || tag[pos - 1] == '\n' ||
                                     tag[pos - 1] == '\r' || tag[pos - 1] == '<');
        size_t p = pos + key.size();
        while (p < tag.size() && (tag[p] == ' ' || tag[p] == '\t' || tag[p] == '\n' || tag[p] == '\r')) p++;
        if (!leftOk || p >= tag.size() || tag[p] != '=') {
            pos += key.size();
            continue;
        }
        p++;
        while (p < tag.size() && (tag[p] == ' ' || tag[p] == '\t')) p++;
        if (p >= tag.size() || (tag[p] != '"' && tag[p] != '\'')) return "";
        char q = tag[p++];
        size_t e = tag.find(q, p);
        if (e == std::string::npos) return "";
        return xmlUnescape(tag.substr(p, e - p));
    }
    return "";
}

// ---------------------------------------------------------------------------
// SDK resource access (HTTP via foobar http_client, local via filesystem)
bool readAllFileObj(const file::ptr &f, abort_callback &abort, std::vector<uint8_t> &out, size_t maxSize) {
    out.clear();
    uint8_t buf[16384];
    for (;;) {
        if (abort.is_aborting()) return false;
        size_t got = 0;
        try {
            got = f->read(buf, sizeof(buf), abort);
        } catch (...) {
            return false;
        }
        if (got == 0) break;
        if (out.size() + got > maxSize) return false;
        out.insert(out.end(), buf, buf + got);
    }
    return true;
}

bool openResource(const std::string &url, abort_callback &abort, file::ptr &out) {
    out.reset();
    try {
        if (isHttpUrl(url)) {
            http_client::ptr client = http_client::get();
            if (client.is_empty()) return false;
            http_request::ptr req = client->create_request("GET");
            req->add_header("Cache-Control", "no-cache");
            out = req->run(url.c_str(), abort);
        } else {
            std::string p = url;
            if (startsWithStr(lowerAscii(p.substr(0, std::min<size_t>(p.size(), 7))), "file://")) {
                // filesystem handles file:// URLs on Windows as well
            }
            filesystem::g_open_read(out, p.c_str(), abort);
        }
        return out.is_valid();
    } catch (...) {
        out.reset();
        return false;
    }
}

bool openResourceRetry(const std::string &url, abort_callback &abort, file::ptr &out, int attempts,
                       double delaySec) {
    for (int i = 0; i < attempts; i++) {
        if (abort.is_aborting()) return false;
        if (openResource(url, abort, out)) return true;
        if (abort.is_aborting()) return false;
        if (i + 1 < attempts) {
            if (!abort.sleep_ex(delaySec)) return false;
        }
    }
    return false;
}

bool fetchResource(const std::string &url, abort_callback &abort, std::vector<uint8_t> &out, size_t maxSize) {
    file::ptr f;
    if (!openResource(url, abort, f)) return false;
    return readAllFileObj(f, abort, out, maxSize);
}

bool fetchBytesRetry(const std::string &url, abort_callback &abort, std::vector<uint8_t> &out, int attempts,
                     double delaySec, std::string &error, size_t maxSize = 64 * 1024 * 1024) {
    for (int i = 0; i < attempts; i++) {
        if (abort.is_aborting()) {
            error = "aborted";
            return false;
        }
        if (fetchResource(url, abort, out, maxSize)) return true;
        if (abort.is_aborting()) {
            error = "aborted";
            return false;
        }
        if (i + 1 < attempts) {
            if (!abort.sleep_ex(delaySec)) {
                error = "aborted";
                return false;
            }
        }
    }
    error = "cannot fetch " + url;
    return false;
}

bool fetchTextRetry(const std::string &url, abort_callback &abort, std::string &out, int attempts,
                    double delaySec, std::string &error, size_t maxSize = 4 * 1024 * 1024) {
    std::vector<uint8_t> bytes;
    if (!fetchBytesRetry(url, abort, bytes, attempts, delaySec, error, maxSize)) return false;
    out.assign((const char *)bytes.data(), bytes.size());
    return true;
}

bool readExactFile(const file::ptr &f, abort_callback &abort, void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    size_t done = 0;
    while (done < n) {
        if (abort.is_aborting()) return false;
        size_t got = 0;
        try {
            got = f->read(p + done, n - done, abort);
        } catch (...) {
            return false;
        }
        if (got == 0) return false;
        done += got;
    }
    return true;
}

uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

uint64_t be64(const uint8_t *p) {
    return ((uint64_t)be32(p) << 32) | (uint64_t)be32(p + 4);
}

struct RawBox {
    uint32_t type = 0;
    std::vector<uint8_t> raw;  // complete box including header
};

// Reads one top-level box from a sequential stream. Returns false on EOF or error.
bool readRawBox(const file::ptr &f, abort_callback &abort, RawBox &out) {
    out.type = 0;
    out.raw.clear();
    uint8_t hdr[16];
    if (!readExactFile(f, abort, hdr, 8)) return false;
    uint64_t size = be32(hdr);
    uint32_t type = be32(hdr + 4);
    size_t hdrLen = 8;
    if (size == 1) {
        if (!readExactFile(f, abort, hdr + 8, 8)) return false;
        size = be64(hdr + 8);
        hdrLen = 16;
    } else if (size == 0) {
        return false;  // box extends to EOF; not valid for live streams
    }
    if (size < hdrLen || size > 64ull * 1024 * 1024) return false;
    size_t payloadSize = (size_t)(size - hdrLen);
    out.type = type;
    out.raw.resize(hdrLen + payloadSize);
    std::memcpy(out.raw.data(), hdr, hdrLen);
    if (payloadSize > 0 && !readExactFile(f, abort, out.raw.data() + hdrLen, payloadSize)) return false;
    return true;
}

bool readInitFromBoxes(const file::ptr &f, abort_callback &abort, std::vector<uint8_t> &initBytes,
                       std::string &error) {
    initBytes.clear();
    for (int n = 0; n < 32; n++) {
        RawBox b;
        if (!readRawBox(f, abort, b)) {
            error = abort.is_aborting() ? "aborted" : "fMP4: stream ended before moov";
            return false;
        }
        initBytes.insert(initBytes.end(), b.raw.begin(), b.raw.end());
        if (b.type == mk4('m','o','o','v')) {
            if (initBytes.size() > 64 * 1024 * 1024) {
                error = "fMP4: init segment too large";
                return false;
            }
            return true;
        }
        if (initBytes.size() > 64 * 1024 * 1024) {
            error = "fMP4: init segment too large";
            return false;
        }
    }
    error = "fMP4: no moov box in init segment";
    return false;
}

// ---------------------------------------------------------------------------
// HLS
struct HlsSegment {
    uint64_t seq = 0;
    std::string url;
    double duration = 0;
    bool discontinuity = false;
};

struct HlsPlaylist {
    bool master = false;
    std::string variantUrl;
    uint64_t variantBandwidth = 0;
    bool ended = false;
    int targetDuration = 2;
    uint64_t mediaSequence = 0;
    uint32_t discontinuitySequence = 0;
    bool hasDiscontinuitySeq = false;
    std::string mapUrl;
    std::vector<HlsSegment> segments;
};

bool isHlsText(const std::string &text) {
    return text.find("#EXT-X-") != std::string::npos;
}

bool parseHlsPlaylist(const std::string &text, const std::string &baseUrl, HlsPlaylist &out, std::string &error) {
    out = HlsPlaylist();
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = trimStr(text.substr(pos, nl - pos));
        if (!line.empty()) lines.push_back(line);
        if (nl == text.size()) break;
        pos = nl + 1;
    }
    if (lines.empty() || !startsWithStr(lines[0], "#EXTM3U")) {
        error = "HLS: missing #EXTM3U header";
        return false;
    }

    // Master playlist?
    bool master = false;
    for (size_t i = 0; i < lines.size(); i++) {
        if (startsWithStr(lines[i], "#EXT-X-STREAM-INF:")) {
            master = true;
            std::string uri;
            for (size_t j = i + 1; j < lines.size(); j++) {
                if (!startsWithStr(lines[j], "#")) {
                    uri = lines[j];
                    break;
                }
            }
            if (uri.empty()) continue;
            std::string attr = lines[i].substr(std::string("#EXT-X-STREAM-INF:").size());
            std::string bw = xmlGetAttr(" " + attr, "BANDWIDTH");
            if (!bw.empty()) out.variantBandwidth = std::strtoull(bw.c_str(), nullptr, 10);
            out.variantUrl = resolveUrl(baseUrl, uri);
            break;
        }
    }
    if (master) {
        out.master = true;
        if (out.variantUrl.empty()) {
            error = "HLS: master playlist has no variant URI";
            return false;
        }
        return true;
    }

    double pendingDuration = 0;
    bool pendingDisc = false;
    uint64_t segIndex = 0;
    for (const std::string &line : lines) {
        if (line.empty()) continue;
        if (!startsWithStr(line, "#")) {
            HlsSegment s;
            s.seq = out.mediaSequence + segIndex++;
            s.url = resolveUrl(baseUrl, line);
            s.duration = pendingDuration;
            s.discontinuity = pendingDisc;
            out.segments.push_back(s);
            pendingDuration = 0;
            pendingDisc = false;
        } else if (startsWithStr(line, "#EXT-X-TARGETDURATION:")) {
            out.targetDuration = (int)std::strtol(line.substr(std::strlen("#EXT-X-TARGETDURATION:")).c_str(), nullptr, 10);
            if (out.targetDuration <= 0) out.targetDuration = 2;
        } else if (startsWithStr(line, "#EXT-X-MEDIA-SEQUENCE:")) {
            out.mediaSequence = std::strtoull(line.substr(std::strlen("#EXT-X-MEDIA-SEQUENCE:")).c_str(), nullptr, 10);
        } else if (startsWithStr(line, "#EXT-X-DISCONTINUITY-SEQUENCE:")) {
            out.discontinuitySequence = (uint32_t)std::strtoul(line.substr(std::strlen("#EXT-X-DISCONTINUITY-SEQUENCE:")).c_str(), nullptr, 10);
            out.hasDiscontinuitySeq = true;
        } else if (startsWithStr(line, "#EXT-X-DISCONTINUITY")) {
            pendingDisc = true;
        } else if (startsWithStr(line, "#EXT-X-ENDLIST")) {
            out.ended = true;
        } else if (startsWithStr(line, "#EXT-X-MAP:")) {
            std::string attrs = line.substr(std::strlen("#EXT-X-MAP:"));
            std::string uri = xmlGetAttr(" " + attrs, "URI");
            if (!uri.empty()) out.mapUrl = resolveUrl(baseUrl, uri);
        } else if (startsWithStr(line, "#EXTINF:")) {
            std::string v = line.substr(std::strlen("#EXTINF:"));
            pendingDuration = std::strtod(v.c_str(), nullptr);
        }
    }
    return true;
}

std::string firstM3uUri(const std::string &text) {
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = trimStr(text.substr(pos, nl - pos));
        if (!line.empty() && line[0] != '#') return line;
        if (nl == text.size()) break;
        pos = nl + 1;
    }
    return "";
}

std::string xspfFirstLocation(const std::string &text) {
    size_t p = text.find("<location");
    if (p == std::string::npos) return "";
    size_t gt = text.find('>', p);
    if (gt == std::string::npos) return "";
    size_t lt = text.find("</location>", gt + 1);
    if (lt == std::string::npos) return "";
    return trimStr(xmlUnescape(text.substr(gt + 1, lt - gt - 1)));
}

// ---------------------------------------------------------------------------
// DASH (SegmentTemplate with SegmentTimeline, as generated by Icecast)
struct DashSegmentEntry {
    uint64_t number = 0;
    uint64_t time = 0;
    uint32_t duration = 0;
};

struct DashTemplate {
    bool have = false;
    std::string media;
    std::string initialization;
    uint64_t timescale = 1;
    uint64_t startNumber = 1;
    uint64_t duration = 0;
    std::string representationId;
    uint64_t bandwidth = 0;
    std::vector<DashSegmentEntry> timeline;
};

struct DashManifest {
    bool dynamic = true;
    DashTemplate tpl;
};

bool parseDashManifest(const std::string &text, const std::string &baseUrl, DashManifest &out, std::string &error) {
    (void)baseUrl;
    out = DashManifest();
    out.dynamic = !(text.find("type=\"static\"") != std::string::npos ||
                    text.find("type='static'") != std::string::npos);

    size_t search = 0;
    bool found = false;
    while ((search = text.find("<SegmentTemplate", search)) != std::string::npos) {
        size_t tagEnd = text.find('>', search);
        if (tagEnd == std::string::npos) break;
        std::string tag = text.substr(search, tagEnd - search + 1);
        std::string media = xmlGetAttr(tag, "media");
        std::string init = xmlGetAttr(tag, "initialization");
        if (media.empty()) {
            search = tagEnd + 1;
            continue;
        }
        out.tpl.have = true;
        out.tpl.media = media;
        out.tpl.initialization = init;
        std::string ts = xmlGetAttr(tag, "timescale");
        if (!ts.empty()) out.tpl.timescale = std::strtoull(ts.c_str(), nullptr, 10);
        if (out.tpl.timescale == 0) out.tpl.timescale = 1;
        std::string sn = xmlGetAttr(tag, "startNumber");
        if (!sn.empty()) out.tpl.startNumber = std::strtoull(sn.c_str(), nullptr, 10);
        std::string dur = xmlGetAttr(tag, "duration");
        if (!dur.empty()) out.tpl.duration = std::strtoull(dur.c_str(), nullptr, 10);

        // Representation attributes (nearest preceding <Representation ...>)
        size_t repPos = text.rfind("<Representation", search);
        if (repPos != std::string::npos) {
            size_t repEnd = text.find('>', repPos);
            if (repEnd != std::string::npos) {
                std::string repTag = text.substr(repPos, repEnd - repPos + 1);
                out.tpl.representationId = xmlGetAttr(repTag, "id");
                std::string bw = xmlGetAttr(repTag, "bandwidth");
                if (!bw.empty()) out.tpl.bandwidth = std::strtoull(bw.c_str(), nullptr, 10);
            }
        }

        // SegmentTimeline
        size_t close = text.find("</SegmentTemplate>", tagEnd + 1);
        if (close == std::string::npos) close = text.size();
        size_t tlPos = text.find("<SegmentTimeline", tagEnd + 1);
        if (tlPos != std::string::npos && tlPos < close) {
            uint64_t curNum = out.tpl.startNumber;
            uint64_t curTime = 0;
            size_t sp = tlPos;
            while ((sp = text.find("<S", sp)) != std::string::npos && sp < close) {
                if (sp + 2 >= text.size()) break;
                char c = text[sp + 2];
                if (!(c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '>' || c == '/')) {
                    sp += 2;
                    continue;
                }
                size_t sEnd = text.find('>', sp);
                if (sEnd == std::string::npos || sEnd > close) break;
                std::string sTag = text.substr(sp, sEnd - sp + 1);
                std::string st = xmlGetAttr(sTag, "t");
                std::string sd = xmlGetAttr(sTag, "d");
                std::string sr = xmlGetAttr(sTag, "r");
                if (!st.empty()) curTime = std::strtoull(st.c_str(), nullptr, 10);
                uint32_t d = sd.empty() ? (uint32_t)out.tpl.duration : (uint32_t)std::strtoul(sd.c_str(), nullptr, 10);
                long long rep = sr.empty() ? 0 : std::strtoll(sr.c_str(), nullptr, 10);
                if (rep < 0) rep = 0;
                if (rep > 2000) rep = 2000;
                for (long long k = 0; k <= rep; k++) {
                    DashSegmentEntry e;
                    e.number = curNum++;
                    e.time = curTime;
                    e.duration = d;
                    out.tpl.timeline.push_back(e);
                    curTime += d;
                    if (out.tpl.timeline.size() > 200000) break;
                }
                if (out.tpl.timeline.size() > 200000) break;
                sp = sEnd + 1;
            }
        }
        found = true;
        break;
    }
    if (!found || !out.tpl.have) {
        error = "DASH: no SegmentTemplate with initialization/media found";
        return false;
    }
    if (out.dynamic && out.tpl.timeline.empty()) {
        error = "DASH: dynamic manifest without SegmentTimeline is not supported";
        return false;
    }
    return true;
}

std::string expandDashTemplate(const std::string &tpl, uint64_t number, uint64_t time,
                               const std::string &repId, uint64_t bandwidth) {
    std::string out;
    size_t pos = 0;
    while (pos < tpl.size()) {
        size_t d = tpl.find('$', pos);
        if (d == std::string::npos) {
            out.append(tpl, pos, std::string::npos);
            break;
        }
        out.append(tpl, pos, d - pos);
        size_t e = tpl.find('$', d + 1);
        if (e == std::string::npos) {
            out.append(tpl, d, std::string::npos);
            break;
        }
        std::string token = tpl.substr(d + 1, e - d - 1);
        if (token.empty()) {
            out.push_back('$');
        } else {
            std::string name = token;
            int width = 0;
            size_t pct = token.find('%');
            if (pct != std::string::npos) {
                name = token.substr(0, pct);
                std::string fmt = token.substr(pct + 1);
                if (!fmt.empty() && fmt[0] == '0') fmt = fmt.substr(1);
                width = (int)std::strtol(fmt.c_str(), nullptr, 10);
            }
            std::string val;
            if (name == "Number") {
                val = std::to_string((unsigned long long)number);
            } else if (name == "Time") {
                val = std::to_string((unsigned long long)time);
            } else if (name == "Bandwidth") {
                val = std::to_string((unsigned long long)bandwidth);
            } else if (name == "RepresentationID") {
                val = repId;
            } else {
                out.push_back('$');
                out.append(token);
                out.push_back('$');
                pos = e + 1;
                continue;
            }
            if (width > 0 && (int)val.size() < width) {
                out.append((size_t)width - val.size(), '0');
            }
            out.append(val);
        }
        pos = e + 1;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Stream source controller (all streaming input modes)
class StreamPlayback {
public:
    enum Mode { MODE_NONE, MODE_PROGRESSIVE, MODE_HLS, MODE_DASH };

    bool openPath(const std::string &path, const file::ptr &initialFile, abort_callback &abort,
                  std::string &error) {
        m_mediaUrl.clear();
        m_mode = MODE_NONE;
        m_live.resetForStart();
        std::string ext = pathExtensionLower(path);
        std::string prefetched;
        const std::string *pre = nullptr;
        file::ptr initialStream;
        if (ext == "m3u8" || ext == "m3u" || ext == "xspf" || ext == "mpd") {
            if (initialFile.is_valid()) {
                std::vector<uint8_t> bytes;
                if (!readAllFileObj(initialFile, abort, bytes, 4 * 1024 * 1024)) {
                    error = "cannot read playlist/stream description";
                    return false;
                }
                prefetched.assign((const char *)bytes.data(), bytes.size());
                pre = &prefetched;
            }
        } else if (initialFile.is_valid()) {
            initialStream = initialFile;
        }
        bool oret = resolveTarget(path, pre, initialStream, 0, abort, error);
        return oret;
    }

    bool fillStreamInfo(StreamInfo &out) const {
        out = StreamInfo();
        if (!m_live.haveInit()) return false;
        out = m_live.streamInfo();
        out.duration = 0;
        out.totalSamples = UINT64_MAX;
        out.bitrateKbps = bitrateKbps();
        return out.outRate > 0 && out.outChannels > 0;
    }

    TrackCodecKind codecKind() const { return m_live.streamInfo().codec; }

    bool start(abort_callback &abort, std::string &error) {
        m_live.resetForStart();
        m_streamFile.reset();
        m_progHasPending = false;
        m_hlsCurValid = false;
        m_dashCurValid = false;
        switch (m_mode) {
            case MODE_PROGRESSIVE: return startProgressive(abort, error);
            case MODE_HLS: return startHls(abort, error);
            case MODE_DASH: return startDash(abort, error);
            default:
                error = "no stream mode";
                return false;
        }
    }

    // Fetches/reads the next segment or fragment and feeds LiveDecoder.
    // Returns false at end of stream, on abort or on error.
    bool nextSegment(abort_callback &abort, std::string &error) {
        error.clear();
        switch (m_mode) {
            case MODE_PROGRESSIVE: return nextProgressive(abort, error);
            case MODE_HLS: return nextHls(abort, error);
            case MODE_DASH: return nextDash(abort, error);
            default: return false;
        }
    }

    bool decodeNext(PcmView &out, std::string &error) {
        return m_live.decodeNext(out, error);
    }

    bool isLive() const { return m_mode != MODE_NONE; }

private:
    uint64_t bitrateKbps() const {
        if (m_dashBandwidth > 0) return (m_dashBandwidth + 500) / 1000;
        if (m_hlsBandwidth > 0) return (m_hlsBandwidth + 500) / 1000;
        uint32_t br = m_live.bitrate();
        if (br > 0) return ((uint64_t)br + 500) / 1000;
        return 0;
    }

    bool resolveTarget(const std::string &url, const std::string *prefetchedText, const file::ptr &initialStream,
                       int depth, abort_callback &abort, std::string &error) {
        if (depth > 8) {
            error = "playlist nesting too deep";
            return false;
        }
        if (abort.is_aborting()) {
            error = "aborted";
            return false;
        }
        std::string ext = pathExtensionLower(url);
        if (ext == "m3u8" || ext == "m3u" || ext == "xspf" || ext == "mpd") {
            std::string text;
            if (prefetchedText != nullptr) {
                text = *prefetchedText;
            } else if (!fetchTextRetry(url, abort, text, 4, 0.5, error)) {
                return false;
            }
            if (ext == "mpd") {
                return prepareDash(url, text, abort, error);
            }
            if (ext == "m3u8" && isHlsText(text)) {
                return prepareHls(url, text, abort, error);
            }
            if (ext == "xspf") {
                std::string loc = xspfFirstLocation(text);
                if (loc.empty()) {
                    error = "XSPF: no <location> entry";
                    return false;
                }
                std::string target = resolveUrl(url, loc);
                return resolveTarget(target, nullptr, file::ptr(), depth + 1, abort, error);
            }
            // Generic M3U/M3U8 playlist: follow first entry.
            std::string uri = firstM3uUri(text);
            if (uri.empty()) {
                error = "M3U: no stream URL in playlist";
                return false;
            }
            std::string target = resolveUrl(url, uri);
            return resolveTarget(target, nullptr, file::ptr(), depth + 1, abort, error);
        }
        return prepareProgressive(url, initialStream, abort, error);
    }

    bool prepareProgressive(const std::string &url, const file::ptr &initialStream, abort_callback &abort,
                            std::string &error) {
        m_mode = MODE_PROGRESSIVE;
        m_mediaUrl = url;
        file::ptr f = initialStream;
        if (!f.is_valid()) {
            if (!openResourceRetry(url, abort, f, 4, 0.5)) {
                error = "cannot open stream " + url;
                return false;
            }
        }
        std::vector<uint8_t> initBytes;
        if (!readInitFromBoxes(f, abort, initBytes, error)) return false;
        if (!m_live.setInit(initBytes, error)) return false;
        return true;
    }

    bool prepareHls(const std::string &url, const std::string &text, abort_callback &abort, std::string &error) {
        m_mode = MODE_HLS;
        m_mediaUrl = url;
        std::string curUrl = url;
        std::string curText = text;
        uint64_t bw = 0;
        for (int i = 0; i < 6; i++) {
            HlsPlaylist pl;
            if (!parseHlsPlaylist(curText, curUrl, pl, error)) return false;
            if (pl.master) {
                if (pl.variantBandwidth > 0) bw = pl.variantBandwidth;
                std::string nextText;
                if (!fetchTextRetry(pl.variantUrl, abort, nextText, 4, 0.5, error)) return false;
                curUrl = pl.variantUrl;
                curText = std::move(nextText);
                continue;
            }
            if (pl.mapUrl.empty()) {
                // Raw MP3 HLS (Icecast format_mp3): segments are MPEG audio
                // chunks without an EXT-X-MAP init segment.
                if (pl.segments.empty()) {
                    error = "HLS: media playlist has no EXT-X-MAP URI";
                    return false;
                }
                std::vector<uint8_t> first;
                if (!fetchBytesRetry(pl.segments.front().url, abort, first, 4, 0.5, error)) {
                    error = "HLS: cannot read first MP3 segment";
                    return false;
                }
                int rr = 0, cc = 0;
                if (!findMp3FrameInfo(first.data(), first.size(), rr, cc)) {
                    error = "HLS: media playlist has no EXT-X-MAP URI";
                    return false;
                }
                m_live.resetForStart();
                if (!m_live.setRawMp3(rr, cc, error)) return false;
                m_hlsRawMp3 = true;
                m_rawMp3Rate = rr;
                m_rawMp3Channels = cc;
                m_mediaUrl = curUrl;
                m_hlsBandwidth = bw;
                m_hlsTargetDuration = pl.targetDuration > 0 ? pl.targetDuration : 2;
                return true;
            }
            m_hlsRawMp3 = false;
            std::vector<uint8_t> init;
            if (!fetchBytesRetry(pl.mapUrl, abort, init, 4, 0.5, error)) return false;
            m_live.resetForStart();
            if (!m_live.setInit(init, error)) return false;
            m_mediaUrl = curUrl;
            m_hlsBandwidth = bw;
            m_hlsTargetDuration = pl.targetDuration > 0 ? pl.targetDuration : 2;
            return true;
        }
        error = "HLS: too many master playlist levels";
        return false;
    }

    bool prepareDash(const std::string &url, const std::string &text, abort_callback &abort, std::string &error) {
        m_mode = MODE_DASH;
        m_mediaUrl = url;
        DashManifest m;
        if (!parseDashManifest(text, url, m, error)) return false;
        std::string initRel = expandDashTemplate(m.tpl.initialization, 0, 0, m.tpl.representationId, m.tpl.bandwidth);
        if (initRel.empty()) {
            // Raw MP3 DASH (Icecast format_mp3): SegmentTemplate without an
            // initialization segment; chunks contain complete MPEG frames.
            const std::vector<DashSegmentEntry> &tl = m.tpl.timeline;
            if (tl.empty()) {
                error = "DASH: manifest has no segment timeline entries";
                return false;
            }
            const DashSegmentEntry &e = m.dynamic ? tl.back() : tl.front();
            std::string rel = expandDashTemplate(m.tpl.media, e.number, e.time, m.tpl.representationId,
                                                m.tpl.bandwidth);
            std::string segUrl = resolveUrl(url, rel);
            std::vector<uint8_t> first;
            if (!fetchBytesRetry(segUrl, abort, first, 4, 0.5, error)) {
                error = "DASH: cannot read first MP3 segment";
                return false;
            }
            int rr = 0, cc = 0;
            if (!findMp3FrameInfo(first.data(), first.size(), rr, cc)) {
                error = "DASH: segment template has no initialization segment";
                return false;
            }
            m_live.resetForStart();
            if (!m_live.setRawMp3(rr, cc, error)) return false;
            m_dashRawMp3 = true;
            m_rawMp3Rate = rr;
            m_rawMp3Channels = cc;
            m_dashBandwidth = m.tpl.bandwidth;
            return true;
        }
        m_dashRawMp3 = false;
        std::string initUrl = resolveUrl(url, initRel);
        std::vector<uint8_t> init;
        if (!fetchBytesRetry(initUrl, abort, init, 4, 0.5, error)) return false;
        m_live.resetForStart();
        if (!m_live.setInit(init, error)) return false;
        m_dashBandwidth = m.tpl.bandwidth;
        return true;
    }

    // ----- Progressive fMP4 stream -----
    bool startProgressive(abort_callback &abort, std::string &error) {
        file::ptr f;
        if (!openResourceRetry(m_mediaUrl, abort, f, 4, 0.5)) {
            error = "cannot open stream " + m_mediaUrl;
            return false;
        }
        std::vector<uint8_t> initBytes;
        if (!readInitFromBoxes(f, abort, initBytes, error)) return false;
        if (!m_live.setInit(initBytes, error)) return false;
        m_streamFile = f;
        m_progHasPending = false;
        return true;
    }

    bool nextProgressive(abort_callback &abort, std::string &error) {
        for (;;) {
            if (abort.is_aborting()) return false;
            if (!m_streamFile.is_valid()) return false;
            RawBox b;
            if (m_progHasPending) {
                b = std::move(m_progPending);
                m_progHasPending = false;
            } else if (!readRawBox(m_streamFile, abort, b)) {
                return false;
            }
            if (b.type == mk4('m','o','o','v')) {
                std::vector<uint8_t> initBytes = b.raw;
                std::string e2;
                if (!parseInitBytes(initBytes.data(), initBytes.size(), m_dummyInit)) continue;
                continue;
            }
            if (b.type == mk4('f','t','y','p')) continue;
            if (b.type != mk4('m','o','o','f')) {
                // styp/sidx/free/emsg/prft or orphan mdat: skip
                continue;
            }
            std::vector<uint8_t> seg = std::move(b.raw);
            RawBox next;
            if (readRawBox(m_streamFile, abort, next)) {
                if (next.type == mk4('m','d','a','t')) {
                    seg.insert(seg.end(), next.raw.begin(), next.raw.end());
                } else {
                    m_progPending = std::move(next);
                    m_progHasPending = true;
                }
            }
            if (!m_live.feedSegment(seg.data(), seg.size(), error)) return false;
            if (m_live.hasPending()) return true;
        }
    }

    // ----- HLS -----
    bool fetchHlsMediaPlaylist(const std::string &url, abort_callback &abort, HlsPlaylist &out,
                               std::string &finalUrl, int attempts, double delay, std::string &error) {
        std::string curUrl = url;
        for (int i = 0; i < 6; i++) {
            std::string text;
            if (!fetchTextRetry(curUrl, abort, text, attempts, delay, error)) return false;
            HlsPlaylist pl;
            if (!parseHlsPlaylist(text, curUrl, pl, error)) return false;
            if (pl.master) {
                curUrl = pl.variantUrl;
                continue;
            }
            out = std::move(pl);
            finalUrl = curUrl;
            return true;
        }
        error = "HLS: too many master playlist levels";
        return false;
    }

    bool startHls(abort_callback &abort, std::string &error) {
        HlsPlaylist pl;
        std::string finalUrl;
        if (!fetchHlsMediaPlaylist(m_mediaUrl, abort, pl, finalUrl, 5, 0.5, error)) return false;
        m_mediaUrl = finalUrl;
        if (pl.mapUrl.empty()) {
            if (m_hlsRawMp3 && !pl.segments.empty()) {
                if (!m_live.setRawMp3(m_rawMp3Rate, m_rawMp3Channels, error)) return false;
            }
            else {
                error = "HLS: media playlist has no EXT-X-MAP URI";
                return false;
            }
        }
        else {
            m_hlsRawMp3 = false;
            std::vector<uint8_t> init;
            if (!fetchBytesRetry(pl.mapUrl, abort, init, 4, 0.5, error)) return false;
            if (!m_live.setInit(init, error)) return false;
        }
        m_hlsCur = pl;
        m_hlsCurValid = true;
        m_hlsMapUrl = pl.mapUrl;
        m_hlsDiscSeq = pl.discontinuitySequence;
        m_hlsLive = !pl.ended;
        m_hlsHaveNext = !pl.segments.empty();
        if (m_hlsHaveNext) {
            m_hlsNext = m_hlsLive ? pl.segments.back().seq : pl.segments.front().seq;
        }
        m_hlsFail = 0;
        return true;
    }

    bool reloadHlsInit(const std::string &mapUrl, abort_callback &abort, std::string &error) {
        if (m_hlsRawMp3) return true;  // raw MP3 has no init segment; keep MP3 sync across epochs
        if (mapUrl.empty()) {
            error = "HLS: media playlist has no EXT-X-MAP URI";
            return false;
        }
        std::vector<uint8_t> init;
        if (!fetchBytesRetry(mapUrl, abort, init, 3, 0.3, error)) return false;
        m_live.resetForStart();
        if (!m_live.setInit(init, error)) return false;
        m_hlsMapUrl = mapUrl;
        return true;
    }

    bool nextHls(abort_callback &abort, std::string &error) {
        for (;;) {
            if (abort.is_aborting()) return false;
            if (!m_hlsCurValid) {
                HlsPlaylist pl;
                std::string finalUrl;
                if (fetchHlsMediaPlaylist(m_mediaUrl, abort, pl, finalUrl, 1, 0.0, error)) {
                    m_mediaUrl = finalUrl;
                    m_hlsCur = std::move(pl);
                    m_hlsCurValid = true;
                    m_hlsFail = 0;
                } else {
                    if (++m_hlsFail > 15) {
                        error = "HLS: playlist not reachable";
                        return false;
                    }
                    if (!abort.sleep_ex(0.5)) return false;
                    continue;
                }
            }
            HlsPlaylist &pl = m_hlsCur;
            if (!m_hlsHaveNext) {
                if (!pl.segments.empty()) {
                    m_hlsNext = m_hlsLive ? pl.segments.back().seq : pl.segments.front().seq;
                    m_hlsHaveNext = true;
                } else {
                    if (pl.ended) return false;
                    m_hlsCurValid = false;
                    if (!abort.sleep_ex(0.5)) return false;
                    continue;
                }
            }
            if (!pl.segments.empty()) {
                uint64_t minS = pl.segments.front().seq;
                uint64_t maxS = pl.segments.back().seq;
                if (maxS + 1 < m_hlsNext) {
                    // Server restarted (media sequence reset): reload init and join newest.
                    if (!reloadHlsInit(pl.mapUrl, abort, error)) {
                        if (++m_hlsFail > 15) return false;
                        if (!abort.sleep_ex(0.5)) return false;
                        continue;
                    }
                    m_hlsDiscSeq = pl.discontinuitySequence;
                    m_hlsNext = m_hlsLive ? maxS : minS;
                    m_hlsCurValid = true;
                    continue;
                }
            }
            const HlsSegment *seg = nullptr;
            for (const HlsSegment &s : pl.segments) {
                if (s.seq >= m_hlsNext) {
                    seg = &s;
                    break;
                }
            }
            if (seg == nullptr) {
                if (pl.ended) return false;
                m_hlsCurValid = false;
                if (!abort.sleep_ex(0.75)) return false;
                continue;
            }
            if (seg->seq > m_hlsNext) m_hlsNext = seg->seq;
            bool needInit = !m_hlsRawMp3 && (seg->discontinuity || pl.mapUrl != m_hlsMapUrl ||
                            (pl.hasDiscontinuitySeq && pl.discontinuitySequence != m_hlsDiscSeq));
            if (needInit) {
                if (!reloadHlsInit(pl.mapUrl, abort, error)) {
                    if (++m_hlsFail > 15) return false;
                    if (!abort.sleep_ex(0.3)) return false;
                    continue;
                }
                m_hlsDiscSeq = pl.discontinuitySequence;
            }
            std::vector<uint8_t> segBytes;
            std::string segErr;
            if (!fetchBytesRetry(seg->url, abort, segBytes, 2, 0.3, segErr)) {
                if (abort.is_aborting()) return false;
                m_hlsNext = seg->seq + 1;
                if (++m_hlsFail > 20) {
                    error = "HLS: segment not reachable";
                    return false;
                }
                m_hlsCurValid = false;
                if (!abort.sleep_ex(0.25)) return false;
                continue;
            }
            m_hlsFail = 0;
            if (m_hlsRawMp3) {
                if (!m_live.feedRawMp3Segment(segBytes.data(), segBytes.size(), error)) return false;
            }
            else if (!m_live.feedSegment(segBytes.data(), segBytes.size(), error)) return false;
            m_hlsNext = seg->seq + 1;
            if (m_live.hasPending()) return true;
        }
    }

    // ----- DASH -----
    bool fetchDashManifest(const std::string &url, abort_callback &abort, DashManifest &out, int attempts,
                           double delay, std::string &error) {
        std::string text;
        if (!fetchTextRetry(url, abort, text, attempts, delay, error)) return false;
        return parseDashManifest(text, url, out, error);
    }

    std::string dashInitUrl(const DashManifest &m) const {
        if (m.tpl.initialization.empty()) return std::string();
        std::string rel = expandDashTemplate(m.tpl.initialization, 0, 0, m.tpl.representationId, m.tpl.bandwidth);
        return resolveUrl(m_mediaUrl, rel);
    }

    bool startDash(abort_callback &abort, std::string &error) {
        DashManifest m;
        if (!fetchDashManifest(m_mediaUrl, abort, m, 5, 0.5, error)) return false;
        const std::vector<DashSegmentEntry> &tl = m.tpl.timeline;
        if (tl.empty()) {
            error = "DASH: manifest has no segment timeline entries";
            return false;
        }
        std::string initUrl = dashInitUrl(m);
        if (initUrl.empty()) {
            if (!m_dashRawMp3) {
                error = "DASH: segment template has no initialization segment";
                return false;
            }
            if (!m_live.setRawMp3(m_rawMp3Rate, m_rawMp3Channels, error)) return false;
        }
        else {
            m_dashRawMp3 = false;
            std::vector<uint8_t> init;
            if (!fetchBytesRetry(initUrl, abort, init, 4, 0.5, error)) return false;
            if (!m_live.setInit(init, error)) return false;
        }
        m_dashCur = m;
        m_dashCurValid = true;
        m_dashInitUrl = initUrl;
        m_dashDynamic = m.dynamic;
        m_dashBandwidth = m.tpl.bandwidth;
        m_dashNext = m.dynamic ? tl.back().number : tl.front().number;
        m_dashFail = 0;
        return true;
    }

    bool nextDash(abort_callback &abort, std::string &error) {
        for (;;) {
            if (abort.is_aborting()) return false;
            if (!m_dashCurValid) {
                DashManifest m;
                std::string e2;
                if (fetchDashManifest(m_mediaUrl, abort, m, 1, 0.0, e2)) {
                    m_dashCur = std::move(m);
                    m_dashCurValid = true;
                    m_dashFail = 0;
                } else {
                    if (++m_dashFail > 15) {
                        error = "DASH: manifest not reachable";
                        return false;
                    }
                    if (!abort.sleep_ex(0.5)) return false;
                    continue;
                }
            }
            DashManifest &m = m_dashCur;
            const std::vector<DashSegmentEntry> &tl = m.tpl.timeline;
            if (tl.empty()) {
                if (!m.dynamic) return false;
                m_dashCurValid = false;
                if (!abort.sleep_ex(1.0)) return false;
                continue;
            }
            uint64_t maxN = tl.back().number;
            if (maxN + 1 < m_dashNext) {
                // Segment numbering restarted (source reconnect): reload init, join live edge.
                std::string initUrl = dashInitUrl(m);
                if (m_dashRawMp3 || initUrl.empty()) {
                    if (m_dashRawMp3) {
                        if (!m_live.setRawMp3(m_rawMp3Rate, m_rawMp3Channels, error)) return false;
                    }
                }
                else {
                    std::vector<uint8_t> init;
                    std::string e2;
                    if (!fetchBytesRetry(initUrl, abort, init, 2, 0.3, e2)) {
                        if (++m_dashFail > 15) return false;
                        if (!abort.sleep_ex(0.5)) return false;
                        continue;
                    }
                    m_live.resetForStart();
                    if (!m_live.setInit(init, error)) return false;
                    m_dashInitUrl = initUrl;
                }
                m_dashNext = m.dynamic ? maxN : tl.front().number;
                m_dashFail = 0;
                continue;
            }
            const DashSegmentEntry *e = nullptr;
            for (const DashSegmentEntry &x : tl) {
                if (x.number >= m_dashNext) {
                    e = &x;
                    break;
                }
            }
            if (e == nullptr) {
                if (!m.dynamic) return false;
                m_dashCurValid = false;
                if (!abort.sleep_ex(1.0)) return false;
                continue;
            }
            if (e->number > m_dashNext) m_dashNext = e->number;
            std::string initUrl = dashInitUrl(m);
            if (!m_dashRawMp3 && !initUrl.empty() && initUrl != m_dashInitUrl) {
                std::vector<uint8_t> init;
                std::string e2;
                if (fetchBytesRetry(initUrl, abort, init, 2, 0.3, e2)) {
                    m_live.resetForStart();
                    if (!m_live.setInit(init, error)) return false;
                    m_dashInitUrl = initUrl;
                }
            }
            std::string rel = expandDashTemplate(m.tpl.media, e->number, e->time, m.tpl.representationId,
                                                m.tpl.bandwidth);
            std::string segUrl = resolveUrl(m_mediaUrl, rel);
            std::vector<uint8_t> segBytes;
            std::string segErr;
            if (!fetchBytesRetry(segUrl, abort, segBytes, 1, 0.0, segErr)) {
                if (abort.is_aborting()) return false;
                if (++m_dashFail > 20) {
                    error = "DASH: segment not reachable";
                    return false;
                }
                m_dashCurValid = false;
                if (!abort.sleep_ex(0.25)) return false;
                continue;
            }
            m_dashFail = 0;
            if (m_dashRawMp3) {
                if (!m_live.feedRawMp3Segment(segBytes.data(), segBytes.size(), error)) return false;
            }
            else if (!m_live.feedSegment(segBytes.data(), segBytes.size(), error)) return false;
            m_dashNext = e->number + 1;
            if (m_live.hasPending()) return true;
        }
    }

    Mode m_mode = MODE_NONE;
    std::string m_mediaUrl;
    LiveDecoder m_live;
    uint64_t m_hlsBandwidth = 0;
    uint64_t m_dashBandwidth = 0;

    file::ptr m_streamFile;
    RawBox m_progPending;
    bool m_progHasPending = false;
    Mp4File m_dummyInit;

    HlsPlaylist m_hlsCur;
    bool m_hlsCurValid = false;
    bool m_hlsLive = true;
    bool m_hlsHaveNext = false;
    uint64_t m_hlsNext = 0;
    std::string m_hlsMapUrl;
    uint32_t m_hlsDiscSeq = 0;
    int m_hlsTargetDuration = 2;
    int m_hlsFail = 0;
    bool m_hlsRawMp3 = false;
    int m_rawMp3Rate = 0;
    int m_rawMp3Channels = 0;

    DashManifest m_dashCur;
    bool m_dashCurValid = false;
    bool m_dashDynamic = true;
    uint64_t m_dashNext = 0;
    std::string m_dashInitUrl;
    int m_dashFail = 0;
    bool m_dashRawMp3 = false;
};

class input_fdk_xhe : public input_stubs {
public:
    void open(service_ptr_t<file> p_filehint, const char *p_path, t_input_open_reason p_reason,
              abort_callback &p_abort) {
        if (p_reason == input_open_info_write) throw exception_tagging_unsupported();
        m_file = p_filehint;
        input_open_file_helper(m_file, p_path, p_reason, p_abort);

        std::string path = p_path ? p_path : "";
        std::string ext = pathExtensionLower(path);
        const bool playlistLike = (ext == "m3u8" || ext == "m3u" || ext == "xspf" || ext == "mpd" || ext == "m4u");
        bool seekable = false;
        try {
            seekable = m_file.is_valid() && m_file->can_seek();
        } catch (...) {
            seekable = false;
        }
        if (playlistLike || !seekable) {
            std::string error;
            if (!m_streamPlayback.openPath(path, m_file, p_abort, error))
                throw exception_io_data(error.empty() ? "unsupported stream" : error.c_str());
            if (!m_streamPlayback.fillStreamInfo(m_stream))
                throw exception_io_unsupported_format();
            m_tags.clear();
            m_liveMode = true;
            m_file.reset();
            if (m_stream.codec == TRACK_AAC) requireFdkApi();
            return;
        }

        m_liveMode = false;
        m_file->ensure_seekable();
        parseContainer(p_abort);
        finalize();
        if (m_stream.codec == TRACK_AAC) requireFdkApi();
    }

    void get_info(file_info &p_info, abort_callback &p_abort) {
        (void)p_abort;
        if (m_stream.duration > 0) p_info.set_length(m_stream.duration);
        if (m_stream.outRate > 0) p_info.info_set_int("samplerate", m_stream.outRate);
        if (m_stream.outChannels > 0) p_info.info_set_channels(m_stream.outChannels);
        p_info.info_set_int("bitspersample", m_stream.bitsPerSample);
        p_info.info_set("encoding", m_stream.lossless ? "lossless" : "lossy");
        if (m_stream.bitrateKbps > 0) p_info.info_set_bitrate((t_int64)m_stream.bitrateKbps);
        const char *codecName = streamCodecName(m_stream);
        if (m_stream.codec == TRACK_AAC) {
            p_info.info_set("codec", codecName);
            if (m_stream.asc.aot != 42) {
                const char *profile = profileName(m_stream.asc.aot);
                if (profile) p_info.info_set("codec_profile", profile);
            }
        } else if (m_stream.codec == TRACK_OPUS) {
            p_info.info_set("codec", "Opus");
        } else if (m_stream.codec == TRACK_FLAC) {
            p_info.info_set("codec", "FLAC");
        } else if (m_stream.codec == TRACK_VORBIS) {
            p_info.info_set("codec", "Vorbis");
        } else if (m_stream.codec == TRACK_MP3) {
            p_info.info_set("codec", "MP3");
        } else if (m_stream.codec == TRACK_PCM) {
            p_info.info_set("codec", m_stream.floatPcm ? "PCM (float)" : "PCM (int)");
        } else if (codecName[0] != 0) {
            p_info.info_set("codec", codecName);
        }
        for (const auto &t : m_tags) p_info.meta_add(t.name.c_str(), t.value.c_str());
    }

    t_filestats2 get_stats2(uint32_t f, abort_callback &a) {
        if (m_liveMode) return t_filestats2();
        return m_file->get_stats2_(f, a);
    }

    void decode_initialize(unsigned p_flags, abort_callback &p_abort) {
        (void)p_flags;
        if (m_liveMode) {
            std::string error;
            if (!m_streamPlayback.start(p_abort, error))
                throw exception_io_data(error.empty() ? "stream not ready" : error.c_str());
            return;
        }
        m_session.reset();
    }

    bool decode_run(audio_chunk &p_chunk, abort_callback &p_abort) {
        if (m_liveMode) {
            for (;;) {
                if (p_abort.is_aborting()) return false;
                PcmView view;
                std::string derr;
                if (m_streamPlayback.decodeNext(view, derr)) {
                    p_chunk.set_data(view.data, view.frames, view.channels, view.rate);
                    return true;
                }
                if (!derr.empty()) {
                    throw exception_io_data(derr.c_str());
                }
                std::string nerr;
                if (!m_streamPlayback.nextSegment(p_abort, nerr)) {
                    if (p_abort.is_aborting()) return false;
                    if (!nerr.empty()) throw exception_io_data(nerr.c_str());
                    return false;
                }
            }
        }
        PcmView view;
        auto fetch = [&](size_t index, std::vector<uint8_t> &au) -> bool {
            const Mp4Sample &s = m_mp4.track.samples[index];
            if (s.size == 0) return false;
            au.resize(s.size);
            seekTo(s.offset, p_abort);
            readExact(au.data(), au.size(), p_abort);
            return true;
        };
        if (!m_session.next(fetch, view)) return false;
        p_chunk.set_data(view.data, view.frames, view.channels, view.rate);
        return true;
    }

    void decode_seek(double p_seconds, abort_callback &p_abort) {
        (void)p_abort;
        if (m_liveMode) return;
        m_session.seek(p_seconds);
    }

    bool decode_can_seek() {
        if (m_liveMode) return false;
        return m_file->can_seek() && m_session.canSeek();
    }

    bool decode_get_dynamic_info(file_info &p_out, double &p_timestamp_delta) {
        (void)p_out;
        (void)p_timestamp_delta;
        return false;
    }
    bool decode_get_dynamic_info_track(file_info &p_out, double &p_timestamp_delta) {
        (void)p_out;
        (void)p_timestamp_delta;
        return false;
    }
    void decode_on_idle(abort_callback &p_abort) {
        if (m_file.is_valid()) m_file->on_idle(p_abort);
    }

    void retag(const file_info &p_info, abort_callback &p_abort) {
        (void)p_info;
        (void)p_abort;
        throw exception_tagging_unsupported();
    }
    void remove_tags(abort_callback &p_abort) {
        (void)p_abort;
        throw exception_tagging_unsupported();
    }

    static bool g_is_our_content_type(const char *p_content_type) {
        if (p_content_type == nullptr) return false;
        return _stricmp(p_content_type, "audio/mp4") == 0 ||
               _stricmp(p_content_type, "audio/x-m4a") == 0 ||
               _stricmp(p_content_type, "audio/m4a") == 0 ||
               _stricmp(p_content_type, "audio/x-mp4") == 0 ||
               _stricmp(p_content_type, "application/vnd.apple.mpegurl") == 0 ||
               _stricmp(p_content_type, "application/x-mpegurl") == 0 ||
               _stricmp(p_content_type, "audio/x-mpegurl") == 0 ||
               _stricmp(p_content_type, "audio/mpegurl") == 0 ||
               _stricmp(p_content_type, "application/dash+xml") == 0 ||
               _stricmp(p_content_type, "application/xspf+xml") == 0;
    }

    static bool g_is_our_path(const char *p_path, const char *p_extension) {
        (void)p_path;
        if (p_extension == nullptr) return false;
        return _stricmp(p_extension, "m4a") == 0 || _stricmp(p_extension, "mp4") == 0 ||
               _stricmp(p_extension, "m4b") == 0 || _stricmp(p_extension, "m4r") == 0 ||
               _stricmp(p_extension, "m3u8") == 0 || _stricmp(p_extension, "m3u") == 0 ||
               _stricmp(p_extension, "mpd") == 0 || _stricmp(p_extension, "xspf") == 0;
    }

    static const char *g_get_name() { return "xHE/HLS Plugin for Streaming"; }

    static const GUID g_get_guid() {
        static const GUID guid = {0x7b3f0f42, 0x9e2b, 0x4c5a, {0x9c, 0x61, 0x0e, 0xd4, 0x3a, 0x72, 0x5f, 0x11}};
        return guid;
    }

private:
    void parseContainer(abort_callback &p_abort) {
        t_filesize fsize = m_file->get_size(p_abort);
        if (fsize == filesize_invalid) throw exception_io_unsupported_format();
        uint64_t fileSize = (uint64_t)fsize;
        m_fileSize = fileSize;
        uint64_t pos = 0;

        while (pos + 8 <= fileSize) {
            uint8_t hdr[16];
            seekTo(pos, p_abort);
            readExact(hdr, 8, p_abort);
            uint64_t size = ((uint64_t)hdr[0] << 24) | ((uint64_t)hdr[1] << 16) | ((uint64_t)hdr[2] << 8) | hdr[3];
            uint32_t type = mk4(hdr[4], hdr[5], hdr[6], hdr[7]);
            uint64_t header = 8;
            if (size == 1) {
                readExact(hdr + 8, 8, p_abort);
                size = 0;
                for (int i = 0; i < 8; i++) size = (size << 8) | hdr[8 + i];
                header = 16;
            } else if (size == 0) {
                size = fileSize - pos;
            }
            if (size < header || pos + size > fileSize) throw exception_io_data_truncation();

            if (type == mk4('m','o','o','v') && !m_parsedMoov) {
                uint64_t payloadSize = size - header;
                if (payloadSize > 512ull * 1024 * 1024) throw exception_io_unsupported_format();
                std::vector<uint8_t> buf((size_t)payloadSize);
                seekTo(pos + header, p_abort);
                if (!buf.empty()) readExact(buf.data(), buf.size(), p_abort);
                parseMoov(buf.data(), buf.size(), m_mp4);
                m_parsedMoov = true;
            }
            pos += size;
        }

        if (!m_parsedMoov || !m_mp4.haveAudio) throw exception_io_unsupported_format();
        if (m_mp4.fragmented) throw exception_io_unsupported_format();
    }

    void finalize() {
        m_tags = m_mp4.tags;
        if (!computeStreamInfo(m_mp4, m_fileSize, m_stream)) throw exception_io_unsupported_format();
        m_session.setStream(m_mp4.track, m_stream);
    }

    void seekTo(uint64_t pos, abort_callback &p_abort) { m_file->seek((t_filesize)pos, p_abort); }

    void readExact(void *p, size_t n, abort_callback &p_abort) {
        uint8_t *d = (uint8_t *)p;
        size_t done = 0;
        while (done < n) {
            size_t got = m_file->read(d + done, n - done, p_abort);
            if (got == 0) throw exception_io_data_truncation();
            done += got;
        }
    }

    service_ptr_t<file> m_file;
    Mp4File m_mp4;
    bool m_parsedMoov = false;
    uint64_t m_fileSize = 0;

    std::vector<TagPair> m_tags;
    StreamInfo m_stream;
    DecoderSession m_session;

    bool m_liveMode = false;
    StreamPlayback m_streamPlayback;
};

static input_singletrack_factory_t<input_fdk_xhe> g_input_fdk_xhe_factory;

// ---------------------------------------------------------------------------
// xHE-AAC encoder component (foobar2000 2.x converter: audioEncoder service)
static const GUID guid_xhe_bitrate_stereo = {0x6f0b8a21, 0x4d3c, 0x4a7e, {0x9b, 0x52, 0x1a, 0x6e, 0x2c, 0x84, 0x0d, 0x31}};
static const GUID guid_xhe_bitrate_mono = {0x6f0b8a22, 0x4d3c, 0x4a7e, {0x9b, 0x52, 0x1a, 0x6e, 0x2c, 0x84, 0x0d, 0x31}};

// CBR bitrate in kbps (even values only, valid ranges probed on FDK 3.0.0:
// stereo 16..320, mono 12..162).
static advconfig_integer_factory g_cfg_xhe_bitrate_stereo(
    "FDK xHE-AAC encoder: stereo bitrate (kbps)", guid_xhe_bitrate_stereo,
    advconfig_branch::guid_branch_tools, 0.0, 128, 16, 320);
static advconfig_integer_factory g_cfg_xhe_bitrate_mono(
    "FDK xHE-AAC encoder: mono bitrate (kbps)", guid_xhe_bitrate_mono,
    advconfig_branch::guid_branch_tools, 0.0, 64, 12, 162);

uint32_t xheBitrateBps(uint32_t channels) {
    uint32_t kbps = channels == 1 ? (uint32_t)g_cfg_xhe_bitrate_mono.get() : (uint32_t)g_cfg_xhe_bitrate_stereo.get();
    if (channels == 1) {
        if (kbps < 12) kbps = 12;
        if (kbps > 162) kbps = 162;
    } else {
        if (kbps < 16) kbps = 16;
        if (kbps > 320) kbps = 320;
    }
    kbps &= ~1u;  // CBR bitrate must be a multiple of 2000 bps
    return kbps * 1000u;
}

class encoder_instance_fdk_xhe : public fb2k::audioEncoderInstance {
public:
    encoder_instance_fdk_xhe(file::ptr outFile, uint32_t rate, uint32_t channels, uint32_t bitrate)
        : m_out(outFile), m_rate(rate), m_channels(channels), m_bitrate(bitrate) {
        std::string err;
        if (!m_loudness.open(rate, channels, err)) FB2K_THROW_IO_DATA(err.c_str());
    }

    void addChunk(const audio_chunk &chunk, abort_callback &aborter) override {
        aborter.check();
        if (m_done) FB2K_THROW_IO_DATA("xHE encoder: chunk after finalize");
        const size_t frames = chunk.get_sample_count();
        if (frames == 0) return;
        if (chunk.get_srate() != m_rate || chunk.get_channels() != m_channels)
            FB2K_THROW_IO_DATA("xHE encoder: input format changed");
        const audio_sample *src = chunk.get_data();
        const size_t n = frames * (size_t)m_channels;
        std::vector<float> tmp(n);
        for (size_t i = 0; i < n; i++) {
            double v = (double)src[i];
            if (v > 1.0) v = 1.0;
            if (v < -1.0) v = -1.0;
            tmp[i] = (float)v;
        }
        std::string err;
        if (!m_loudness.measure(tmp.data(), tmp.size(), err)) FB2K_THROW_IO_DATA(err.c_str());
        if (m_pcm.max_size() - m_pcm.size() < tmp.size()) FB2K_THROW_IO_DATA("xHE encoder: input too large");
        m_pcm.insert(m_pcm.end(), tmp.begin(), tmp.end());
    }

    void finalize(abort_callback &aborter) override {
        aborter.check();
        if (m_done) return;
        m_done = true;

        const unsigned char *ld = nullptr;
        unsigned int ldSize = 0;
        std::string err;
        if (!m_loudness.exportData(ld, ldSize, err)) FB2K_THROW_IO_DATA(err.c_str());

        XheEncoded enc;
        const size_t frames = m_pcm.size() / (size_t)m_channels;
        if (!xheEncodeBuffer(m_rate, m_channels, m_bitrate, m_pcm.data(), frames, m_loudness.handle(), enc, err))
            FB2K_THROW_IO_DATA(err.c_str());

        M4aMuxInput mi;
        mi.rate = enc.outRate;
        mi.channels = m_channels;
        mi.bitrate = m_bitrate;
        mi.priming = enc.priming;
        mi.asc = &enc.asc;
        mi.aus = &enc.aus;
        std::vector<uint8_t> file = buildM4aFile(mi);
        if (file.empty()) FB2K_THROW_IO_DATA("xHE encoder: cannot build M4A container");

        aborter.check();
        m_out->write(file.data(), file.size(), aborter);

        m_pcm.clear();
        m_pcm.shrink_to_fit();
        m_loudness.close();
    }

private:
    file::ptr m_out;
    uint32_t m_rate = 0;
    uint32_t m_channels = 2;
    uint32_t m_bitrate = 0;
    XheLoudness m_loudness;
    std::vector<float> m_pcm;
    bool m_done = false;
};

class encoder_fdk_xhe : public fb2k::audioEncoder {
public:
    const char *formatExtension() override { return "m4a"; }

    fb2k::audioEncoderInstance::ptr open(file::ptr outFile, fb2k::audioEncoderSetup_t const &spec,
                                         abort_callback &aborter) override {
        aborter.check();
        if (outFile.is_empty()) FB2K_THROW_IO_DATA("xHE encoder: no output file");
        if (!loadFdkXheApi()) FB2K_THROW_IO_DATA(g_xheApi.error.c_str());
        const uint32_t rate = spec.spec.sampleRate;
        const uint32_t channels = spec.spec.chanCount;
        if (channels != 1 && channels != 2) FB2K_THROW_IO_DATA("xHE encoder: mono or stereo input only");
        if (!xheInputRateSupported(rate)) FB2K_THROW_IO_DATA("xHE encoder: unsupported input sample rate");
        return fb2k::service_new<encoder_instance_fdk_xhe>(outFile, rate, channels, xheBitrateBps(channels));
    }
};

FB2K_SERVICE_FACTORY(encoder_fdk_xhe);

DECLARE_COMPONENT_VERSION_COPY("xHE/HLS Plugin for Streaming",
                               g_strVersion,
                               "xHE/HLS Plugin for Streaming - foobar2000 component using Fraunhofer FDK AAC 3.0.0 "
                               "(libfdk-aac, libfdk-xhe-aac) for xHE-AAC/USAC and AAC playback, "
                               "progressive fMP4/WebM and HLS/DASH/playlist streaming input with pass-through "
                               "to foobar2000 packet decoders (PCM, Opus, FLAC, Vorbis, MP3), and xHE-AAC encoding. "
                               "MIT-licensed own code; FDK AAC custom license applies.");

VALIDATE_COMPONENT_FILENAME("foo_xHE-HLS-streaming.dll");

DECLARE_FILE_TYPE("xHE-AAC / AAC (FDK)", "*.M4A;*.MP4;*.M4B;*.M4R;*.M3U;*.M3U8;*.MPD;*.XSPF");

} // namespace
#endif // FOOBAR_FDK_XHE_TEST
