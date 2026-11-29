#include "calibration.hpp"
#include "generator.hpp"

#include <charconv>
#include <cstdio>
#include <cstring>
#include <exception>
#include <iostream>
#include <string>

namespace {

constexpr int EXIT_USAGE = 1;
constexpr int EXIT_INPUT = 2;
constexpr int EXIT_VERIFY = 3;

void printUsage() {
    std::cerr << "Usage: orderbook_gen --tables FILE --preset typical|large|long --seed N --messages N\n"
            << "       [--warmup N] [--drift T] [--snapshot-only] [--out FILE|-] [--itch-out FILE] [--verify]\n";
}

bool parseNumber(const char* text, std::uint64_t& value) {
    const char* end = text + std::strlen(text);
    auto [stop, error] = std::from_chars(text, end, value);
    return error == std::errc {} && stop == end && end != text;
}

}

int main(int argc, char** argv) {
    std::string tablesPath;
    RunOptions options;
    bool verify {false};
    bool haveMessages {false};

    for (int i {1}; i < argc; ++i) {
        std::string flag = argv[i];
        bool hasValue = i + 1 < argc;

        if (flag == "--snapshot-only") {
            options.snapshotOnly = true;
        } else if (flag == "--verify") {
            verify = true;
        } else if (flag == "--tables" && hasValue) {
            tablesPath = argv[++i];
        } else if (flag == "--preset" && hasValue) {
            options.presetName = argv[++i];
        } else if (flag == "--out" && hasValue) {
            options.out = argv[++i];
        } else if (flag == "--itch-out" && hasValue) {
            options.itchOut = argv[++i];
        } else if ((flag == "--seed" || flag == "--messages" || flag == "--warmup" || flag == "--drift") && hasValue) {
            std::uint64_t value {0};
            if (!parseNumber(argv[++i], value)) {
                std::cerr << "ERROR: " << flag << " needs a number\n";
                return EXIT_USAGE;
            }

            if (flag == "--seed") options.seed = value;
            else if (flag == "--messages") {
                options.messages = value;
                haveMessages = true;
            } else if (flag == "--warmup") options.warmup = value;
            else options.drift = value;
        } else {
            std::cerr << "ERROR: unknown or incomplete option " << flag << "\n";
            printUsage();
            return EXIT_USAGE;
        }
    }

    if (tablesPath.empty() || (!haveMessages && !options.snapshotOnly)) {
        printUsage();
        return EXIT_USAGE;
    }
    if (options.presetName != "typical" && options.presetName != "large" && options.presetName != "long") {
        std::cerr << "ERROR: unknown preset " << options.presetName << "\n";
        return EXIT_USAGE;
    }
    if (verify && (options.out.empty() || options.out == "-")) {
        std::cerr << "ERROR: --verify needs --out with a file\n";
        return EXIT_USAGE;
    }
    if (options.drift >= 1'000'000) {
        std::cerr << "ERROR: --drift is in ticks per million messages and must be below 1000000\n";
        return EXIT_USAGE;
    }

    try {
        Calibration tables = loadCalibration(tablesPath);
        RunSummary summary = generate(tables, options);

        std::cerr << "generated " << summary.snapshotRecords << " snapshot and " << summary.timedRecords
                << " timed records, checksum " << summary.checksum << "\n";

        if (verify) {
            std::string problem;
            if (!verifyReplay(options.out, problem)) {
                std::cerr << "ERROR: verify failed: " << problem << "\n";
                return EXIT_VERIFY;
            }
            std::cerr << "verify passed\n";
        }
    } catch (const std::exception& error) {
        std::cerr << "ERROR: " << error.what() << "\n";
        return EXIT_INPUT;
    }
    return 0;
}
