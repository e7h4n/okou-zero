#pragma once

#include "okou/build_config.hpp"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace okou {
using Json = nlohmann::json;
struct Config {
    std::string api_origin = build::api_origin;
    std::string oauth_issuer;
    std::string oauth_client_id = build::oauth_client_id;
    std::string oauth_resource = std::string(build::api_origin) + "/mcp";
    std::string keyboard = "/dev/input/by-path/platform-3f804000.i2c-event";
    std::string framebuffer = "/dev/fb0";
    std::string capture_device = "pulse";
    std::string data_dir;
};
struct HttpResponse {
    long status = 0;
    std::string body;
    std::map<std::string, std::string> headers;
    Json json() const;
};
class HttpError : public std::runtime_error {
  public:
    long status;
    bool uncertain;
    int curl_code;
    std::string oauth_error;
    HttpError(long status, std::string message, bool uncertain = false, int curl_code = 0,
              std::string_view oauth_error = "none");
};
class Http {
  public:
    explicit Http(std::atomic_bool *cancelled = nullptr);
    HttpResponse request(const std::string &method, const std::string &url,
                         std::string_view body = {}, const std::string &bearer = {},
                         const std::map<std::string, std::string> &headers = {},
                         std::FILE *output = nullptr, std::size_t body_limit = 16U * 1024U * 1024U);
    static std::string encode(const std::string &value);

  private:
    std::atomic_bool *cancelled_;
};
struct Tokens {
    std::string access_token;
    std::string refresh_token;
    std::string user_id;
    std::string org_id;
    std::int64_t expires_at = 0;
};
struct DeviceCode {
    std::string device_code, user_code, verification_uri;
    int interval = 5;
    int expires_in = 600;
};
enum class PollState { pending, slow_down, authorized, denied, expired };
struct PollResult {
    PollState state = PollState::pending;
    Tokens tokens;
};
class OAuth {
  public:
    OAuth(Config config, Http &http);
    DeviceCode begin();
    PollResult poll(const DeviceCode &code);
    Tokens refresh(const Tokens &previous);
    Tokens load() const;
    void save(const Tokens &tokens) const;
    void logout(const Tokens &tokens);

  private:
    Config config_;
    Http &http_;
    Json metadata_;
    void discover();
    Tokens parse_tokens(const Json &body, const Tokens &previous = {}) const;
};
struct Message {
    std::string id, role, text;
    bool terminal = false;
    std::string local_sent_at{};
    std::string run_id{};
};
struct SendResult {
    std::string client_event_id;
    bool uncertain = false;
};
class Client {
  public:
    Client(Config config, Http &http, Tokens tokens);
    void set_tokens(Tokens tokens);
    std::string fixed_thread_id();
    std::vector<Message> history(const std::string &thread_id);
    bool has_pending_send(const std::string &thread_id) const;
    std::string upload_voice_chunk(const Json &chunk);
    SendResult send_voice(const std::string &thread_id, const std::string &file_id);
    Json realtime_token();
    static std::string uuid();

  private:
    Config config_;
    Http &http_;
    Tokens tokens_;
    std::string history_thread_;
    std::vector<Json> history_rows_;
    Json tool(const std::string &name, Json arguments);
    Json history_snapshot(const std::string &url);
};
class Realtime {
  public:
    using Notify = std::function<void()>;
    Realtime(std::function<Json()> token_provider, std::string user_id, std::string org_id,
             std::string thread_id, Notify refresh_history);
    ~Realtime();
    Realtime(const Realtime &) = delete;
    Realtime &operator=(const Realtime &) = delete;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
inline constexpr std::uint32_t voice_sample_rate = 16000U;
inline constexpr std::chrono::seconds min_voice_duration{1};
inline constexpr std::size_t min_voice_samples =
    static_cast<std::size_t>(voice_sample_rate) *
    static_cast<std::size_t>(min_voice_duration.count());
constexpr bool voice_recording_too_short(std::size_t samples) noexcept {
    return samples < min_voice_samples;
}
class VoiceRecording {
  public:
    VoiceRecording();
    ~VoiceRecording();
    // Capture thread only. True means a batch is available for the engine.
    bool append(const std::int16_t *pcm, std::size_t count);
    // Engine thread only. Stage may run during capture. Seal after joining it.
    bool stage(Client &client);
    std::size_t seal();
    bool sealed() const;
    std::string finish(Client &client);
    void discard(Client &client);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
class RecordingWaveform;
class AudioCapture {
  public:
    explicit AudioCapture(std::string device);
    ~AudioCapture();
    using Consume = std::function<void(const std::int16_t *, std::size_t)>;
    void start(RecordingWaveform &waveform, Consume consume);
    void request_stop();
    void finish();
    void cancel();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
Config load_config(const std::string &path = {});
void save_config(const Config &config);
} // namespace okou
