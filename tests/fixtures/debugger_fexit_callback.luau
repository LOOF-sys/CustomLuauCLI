if context.event == "init" then
    xdebug.addbreak("global", { name = "trip", access = "write" })
    resume()
    return
end
print("  callback: calling fexit() from a coroutine")
fexit("fexit() tore the whole run down")
