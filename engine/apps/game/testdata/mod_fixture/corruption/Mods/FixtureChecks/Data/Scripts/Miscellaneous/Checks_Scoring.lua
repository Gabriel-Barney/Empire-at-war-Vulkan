-- Sets a GlobalValue only when the session calls Base_Definitions (as a game scoring script does at startup): its main
-- chunk sets nothing.
function Base_Definitions()
    GlobalValue.Set("CHECKS_MOD_ID", "Checks")
end

-- mcx0: a call to a binding with an effect gap (binding ledger "partial": the port guessed part of it); never run.
-- mcx8 t12 / #1403: StringCompare and EvaluateTypeList match retail now; GameObjectWrapper.Get_AI_Power_Vs_Unit is a
-- binding still partial (its power-versus weight).
function Checks_Compare(a, b)
    return a.Get_AI_Power_Vs_Unit(b)
end

-- The audit's call shapes (docs/MODS.md "Audit"): Add_Objective takes 2 arguments; _MessagePopup returns nothing in the
-- port, retail's count is not known. The remaining calls agree on result counts. Never run.
function Checks_Shapes()
    Add_Objective("TEXT_CHECKS_OBJECTIVE", false, 3)
    local unit = Find_First_Object("CHECKS_UNIT")
    if unit.Event_Object_In_Range(Checks_Compare, 100) then
        return unit.Stop()
    end
    if _MessagePopup("CHECKS_POPUP") then
        return nil
    end
    if Script.Debug_Should_Issue_Event_Alert() then
        return RetreatForce.Withdraw_Units()
    end
    return Game_Message("TEXT_CHECKS_MESSAGE").Text
end
