#include <catch2/catch_test_macros.hpp>

#include "platform/mac/CoreAudioDevices.h"
#include "platform/mac/FixomicDevices.h"

#include <algorithm>

using fixomic::mac::AudioDeviceInfo;
using fixomic::mac::filterSelectableInputs;

namespace {

AudioDeviceInfo device(AudioObjectID id, const char* uid, const char* name, int inputs)
{
    return AudioDeviceInfo{id, uid, name, inputs, {44100.0, 48000.0}};
}

std::vector<juce::String> uids(const std::vector<AudioDeviceInfo>& devices)
{
    std::vector<juce::String> result;
    for (const auto& d : devices)
        result.push_back(d.uid);
    return result;
}

} // namespace

TEST_CASE("filterSelectableInputs drops fixomic devices and devices without inputs", "[devices]")
{
    const std::vector<AudioDeviceInfo> all{
        device(10, "BuiltInHeadphoneInputDevice", "Microfono esterno", 1),
        device(11, fixomic::devices::kMicUid, fixomic::devices::kMicName, 2),
        device(12, "BuiltInSpeakerDevice", "Altoparlanti MacBook Air", 0),
        device(13, "BuiltInMicrophoneDevice", "Microfono MacBook Air", 1),
        device(14, fixomic::devices::kBridgeUid, fixomic::devices::kBridgeName, 0),
        device(15, "AppleUSBAudioEngine:HyperX:1", "HyperX Cloud", 2),
    };

    const auto selectable = filterSelectableInputs(all);

    REQUIRE(uids(selectable)
            == std::vector<juce::String>{"BuiltInHeadphoneInputDevice", "BuiltInMicrophoneDevice",
                                         "AppleUSBAudioEngine:HyperX:1"});
    REQUIRE(selectable[0].id == 10);
    REQUIRE(selectable[1].name == "Microfono MacBook Air");
    REQUIRE(selectable[2].inputChannels == 2);
    REQUIRE(selectable[2].sampleRates == std::vector<double>{44100.0, 48000.0});
}

TEST_CASE("filterSelectableInputs drops fixomic's own private aggregate devices", "[devices]")
{
    // A process sees its own private aggregates in the device list; ours are fixomic_-prefixed.
    const std::vector<AudioDeviceInfo> all{
        device(20, "fixomic_aggregate_6A0F5E1C", "fixomic Aggregate", 3),
        device(21, "BuiltInMicrophoneDevice", "Microfono MacBook Air", 1),
    };
    REQUIRE(uids(filterSelectableInputs(all)) == std::vector<juce::String>{"BuiltInMicrophoneDevice"});
}

TEST_CASE("filterSelectableInputs keeps a device whose UID only contains fixomic", "[devices]")
{
    const std::vector<AudioDeviceInfo> all{device(30, "USB:my-fixomic_mic", "Someone's mic", 1)};
    REQUIRE(filterSelectableInputs(all).size() == 1);
}

TEST_CASE("filterSelectableInputs on an empty list", "[devices]")
{
    REQUIRE(filterSelectableInputs({}).empty());
}

TEST_CASE("listInputDevices never lists fixomic devices", "[devices][hardware]")
{
    const auto inputs = fixomic::mac::listInputDevices();
    REQUIRE_FALSE(inputs.empty());
    for (const auto& d : inputs) {
        REQUIRE_FALSE(d.uid.startsWith("fixomic_"));
        REQUIRE(d.inputChannels > 0);
    }
}

TEST_CASE("findDeviceByUid resolves the hidden fixomic Bridge", "[devices][hardware]")
{
    REQUIRE(fixomic::mac::findDeviceByUid(fixomic::devices::kBridgeUid).has_value());
    REQUIRE_FALSE(fixomic::mac::findDeviceByUid("fixomic_no_such_device").has_value());
}

TEST_CASE("volumeElement: the main volume, else the captured channel's own, never another's", "[devices]")
{
    using fixomic::mac::volumeElement;
    // The built-in and headset microphones, most USB microphones.
    REQUIRE(volumeElement(true, {false}, 0) == std::optional<AudioObjectPropertyElement>(0u));
    REQUIRE(volumeElement(true, {true, true}, 1) == std::optional<AudioObjectPropertyElement>(0u));
    // An interface with a gain per input: only the one fixomic captures (channel 1 -> element 2), so the
    // other input (a guitar, a second microphone) keeps its gain.
    REQUIRE(volumeElement(false, {true, true}, 1) == std::optional<AudioObjectPropertyElement>(2u));
    REQUIRE(volumeElement(false, {true, true}, 0) == std::optional<AudioObjectPropertyElement>(1u));
    // The captured channel has no gain of its own: not adjustable, even if another channel has one.
    REQUIRE_FALSE(volumeElement(false, {false, true, true}, 0).has_value());
    REQUIRE_FALSE(volumeElement(false, {false, false}, 0).has_value());
    REQUIRE_FALSE(volumeElement(false, {}, 0).has_value());
    REQUIRE_FALSE(volumeElement(false, {true}, 3).has_value());   // a channel the device no longer has
}

TEST_CASE("inputVolume reads the built-in microphone's volume, 0..1 with its decibels", "[devices][hardware]")
{
    const auto devices = fixomic::mac::listInputDevices();
    const auto builtIn = std::find_if(devices.begin(), devices.end(),
                                      [](const AudioDeviceInfo& d) { return d.uid == "BuiltInMicrophoneDevice"; });
    REQUIRE(builtIn != devices.end());
    const auto element = fixomic::mac::inputVolumeElement(builtIn->id, 0);
    REQUIRE(element == std::optional<AudioObjectPropertyElement>(kAudioObjectPropertyElementMain));
    const auto volume = fixomic::mac::inputVolume(builtIn->id, *element);
    REQUIRE(volume.has_value());
    REQUIRE(volume->scalar >= 0.0f);
    REQUIRE(volume->scalar <= 1.0f);
    REQUIRE(volume->decibels.has_value());
    REQUIRE_FALSE(fixomic::mac::inputVolumeElement(kAudioObjectUnknown, 0).has_value());
}

TEST_CASE("deviceOutputLatencySeconds reads what an output device says about its own latency", "[devices]")
{
    // No such device: nothing to say.
    REQUIRE_FALSE(fixomic::mac::deviceOutputLatencySeconds(kAudioObjectUnknown).has_value());

    // The default output, if the machine has one: its buffer alone is some milliseconds, and no real
    // output is seconds late.
    AudioObjectPropertyAddress address{kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
    AudioObjectID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, &device) != noErr
        || device == kAudioObjectUnknown)
        SKIP("no default output device");
    const auto latency = fixomic::mac::deviceOutputLatencySeconds(device);
    REQUIRE(latency.has_value());
    REQUIRE(*latency > 0.0005);
    REQUIRE(*latency < 3.0);
}
