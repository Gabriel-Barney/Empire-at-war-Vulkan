-- Mod override of the base library (a loose mod script beats the base one).
Fixture_Lib_Version = 2

-- The run coverage family's planted functions: the canned coverage document runs the first, never the second.
function Fixture_Lib_Reached()
    return Fixture_Lib_Version
end

function Fixture_Lib_Never_Called()
    return Fixture_Lib_Version + 1
end
