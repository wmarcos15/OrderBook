#pragma once
#include <cstddef>
#include <string_view>

namespace convert {

enum class JsonKind {string, number, literal, array, object};

// One value as it sits in the text. A string is the text between the quotes, not unescaped; an
// array or an object is the whole text with its brackets.
struct JsonValue {
    JsonKind kind {JsonKind::literal};
    std::string_view text;
    bool escaped {false}; // a string with a backslash in it
};

// Walks the members of a JSON object one by one, without building anything. Only what the
// converter needs is checked: strings close, brackets match, a number or a literal is well formed.
class JsonObject {
    private:
        std::string_view text_;
        std::size_t at_ {0};
        bool failed_ {false};
        bool started_ {false};
        bool ended_ {false};

        bool fail() {failed_ = true; return false;}
        bool finish() {ended_ = true; return false;}

    public:
        explicit JsonObject(std::string_view text) : text_ {text} {}

        // The next member; false at the closing brace, or when the text is not valid (see failed)
        bool next(std::string_view& key, JsonValue& value);

        // True when the walk stopped on bad text rather than on the end of the object
        bool failed() const {return failed_;}
};

// The same for the elements of an array
class JsonArray {
    private:
        std::string_view text_;
        std::size_t at_ {0};
        bool failed_ {false};
        bool started_ {false};
        bool ended_ {false};

        bool fail() {failed_ = true; return false;}
        bool finish() {ended_ = true; return false;}

    public:
        explicit JsonArray(std::string_view text) : text_ {text} {}

        bool next(JsonValue& value);
        bool failed() const {return failed_;}
};

}
