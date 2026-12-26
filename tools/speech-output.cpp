#include "speech-output.h"

#include "error.h"
#include "json.h"
#include "wav.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <fcntl.h>
#include <io.h>
#include <random>
#include <windows.h>
#endif

namespace irodori {

namespace {

FILE * make_temp_file() {
#if defined(_WIN32)
    wchar_t dir[MAX_PATH + 1]{};
    const DWORD len = GetTempPathW(MAX_PATH + 1, dir);
    if (len == 0 || len > MAX_PATH) return nullptr;
    std::random_device rd;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 64; attempt++) {
        const uint64_t r0 = ((uint64_t) rd() << 32) | rd();
        const uint64_t r1 = ((uint64_t) rd() << 32) | rd();
        wchar_t name[64];
        std::swprintf(name, 64, L"irodori-%016llx%016llx.tmp", (unsigned long long) r0, (unsigned long long) r1);
        const std::wstring path = std::wstring(dir) + name;
        h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (h != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_FILE_EXISTS) return nullptr;
    }
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(h), _O_RDWR | _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        return nullptr;
    }
    FILE * f = _fdopen(fd, "w+b");
    if (!f) _close(fd);
    return f;
#else
    return std::tmpfile();
#endif
}

}  // namespace

SpeechOutput::SpeechOutput(http::Reply & reply, const std::string & format, int rate, bool sse, uint64_t seed, bool native_pcm)
    : reply_(reply), rate_(rate), sse_(sse), wav_(format == "wav"), native_pcm_(native_pcm), seed_(seed), encoder_(select(format)) {}

SpeechOutput::Encoder SpeechOutput::select(const std::string & format) {
    if (format == "pcm" || wav_) {
        type_ = wav_ ? "audio/wav" : "audio/pcm";
        return PcmEncoder(rate_, native_pcm_ ? 24000 : 48000);
    }
    if (format == "flac") {
        type_ = "audio/flac";
        return FlacEncoder(rate_);
    }
    if (format == "opus") {
        type_ = "audio/ogg";
        return audio::OpusEncoder(rate_);
    }
    if (format == "mp3") {
        type_ = "audio/mpeg";
        return audio::Mp3Encoder(rate_);
    }
    if (format == "aac") {
        type_ = "audio/aac";
        return audio::AacEncoder(rate_);
    }
    throw RequestError("unsupported", "response_format takes mp3, opus, aac, flac, wav or pcm", "response_format");
}

void SpeechOutput::write(const float * samples, size_t n) {
    samples_ += n;
    std::string bytes;
    std::visit([&](auto & enc) { enc.write(samples, n, bytes); }, encoder_);
    if (!wav_ || sse_) {
        send(bytes);
        return;
    }
    if (samples_ * 2 > UINT32_MAX - 36) throw RequestError("out_of_range", "Speech too long for a WAVE file", "input");
    // An ordinary WAVE file needs an exact length before the first sample. Keep long paragraphs off the heap.
    if (!file_ && samples_ * 2 > 8 * 1024 * 1024) {
        file_.reset(make_temp_file());
        if (!file_) throw std::runtime_error("cannot create a temporary WAVE file");
        bytes.insert(0, buffered_);
        std::string().swap(buffered_);
    }
    if (!file_) buffered_ += bytes;
    else if (std::fwrite(bytes.data(), 1, bytes.size(), file_.get()) != bytes.size()) throw std::runtime_error("cannot buffer WAVE data");
}

void SpeechOutput::send(std::string & bytes) {
    if (!started_) {
        reply_.headers += "X-Sample-Rate: " + std::to_string(rate_) + "\r\nX-Speech-Seed: " + std::to_string(seed_) + "\r\n";
        if (wav_ && !sse_) return;
        if (wav_) bytes.insert(0, wav_header(rate_, UINT32_MAX));
        reply_.stream(type_, sse_);
        started_ = true;
    }
    if (bytes.empty()) return;
    if (sse_) {
        const auto data = base64(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size());
        reply_.chunk("data: {\"type\":\"speech.audio.delta\",\"audio\":\"" + data + "\"}\n\n");
    } else {
        reply_.chunk(bytes);
    }
}

void SpeechOutput::finish() {
    std::string bytes;
    std::visit([&](auto & enc) { enc.finish(bytes); }, encoder_);
    send(bytes);
    if (wav_ && !sse_) {
        const auto header = wav_header(rate_, (uint32_t) (samples_ * 2));
        if (file_) reply_.file(type_, header, file_.get(), samples_ * 2);
        else reply_.send(200, header + buffered_, type_);
        return;
    }
    if (sse_) {
        const uint64_t count = rate_ == 24000 && !native_pcm_ ? (samples_ + 1) / 2 : samples_;
        reply_.chunk("data: {\"type\":\"speech.audio.done\",\"seed\":" + std::to_string(seed_) + ",\"samples\":" +
                     std::to_string(count) + ",\"stop\":\"complete\"}\n\n");
    }
    reply_.finish();
}

}  // namespace irodori
