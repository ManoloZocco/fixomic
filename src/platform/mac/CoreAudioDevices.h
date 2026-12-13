#pragma once

// Core Audio device enumeration and property listening. Plain C++ interface (usable from .cpp);
// implemented in CoreAudioDevices.mm.

#include <CoreAudio/AudioHardware.h>
#include <juce_core/juce_core.h>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace fixomic::mac {

struct AudioDeviceInfo {
    AudioObjectID id;
    juce::String uid, name;
    int inputChannels;
    std::vector<double> sampleRates;  // nominal rates the device offers, ascending
};

// Devices the user may pick as microphone: drops every device whose UID starts with "fixomic_"
// (fixomic Mic, fixomic Bridge and fixomic's own private aggregates, which this process sees in
// its own device list) and every device without input channels. Keeps the order.
std::vector<AudioDeviceInfo> filterSelectableInputs(std::vector<AudioDeviceInfo> all);

// = filterSelectableInputs(every device in kAudioHardwarePropertyDevices).
std::vector<AudioDeviceInfo> listInputDevices();

// kAudioHardwarePropertyTranslateUIDToDevice: also finds hidden devices (fixomic Bridge).
std::optional<AudioObjectID> findDeviceByUid(const juce::String& uid);

// ---- input volume ------------------------------------------------------------------------------
// The volume macOS shows for an input device (System Settings > Sound > Input, Audio MIDI Setup): the
// gain before the converter on built-in and headset microphones, so lowering it is what fixes a signal
// that clips. Shared with every app and with macOS.

struct InputVolume {
    float scalar = 0.0f;              // kAudioDevicePropertyVolumeScalar, 0..1: macOS's slider position
    std::optional<float> decibels;    // kAudioDevicePropertyVolumeDecibels; nullopt when not stated
    // Exact: a change of any size is a change to show.
    bool operator==(const InputVolume& other) const
    {
        return juce::exactlyEqual(scalar, other.scalar) && decibels.has_value() == other.decibels.has_value()
               && (!decibels || juce::exactlyEqual(*decibels, *other.decibels));
    }
};

// The element that carries the input volume of the channel fixomic captures. `mainSettable`: the main
// element (0) has a settable volume; `channelSettable[i]`: channel i's element (i + 1) has one. The main
// one when it exists (the built-in and headset microphones, most USB microphones), else the configured
// `channel`'s own (an audio interface with a gain per input); nullopt when that one has none either.
// Never another channel's: on an interface the other inputs (a guitar, a second microphone) keep their
// gains.
std::optional<AudioObjectPropertyElement> volumeElement(bool mainSettable, const std::vector<bool>& channelSettable,
                                                        int channel);
// volumeElement() of a real device and its configured `channel` (0-based); nullopt when macOS cannot set
// that volume or the device is gone. A handful of HAL queries: cache it per device and channel.
std::optional<AudioObjectPropertyElement> inputVolumeElement(AudioObjectID device, int channel);

// The volume on `element` (from inputVolumeElement); nullopt when it cannot be read.
std::optional<InputVolume> inputVolume(AudioObjectID device, AudioObjectPropertyElement element);
// Sets it (`scalar` clamped to 0..1). False when the HAL refused it.
bool setInputVolume(AudioObjectID device, AudioObjectPropertyElement element, float scalar);

// ---- output latency ----------------------------------------------------------------------------

// How long a sample written to `device`'s output takes to come out of it: its own latency, its safety
// offset, its buffer and its (largest) output stream's latency, over its nominal sample rate. What the
// device says about itself: the latency of a Bluetooth or AirPlay speaker is as true as the device makes
// it. nullopt when the device is gone or states no sample rate. A handful of HAL queries: never from a
// real-time thread.
std::optional<double> deviceOutputLatencySeconds(AudioObjectID device);

// RAII wrapper around AudioObjectAddPropertyListenerBlock. The callback runs on the main queue
// and never after the watcher has been destroyed (destroy it on the main thread). The HAL calls the
// listener on a private serial queue that forwards to the main queue, so destroying a watcher never
// waits for the main queue: safe while Core Audio tears the object down (see CoreAudioDevices.mm).
class PropertyWatcher {
public:
    PropertyWatcher(AudioObjectID object, AudioObjectPropertyAddress address, std::function<void()> callback);
    ~PropertyWatcher();
    PropertyWatcher(const PropertyWatcher&) = delete;
    PropertyWatcher& operator=(const PropertyWatcher&) = delete;

    // False if the HAL refused the listener (e.g. the object is gone).
    bool isListening() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace fixomic::mac
