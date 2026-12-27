#include "audio_device.hpp"

#include "audio_output.hpp"

#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace omega::audio {
namespace {
constexpr std::size_t grain_frames = 512;
constexpr std::size_t buffer_count = 3;
constexpr std::size_t overflow_cap_frames = 2 * Mixer::output_rate;

double seconds_now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void check_sl(SLresult result, const char* operation) {
    if (result != SL_RESULT_SUCCESS)
        throw std::runtime_error(std::string("Audio device: OpenSL ES ") + operation +
                                 " failed (" + std::to_string(result) + ")");
}
}  // namespace

struct Device::Impl {
    Impl(std::size_t prime, bool mute)
        : ring(prime * 2, prime), muted(mute) {
        for (auto& buffer : buffers) buffer.resize(grain_frames * 2);
    }

    ~Impl() { close(); }

    static void queue_callback(SLAndroidSimpleBufferQueueItf, void* context) noexcept {
        auto* self = static_cast<Impl*>(context);
        if (self && !self->closing.load()) self->refill();
    }

    void open() {
        closing = false;
        callback_failed = false;
        try {
            check_sl(slCreateEngine(&engine_object, 0, nullptr, 0, nullptr, nullptr), "slCreateEngine");
            check_sl((*engine_object)->Realize(engine_object, SL_BOOLEAN_FALSE), "engine Realize");
            check_sl((*engine_object)->GetInterface(engine_object, SL_IID_ENGINE, &engine), "engine interface");

            check_sl((*engine)->CreateOutputMix(engine, &mix_object, 0, nullptr, nullptr), "CreateOutputMix");
            check_sl((*mix_object)->Realize(mix_object, SL_BOOLEAN_FALSE), "output mix Realize");

            SLDataLocator_AndroidSimpleBufferQueue queue_locator{
                SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, static_cast<SLuint32>(buffer_count)};
            SLDataFormat_PCM pcm_format{
                SL_DATAFORMAT_PCM,
                2,
                SL_SAMPLINGRATE_48,
                SL_PCMSAMPLEFORMAT_FIXED_16,
                SL_PCMSAMPLEFORMAT_FIXED_16,
                SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT,
                SL_BYTEORDER_LITTLEENDIAN};
            SLDataSource source{&queue_locator, &pcm_format};
            SLDataLocator_OutputMix output_locator{SL_DATALOCATOR_OUTPUTMIX, mix_object};
            SLDataSink sink{&output_locator, nullptr};
            const SLInterfaceID ids[] = {SL_IID_ANDROIDSIMPLEBUFFERQUEUE};
            const SLboolean required[] = {SL_BOOLEAN_TRUE};
            check_sl((*engine)->CreateAudioPlayer(engine, &player_object, &source, &sink, 1, ids, required),
                     "CreateAudioPlayer");
            check_sl((*player_object)->Realize(player_object, SL_BOOLEAN_FALSE), "player Realize");
            check_sl((*player_object)->GetInterface(player_object, SL_IID_PLAY, &play), "player interface");
            check_sl((*player_object)->GetInterface(player_object, SL_IID_ANDROIDSIMPLEBUFFERQUEUE, &queue),
                     "buffer queue interface");
            check_sl((*queue)->RegisterCallback(queue, &Impl::queue_callback, this), "RegisterCallback");

            next_buffer = 0;
            for (std::size_t i = 0; i < buffer_count; ++i) enqueue(i);
            check_sl((*play)->SetPlayState(play, SL_PLAYSTATE_PLAYING), "SetPlayState");
        } catch (...) {
            close();
            throw;
        }
    }

    void close() {
        closing = true;
        if (play) (*play)->SetPlayState(play, SL_PLAYSTATE_STOPPED);
        if (queue) (*queue)->Clear(queue);
        if (player_object) {
            (*player_object)->Destroy(player_object);
            player_object = nullptr;
        }
        play = nullptr;
        queue = nullptr;
        if (mix_object) {
            (*mix_object)->Destroy(mix_object);
            mix_object = nullptr;
        }
        if (engine_object) {
            (*engine_object)->Destroy(engine_object);
            engine_object = nullptr;
        }
        engine = nullptr;
    }

    void feed() {
        while (overflow_at < overflow.size()) {
            const auto remaining = (overflow.size() - overflow_at) / 2;
            const auto wrote = ring.write(overflow.data() + overflow_at, remaining);
            if (!wrote) break;
            overflow_at += wrote * 2;
        }
        if (overflow_at == overflow.size()) {
            overflow.clear();
            overflow_at = 0;
        } else if (overflow_at > overflow.size() / 2) {
            overflow.erase(overflow.begin(), overflow.begin() + static_cast<std::ptrdiff_t>(overflow_at));
            overflow_at = 0;
        }
    }

    std::size_t overflow_frames() const { return (overflow.size() - overflow_at) / 2; }

    void enqueue(std::size_t index) {
        auto& out = buffers[index];
        {
            std::lock_guard lock(mutex);
            feed();
            ring.read(out.data(), grain_frames);
            if (muted || background_muted.load())
                std::fill(out.begin(), out.end(), std::int16_t{0});
            feed();
        }
        check_sl((*queue)->Enqueue(queue, out.data(),
                                   static_cast<SLuint32>(out.size() * sizeof(std::int16_t))), "Enqueue");
    }

    void refill() noexcept {
        if (closing.load() || !queue) return;
        const auto index = next_buffer;
        next_buffer = (next_buffer + 1) % buffer_count;
        try {
            enqueue(index);
        } catch (...) {
            callback_failed = true;
        }
    }

    PcmRing ring;
    std::array<std::vector<std::int16_t>, buffer_count> buffers;
    std::vector<std::int16_t> overflow;
    std::size_t overflow_at = 0;
    std::size_t next_buffer = 0;
    bool muted = false;
    std::atomic<bool> background_muted{false};
    mutable std::mutex mutex;
    std::atomic<bool> closing{true};
    std::atomic<bool> callback_failed{false};
    SLObjectItf engine_object = nullptr;
    SLEngineItf engine = nullptr;
    SLObjectItf mix_object = nullptr;
    SLObjectItf player_object = nullptr;
    SLPlayItf play = nullptr;
    SLAndroidSimpleBufferQueueItf queue = nullptr;
    std::uint64_t submitted = 0, dropped = 0, lost_frames = 0;
    OutputRecovery recovery;
    bool simulate_gone = false;
    std::vector<std::string> log;
};

Device::Device(double latency_seconds, bool muted, bool simulate_absent) : latency_(latency_seconds) {
    const auto prime = static_cast<std::size_t>(latency_seconds * Mixer::output_rate);
    if (prime < Mixer::output_rate / 100)
        throw std::runtime_error("Audio device: latency must be at least 10 ms");
    impl_ = std::make_unique<Impl>(prime, muted);
    auto& d = *impl_;
    d.simulate_gone = simulate_absent;
    try {
        if (simulate_absent)
            throw std::runtime_error("Audio device: no output device (simulated)");
        d.open();
        d.log.push_back("Audio device (Android): OpenSL ES, 48 kHz stereo, 512-frame buffers");
    } catch (const std::exception& e) {
        d.close();
        d.recovery.start_absent(seconds_now());
        d.log.push_back(std::string(e.what()) + "; starting without audio output (silent)");
    }
}

Device::~Device() = default;

void Device::submit(const std::vector<std::int16_t>& samples) {
    std::lock_guard control(public_mutex_);
    if (samples.size() % 2) throw std::runtime_error("Audio device: odd sample count");
    const auto frames = samples.size() / 2;
    auto& d = *impl_;
    const double now = seconds_now();
    if (d.callback_failed.exchange(false) && !d.recovery.lost()) {
        d.close();
        d.recovery.lose(now);
    }
    if (d.recovery.lost() && !d.simulate_gone && d.recovery.try_now(now)) {
        try {
            d.close();
            {
                std::lock_guard lock(d.mutex);
                d.ring.clear();
                d.overflow.clear();
                d.overflow_at = 0;
            }
            d.open();
            d.recovery.reopened();
            d.log.push_back("Audio device (Android): output reopened");
        } catch (const std::exception& e) {
            d.recovery.reopen_failed(now);
            d.log.push_back(e.what());
        }
    }
    if (d.recovery.lost()) {
        d.dropped += frames;
        d.lost_frames += frames;
        return;
    }
    std::lock_guard lock(d.mutex);
    d.feed();
    const auto wrote = d.overflow_frames() == 0 ? d.ring.write(samples.data(), frames) : 0;
    const auto remaining = frames - wrote;
    const auto room = Impl::overflow_cap_frames - std::min(Impl::overflow_cap_frames, d.overflow_frames());
    const auto buffered = std::min(remaining, room);
    if (buffered) {
        d.overflow.insert(d.overflow.end(), samples.begin() + static_cast<std::ptrdiff_t>(wrote * 2),
                          samples.begin() + static_cast<std::ptrdiff_t>((wrote + buffered) * 2));
    }
    d.submitted += wrote + buffered;
    d.dropped += frames - wrote - buffered;
}

Device::Stats Device::stats() const {
    std::lock_guard control(public_mutex_);
    std::lock_guard lock(impl_->mutex);
    const auto& d = *impl_;
    Stats s{d.ring.underruns(), d.ring.silent_frames(), d.submitted, d.dropped,
            d.ring.queued() + d.overflow_frames()};
    s.losses = d.recovery.losses();
    s.reopens = d.recovery.reopens();
    s.failed_reopens = d.recovery.failed_reopens();
    s.lost_frames = d.lost_frames;
    s.lost = d.recovery.lost();
    s.started_absent = d.recovery.started_absent();
    s.background_muted = d.background_muted.load();
    return s;
}

void Device::set_background_muted(bool on) {
    std::lock_guard control(public_mutex_);
    auto& d = *impl_;
    if (d.background_muted.exchange(on) != on)
        d.log.push_back(on ? "Audio device (Android): output muted in background"
                           : "Audio device (Android): output resumed in foreground");
}

bool Device::background_muted() const {
    std::lock_guard control(public_mutex_);
    return impl_->background_muted.load();
}

std::vector<std::string> Device::take_log() {
    std::lock_guard control(public_mutex_);
    return std::exchange(impl_->log, {});
}

void Device::simulate_loss(bool gone) {
    std::lock_guard control(public_mutex_);
    auto& d = *impl_;
    if (gone) d.simulate_gone = true;
    d.close();
    d.recovery.lose(seconds_now());
}

void Device::simulate_default_change() {
    std::lock_guard control(public_mutex_);
    simulate_loss(false);
}

void Device::simulate_device_back() {
    std::lock_guard control(public_mutex_);
    impl_->simulate_gone = false;
    impl_->recovery.retry_soon(seconds_now());
}

void Device::set_retry_seconds(double seconds) {
    std::lock_guard control(public_mutex_);
    impl_->recovery.set_retry(seconds);
}

}  // namespace omega::audio
