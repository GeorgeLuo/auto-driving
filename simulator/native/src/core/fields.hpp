#pragma once
#include "core/json.hpp"
#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace sim {
enum class FieldType { number, whole, text, flag, choice, color, object, list };
struct FieldGroup;

// One field of a JSON document with its limits. Numbers have a unit.
struct Field {
    const char* name;
    FieldType type;
    const char* about;
    double low = 0, high = 0;          // of a number, the length of a text or the size of a list
    const char* unit = "";
    const char* usual = nullptr;       // JSON of an optional field that is left out, "" if it has none. Null if required
    const char* choices = "";          // separated by a space
    const FieldGroup* inner = nullptr; // what an object or each item of a list contains
    bool required() const { return !usual; }
};
struct FieldGroup {
    const Field* fields;
    std::size_t size;
    const Field* begin() const { return fields; }
    const Field* end() const { return fields+size; }
};
template<std::size_t N> constexpr FieldGroup field_group(const Field (&fields)[N]) { return {fields,N}; }

// What is wrong in a document. The message is complete without the path, such
// as "map.obstacles[1].width (shelf) must be a number from 0.001 to 2000 U, not 0".
struct FieldProblem { std::string path, message; };
using FieldProblems = std::vector<FieldProblem>;

// Reports the first problem and the number of others.
struct DocumentError : std::invalid_argument {
    explicit DocumentError(FieldProblems found);
    FieldProblems problems;
};

// Check every field against its group and go on after a mistake. Unknown and
// missing fields count. Nothing is changed or filled in.
void check_fields(const Json& object, const FieldGroup& group, const std::string& path, FieldProblems& problems);
void raise(FieldProblems problems); // throws unless there are none

// Three whole numbers from 0 to 255.
bool is_color(const Json& value);

// A path for messages. Items of a list add their own ID, as in "map.obstacles[1].width (shelf)".
std::string field_path(const std::string& path, const std::string& name);

// Short text for a number, without spurious digits, and for the limits of a
// field, such as "from 0.001 to 10 U". Both limits are accepted as shown.
std::string field_number(double value);
std::string field_range(const Field& field);
}
