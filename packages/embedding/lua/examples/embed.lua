local here = (arg and arg[0] or ""):match("^(.*)/[^/]*$") or "."
package.path = here .. "/../?.lua;" .. package.path

local ant = require("ant")

local function header(number, title)
  print("\n════════════════════════════════════════════════════════════")
  print("  Example " .. number .. ": " .. title)
  print("────────────────────────────────────────────────────────────\n")
end

local function expect(condition, message)
  if not condition then error("unexpected: " .. message, 2) end
end

local function basic_eval()
  header(1, "Basic Evaluation")
  local js = ant.new()

  local result = js:eval("1 + 2 * 3")
  expect(result:number() == 7, "1 + 2 * 3")
  print("  Result: " .. tostring(result))
  print("  Engine: " .. ant.version())
  js:close()
end

local function host_functions()
  header(2, "Lua Functions")
  local js = ant.new()
  local global = js:global()

  global:set("add", js:func("add", 2, function(_, a, b)
    if not (a and b and a:is_number() and b:is_number()) then
      error(ant.type_error("add() expects two numbers"))
    end
    return a:number() + b:number()
  end))

  global:set("greet", js:func("greet", 1, function(_, name)
    local text = name and name:string()
    if not text then error(ant.type_error("greet() expects a string")) end
    return "Hello, " .. text .. "!"
  end))

  local calls = 0
  global:set("createPoint", js:func("createPoint", 2, function(_, x, y)
    calls = calls + 1
    return { x = x, y = y }
  end))

  local sum = js:eval("add(10, 32)")
  local greeting = js:eval("greet('World')")
  local distance = js:eval("let p = createPoint(3, 4); p.x * p.x + p.y * p.y")
  local rejected = js:eval("try { add('a', 1) } catch (e) { e.constructor.name + ': ' + e.message }")

  expect(sum:number() == 42, "add")
  expect(greeting:string() == "Hello, World!", "greet")
  expect(distance:number() == 25, "createPoint")
  expect(rejected:string() == "TypeError: add() expects two numbers", "add type error")
  expect(calls == 1, "createPoint call count")

  print("  add(10, 32) = " .. tostring(sum))
  print("  greet('World') = " .. tostring(greeting))
  print("  distance² = " .. tostring(distance))
  print("  add('a', 1) -> " .. tostring(rejected))
  print("  createPoint was called " .. calls .. " time(s)")
  js:close()
end

local function objects_and_arrays()
  header(3, "Objects and Arrays")
  local js = ant.new()
  local global = js:global()

  local config = js:object()
  config:set("debug", true)
  config:set("version", 1)
  config:set("name", "MyApp")
  global:set("config", config)

  local numbers = js:array()
  numbers:push(10, 20, 30)
  global:set("numbers", numbers)
  global:set("settings", { theme = "dark", sizes = { 1, 2, 3 } })

  local summary = js:eval("config.name + ' v' + config.version + ' - sum: ' + numbers.reduce((a, b) => a + b, 0)")
  expect(summary:string() == "MyApp v1 - sum: 60", "summary")
  expect(numbers:get(1):number() == 20, "numbers[1]")

  local settings = js:eval("({ theme: settings.theme, largest: Math.max(...settings.sizes) })"):to_lua()
  expect(settings.theme == "dark" and settings.largest == 3, "settings round trip")

  print("  Result: " .. tostring(summary))
  print("  config keys: " .. table.concat(config:keys(), ", "))
  print("  numbers[1]: " .. tostring(numbers:get(1)))
  print("  settings: theme=" .. settings.theme .. ", largest=" .. settings.largest)
  js:close()
end

local function error_handling()
  header(4, "Error Handling")
  local js = ant.new()

  for _, source in ipairs({ "let x = {", "undefinedVariable + 1", "throw { code: 42 }", "null.property" }) do
    local ok, problem = pcall(js.eval, js, source)
    expect(not ok, source .. " succeeded")
    print(string.format("  %-24s -> %s", source, tostring(problem)))
  end

  local ok, problem = pcall(js.eval, js, "throw new RangeError('too far')")
  expect(not ok and problem.value:is_error(), "thrown value")
  local thrown = problem.value
  expect(thrown:get("name"):string() == "RangeError", "thrown name")
  print("  thrown name: " .. tostring(thrown:get("name")) .. ", message: " .. tostring(thrown:get("message")))
  js:close()
end

local function call_js_from_lua()
  header(5, "Calling JS from Lua")
  local js = ant.new()

  local module = js:eval_module("embed/call.mjs", [[
    export function multiply(a, b) { return a * b }
    export function formatName(first, last) { return last + ', ' + first }
    export class Counter { count = 0; increment() { return ++this.count } }
  ]])

  local product = module:get("multiply")(6, 7)
  expect(product:number() == 42, "multiply")
  print("  multiply(6, 7) = " .. tostring(product))

  local name = module:call_method("formatName", "John", "Doe")
  expect(name:string() == "Doe, John", "formatName")
  print("  formatName('John', 'Doe') = " .. tostring(name))

  local counter = module:get("Counter"):construct()
  for _ = 1, 3 do counter:call_method("increment") end
  expect(counter:get("count"):number() == 3, "counter")
  print("  counter.count = " .. tostring(counter:get("count")))
  js:close()
end

local function rooted_values()
  header(6, "Values Survive Garbage Collection")
  local js = ant.new()

  local kept = {}
  for index = 0, 999 do
    kept[#kept + 1] = js:eval("({ index: " .. index .. ", label: 'item-' + " .. index .. " })")
  end

  js:eval("for (let i = 0; i < 200000; i++) ({ junk: [i, 'x' + i] })")
  js:collect_garbage()
  collectgarbage()

  local label = kept[1000]:get("label")
  expect(label:string() == "item-999", "last label")
  print("  kept " .. #kept .. " objects, last label: " .. tostring(label))
  js:close()
end

local function async_and_event_loop()
  header(7, "Async & Event Loop")
  local js = ant.new()

  local module = js:eval_module("embed/async.mjs", [[
    export const results = [];
    setTimeout(() => results.push('timer 1 (50ms)'), 50);
    setTimeout(() => results.push('timer 2 (10ms)'), 10);
    Promise.resolve('promise 1').then(v => results.push(v));
    queueMicrotask(() => results.push('microtask'));
    results.push('sync');
    export const later = () => new Promise(resolve => setTimeout(() => resolve('awaited'), 5));
  ]])

  local awaited = js:wait(module:call_method("later"))
  expect(awaited:string() == "awaited", "wait")
  print("  wait(): " .. tostring(awaited))

  js:run_loop()
  local results = module:get("results"):to_lua()
  expect(#results == 5 and results[1] == "sync", "event loop order")
  print("  Execution order:")
  for index, item in ipairs(results) do
    print("    " .. index .. ". " .. item)
  end

  local delivered
  local promise = js:promise()
  js:global():set("hostPromise", promise)
  js:global():set("deliver", function(_, value) delivered = value:string() end)
  js:eval("hostPromise.then(deliver)")
  promise:resolve("a value from Lua")
  js:run_microtasks()
  expect(delivered == "a value from Lua", "host promise")
  print("  host promise resolved with " .. delivered)
  js:close()
end

local function sandboxed_modules()
  header(8, "Sandboxed Modules")
  local js = ant.bare()

  local ok, denied = pcall(
    js.eval_module, js, "sandbox/untrusted.mjs",
    "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');"
  )
  expect(not ok, "a bare isolate imported node:fs")
  print("  No loader:   " .. tostring(denied) .. "\n")

  local keys = { ["./math"] = "app:math", ["node:fs"] = "app:fs", ["host:config"] = "app:config" }

  js:set_module_loader({
    resolve = function(specifier, referrer)
      print("  resolve: '" .. specifier .. "' from " .. referrer)
      return keys[specifier]
    end,
    load = function(key)
      print("  load:    " .. key)
      if key == "app:math" then return "export const square = x => x * x;" end
      if key == "app:fs" then
        return "export function readFileSync() { throw new Error('no filesystem in the sandbox') }"
      end
      if key == "app:config" then return { tenant = "acme", limit = 3 } end
      error(ant.error("Cannot load '" .. key .. "'"))
    end,
  })

  local module = js:eval_module("sandbox/main.mjs", [[
    import { square } from './math';
    import config from 'host:config';
    import { readFileSync } from 'node:fs';
    export const area = square(config.limit);
    export const tenant = config.tenant;
    export let fsError;
    try { readFileSync('/etc/passwd') } catch (e) { fsError = e.message }
  ]])

  expect(module:get("area"):number() == 9, "area")
  expect(module:get("tenant"):string() == "acme", "tenant")
  expect(module:get("fsError"):string() == "no filesystem in the sandbox", "fsError")

  print("\n  area:        " .. tostring(module:get("area")))
  print("  tenant:      " .. tostring(module:get("tenant")))
  print("  node:fs:     " .. tostring(module:get("fsError")))
  js:close()
end

local function stopping_a_script()
  header(9, "Stopping a Script")
  local js = ant.new({ interruptible = true })

  local budget = 1000
  js:global():set("tick", function()
    budget = budget - 1
    if budget == 0 then js:interrupt() end
  end)

  local ok, problem = pcall(js.eval, js, "for (;;) tick()")
  expect(not ok and problem:is_interrupt(), "the loop is interrupted")
  expect(js:eval("6 * 7"):number() == 42, "eval after an interrupt")

  print("  for (;;) tick(): " .. tostring(problem))
  print("  afterwards:      " .. tostring(js:eval("6 * 7")))
  js:close()
end

local sections = {
  basic_eval,
  host_functions,
  objects_and_arrays,
  error_handling,
  call_js_from_lua,
  rooted_values,
  async_and_event_loop,
  sandboxed_modules,
  stopping_a_script,
}

for _, section in ipairs(sections) do
  local ok, problem = xpcall(section, function(message)
    return debug.traceback(tostring(message), 2)
  end)
  if not ok then
    io.stderr:write(problem, "\n")
    os.exit(1)
  end
end
