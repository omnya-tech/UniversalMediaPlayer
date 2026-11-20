#include "core/audio_devices.h"

#include <windows.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>

#include <portaudio.h>
#include <pa_win_wasapi.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <regex>
#include <set>

#include "core/arabic_text.h"

namespace ump::audio_devices {
namespace {

// PKEY_Device_FriendlyName: اسم الجهاز كما في إعدادات الصوت
const PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

const std::vector<std::string> kApiPriority = {"Windows WASAPI", "Windows DirectSound", "MME"};
const std::vector<int> kFallbackRates = {48000, 44100, 32000, 22050, 16000, 8000};

int apiRank(const std::string& api) {
    const auto found = std::find(kApiPriority.begin(), kApiPriority.end(), api);
    return static_cast<int>(found - kApiPriority.begin());
}

// أسماء WDM-KS فيها مسار التعريف؛ الاسم المفيد في آخر قوس.
std::string cleanName(const std::string& raw) {
    std::string name = arabic::join(arabic::split(raw));
    static const std::regex driverPath(R"(@[^;]*;[^;]*;?\s*\(([^)]+)\))");
    std::smatch match;
    if (std::regex_search(name, match, driverPath)) {
        return arabic::join(arabic::split(match[1].str()));
    }
    return name;
}

bool isVirtual(const std::string& name) {
    static const std::vector<std::string> markers = {
        "sound mapper", "primary sound capture driver", "مخطط صوت", "محوّل الصوت الأساسي", "محول الصوت الأساسي",
        "برنامج تشغيل التقاط الصوت", "mappeur de sons", "primärer soundaufnahmetreiber", "soundzuordnung",
        "asignador de sonido", "mapeador de som"};
    const std::string lowered = arabic::foldCase(name);
    return std::any_of(markers.begin(), markers.end(),
                       [&](const std::string& marker) { return lowered.find(marker) != std::string::npos; });
}

PaWasapiStreamInfo sharedInfo() {
    PaWasapiStreamInfo info{};
    info.size = sizeof(info);
    info.hostApiType = paWASAPI;
    info.version = 1;
    info.flags = paWinWasapiAutoConvert;
    return info;
}

bool formatSupported(int device, int rate, int channels, bool wasapiShared) {
    PaStreamParameters input{};
    input.device = device;
    input.channelCount = channels;
    input.sampleFormat = paInt16;
    const PaDeviceInfo* info = Pa_GetDeviceInfo(device);
    input.suggestedLatency = info ? info->defaultLowInputLatency : 0.05;
    PaWasapiStreamInfo wasapi = sharedInfo();
    input.hostApiSpecificStreamInfo = wasapiShared ? &wasapi : nullptr;
    return Pa_IsFormatSupported(&input, nullptr, rate) == paFormatIsSupported;
}

}  // namespace

bool initialize() {
    static const bool ready = Pa_Initialize() == paNoError;
    return ready;
}

std::string groupingKey(const std::string& name) {
    // يقصّ على 31 حرفًا كما تفعل MME، ويحذف العلامات
    std::wstring trimmed = arabic::widen(arabic::join(arabic::split(name)));
    if (trimmed.size() > 31) {
        trimmed.resize(31);
    }
    std::wstring kept;
    for (const wchar_t ch : arabic::widen(arabic::foldCase(arabic::narrow(trimmed)))) {
        if (arabic::isWordChar(ch) || ch == L' ') {
            kept.push_back(ch);
        }
    }
    return arabic::join(arabic::split(arabic::narrow(kept)));
}

std::vector<Device> groupDevices() {
    std::vector<Device> devices;
    if (!initialize()) {
        return devices;
    }
    std::map<std::string, std::vector<Device>> groups;
    std::vector<std::string> order;
    const int count = Pa_GetDeviceCount();
    for (int index = 0; index < count; ++index) {
        const PaDeviceInfo* info = Pa_GetDeviceInfo(index);
        if (!info || info->maxInputChannels <= 0) {
            continue;
        }
        const PaHostApiInfo* api = Pa_GetHostApiInfo(info->hostApi);
        const std::string apiName = api && api->name ? api->name : "";
        if (apiName == "Windows WDM-KS") {
            continue;
        }
        Device entry;
        entry.name = cleanName(info->name ? info->name : "");
        entry.index = index;
        entry.hostApi = apiName;
        entry.nativeRate = static_cast<int>(std::lround(info->defaultSampleRate));
        entry.maxChannels = info->maxInputChannels;
        entry.latencyMs = info->defaultLowInputLatency * 1000;
        if (entry.name.empty() || isVirtual(entry.name)) {
            continue;
        }
        const std::string key = groupingKey(entry.name);
        if (!groups.count(key)) {
            order.push_back(key);
        }
        groups[key].push_back(entry);
    }
    for (const auto& key : order) {
        auto group = groups[key];
        std::stable_sort(group.begin(), group.end(), [](const Device& a, const Device& b) {
            return std::make_pair(apiRank(a.hostApi), a.latencyMs) < std::make_pair(apiRank(b.hostApi), b.latencyMs);
        });
        Device best = group.front();
        for (const auto& entry : group) {
            if (arabic::length(entry.name) > arabic::length(best.name)) {
                best.name = entry.name;  // MME تقصّ الأسماء: الأطول هو الكامل
            }
        }
        for (std::size_t i = 1; i < group.size(); ++i) {
            best.alternatives.push_back({group[i].index, group[i].hostApi, group[i].nativeRate, group[i].maxChannels});
        }
        devices.push_back(best);
    }
    std::sort(devices.begin(), devices.end(),
              [](const Device& a, const Device& b) { return arabic::foldCase(a.name) < arabic::foldCase(b.name); });
    return devices;
}

int defaultInputDevice() { return initialize() ? Pa_GetDefaultInputDevice() : -1; }

bool isWasapi(int deviceIndex) {
    const PaDeviceInfo* info = Pa_GetDeviceInfo(deviceIndex);
    const PaHostApiInfo* api = info ? Pa_GetHostApiInfo(info->hostApi) : nullptr;
    return api && api->type == paWASAPI;
}

std::vector<int> supportedRates(int deviceIndex, int channels, int nativeRate) {
    std::vector<int> candidates;
    if (nativeRate > 0) {
        candidates.push_back(nativeRate);
    }
    for (const int rate : kFallbackRates) {
        if (rate != nativeRate) {
            candidates.push_back(rate);
        }
    }
    const bool wasapi = isWasapi(deviceIndex);
    std::set<int, std::greater<>> working;
    for (const int rate : candidates) {
        if (formatSupported(deviceIndex, rate, channels, false) ||
            (wasapi && formatSupported(deviceIndex, rate, channels, true))) {
            working.insert(rate);
        }
    }
    return {working.begin(), working.end()};
}

Profile recommendedProfile(const Device& device, const std::vector<int>& rates) {
    // ما يعطيه الجهاز بلا تحويل ما دام معقولًا (حتى 48 كيلوهرتز)
    std::vector<int> sensible;
    for (const int rate : rates) {
        if (rate <= 48000) {
            sensible.push_back(rate);
        }
    }
    Profile profile;
    if (device.nativeRate && std::find(sensible.begin(), sensible.end(), device.nativeRate) != sensible.end()) {
        profile.sampleRate = device.nativeRate;
    } else if (!sensible.empty()) {
        profile.sampleRate = *std::max_element(sensible.begin(), sensible.end());
    } else if (!rates.empty()) {
        profile.sampleRate = *std::min_element(rates.begin(), rates.end());
    } else {
        profile.sampleRate = device.nativeRate ? device.nativeRate : 44100;
    }
    profile.channels = device.maxChannels >= 2 && looksLikeSystemAudio(device.name) ? 2 : 1;
    profile.channels = std::min(profile.channels, std::max(1, device.maxChannels));
    return profile;
}

bool looksLikeSystemAudio(const std::string& name) {
    static const std::vector<std::string> hints = {
        "stereo mix", "stereo", "what u hear", "wave out", "line", "mix", "loopback", "what you hear",
        "مزيج ستيريو", "ستيريو", "مزيج", "صوت النظام", "stereomix", "mixage stéréo", "mezcla estéreo",
        "mistura estéreo", "stereo-mix"};
    const std::string lowered = arabic::foldCase(name);
    return std::any_of(hints.begin(), hints.end(),
                       [&](const std::string& hint) { return lowered.find(hint) != std::string::npos; });
}

// ===================================================================== MicLevel

std::unique_ptr<MicLevel> MicLevel::open(const std::string& deviceName) {
    if (deviceName.empty()) {
        return nullptr;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const std::string wanted = groupingKey(deviceName);
    IMMDeviceEnumerator* enumerator = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void**>(&enumerator)))) {
        return nullptr;
    }
    std::unique_ptr<MicLevel> result;
    IMMDeviceCollection* collection = nullptr;
    if (SUCCEEDED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &collection))) {
        UINT count = 0;
        collection->GetCount(&count);
        for (UINT position = 0; position < count && !result; ++position) {
            IMMDevice* device = nullptr;
            if (FAILED(collection->Item(position, &device))) {
                continue;
            }
            IPropertyStore* store = nullptr;
            std::string name;
            if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store))) {
                PROPVARIANT value;
                PropVariantInit(&value);
                if (SUCCEEDED(store->GetValue(kFriendlyName, &value)) && value.vt == VT_LPWSTR) {
                    name = arabic::narrow(value.pwszVal);
                }
                PropVariantClear(&value);
                store->Release();
            }
            if (groupingKey(name) == wanted) {
                IAudioEndpointVolume* volume = nullptr;
                if (SUCCEEDED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                               reinterpret_cast<void**>(&volume)))) {
                    result.reset(new MicLevel());
                    result->volume_ = volume;
                    DWORD support = 0;
                    if (SUCCEEDED(volume->QueryHardwareSupport(&support))) {
                        result->hardware_ = (support & ENDPOINT_HARDWARE_SUPPORT_VOLUME) != 0;
                    }
                }
            }
            device->Release();
        }
        collection->Release();
    }
    enumerator->Release();
    return result;
}

MicLevel::~MicLevel() {
    if (volume_) {
        static_cast<IAudioEndpointVolume*>(volume_)->Release();
    }
}

std::optional<int> MicLevel::get() const {
    float level = 0;
    if (!volume_ || FAILED(static_cast<IAudioEndpointVolume*>(volume_)->GetMasterVolumeLevelScalar(&level))) {
        return std::nullopt;
    }
    return static_cast<int>(std::lround(level * 100));
}

bool MicLevel::set(int percent) {
    percent = std::clamp(percent, 0, 100);
    return volume_ &&
           SUCCEEDED(static_cast<IAudioEndpointVolume*>(volume_)->SetMasterVolumeLevelScalar(percent / 100.0f, nullptr));
}

}  // namespace ump::audio_devices
