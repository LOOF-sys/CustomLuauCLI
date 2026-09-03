--!nolint
-- The --debugger setup script. A stop handler edits the guest's environment
-- through context.env and resumes.
--
-- *** context.env HAS TO BE THE FULL-ACCESS PROXY, NOT THE RAW TABLE. *** This
-- host keeps the globals table EMPTY and puts the names in the genv/renv tables
-- behind __index. Handing back stopped->env directly therefore looked correct
-- and could not write: rawget(env, "print") is nil, so assigning nil set it on
-- a table that never held print, and the read still resolved through the
-- metatable to the owner.
--
-- Retiring Luau's import cache is needed too, and is NOT sufficient on its own:
-- it makes a removal VISIBLE, and there was no removal to see until the write
-- reached the owning table.
local fired = false

xdebug.connect("watch", function(context, reason)
    if not fired then
        fired = true
        local env = context.env
        assert(type(env) == "table", "context.env is not a table")
        -- reads resolve through the whole chain
        assert(type(env.print) == "function", "context.env cannot see print")
        assert(type(env.string) == "table", "context.env cannot see string")
        -- a write REMOVES the name from whichever table owns it...
        env["print"] = nil
        -- ...and a new name defined here reaches the guest
        env["injectedByHandler"] = "yes"
        warn("HANDLER-DONE")
    end
    context.resume()
end, "trigger", "access")
