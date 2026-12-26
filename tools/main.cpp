// irodori-cpu: Irodori-TTS v5-Small and its distillations on the CPU.

#include <cstdio>
#include <exception>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include "models.h"
#include "serve.h"
#include "update.h"
#include "version.h"
#include "voice.h"

namespace {

#if defined(_WIN32)
constexpr const char * kProgram = "irodori-cpu-windows";
#else
constexpr const char * kProgram = "irodori-cpu";
#endif

const char * kUsage =
#if defined(_WIN32)
    "usage: irodori-cpu-windows COMMAND ...\n"
#else
    "usage: irodori-cpu COMMAND ...\n"
#endif
    "  worker MODEL [options]           answers JSON Lines on stdin as speech.cpp's speech worker does\n"
    "  serve MODEL [MODEL] [options]    serves OpenAI's speech API over HTTP on 127.0.0.1:8080\n"
    "  say MODEL --text TEXT -o OUT.wav speaks a text into a WAVE file\n"
    "  options MODEL [--json]           lists the options a request and the command line take\n"
    "  pull NAME[:TYPE]...              fetches models or fast-24k and prints their paths\n"
    "  voice [--lufs X | --keep-loudness] [--model MODEL] REF.wav... OUT.voice.gguf\n"
    "                                   makes a voice file from recordings\n"
    "  update [--check]                 installs the latest release\n"
    "  --version\n"
    "MODEL is a .gguf file or one of irodori-tts-v5-mf, irodori-tts-v5, irodori-tts-v5-pdd4 and irodori-tts-v5-pdd2,\n"
    "with :q8_0 (the default) or :f16.\n";

#if defined(_WIN32)
std::string wide_to_utf8(const wchar_t * s) {
    if (!s || !*s) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out((size_t) n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), n, nullptr, nullptr);
    return out;
}
#endif

}  // namespace

int main(int argc, char ** argv) {
#if defined(_WIN32)
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    std::vector<std::string> utf8_storage;
    std::vector<char *> utf8_argv;
    int wargc = 0;
    if (wchar_t ** wargv = CommandLineToArgvW(GetCommandLineW(), &wargc); wargv && wargc > 0) {
        utf8_storage.reserve((size_t) wargc);
        utf8_argv.reserve((size_t) wargc + 1);
        for (int i = 0; i < wargc; i++) utf8_storage.push_back(wide_to_utf8(wargv[i]));
        for (std::string & s : utf8_storage) utf8_argv.push_back(s.data());
        utf8_argv.push_back(nullptr);
        LocalFree(wargv);
        argc = wargc;
        argv = utf8_argv.data();
    }
#endif
    const std::string command = argc > 1 ? argv[1] : "";
    if (command == "worker" || command == "say" || command == "serve" || command == "options") return irodori::serve(argc, argv);
    try {
        if (command == "--version" || command == "version") {
            std::printf("%s %s\n", kProgram, IRODORI_CPU_VERSION);
            return 0;
        }
        if (command == "pull") {
            if (argc < 3) throw std::runtime_error(std::string("usage: ") + kProgram + " pull NAME[:TYPE]...");
            for (int i = 2; i < argc; i++) std::printf("%s\n", irodori::pull(argv[i]).u8string().c_str());
            return 0;
        }
        if (command == "voice") return irodori::voice(argc, argv);
        if (command == "update") return irodori::update(argc, argv);
        std::fputs(kUsage, command.empty() || command == "--help" || command == "-h" ? stdout : stderr);
        return command.empty() || command == "--help" || command == "-h" ? 0 : 2;
    } catch (const std::exception & e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
