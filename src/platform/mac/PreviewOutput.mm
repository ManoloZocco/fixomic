#include "platform/mac/PreviewOutput.h"

#include "voice/FadeIn.h"

#import <AVFoundation/AVFoundation.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#include <utility>

namespace fixomic::mac {

// Everything one start() creates. The render block reads it through a raw pointer: the Session owns the
// engine, so the block cannot run once the Session is gone (stop() has silenced it before that). A
// notification block already queued when stop() runs finds the weak_ptr expired, or `alive` false.
struct PreviewOutput::Session {
    AVAudioEngine* engine = nil;
    AVAudioSourceNode* source = nil;
    id<NSObject> observer = nil;
    Render render;

    // The render thread and stop() meet through these two, sequentially consistent: the render block
    // counts itself in and then reads `active`; stop() clears `active` and then waits for `inFlight` to
    // reach 0. Whichever comes first, a call that sees `active` has been counted before stop() looks.
    std::atomic<bool> active{false};
    std::atomic<int> inFlight{0};

    // The fade-in when the timeline of the render calls jumps (output moved, engine restarted): render
    // thread only, so plain members. A Session is made per start(), so it begins resting.
    voice::RenderFadeIn fadeIn;

    std::atomic<bool> running{false}; // true from a successful start() until the output stops
    bool alive = true;                // main thread only
    bool restartFails = false;        // main thread only; tests make the restart fail
};

namespace {

// After this returns no call to the Render is in flight and none will start: they find `active` false.
void silenceRender(std::atomic<bool>& active, std::atomic<int>& inFlight)
{
    active.store(false);
    while (inFlight.load() != 0)
        std::this_thread::sleep_for(std::chrono::microseconds(100));
}

// Hands the engine and its source node to a background queue, which drops the last references. AVAudioEngine
// must not be deallocated inside its configuration-change handler (its own queue may be waiting on us, and
// a post from another thread waits for the main queue to run our observer), and a caller's stop() or the
// destructor can run just as that post is waiting on the main thread. So the main thread never holds the
// last reference. The engine has been stopped by the caller.
void releaseLater(AVAudioEngine* __strong& engine, AVAudioSourceNode* __strong& source)
{
    CFTypeRef engineRef = nullptr;
    CFTypeRef sourceRef = nullptr;
    @autoreleasepool {   // nothing autoreleased here may be the last reference either
        engineRef = CFBridgingRetain(engine);
        sourceRef = CFBridgingRetain(source);
        engine = nil;
        source = nil;
    }
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
      if (sourceRef != nullptr)
          CFRelease(sourceRef);
      if (engineRef != nullptr)
          CFRelease(engineRef);
    });
}

} // namespace

PreviewOutput::PreviewOutput() = default;

PreviewOutput::~PreviewOutput()
{
    stop();
}

bool PreviewOutput::isRunning() const
{
    return session_ != nullptr && session_->running.load();
}

bool PreviewOutput::start(double sampleRate, Render render)
{
    stop();
    if (!(sampleRate > 0.0) || !render)
        return false;

    auto session = std::make_shared<Session>();
    session->render = std::move(render);

    AVAudioFormat* format = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:sampleRate channels:1];
    if (format == nil)
        return false;

    Session* raw = session.get();
    session->engine = [[AVAudioEngine alloc] init];
    session->source = [[AVAudioSourceNode alloc]
        initWithFormat:format
           renderBlock:^OSStatus(BOOL* isSilence, const AudioTimeStamp* timestamp, AVAudioFrameCount frameCount,
                                 AudioBufferList* outputData) {
             if (outputData->mNumberBuffers == 0)
                 return noErr;
             auto& buffer = outputData->mBuffers[0];
             const auto bytes = static_cast<UInt32>(frameCount * sizeof(float));
             if (buffer.mData == nullptr || buffer.mDataByteSize < bytes)
                 return noErr;

             raw->inFlight.fetch_add(1);
             if (raw->active.load()) {
                 auto* mono = static_cast<float*>(buffer.mData);
                 raw->render(mono, static_cast<int>(frameCount));
                 const bool timeValid = timestamp != nullptr && (timestamp->mFlags & kAudioTimeStampSampleTimeValid) != 0;
                 raw->fadeIn.process(mono, static_cast<int>(frameCount),
                                     timeValid ? timestamp->mSampleTime : 0.0, timeValid);
             } else {
                 std::memset(buffer.mData, 0, bytes);
                 *isSilence = YES;
             }
             raw->inFlight.fetch_sub(1);
             return noErr;
           }];
    [session->engine attachNode:session->source];
    [session->engine connect:session->source to:session->engine.mainMixerNode format:format];

    session->active.store(true);
    NSError* error = nil;
    if (![session->engine startAndReturnError:&error]) {
        silenceRender(session->active, session->inFlight);
        [session->engine stop];
        releaseLater(session->engine, session->source);
        return false;
    }
    session->running.store(true);

    // The system stops the engine when the output changes and posts this; the block runs on the main queue.
    std::weak_ptr<Session> weak = session;
    session->observer = [NSNotificationCenter.defaultCenter
        addObserverForName:AVAudioEngineConfigurationChangeNotification
                    object:session->engine
                     queue:NSOperationQueue.mainQueue
                usingBlock:^(NSNotification*) {
                  if (auto s = weak.lock())
                      handleConfigurationChange(s);
                }];

    session_ = std::move(session);
    return true;
}

void PreviewOutput::stop()
{
    if (session_ == nullptr)
        return;
    auto session = std::move(session_);
    session->alive = false;
    session->running.store(false);
    if (session->observer != nil) {
        [NSNotificationCenter.defaultCenter removeObserver:session->observer];
        session->observer = nil;
    }
    // Our own guard first: AVAudioEngine's stop is not documented to wait for the render thread.
    silenceRender(session->active, session->inFlight);
    [session->engine stop];
    releaseLater(session->engine, session->source);
}

void PreviewOutput::handleConfigurationChange(const std::shared_ptr<Session>& session)
{
    if (!session->alive || session != session_)
        return;
    // The engine is normally stopped by now; if it is running (nothing to move to) there is nothing to do.
    if (session->engine.isRunning)
        return;

    if (!session->restartFails) {
        NSError* error = nil;
        [session->engine prepare];
        // The restarted engine's timeline jumps, which the render block turns into a fade-in.
        if ([session->engine startAndReturnError:&error])
            return;
    }

    // It cannot play on the new output: stop for good, then say so, once. onStopped may destroy this.
    // stop() hands the engine to a background queue: it is not freed inside this handler.
    stop();
    auto callback = onStopped;
    if (callback)
        callback();
}

void PreviewOutput::simulateOutputChangeForTesting(bool engineStopped, bool restartFails)
{
    if (session_ == nullptr)
        return;
    session_->restartFails = restartFails;
    if (engineStopped)
        [session_->engine stop];   // what the system does before it posts

    // Posted from another thread, as the system does: the observer's block is queued on the main queue.
    AVAudioEngine* engine = session_->engine;
    dispatch_semaphore_t posting = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
      dispatch_semaphore_signal(posting);
      [NSNotificationCenter.defaultCenter postNotificationName:AVAudioEngineConfigurationChangeNotification
                                                        object:engine];
    });
    dispatch_semaphore_wait(posting, DISPATCH_TIME_FOREVER);
}

} // namespace fixomic::mac
