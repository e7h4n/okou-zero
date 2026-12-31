// SPDX-License-Identifier: MIT
#include "okou/core.hpp"
#include <algorithm>
#include <array>
#include <deque>
#include <openssl/evp.h>
#include <opus/opus.h>

namespace okou {
namespace {
constexpr std::size_t frame_size = voice_sample_rate / 50; // 20 ms
constexpr std::size_t batch_size = 250;
using Packets = std::vector<std::string>;

void check_opus(int result) {
    if (result < 0)
        throw std::runtime_error("Could not encode voice");
}
} // namespace

struct VoiceRecording::Impl {
    std::unique_ptr<OpusEncoder, decltype(&opus_encoder_destroy)> encoder{
        opus_encoder_create(voice_sample_rate, 1, OPUS_APPLICATION_AUDIO, nullptr),
        opus_encoder_destroy};
    int lookahead = 0;
    std::array<std::int16_t, frame_size> frame{};
    std::size_t samples = 0;
    Packets tail;
    bool sealed = false;

    // The microphone publishes whole batches. Only the engine worker advances
    // the upload, and it never holds the capture lock during an HTTP request.
    std::mutex mutex;
    std::deque<Packets> ready;
    const std::string id = Client::uuid();
    std::size_t offset = 0;
    bool started = false;
    std::string file;

    Impl() {
        if (!encoder)
            throw std::runtime_error("Could not start voice encoder");
        check_opus(opus_encoder_ctl(encoder.get(), OPUS_SET_BITRATE(32000)));
        check_opus(opus_encoder_ctl(encoder.get(), OPUS_SET_VBR(0)));
        check_opus(opus_encoder_ctl(encoder.get(), OPUS_GET_LOOKAHEAD(&lookahead)));
    }

    void encode() {
        std::array<unsigned char, 1275> packet{};
        const auto length =
            opus_encode(encoder.get(), frame.data(), frame_size, packet.data(), packet.size());
        check_opus(length);
        std::array<unsigned char, 1701> text{};
        const auto size = EVP_EncodeBlock(text.data(), packet.data(), length);
        tail.emplace_back(reinterpret_cast<const char *>(text.data()), size);
    }

    void send(Client &client, const Packets &packets, bool final) {
        Json chunk = {{"recordingId", id},
                      {"offset", offset},
                      {"packets", packets},
                      {"preSkip", lookahead * 3}};
        if (final)
            chunk["samples"] = samples;
        started = true;
        file = client.upload_voice_chunk(chunk);
        offset += packets.size();
    }
};

VoiceRecording::VoiceRecording() : impl_(std::make_unique<Impl>()) {}
VoiceRecording::~VoiceRecording() = default;

bool VoiceRecording::append(const std::int16_t *pcm, std::size_t count) {
    auto &v = *impl_;
    bool ready = false;
    while (count) {
        const auto used = v.samples % frame_size;
        const auto n = std::min(count, frame_size - used);
        std::copy_n(pcm, n, v.frame.begin() + used);
        v.samples += n;
        pcm += n;
        count -= n;
        if (used + n != frame_size)
            continue;
        v.encode();
        if (v.tail.size() == batch_size) {
            std::lock_guard<std::mutex> lock(v.mutex);
            v.ready.emplace_back();
            v.ready.back().swap(v.tail);
            ready = true;
        }
    }
    return ready;
}

std::size_t VoiceRecording::seal() {
    auto &v = *impl_;
    if (!v.sealed && !voice_recording_too_short(v.samples)) {
        // Flush libopus delay even on exact frame boundaries. Padding is not
        // part of the 16 kHz sample count sent to the Ogg writer.
        const auto remaining = v.samples % frame_size;
        std::fill(v.frame.begin() + remaining, v.frame.end(), 0);
        v.encode();
        if (remaining + v.lookahead > frame_size) {
            v.frame.fill(0);
            v.encode();
        }
        v.encoder.reset();
        v.sealed = true;
    }
    return v.samples;
}

bool VoiceRecording::sealed() const {
    return impl_->sealed;
}

bool VoiceRecording::stage(Client &client) {
    auto &v = *impl_;
    std::unique_lock<std::mutex> lock(v.mutex);
    if (v.ready.empty())
        return false;
    const auto &batch = v.ready.front();
    lock.unlock();
    v.send(client, batch, false);
    lock.lock();
    v.ready.pop_front();
    return true;
}

std::string VoiceRecording::finish(Client &client) {
    auto &v = *impl_;
    if (!v.sealed)
        throw std::logic_error("Recording is not ready");
    if (v.file.empty()) {
        // Drain any unacknowledged batches before finalizing.
        while (stage(client)) {
        }
        v.send(client, v.tail, true);
    }
    return v.file;
}

void VoiceRecording::discard(Client &client) {
    auto &v = *impl_;
    if (v.started && v.file.empty()) {
        client.upload_voice_chunk({{"recordingId", v.id},
                                   {"offset", v.offset},
                                   {"packets", Json::array()},
                                   {"discard", true}});
    }
}
} // namespace okou
