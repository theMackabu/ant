rockspec_format = "3.0"
package = "ant-embed"
version = "scm-1"

source = {
  url = "git+https://github.com/theMackabu/ant.git",
  dir = "ant/packages/embedding/lua",
}

description = {
  summary = "Embed the Ant JavaScript runtime in LuaJIT",
  detailed = [[
    LuaJIT FFI bindings for the Ant embedding ABI (ant/embed.h). The module
    loads the prebuilt libant shared library named by ANT_EMBED_DIR at runtime.
  ]],
  homepage = "https://github.com/theMackabu/ant",
  license = "MIT",
}

dependencies = {
  "lua == 5.1",
}

build = {
  type = "builtin",
  modules = {
    ant = "ant.lua",
  },
  copy_directories = { "examples", "tests" },
}

test = {
  type = "command",
  command = "luajit tests/test_embed.lua",
}
