// One ability element of the type data: a child of a type's <Abilities> list, or a <Unit_Ability>. Every reader of ability
// XML takes its fields from here and converts them into its own record.
//
// Retail (legacy docs/re/MCX1_RE_ANSWERS.md Q1) reads every direct child: the last occurrence of a scalar wins, a list
// appends every occurrence, an empty value changes nothing and TBD is a value like any other. Some readers of the port
// answer differently for elements shipped data seldom writes. Each names its rule (AbilityValues), and
// engine/apps/game/tests/test_ability_readers.cpp holds their answers side by side.
#pragma once
#include <cstdint>
#include <string_view>
#include <vector>

#include "alamo/data/xml.hpp"
#include "alamo/objects/activation_style.hpp"
#include "alamo/objects/object_types.hpp"

namespace alamo::objects {

// Which occurrences of a tag are values.
enum class AbilityValues : uint8_t {
    Retail,    // text in an element without child elements
    NotEmpty,  // any text, child elements or not
    Every,     // every occurrence: a later empty one clears the field
};

class AbilityElement {
public:
    struct Field {
        std::string_view tag, text;  // text trimmed
        uint32_t line = 0;
        bool has_children = false;
    };

    AbilityElement(const data::XmlNode& element, AbilityValues values = AbilityValues::Retail);
    AbilityElement(const ObjectTypeDatabase& db, FieldIndex element, AbilityValues values = AbilityValues::Retail);

    std::string_view tag() const { return tag_; }
    uint32_t line() const { return line_; }
    // The Name attribute as written ("" if none). `names` holds more than one only when the element repeats the attribute:
    // name() is the first, last_name() the last.
    const std::vector<std::string_view>& names() const { return names_; }
    std::string_view name() const { return names_.empty() ? std::string_view() : names_.front(); }
    std::string_view last_name() const { return names_.empty() ? std::string_view() : names_.back(); }

    std::vector<Field> values() const;  // every value under the rule, document order
    // The text of the last value of `tag`, "" if none; of its first occurrence, value or not.
    std::string_view text(std::string_view tag) const;
    std::string_view first_text(std::string_view tag) const;
    std::vector<std::string_view> texts(std::string_view tag) const;  // every value of a list tag
    std::vector<Field> all(std::string_view tag) const;               // every occurrence, whatever the rule
    // The last value converted as retail converts it (xml_values.hpp), `fallback` if there is none.
    float float_or(std::string_view tag, float fallback) const;
    int32_t int_or(std::string_view tag, int32_t fallback) const;
    bool bool_or(std::string_view tag, bool fallback) const;

private:
    const Field* last(std::string_view tag) const;

    std::string_view tag_;
    uint32_t line_ = 0;
    AbilityValues values_;
    std::vector<std::string_view> names_;
    std::vector<Field> fields_;
};

// Single lookups that collect nothing, for readers that ask per unit or per event: AbilityElement(db, element, values)
// .text(tag), and the first Name attribute, trimmed.
std::string_view ability_text(const ObjectTypeDatabase& db, FieldIndex element, std::string_view tag, AbilityValues values);
std::string_view ability_name(const ObjectTypeDatabase& db, FieldIndex element);

}  // namespace alamo::objects
