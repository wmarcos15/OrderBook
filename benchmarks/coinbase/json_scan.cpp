#include "json_scan.hpp"

namespace convert {

namespace {

bool isSpace(char c) {return c == ' ' || c == '\t' || c == '\r' || c == '\n';}

void skipSpace(std::string_view text, std::size_t& at) {
    while (at < text.size() && isSpace(text[at])) ++at;
}

// at is on the opening quote; leaves it after the closing one
bool scanString(std::string_view text, std::size_t& at, JsonValue& value) {
    std::size_t start = ++at;
    bool escaped {false};

    while (at < text.size()) {
        char c = text[at];
        if (c == '"') {
            value = {JsonKind::string, text.substr(start, at - start), escaped};
            ++at;
            return true;
        }
        if (c == '\\') {
            escaped = true;
            ++at;
        }
        ++at;
    }
    return false;
}

bool isNumberChar(char c) {
    return (c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E';
}

bool scanNumber(std::string_view text, std::size_t& at, JsonValue& value) {
    std::size_t start = at;
    while (at < text.size() && isNumberChar(text[at])) ++at;

    bool hasDigit {false};
    for (char c : text.substr(start, at - start))
        if (c >= '0' && c <= '9') hasDigit = true;
    if (!hasDigit) return false;

    value = {JsonKind::number, text.substr(start, at - start), false};
    return true;
}

bool scanLiteral(std::string_view text, std::size_t& at, JsonValue& value) {
    for (std::string_view word : {"true", "false", "null"}) {
        if (text.substr(at, word.size()) == word) {
            value = {JsonKind::literal, word, false};
            at += word.size();
            return true;
        }
    }
    return false;
}

// at is on an opening bracket; leaves it after the matching one
bool scanNested(std::string_view text, std::size_t& at, JsonValue& value) {
    std::size_t start = at;
    int depth {0};

    while (at < text.size()) {
        char c = text[at];
        if (c == '"') {
            JsonValue skipped;
            if (!scanString(text, at, skipped)) return false;
            continue;
        }
        if (c == '{' || c == '[') ++depth;
        if (c == '}' || c == ']') --depth;
        ++at;

        if (depth == 0) {
            value = {text[start] == '{' ? JsonKind::object : JsonKind::array, text.substr(start, at - start), false};
            return true;
        }
    }
    return false;
}

bool scanValue(std::string_view text, std::size_t& at, JsonValue& value) {
    skipSpace(text, at);
    if (at >= text.size()) return false;

    char c = text[at];
    if (c == '"') return scanString(text, at, value);
    if (c == '{' || c == '[') return scanNested(text, at, value);
    if (c == 't' || c == 'f' || c == 'n') return scanLiteral(text, at, value);
    return scanNumber(text, at, value);
}

}

bool JsonObject::next(std::string_view& key, JsonValue& value) {
    if (failed_ || ended_) return false;

    if (!started_) {
        started_ = true;
        skipSpace(text_, at_);
        if (at_ >= text_.size() || text_[at_] != '{') return fail();
        ++at_;
        skipSpace(text_, at_);
        if (at_ < text_.size() && text_[at_] == '}') return finish();
    } else {
        skipSpace(text_, at_);
        if (at_ >= text_.size()) return fail();
        if (text_[at_] == '}') return finish();
        if (text_[at_] != ',') return fail();
        ++at_;
    }

    skipSpace(text_, at_);
    JsonValue name;
    if (at_ >= text_.size() || text_[at_] != '"' || !scanString(text_, at_, name)) return fail();
    key = name.text;

    skipSpace(text_, at_);
    if (at_ >= text_.size() || text_[at_] != ':') return fail();
    ++at_;

    if (!scanValue(text_, at_, value)) return fail();
    return true;
}

bool JsonArray::next(JsonValue& value) {
    if (failed_ || ended_) return false;

    if (!started_) {
        started_ = true;
        skipSpace(text_, at_);
        if (at_ >= text_.size() || text_[at_] != '[') return fail();
        ++at_;
        skipSpace(text_, at_);
        if (at_ < text_.size() && text_[at_] == ']') return finish();
    } else {
        skipSpace(text_, at_);
        if (at_ >= text_.size()) return fail();
        if (text_[at_] == ']') return finish();
        if (text_[at_] != ',') return fail();
        ++at_;
    }

    if (!scanValue(text_, at_, value)) return fail();
    return true;
}

}
