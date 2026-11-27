#include "core/alert_tone.h"

#include <windows.h>
#include <mmsystem.h>

#include <atomic>
#include <cmath>
#include <thread>

#include "app/paths.h"

namespace ump::alert_tone {

namespace {

constexpr int kRate = 44100;
std::atomic<bool> playing{false};

std::vector<short> render(Kind kind) {
    // نغمات قصيرة بحواف ناعمة حتى لا تطقطق
    struct Beep {
        double hz;
        double seconds;
        double gap;
    };
    std::vector<Beep> beeps;
    switch (kind) {
        case Kind::Loud:
            beeps = {{988, 0.09, 0.06}, {988, 0.09, 0.0}};
            break;
        case Kind::Clipped:
            beeps = {{1319, 0.06, 0.04}, {1319, 0.06, 0.04}, {1319, 0.06, 0.0}};
            break;
        case Kind::Silent:
            beeps = {{392, 0.35, 0.0}};
            break;
    }
    std::vector<short> samples;
    for (const auto& beep : beeps) {
        const int count = static_cast<int>(beep.seconds * kRate);
        const int edge = kRate / 200;  // 5 ms
        for (int i = 0; i < count; ++i) {
            double envelope = 1.0;
            if (i < edge) {
                envelope = static_cast<double>(i) / edge;
            } else if (count - i < edge) {
                envelope = static_cast<double>(count - i) / edge;
            }
            samples.push_back(static_cast<short>(9000 * envelope * std::sin(2 * 3.14159265358979 * beep.hz * i / kRate)));
        }
        samples.insert(samples.end(), static_cast<std::size_t>(beep.gap * kRate), 0);
    }
    return samples;
}

}  // namespace

std::vector<std::string> outputDevices() {
    std::vector<std::string> names;
    const UINT count = waveOutGetNumDevs();
    for (UINT i = 0; i < count; ++i) {
        WAVEOUTCAPSW caps{};
        if (waveOutGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            names.push_back(paths::toUtf8(caps.szPname));
        }
    }
    return names;
}

void play(const std::string& device, Kind kind) {
    UINT id = WAVE_MAPPER;
    const UINT count = waveOutGetNumDevs();
    for (UINT i = 0; i < count; ++i) {
        WAVEOUTCAPSW caps{};
        if (waveOutGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR && paths::toUtf8(caps.szPname) == device) {
            id = i;
            break;
        }
    }
    if (id == WAVE_MAPPER || playing.exchange(true)) {
        return;  // الجهاز غير موجود، أو نغمة تُعزف الآن
    }
    std::thread([id, kind] {
        std::vector<short> samples = render(kind);
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = 1;
        format.nSamplesPerSec = kRate;
        format.wBitsPerSample = 16;
        format.nBlockAlign = 2;
        format.nAvgBytesPerSec = kRate * 2;
        HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HWAVEOUT out = nullptr;
        if (waveOutOpen(&out, id, &format, reinterpret_cast<DWORD_PTR>(done), 0, CALLBACK_EVENT) == MMSYSERR_NOERROR) {
            WaitForSingleObject(done, 1000);  // حدث الفتح
            WAVEHDR header{};
            header.lpData = reinterpret_cast<LPSTR>(samples.data());
            header.dwBufferLength = static_cast<DWORD>(samples.size() * sizeof(short));
            waveOutPrepareHeader(out, &header, sizeof(header));
            waveOutWrite(out, &header, sizeof(header));
            for (int wait = 0; wait < 40 && !(header.dwFlags & WHDR_DONE); ++wait) {
                WaitForSingleObject(done, 100);
            }
            waveOutReset(out);
            waveOutUnprepareHeader(out, &header, sizeof(header));
            waveOutClose(out);
        }
        CloseHandle(done);
        playing = false;
    }).detach();
}

}  // namespace ump::alert_tone
