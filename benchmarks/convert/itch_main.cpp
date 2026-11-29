#include "itch_convert.hpp"

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <sstream>
#include <string>

namespace {

void printUsage() {
    std::fprintf(stderr,
        "Usage: orderbook_itch2rpl --out FILE (--stock SYM[,SYM...] | --top N | --median)\n"
        "                          [--max-bytes N] [--clip-band N] [--verify] FILE.gz\n"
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
    convert::ItchOptions options;
    int choices {0};

    for (int i {1}; i < argc; ++i) {
        std::string arg = argv[i];
        std::string value;
        std::uint64_t number {0};

        // The options that take a value
        bool needsValue = arg == "--out" || arg == "--stock" || arg == "--top" || arg == "--max-bytes" || arg == "--clip-band";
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
        } else if (arg == "--stock") {
            std::stringstream list(value);
            std::string symbol;
            while (std::getline(list, symbol, ','))
                if (!symbol.empty()) options.stocks.push_back(symbol);
            if (options.stocks.empty()) {
                std::fprintf(stderr, "ERROR: --stock needs at least one symbol\n");
                return 1;
            }
            ++choices;
        } else if (arg == "--top") {
            if (!parseNumber(value, number) || number == 0 || number > 65'535) {
                std::fprintf(stderr, "ERROR: --top needs a number from 1 to 65535\n");
                return 1;
            }
            options.top = static_cast<unsigned>(number);
            ++choices;
        } else if (arg == "--median") {
            options.median = true;
            ++choices;
        } else if (arg == "--max-bytes") {
            if (!parseNumber(value, number)) {
                std::fprintf(stderr, "ERROR: --max-bytes needs a number\n");
                return 1;
            }
            options.maxBytes = number;
        } else if (arg == "--clip-band") {
            if (!parseNumber(value, number) || number == 0 || number > 0x7fffffffULL) {
                std::fprintf(stderr, "ERROR: --clip-band needs a number of prices from 1 to 2147483647\n");
                return 1;
            }
            options.clipBand = static_cast<std::int64_t>(number);
        } else if (arg == "--verify") {
            options.verify = true;
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "ERROR: unknown option %s\n", arg.c_str());
            printUsage();
            return 1;
        } else if (options.input.empty()) {
            options.input = arg;
        } else {
            std::fprintf(stderr, "ERROR: more than one input file\n");
            printUsage();
            return 1;
        }
    }

    if (options.input.empty() || options.out.empty() || choices != 1) {
        if (choices > 1) std::fprintf(stderr, "ERROR: use only one of --stock, --top and --median\n");
        else std::fprintf(stderr, "ERROR: an input file, --out and one of --stock, --top and --median are needed\n");
        printUsage();
        return 1;
    }

    return convert::runItch(options);
}
