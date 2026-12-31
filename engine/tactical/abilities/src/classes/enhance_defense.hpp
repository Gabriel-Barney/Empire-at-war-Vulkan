#pragma once
namespace alamo::tactical::abilities {

struct EnhanceDefenseFields {
    float enhancement = 0.0f;  // Enhancement_Percentage; a negative one reads as 0 (validate 0x6fb080)
    bool all_allies = false;   // Apply_To_All_Allies
};

}  // namespace alamo::tactical::abilities
