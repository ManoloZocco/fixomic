#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include "platform/mac/DriverInstaller.h"
#include "platform/mac/LoginItem.h"
#include "platform/mac/Permissions.h"
#include "platform/mac/PreviewOutput.h"
#include "platform/mac/RenderBuffer.h"
#include "platform/mac/TapSilenceWatch.h"
#include "voice/FadeIn.h"

#import <Foundation/Foundation.h>

#include <sys/xattr.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>
#include <utility>
#include <vector>

namespace mac = fixomic::mac;
namespace script = fixomic::mac::driver_script;
namespace voice = fixomic::voice;

TEST_CASE("compareVersions orders dotted versions numerically", "[driver][installer]")
{
    REQUIRE(mac::compareVersions("0.1.0", "0.1.0") == 0);
    REQUIRE(mac::compareVersions("0.1", "0.1.0") == 0);
    REQUIRE(mac::compareVersions("0.1.1", "0.1.0") > 0);
    REQUIRE(mac::compareVersions("0.10.0", "0.9.9") > 0);
    REQUIRE(mac::compareVersions("1.0", "0.99.99") > 0);
    REQUIRE(mac::compareVersions("0.2.0", "0.10.0") < 0);
    REQUIRE(mac::compareVersions(" 1.2.3 ", "1.2.3") == 0);
    REQUIRE(mac::compareVersions("1.2.3b", "1.2.3") == 0);   // leading digits only

    REQUIRE(mac::isDriverUpdate("0.2.0", "0.1.0"));
    REQUIRE_FALSE(mac::isDriverUpdate("0.1.0", "0.1.0"));
    REQUIRE_FALSE(mac::isDriverUpdate("0.1.0", "0.2.0"));
    REQUIRE_FALSE(mac::isDriverUpdate("0.2.0", ""));   // not installed: an install, not an update
    REQUIRE_FALSE(mac::isDriverUpdate("", "0.1.0"));
}

TEST_CASE("appleScriptString escapes quotes and backslashes", "[driver][installer]")
{
    REQUIRE(script::appleScriptString("plain") == "\"plain\"");
    REQUIRE(script::appleScriptString("a \"b\" c") == "\"a \\\"b\\\" c\"");
    REQUIRE(script::appleScriptString("C:\\x") == "\"C:\\\\x\"");
    REQUIRE(script::appleScriptString("it's") == "\"it's\"");
}

TEST_CASE("install and uninstall scripts pass paths only through quoted form of", "[driver][installer]")
{
    const juce::String src = "/Applications/My \"fixomic\" app.app/Contents/Resources/fixomic.driver";
    const auto install = script::install(src, mac::kInstalledDriverPath);
    REQUIRE(install.contains("set src to " + script::appleScriptString(src)));
    REQUIRE(install.contains("set dst to \"/Library/Audio/Plug-Ins/HAL/fixomic.driver\""));
    REQUIRE(install.contains("set dir to \"/Library/Audio/Plug-Ins/HAL\""));
    REQUIRE(install.contains("/usr/bin/ditto --noqtn \" & quoted form of src & \" \" & quoted form of dst"));
    REQUIRE(install.contains("/usr/bin/xattr -drs com.apple.quarantine \" & quoted form of dst"));
    REQUIRE(install.contains("/bin/rm -rf \" & quoted form of dst"));
    REQUIRE(install.contains("/usr/sbin/chown -R root:wheel"));
    REQUIRE(install.contains("killall coreaudiod || /bin/launchctl kickstart -k system/com.apple.audio.coreaudiod"));
    REQUIRE(install.trimEnd().endsWith("with administrator privileges"));
    REQUIRE_FALSE(install.contains("HAL/*"));   // never a wildcard in the HAL folder

    const auto uninstall = script::uninstall(mac::kInstalledDriverPath);
    REQUIRE(uninstall.contains("/bin/rm -rf \" & quoted form of dst"));
    REQUIRE(uninstall.contains("killall coreaudiod"));
    REQUIRE(uninstall.trimEnd().endsWith("with administrator privileges"));

    const auto plain = script::install(src, "/tmp/x/fixomic.driver", {false, false});
    REQUIRE_FALSE(plain.contains("administrator"));
    REQUIRE_FALSE(plain.contains("chown"));
    REQUIRE_FALSE(plain.contains("coreaudiod"));
}

namespace {

constexpr const char* kQuarantine = "com.apple.quarantine";

bool quarantined(const juce::File& file)
{
    return getxattr(file.getFullPathName().toRawUTF8(), kQuarantine, nullptr, 0, 0, XATTR_NOFOLLOW) >= 0;
}

bool quarantine(const juce::File& file)
{
    // What a browser / Archive Utility puts on every file of a downloaded release.
    const char value[] = "0083;6af60800;Safari;8E5A1B2C-1111-2222-3333-444455556666";
    return setxattr(file.getFullPathName().toRawUTF8(), kQuarantine, value, sizeof(value) - 1, 0, XATTR_NOFOLLOW) == 0;
}

// A uniquely named temporary directory, removed at the end of the scope (test processes may run
// concurrently).
struct TempDirectory {
    juce::File root;
    explicit TempDirectory(const juce::String& prefix)
        : root(juce::File::getSpecialLocation(juce::File::tempDirectory)
                   .getChildFile(prefix + " " + juce::Uuid().toDashedString()))
    {
    }
    ~TempDirectory() { root.deleteRecursively(); }
};

} // namespace

TEST_CASE("install and uninstall scripts work with spaces, quotes and shell characters", "[driver][installer]")
{
    // The same scripts, without administrator privileges and without the coreaudiod restart,
    // on temporary paths full of characters a naive quoting would break on.
    const TempDirectory temp("fixomic installer test 'q' \"dq\" $HOME `x` \\b");
    const auto& root = temp.root;
    REQUIRE(root.createDirectory());
    const auto source = root.getChildFile("src dir 'a'/fixomic.driver");
    REQUIRE(source.getChildFile("Contents/MacOS").createDirectory());
    REQUIRE(source.getChildFile("Contents/Info.plist").replaceWithText("plist"));
    REQUIRE(source.getChildFile("Contents/MacOS/fixomic").replaceWithText("binary"));
    // A driver from a downloaded (quarantined) release: the installed copy must not stay quarantined.
    for (const auto& file : {source, source.getChildFile("Contents"), source.getChildFile("Contents/Info.plist"),
                             source.getChildFile("Contents/MacOS"), source.getChildFile("Contents/MacOS/fixomic")})
        REQUIRE(quarantine(file));
    const auto destination = root.getChildFile("HAL \"dest\" $(echo no)/fixomic.driver");
    REQUIRE(destination.getChildFile("Contents/old.txt").create());   // replaced, not merged

    auto result = script::run(script::install(source.getFullPathName(), destination.getFullPathName(), {false, false}));
    INFO(result.message);
    REQUIRE(result.ok);
    REQUIRE(destination.getChildFile("Contents/Info.plist").loadFileAsString() == "plist");
    REQUIRE_FALSE(destination.getChildFile("Contents/old.txt").exists());
    REQUIRE(source.getChildFile("Contents/Info.plist").exists());
    for (const auto& file : {destination, destination.getChildFile("Contents"),
                             destination.getChildFile("Contents/Info.plist"),
                             destination.getChildFile("Contents/MacOS"),
                             destination.getChildFile("Contents/MacOS/fixomic")}) {
        INFO(file.getFullPathName());
        REQUIRE_FALSE(quarantined(file));
    }
    REQUIRE(quarantined(source.getChildFile("Contents/Info.plist")));   // the source is left alone

    result = script::run(script::uninstall(destination.getFullPathName(), {false, false}));
    REQUIRE(result.ok);
    REQUIRE_FALSE(destination.exists());
    REQUIRE(destination.getParentDirectory().isDirectory());   // only the driver bundle goes
    REQUIRE(source.isDirectory());
}

TEST_CASE("driver_script::run reports AppleScript errors", "[driver][installer]")
{
    const auto failed = script::run("do shell script \"exit 3\"");
    REQUIRE_FALSE(failed.ok);
    REQUIRE_FALSE(failed.cancelled);
    REQUIRE(failed.message.isNotEmpty());

    const auto cancelled = script::run("error number -128");
    REQUIRE_FALSE(cancelled.ok);
    REQUIRE(cancelled.cancelled);
}

TEST_CASE("driver versions are read from the Info.plist", "[driver][installer]")
{
    // fixomic_tests is not an app bundle: nothing is bundled.
    REQUIRE(mac::bundledDriverVersion().isEmpty());
    if (juce::File(mac::kInstalledDriverPath).isDirectory())
        REQUIRE(mac::compareVersions(mac::installedDriverVersion(), "0.0.1") >= 0);
    else
        REQUIRE(mac::installedDriverVersion().isEmpty());
}

TEST_CASE("TapSilenceWatch warns after 10 s of silence while output runs", "[permissions]")
{
    SECTION("silent tap, output running")
    {
        mac::TapSilenceWatch watch;
        for (int i = 0; i < 9; ++i)
            REQUIRE_FALSE(watch.update(false, true, 1.0));
        REQUIRE(watch.update(false, true, 1.0));
        REQUIRE_FALSE(watch.update(false, true, 1.0));   // once
    }
    SECTION("output idle pauses the count")
    {
        mac::TapSilenceWatch watch;
        for (int i = 0; i < 5; ++i)
            REQUIRE_FALSE(watch.update(false, true, 1.0));
        for (int i = 0; i < 60; ++i)
            REQUIRE_FALSE(watch.update(false, false, 1.0));
        for (int i = 0; i < 4; ++i)
            REQUIRE_FALSE(watch.update(false, true, 1.0));
        REQUIRE(watch.update(false, true, 1.0));
    }
    SECTION("any signal settles it")
    {
        mac::TapSilenceWatch watch;
        for (int i = 0; i < 9; ++i)
            REQUIRE_FALSE(watch.update(false, true, 1.0));
        REQUIRE_FALSE(watch.update(true, true, 1.0));
        for (int i = 0; i < 30; ++i)
            REQUIRE_FALSE(watch.update(false, true, 1.0));
        watch.reset();
        for (int i = 0; i < 9; ++i)
            REQUIRE_FALSE(watch.update(false, true, 1.0));
        REQUIRE(watch.update(false, true, 1.0));
    }
}

TEST_CASE("systemAudioPermission answers without prompting", "[permissions]")
{
    const auto status = mac::systemAudioPermission();
    REQUIRE((status == mac::Permission::Granted || status == mac::Permission::Denied
             || status == mac::Permission::NotDetermined));
}

TEST_CASE("launch at login is readable outside an app bundle", "[loginitem]")
{
    REQUIRE_FALSE(mac::launchAtLoginEnabled());   // fixomic_tests is never a login item
}

namespace {

template <typename Predicate>
void pumpMainQueue(double seconds, Predicate done)
{
    const auto end = CFAbsoluteTimeGetCurrent() + seconds;
    while (CFAbsoluteTimeGetCurrent() < end && !done())
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
}

} // namespace

TEST_CASE("driver operations run off the main thread, one at a time, and complete on the main queue",
          "[driver][installer]")
{
    std::atomic<bool> release{false};
    std::atomic<bool> workOnMain{true};
    std::atomic<bool> workReturning{false};
    std::vector<std::pair<bool, juce::String>> results;
    bool completionOnMain = false;
    bool inProgressInCompletion = true;

    script::runOperation(
        [&](bool ok, juce::String error) {
            completionOnMain = [NSThread isMainThread];
            inProgressInCompletion = mac::driverOperationInProgress();
            results.emplace_back(ok, error);
        },
        [&]() -> juce::String {
            workOnMain = [NSThread isMainThread];
            while (!release)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            workReturning = true;
            return juce::String("boom ") + juce::String(42);   // a heap string, freed if captured badly
        });
    REQUIRE(mac::driverOperationInProgress());

    // A second operation while the first runs fails at once, without running its work.
    bool secondRan = false;
    script::runOperation([&](bool ok, juce::String error) { results.emplace_back(ok, error); },
                         [&]() -> juce::String {
                             secondRan = true;
                             return {};
                         });
    pumpMainQueue(2.0, [&] { return results.size() == 1; });
    REQUIRE(results.size() == 1);
    REQUIRE_FALSE(results[0].first);
    REQUIRE(results[0].second.contains("in corso"));

    release = true;
    // The work has returned on its background thread, the main queue has not run yet: until the
    // completion runs (AppController re-checks the engine there) the operation is in progress.
    while (!workReturning)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    REQUIRE(mac::driverOperationInProgress());
    REQUIRE(results.size() == 1);

    pumpMainQueue(5.0, [&] { return results.size() == 2; });
    REQUIRE(results.size() == 2);
    REQUIRE_FALSE(results[1].first);
    REQUIRE(results[1].second == "boom 42");
    REQUIRE(completionOnMain);
    // Cleared just before the completion: it (and the UI it refreshes) sees no operation running
    // and may start the next one.
    REQUIRE_FALSE(inProgressInCompletion);
    REQUIRE_FALSE(workOnMain);
    REQUIRE_FALSE(secondRan);
    REQUIRE_FALSE(mac::driverOperationInProgress());

    script::runOperation([&](bool ok, juce::String error) { results.emplace_back(ok, error); },
                         [] { return juce::String(); });
    pumpMainQueue(5.0, [&] { return results.size() == 3; });
    REQUIRE(results.size() == 3);
    REQUIRE(results[2].first);
    REQUIRE(results[2].second.isEmpty());
}

// ---- final review fixes: the bundled driver's signature, NSAppleScript's outcome -----------------

namespace {

// Runs a tool and returns its exit code (output discarded).
int runTool(const juce::StringArray& args)
{
    juce::ChildProcess process;
    if (!process.start(args, juce::ChildProcess::wantStdOut | juce::ChildProcess::wantStdErr))
        return -1;
    process.readAllProcessOutput();
    process.waitForProcessToFinish(30000);
    return static_cast<int>(process.getExitCode());
}

// A minimal driver-like bundle: the fixomic bundle id and a copy of /usr/bin/true as its
// executable, signed ad-hoc unless `sign` is false.
juce::File makeDriverBundle(const juce::File& bundle, bool sign)
{
    REQUIRE(bundle.getChildFile("Contents/MacOS").createDirectory());
    REQUIRE(bundle.getChildFile("Contents/Info.plist").replaceWithText(
        juce::String("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                     "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
                     "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                     "<plist version=\"1.0\"><dict>"
                     "<key>CFBundleIdentifier</key><string>")
        + mac::kDriverBundleId
        + "</string><key>CFBundleExecutable</key><string>fixomic</string>"
          "<key>CFBundlePackageType</key><string>BNDL</string></dict></plist>\n"));
    const auto executable = bundle.getChildFile("Contents/MacOS/fixomic");
    REQUIRE(juce::File("/usr/bin/true").copyFileTo(executable));
    REQUIRE(runTool({"/usr/bin/codesign", "--remove-signature", executable.getFullPathName()}) == 0);
    if (sign)
        REQUIRE(runTool({"/usr/bin/codesign", "--force", "--sign", "-", bundle.getFullPathName()}) == 0);
    return bundle;
}

} // namespace

TEST_CASE("the installer refuses a bundled driver whose signature does not verify", "[driver][installer]")
{
    const TempDirectory temp("fixomic signature test");
    REQUIRE(temp.root.createDirectory());
    const juce::String destination = temp.root.getChildFile("HAL/fixomic.driver").getFullPathName();
    std::vector<juce::String> scripts;
    script::Result answer{true, false, {}};
    const auto runner = [&](const juce::String& source) {
        scripts.push_back(source);
        return answer;
    };
    const juce::String refused = juce::String::fromUTF8("La firma del driver incluso nell'app non è valida");

    SECTION("signed and intact: verified, then the install script runs")
    {
        const auto bundle = makeDriverBundle(temp.root.getChildFile("signed/fixomic.driver"), true);
        REQUIRE(script::verifySignature(bundle).isEmpty());
        REQUIRE(script::installFrom(bundle, destination, runner).isEmpty());
        REQUIRE(scripts.size() == 1);
        REQUIRE(scripts[0] == script::install(bundle.getFullPathName(), destination));

        answer = {false, true, "User canceled."};
        REQUIRE(script::installFrom(bundle, destination, runner) == "Installazione annullata");
        answer = {false, false, "boom"};
        REQUIRE(script::installFrom(bundle, destination, runner) == "Installazione del driver non riuscita: boom");
    }
    SECTION("changed after signing: refused, no script")
    {
        const auto bundle = makeDriverBundle(temp.root.getChildFile("tampered/fixomic.driver"), true);
        REQUIRE(bundle.getChildFile("Contents/MacOS/fixomic").appendText("tampered"));
        const auto error = script::verifySignature(bundle);
        REQUIRE(error.startsWith(refused));
        REQUIRE(error.endsWith(")"));   // codesign's own message, in parentheses
        REQUIRE(script::installFrom(bundle, destination, runner).startsWith(refused));
        REQUIRE(scripts.empty());
    }
    SECTION("not signed at all: refused, no script")
    {
        const auto bundle = makeDriverBundle(temp.root.getChildFile("unsigned/fixomic.driver"), false);
        REQUIRE(script::verifySignature(bundle).startsWith(refused));
        REQUIRE(script::installFrom(bundle, destination, runner).startsWith(refused));
        REQUIRE(scripts.empty());
    }
    SECTION("missing or not the fixomic driver: refused before the signature is even checked")
    {
        REQUIRE(script::installFrom(temp.root.getChildFile("nothing/fixomic.driver"), destination, runner)
                    .startsWith(juce::String::fromUTF8("Il driver non è incluso nell'app")));
        const auto other = temp.root.getChildFile("other/fixomic.driver");
        REQUIRE(other.getChildFile("Contents").createDirectory());
        REQUIRE(other.getChildFile("Contents/Info.plist").replaceWithText("not a plist"));
        REQUIRE(script::installFrom(other, destination, runner)
                    .startsWith(juce::String::fromUTF8("Il driver incluso nell'app non è valido")));
        REQUIRE(scripts.empty());
    }
}

TEST_CASE("driver_script::interpret never counts a missing script or result as a success", "[driver][installer]")
{
    REQUIRE(script::interpret(true, true, false, 0, {}).ok);

    const auto noScript = script::interpret(false, false, false, 0, {});
    REQUIRE_FALSE(noScript.ok);
    REQUIRE_FALSE(noScript.cancelled);
    REQUIRE(noScript.message.isNotEmpty());
    // run() serves install and uninstall alike: the message names neither.
    REQUIRE(noScript.message == juce::String::fromUTF8("lo script per il driver non \u00e8 stato creato"));

    const auto noResult = script::interpret(true, false, false, 0, {});
    REQUIRE_FALSE(noResult.ok);
    REQUIRE_FALSE(noResult.cancelled);
    REQUIRE(noResult.message.isNotEmpty());
    REQUIRE(noResult.message != noScript.message);

    const auto cancelled = script::interpret(true, false, true, -128, "User canceled.");
    REQUIRE_FALSE(cancelled.ok);
    REQUIRE(cancelled.cancelled);
    REQUIRE(cancelled.message == "User canceled.");

    REQUIRE(script::interpret(true, false, true, 7, {}).message == "errore AppleScript 7");
    REQUIRE_FALSE(script::interpret(true, true, true, 7, "x").ok);   // error information wins
}

// ---- PreviewOutput: the Mac's output for "Prova la tua voce" -------------------------------------
// Silent: the render writes zeros (the output still runs, it just has nothing to say).

TEST_CASE("PreviewOutput calls the render while running and never after stop", "[mac][preview]")
{
    std::atomic<int> calls{0};
    mac::PreviewOutput output;
    REQUIRE_FALSE(output.isRunning());

    REQUIRE(output.start(48000.0, [&](float* mono, int n) {
        std::memset(mono, 0, static_cast<size_t>(n) * sizeof(float));
        ++calls;
    }));
    REQUIRE(output.isRunning());

    pumpMainQueue(1.0, [&] { return calls.load() > 0; });
    REQUIRE(calls.load() > 0);

    output.stop();
    REQUIRE_FALSE(output.isRunning());
    const int atStop = calls.load();
    pumpMainQueue(0.2, [] { return false; });
    REQUIRE(calls.load() == atStop);

    output.stop();   // a second stop is harmless
    REQUIRE_FALSE(output.isRunning());
}

TEST_CASE("PreviewOutput refuses bad arguments and restarts on a second start", "[mac][preview]")
{
    mac::PreviewOutput output;
    REQUIRE_FALSE(output.start(0.0, [](float*, int) {}));
    REQUIRE_FALSE(output.start(48000.0, nullptr));
    REQUIRE_FALSE(output.isRunning());

    std::atomic<int> first{0};
    std::atomic<int> second{0};
    const auto silent = [](float* mono, int n) { std::memset(mono, 0, static_cast<size_t>(n) * sizeof(float)); };
    REQUIRE(output.start(48000.0, [&](float* mono, int n) { silent(mono, n); ++first; }));
    REQUIRE(output.start(44100.0, [&](float* mono, int n) { silent(mono, n); ++second; }));
    pumpMainQueue(1.0, [&] { return second.load() > 0; });
    REQUIRE(second.load() > 0);
    const int firstAtRestart = first.load();
    pumpMainQueue(0.2, [] { return false; });
    REQUIRE(first.load() == firstAtRestart);   // the first render is gone for good
}

namespace {

void writeSilence(float* mono, int n)
{
    std::memset(mono, 0, static_cast<size_t>(n) * sizeof(float));
}

} // namespace

TEST_CASE("PreviewOutput restarts on the new output after a configuration change", "[mac][preview]")
{
    std::atomic<int> calls{0};
    int stopped = 0;
    mac::PreviewOutput output;
    output.onStopped = [&] { ++stopped; };

    REQUIRE(output.start(48000.0, [&](float* mono, int n) {
        writeSilence(mono, n);
        ++calls;
    }));
    pumpMainQueue(1.0, [&] { return calls.load() > 0; });
    REQUIRE(calls.load() > 0);

    // The engine is stopped, as the system leaves it, and the change is posted from another thread.
    output.simulateOutputChangeForTesting(true, false);
    const int whileStopped = calls.load();
    pumpMainQueue(2.0, [&] { return calls.load() > whileStopped || stopped > 0; });

    REQUIRE(stopped == 0);
    REQUIRE(output.isRunning());
    REQUIRE(calls.load() > whileStopped);   // the render goes on: the engine was started again

    output.stop();
    REQUIRE_FALSE(output.isRunning());
    REQUIRE(stopped == 0);   // stop() by the caller never calls onStopped
}

namespace {

// What juce::Logger was asked to write while it lives.
struct LogCapture final : juce::Logger {
    LogCapture() { juce::Logger::setCurrentLogger(this); }
    ~LogCapture() override { juce::Logger::setCurrentLogger(nullptr); }
    void logMessage(const juce::String& message) override { messages.add(message); }
    juce::StringArray messages;
};

} // namespace

TEST_CASE("PreviewOutput stops and says so once when it cannot restart", "[mac][preview]")
{
    LogCapture log;
    std::atomic<int> calls{0};
    int stopped = 0;
    bool runningInCallback = true;
    mac::PreviewOutput output;
    output.onStopped = [&] {
        ++stopped;
        runningInCallback = output.isRunning();
    };

    REQUIRE(output.start(48000.0, [&](float* mono, int n) {
        writeSilence(mono, n);
        ++calls;
    }));
    pumpMainQueue(1.0, [&] { return calls.load() > 0; });
    REQUIRE(calls.load() > 0);

    output.simulateOutputChangeForTesting(true, true);
    pumpMainQueue(2.0, [&] { return stopped > 0; });
    REQUIRE(stopped == 1);
    REQUIRE_FALSE(runningInCallback);
    REQUIRE_FALSE(output.isRunning());
    // Why it stopped is in the log, not only in the user's silence.
    REQUIRE(log.messages.size() == 1);
    REQUIRE(log.messages[0].startsWith("PreviewOutput: the engine cannot restart on the new output"));

    const int atStop = calls.load();
    pumpMainQueue(0.3, [] { return false; });
    REQUIRE(calls.load() == atStop);   // silent for good
    REQUIRE(stopped == 1);

    output.stop();   // already stopped: harmless, and no second onStopped
    REQUIRE(stopped == 1);

    // And it can start again on a fresh engine.
    REQUIRE(output.start(48000.0, [&](float* mono, int n) {
        writeSilence(mono, n);
        ++calls;
    }));
    pumpMainQueue(1.0, [&] { return calls.load() > atStop; });
    REQUIRE(calls.load() > atStop);
    output.stop();
}

TEST_CASE("fadeInGain ramps linearly from 0 to 1 over the length", "[preview][fade]")
{
    REQUIRE(voice::fadeInGain(0, 480) == 0.0f);
    REQUIRE(voice::fadeInGain(240, 480) == 0.5f);
    REQUIRE(voice::fadeInGain(479, 480) == Catch::Approx(479.0f / 480.0f));
    REQUIRE(voice::fadeInGain(480, 480) == 1.0f);
    REQUIRE(voice::fadeInGain(100000, 480) == 1.0f);
    REQUIRE(voice::fadeInGain(-3, 480) == 0.0f);
    REQUIRE(voice::fadeInGain(0, 0) == 1.0f);   // no ramp
}

TEST_CASE("applyFadeIn carries the ramp across buffers and leaves the rest alone", "[preview][fade]")
{
    // One buffer longer than the ramp: ramped, then untouched.
    std::vector<float> whole(600, 1.0f);
    REQUIRE(voice::applyFadeIn(whole.data(), 600, 0, 480) == 480);
    REQUIRE(whole[0] == 0.0f);
    REQUIRE(whole[240] == 0.5f);
    REQUIRE(whole[479] == Catch::Approx(479.0f / 480.0f));
    REQUIRE(whole[480] == 1.0f);
    REQUIRE(whole[599] == 1.0f);

    // The same ramp split over three buffers (200 + 200 + 200) is the same samples.
    std::vector<float> split(600, 1.0f);
    int position = 0;
    for (int offset = 0; offset < 600; offset += 200)
        position = voice::applyFadeIn(split.data() + offset, 200, position, 480);
    REQUIRE(position == 480);
    REQUIRE(split == whole);

    // A buffer shorter than the ramp only advances it.
    std::vector<float> shortBuffer(64, 1.0f);
    REQUIRE(voice::applyFadeIn(shortBuffer.data(), 64, 0, 480) == 64);
    REQUIRE(shortBuffer[0] == 0.0f);
    REQUIRE(shortBuffer[63] == Catch::Approx(63.0f / 480.0f));

    // Past the ramp nothing changes, and a signal is scaled, not replaced.
    std::vector<float> after(8, 0.25f);
    REQUIRE(voice::applyFadeIn(after.data(), 8, 480, 480) == 480);
    REQUIRE(after == std::vector<float>(8, 0.25f));
    std::vector<float> half(2, 0.5f);
    REQUIRE(voice::applyFadeIn(half.data(), 2, 240, 480) == 242);
    REQUIRE(half[0] == 0.25f);
}

TEST_CASE("TimelineJumpDetector flags a jump of the sample time, forward or backward", "[preview][fade]")
{
    voice::TimelineJumpDetector detector;
    REQUIRE_FALSE(detector.advance(1000.0, true, 512));   // the first call has nothing to compare with
    REQUIRE_FALSE(detector.advance(1512.0, true, 512));   // continuous
    REQUIRE_FALSE(detector.advance(2024.0, true, 480));
    REQUIRE_FALSE(detector.advance(2504.4, true, 480));   // within half a frame of 2504
    REQUIRE(detector.advance(30000.0, true, 480));        // forward jump (the new device's clock)
    REQUIRE_FALSE(detector.advance(30480.0, true, 480));  // continuous again after it
    REQUIRE(detector.advance(2820.0, true, 480));         // backward jump
    REQUIRE_FALSE(detector.advance(3300.0, true, 480));
    REQUIRE(detector.advance(3300.0 + 480.0 + 2820.0, true, 480));   // the smallest jump seen live
}

TEST_CASE("TimelineJumpDetector lets a sample-rate converter's jitter through and flags what is beyond it",
          "[preview][fade]")
{
    // A converter in the path may stamp every buffer a few frames off. Restarting the ramp on each would
    // be a buzz over the whole playback.
    REQUIRE(voice::TimelineJumpDetector::kTolerance == 32.0);
    for (const double offset : {-33.0, -32.0, -31.0, -1.0, 0.0, 1.0, 31.0, 32.0, 33.0}) {
        voice::TimelineJumpDetector detector;
        REQUIRE_FALSE(detector.advance(10000.0, true, 480));   // expects 10480
        const bool jumped = detector.advance(10480.0 + offset, true, 480);
        INFO("offset " << offset);
        REQUIRE(jumped == (std::abs(offset) > 32.0));
    }

    // Every buffer stamped 31 frames off the one expected after the one before, early and late, over a
    // long stretch: never a jump.
    voice::TimelineJumpDetector detector;
    double time = 5000.0;
    bool any = false;
    for (int i = 0; i < 200; ++i) {
        any = any || detector.advance(time, true, 480);
        time += 480.0 + (i % 2 == 0 ? 31.0 : -31.0);
    }
    REQUIRE_FALSE(any);
}

TEST_CASE("TimelineJumpDetector ignores a timestamp without a valid sample time", "[preview][fade]")
{
    voice::TimelineJumpDetector detector;
    REQUIRE_FALSE(detector.advance(0.0, false, 512));     // nothing known yet, and nothing learned
    REQUIRE_FALSE(detector.advance(5000.0, true, 512));   // so this is the first valid call
    REQUIRE_FALSE(detector.advance(99999.0, false, 512)); // invalid: no verdict, expectation unchanged
    REQUIRE_FALSE(detector.advance(5512.0, true, 512));   // still continuous with the last valid one
}

TEST_CASE("RenderFadeIn ramps the first buffer after a jump from 0 to full level", "[preview][fade]")
{
    voice::RenderFadeIn fade;
    constexpr int kBuffer = 256;
    std::vector<float> signal(kBuffer, 1.0f);

    // Start and continuous playback: untouched, however long.
    double time = 100.0;
    for (int i = 0; i < 4; ++i) {
        std::fill(signal.begin(), signal.end(), 1.0f);
        fade.process(signal.data(), kBuffer, time, true);
        REQUIRE(signal == std::vector<float>(kBuffer, 1.0f));
        time += kBuffer;
    }

    // The output moves: the timeline jumps and the signal comes back at full level, ramped over
    // 480 frames that span two buffers (256 + 224) and then a third that is left alone.
    time = 20402.0;
    std::vector<float> heard;
    for (int i = 0; i < 3; ++i) {
        std::fill(signal.begin(), signal.end(), 1.0f);
        fade.process(signal.data(), kBuffer, time, true);
        heard.insert(heard.end(), signal.begin(), signal.end());
        time += kBuffer;
    }
    REQUIRE(heard[0] == 0.0f);
    REQUIRE(heard[240] == 0.5f);
    REQUIRE(heard[479] == Catch::Approx(479.0f / 480.0f));
    REQUIRE(heard[480] == 1.0f);
    REQUIRE(heard[767] == 1.0f);
    for (int i = 1; i < 480; ++i)
        REQUIRE(heard[static_cast<size_t>(i)] > heard[static_cast<size_t>(i) - 1]);   // a monotone ramp

    // A jump in the middle of a ramp restarts it from 0; a timestamp without a valid time never does.
    std::fill(signal.begin(), signal.end(), 1.0f);
    fade.process(signal.data(), kBuffer, 1.0, true);
    REQUIRE(signal[0] == 0.0f);
    std::fill(signal.begin(), signal.end(), 1.0f);
    fade.process(signal.data(), kBuffer, 0.0, false);
    REQUIRE(signal[0] == Catch::Approx(256.0f / 480.0f));   // went on where it was
}

TEST_CASE("RenderFadeIn does not ramp buffers whose timestamps jitter by a few frames", "[preview][fade]")
{
    voice::RenderFadeIn fade;
    constexpr int kBuffer = 256;
    std::vector<float> signal(kBuffer);
    double time = 100.0;
    for (int i = 0; i < 40; ++i) {
        std::fill(signal.begin(), signal.end(), 1.0f);
        fade.process(signal.data(), kBuffer, time, true);
        REQUIRE(signal == std::vector<float>(kBuffer, 1.0f));
        time += kBuffer + (i % 2 == 0 ? 20.0 : -20.0);   // each stamp off the expected one by 20 frames
    }
}

TEST_CASE("monoOutputBuffer hands out the buffer, or zeroes what it cannot hand out", "[preview][mac]")
{
    // A list of one buffer, as the mono source node's block gets it.
    struct OneBuffer {
        AudioBufferList list;
    };
    OneBuffer storage{};
    storage.list.mNumberBuffers = 1;
    std::vector<float> samples(64, 0.7f);

    SECTION("a buffer that holds the frames is handed out untouched")
    {
        storage.list.mBuffers[0].mData = samples.data();
        storage.list.mBuffers[0].mDataByteSize = static_cast<UInt32>(samples.size() * sizeof(float));
        REQUIRE(mac::monoOutputBuffer(&storage.list, 64) == samples.data());
        REQUIRE(mac::monoOutputBuffer(&storage.list, 10) == samples.data());
        REQUIRE(samples == std::vector<float>(64, 0.7f));
    }
    SECTION("a buffer shorter than the frames asked for is zeroed whole, and not handed out")
    {
        storage.list.mBuffers[0].mData = samples.data();
        storage.list.mBuffers[0].mDataByteSize = 32 * sizeof(float);   // 32 of the 64 floats
        REQUIRE(mac::monoOutputBuffer(&storage.list, 64) == nullptr);
        REQUIRE(std::all_of(samples.begin(), samples.begin() + 32, [](float v) { return v == 0.0f; }));
        REQUIRE(std::all_of(samples.begin() + 32, samples.end(), [](float v) { return v == 0.7f; }));   // not past its size
    }
    SECTION("a buffer without data is not touched, and not handed out")
    {
        storage.list.mBuffers[0].mData = nullptr;
        storage.list.mBuffers[0].mDataByteSize = 64 * sizeof(float);
        REQUIRE(mac::monoOutputBuffer(&storage.list, 64) == nullptr);
    }
    SECTION("a list without buffers, or none at all, is not handed out")
    {
        storage.list.mNumberBuffers = 0;
        REQUIRE(mac::monoOutputBuffer(&storage.list, 64) == nullptr);
        REQUIRE(mac::monoOutputBuffer(nullptr, 64) == nullptr);
    }
}

TEST_CASE("PreviewOutput reports the latency of the device it plays on, and none when it does not", "[mac][preview]")
{
    std::atomic<int> calls{0};
    mac::PreviewOutput output;
    REQUIRE(output.outputLatencySeconds() == 0.0);   // nothing runs

    REQUIRE(output.start(48000.0, [&](float* mono, int n) {
        writeSilence(mono, n);
        ++calls;
    }));
    pumpMainQueue(1.0, [&] { return calls.load() > 0; });

    // Asked of the device the engine is on: whatever it is, its buffer alone is a few milliseconds, and
    // no real output is seconds late.
    const double latency = output.outputLatencySeconds();
    REQUIRE(latency > 0.0005);
    REQUIRE(latency < 3.0);
    // Read again, not kept: the same device says the same.
    REQUIRE(output.outputLatencySeconds() == Catch::Approx(latency));

    output.stop();
    REQUIRE(output.outputLatencySeconds() == 0.0);
}

TEST_CASE("PreviewOutput keeps what the render block points to until the engine has been released", "[mac][preview]")
{
    // The Render lives in the session the render block points to. It must go with the session, which
    // the release block drops after the engine and the source node, on its own queue: not at the end of
    // stop(), on the caller's thread, while a render call that outlived [engine stop] could still reach it.
    struct Token {
        explicit Token(std::atomic<int>& state) : state_(state) {}
        ~Token() { state_.store([NSThread isMainThread] ? 1 : 2); }   // 1: on the main thread, 2: elsewhere
        std::atomic<int>& state_;
    };
    std::atomic<int> destroyed{0};
    std::atomic<int> calls{0};
    mac::PreviewOutput output;
    {
        auto token = std::make_shared<Token>(destroyed);
        REQUIRE(output.start(48000.0, [token, &calls](float* mono, int n) {
            writeSilence(mono, n);
            ++calls;
        }));
    }
    pumpMainQueue(1.0, [&] { return calls.load() > 0; });
    REQUIRE(destroyed.load() == 0);   // the session holds it

    output.stop();
    pumpMainQueue(2.0, [&] { return destroyed.load() != 0; });
    REQUIRE(destroyed.load() == 2);
}

TEST_CASE("PreviewOutput can be destroyed while a configuration change is queued", "[mac][preview]")
{
    std::atomic<int> calls{0};
    int stopped = 0;
    {
        mac::PreviewOutput output;
        output.onStopped = [&] { ++stopped; };
        REQUIRE(output.start(48000.0, [&](float* mono, int n) {
            writeSilence(mono, n);
            ++calls;
        }));
        pumpMainQueue(1.0, [&] { return calls.load() > 0; });

        // Posted from a background thread while the main thread does not run its queue: the observer's
        // block is queued (the posting thread waits for it), then the output goes away.
        output.simulateOutputChangeForTesting(true, true);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    const int atDestruction = calls.load();
    pumpMainQueue(0.5, [] { return false; });   // the queued block runs now, on nothing
    REQUIRE(calls.load() == atDestruction);
    REQUIRE(stopped == 0);
}
