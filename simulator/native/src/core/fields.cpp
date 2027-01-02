#include "core/fields.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace sim {
namespace {
constexpr std::size_t most_problems = 100; // a broken generator can make thousands

std::string summary(const FieldProblems& problems) {
    if (problems.empty()) return "Invalid document";
    const auto others = problems.size()-1;
    return problems[0].message+(others ? " (and "+std::to_string(others)+(others == 1 ? " more problem)" : " more problems)") : "");
}

std::string shown(const Json& value) {
    auto text = value.dump(-1,' ',false,Json::error_handler_t::replace);
    if (text.size() <= 48) return text;
    std::size_t end = 45;
    while ((static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
    return text.substr(0,end)+"...";
}

std::string names(const FieldGroup& group) {
    std::string text;
    for (const auto& field : group) text += (text.empty() ? "" : &field+1 == group.end() ? " or " : ", ")+std::string(field.name);
    return text;
}

std::string choices(const Field& field) {
    std::string text = field.choices;
    for (std::size_t at=0;(at = text.find(' ',at)) != text.npos;at+=2) text.replace(at,1,", ");
    return text;
}

// A limit that is not a round number must still be accepted as shown.
std::string limit(double value, bool low) {
    auto text = field_number(value);
    const double shown = std::strtod(text.c_str(),nullptr);
    if (low ? shown >= value : shown <= value) return text;
    const double step = std::pow(10,std::floor(std::log10(std::abs(value)))-5);
    return field_number(shown+(low ? step : -step));
}

// What the field accepts, or nothing if the value is fine.
std::string expectation(const Json& value, const Field& field) {
    const auto inside = [&] {
        const auto number = value.get<double>();
        return std::isfinite(number) && number >= field.low && number <= field.high;
    };
    switch (field.type) {
    case FieldType::number: return value.is_number() && inside() ? "" : "a number "+field_range(field);
    case FieldType::whole: return value.is_number_unsigned() && inside() ? "" : "a whole number "+field_range(field);
    case FieldType::text:
        return value.is_string() && value.get_ref<const std::string&>().size() >= std::size_t(field.low) ? "" : field.low ? "a nonempty text" : "a text";
    case FieldType::flag: return value.is_boolean() ? "" : "true or false";
    case FieldType::color: return is_color(value) ? "" : "an RGB color such as [200, 190, 170], with three whole numbers from 0 to 255";
    case FieldType::object: return value.is_object() ? "" : "an object";
    case FieldType::choice: {
        const auto known = " "+std::string(field.choices)+" ";
        const bool listed = value.is_string() && !value.get_ref<const std::string&>().empty() &&
                            value.get_ref<const std::string&>().find(' ') == std::string::npos &&
                            known.find(" "+value.get<std::string>()+" ") != std::string::npos;
        return listed ? "" : "one of "+choices(field);
    }
    case FieldType::list:
        if (value.is_array() && value.size() >= std::size_t(field.low) && value.size() <= std::size_t(field.high)) return "";
        return "a list of "+(field.low ? field_number(field.low)+" to " : "at most ")+field_number(field.high)+" entries";
    }
    return "";
}

void check(const Json& object, const FieldGroup& group, const std::string& path, const std::string& label, FieldProblems& problems) {
    const auto add = [&](const std::string& field, std::string message) {
        if (problems.size() < most_problems) problems.push_back({field,std::move(message)});
    };
    for (auto entry = object.begin();entry != object.end();++entry) {
        const auto& key = entry.key();
        if (std::none_of(group.begin(),group.end(),[&](const Field& field) { return key == field.name; }))
            add(field_path(path,key),"Unknown field: "+field_path(path,key)+label+". Expected "+names(group));
    }
    for (const auto& field : group) {
        const auto at = field_path(path,field.name);
        const auto found = object.find(field.name);
        if (found == object.end()) {
            if (field.required()) add(at,"Missing field: "+at+label);
            continue;
        }
        if (const auto wanted = expectation(*found,field); !wanted.empty()) {
            const bool sized = field.type == FieldType::list && found->is_array();
            add(at,at+label+" must be "+wanted+", not "+(sized ? std::to_string(found->size()) : shown(*found)));
        } else if (field.type == FieldType::object && field.inner) {
            check(*found,*field.inner,at,label,problems);
        } else if (field.type == FieldType::list && field.inner) {
            for (std::size_t i=0;i<found->size();++i) {
                const auto& item = (*found)[i];
                const auto place = at+"["+std::to_string(i)+"]";
                if (!item.is_object()) {
                    add(place,place+" must be an object, not "+shown(item));
                    continue;
                }
                // The position in a long list says little. Most items have an ID.
                const auto id = item.find("id");
                const bool named = id != item.end() && id->is_string() && !id->get_ref<const std::string&>().empty();
                auto name = named ? shown(*id) : std::string();
                if (named && name.back() == '"') name.pop_back();
                check(item,*field.inner,place,named ? " ("+name.substr(1)+")" : "",problems);
            }
        }
    }
}
}

DocumentError::DocumentError(FieldProblems found) : std::invalid_argument(summary(found)), problems(std::move(found)) {}

void check_fields(const Json& object, const FieldGroup& group, const std::string& path, FieldProblems& problems) {
    if (!object.is_object())
        problems.push_back({path,(path.empty() ? "The document" : path)+" must be an object, not "+shown(object)});
    else check(object,group,path,"",problems);
}

void raise(FieldProblems problems) {
    if (!problems.empty()) throw DocumentError(std::move(problems));
}

bool is_color(const Json& value) {
    return value.is_array() && value.size() == 3 && std::all_of(value.begin(),value.end(),[](const Json& channel) {
        return channel.is_number_integer() && channel.get<double>() >= 0 && channel.get<double>() <= 255;
    });
}

std::string field_path(const std::string& path, const std::string& name) { return path.empty() ? name : path+"."+name; }

std::string field_number(double value) {
    char text[32];
    std::snprintf(text,sizeof text,value == std::floor(value) && std::abs(value) < 1e15 ? "%.0f" : "%.6g",value);
    return text;
}

std::string field_range(const Field& field) {
    return "from "+limit(field.low,true)+" to "+limit(field.high,false)+(*field.unit ? " "+std::string(field.unit) : "");
}
}
