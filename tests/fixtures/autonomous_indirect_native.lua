local environment = getfenv()
local prefix = "pr"
local suffix = "int"
local resolved = environment[prefix .. suffix]

resolved("indirect-native-root", 42)
