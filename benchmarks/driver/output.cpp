#include "output.hpp"

#include <filesystem>
#include <stdexcept>

namespace output {

const char* statusName(int code) {
    switch (code) {
        case 0: return "ok";
        case 1: return "usage";
        case 2: return "input";
        case 3: return "library";
        case BENCH_CHECK_FAILED: return "check_failed";
        case BENCH_MEMORY_CAP: return "memory_cap";
        case BENCH_ENGINE_THREW: return "engine_threw";
        case BENCH_SKIPPED: return "skipped";
        default: return "error";
    }
}

std::string jsonEscape(const std::string& text) {
    std::string result;
    for (char c : text) {
        switch (c) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof buffer, "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
                    result += buffer;
                } else {
                    result += c;
                }
        }
    }
    return result;
}

std::string csvField(const std::string& text) {
    if (text.find_first_of(",\"\r\n") == std::string::npos) return text;

    std::string result = "\"";
    for (char c : text) {
        if (c == '"') result += '"';
        result += c;
    }
    return result + '"';
}

std::string finalJson(const Final& result) {
    char buffer[1024];
    std::snprintf(buffer, sizeof buffer,
            "\"ops\":%llu,\"checksum\":%llu,\"checksum_ok\":%d,\"mismatches\":%llu,\"first_mismatch\":%llu,"
            "\"peak_footprint\":%llu,\"peak_footprint_mb\":%.1f,\"new_calls\":%llu,\"new_bytes\":%llu,"
            "\"delete_calls\":%llu,\"live_bytes\":%llu,\"user_s\":%.3f,\"system_s\":%.3f,"
            "\"cycles\":%llu,\"pcycles\":%llu,\"instructions\":%llu}",
            static_cast<unsigned long long>(result.ops), static_cast<unsigned long long>(result.checksum),
            result.checksumOK ? 1 : 0, static_cast<unsigned long long>(result.mismatches),
            static_cast<unsigned long long>(result.firstMismatch),
            static_cast<unsigned long long>(result.peakFootprint), static_cast<double>(result.peakFootprint) / 1048576.0,
            static_cast<unsigned long long>(result.counts.newCalls), static_cast<unsigned long long>(result.counts.newBytes),
            static_cast<unsigned long long>(result.counts.deleteCalls), static_cast<unsigned long long>(result.counts.liveBytes),
            result.userSeconds, result.systemSeconds, static_cast<unsigned long long>(result.cycles),
            static_cast<unsigned long long>(result.pcycles), static_cast<unsigned long long>(result.instructions));

    return "{\"status\":\"" + std::string(statusName(result.code)) + "\",\"code\":" + std::to_string(result.code)
            + ",\"reason\":\"" + jsonEscape(result.reason) + "\",\"lib\":\"" + jsonEscape(result.lib)
            + "\",\"mode\":\"" + jsonEscape(result.mode) + "\"," + buffer;
}

// --------------------------
// Writer
// --------------------------

Writer::Writer(const std::string& dir, const std::string& runID, const std::string& lib,
        const std::string& input, std::uint32_t tickHz)
    : dir_ {dir}, runID_ {runID}, lib_ {lib}, input_ {input}, tickHz_ {tickHz}
{}

Writer::~Writer() {
    for (std::FILE* file : {samples_, blocks_, memory_, labels_})
        if (file) std::fclose(file);
}

std::string Writer::path(const std::string& folder, const std::string& suffix) const {
    return (std::filesystem::path(dir_) / folder / (runID_ + suffix)).string();
}

std::FILE* Writer::create(const std::string& folder, const std::string& suffix) {
    std::string file = path(folder, suffix);
    std::filesystem::create_directories(std::filesystem::path(file).parent_path());

    std::FILE* result = std::fopen(file.c_str(), "wb");
    if (!result)
        throw std::runtime_error("cannot create " + file);
    return result;
}

void Writer::write(std::FILE* file, const void* data, std::size_t bytes) const {
    if (bytes == 0) return;
    if (std::fwrite(data, 1, bytes, file) != bytes)
        throw std::runtime_error("write to the session folder failed");
}

void Writer::writeText(const std::string& folder, const std::string& suffix, const std::string& text) {
    std::FILE* file = create(folder, suffix);
    try {
        write(file, text.data(), text.size());
    } catch (...) {
        std::fclose(file);
        throw;
    }
    std::fclose(file);
}

void Writer::sample(const bench_sample& sample) {
    if (!samples_) {
        std::string file = (std::filesystem::path(dir_) / "samples.csv").string();
        std::filesystem::create_directories(dir_);

        bool isNew = !std::filesystem::exists(file) || std::filesystem::file_size(file) == 0;
        samples_ = std::fopen(file.c_str(), "ab");
        if (!samples_)
            throw std::runtime_error("cannot open " + file);
        if (isNew) std::fprintf(samples_, "%s\n", SAMPLES_HEADER);
    }

    double ns = static_cast<double>(sample.ticks) * 1e9 / tickHz_;
    double nsPerOp = sample.ops ? ns / static_cast<double>(sample.ops) : 0.0;

    std::fprintf(samples_, "%s,%s,%s,%s,%u,%llu,%llu,%llu,%llu,%.0f,%.4f,%llu,%llu,%llu,%llu,%u,%u,%llu,%llu\n",
            csvField(runID_).c_str(), csvField(lib_).c_str(), csvField(input_).c_str(),
            csvField(sample.variant ? sample.variant : "").c_str(), sample.phase,
            static_cast<unsigned long long>(sample.index), static_cast<unsigned long long>(sample.first_op),
            static_cast<unsigned long long>(sample.ops), static_cast<unsigned long long>(sample.ticks), ns, nsPerOp,
            static_cast<unsigned long long>(sample.cycles), static_cast<unsigned long long>(sample.pcycles),
            static_cast<unsigned long long>(sample.instructions), static_cast<unsigned long long>(sample.cpu_ns),
            sample.cpu0, sample.cpu1, static_cast<unsigned long long>(sample.new_calls),
            static_cast<unsigned long long>(sample.new_bytes));
    std::fflush(samples_);
}

void Writer::blocks(const std::uint32_t* ticks, std::size_t count) {
    if (!blocks_) {
        blocks_ = create("blocks", ".u32");

        const std::uint32_t perBlock = 1'000;
        write(blocks_, "OBBLK001", 8);
        write(blocks_, &perBlock, sizeof perBlock);
        write(blocks_, &tickHz_, sizeof tickHz_);
    }
    write(blocks_, ticks, count * sizeof(std::uint32_t));
    std::fflush(blocks_);
}

void Writer::memoryRow(std::uint64_t op, std::uint64_t ticks, std::uint64_t footprint, std::uint64_t resting,
        const AllocCounts& counts) {
    if (!memory_) {
        memory_ = create("memory", ".csv");
        std::fprintf(memory_, "%s\n", MEMORY_HEADER);
    }

    std::fprintf(memory_, "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n", static_cast<unsigned long long>(op),
            static_cast<unsigned long long>(ticks), static_cast<unsigned long long>(footprint),
            static_cast<unsigned long long>(counts.newCalls), static_cast<unsigned long long>(counts.newBytes),
            static_cast<unsigned long long>(counts.deleteCalls), static_cast<unsigned long long>(counts.liveBytes),
            static_cast<unsigned long long>(resting));
    std::fflush(memory_);
}

void Writer::labels(const std::uint8_t* bits, std::size_t count) {
    if (!labels_) labels_ = create("labels", ".u8");
    write(labels_, bits, count);
    std::fflush(labels_);
}

void Writer::latency(const latency::Analysis& analysis, const LatencyMeta& meta,
        const std::uint32_t* r0, const std::uint32_t* r1, bool raw) {
    std::string hist = "kind,repeat,lo,hi,count\n";
    std::string pct = "kind,repeat,n,p50,p90,p99,p999,p9999,max\n";

    for (std::size_t kind {0}; kind < BENCH_KINDS; ++kind) {
        for (std::size_t repeat {0}; repeat < analysis.repeats; ++repeat) {
            for (std::size_t bucket {0}; bucket < latency::BUCKETS; ++bucket) {
                std::uint64_t count = analysis.hist[kind][repeat][bucket];
                if (count == 0) continue;

                hist += std::to_string(kind) + "," + std::to_string(repeat) + ","
                        + std::to_string(latency::bucketLow(bucket)) + ","
                        + std::to_string(latency::bucketHigh(bucket)) + "," + std::to_string(count) + "\n";
            }

            const latency::Percentiles& p = analysis.pct[kind][repeat];
            if (p.n == 0) continue;
            pct += std::to_string(kind) + "," + std::to_string(repeat) + "," + std::to_string(p.n) + ","
                    + std::to_string(p.p50) + "," + std::to_string(p.p90) + "," + std::to_string(p.p99) + ","
                    + std::to_string(p.p999) + "," + std::to_string(p.p9999) + "," + std::to_string(p.max) + "\n";
        }
    }

    std::string slow = "index,kind,r0,r1,recurs,alloc\n";
    for (const latency::SlowOp& op : analysis.slow) {
        slow += std::to_string(op.index) + "," + std::to_string(op.kind) + "," + std::to_string(op.r0) + ","
                + std::to_string(op.r1) + "," + (op.recurs ? "1" : "0") + "," + (op.alloc ? "1" : "0") + "\n";
    }

    std::string json = std::string("{\"unit\":\"") + (meta.unitCycles ? "cycles" : "ticks")
            + "\",\"overhead\":" + std::to_string(meta.overhead) + ",\"stride\":" + std::to_string(meta.stride)
            + ",\"repeats\":" + std::to_string(meta.repeats) + ",\"ops\":" + std::to_string(meta.ops)
            + ",\"truncated\":" + (meta.truncated ? "true" : "false") + "}\n";

    writeText("latency", ".hist.csv", hist);
    writeText("latency", ".pct.csv", pct);
    writeText("latency", ".slow.csv", slow);
    writeText("latency", ".meta.json", json);

    if (!raw) return;

    std::FILE* file = create("latency", ".raw.u32");
    try {
        write(file, r0, meta.ops * sizeof(std::uint32_t));
        if (r1) write(file, r1, meta.ops * sizeof(std::uint32_t));
    } catch (...) {
        std::fclose(file);
        throw;
    }
    std::fclose(file);
}

}
