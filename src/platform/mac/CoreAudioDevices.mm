#include "platform/mac/CoreAudioDevices.h"

#include "platform/mac/CoreAudioUtil.h"

#include <dispatch/dispatch.h>

#include <algorithm>
#include <atomic>
#include <cmath>

namespace fixomic::mac {

namespace {

constexpr const char* kFixomicUidPrefix = "fixomic_";

} // namespace

std::vector<double> util::nominalRates(AudioObjectID device)
{
    static constexpr double kStandardRates[] = {8000.0,  11025.0, 12000.0, 16000.0,  22050.0,  24000.0, 32000.0,
                                                44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0};
    std::vector<double> rates;
    for (const AudioValueRange& range :
         util::getArray<AudioValueRange>(device, kAudioDevicePropertyAvailableNominalSampleRates)) {
        if (range.mMaximum - range.mMinimum < 1.0) {
            rates.push_back(range.mMinimum);
            continue;
        }
        for (double rate : kStandardRates)
            if (rate >= range.mMinimum && rate <= range.mMaximum)
                rates.push_back(rate);
    }
    std::sort(rates.begin(), rates.end());
    rates.erase(std::unique(rates.begin(), rates.end()), rates.end());
    return rates;
}

std::vector<AudioDeviceInfo> filterSelectableInputs(std::vector<AudioDeviceInfo> all)
{
    all.erase(std::remove_if(all.begin(), all.end(),
                             [](const AudioDeviceInfo& d) {
                                 return d.uid.startsWith(kFixomicUidPrefix) || d.inputChannels <= 0;
                             }),
              all.end());
    return all;
}

std::vector<AudioDeviceInfo> listInputDevices()
{
    std::vector<AudioDeviceInfo> all;
    for (AudioObjectID id : util::getArray<AudioObjectID>(kAudioObjectSystemObject, kAudioHardwarePropertyDevices)) {
        all.push_back(AudioDeviceInfo{id, util::getString(id, kAudioDevicePropertyDeviceUID),
                                      util::getString(id, kAudioObjectPropertyName),
                                      util::channelCount(id, kAudioObjectPropertyScopeInput), util::nominalRates(id)});
    }
    return filterSelectableInputs(std::move(all));
}

std::optional<AudioObjectID> findDeviceByUid(const juce::String& uid)
{
    const auto addr = util::address(kAudioHardwarePropertyTranslateUIDToDevice);
    CFStringRef uidString = uid.toCFString();
    AudioObjectID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    const OSStatus status =
        AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, sizeof(uidString), &uidString, &size, &device);
    CFRelease(uidString);
    if (status != noErr || device == kAudioObjectUnknown)
        return std::nullopt;
    return device;
}

// ---- input volume ------------------------------------------------------------------------------

std::optional<AudioObjectPropertyElement> volumeElement(bool mainSettable, const std::vector<bool>& channelSettable,
                                                        int channel)
{
    if (mainSettable)
        return kAudioObjectPropertyElementMain;
    if (channel >= 0 && static_cast<size_t>(channel) < channelSettable.size()
        && channelSettable[static_cast<size_t>(channel)])
        return static_cast<AudioObjectPropertyElement>(channel + 1);
    return std::nullopt;
}

namespace {

bool volumeSettable(AudioObjectID device, AudioObjectPropertyElement element)
{
    const auto addr = util::address(kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeInput, element);
    if (!AudioObjectHasProperty(device, &addr))
        return false;
    Boolean settable = false;
    return AudioObjectIsPropertySettable(device, &addr, &settable) == noErr && settable;
}

std::optional<Float32> volumeProperty(AudioObjectID device, AudioObjectPropertySelector selector,
                                      AudioObjectPropertyElement element)
{
    const auto addr = util::address(selector, kAudioObjectPropertyScopeInput, element);
    Float32 value = 0.0f;
    UInt32 size = sizeof(value);
    if (AudioObjectGetPropertyData(device, &addr, 0, nullptr, &size, &value) != noErr || size != sizeof(value)
        || !std::isfinite(value))
        return std::nullopt;
    return value;
}

} // namespace

std::optional<AudioObjectPropertyElement> inputVolumeElement(AudioObjectID device, int channel)
{
    if (device == kAudioObjectUnknown)
        return std::nullopt;
    if (volumeSettable(device, kAudioObjectPropertyElementMain))
        return kAudioObjectPropertyElementMain;
    std::vector<bool> channels(static_cast<size_t>(std::max(0, util::channelCount(device, kAudioObjectPropertyScopeInput))),
                               false);
    if (channel >= 0 && static_cast<size_t>(channel) < channels.size())
        channels[static_cast<size_t>(channel)] =
            volumeSettable(device, static_cast<AudioObjectPropertyElement>(channel + 1));
    return volumeElement(false, channels, channel);
}

std::optional<InputVolume> inputVolume(AudioObjectID device, AudioObjectPropertyElement element)
{
    const auto scalar = volumeProperty(device, kAudioDevicePropertyVolumeScalar, element);
    if (!scalar)
        return std::nullopt;
    return InputVolume{std::clamp(*scalar, 0.0f, 1.0f),
                       volumeProperty(device, kAudioDevicePropertyVolumeDecibels, element)};
}

bool setInputVolume(AudioObjectID device, AudioObjectPropertyElement element, float scalar)
{
    if (!std::isfinite(scalar))
        return false;
    Float32 value = std::clamp(scalar, 0.0f, 1.0f);
    const auto addr = util::address(kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeInput, element);
    return AudioObjectSetPropertyData(device, &addr, 0, nullptr, sizeof(value), &value) == noErr;
}

std::optional<double> deviceOutputLatencySeconds(AudioObjectID device)
{
    const auto rate = util::getScalar<Float64>(device, kAudioDevicePropertyNominalSampleRate);
    if (!rate || !std::isfinite(*rate) || *rate <= 0.0)
        return std::nullopt;
    const auto frames = [device](AudioObjectPropertySelector selector) {
        return static_cast<double>(
            util::getScalar<UInt32>(device, selector, kAudioObjectPropertyScopeOutput).value_or(0));
    };
    double streamFrames = 0.0;   // a device with several output streams is as late as its latest
    for (const AudioObjectID stream :
         util::getArray<AudioObjectID>(device, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput))
        streamFrames = std::max(
            streamFrames, static_cast<double>(util::getScalar<UInt32>(stream, kAudioStreamPropertyLatency).value_or(0)));
    const double total = frames(kAudioDevicePropertyLatency) + frames(kAudioDevicePropertySafetyOffset)
                         + frames(kAudioDevicePropertyBufferFrameSize) + streamFrames;
    return total / *rate;
}

namespace {

// The HAL delivers a dying object's last notifications with dispatch_sync on the listener's queue
// while it holds the object's lock, and removing a listener waits for that lock. With the main
// queue as listener queue, removing a listener on the main thread while Core Audio tears the object
// down deadlocks (seen when the IO was closed after `killall coreaudiod`: the app froze). So the HAL
// calls the listener blocks on this serial queue, and they only forward to the main queue.
dispatch_queue_t listenerQueue()
{
    static dispatch_queue_t queue = dispatch_queue_create("fixomic.coreaudio.listeners", DISPATCH_QUEUE_SERIAL);
    return queue;
}

} // namespace

// The blocks hold the shared state, so a call already forwarded to the main queue still finds valid
// memory after the watcher is gone; `alive`, checked on the main queue, makes it a no-op then.
struct PropertyWatcher::Impl {
    struct State {
        std::atomic<bool> alive{true};
        std::function<void()> callback;
    };

    AudioObjectID object = kAudioObjectUnknown;
    AudioObjectPropertyAddress address{};
    std::shared_ptr<State> state = std::make_shared<State>();
    AudioObjectPropertyListenerBlock block = nil;
    bool listening = false;
};

PropertyWatcher::PropertyWatcher(AudioObjectID object, AudioObjectPropertyAddress address,
                                 std::function<void()> callback)
    : impl_(std::make_unique<Impl>())
{
    impl_->object = object;
    impl_->address = address;
    impl_->state->callback = std::move(callback);
    std::shared_ptr<Impl::State> state = impl_->state;
    impl_->block = ^(UInt32, const AudioObjectPropertyAddress*) {
      dispatch_async(dispatch_get_main_queue(), ^{
        if (state->alive.load() && state->callback)
            state->callback();
      });
    };
    impl_->listening =
        AudioObjectAddPropertyListenerBlock(object, &impl_->address, listenerQueue(), impl_->block) == noErr;
}

PropertyWatcher::~PropertyWatcher()
{
    impl_->state->alive.store(false);
    if (impl_->listening)
        AudioObjectRemovePropertyListenerBlock(impl_->object, &impl_->address, listenerQueue(), impl_->block);
}

bool PropertyWatcher::isListening() const
{
    return impl_->listening;
}

} // namespace fixomic::mac
