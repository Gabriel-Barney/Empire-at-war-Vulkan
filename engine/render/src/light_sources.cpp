// alamo_render - LightSources.xml <LightSource> (docs/re/LENS_FLARES_AND_LIGHT_SOURCES.md 2). See light_sources.hpp.
#include "alamo/render/light_sources.hpp"

#include <algorithm>
#include <utility>

#include "alamo/core/ascii.hpp"
#include "alamo/data/values.hpp"
#include "alamo/data/xml.hpp"

namespace alamo::render {

namespace {

LightSourceDef parse_light_source(const data::XmlNode& e) {
    LightSourceDef l;
    l.name = std::string(e.attribute("Name"));
    for (data::XmlNode c = e.first_child(); c; c = c.next_sibling()) {
        const std::string_view n = c.name(), t = c.text();
        auto f = [&](float& out) {
            if (const auto v = data::parse_float(t)) out = *v;
        };
        if (ascii_iequals(n, "Intensity")) f(l.intensity);
        else if (ascii_iequals(n, "Diffuse")) {
            if (const auto v = data::parse_vec3(t)) l.diffuse = {v->x, v->y, v->z};
        } else if (ascii_iequals(n, "Radius")) f(l.radius);
        else if (ascii_iequals(n, "Falloff_Start")) f(l.falloff_start);
        else if (ascii_iequals(n, "Auto_Destruct_Time")) f(l.auto_destruct_time);
        else if (ascii_iequals(n, "Auto_Destruct_Fade_Time")) f(l.auto_destruct_fade_time);
        else if (ascii_iequals(n, "Blob_Radius")) f(l.blob_radius);
    }
    return l;
}

}  // namespace

float light_source_falloff(const LightSourceDef& l, float distance) {
    if (distance <= l.falloff_start) return 1.0f;
    if (distance >= l.radius || !(l.radius > l.falloff_start)) return 0.0f;
    return (l.radius - distance) / (l.radius - l.falloff_start);
}

float light_source_fade(const LightSourceDef& l, float age) {
    if (!(l.auto_destruct_time > 0.0f)) return 1.0f;
    const float left = l.auto_destruct_time - age;
    if (left <= 0.0f) return 0.0f;
    if (!(l.auto_destruct_fade_time > 0.0f) || left >= l.auto_destruct_fade_time) return 1.0f;
    return left / l.auto_destruct_fade_time;
}

bool LightSourceLibrary::load(std::span<const uint8_t> xml) {
    const data::XmlDocument doc = data::XmlDocument::parse(xml, "LightSources.xml");
    if (!doc.ok()) return false;
    for (data::XmlNode e = doc.root().first_child(); e; e = e.next_sibling()) {
        if (!ascii_iequals(e.name(), "LightSource")) continue;
        LightSourceDef l = parse_light_source(e);
        if (l.name.empty()) continue;
        bool replaced = false;
        for (LightSourceDef& x : lights_)
            if (ascii_iequals(x.name, l.name)) {
                x = l;
                replaced = true;
            }
        if (!replaced) lights_.push_back(std::move(l));
    }
    return true;
}

const LightSourceDef* LightSourceLibrary::find(std::string_view name) const {
    for (const LightSourceDef& l : lights_)
        if (ascii_iequals(l.name, name)) return &l;
    return nullptr;
}

}  // namespace alamo::render
