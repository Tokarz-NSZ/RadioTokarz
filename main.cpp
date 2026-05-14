// ============================================================
//  Radio Tokarz 2026
//  Single-file C++23 Internet Radio Player
//  WinAPI + Direct2D GUI | FFmpeg (static) | WASAPI Shared
//  radio-browser.info Top-100 PL stations
// ============================================================

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define UNICODE
#define _UNICODE

// ── Windows / COM ───────────────────────────────────────────
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <shellapi.h>

// ── Direct2D / DirectWrite / WIC ────────────────────────────
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wincodec.h>
#pragma comment(lib, "windowscodecs.lib")

// ── WASAPI ──────────────────────────────────────────────────
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <functiondiscoverykeys_devpkey.h>

// ── STL ─────────────────────────────────────────────────────
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <format>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <map>
#include <algorithm>
#include <cmath>
#include <cassert>
#include <memory>
#include <span>
#include <optional>
#include <functional>

// ── WinHTTP (for radio-browser.info + stream) ───────────────
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")

// ── FFmpeg (static) ─────────────────────────────────────────
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}
#pragma comment(lib, "avcodec.lib")
#pragma comment(lib, "avformat.lib")
#pragma comment(lib, "avutil.lib")
#pragma comment(lib, "swresample.lib")

// ── Link libs ───────────────────────────────────────────────
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "winmm.lib")

// ── Resource IDs ────────────────────────────────────────────
#define IDI_RADIO   101
#define IDC_COMBO   201
#define IDC_BTN     202
#define IDC_SLIDER  203
#define WM_STATIONS_LOADED  (WM_USER + 1)
#define WM_STATUS_UPDATE    (WM_USER + 2)
#define WM_META_UPDATE      (WM_USER + 3)
#define WM_COVER_READY      (WM_USER + 4)  // lParam = ptr do std::vector<BYTE> z danymi obrazka
#define WM_LOGO_READY       (WM_USER + 5)  // lParam = ptr do std::vector<BYTE> z logo stacji

// ============================================================
//  Constants & Config
// ============================================================
static constexpr int   WIN_W         = 480;
static constexpr int   WIN_H         = 270;
static constexpr int   RENDER_FPS    = 60;
static constexpr int   BUFFER_SEC    = 3;
static constexpr int   MAX_STATIONS  = 300;
static constexpr float METER_SMOOTH  = 0.15f;   // 0=instant 1=frozen
static constexpr float PEAK_DECAY    = 0.005f;
static constexpr float COVER_SIZE    = 118.f;   // kwadrat okładki albumu (px)

static const wchar_t* WINDOW_CLASS = L"RadioTokarzWnd";
static const wchar_t* WINDOW_TITLE = L"Radio Tokarz 2026";

// ── Dark-mode detection ──────────────────────────────────────
using ShouldAppsUseDarkMode_t = BOOL(WINAPI*)();
static ShouldAppsUseDarkMode_t pfnShouldAppsUseDarkMode = nullptr;

static bool IsDarkMode() {
    if (pfnShouldAppsUseDarkMode) return pfnShouldAppsUseDarkMode();
    // Fallback via registry
    DWORD val = 1; DWORD sz = sizeof(val);
    RegGetValueW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &val, &sz);
    return (val == 0);
}

// ============================================================
//  Station
// ============================================================
struct Station {
    std::wstring name;
    std::wstring url;
    std::wstring codec;
    int          bitrate  = 0;
    std::wstring logoUrl;  // URL do logo stacji (opcjonalny); jeśli pusty — próbuje favicon
};

// Fallback built-in stations (used when radio-browser.info unreachable)
static const std::vector<Station> FALLBACK_STATIONS = {
    { L"Eska Rock",           L"https://www.eskarock.pl/data/sites/4/eska-rock.pls", L"MP3", 128, L"" },
    { L"Eska",                L"https://listen.radioapi.eu/eska/mp3/icecast.audio",  L"MP3", 128, L"" },
    { L"RMF FM",              L"https://rs101-krk.rmfstream.pl/RMFFM48",              L"MP3", 128, L"" },
    { L"RMF MAXXX",           L"https://rs201-krk.rmfstream.pl/RMFMAXXX48",           L"MP3", 128, L"" },
    { L"Radio ZET",           L"https://n-22-19.dcs.redcdn.pl/sc/o2/Eurozet/live/audio.livx", L"AAC", 128, L"" },
    { L"Antyradio",           L"https://an.cdn.eurozet.pl/ant-web.mp3",               L"MP3", 128, L"" },
    { L"Radio Nowy Swiat",    L"https://stream.rcs.revma.com/ypqpn0xkp3zuv",          L"AAC", 128, L"" },
    { L"Meloradio",           L"https://n-22-20.dcs.redcdn.pl/sc/o2/Eurozet/live/meloradio.livx", L"AAC", 96, L"" },
    { L"Radio Zlote Przeboje",L"https://n-22-17.dcs.redcdn.pl/sc/o2/Eurozet/live/zlote.livx",     L"AAC", 96, L"" },
    { L"Radio Kampus",        L"https://stream5.nadaje.com:9105/;",                   L"MP3", 128, L"" },
};

// ============================================================
//  Player status
// ============================================================
enum class PlayerStatus { Stop, Buffering, Online, Offline };

static std::wstring StatusText(PlayerStatus s) {
    switch (s) {
    case PlayerStatus::Stop:      return L"online";
    case PlayerStatus::Buffering: return L"buforowanie";
    case PlayerStatus::Online:    return L"odtwarzanie";
    case PlayerStatus::Offline:   return L"offline";
    }
    return L"";
}

// ============================================================
//  Shared state (thread-safe)
// ============================================================
struct SharedState {
    std::mutex              mtx;
    std::condition_variable cv;

    // stations
    std::vector<Station>    stations;
    bool                    stationsReady = false;

    // playback control
    std::atomic<bool>       playing      { false };
    std::atomic<bool>       stopRequested{ false };
    std::atomic<float>      volume       { 1.0f };   // 0..1

    // status
    std::atomic<PlayerStatus> status     { PlayerStatus::Stop };

    // current station index
    std::atomic<int>        stationIdx   { 0 };

    // metadata (protected by mtx)
    std::wstring            metaTitle;   // pełny StreamTitle
    std::wstring            metaFull;    // icy-name (nazwa stacji)
    std::wstring            metaArtist;  // autor (przed " - ")
    std::wstring            metaTrack;   // tytuł (po " - ")
    std::wstring            codecName;
    int                     sampleRate   = 0;
    int                     bitrate      = 0;
    bool                    stereo       = true;

    // VU meters (atomic float pairs)
    std::atomic<float>      vuL{ 0.f }, vuR{ 0.f };
    std::atomic<float>      peakL{ 0.f }, peakR{ 0.f };
};

static SharedState g_state;
static HWND        g_hwnd = nullptr;

// ============================================================
//  Simple JSON value extractor (no external lib)
// ============================================================
static std::string JsonGetStr(const std::string& json, const std::string& key) {
    auto pos = json.find('"' + key + '"');
    if (pos == std::string::npos) return {};
    pos = json.find(':', pos);
    if (pos == std::string::npos) return {};
    pos = json.find('"', pos);
    if (pos == std::string::npos) return {};
    auto end = json.find('"', pos + 1);
    if (end == std::string::npos) return {};
    return json.substr(pos + 1, end - pos - 1);
}

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(len - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), len);
    return w;
}

// ============================================================
//  Thread: Station loader (radio-browser.info)
// ============================================================
static void StationLoaderThread(HWND hwnd) {
    std::vector<Station> loaded;
    try {

    HINTERNET hSession = WinHttpOpen(L"RadioTokarz/2026",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);

    if (hSession) {
        HINTERNET hConnect = WinHttpConnect(hSession,
            L"de1.api.radio-browser.info", INTERNET_DEFAULT_HTTPS_PORT, 0);

        if (hConnect) {
            auto apiPath = std::format(
                L"/json/stations/bycountrycodeexact/PL?order=clickcount&reverse=true&limit={}&hidebroken=true",
                MAX_STATIONS);
            HINTERNET hRequest = WinHttpOpenRequest(hConnect,
                L"GET",
                apiPath.c_str(),
                nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                WINHTTP_FLAG_SECURE);

            if (hRequest) {
                WinHttpAddRequestHeaders(hRequest,
                    L"Accept: application/json", -1L,
                    WINHTTP_ADDREQ_FLAG_ADD);

                if (WinHttpSendRequest(hRequest,
                    WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                    WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                    WinHttpReceiveResponse(hRequest, nullptr))
                {
                    std::string body;
                    DWORD avail = 0;
                    while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
                        std::string chunk(avail, '\0');
                        DWORD read = 0;
                        WinHttpReadData(hRequest, chunk.data(), avail, &read);
                        body.append(chunk.data(), read);
                    }

                    // Parse JSON array manually (each station is {...})
                    size_t pos = 0;
                    while ((pos = body.find('{', pos)) != std::string::npos) {
                        auto end = body.find('}', pos);
                        if (end == std::string::npos) break;
                        std::string obj = body.substr(pos, end - pos + 1);
                        pos = end + 1;

                        std::string name    = JsonGetStr(obj, "name");
                        std::string url     = JsonGetStr(obj, "url_resolved");
                        if (url.empty()) url = JsonGetStr(obj, "url");
                        std::string codec   = JsonGetStr(obj, "codec");
                        std::string bitStr  = JsonGetStr(obj, "bitrate");

                        if (name.empty() || url.empty()) continue;

                        Station st;
                        st.name    = Utf8ToWide(name);
                        st.url     = Utf8ToWide(url);
                        st.codec   = Utf8ToWide(codec);
                        st.bitrate = 0;
                        if (!bitStr.empty()) {
                            try { st.bitrate = std::stoi(bitStr); } catch (...) {}
                        }
                        loaded.push_back(std::move(st));
                    }
                }
                WinHttpCloseHandle(hRequest);
            }
            WinHttpCloseHandle(hConnect);
        }
        WinHttpCloseHandle(hSession);
    }

    } catch (...) {}

    // Use fallback if nothing loaded
    if (loaded.empty()) {
        loaded = FALLBACK_STATIONS;
    }

    // Put Eska Rock first if present
    auto it = std::find_if(loaded.begin(), loaded.end(),
        [](const Station& s) {
            std::wstring lower = s.name;
            std::transform(lower.begin(), lower.end(), lower.begin(), ::towlower);
            return lower.find(L"eska rock") != std::wstring::npos;
        });
    if (it != loaded.end() && it != loaded.begin()) {
        std::rotate(loaded.begin(), it, it + 1);
    }

    {
        std::lock_guard lk(g_state.mtx);
        g_state.stations      = std::move(loaded);
        g_state.stationsReady = true;
    }

    PostMessage(hwnd, WM_STATIONS_LOADED, 0, 0);
}

// ============================================================
//  WASAPI output helper
// ============================================================
class WasapiOutput {
public:
    ~WasapiOutput() { Close(); }

    bool Open(int sampleRate, int channels) {
        Close();
        HRESULT hr;

        IMMDeviceEnumerator* pEnum = nullptr;
        hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
            CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&pEnum);
        if (FAILED(hr)) return false;

        IMMDevice* pDevice = nullptr;
        hr = pEnum->GetDefaultAudioEndpoint(eRender, eConsole, &pDevice);
        pEnum->Release();
        if (FAILED(hr)) return false;

        hr = pDevice->Activate(__uuidof(IAudioClient),
            CLSCTX_ALL, nullptr, (void**)&m_client);
        pDevice->Release();
        if (FAILED(hr)) return false;

        WAVEFORMATEX fmt{};
        fmt.wFormatTag      = WAVE_FORMAT_PCM;
        fmt.nChannels       = (WORD)channels;
        fmt.nSamplesPerSec  = sampleRate;
        fmt.wBitsPerSample  = 16;
        fmt.nBlockAlign     = fmt.nChannels * fmt.wBitsPerSample / 8;
        fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;

        hr = m_client->Initialize(AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
            20000000LL, 0, &fmt, nullptr);   // 2s buffer
        if (FAILED(hr)) { m_client->Release(); m_client = nullptr; return false; }

        hr = m_client->GetService(__uuidof(IAudioRenderClient),
            (void**)&m_render);
        if (FAILED(hr)) { m_client->Release(); m_client = nullptr; return false; }

        m_client->GetBufferSize(&m_bufferFrames);
        m_sampleRate  = sampleRate;
        m_channels    = channels;
        m_client->Start();
        return true;
    }

    void Write(const int16_t* pcm, int frames) {
        if (!m_render || !m_client) return;
        UINT32 padding = 0;
        m_client->GetCurrentPadding(&padding);
        UINT32 avail = m_bufferFrames - padding;
        if ((UINT32)frames > avail) frames = (int)avail;
        if (frames <= 0) return;

        BYTE* buf = nullptr;
        if (SUCCEEDED(m_render->GetBuffer(frames, &buf))) {
            memcpy(buf, pcm, frames * m_channels * sizeof(int16_t));
            m_render->ReleaseBuffer(frames, 0);
        }
    }

    void Close() {
        if (m_client) { m_client->Stop(); }
        if (m_render) { m_render->Release(); m_render = nullptr; }
        if (m_client) { m_client->Release(); m_client = nullptr; }
    }

    int m_sampleRate  = 0;
    int m_channels    = 0;
private:
    IAudioClient*       m_client  = nullptr;
    IAudioRenderClient* m_render  = nullptr;
    UINT32              m_bufferFrames = 0;
};

// ============================================================
//  Thread: Playback (FFmpeg decode + WASAPI)
// ============================================================
static void PlaybackThread() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    try {
    while (true) {
        while (!g_state.playing.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (g_state.stopRequested.load()) {
                CoUninitialize();
                return;
            }
        }

        g_state.status = PlayerStatus::Buffering;
        PostMessage(g_hwnd, WM_STATUS_UPDATE, 0, 0);

        // Get current station URL
        std::wstring wUrl;
        {
            std::lock_guard lk(g_state.mtx);
            if (!g_state.stationsReady || g_state.stations.empty()) {
                g_state.playing = false;
                g_state.status  = PlayerStatus::Offline;
                PostMessage(g_hwnd, WM_STATUS_UPDATE, 0, 0);
                continue;
            }
            int idx = g_state.stationIdx.load();
            idx = std::clamp(idx, 0, (int)g_state.stations.size() - 1);
            wUrl = g_state.stations[idx].url;
        }

        // Convert URL to UTF-8
        int len = WideCharToMultiByte(CP_UTF8, 0, wUrl.c_str(), -1, nullptr, 0, nullptr, nullptr);
        std::string url(len - 1, '\0');
        WideCharToMultiByte(CP_UTF8, 0, wUrl.c_str(), -1, url.data(), len, nullptr, nullptr);

        // ── FFmpeg open ──────────────────────────────────────
        AVFormatContext* fmtCtx = avformat_alloc_context();
        // Set timeout options
        AVDictionary* opts = nullptr;
        av_dict_set(&opts, "timeout",       "5000000", 0);  // 5s
        av_dict_set(&opts, "reconnect",     "1",       0);
        av_dict_set(&opts, "reconnect_streamed", "1",  0);
        av_dict_set(&opts, "reconnect_delay_max", "5", 0);
        av_dict_set(&opts, "icy",           "1",       0);  // ICY metadata
        av_dict_set(&opts, "user_agent",    "RadioTokarz/2026", 0);

        int ret = avformat_open_input(&fmtCtx, url.c_str(), nullptr, &opts);
        av_dict_free(&opts);

        if (ret < 0) {
            avformat_free_context(fmtCtx);
            g_state.status = PlayerStatus::Offline;
            PostMessage(g_hwnd, WM_STATUS_UPDATE, 0, 0);
            // Auto-reconnect after 3s if still playing
            for (int i = 0; i < 30 && g_state.playing.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        avformat_find_stream_info(fmtCtx, nullptr);

        // Find audio stream
        int audioStream = -1;
        for (unsigned i = 0; i < fmtCtx->nb_streams; ++i) {
            if (fmtCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
                audioStream = (int)i;
                break;
            }
        }
        if (audioStream < 0) {
            avformat_close_input(&fmtCtx);
            g_state.status = PlayerStatus::Offline;
            PostMessage(g_hwnd, WM_STATUS_UPDATE, 0, 0);
            for (int i = 0; i < 30 && g_state.playing.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        AVCodecParameters* codecPar = fmtCtx->streams[audioStream]->codecpar;
        const AVCodec*     codec    = avcodec_find_decoder(codecPar->codec_id);
        AVCodecContext*    codecCtx = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(codecCtx, codecPar);
        avcodec_open2(codecCtx, codec, nullptr);

        // Update metadata
        {
            std::lock_guard lk(g_state.mtx);
            g_state.codecName   = codec ? Utf8ToWide(avcodec_get_name(codecPar->codec_id)) : L"?";
            g_state.sampleRate  = codecPar->sample_rate;
            g_state.bitrate     = codecPar->bit_rate > 0 ? (int)(codecPar->bit_rate / 1000) : 0;
            g_state.stereo      = (codecPar->ch_layout.nb_channels >= 2);
            // Reset ICY meta — nowy strumień zaczyna bez danych poprzedniej stacji
            g_state.metaTitle.clear();
            g_state.metaArtist.clear();
            g_state.metaTrack.clear();
        }
        PostMessage(g_hwnd, WM_META_UPDATE, 0, 0);

        // ── Resample to s16 stereo ───────────────────────────
        SwrContext* swr = nullptr;
        AVChannelLayout stereoLayout = AV_CHANNEL_LAYOUT_STEREO;
        swr_alloc_set_opts2(&swr,
            &stereoLayout,         AV_SAMPLE_FMT_S16, 44100,
            &codecCtx->ch_layout,  codecCtx->sample_fmt, codecCtx->sample_rate,
            0, nullptr);
        swr_init(swr);

        WasapiOutput wasapi;
        wasapi.Open(44100, 2);

        // ── Buffer accumulation before playback ─────────────
        // Collect ~BUFFER_SEC seconds of decoded PCM
        std::deque<std::vector<int16_t>> pcmQueue;
        int64_t totalFramesBuffered = 0;
        int64_t framesNeeded = 44100 * BUFFER_SEC;
        bool started = false;

        AVPacket* pkt   = av_packet_alloc();
        AVFrame*  frame = av_frame_alloc();

        // VU smoothing state
        float vuLsmooth = 0.f, vuRsmooth = 0.f;
        float peakLhold = 0.f, peakRhold = 0.f;
        int64_t meterDelayFrames = 44100 * 2; // opóźnienie metra = rozmiar bufora WASAPI (2s)

        while (g_state.playing.load() && !g_state.stopRequested.load()) {
            // Check for station change
            {
                std::lock_guard lk(g_state.mtx);
                int idx = g_state.stationIdx.load();
                // If station URL changed, break and restart
                if (!g_state.stations.empty()) {
                    idx = std::clamp(idx, 0, (int)g_state.stations.size() - 1);
                    std::wstring cur = g_state.stations[idx].url;
                    if (cur != wUrl) {
                        g_state.metaTitle.clear();
                        g_state.metaArtist.clear();
                        g_state.metaTrack.clear();
                        break;
                    }
                }
            }

            ret = av_read_frame(fmtCtx, pkt);
            if (ret == AVERROR_EOF || ret == AVERROR(ECONNRESET)) {
                break;
            }
            if (ret < 0) {
                av_packet_unref(pkt);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }

            // ── ICY Metadata — czytaj po każdym pakiecie ────
            // FFmpeg aktualizuje metadata strumienia w trakcie odtwarzania
            {
                // Próbuj z fmtCtx->metadata
                AVDictionaryEntry* e = nullptr;
                std::string icyStr;

                // Klucze ICY jakie FFmpeg może ustawić
                const char* keys[] = {
                    "StreamTitle", "icy-title", "Title",
                    "StreamUrl",   "icy-url",   nullptr
                };
                for (int k = 0; keys[k]; ++k) {
                    e = av_dict_get(fmtCtx->metadata, keys[k], nullptr, 0);
                    if (e && e->value && e->value[0]) { icyStr = e->value; break; }
                }

                // Jeśli nie ma w fmtCtx — szukaj w metadata strumienia audio
                if (icyStr.empty() && audioStream >= 0) {
                    for (int k = 0; keys[k]; ++k) {
                        e = av_dict_get(
                            fmtCtx->streams[audioStream]->metadata,
                            keys[k], nullptr, 0);
                        if (e && e->value && e->value[0]) { icyStr = e->value; break; }
                    }
                }

                if (!icyStr.empty()) {
                    std::wstring full = Utf8ToWide(icyStr);
                    std::lock_guard lk(g_state.mtx);
                    if (full != g_state.metaTitle) {
                        g_state.metaTitle = full;
                        auto pos = full.find(L" - ");
                        if (pos != std::wstring::npos) {
                            g_state.metaArtist = full.substr(0, pos);
                            g_state.metaTrack  = full.substr(pos + 3);
                        } else {
                            g_state.metaArtist = L"";
                            g_state.metaTrack  = full;
                        }
                        PostMessage(g_hwnd, WM_META_UPDATE, 0, 0);
                    }
                }

                // icy-name → nazwa stacji ze strumienia
                e = av_dict_get(fmtCtx->metadata, "icy-name", nullptr, 0);
                if (!e) e = av_dict_get(fmtCtx->metadata, "IcyName", nullptr, 0);
                if (e && e->value && e->value[0]) {
                    std::lock_guard lk(g_state.mtx);
                    g_state.metaFull = Utf8ToWide(std::string(e->value));
                }
            }

            if (pkt->stream_index != audioStream) {
                av_packet_unref(pkt);
                continue;
            }

            avcodec_send_packet(codecCtx, pkt);
            av_packet_unref(pkt);

            while (avcodec_receive_frame(codecCtx, frame) == 0) {
                // Resample
                int outSamples = swr_get_out_samples(swr, frame->nb_samples);
                std::vector<int16_t> pcm(outSamples * 2);
                uint8_t* outBuf = reinterpret_cast<uint8_t*>(pcm.data());
                int got = swr_convert(swr,
                    &outBuf, outSamples,
                    (const uint8_t**)frame->data, frame->nb_samples);
                if (got > 0) {
                    pcm.resize(got * 2);
                    totalFramesBuffered += got;

                    if (!started && totalFramesBuffered >= framesNeeded) {
                        started = true;
                        g_state.status = PlayerStatus::Online;
                        PostMessage(g_hwnd, WM_STATUS_UPDATE, 0, 0);
                    }

                    if (started) {
                        // Apply volume
                        float vol = g_state.volume.load();
                        for (auto& s : pcm)
                            s = (int16_t)std::clamp((float)s * vol, -32768.f, 32767.f);

                        // VU meters — opóźniony start synchronizowany z buforem WASAPI
                        if (meterDelayFrames > 0) {
                            meterDelayFrames -= got;
                        } else {
                            float peakL = 0.f, peakR = 0.f;
                            for (int i = 0; i < got; ++i) {
                                float l = std::abs((float)pcm[i * 2    ] / 32768.f);
                                float r = std::abs((float)pcm[i * 2 + 1] / 32768.f);
                                if (l > peakL) peakL = l;
                                if (r > peakR) peakR = r;
                            }
                            vuLsmooth = vuLsmooth * METER_SMOOTH + peakL * (1.f - METER_SMOOTH);
                            vuRsmooth = vuRsmooth * METER_SMOOTH + peakR * (1.f - METER_SMOOTH);
                            if (peakL > peakLhold) peakLhold = peakL; else peakLhold -= PEAK_DECAY;
                            if (peakR > peakRhold) peakRhold = peakR; else peakRhold -= PEAK_DECAY;
                            peakLhold = std::max(0.f, peakLhold);
                            peakRhold = std::max(0.f, peakRhold);
                            g_state.vuL   = vuLsmooth;
                            g_state.vuR   = vuRsmooth;
                            g_state.peakL = peakLhold;
                            g_state.peakR = peakRhold;
                        }

                        wasapi.Write(pcm.data(), got);
                    } else {
                        pcmQueue.push_back(std::move(pcm));
                    }
                }
                av_frame_unref(frame);
            }

            // Drain queue once started
            if (started && !pcmQueue.empty()) {
                for (auto& chunk : pcmQueue) {
                    float vol = g_state.volume.load();
                    for (auto& s : chunk)
                        s = (int16_t)std::clamp((float)s * vol, -32768.f, 32767.f);
                    wasapi.Write(chunk.data(), (int)(chunk.size() / 2));
                }
                pcmQueue.clear();
            }
        }

        // Cleanup
        av_packet_free(&pkt);
        av_frame_free(&frame);
        swr_free(&swr);
        avcodec_free_context(&codecCtx);
        avformat_close_input(&fmtCtx);
        wasapi.Close();

        // Reset VU
        g_state.vuL = g_state.vuR = 0.f;
        g_state.peakL = g_state.peakR = 0.f;

        if (!g_state.playing.load()) {
            g_state.status = PlayerStatus::Stop;
            PostMessage(g_hwnd, WM_STATUS_UPDATE, 0, 0);
        }
    }
    } catch (...) {
        // Nieoczekiwany wyjątek — ustaw offline i zakończ wątek
        g_state.playing = false;
        g_state.status  = PlayerStatus::Offline;
        if (g_hwnd) PostMessage(g_hwnd, WM_STATUS_UPDATE, 0, 0);
    }
    CoUninitialize();
}

// ============================================================
//  Thread: Online checker (default station at start)
// ============================================================
static void OnlineCheckerThread(HWND hwnd) {
    try {
        std::this_thread::sleep_for(std::chrono::milliseconds(800));

        std::wstring wUrl;
        {
            std::lock_guard lk(g_state.mtx);
            if (g_state.stations.empty()) return;
            wUrl = g_state.stations[0].url;
        }
        if (wUrl.empty()) return;

        bool online = false;
        HINTERNET hSess = WinHttpOpen(L"RadioTokarz/2026 checker",
            WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
        if (hSess) {
            DWORD dwTimeout = 3000;
            WinHttpSetOption(hSess, WINHTTP_OPTION_CONNECT_TIMEOUT, &dwTimeout, sizeof(dwTimeout));
            online = true;
            WinHttpCloseHandle(hSess);
        }

        if (!g_state.playing.load()) {
            g_state.status = online ? PlayerStatus::Stop : PlayerStatus::Offline;
            PostMessage(hwnd, WM_STATUS_UPDATE, 0, 0);
        }
    } catch (...) {
        // Nie crashuj aplikacji z powodu błędu sieciowego
    }
}

// ============================================================
//  Direct2D Renderer
// ============================================================
struct Theme {
    D2D1_COLOR_F bg;
    D2D1_COLOR_F panel;
    D2D1_COLOR_F text;
    D2D1_COLOR_F textDim;
    D2D1_COLOR_F accent;
    D2D1_COLOR_F border;
    D2D1_COLOR_F meterBg;
    D2D1_COLOR_F meterFg;
    D2D1_COLOR_F sliderTrack;
    D2D1_COLOR_F sliderThumb;
    D2D1_COLOR_F btnBg;
};

static Theme DarkTheme() {
    return {
        .bg          = {0.11f, 0.11f, 0.13f, 1.f},
        .panel       = {0.16f, 0.16f, 0.18f, 1.f},
        .text        = {0.95f, 0.95f, 0.95f, 1.f},
        .textDim     = {0.55f, 0.55f, 0.58f, 1.f},
        .accent      = {0.20f, 0.60f, 1.00f, 1.f},
        .border      = {0.25f, 0.25f, 0.28f, 1.f},
        .meterBg     = {0.20f, 0.20f, 0.22f, 1.f},
        .meterFg     = {0.20f, 0.60f, 1.00f, 1.f},
        .sliderTrack = {0.22f, 0.22f, 0.25f, 1.f},
        .sliderThumb = {0.20f, 0.60f, 1.00f, 1.f},
        .btnBg       = {0.22f, 0.22f, 0.26f, 1.f},
    };
}

static Theme LightTheme() {
    return {
        .bg          = {0.94f, 0.94f, 0.96f, 1.f},
        .panel       = {1.00f, 1.00f, 1.00f, 1.f},
        .text        = {0.08f, 0.08f, 0.10f, 1.f},
        .textDim     = {0.45f, 0.45f, 0.48f, 1.f},
        .accent      = {0.05f, 0.45f, 0.90f, 1.f},
        .border      = {0.75f, 0.75f, 0.78f, 1.f},
        .meterBg     = {0.82f, 0.84f, 0.86f, 1.f},
        .meterFg     = {0.05f, 0.45f, 0.90f, 1.f},
        .sliderTrack = {0.80f, 0.80f, 0.84f, 1.f},
        .sliderThumb = {0.05f, 0.45f, 0.90f, 1.f},
        .btnBg       = {0.85f, 0.85f, 0.90f, 1.f},
    };
}

// ── ID zasobu czcionki DSEG7 (musi zgadzać się z resources.rc) ──────────────
#define IDR_FONT_DSEG7  201

// ============================================================
//  DirectWrite — ładowanie czcionki z pamięci (bez plików tymczas.)
//  Implementacja 3 interfejsów COM wymaganych przez DWrite:
//    MemFontFileStream     — strumień danych czcionki
//    MemFontFileLoader     — tworzy strumienie dla DWrite
//    MemFontCollLoader     — tworzy kolekcję z jednego pliku w RAM
// ============================================================

// ── Strumień: dostarcza bajty czcionki z bufora w pamięci ────────────────────
class MemFontFileStream : public IDWriteFontFileStream {
    const void* m_data;
    UINT64      m_size;
    LONG        m_ref = 1;
public:
    MemFontFileStream(const void* data, UINT64 size)
        : m_data(data), m_size(size) {}

    // IUnknown
    ULONG STDMETHODCALLTYPE AddRef()  override { return InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontFileStream))
            { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }

    // IDWriteFontFileStream
    HRESULT STDMETHODCALLTYPE ReadFileFragment(
        const void** fragment, UINT64 offset, UINT64 size,
        void** ctx) override
    {
        if (offset + size > m_size) return E_FAIL;
        *fragment = static_cast<const BYTE*>(m_data) + offset;
        *ctx = nullptr;
        return S_OK;
    }
    void STDMETHODCALLTYPE ReleaseFileFragment(void*) override {}
    HRESULT STDMETHODCALLTYPE GetFileSize(UINT64* size) override
        { *size = m_size; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetLastWriteTime(UINT64* t) override
        { *t = 0; return E_NOTIMPL; }
};

// ── Loader pliku: tworzy MemFontFileStream na żądanie DWrite ─────────────────
class MemFontFileLoader : public IDWriteFontFileLoader {
    const void* m_data;
    UINT64      m_size;
    LONG        m_ref = 1;
public:
    MemFontFileLoader(const void* data, UINT64 size)
        : m_data(data), m_size(size) {}

    ULONG STDMETHODCALLTYPE AddRef()  override { return InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontFileLoader))
            { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE CreateStreamFromKey(
        const void*, UINT32, IDWriteFontFileStream** stream) override
    {
        *stream = new MemFontFileStream(m_data, m_size);
        return S_OK;
    }
};

// ── Enumerator: iteruje po jednym pliku czcionki ─────────────────────────────
class MemFontFileEnumerator : public IDWriteFontFileEnumerator {
    IDWriteFactory*     m_factory;
    MemFontFileLoader*  m_loader;
    IDWriteFontFile*    m_file   = nullptr;
    bool                m_done  = false;
    LONG                m_ref   = 1;
public:
    MemFontFileEnumerator(IDWriteFactory* f, MemFontFileLoader* l)
        : m_factory(f), m_loader(l) { m_factory->AddRef(); m_loader->AddRef(); }
    ~MemFontFileEnumerator() {
        if (m_file)    m_file->Release();
        if (m_loader)  m_loader->Release();
        if (m_factory) m_factory->Release();
    }

    ULONG STDMETHODCALLTYPE AddRef()  override { return InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontFileEnumerator))
            { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE MoveNext(BOOL* hasFile) override {
        if (m_done) { *hasFile = FALSE; return S_OK; }
        m_done = true;
        // Klucz może być dowolny — używamy wskaźnika loadera jako unikalnego ID
        HRESULT hr = m_factory->CreateCustomFontFileReference(
            &m_loader, sizeof(m_loader), m_loader, &m_file);
        *hasFile = SUCCEEDED(hr) ? TRUE : FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentFontFile(IDWriteFontFile** file) override {
        if (!m_file) return E_FAIL;
        *file = m_file; m_file->AddRef(); return S_OK;
    }
};

// ── Loader kolekcji: tworzony raz, rejestrowany w IDWriteFactory ─────────────
class MemFontCollLoader : public IDWriteFontCollectionLoader {
    const void* m_data;
    UINT64      m_size;
    LONG        m_ref = 1;
public:
    MemFontCollLoader(const void* data, UINT64 size)
        : m_data(data), m_size(size) {}

    ULONG STDMETHODCALLTYPE AddRef()  override { return InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontCollectionLoader))
            { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE CreateEnumeratorFromKey(
        IDWriteFactory* factory, const void*, UINT32,
        IDWriteFontFileEnumerator** enumerator) override
    {
        auto* loader = new MemFontFileLoader(m_data, m_size);
        HRESULT hr = factory->RegisterFontFileLoader(loader);
        if (FAILED(hr) && hr != DWRITE_E_ALREADYREGISTERED)
            { loader->Release(); return hr; }
        *enumerator = new MemFontFileEnumerator(factory, loader);
        loader->Release();
        return S_OK;
    }
};

// ============================================================
//  Application window state
// ============================================================
struct AppWindow {
    // D2D
    ID2D1Factory*           d2dFactory   = nullptr;
    ID2D1HwndRenderTarget*  rt           = nullptr;
    IDWriteFactory*         dwFactory    = nullptr;
    IDWriteTextFormat*      fntTitle     = nullptr;
    IDWriteTextFormat*      fntMedium    = nullptr;
    IDWriteTextFormat*      fntSmall     = nullptr;
    IDWriteTextFormat*      fntClock     = nullptr;
    IDWriteTextFormat*      fntDate      = nullptr;
    IDWriteTextFormat*      fntMetaArtist= nullptr;
    IDWriteTextFormat*      fntMetaTrack = nullptr;
    // Kolekcja czcionki DSEG7 załadowanej z zasobu (DirectWrite native)
    IDWriteFontCollection*  fontCollDSEG  = nullptr;
    MemFontCollLoader*      fontLoaderDSEG = nullptr;

    // Brushes (recreated per frame colour)
    ID2D1SolidColorBrush*   brush        = nullptr;

    // Slider drag
    bool    sliderDragging = false;
    float   sliderVal      = 1.0f;

    // Slider position/size (set during render, used for hit testing)
    float   sliderX        = 0.f;
    float   sliderY        = 0.f;
    float   sliderW        = 0.f;
    float   sliderH        = 4.f;

    // ── D2D Dropdown (replaces native combo) ─────────────────
    bool    dropOpen       = false;   // czy lista rozwinięta
    int     dropHover      = -1;      // podświetlony element
    int     dropScroll     = 0;       // pierwsza widoczna pozycja
    static constexpr int DROP_VISIBLE = 8;
    static constexpr float DROP_X      = 10.f;
    static constexpr float DROP_Y      = 6.f;
    static constexpr float DROP_W      = 220.f;
    static constexpr float DROP_H      = 24.f;
    static constexpr float DROP_ITEM_H = 22.f;

    // Stations loaded
    bool    stationsPopulated = false;

    // Buffering countdown
    ULONGLONG bufferStartMs = 0;

    // Dark mode cached
    bool    darkMode = false;

    // Button hover
    bool    btnHover     = false;
    RECT    btnRect      = {};

    // Nav buttons (prev/next station)
    bool    btnPrevHover = false;
    bool    btnNextHover = false;
    RECT    btnPrevRect  = {};
    RECT    btnNextRect  = {};

    // Dropdown hit-test rects (plain floats zamiast D2D1_RectF)
    float dropRectL=0,dropRectT=0,dropRectR=0,dropRectB=0;
    float dropListL=0,dropListT=0,dropListR=0,dropListB=0;

    // Dropdown scrollbar drag
    bool  dropSbDragging  = false;
    float dropSbDragOriginY = 0.f;  // Y myszy w momencie kliknięcia
    int   dropSbDragOriginScroll = 0;

    // Dropdown search/filter
    std::wstring     dropFilter;
    std::vector<int> dropFiltered;
    bool             dropCursorVisible = true;

    // ── Cover art ────────────────────────────────────────────
    IWICImagingFactory*  wicFactory   = nullptr;
    ID2D1Bitmap*         coverBitmap  = nullptr;

    // Logo stacji — wyświetlane gdy brak okładki albumu
    ID2D1Bitmap*         logoBitmap   = nullptr;   // aktualnie wyświetlane logo
    std::atomic<uint32_t> logoToken   { 0 };       // anulowanie przestarzałych wątków
    int                  logoStationIdx = -1;       // dla której stacji jest logoBitmap
    // Cache: indeks stacji → bajty obrazka (pobrane raz, trzymane w pamięci)
    std::map<int, std::vector<BYTE>> logoCache;
    std::mutex           logoCacheMtx;
    std::atomic<uint32_t> coverToken  = 0;   // inkrementowany przy każdej zmianie utworu

    // Dekoduje surowe bajty JPEG/PNG → ID2D1Bitmap (wywołać z wątku UI po odebraniu WM_COVER_READY)
    ID2D1Bitmap* DecodeCoverBitmap(const std::vector<BYTE>& data)
    {
        if (!wicFactory || !rt || data.empty()) return nullptr;

        IWICStream* stream = nullptr;
        if (FAILED(wicFactory->CreateStream(&stream))) return nullptr;
        stream->InitializeFromMemory(
            const_cast<BYTE*>(data.data()), (DWORD)data.size());

        IWICBitmapDecoder* decoder = nullptr;
        wicFactory->CreateDecoderFromStream(stream, nullptr,
            WICDecodeMetadataCacheOnLoad, &decoder);
        stream->Release();
        if (!decoder) return nullptr;

        IWICBitmapFrameDecode* frame = nullptr;
        decoder->GetFrame(0, &frame);
        decoder->Release();
        if (!frame) return nullptr;

        IWICFormatConverter* conv = nullptr;
        wicFactory->CreateFormatConverter(&conv);
        conv->Initialize(frame, GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0.0,
            WICBitmapPaletteTypeCustom);
        frame->Release();

        ID2D1Bitmap* bmp = nullptr;
        rt->CreateBitmapFromWicBitmap(conv, nullptr, &bmp);
        conv->Release();
        return bmp;
    }

    // ════════════════════════════════════════════════════════════════════════
    //  FetchLogoAsync — pobiera logo stacji gdy brak okładki albumu
    //  Kolejność: 1. logoUrl z definicji stacji  2. favicon ze strony stacji
    //  Wynik cachowany — dana stacja pobierana tylko raz przez cały czas działania
    // ════════════════════════════════════════════════════════════════════════
    void FetchLogoAsync(HWND hwnd, int stationIdx)
    {
        // Sprawdź cache — jeśli już pobrane, zdekoduj od razu
        {
            std::lock_guard lk(logoCacheMtx);
            auto it = logoCache.find(stationIdx);
            if (it != logoCache.end()) {
                // Dane w cache — dekoduj i wyślij do UI bezpośrednio
                auto* data = new std::vector<BYTE>(it->second);
                uint32_t tok = ++logoToken;
                PostMessage(hwnd, WM_LOGO_READY,
                    (WPARAM)((uint64_t)tok | ((uint64_t)stationIdx << 32)),
                    (LPARAM)data);
                return;
            }
        }

        uint32_t myToken = ++logoToken;

        std::thread([hwnd, stationIdx, myToken, this]()
        {
            // Pobierz definicję stacji
            std::wstring logoUrl, stationPageUrl;
            {
                std::lock_guard lk(g_state.mtx);
                if (stationIdx < 0 || stationIdx >= (int)g_state.stations.size()) return;
                const auto& st = g_state.stations[stationIdx];
                logoUrl        = st.logoUrl;
                // Wyciągnij domenę ze strumienia jako fallback dla favicon
                // np. "https://www.rmf.fm/stream" → "https://www.rmf.fm"
                stationPageUrl = st.url;
            }

            // Pomocnicza: pobierz bajty przez HTTPS GET (reużywamy tej samej logiki co w FetchCoverAsync)
            auto FetchHttps = [](const std::wstring& host,
                                 const std::wstring& path) -> std::vector<BYTE>
            {
                HINTERNET hS = WinHttpOpen(L"RadioTokarz/2026",
                    WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
                if (!hS) return {};
                HINTERNET hC = WinHttpConnect(hS, host.c_str(),
                    INTERNET_DEFAULT_HTTPS_PORT, 0);
                if (!hC) { WinHttpCloseHandle(hS); return {}; }
                HINTERNET hR = WinHttpOpenRequest(hC, L"GET", path.c_str(),
                    nullptr, WINHTTP_NO_REFERER,
                    WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
                if (!hR) { WinHttpCloseHandle(hC); WinHttpCloseHandle(hS); return {}; }
                if (!WinHttpSendRequest(hR, WINHTTP_NO_ADDITIONAL_HEADERS,
                        0, nullptr, 0, 0, 0) ||
                    !WinHttpReceiveResponse(hR, nullptr))
                {
                    WinHttpCloseHandle(hR); WinHttpCloseHandle(hC); WinHttpCloseHandle(hS);
                    return {};
                }
                std::vector<BYTE> data;
                DWORD av = 0;
                while (WinHttpQueryDataAvailable(hR, &av) && av > 0) {
                    size_t off = data.size();
                    data.resize(off + av);
                    DWORD rd = 0;
                    WinHttpReadData(hR, data.data() + off, av, &rd);
                    data.resize(off + rd);
                }
                WinHttpCloseHandle(hR); WinHttpCloseHandle(hC); WinHttpCloseHandle(hS);
                return data;
            };

            // Pomocnicza: parsuj URL → {host, path}
            auto ParseUrl = [](const std::wstring& url,
                               std::wstring& outHost,
                               std::wstring& outPath) -> bool
            {
                auto after = url.find(L"://");
                if (after == std::wstring::npos) return false;
                after += 3;
                auto slash = url.find(L'/', after);
                if (slash == std::wstring::npos) {
                    // brak ścieżki — tylko domena
                    outHost = url.substr(after);
                    outPath = L"/";
                    return !outHost.empty();
                }
                outHost = url.substr(after, slash - after);
                outPath = url.substr(slash);
                return !outHost.empty();
            };

            // Pomocnicza: pobierz obrazek z pełnego URL (wstring)
            auto FetchFromUrl = [&](const std::wstring& url) -> std::vector<BYTE> {
                std::wstring host, path;
                if (!ParseUrl(url, host, path)) return {};
                return FetchHttps(host, path);
            };

            std::vector<BYTE> imgBytes;

            // Wyciągnij domenę ze strony stacji (potrzebna dla źródeł 2, 3, 4)
            std::wstring stationHost;
            {
                std::wstring h, p;
                if (ParseUrl(stationPageUrl, h, p))
                    stationHost = h;
            }

            // ── ŹRÓDŁO 1: logoUrl z definicji stacji ─────────────────────────
            if (!logoUrl.empty() && logoToken.load() == myToken) {
                imgBytes = FetchFromUrl(logoUrl);
            }

            // ── ŹRÓDŁO 2: Google Favicon API (sz=256) ────────────────────────
            // https://www.google.com/s2/favicons?domain=<domena>&sz=256
            // Zwraca ikonę do 256x256 px — znacznie lepsza jakość niż /favicon.ico
            if (imgBytes.empty() && !stationHost.empty() && logoToken.load() == myToken) {
                std::wstring gPath = L"/s2/favicons?domain=" + stationHost + L"&sz=256";
                imgBytes = FetchHttps(L"www.google.com", gPath);
                // Google zwraca szary placeholder (ok. 1.5 kB) gdy nie znajdzie logo —
                // odrzuć jeśli odpowiedź jest bardzo mała (prawdziwa ikona > 200 B zazwyczaj)
                if (imgBytes.size() < 200) imgBytes.clear();
            }

            // ── ŹRÓDŁO 3: Clearbit Logo API ───────────────────────────────────
            // https://logo.clearbit.com/<domena>
            // Zwraca logo firmy w wysokiej jakości (128x128+), bez klucza API
            if (imgBytes.empty() && !stationHost.empty() && logoToken.load() == myToken) {
                std::wstring cbPath = L"/" + stationHost;
                imgBytes = FetchHttps(L"logo.clearbit.com", cbPath);
                if (imgBytes.size() < 200) imgBytes.clear();
            }

            // ── ŹRÓDŁO 4: favicon.ico ze strony stacji (ostatni fallback) ────
            if (imgBytes.empty() && !stationHost.empty() && logoToken.load() == myToken) {
                imgBytes = FetchHttps(stationHost, L"/favicon.ico");
                if (imgBytes.size() < 200) imgBytes.clear();
            }

            if (imgBytes.empty() || logoToken.load() != myToken) return;

            // Zapisz do cache
            {
                std::lock_guard lk(logoCacheMtx);
                logoCache[stationIdx] = imgBytes;
            }

            auto* data = new std::vector<BYTE>(std::move(imgBytes));
            // WPARAM: token (low 32) | stationIdx (high 32)
            PostMessage(hwnd, WM_LOGO_READY,
                (WPARAM)((uint64_t)myToken | ((uint64_t)stationIdx << 32)),
                (LPARAM)data);

        }).detach();
    }

    // ── Klucz API Last.fm — zarejestruj darmowo na https://www.last.fm/api ──
    // Wpisz swój klucz poniżej (32 znaki hex):
    static constexpr const char* LASTFM_API_KEY = "ac57d693072e354e23764c188be3c4c3";

    // ════════════════════════════════════════════════════════════════════════
    //  FetchCoverAsync — pobiera okładkę z 4 źródeł w kolejności:
    //    1. iTunes Search API      (bez klucza, szybkie)
    //    2. Deezer API             (bez klucza, dobre dla EU)
    //    3. Last.fm API            (klucz API — ustaw LASTFM_API_KEY powyżej)
    //    4. MusicBrainz + CAA      (bez klucza, najszersza baza, wolniejsze)
    // ════════════════════════════════════════════════════════════════════════
    void FetchCoverAsync(HWND hwnd, std::wstring artist, std::wstring track)
    {
        uint32_t myToken = ++coverToken;

        std::thread([hwnd, artist, track, myToken, this]()
        {
            // ── Pomocnicza: pobierz bajty przez HTTPS GET ────────────────────
            // Opcjonalny dodatkowy nagłówek (np. User-Agent dla MusicBrainz)
            auto FetchHttps = [](const std::wstring& host,
                                 const std::wstring& path,
                                 const std::wstring& extraHeader = L"") -> std::vector<BYTE>
            {
                HINTERNET hS = WinHttpOpen(L"RadioTokarz/2026",
                    WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
                if (!hS) return {};
                HINTERNET hC = WinHttpConnect(hS, host.c_str(),
                    INTERNET_DEFAULT_HTTPS_PORT, 0);
                if (!hC) { WinHttpCloseHandle(hS); return {}; }
                HINTERNET hR = WinHttpOpenRequest(hC, L"GET", path.c_str(),
                    nullptr, WINHTTP_NO_REFERER,
                    WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
                if (!hR) { WinHttpCloseHandle(hC); WinHttpCloseHandle(hS); return {}; }

                if (!extraHeader.empty())
                    WinHttpAddRequestHeaders(hR, extraHeader.c_str(), -1L,
                        WINHTTP_ADDREQ_FLAG_ADD);

                if (!WinHttpSendRequest(hR, WINHTTP_NO_ADDITIONAL_HEADERS,
                        0, nullptr, 0, 0, 0) ||
                    !WinHttpReceiveResponse(hR, nullptr))
                {
                    WinHttpCloseHandle(hR); WinHttpCloseHandle(hC); WinHttpCloseHandle(hS);
                    return {};
                }
                std::vector<BYTE> data;
                DWORD av = 0;
                while (WinHttpQueryDataAvailable(hR, &av) && av > 0) {
                    size_t off = data.size();
                    data.resize(off + av);
                    DWORD rd = 0;
                    WinHttpReadData(hR, data.data() + off, av, &rd);
                    data.resize(off + rd);
                }
                WinHttpCloseHandle(hR); WinHttpCloseHandle(hC); WinHttpCloseHandle(hS);
                return data;
            };

            // ── Pomocnicza: pobierz tekst (JSON) ────────────────────────────
            auto FetchJson = [&](const std::wstring& host,
                                 const std::wstring& path,
                                 const std::wstring& extraHeader = L"") -> std::string
            {
                auto b = FetchHttps(host, path, extraHeader);
                return std::string(b.begin(), b.end());
            };

            // ── Pomocnicza: URL-encode query (spacje → +) ────────────────────
            auto UrlEncode = [](const std::wstring& s) -> std::wstring {
                std::wstring out;
                out.reserve(s.size());
                for (wchar_t c : s) {
                    if (c == L' ')  out += L'+';
                    else if (c == L'&') out += L"%26";
                    else if (c == L'#') out += L"%23";
                    else if (c == L'?') out += L"%3F";
                    else                out += c;
                }
                return out;
            };

            // ── Pomocnicza: parsuj "https://host/path" → {host, path} ────────
            auto ParseUrl = [](const std::string& url,
                               std::string& outHost,
                               std::string& outPath) -> bool
            {
                auto after = url.find("://");
                if (after == std::string::npos) return false;
                after += 3;
                auto slash = url.find('/', after);
                if (slash == std::string::npos) return false;
                outHost = url.substr(after, slash - after);
                outPath = url.substr(slash);
                return !outHost.empty();
            };

            // ── Pomocnicza: pobierz obraz spod podanego URL (string) ─────────
            auto FetchImageUrl = [&](const std::string& url) -> std::vector<BYTE> {
                std::string host, path;
                if (!ParseUrl(url, host, path)) return {};
                return FetchHttps(
                    std::wstring(host.begin(), host.end()),
                    std::wstring(path.begin(), path.end()));
            };

            std::wstring encQuery   = UrlEncode(artist + L" " + track);
            std::wstring encArtist  = UrlEncode(artist);
            std::wstring encTrack   = UrlEncode(track);

            std::vector<BYTE>* imgData = nullptr;

            // ════════════════════════════════════════════════════════════════
            //  ŹRÓDŁO 1: iTunes Search API
            //  Endpoint: https://itunes.apple.com/search?term=...&entity=song&limit=1
            //  Klucz: nie wymagany
            // ════════════════════════════════════════════════════════════════
            if (!imgData && coverToken.load() == myToken)
            {
                std::wstring path = L"/search?term=" + encQuery +
                                    L"&entity=song&limit=1&media=music";
                std::string json = FetchJson(L"itunes.apple.com", path);

                auto pos = json.find("artworkUrl100");
                if (pos != std::string::npos) {
                    pos = json.find('"', pos + 14);
                    if (pos != std::string::npos) {
                        auto end2 = json.find('"', pos + 1);
                        if (end2 != std::string::npos) {
                            std::string url = json.substr(pos + 1, end2 - pos - 1);
                            // Podmień 100x100 → 600x600 dla wyższej jakości
                            auto r = url.rfind("100x100");
                            if (r != std::string::npos) url.replace(r, 7, "600x600");
                            auto bytes = FetchImageUrl(url);
                            if (!bytes.empty())
                                imgData = new std::vector<BYTE>(std::move(bytes));
                        }
                    }
                }
            }

            // ════════════════════════════════════════════════════════════════
            //  ŹRÓDŁO 2: Deezer API
            //  Endpoint: https://api.deezer.com/search?q=...&limit=1
            //  Klucz: nie wymagany
            //  Zwraca: album.cover_xl (1000x1000) lub album.cover_big (500x500)
            // ════════════════════════════════════════════════════════════════
            if (!imgData && coverToken.load() == myToken)
            {
                std::wstring path = L"/search?q=" + encQuery + L"&limit=1";
                std::string json = FetchJson(L"api.deezer.com", path);

                // Szukaj "cover_xl" (najwyższa jakość), potem "cover_big"
                std::string coverUrl;
                for (const auto& key : { "cover_xl", "cover_big", "cover_medium" }) {
                    auto pos = json.find(key);
                    if (pos == std::string::npos) continue;
                    pos = json.find('"', pos + strlen(key));
                    if (pos == std::string::npos) continue;
                    auto end2 = json.find('"', pos + 1);
                    if (end2 == std::string::npos) continue;
                    coverUrl = json.substr(pos + 1, end2 - pos - 1);
                    // Deezer może escapeować ukośniki jako \/
                    std::string fixed;
                    fixed.reserve(coverUrl.size());
                    for (size_t i = 0; i < coverUrl.size(); ++i) {
                        if (coverUrl[i] == '\\' && i + 1 < coverUrl.size()
                                && coverUrl[i+1] == '/') {
                            fixed += '/'; ++i;
                        } else {
                            fixed += coverUrl[i];
                        }
                    }
                    coverUrl = fixed;
                    break;
                }
                if (!coverUrl.empty()) {
                    auto bytes = FetchImageUrl(coverUrl);
                    if (!bytes.empty())
                        imgData = new std::vector<BYTE>(std::move(bytes));
                }
            }

            // ════════════════════════════════════════════════════════════════
            //  ŹRÓDŁO 3: Last.fm API
            //  Endpoint: https://ws.audioscrobbler.com/2.0/?method=track.getInfo&...
            //  Klucz: WYMAGANY — ustaw LASTFM_API_KEY na górze klasy
            //  Zwraca: obraz w rozmiarze "extralarge" (300x300) lub "mega"
            // ════════════════════════════════════════════════════════════════
            if (!imgData && coverToken.load() == myToken)
            {
                // Konwertuj klucz API na wstring
                std::string keyA(LASTFM_API_KEY);
                std::wstring wKey(keyA.begin(), keyA.end());

                std::wstring path =
                    L"/2.0/?method=track.getInfo"
                    L"&api_key=" + wKey +
                    L"&artist=" + encArtist +
                    L"&track="  + encTrack +
                    L"&format=json";

                std::string json = FetchJson(L"ws.audioscrobbler.com", path);

                // Last.fm zwraca tablicę "image": [{"#text":"url","size":"small"},...]
                // Szukamy "extralarge" lub "mega" (największe)
                std::string coverUrl;
                for (const auto& size : { "mega", "extralarge", "large" }) {
                    auto pos = json.find(size);
                    if (pos == std::string::npos) continue;
                    // Wróć przed "size" by znaleźć "#text" tego samego obiektu
                    // Struktura: {"#text":"URL","size":"extralarge"}
                    // Szukamy "#text" w oknie ~200 znaków przed "size"
                    size_t searchFrom = (pos > 200) ? pos - 200 : 0;
                    auto textPos = json.rfind("\"#text\"", pos);
                    if (textPos == std::string::npos || textPos < searchFrom) continue;
                    textPos = json.find('"', textPos + 7);
                    if (textPos == std::string::npos) continue;
                    auto textEnd = json.find('"', textPos + 1);
                    if (textEnd == std::string::npos) continue;
                    coverUrl = json.substr(textPos + 1, textEnd - textPos - 1);
                    if (!coverUrl.empty()) break;
                }
                if (!coverUrl.empty()) {
                    auto bytes = FetchImageUrl(coverUrl);
                    if (!bytes.empty())
                        imgData = new std::vector<BYTE>(std::move(bytes));
                }
            }

            // ════════════════════════════════════════════════════════════════
            //  ŹRÓDŁO 4: MusicBrainz + Cover Art Archive
            //  MusicBrainz: https://musicbrainz.org/ws/2/recording?query=...
            //  CAA:         https://coverartarchive.org/release/<mbid>/front
            //  Klucz: nie wymagany (rate limit: 1 req/s — akceptowalny jako fallback)
            // ════════════════════════════════════════════════════════════════
            if (!imgData && coverToken.load() == myToken)
            {
                // Krok 4a: znajdź MBID przez MusicBrainz Recordings API
                std::wstring mbPath =
                    L"/ws/2/recording?query=artist:" + encArtist +
                    L"+AND+recording:"               + encTrack  +
                    L"&limit=1&fmt=json";

                // MusicBrainz wymaga identyfikowalnego User-Agent
                std::string mbJson = FetchJson(
                    L"musicbrainz.org", mbPath,
                    L"User-Agent: RadioTokarz/2026 (radio@example.com)");

                // Wyciągnij pierwsze "id" z tablicy "releases"
                std::string mbid;
                {
                    auto rpos = mbJson.find("\"releases\"");
                    if (rpos != std::string::npos) {
                        auto idPos = mbJson.find("\"id\"", rpos);
                        if (idPos != std::string::npos) {
                            auto q1 = mbJson.find('"', idPos + 4);
                            auto q2 = mbJson.find('"', q1 + 1);
                            if (q1 != std::string::npos && q2 != std::string::npos)
                                mbid = mbJson.substr(q1 + 1, q2 - q1 - 1);
                        }
                    }
                }

                // Krok 4b: pobierz okładkę z Cover Art Archive
                // CAA zwraca 307 redirect → musimy sami obsłużyć Location:
                if (!mbid.empty() && coverToken.load() == myToken)
                {
                    std::wstring wMbid(mbid.begin(), mbid.end());
                    std::wstring caPath = L"/release/" + wMbid + L"/front";

                    HINTERNET hS = WinHttpOpen(L"RadioTokarz/2026",
                        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
                    if (hS) {
                        // Wyłącz auto-redirect — chcemy odczytać nagłówek Location
                        DWORD dwNoRedir = WINHTTP_DISABLE_REDIRECTS;
                        WinHttpSetOption(hS, WINHTTP_OPTION_DISABLE_FEATURE,
                            &dwNoRedir, sizeof(dwNoRedir));

                        HINTERNET hC = WinHttpConnect(hS,
                            L"coverartarchive.org", INTERNET_DEFAULT_HTTPS_PORT, 0);
                        if (hC) {
                            HINTERNET hR = WinHttpOpenRequest(hC, L"GET",
                                caPath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
                            if (hR) {
                                if (WinHttpSendRequest(hR,
                                        WINHTTP_NO_ADDITIONAL_HEADERS,
                                        0, nullptr, 0, 0, 0) &&
                                    WinHttpReceiveResponse(hR, nullptr))
                                {
                                    wchar_t locBuf[2048] = {};
                                    DWORD   locLen = sizeof(locBuf);
                                    WinHttpQueryHeaders(hR,
                                        WINHTTP_QUERY_LOCATION,
                                        WINHTTP_HEADER_NAME_BY_INDEX,
                                        locBuf, &locLen,
                                        WINHTTP_NO_HEADER_INDEX);

                                    std::wstring location(locBuf);
                                    if (!location.empty() && coverToken.load() == myToken)
                                    {
                                        // Parsuj host i ścieżkę z Location URL
                                        std::wstring imgHost, imgWPath;
                                        auto after = location.find(L"://");
                                        if (after != std::wstring::npos) {
                                            after += 3;
                                            auto slash = location.find(L'/', after);
                                            if (slash != std::wstring::npos) {
                                                imgHost  = location.substr(after, slash - after);
                                                imgWPath = location.substr(slash);
                                            }
                                        }
                                        if (!imgHost.empty()) {
                                            auto bytes = FetchHttps(imgHost, imgWPath);
                                            if (!bytes.empty())
                                                imgData = new std::vector<BYTE>(std::move(bytes));
                                        }
                                    }
                                }
                                WinHttpCloseHandle(hR);
                            }
                            WinHttpCloseHandle(hC);
                        }
                        WinHttpCloseHandle(hS);
                    }
                }
            }

            // ════════════════════════════════════════════════════════════════
            //  Wyślij wynik do wątku UI
            // ════════════════════════════════════════════════════════════════
            if (imgData) {
                if (coverToken.load() != myToken) { delete imgData; return; }
                PostMessage(hwnd, WM_COVER_READY, (WPARAM)myToken, (LPARAM)imgData);
            }

        }).detach();
    }

    void RebuildFilter() {
        dropFiltered.clear();
        std::lock_guard<std::mutex> lk(g_state.mtx);
        int n = (int)g_state.stations.size();
        std::wstring lo = dropFilter;
        for (auto& c : lo) c = (wchar_t)towlower(c);
        for (int i = 0; i < n; ++i) {
            std::wstring name = g_state.stations[i].name;
            for (auto& c : name) c = (wchar_t)towlower(c);
            if (lo.empty() || name.find(lo) != std::wstring::npos)
                dropFiltered.push_back(i);
        }
        dropScroll = 0;
        dropHover  = -1;
    }

    void CreateResources(HWND hwnd) {
        HRESULT hr;
        hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2dFactory);
        if (FAILED(hr)) {
            wchar_t buf[128];
            swprintf_s(buf, L"D2D1CreateFactory failed: 0x%08X", (unsigned)hr);
            MessageBoxW(hwnd, buf, L"Radio Tokarz - D2D error", MB_ICONERROR);
            return;
        }

        hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
            __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwFactory));
        if (FAILED(hr)) {
            wchar_t buf[128];
            swprintf_s(buf, L"DWriteCreateFactory failed: 0x%08X", (unsigned)hr);
            MessageBoxW(hwnd, buf, L"Radio Tokarz - DWrite error", MB_ICONERROR);
            return;
        }

        RECT rc; GetClientRect(hwnd, &rc);
        D2D1_SIZE_U sz = { (UINT32)rc.right, (UINT32)rc.bottom };
        hr = d2dFactory->CreateHwndRenderTarget(
            D2D1::RenderTargetProperties(),
            D2D1::HwndRenderTargetProperties(hwnd, sz),
            &rt);
        if (FAILED(hr)) {
            wchar_t buf[128];
            swprintf_s(buf, L"CreateHwndRenderTarget failed: 0x%08X", (unsigned)hr);
            MessageBoxW(hwnd, buf, L"Radio Tokarz - D2D RT error", MB_ICONERROR);
            return;
        }

        rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1), &brush);

        // WIC (dekodowanie okładek)
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&wicFactory));

        // Fonts
        dwFactory->CreateTextFormat(L"Segoe UI", nullptr,
            DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 20.f, L"pl-PL", &fntTitle);

        dwFactory->CreateTextFormat(L"Segoe UI", nullptr,
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 12.f, L"pl-PL", &fntMedium);

        dwFactory->CreateTextFormat(L"Segoe UI", nullptr,
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 11.f, L"pl-PL", &fntSmall);

        // ── Załaduj czcionkę DSEG7 bezpośrednio do DirectWrite z zasobu ────────
        // Używamy natywnego mechanizmu DWrite: CreateCustomFontCollection
        // — żadnych plików tymczasowych, zero GDI, działa ze wszystkimi wersjami DWrite
        {
            HRSRC   hRes  = FindResource(nullptr,
                                MAKEINTRESOURCE(IDR_FONT_DSEG7), L"BINARY");
            HGLOBAL hMem  = hRes  ? LoadResource(nullptr, hRes)  : nullptr;
            void*   pData = hMem  ? LockResource(hMem)           : nullptr;
            DWORD   size  = hRes  ? SizeofResource(nullptr, hRes) : 0;

            if (pData && size) {
                fontLoaderDSEG = new MemFontCollLoader(pData, (UINT64)size);
                HRESULT hrReg = dwFactory->RegisterFontCollectionLoader(fontLoaderDSEG);
                if (SUCCEEDED(hrReg)) {
                    // Klucz kolekcji = wskaźnik loadera (unikalny w obrębie procesu)
                    dwFactory->CreateCustomFontCollection(
                        fontLoaderDSEG,
                        &fontLoaderDSEG, sizeof(fontLoaderDSEG),
                        &fontCollDSEG);
                }
            }
        }
        // Użyj DSEG7 Classic dla zegara z własną kolekcją;
        // fallback na Consolas jeśli zasób nie załadowany
        dwFactory->CreateTextFormat(
            fontCollDSEG ? L"DSEG7 Classic" : L"Consolas",
            fontCollDSEG,   // <── tu przekazujemy kolekcję zamiast nullptr
            DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 54.f, L"pl-PL", &fntClock);

        // Czcionka daty — DSEG7, mniejsza niż zegar
        dwFactory->CreateTextFormat(
            fontCollDSEG ? L"DSEG7 Classic" : L"Consolas",
            fontCollDSEG,
            DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 22.f, L"pl-PL", &fntDate);

        // Fonty metadata (+50%)
        dwFactory->CreateTextFormat(L"Segoe UI", nullptr,
            DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 18.f, L"pl-PL", &fntMetaArtist);

        dwFactory->CreateTextFormat(L"Segoe UI", nullptr,
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 17.f, L"pl-PL", &fntMetaTrack);

        // Wyłącz zawijanie i ustaw obcinanie z wielokropkiem dla linii metadanych
        {
            DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
            IDWriteInlineObject* ellipsis = nullptr;
            dwFactory->CreateEllipsisTrimmingSign(fntMetaArtist, &ellipsis);
            fntMetaArtist->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            fntMetaArtist->SetTrimming(&trim, ellipsis);
            if (ellipsis) ellipsis->Release();

            ellipsis = nullptr;
            dwFactory->CreateEllipsisTrimmingSign(fntMetaTrack, &ellipsis);
            fntMetaTrack->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            fntMetaTrack->SetTrimming(&trim, ellipsis);
            if (ellipsis) ellipsis->Release();
        }
    }

    void DrawText(const std::wstring& s, IDWriteTextFormat* fmt,
        float x, float y, float w, float h, D2D1_COLOR_F col,
        DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING)
    {
        fmt->SetTextAlignment(align);
        brush->SetColor(col);
        rt->DrawText(s.c_str(), (UINT32)s.size(), fmt,
            D2D1::RectF(x, y, x + w, y + h), brush);
    }

    void FillRoundRect(float x, float y, float w, float h,
        float rx, D2D1_COLOR_F col)
    {
        brush->SetColor(col);
        rt->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), rx, rx), brush);
    }

    void StrokeRoundRect(float x, float y, float w, float h,
        float rx, D2D1_COLOR_F col, float stroke = 1.f)
    {
        brush->SetColor(col);
        rt->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), rx, rx),
            brush, stroke);
    }

    void Render(HWND hwnd) {
        if (!rt) return;
        rt->BeginDraw();

        darkMode = IsDarkMode();
        Theme t = darkMode ? DarkTheme() : LightTheme();

        rt->Clear(t.bg);

        D2D1_SIZE_F rtSize = rt->GetSize();
        float W   = rtSize.width;
        float H   = rtSize.height;
        float pad = 10.f;

        // ── D2D Dropdown (collapsed box) ─────────────────────
        {
            std::lock_guard lk(g_state.mtx);
            int selIdx    = g_state.stationIdx.load();
            int nStations = (int)g_state.stations.size();

            float dx = pad, dy = 6.f, dw = 220.f, dh = 24.f;
            dropRectL=dx; dropRectT=dy; dropRectR=dx+dw; dropRectB=dy+dh;

            D2D1_COLOR_F boxBg  = dropOpen ? t.accent :
                                  darkMode ? D2D1::ColorF(0.20f,0.20f,0.23f)
                                           : D2D1::ColorF(0.97f,0.97f,0.99f);
            D2D1_COLOR_F boxFg  = dropOpen ? D2D1::ColorF(1,1,1) : t.accent;
            D2D1_COLOR_F boxBdr = dropOpen ? t.accent : t.border;

            FillRoundRect(dx, dy, dw, dh, 4.f, boxBg);
            StrokeRoundRect(dx, dy, dw, dh, 4.f, dropOpen ? t.accent : boxBdr, dropOpen ? 1.5f : 1.f);

            if (dropOpen) {
                // Pole wyszukiwania
                if (dropFilter.empty()) {
                    D2D1_COLOR_F ph = darkMode
                        ? D2D1::ColorF(0.35f, 0.35f, 0.35f)
                        : D2D1::ColorF(0.50f, 0.50f, 0.50f);
                    std::wstring ph_txt = std::wstring(dropCursorVisible ? L"|" : L" ") + L" Wpisz nazw\u0119";
                    DrawText(ph_txt, fntSmall, dx+8, dy+5, dw-28, dh-4, ph);
                } else {
                    std::wstring txt = dropFilter + (dropCursorVisible ? L"|" : L" ");
                    DrawText(txt, fntSmall, dx+8, dy+5, dw-28, dh-4, boxFg);
                }
            } else {
                std::wstring selName = stationsPopulated && nStations > 0
                    ? g_state.stations[std::clamp(selIdx,0,nStations-1)].name
                    : L"\u0141adowanie stacji\u2026";
                if (selName.size() > 36) selName = selName.substr(0,33) + L"\u2026";
                DrawText(selName, fntSmall, dx+8, dy+5, dw-28, dh-4, boxFg);
            }
            DrawText(dropOpen ? L"\u25b4" : L"\u25be", fntSmall,
                dx+dw-18, dy+5, 14, dh-4, boxFg, DWRITE_TEXT_ALIGNMENT_CENTER);
        }

        // ── Status ───────────────────────────────────────────
        PlayerStatus status = g_state.status.load();
        std::wstring statusStr = StatusText(status);
        if (status == PlayerStatus::Buffering) {
            ULONGLONG now     = GetTickCount64();
            ULONGLONG elapsed = (now - bufferStartMs) / 1000ULL;
            int remaining     = BUFFER_SEC - (int)elapsed;
            if (remaining < 0) remaining = 0;
            statusStr = std::format(L"buforowanie {}", remaining + 1);
        }
        D2D1_COLOR_F statusCol = t.accent;

        // ── NAV buttons: [▼] [▲] — obok dropdownu, po prawej ──
        // Kwadratowe, tej samej wysokości co dropdown (DROP_H = 24px)
        // Układ: [ DROPDOWN ] [gap] [ ▼ ] [gap] [ ▲ ] [gap] [ START ]
        // Przycisk 1 (lewy)  = ▼ = następna stacja
        // Przycisk 2 (prawy) = ▲ = poprzednia stacja
        float nbSize = AppWindow::DROP_H;   // kwadrat 24×24
        float nbGap  = 6.f;
        float navY   = AppWindow::DROP_Y;   // 6.f — wyrównanie z dropdownem

        float btn1X  = AppWindow::DROP_X + AppWindow::DROP_W + nbGap;   // [▼]
        float btn2X  = btn1X + nbSize + nbGap;                            // [▲]

        // hit-test rects
        btnNextRect = { (LONG)btn1X, (LONG)navY, (LONG)(btn1X+nbSize), (LONG)(navY+nbSize) };
        btnPrevRect = { (LONG)btn2X, (LONG)navY, (LONG)(btn2X+nbSize), (LONG)(navY+nbSize) };

        D2D1_COLOR_F navBase = darkMode
            ? D2D1::ColorF(0.22f, 0.22f, 0.26f, 1.f)
            : D2D1::ColorF(0.85f, 0.85f, 0.90f, 1.f);

        // [▼] następna
        D2D1_COLOR_F nextCol = navBase;
        if (btnNextHover) { nextCol.r = std::min(1.f,nextCol.r+0.12f); nextCol.g = std::min(1.f,nextCol.g+0.12f); nextCol.b = std::min(1.f,nextCol.b+0.12f); }
        FillRoundRect(btn1X, navY, nbSize, nbSize, 4.f, nextCol);
        StrokeRoundRect(btn1X, navY, nbSize, nbSize, 4.f, t.border, 1.f);
        DrawText(L"\u25bc", fntSmall, btn1X, navY+5.f, nbSize, nbSize, t.accent,
            DWRITE_TEXT_ALIGNMENT_CENTER);

        // [▲] poprzednia
        D2D1_COLOR_F prevCol = navBase;
        if (btnPrevHover) { prevCol.r = std::min(1.f,prevCol.r+0.12f); prevCol.g = std::min(1.f,prevCol.g+0.12f); prevCol.b = std::min(1.f,prevCol.b+0.12f); }
        FillRoundRect(btn2X, navY, nbSize, nbSize, 4.f, prevCol);
        StrokeRoundRect(btn2X, navY, nbSize, nbSize, 4.f, t.border, 1.f);
        DrawText(L"\u25b2", fntSmall, btn2X, navY+5.f, nbSize, nbSize, t.accent,
            DWRITE_TEXT_ALIGNMENT_CENTER);

        // ── START / STOP button — szare tło, niebieski tekst (jak przyciski nav) ──
        float bw = 80.f, bh = AppWindow::DROP_H;
        float bx = btn2X + nbSize + nbGap;   // zaraz za [▲]
        float by = AppWindow::DROP_Y;
        btnRect = { (LONG)bx, (LONG)by, (LONG)(bx+bw), (LONG)(by+bh) };

        bool playing = g_state.playing.load();
        D2D1_COLOR_F btnCol = t.btnBg;
        if (btnHover) {
            btnCol.r = std::min(1.f, btnCol.r + 0.12f);
            btnCol.g = std::min(1.f, btnCol.g + 0.12f);
            btnCol.b = std::min(1.f, btnCol.b + 0.12f);
        }
        FillRoundRect(bx, by, bw, bh, 5.f, btnCol);
        StrokeRoundRect(bx, by, bw, bh, 5.f, t.border, 1.f);
        DrawText(playing ? L"STOP" : L"START",
            fntMedium, bx, by+5.f, bw, bh, t.accent,
            DWRITE_TEXT_ALIGNMENT_CENTER);

        // Status po prawej stronie przycisku: ● status
        {
            float sx = bx + bw + 8.f;
            float sy = by + bh * 0.5f;   // środek pionowo
            brush->SetColor(statusCol);
            rt->FillEllipse(D2D1::Ellipse({sx, sy}, 3.5f, 3.5f), brush);
            DrawText(statusStr, fntSmall, sx + 7.f, by + 5.f, 70.f, bh, statusCol,
                DWRITE_TEXT_ALIGNMENT_LEADING);
        }

        // ── Station name + metadata ──────────────────────────
        float y2 = 38.f;
        std::wstring stationName, metaArtist, metaTrack, codecName;
        int sampleRate=0, bitrate=0; bool stereo=true;
        {
            std::lock_guard lk(g_state.mtx);
            if (!g_state.stations.empty()) {
                int idx = std::clamp(g_state.stationIdx.load(), 0,
                    (int)g_state.stations.size()-1);
                stationName = g_state.stations[idx].name;
            }
            metaArtist = g_state.metaArtist;
            metaTrack  = g_state.metaTrack;
            codecName  = g_state.codecName;
            sampleRate = g_state.sampleRate;
            bitrate    = g_state.bitrate;
            stereo     = g_state.stereo;
        }

        // Szerokość lewej kolumny — zostawiamy miejsce na kwadrat okładki po prawej
        float leftW = W - pad*3 - COVER_SIZE;   // ~480 - 30 - 118 = 332 px

        // Linia 1: Autor (18px bold)
        std::wstring artistStr = metaArtist.empty() ? stationName : metaArtist;
        if (artistStr.size() > 42) artistStr = artistStr.substr(0,39) + L"\u2026";
        DrawText(artistStr, fntMetaArtist, pad, y2, leftW, 24, t.accent);

        // Linia 2: Tytuł utworu (17px)
        if (!metaTrack.empty()) {
            std::wstring trackStr = metaTrack;
            if (trackStr.size() > 46) trackStr = trackStr.substr(0,43) + L"\u2026";
            DrawText(trackStr, fntMetaTrack, pad, y2+26, leftW, 22, t.accent);
        }

        // Separator
        y2 += 52.f;
        brush->SetColor(t.accent);
        rt->DrawLine({pad, y2}, {pad + leftW, y2}, brush, 0.5f);
        y2 += 5.f;

        // Format info
        std::wstring fmt = L"\u2014";
        if (!codecName.empty()) {
            std::wstring ch = stereo ? L"Stereo" : L"Mono";
            fmt = std::format(L"{}  |  {} Hz  |  {} kbps  |  {}",
                codecName,
                sampleRate > 0 ? std::to_wstring(sampleRate) : L"?",
                bitrate    > 0 ? std::to_wstring(bitrate)    : L"?",
                ch);
        }
        DrawText(fmt, fntSmall, pad, y2, leftW, 14, t.accent);
        y2 += 18.f;

        // ── Cover art (prawy górny róg obszaru treści) ──────────
        {
            float cx = W - pad - COVER_SIZE;
            float cy = 41.f;
            D2D1_RECT_F coverRect = D2D1::RectF(cx, cy, cx + COVER_SIZE, cy + COVER_SIZE);

            if (coverBitmap) {
                // Okładka albumu — priorytet najwyższy
                rt->DrawBitmap(coverBitmap, coverRect,
                    1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            } else if (logoBitmap) {
                // Logo stacji — gdy brak okładki albumu
                rt->DrawBitmap(logoBitmap, coverRect,
                    1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            } else {
                // Placeholder — szary kwadrat z inicjałami nazwy stacji
                D2D1_COLOR_F coverBg = darkMode
                    ? D2D1::ColorF(0.22f, 0.22f, 0.25f, 1.f)
                    : D2D1::ColorF(0.80f, 0.80f, 0.83f, 1.f);
                FillRoundRect(cx, cy, COVER_SIZE, COVER_SIZE, 4.f, coverBg);
                StrokeRoundRect(cx, cy, COVER_SIZE, COVER_SIZE, 4.f, t.border, 1.f);

                // Inicjały nazwy stacji (max 2 znaki)
                std::wstring initials;
                {
                    std::lock_guard lk(g_state.mtx);
                    int idx = g_state.stationIdx.load();
                    if (idx >= 0 && idx < (int)g_state.stations.size()) {
                        const auto& nm = g_state.stations[idx].name;
                        // Zbierz pierwsze litery każdego słowa (max 2)
                        bool nextWord = true;
                        for (wchar_t c : nm) {
                            if (c == L' ') { nextWord = true; continue; }
                            if (nextWord && initials.size() < 2) {
                                initials += towupper(c);
                                nextWord = false;
                            }
                        }
                    }
                }
                if (!initials.empty()) {
                    IDWriteTextFormat* fntInit = nullptr;
                    dwFactory->CreateTextFormat(L"Segoe UI", nullptr,
                        DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
                        DWRITE_FONT_STRETCH_NORMAL, 36.f, L"pl-PL", &fntInit);
                    if (fntInit) {
                        DrawText(initials, fntInit,
                            cx, cy + COVER_SIZE/2.f - 24.f,
                            COVER_SIZE, 48.f, t.accent,
                            DWRITE_TEXT_ALIGNMENT_CENTER);
                        fntInit->Release();
                    }
                }
            }
        }

        // ── VU Meters ────────────────────────────────────────
        float meterW = leftW * 0.95f;
        float meterH = 10.f;
        float gap    = 5.f;

        auto drawMeter = [&](float mx, float my, float mw, float mh,
            float val, float peak, const wchar_t* label)
        {
            DrawText(label, fntSmall, mx, my-1.f, 12.f, 13.f, t.accent);
            float lx = mx + 14.f;
            float lw = mw - 14.f;
            FillRoundRect(lx, my, lw, mh, 3.f, t.meterBg);
            float barW = lw * std::clamp(val, 0.f, 1.f);
            if (barW > 2.f)
                FillRoundRect(lx, my, barW, mh, 3.f, t.meterFg);
            float pkX = lx + lw * std::clamp(peak, 0.f, 1.f) - 2.f;
            if (peak > 0.01f) {
                brush->SetColor(t.meterFg);
                rt->FillRectangle(D2D1::RectF(pkX, my, pkX+2.f, my+mh), brush);
            }
        };

        drawMeter(pad, y2,             meterW, meterH, g_state.vuL.load(), g_state.peakL.load(), L"L");
        drawMeter(pad, y2+gap+meterH,  meterW, meterH, g_state.vuR.load(), g_state.peakR.load(), L"R");
        y2 += meterH*2 + gap + 10.f;

        // ── Dolna belka ───────────────────────────────────────
        float BAR2 = 61.f;
        float barY = H - BAR2;
        FillRoundRect(0, barY, W, BAR2, 0, t.panel);
        brush->SetColor(t.border);
        rt->DrawLine({0, barY}, {W, barY}, brush, 1.f);

        // ── Volume slider — zakotwiczony nad dolną belką ─────
        float sly  = barY - 27.f;
        brush->SetColor(t.accent);
        rt->DrawLine({pad, sly}, {pad + leftW, sly}, brush, 0.5f);
        sly += 6.f;

        DrawText(L"G\u0142o\u015bno\u015b\u0107", fntSmall, pad, sly, 62.f, 14.f, t.accent);

        sliderX = pad + 66.f;
        sliderY = sly + 5.f;
        sliderW = (leftW - 66.f - 38.f) * 0.80f;   // lewa kolumna minus etykieta i procent, -20%
        sliderH = 4.f;
        float slX = sliderX;
        float slY = sliderY;
        float slW = sliderW;
        float slH = sliderH;

        FillRoundRect(slX, slY, slW, slH, 2.f, t.sliderTrack);
        float fillW = slW * sliderVal;
        if (fillW > 2.f)
            FillRoundRect(slX, slY, fillW, slH, 2.f, t.sliderThumb);
        float thumbX = slX + fillW;
        brush->SetColor(t.sliderThumb);
        rt->FillEllipse(D2D1::Ellipse({thumbX, slY+slH/2.f}, 6.f, 6.f), brush);
        StrokeRoundRect(thumbX-6.f, slY+slH/2.f-6.f, 12.f, 12.f, 6.f, t.bg, 2.f);

        int volPct = (int)(sliderVal*100.f+0.5f);
        DrawText(std::format(L"{}%", volPct), fntSmall,
            slX+slW+20.f, sly, 34.f, 14.f, t.accent);  // +20 = 6(thumb radius) + 4(gap) + 10(extra)

        // Godzina — lewa strona, duża (fntClock bold)
        SYSTEMTIME st; GetLocalTime(&st);
        auto clock = std::format(L"{:02d}:{:02d}", st.wHour, st.wMinute);
        DrawText(clock, fntClock, pad, barY - 1.f, 250.f, 10.f, t.accent);

        // Data — prawa strona, czcionka DSEG7 (ta sama co zegar)
        auto radioLabel = std::format(L"{:02d} - {:02d} - {:04d}", st.wDay, st.wMonth, st.wYear);
        DrawText(radioLabel, fntDate,
            W - 220.f, barY + 32.f, 210.f, 26.f, t.accent,
            DWRITE_TEXT_ALIGNMENT_TRAILING);

        // ── Dropdown expanded list — na wierzchu ──────────────
        if (dropOpen) {
            std::lock_guard lk(g_state.mtx);
            int selIdx    = g_state.stationIdx.load();
            int nFiltered = (int)dropFiltered.size();
            if (nFiltered > 0 || !dropFilter.empty()) {
                float lx  = DROP_X;
                float ly  = DROP_Y + DROP_H + 2.f;
                int   vis = nFiltered > 0 ? std::min(DROP_VISIBLE, nFiltered) : 1;
                float lw  = DROP_W;
                float lh  = (float)vis * DROP_ITEM_H;
                dropListL=lx; dropListT=ly; dropListR=lx+lw; dropListB=ly+lh;

                D2D1_COLOR_F listBg = darkMode
                    ? D2D1::ColorF(0.18f, 0.18f, 0.21f, 1.0f)
                    : D2D1::ColorF(0.99f, 0.99f, 1.00f, 1.0f);
                D2D1_COLOR_F shadowCol = darkMode
                    ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.45f)
                    : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.12f);

                // Cień
                FillRoundRect(lx+3, ly+3, lw, lh, 4.f, shadowCol);
                // Solidne tło — przykrywa wszystko poniżej
                FillRoundRect(lx, ly, lw, lh, 4.f, listBg);
                StrokeRoundRect(lx, ly, lw, lh, 4.f, t.border, 1.f);

                // Clip
                D2D1_RECT_F clipR = {lx, ly, lx+lw, ly+lh};
                rt->PushAxisAlignedClip(clipR, D2D1_ANTIALIAS_MODE_ALIASED);

                if (nFiltered == 0) {
                    // Brak wyników
                    D2D1_COLOR_F ph = darkMode
                        ? D2D1::ColorF(0.5f, 0.5f, 0.5f)
                        : D2D1::ColorF(0.6f, 0.6f, 0.6f);
                    DrawText(L"brak wynik\u00f3w", fntSmall, lx+8, ly+4, lw-16, DROP_ITEM_H-4, ph);
                } else {
                    for (int i = 0; i < vis; ++i) {
                        int fi = dropScroll + i;
                        if (fi >= nFiltered) break;
                        int idx = dropFiltered[fi];
                        float iy = ly + (float)i * DROP_ITEM_H;
                        bool isSelected = (idx == selIdx);
                        bool isHovered  = (idx == dropHover);

                        if (isSelected) {
                            FillRoundRect(lx+2, iy, lw-4, DROP_ITEM_H, 3.f, t.accent);
                        } else if (isHovered) {
                            D2D1_COLOR_F hov = darkMode
                                ? D2D1::ColorF(0.25f, 0.25f, 0.30f, 1.0f)
                                : D2D1::ColorF(0.90f, 0.92f, 0.98f, 1.0f);
                            FillRoundRect(lx+2, iy, lw-4, DROP_ITEM_H, 3.f, hov);
                        }

                        std::wstring nm = g_state.stations[idx].name;
                        if (nm.size() > 38) nm = nm.substr(0, 35) + L"\u2026";
                        D2D1_COLOR_F fc = isSelected
                            ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f)
                            : t.accent;
                        DrawText(nm, fntSmall, lx+8, iy+4, lw-16, DROP_ITEM_H-4, fc);
                    }
                }

                rt->PopAxisAlignedClip();

                // Scrollbar
                if (nFiltered > DROP_VISIBLE) {
                    float sbH = lh * (float)DROP_VISIBLE / (float)nFiltered;
                    float sbY = ly + lh * (float)dropScroll / (float)nFiltered;
                    FillRoundRect(lx+lw-11, sbY, 9, sbH, 1.f, t.bg);
                }
            }
        }

        rt->EndDraw();
    }

    // Returns slider rect for hit testing
    RECT SliderRect() const {
        return { (int)sliderX, (int)sliderY,
                 (int)(sliderX + sliderW), (int)(sliderY + sliderH) };
    }
};

static AppWindow g_app;

// ============================================================
//  Populate stations (D2D dropdown — just set flag)
// ============================================================
static void PopulateCombo() {
    if (g_app.stationsPopulated) return;
    std::lock_guard lk(g_state.mtx);
    if (!g_state.stationsReady) return;
    g_app.stationsPopulated = true;
}

// ============================================================
//  Window Procedure
// ============================================================
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {

    case WM_CREATE: {
        g_hwnd = hwnd;

        // Dark mode opt-in (Win11)
        BOOL dark = IsDarkMode() ? TRUE : FALSE;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

        g_app.CreateResources(hwnd);

        // Render timer (~60 FPS)
        SetTimer(hwnd, 1, 1000 / RENDER_FPS, nullptr);
        // Clock timer (1s)
        SetTimer(hwnd, 2, 1000, nullptr);
        // Cursor blink timer (500ms)
        SetTimer(hwnd, 3, 500, nullptr);

        // Start loader thread
        std::thread(StationLoaderThread, hwnd).detach();

        // Start playback thread (waits for playing==true)
        std::thread(PlaybackThread).detach();

        return 0;
    }

    case WM_STATIONS_LOADED:
        PopulateCombo();
        // Start online checker
        std::thread(OnlineCheckerThread, hwnd).detach();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_STATUS_UPDATE:
    case WM_META_UPDATE:
        {
            std::wstring artist, track;
            {
                std::lock_guard lk(g_state.mtx);
                artist = g_state.metaArtist;
                track  = g_state.metaTrack;
            }
            // Czyść starą okładkę natychmiast
            if (g_app.coverBitmap) {
                g_app.coverBitmap->Release();
                g_app.coverBitmap = nullptr;
            }
            // Pobierz okładkę jeśli mamy artystę i tytuł
            if (!artist.empty() && !track.empty()) {
                g_app.FetchCoverAsync(hwnd, artist, track);
            } else {
                // Brak metadanych — pokaż logo stacji
                int idx = g_state.stationIdx.load();
                if (idx != g_app.logoStationIdx) {
                    // Inne logo niż aktualnie — wyczyść stare i pobierz nowe
                    if (g_app.logoBitmap) {
                        g_app.logoBitmap->Release();
                        g_app.logoBitmap = nullptr;
                    }
                    g_app.FetchLogoAsync(hwnd, idx);
                }
            }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_COVER_READY:
        {
            auto* data    = reinterpret_cast<std::vector<BYTE>*>(lp);
            uint32_t tok  = (uint32_t)wp;
            // Odrzuć jeśli utwór się zmienił w międzyczasie
            if (tok == g_app.coverToken.load()) {
                if (g_app.coverBitmap) {
                    g_app.coverBitmap->Release();
                    g_app.coverBitmap = nullptr;
                }
                g_app.coverBitmap = g_app.DecodeCoverBitmap(*data);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            delete data;
        }
        return 0;

    case WM_LOGO_READY:
        {
            auto* data      = reinterpret_cast<std::vector<BYTE>*>(lp);
            uint32_t tok    = (uint32_t)(wp & 0xFFFFFFFF);
            int      sidx   = (int)((uint64_t)wp >> 32);
            if (tok == g_app.logoToken.load()) {
                if (g_app.logoBitmap) {
                    g_app.logoBitmap->Release();
                    g_app.logoBitmap = nullptr;
                }
                g_app.logoBitmap     = g_app.DecodeCoverBitmap(*data);
                g_app.logoStationIdx = sidx;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            delete data;
        }
        return 0;

    case WM_TIMER:
        // Re-check dark mode + redraw
        if (wp == 1 || wp == 2) {
            BOOL dark = IsDarkMode() ? TRUE : FALSE;
            DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        // Cursor blink
        if (wp == 3) {
            g_app.dropCursorVisible = !g_app.dropCursorVisible;
            if (g_app.dropOpen)
                InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        g_app.Render(hwnd);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;   // D2D handles background

    case WM_SIZE: {
        if (g_app.rt) {
            UINT w = LOWORD(lp), h = HIWORD(lp);
            g_app.rt->Resize({ w, h });
        }
        return 0;
    }

    case WM_COMMAND:
        // (nie używamy już natywnego combo)
        return 0;

    case WM_MOUSEWHEEL: {
        // Scroll dropdown gdy otwarty
        if (g_app.dropOpen) {
            int delta = GET_WHEEL_DELTA_WPARAM(wp) > 0 ? -1 : 1;
            int nFilt = (int)g_app.dropFiltered.size();
            int maxScroll = std::max(0, nFilt - AppWindow::DROP_VISIBLE);
            g_app.dropScroll = std::clamp(g_app.dropScroll + delta, 0, maxScroll);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        float mx = (float)GET_X_LPARAM(lp);
        float my = (float)GET_Y_LPARAM(lp);

        // ── Dropdown scrollbar hit (PRZED resztą logiki dropdownu) ──
        if (g_app.dropOpen) {
            int nFiltered = (int)g_app.dropFiltered.size();
            if (nFiltered > AppWindow::DROP_VISIBLE) {
                float lx = g_app.dropListL, ly = g_app.dropListT;
                float lw = g_app.dropListR - lx, lh = g_app.dropListB - ly;
                float sbH = lh * (float)AppWindow::DROP_VISIBLE / (float)nFiltered;
                float sbY = ly + lh * (float)g_app.dropScroll / (float)nFiltered;
                if (mx >= lx+lw-11 && mx <= lx+lw &&
                    my >= sbY && my <= sbY+sbH)
                {
                    g_app.dropSbDragging        = true;
                    g_app.dropSbDragOriginY      = my;
                    g_app.dropSbDragOriginScroll = g_app.dropScroll;
                    SetCapture(hwnd);
                    return 0;
                }
            }
        }

        // ── Dropdown kliknięcie ──────────────────────────────
        if (g_app.dropOpen &&
            mx >= g_app.dropListL && mx <= g_app.dropListR &&
            my >= g_app.dropListT && my <= g_app.dropListB)
        {
            int row = (int)((my - g_app.dropListT) / AppWindow::DROP_ITEM_H);
            int fi  = g_app.dropScroll + row;
            int nFilt = (int)g_app.dropFiltered.size();
            int sel = (fi >= 0 && fi < nFilt) ? g_app.dropFiltered[fi] : -1;
            std::lock_guard lk(g_state.mtx);
            int nSt = (int)g_state.stations.size();
            if (sel >= 0 && sel < nSt) {
                bool wasPlaying = g_state.playing.load();
                if (wasPlaying) g_state.playing = false;
                g_state.stationIdx = sel;
                g_state.metaTitle.clear();
                g_state.metaFull.clear();
                g_state.metaArtist.clear();
                g_state.metaTrack.clear();
                g_state.codecName.clear();
                g_state.sampleRate = 0;
                g_state.bitrate    = 0;
                if (g_app.logoBitmap) { g_app.logoBitmap->Release(); g_app.logoBitmap = nullptr; }
                g_app.logoStationIdx = -1;
                if (wasPlaying) {
                    g_state.playing = true;
                    g_state.status  = PlayerStatus::Buffering;
                    g_app.bufferStartMs = GetTickCount64();
                }
            }
            g_app.dropOpen  = false;
            g_app.dropHover = -1;
            g_app.dropFilter.clear();
            g_app.dropFiltered.clear();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        // Kliknięto w collapsed box — toggle
        if (mx >= g_app.dropRectL && mx <= g_app.dropRectR &&
            my >= g_app.dropRectT && my <= g_app.dropRectB)
        {
            g_app.dropOpen = !g_app.dropOpen;
            if (g_app.dropOpen) {
                g_app.dropFilter.clear();
                g_app.RebuildFilter(); // wypełnia dropFiltered wszystkimi stacjami
                int vis = AppWindow::DROP_VISIBLE;
                int nFilt = (int)g_app.dropFiltered.size();
                int sel = g_state.stationIdx.load();
                // znajdź pozycję wybranej stacji w dropFiltered
                auto it = std::find(g_app.dropFiltered.begin(), g_app.dropFiltered.end(), sel);
                int filtPos = (it != g_app.dropFiltered.end()) ? (int)(it - g_app.dropFiltered.begin()) : 0;
                g_app.dropScroll = std::clamp(filtPos - vis / 2, 0, std::max(0, nFilt - vis));
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        // Kliknięto poza — zamknij dropdown
        if (g_app.dropOpen) {
            g_app.dropOpen  = false;
            g_app.dropHover = -1;
            g_app.dropFilter.clear();
            g_app.dropFiltered.clear();
            InvalidateRect(hwnd, nullptr, FALSE);
        }

        // Button hit?
        if (mx >= g_app.btnRect.left && mx <= g_app.btnRect.right &&
            my >= g_app.btnRect.top  && my <= g_app.btnRect.bottom)
        {
            bool playing = g_state.playing.load();
            if (!playing) {
                // START
                g_state.playing = true;
                g_state.status  = PlayerStatus::Buffering;
                g_app.bufferStartMs = GetTickCount64();
            } else {
                // STOP
                g_state.playing = false;
                g_state.status  = PlayerStatus::Stop;
            }
            PostMessage(hwnd, WM_STATUS_UPDATE, 0, 0);
            InvalidateRect(hwnd, nullptr, FALSE);
        }

        // Prev button hit? (▲ = poprzednia stacja)
        if (mx >= g_app.btnPrevRect.left && mx <= g_app.btnPrevRect.right &&
            my >= g_app.btnPrevRect.top  && my <= g_app.btnPrevRect.bottom)
        {
            std::lock_guard lk(g_state.mtx);
            int n = (int)g_state.stations.size();
            if (n > 0) {
                bool wasPlaying = g_state.playing.load();
                if (wasPlaying) g_state.playing = false;
                int idx = g_state.stationIdx.load();
                g_state.stationIdx = (idx - 1 + n) % n;
                g_state.metaTitle.clear(); g_state.metaFull.clear();
                g_state.metaArtist.clear(); g_state.metaTrack.clear();
                g_state.codecName.clear(); g_state.sampleRate = 0; g_state.bitrate = 0;
                if (g_app.logoBitmap) { g_app.logoBitmap->Release(); g_app.logoBitmap = nullptr; }
                g_app.logoStationIdx = -1;
                if (wasPlaying) {
                    g_state.playing = true;
                    g_state.status  = PlayerStatus::Buffering;
                    g_app.bufferStartMs = GetTickCount64();
                }
            }
            PostMessage(hwnd, WM_STATUS_UPDATE, 0, 0);
            InvalidateRect(hwnd, nullptr, FALSE);
        }

        // Next button hit? (▼ = następna stacja)
        if (mx >= g_app.btnNextRect.left && mx <= g_app.btnNextRect.right &&
            my >= g_app.btnNextRect.top  && my <= g_app.btnNextRect.bottom)
        {
            std::lock_guard lk(g_state.mtx);
            int n = (int)g_state.stations.size();
            if (n > 0) {
                bool wasPlaying = g_state.playing.load();
                if (wasPlaying) g_state.playing = false;
                int idx = g_state.stationIdx.load();
                g_state.stationIdx = (idx + 1) % n;
                g_state.metaTitle.clear(); g_state.metaFull.clear();
                g_state.metaArtist.clear(); g_state.metaTrack.clear();
                g_state.codecName.clear(); g_state.sampleRate = 0; g_state.bitrate = 0;
                if (g_app.logoBitmap) { g_app.logoBitmap->Release(); g_app.logoBitmap = nullptr; }
                g_app.logoStationIdx = -1;
                if (wasPlaying) {
                    g_state.playing = true;
                    g_state.status  = PlayerStatus::Buffering;
                    g_app.bufferStartMs = GetTickCount64();
                }
            }
            PostMessage(hwnd, WM_STATUS_UPDATE, 0, 0);
            InvalidateRect(hwnd, nullptr, FALSE);
        }

        // Slider hit?
        {
            RECT sr = g_app.SliderRect();
            float slX = (float)sr.left;
            float slW = (float)(sr.right - sr.left);
            if (mx >= slX - 10 && mx <= slX + slW + 10 &&
                my >= sr.top - 10 && my <= sr.bottom + 10)
            {
                g_app.sliderDragging = true;
                SetCapture(hwnd);
                float val = (mx - slX) / slW;
                val = std::clamp(val, 0.f, 1.f);
                g_app.sliderVal = val;
                g_state.volume  = val;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;
    }

    case WM_MOUSEMOVE: {
        float mx = (float)GET_X_LPARAM(lp);
        float my = (float)GET_Y_LPARAM(lp);

        // Dropdown hover
        if (g_app.dropOpen) {
            if (mx >= g_app.dropListL && mx <= g_app.dropListR &&
                my >= g_app.dropListT && my <= g_app.dropListB) {
                int row = (int)((my - g_app.dropListT) / AppWindow::DROP_ITEM_H);
                g_app.dropHover = g_app.dropScroll + row;
            } else {
                g_app.dropHover = -1;
            }
        }

        // Button hover
        bool wasHover = g_app.btnHover;
        g_app.btnHover = (mx >= g_app.btnRect.left && mx <= g_app.btnRect.right &&
                          my >= g_app.btnRect.top  && my <= g_app.btnRect.bottom);
        bool wasPrevHover = g_app.btnPrevHover;
        bool wasNextHover = g_app.btnNextHover;
        g_app.btnPrevHover = (mx >= g_app.btnPrevRect.left && mx <= g_app.btnPrevRect.right &&
                              my >= g_app.btnPrevRect.top  && my <= g_app.btnPrevRect.bottom);
        g_app.btnNextHover = (mx >= g_app.btnNextRect.left && mx <= g_app.btnNextRect.right &&
                              my >= g_app.btnNextRect.top  && my <= g_app.btnNextRect.bottom);
        if (wasHover != g_app.btnHover || wasPrevHover != g_app.btnPrevHover || wasNextHover != g_app.btnNextHover)
            InvalidateRect(hwnd, nullptr, FALSE);

        // Dropdown scrollbar drag
        if (g_app.dropSbDragging) {
            int nFiltered = (int)g_app.dropFiltered.size();
            if (nFiltered > AppWindow::DROP_VISIBLE) {
                float lh = g_app.dropListB - g_app.dropListT;
                float pixelsPerItem = lh / (float)nFiltered;
                int delta = (int)((my - g_app.dropSbDragOriginY) / pixelsPerItem + 0.5f);
                int maxScroll = nFiltered - AppWindow::DROP_VISIBLE;
                g_app.dropScroll = std::clamp(g_app.dropSbDragOriginScroll + delta, 0, maxScroll);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }

        if (g_app.sliderDragging) {
            RECT sr = g_app.SliderRect();
            float slX = (float)sr.left;
            float slW = (float)(sr.right - sr.left);
            float val = (mx - slX) / slW;
            val = std::clamp(val, 0.f, 1.f);
            g_app.sliderVal = val;
            g_state.volume  = val;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_LBUTTONUP:
        if (g_app.dropSbDragging) {
            g_app.dropSbDragging = false;
            ReleaseCapture();
        }
        if (g_app.sliderDragging) {
            g_app.sliderDragging = false;
            ReleaseCapture();
        }
        return 0;

    case WM_KEYDOWN: {
        // Klawiatura działa tylko gdy dropdown jest zamknięty
        // (gdy otwarty — WM_CHAR obsługuje wpisywanie filtra)
        if (!g_app.dropOpen) {
            switch (wp) {

            case VK_SPACE: {
                // Spacja = START / STOP
                bool playing = g_state.playing.load();
                if (!playing) {
                    g_state.playing = true;
                    g_state.status  = PlayerStatus::Buffering;
                    g_app.bufferStartMs = GetTickCount64();
                } else {
                    g_state.playing = false;
                    g_state.status  = PlayerStatus::Stop;
                }
                PostMessage(hwnd, WM_STATUS_UPDATE, 0, 0);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }

            case VK_UP: {
                // Strzałka góra = poprzednia stacja ▲
                std::lock_guard lk(g_state.mtx);
                int n = (int)g_state.stations.size();
                if (n > 0) {
                    bool wasPlaying = g_state.playing.load();
                    if (wasPlaying) g_state.playing = false;
                    int idx = g_state.stationIdx.load();
                    g_state.stationIdx = (idx - 1 + n) % n;
                    g_state.metaTitle.clear();  g_state.metaFull.clear();
                    g_state.metaArtist.clear(); g_state.metaTrack.clear();
                    g_state.codecName.clear();  g_state.sampleRate = 0; g_state.bitrate = 0;
                    // Wyczyść logo — nowa stacja
                    if (g_app.logoBitmap) { g_app.logoBitmap->Release(); g_app.logoBitmap = nullptr; }
                    g_app.logoStationIdx = -1;
                    if (wasPlaying) {
                        g_state.playing = true;
                        g_state.status  = PlayerStatus::Buffering;
                        g_app.bufferStartMs = GetTickCount64();
                    }
                }
                PostMessage(hwnd, WM_STATUS_UPDATE, 0, 0);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }

            case VK_DOWN: {
                // Strzałka dół = następna stacja ▼
                std::lock_guard lk(g_state.mtx);
                int n = (int)g_state.stations.size();
                if (n > 0) {
                    bool wasPlaying = g_state.playing.load();
                    if (wasPlaying) g_state.playing = false;
                    int idx = g_state.stationIdx.load();
                    g_state.stationIdx = (idx + 1) % n;
                    g_state.metaTitle.clear();  g_state.metaFull.clear();
                    g_state.metaArtist.clear(); g_state.metaTrack.clear();
                    g_state.codecName.clear();  g_state.sampleRate = 0; g_state.bitrate = 0;
                    // Wyczyść logo — nowa stacja
                    if (g_app.logoBitmap) { g_app.logoBitmap->Release(); g_app.logoBitmap = nullptr; }
                    g_app.logoStationIdx = -1;
                    if (wasPlaying) {
                        g_state.playing = true;
                        g_state.status  = PlayerStatus::Buffering;
                        g_app.bufferStartMs = GetTickCount64();
                    }
                }
                PostMessage(hwnd, WM_STATUS_UPDATE, 0, 0);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }

            } // switch
        }
        return 0;
    }

    case WM_CHAR: {
        if (g_app.dropOpen) {
            if (wp == VK_BACK) {
                if (!g_app.dropFilter.empty())
                    g_app.dropFilter.pop_back();
            } else if (wp == VK_ESCAPE) {
                g_app.dropOpen = false;
                g_app.dropFilter.clear();
                g_app.dropFiltered.clear();
            } else if (wp >= 32) {
                g_app.dropFilter += (wchar_t)wp;
            }
            g_app.RebuildFilter();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED: {
        // Dark mode changed
        BOOL dark = IsDarkMode() ? TRUE : FALSE;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_GETMINMAXINFO: {
        MINMAXINFO* mm = (MINMAXINFO*)lp;
        mm->ptMinTrackSize = { WIN_W, WIN_H };
        mm->ptMaxTrackSize = { WIN_W, WIN_H };
        return 0;
    }

    case WM_DESTROY:
        g_state.stopRequested = true;
        g_state.playing       = false;
        ++g_app.coverToken;   // anuluj ewentualny oczekujący wątek
        if (g_app.coverBitmap) { g_app.coverBitmap->Release(); g_app.coverBitmap = nullptr; }
        if (g_app.wicFactory)  { g_app.wicFactory->Release();  g_app.wicFactory  = nullptr; }
        if (g_app.logoBitmap) {
            g_app.logoBitmap->Release();
            g_app.logoBitmap = nullptr;
        }
        if (g_app.fontCollDSEG) {
            g_app.fontCollDSEG->Release();
            g_app.fontCollDSEG = nullptr;
        }
        if (g_app.fontLoaderDSEG) {
            g_app.dwFactory->UnregisterFontCollectionLoader(g_app.fontLoaderDSEG);
            g_app.fontLoaderDSEG->Release();
            g_app.fontLoaderDSEG = nullptr;
        }
        KillTimer(hwnd, 1);
        KillTimer(hwnd, 2);
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProc(hwnd, msg, wp, lp);
}

// ============================================================
//  WinMain
// ============================================================
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmdShow) {
    // Direct2D wymaga STA (apartment threaded)
    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(hrCom)) {
        wchar_t buf[128];
        swprintf_s(buf, L"CoInitializeEx failed: 0x%08X", (unsigned)hrCom);
        MessageBoxW(nullptr, buf, L"Radio Tokarz - blad startowy", MB_ICONERROR);
        return 1;
    }
    SetProcessDPIAware();

    // Load dark mode API
    HMODULE hUxTheme = LoadLibraryW(L"uxtheme.dll");
    if (hUxTheme)
        pfnShouldAppsUseDarkMode =
            reinterpret_cast<ShouldAppsUseDarkMode_t>(
                GetProcAddress(hUxTheme, MAKEINTRESOURCEA(132)));

    // FFmpeg init (implicit in newer versions, but explicit for older)
    // avformat_network_init(); // deprecated in ffmpeg 4.0+

    // Init volume
    g_app.sliderVal = 1.0f;
    g_state.volume  = 1.0f;

    // Register window class
    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.hIcon         = LoadIcon(hInst, MAKEINTRESOURCE(IDI_RADIO));
    wc.hIconSm       = LoadIcon(hInst, MAKEINTRESOURCE(IDI_RADIO));
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = WINDOW_CLASS;
    RegisterClassExW(&wc);

    // Compute centered window position
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);

    HWND hwnd = CreateWindowExW(
        WS_EX_APPWINDOW,
        WINDOW_CLASS, WINDOW_TITLE,
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        (sw - WIN_W) / 2, (sh - WIN_H) / 2,
        WIN_W, WIN_H,
        nullptr, nullptr, hInst, nullptr);

    if (!hwnd) {
        wchar_t buf[128];
        swprintf_s(buf, L"CreateWindow failed: 0x%08X", GetLastError());
        MessageBoxW(nullptr, buf, L"Radio Tokarz - blad startowy", MB_ICONERROR);
        CoUninitialize();
        return 1;
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessage(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    CoUninitialize();
    return (int)msg.wParam;
}
