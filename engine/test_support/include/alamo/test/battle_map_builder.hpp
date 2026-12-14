#pragma once

#include "alamo/core/hash.hpp"
#include "alamo/terrain/ted.hpp"

namespace alamo::test {

class BattleMapBuilder {
public:
    explicit BattleMapBuilder(terrain::MapData& map) : map_(map) {}

    // A .ted owner is a faction index. Player resolution is part of the test.
    void place(const char* type, float x, float y, uint32_t faction) {
        terrain::ObjectPlacement p;
        p.type_crc = name_crc(type);
        p.owner = faction;
        p.position[0] = x;
        p.position[1] = y;
        map_.objects.push_back(p);
    }

private:
    terrain::MapData& map_;
};

}  // namespace alamo::test
