// The match rules of the story event types (include/alamo/lua/story_events.hpp, which gives each type's parameters). Behaviour:
// legacy docs/re/STORY.md §5 and the documents named there; port choices are marked [port], the documents' own uncertainty
// marks [M]/[L] kept. Lua's Set_Event_Parameter stores objects and types as their type name, so those parameters read like XML
// text.
#include "alamo/lua/story_events.hpp"

#include "alamo/lua/story_model.hpp"
#include "story_text.hpp"

namespace alamo::lua {

namespace {

// The list parameter `text` names `name` (case ignored).
bool lists(std::string_view text, std::string_view name) {
    return any_entry(text, [name](std::string_view entry) { return ascii_iequals(entry, name); });
}
bool list_empty(std::string_view text) {
    return !any_entry(text, [](std::string_view) { return true; });
}
bool empty_or_lists(std::string_view text, std::string_view name) { return list_empty(text) || lists(text, name); }

bool is_first_param(const StoryMatch& m, std::string_view value) {
    for (size_t i = 0; i < m.params.size(); ++i)
        if (!m.params[i].empty() && (i > 0 || !same_value(m.param(0), value))) return false;
    return true;
}

}  // namespace

std::string_view StoryMatch::param(size_t i) const { return text_at(params, i); }

bool name_listed(const StoryMatch& m, const StoryName& e) { return empty_or_lists(m.param(0), e.name); }

bool name_is_first_param(const StoryMatch& m, const StoryName& e) { return is_first_param(m, e.name); }

bool winner_matches(const StoryMatch& m, const StoryName& e) { return !m.param(0).empty() && ascii_iequals(m.param(0), e.name); }

bool planet_is_first_param(const StoryMatch& m, const StoryPlanet& e) { return is_first_param(m, e.planet); }

}  // namespace alamo::lua
