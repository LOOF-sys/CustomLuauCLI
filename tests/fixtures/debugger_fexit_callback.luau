--!nolint
-- A handler that tears the whole run down with context.fexit(). Unlike
-- context.exit(), which only unwinds the stopped thread, fexit() must stop the
-- entire program: nothing after the triggering write may run.
xdebug.connect("watch", function(context, reason)
    print("  handler: calling context.fexit()")
    context.fexit("fexit() tore the whole run down")
end, "trip", "write")
print("FEXIT-SETUP-DONE")
