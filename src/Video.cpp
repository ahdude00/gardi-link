// H.264, Windows'un kendi çeviricisi ve çözücüsüyle (Media Foundation), işlemcide. Windows'un N sürümlerinde yoktur: o yüzden
// mfplat.dll'e bağlanmayız, çalışırken ararız; yoksa program yine açılır, yalnızca bu özellik olmaz.
#include "Screen.h"

#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <wrl/client.h>

#include <algorithm>

namespace gardi {
namespace {

using Microsoft::WRL::ComPtr;

constexpr GUID kEncoder{0x6ca50344, 0x051a, 0x4ded, {0x97, 0x79, 0xa4, 0x33, 0x05, 0x16, 0x5e, 0x35}};  // CLSID_CMSH264EncoderMFT
constexpr GUID kDecoder{0x62ce7e72, 0x4c71, 0x4d20, {0xb1, 0x5d, 0x45, 0x28, 0x31, 0xa8, 0x7d, 0x9d}};  // CLSID_CMSH264DecoderMFT
constexpr GUID kCodec{0x901db4c7, 0x31ce, 0x41a2, {0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda}};    // IID_ICodecAPI
constexpr GUID kLowLatency{0x9c27891a, 0xed7a, 0x40e1, {0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee}}; // AVLowLatencyMode
constexpr GUID kRateControl{0x1c0608e9, 0x370c, 0x4710, {0x8a, 0x58, 0xcb, 0x61, 0x81, 0xc4, 0x24, 0x23}}; // AVEncCommonRateControlMode
constexpr GUID kQuality{0xfcbf57a3, 0x7ea5, 0x4b0c, {0x96, 0x44, 0x69, 0xb4, 0x0c, 0x39, 0xc3, 0x91}};  // AVEncCommonQuality
constexpr GUID kSpeed{0x98332df8, 0x03cd, 0x476b, {0x89, 0xfa, 0x3f, 0x9e, 0x44, 0x2d, 0xec, 0x9f}};    // AVEncCommonQualityVsSpeed
constexpr GUID kGroup{0x95f31b26, 0x95a4, 0x41aa, {0x93, 0x03, 0x24, 0x6a, 0x7f, 0xc6, 0xee, 0xf1}};    // AVEncMPVGOPSize
constexpr ULONG kByQuality = 3; // eAVEncCommonRateControlMode_Quality
constexpr UINT32 kHigh = 100;   // eAVEncH264VProfile_High

struct Mf { // mfplat.dll'den kullandıklarımız
    decltype(&::MFStartup) startup = nullptr;
    decltype(&::MFCreateMediaType) mediaType = nullptr;
    decltype(&::MFCreateSample) sample = nullptr;
    decltype(&::MFCreateMemoryBuffer) memory = nullptr;
    bool ok = false;
};
const Mf& mf() // program kapanana kadar yüklü kalır
{
    static const Mf all = [] {
        Mf m;
        const HMODULE dll = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll)
            return m;
        const auto find = [dll](auto& f, const char* name) { return (f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(reinterpret_cast<void*>(GetProcAddress(dll, name)))) != nullptr; };
        m.ok = find(m.startup, "MFStartup") && find(m.mediaType, "MFCreateMediaType") && find(m.sample, "MFCreateSample") && find(m.memory, "MFCreateMemoryBuffer")
            && SUCCEEDED(m.startup(MF_VERSION, MFSTARTUP_LITE));
        return m;
    }();
    return all;
}

struct Com { // bu iş parçacığında
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~Com()
    {
        if (SUCCEEDED(hr))
            CoUninitialize();
    }
};

UINT64 pair(UINT32 a, UINT32 b) { return UINT64(a) << 32 | b; }

ComPtr<IMFMediaType> typeOf(const GUID& format, Size size)
{
    ComPtr<IMFMediaType> t;
    if (FAILED(mf().mediaType(&t)))
        return nullptr;
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    t->SetGUID(MF_MT_SUBTYPE, format);
    t->SetUINT64(MF_MT_FRAME_SIZE, pair(UINT32(size.w), UINT32(size.h)));
    t->SetUINT64(MF_MT_FRAME_RATE, pair(60, 1));
    t->SetUINT64(MF_MT_PIXEL_ASPECT_RATIO, pair(1, 1));
    t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    return t;
}

bool set(ICodecAPI* codec, const GUID& what, ULONG value, bool boolean = false)
{
    VARIANT v{};
    v.vt = boolean ? VT_BOOL : VT_UI4;
    if (boolean)
        v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    else
        v.ulVal = value;
    return SUCCEEDED(codec->SetValue(&what, &v));
}

// Çevirici de çözücü de aynı biçimde kullanılır: bir örnek girer, hazır olanlar çıkar
class Transform {
public:
    explicit Transform(Size size) : m_size(size) {}

protected:
    bool create(const GUID& id) { return mf().ok && SUCCEEDED(CoCreateInstance(id, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&m_transform))); }
    bool begin()
    {
        m_transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        m_transform->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        return true;
    }
    template <typename Fill>
    bool put(DWORD bytes, Fill fill)
    {
        ComPtr<IMFSample> sample;
        ComPtr<IMFMediaBuffer> buffer;
        BYTE* p = nullptr;
        if (FAILED(mf().sample(&sample)) || FAILED(mf().memory(bytes, &buffer)) || FAILED(buffer->Lock(&p, nullptr, nullptr)))
            return false;
        fill(p);
        buffer->Unlock();
        buffer->SetCurrentLength(bytes);
        sample->AddBuffer(buffer.Get());
        sample->SetSampleTime(m_time);
        sample->SetSampleDuration(kTick);
        m_time += kTick;
        return SUCCEEDED(m_transform->ProcessInput(0, sample.Get(), 0));
    }
    enum Got { Sample, Nothing, NewType, Broken };
    Got take(ComPtr<IMFMediaBuffer>& out)
    {
        MFT_OUTPUT_STREAM_INFO info{};
        if (FAILED(m_transform->GetOutputStreamInfo(0, &info)))
            return Broken;
        ComPtr<IMFSample> sample;
        if (!(info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
            ComPtr<IMFMediaBuffer> buffer;
            if (FAILED(mf().sample(&sample)) || FAILED(mf().memory(std::max<DWORD>(info.cbSize, 1 << 20), &buffer)))
                return Broken;
            sample->AddBuffer(buffer.Get());
        }
        MFT_OUTPUT_DATA_BUFFER data{0, sample.Get(), 0, nullptr};
        DWORD status = 0;
        const HRESULT hr = m_transform->ProcessOutput(0, 1, &data, &status);
        if (data.pEvents)
            data.pEvents->Release();
        ComPtr<IMFSample> theirs;
        if (data.pSample && data.pSample != sample.Get())
            theirs.Attach(data.pSample);
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT)
            return Nothing;
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE)
            return NewType;
        if (FAILED(hr) || !data.pSample || FAILED(data.pSample->ConvertToContiguousBuffer(out.ReleaseAndGetAddressOf())))
            return Broken;
        return Sample;
    }

    static constexpr LONGLONG kTick = 10000000 / 60;
    const Size m_size;
    Com m_com; // m_transform'dan sonra yıkılır
    ComPtr<IMFTransform> m_transform;
    LONGLONG m_time = 0;
};

class Encoder : public VideoEncoder, Transform {
public:
    using Transform::Transform;
    bool open()
    {
        if (!create(kEncoder))
            return false;
        ComPtr<ICodecAPI> codec;
        if (FAILED(m_transform->QueryInterface(kCodec, reinterpret_cast<void**>(codec.GetAddressOf()))))
            return false;
        set(codec.Get(), kLowLatency, 1, true); // bir kare girer, bir kare çıkar
        const bool quality = set(codec.Get(), kRateControl, kByQuality) && set(codec.Get(), kQuality, 78);
        set(codec.Get(), kSpeed, 20); // hıza yakın: kablo geniş, bekletmeyelim
        const auto out = typeOf(MFVideoFormat_H264, m_size), in = typeOf(MFVideoFormat_NV12, m_size);
        if (!out || !in)
            return false;
        out->SetUINT32(MF_MT_AVG_BITRATE, UINT32(std::clamp(m_size.w * m_size.h * (quality ? 12 : 20), 4000000, 60000000)));
        out->SetUINT32(MF_MT_MPEG2_PROFILE, kHigh);
        if (FAILED(m_transform->SetOutputType(0, out.Get(), 0)) || FAILED(m_transform->SetInputType(0, in.Get(), 0)))
            return false;
        set(codec.Get(), kGroup, 100000); // baştan çözülebilir kare yalnızca ilki: sonrakiler hiç kaybolmaz
        return begin();
    }
    bool encode(const Yuv& p, Bytes& out) override
    {
        if (!put(DWORD(p.y.size() + p.uv.size()), [&](BYTE* to) {
                std::memcpy(to, p.y.data(), p.y.size());
                std::memcpy(to + p.y.size(), p.uv.data(), p.uv.size());
            }))
            return false;
        for (ComPtr<IMFMediaBuffer> b;;) {
            const Got got = take(b);
            if (got == Nothing)
                return true;
            BYTE* data = nullptr;
            DWORD n = 0;
            if (got != Sample || FAILED(b->Lock(&data, nullptr, &n)))
                return false;
            out.insert(out.end(), data, data + n);
            b->Unlock();
        }
    }
};

class Decoder : public VideoDecoder, Transform {
public:
    using Transform::Transform;
    bool open()
    {
        if (!create(kDecoder))
            return false;
        ComPtr<ICodecAPI> codec;
        ComPtr<IMFAttributes> attributes;
        if (FAILED(m_transform->QueryInterface(kCodec, reinterpret_cast<void**>(codec.GetAddressOf()))) || !set(codec.Get(), kLowLatency, 1))
            if (SUCCEEDED(m_transform->GetAttributes(&attributes)))
                attributes->SetUINT32(kLowLatency, TRUE);
        const auto in = typeOf(MFVideoFormat_H264, m_size);
        return in && SUCCEEDED(m_transform->SetInputType(0, in.Get(), 0)) && chooseOutput() && begin();
    }
    bool decode(const Bytes& frame, Picture& out, bool& got) override
    {
        if (frame.empty() || !put(DWORD(frame.size()), [&](BYTE* to) { std::memcpy(to, frame.data(), frame.size()); }))
            return false;
        for (ComPtr<IMFMediaBuffer> b;;) {
            switch (take(b)) {
            case Nothing: return true;
            case NewType:
                if (!chooseOutput())
                    return false;
                break;
            case Broken: return false;
            case Sample: {
                BYTE* data = nullptr;
                DWORD n = 0;
                if (FAILED(b->Lock(&data, nullptr, &n)))
                    return false;
                const size_t stride = size_t(m_stride), luma = stride * size_t(m_rows);
                const bool fits = out.w <= m_stride && out.h <= m_rows && n >= luma + stride * size_t(m_rows / 2);
                if (fits)
                    toPicture(data, stride, data + luma, stride, out);
                b->Unlock();
                if (!fits)
                    return false;
                got = true;
                break;
            }
            }
        }
    }

private:
    bool chooseOutput()
    {
        ComPtr<IMFMediaType> t;
        for (DWORD i = 0; SUCCEEDED(m_transform->GetOutputAvailableType(0, i, t.ReleaseAndGetAddressOf())); ++i) {
            GUID format{};
            UINT64 size = 0;
            if (FAILED(t->GetGUID(MF_MT_SUBTYPE, &format)) || format != MFVideoFormat_NV12 || FAILED(t->GetUINT64(MF_MT_FRAME_SIZE, &size)))
                continue;
            m_rows = int(size & 0xffffffff);
            UINT32 stride = 0;
            m_stride = SUCCEEDED(t->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) && int(stride) > 0 ? int(stride) : int(size >> 32);
            return SUCCEEDED(m_transform->SetOutputType(0, t.Get(), 0));
        }
        return false;
    }
    int m_stride = 0, m_rows = 0; // 16'nın katına tamamlanmış olabilir
};

} // namespace

std::unique_ptr<VideoEncoder> windowsEncoder(Size size)
{
    auto e = std::make_unique<Encoder>(size);
    return e->open() ? std::move(e) : nullptr;
}
std::unique_ptr<VideoDecoder> windowsDecoder(Size size)
{
    auto d = std::make_unique<Decoder>(size);
    return d->open() ? std::move(d) : nullptr;
}

} // namespace gardi
