#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

// أجهزة الإدخال الصوتي عبر PortAudio (core/audio_devices.py): ويندوز يعرض
// الجهاز الواحد مرة لكل واجهة (MME وDirectSound وWASAPI)، فتُجمع ويُختار
// أفضل واجهة لكل جهاز.
namespace ump::audio_devices {

struct Alternative {
    int index = -1;
    std::string hostApi;
    int nativeRate = 0;
    int maxChannels = 0;
};

struct Device {
    std::string name;
    int index = -1;
    std::string hostApi;
    int nativeRate = 0;
    int maxChannels = 0;
    double latencyMs = 0;
    std::vector<Alternative> alternatives;
};

// تهيئة PortAudio مرة واحدة طوال عمر البرنامج.
bool initialize();
std::vector<Device> groupDevices();
int defaultInputDevice();
bool isWasapi(int deviceIndex);
// المعدلات التي يقبلها الجهاز فعلًا، الأعلى أولًا.
std::vector<int> supportedRates(int deviceIndex, int channels, int nativeRate);
struct Profile {
    int sampleRate = 44100;
    int channels = 1;
    int bitDepth = 16;
};
Profile recommendedProfile(const Device& device, const std::vector<int>& rates);
bool looksLikeSystemAudio(const std::string& name);
std::string groupingKey(const std::string& name);

// مستوى المايكروفون في ويندوز (core/mic_level.py)، من 0 إلى 100.
class MicLevel {
public:
    static std::unique_ptr<MicLevel> open(const std::string& deviceName);
    ~MicLevel();
    std::optional<int> get() const;
    bool set(int percent);
    bool hardware() const { return hardware_; }

private:
    MicLevel() = default;
    void* volume_ = nullptr;  // IAudioEndpointVolume
    bool hardware_ = false;
};

}  // namespace ump::audio_devices
