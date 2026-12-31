// SPDX-License-Identifier: MIT
#include "okou/core.hpp"
#include "okou/recording_waveform.hpp"
#include <algorithm>
#include <alsa/asoundlib.h>
#include <array>
#include <thread>

namespace okou {
namespace {
constexpr std::size_t max_samples = static_cast<std::size_t>(voice_sample_rate) * 60U * 10U;
int pcm16le(const std::uint8_t *bytes) {
    const int bits = bytes[0] | (static_cast<int>(bytes[1]) << 8);
    return bits < 32768 ? bits : bits - 65536;
}
void require_alsa(int result) {
    // Device names and driver errors are deliberately not placed in diagnostics.
    if (result < 0)
        throw std::runtime_error("ALSA capture configuration failed");
}
} // namespace
struct AudioCapture::Impl {
    explicit Impl(std::string name) : device(std::move(name)) {}
    std::string device;
    std::mutex lifecycle;
    std::atomic_bool stop{false};
    std::thread worker;
    snd_pcm_t *handle = nullptr;
    bool failed = false; // Worker writes; owner reads only after join.

    void loop(RecordingWaveform &waveform, const Consume &consume) noexcept {
        // ALSA S16_LE describes device bytes; decode explicitly for big-endian hosts.
        std::array<unsigned char, 1024> buffer{};
        std::array<std::int16_t, 512> pcm{};
        std::size_t captured = 0;
        while (!stop.load() && captured < max_samples) {
            const auto frames = snd_pcm_readi(handle, buffer.data(), buffer.size() / 2);
            if (frames > 0) {
                const auto count = std::min(
                    {static_cast<std::size_t>(frames), buffer.size() / 2, max_samples - captured});
                try {
                    for (std::size_t i = 0; i < count; ++i)
                        pcm[i] = static_cast<std::int16_t>(pcm16le(buffer.data() + 2 * i));
                    waveform.append(pcm.data(), count);
                    consume(pcm.data(), count);
                    captured += count;
                } catch (...) {
                    failed = true;
                    break;
                }
            } else if (frames == -EPIPE) {
                // Recover an overrun, but never use snd_pcm_recover's potentially
                // unbounded suspend/resume loop.
                if (snd_pcm_prepare(handle) < 0) {
                    failed = true;
                    break;
                }
            } else if (frames == -EAGAIN || frames == 0) {
                const auto ready = snd_pcm_wait(handle, 50);
                if (ready < 0 && ready != -EINTR && ready != -EPIPE) {
                    failed = true;
                    break;
                }
            } else if (frames != -EINTR) {
                failed = true;
                break;
            }
        }
        // Release the microphone even if the engine is waiting for the network.
        close_device();
    }
    void close_device() noexcept {
        if (handle) {
            snd_pcm_drop(handle);
            snd_pcm_close(handle);
            handle = nullptr;
        }
    }
    void join() noexcept {
        stop.store(true);
        if (worker.joinable())
            worker.join();
        else
            close_device(); // Initialization failed before the capture thread started.
    }
};
AudioCapture::AudioCapture(std::string device) : impl_(std::make_unique<Impl>(std::move(device))) {}
AudioCapture::~AudioCapture() {
    cancel();
}
void AudioCapture::start(RecordingWaveform &waveform, Consume consume) {
    std::lock_guard<std::mutex> lock(impl_->lifecycle);
    if (impl_->worker.joinable())
        throw std::logic_error("Finish or cancel the previous recording first");
    if (impl_->device.empty())
        throw std::invalid_argument("Capture device is empty");
    impl_->failed = false;
    impl_->stop.store(false);
    require_alsa(snd_pcm_open(&impl_->handle, impl_->device.c_str(), SND_PCM_STREAM_CAPTURE,
                              SND_PCM_NONBLOCK));
    try {
        snd_pcm_hw_params_t *raw = nullptr;
        require_alsa(snd_pcm_hw_params_malloc(&raw));
        std::unique_ptr<snd_pcm_hw_params_t, decltype(&snd_pcm_hw_params_free)> params(
            raw, snd_pcm_hw_params_free);
        require_alsa(snd_pcm_hw_params_any(impl_->handle, raw));
        require_alsa(
            snd_pcm_hw_params_set_access(impl_->handle, raw, SND_PCM_ACCESS_RW_INTERLEAVED));
        require_alsa(snd_pcm_hw_params_set_format(impl_->handle, raw, SND_PCM_FORMAT_S16_LE));
        require_alsa(snd_pcm_hw_params_set_channels(impl_->handle, raw, 1));
        require_alsa(snd_pcm_hw_params_set_rate(impl_->handle, raw, voice_sample_rate, 0));
        snd_pcm_uframes_t period = 512, buffer = 4096;
        int direction = 0;
        require_alsa(
            snd_pcm_hw_params_set_period_size_near(impl_->handle, raw, &period, &direction));
        require_alsa(snd_pcm_hw_params_set_buffer_size_near(impl_->handle, raw, &buffer));
        require_alsa(snd_pcm_hw_params(impl_->handle, raw));
        require_alsa(snd_pcm_prepare(impl_->handle));
        waveform.clear();
        impl_->worker = std::thread([p = impl_.get(), &waveform, consume = std::move(consume)] {
            p->loop(waveform, consume);
        });
    } catch (...) {
        impl_->join();
        throw;
    }
}
void AudioCapture::request_stop() {
    impl_->stop.store(true);
}
void AudioCapture::finish() {
    std::lock_guard<std::mutex> lock(impl_->lifecycle);
    impl_->join();
    if (impl_->failed)
        throw std::runtime_error("ALSA recording failed; recording discarded");
}
void AudioCapture::cancel() {
    std::lock_guard<std::mutex> lock(impl_->lifecycle);
    impl_->join();
    impl_->failed = false;
}
} // namespace okou
