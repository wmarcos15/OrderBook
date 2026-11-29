#include "coinbase_convert.hpp"

#include <cstdio>
#include <exception>
#include <string>

namespace {

void printUsage() {
    std::fprintf(stderr,
        "Usage: orderbook_cb2rpl --out FILE [--product BTC-USD] [--max-lines N] [--clip-band N]\n"
        "                        [--unit N] [--verify] HH.ndjson.gz...\n"
        "Exit: 0 ok, 1 usage, 2 input, 3 verify failed\n");
}

bool parseNumber(const std::string& text, std::uint64_t& value) {
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos) return false;

    try {
        value = std::stoull(text);
    } catch (const std::exception&) {
        return false;
    }
    return true;
}

}

int main(int argc, char** argv) {
    convert::CoinbaseOptions options;

    for (int i {1}; i < argc; ++i) {
        std::string arg = argv[i];
        std::string value;
        std::uint64_t number {0};

        // The options that take a value
        bool needsValue = arg == "--out" || arg == "--product" || arg == "--max-lines" || arg == "--clip-band" || arg == "--unit";
        if (needsValue) {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "ERROR: %s needs a value\n", arg.c_str());
                printUsage();
                return 1;
            }
            value = argv[++i];
        }

        if (arg == "--out") {
            options.out = value;
        } else if (arg == "--product") {
            if (value.empty() || value.size() > 31) {
                std::fprintf(stderr, "ERROR: --product needs a name of 1 to 31 characters\n");
                return 1;
            }
            options.product = value;
        } else if (arg == "--max-lines") {
            if (!parseNumber(value, number)) {
                std::fprintf(stderr, "ERROR: --max-lines needs a number\n");
                return 1;
            }
            options.maxLines = number;
        } else if (arg == "--clip-band") {
            if (!parseNumber(value, number) || number == 0 || number > 0x7fffffffULL) {
                std::fprintf(stderr, "ERROR: --clip-band needs a number of prices from 1 to 2147483647\n");
                return 1;
            }
            options.clipBand = static_cast<std::int64_t>(number);
        } else if (arg == "--unit") {
            if (!parseNumber(value, number) || number == 0) {
                std::fprintf(stderr, "ERROR: --unit needs a number of satoshis from 1\n");
                return 1;
            }
            options.unit = number;
        } else if (arg == "--verify") {
            options.verify = true;
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "ERROR: unknown option %s\n", arg.c_str());
            printUsage();
            return 1;
        } else {
            options.inputs.push_back(arg);
        }
    }

    if (options.inputs.empty() || options.out.empty()) {
        std::fprintf(stderr, "ERROR: an input file and --out are needed\n");
        printUsage();
        return 1;
    }

    return convert::runCoinbase(options);
}
