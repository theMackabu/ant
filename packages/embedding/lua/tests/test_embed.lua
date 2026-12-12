local here = (arg and arg[0] or ""):match("^(.*)/[^/]*$") or "."
package.path = here .. "/../?.lua;" .. package.path

local ffi = require("ffi")
local bit = require("bit")
local ant = require("ant")

local tests = {}

local function test(name, body)
  tests[#tests + 1] = { name = name, body = body }
end

local function show(value)
  if type(value) == "string" then return string.format("%q", value) end
  return tostring(value)
end

local function eq(actual, expected, label)
  if actual ~= expected then
    error((label or "values differ") .. ": expected " .. show(expected) .. ", got " .. show(actual), 2)
  end
end

local function check(condition, label)
  if not condition then error(label or "check failed", 2) end
end

local function raises(body, pattern, label)
  local ok, problem = pcall(body)
  if ok then error((label or "call") .. " did not raise", 2) end
  if pattern and not tostring(problem):find(pattern, 1, true) then
    error((label or "error") .. ": expected " .. show(pattern) .. " in " .. show(tostring(problem)), 2)
  end
  return problem
end

local function churn(js)
  for _ = 1, 3 do
    js:eval("for (let i = 0; i < 20000; i++) ({ junk: [i, 'x' + i] })")
    js:collect_garbage()
  end
end

local function settle()
  collectgarbage()
  collectgarbage()
end

local function with_isolate(body, options)
  return function()
    local js = ant.new(options)
    local ok, problem = xpcall(function() body(js) end, debug.traceback)
    js:close()
    if not ok then error(problem, 0) end
  end
end

test("version", function()
  check(ant.version():match("^%d+%.%d+"), "version looks like a version: " .. ant.version())
end)

test("values round trip", with_isolate(function(js)
  eq(js:eval("1 + 2 * 3"):number(), 7)
  eq(js:eval("'a' + 'b'"):string(), "ab")
  eq(js:eval("true"):boolean(), true)
  eq(js:eval("false"):boolean(), false)
  eq(js:eval("'x'"):number(), nil)
  eq(js:eval("1"):string(), nil)
  eq(js:eval("1"):boolean(), nil)

  eq(js:undefined():type(), "undefined")
  eq(js:null():type(), "null")
  eq(js:eval("10n"):type(), "bigint")
  eq(js:eval("Symbol()"):type(), "symbol")
  eq(js:eval("new Map()"):type(), "object")
  eq(js:eval("Math.max"):type(), "function")
  eq(js:eval("'s'"):type(), "string")
  eq(js:eval("1.5"):type(), "number")
  eq(js:eval("true"):type(), "boolean")
  check(js:eval("[1]"):is_array())
  check(js:eval("Promise.resolve()"):is_promise())
  check(js:eval("new TypeError('x')"):is_error())
  check(js:eval("Math.max"):is_function())
  check(js:eval("null"):is_nullish() and js:eval("void 0"):is_nullish())
  check(not js:eval("0"):is_nullish())

  local text = js:string("h\195\169llo \240\159\144\156")
  eq(text:string(), "h\195\169llo \240\159\144\156")
  eq(text:get("length"):number(), 8)
  eq(js:string("a\0b"):get("length"):number(), 3)
  eq(js:eval("'a\\0b'"):string(), "a\0b")

  eq(js:eval("'42'"):to_number(), 42)
  raises(function() js:eval("Symbol()"):to_number() end, "TypeError")
  eq(js:eval("[1, [2, 3]]"):to_string(), "1,2,3")
  eq(tostring(js:eval("({ toString() { return 'custom' } })")), "custom")
  check(tostring(js:eval("Symbol('tag')")):find("tag", 1, true), "tostring falls back to inspect")

  check(js:string("same"):strict_equals(js:eval("'sa' + 'me'")))
  check(js:string("same") == js:eval("'sa' + 'me'"))
  check(not js:number(1):strict_equals(js:string("1")))
  check(js:number(1) ~= js:string("1"))
  check(js:value(3):strict_equals(3))
  check(js:value(ant.null):is_null())
  check(js:value(nil):is_undefined())
  check(js:value(ant.undefined):is_undefined())

  check(js:eval("1"):truthy() and js:eval("'x'"):truthy() and js:eval("({})"):truthy())
  check(not js:eval("0"):truthy() and not js:eval("''"):truthy() and not js:eval("null"):truthy())
end))

test("64-bit values keep every bit", with_isolate(function(js)
  local global = js:global()
  global:set("echo", js:func("echo", 1, function(_, value) return value end))
  local echo = global:get("echo")

  local lossy = 0
  for index = 1, 64 do
    local object = js:eval("({ index: " .. index .. ", label: 'bits-" .. index .. "' })")
    local raw = object:raw()

    eq(type(raw), "cdata")
    eq(ffi.sizeof(raw), 8)
    check(raw > 0x20000000000000ULL, "boxed heap values use the high bits: " .. bit.tohex(raw, 16))
    if ffi.cast("uint64_t", tonumber(raw)) ~= raw then lossy = lossy + 1 end

    local back = echo(object)
    check(back:raw() == raw, "host round trip keeps the bits")
    eq(bit.tohex(back:raw(), 16), bit.tohex(raw, 16))
    check(back == object)

    global:set("slot", object)
    check(global:get("slot"):raw() == raw, "property round trip keeps the bits")
    eq(back:get("label"):string(), "bits-" .. index)
  end
  check(lossy > 0, "a Lua number could not have carried these values")

  local numbers = {
    0, 1, -1, 0.1, 2 ^ 53, 2 ^ 53 - 1, -(2 ^ 53), 2 ^ 63, 1.7976931348623157e308,
    5e-324, 4294967295, 4294967296, -2147483648, 1 / 3, math.huge, -math.huge,
  }
  for _, number in ipairs(numbers) do
    eq(echo(number):number(), number)
    eq(js:number(number):to_lua(), number)
    check(js:number(number):raw() == echo(number):raw())
  end

  local nan = echo(0 / 0):number()
  check(nan ~= nan, "NaN survives")
  eq(1 / echo(0 / -1):number(), -math.huge, "negative zero survives")
  eq(js:eval("9007199254740993n"):to_string(), "9007199254740993")
  eq(echo(js:eval("2n ** 64n + 1n")):to_string(), "18446744073709551617")
end))

test("conversions in and out", with_isolate(function(js)
  local global = js:global()

  local data = js:value({
    name = "ant",
    count = 3,
    flags = { true, false },
    nested = { deep = { 1, 2, 3 }, nothing = ant.null },
    empty_list = ant.array({}),
    empty_map = {},
    [7] = "seven",
  })
  global:set("data", data)

  eq(js:eval("JSON.stringify(data.flags)"):string(), "[true,false]")
  eq(js:eval("JSON.stringify(data.nested.deep)"):string(), "[1,2,3]")
  eq(js:eval("data.nested.nothing === null"):boolean(), true)
  eq(js:eval("Array.isArray(data.empty_list) && data.empty_list.length === 0"):boolean(), true)
  eq(js:eval("!Array.isArray(data.empty_map) && Object.keys(data.empty_map).length === 0"):boolean(), true)
  eq(js:eval("data[7]"):string(), "seven")
  eq(js:eval("data.name + data.count"):string(), "ant3")

  check(js:array():is_array())
  check(js:object({ 1, 2 }):is_array() == false)
  eq(js:array({ "a", "b" }):len(), 2)
  eq(js:object({ 1, 2 }):get("1"):number(), 1)
  eq(js:value(ant.object({ "x" })):get("1"):string(), "x")

  local back = js:eval("({ a: 1, b: 'two', c: [true, null, { d: 4 }], e: undefined, f: { g: [] } })"):to_lua()
  eq(back.a, 1)
  eq(back.b, "two")
  eq(back.c[1], true)
  eq(back.c[2], ant.null)
  eq(back.c[3].d, 4)
  eq(back.e, nil)
  eq(#back.f.g, 0)

  eq(js:eval("'plain'"):to_lua(), "plain")
  eq(js:eval("null"):to_lua(), ant.null)
  eq(js:eval("void 0"):to_lua(), nil)
  check(ant.is_value(js:eval("({ f() {} })"):to_lua().f), "functions stay values")
  check(ant.is_value(js:eval("Promise.resolve(1)"):to_lua()), "promises stay values")

  raises(function() js:eval("const loop = {}; loop.self = loop; loop"):to_lua() end, "cyclic")
  raises(function() js:eval("({ get boom() { throw new Error('getter in to_lua') } })"):to_lua() end, "getter in to_lua")

  local cyclic = {}
  cyclic.self = cyclic
  raises(function() js:value(cyclic) end, "cyclic")
  raises(function() js:value({ [{}] = 1 }) end, "property key")
  raises(function() js:value(io.stdout) end, "cannot convert")
  raises(function() js:value(ffi.new("int[1]")) end, "cannot convert")
  raises(function() global:get(nil) end, "property key is nil")

  global:set("double", function(_, value) return value:number() * 2 end)
  eq(js:eval("double(21)"):number(), 42)
  eq(js:eval("1 + 1"):number(), 2)
end))

test("objects and arrays", with_isolate(function(js)
  local object = js:object()

  object:set("name", "ant")
  object:set("count", 3)
  object:set("nested", js:eval("({ deep: [1, 2, 3] })"))

  eq(object:get("name"):string(), "ant")
  check(object:get("missing"):is_undefined())
  eq(object:has("count"), true)
  eq(object:delete("count"), true)
  eq(object:has("count"), false)

  local keys = object:keys()
  eq(#keys, 2)
  eq(keys[1], "name")
  eq(keys[2], "nested")
  eq(object:get("nested"):get("deep"):len(), 3)
  eq(#object:get("nested"):get("deep"), 3)

  local symbol = js:eval("Symbol.for('key')")
  eq(object:has(symbol), false)
  object:set(symbol, 9)
  eq(object:get(symbol):number(), 9)
  eq(object:has(symbol), true)
  eq(object:delete(symbol), true)
  eq(object:has(symbol), false)
  raises(function() js:number(1):has(symbol) end)

  eq(js:string("quoted"):inspect(), "'quoted'")
  eq(js:eval("[1, 'two']"):to_string(), "1,two")
  check(js:eval("[1, 'two']"):inspect():find("'two'", 1, true))

  local array = js:array()
  for n = 0, 3 do array:push(n * 10) end
  array:set(5, "tail")
  eq(array:len(), 6)
  eq(array:get(0):number(), 0, "indices are zero based")
  eq(array:get(2):number(), 20)
  check(array:get(4):is_undefined())
  eq(array:has(5), true)
  eq(array:has(6), false)
  array:push("a", "b")
  eq(array:len(), 8)

  local items = array:items()
  eq(#items, 8)
  eq(items[6]:string(), "tail")
  eq(items[8]:string(), "b")

  local indexed = js:object()
  indexed:set(0, "zero")
  indexed:set(1.5, "fraction")
  indexed:set(-1, "negative")
  eq(indexed:get("0"):string(), "zero")
  eq(indexed:get(1.5):string(), "fraction")
  eq(indexed:get("-1"):string(), "negative")
  eq(indexed:has(1.5), true)
  eq(indexed:delete(1.5), true)
  eq(indexed:has(1.5), false)
  eq(indexed:has(0), true)
  indexed:set(js:number(2.5), "value key")
  eq(indexed:get("2.5"):string(), "value key")
  indexed:set(js:eval("({ toString() { return 'custom' } })"), "object key")
  eq(indexed:get("custom"):string(), "object key")
  raises(function() indexed:set(js:eval("({ toString() { throw new Error('bad key') } })"), 1) end, "bad key")

  js:global():set("hostArray", array)
  eq(js:eval("hostArray.filter(x => typeof x === 'number').length"):number(), 4)
  eq(object:len(), 0)
  raises(function() object:push(1) end, "not an array")
end))

test("errors carry the thrown value", with_isolate(function(js)
  local syntax = raises(function() js:eval("let x = {") end)
  check(ant.is_error(syntax))
  check(syntax:is_thrown())
  check(syntax.message:find("^SyntaxError"), syntax.message)
  eq(tostring(syntax), syntax.message)
  eq(syntax.value:get("name"):string(), "SyntaxError")

  local primitive = raises(function() js:eval("throw 42") end)
  eq(primitive.message, "42")
  eq(primitive.value:number(), 42)

  local marker = js:eval("globalThis.marker = { tag: 'thrown' }; marker")
  local identity = raises(function() js:eval("throw marker") end)
  check(identity.value == marker, "the thrown object is the same object")

  local getter = js:eval("({ get boom() { throw new RangeError('getter failed') } })")
  eq(tostring(raises(function() getter:get("boom") end)), "RangeError: getter failed")

  local setter = js:eval("({ set boom(v) { throw new Error('setter failed') } })")
  eq(tostring(raises(function() setter:set("boom", 1) end)), "Error: setter failed")

  eq(tostring(raises(function() js:null():get("x") end)), "TypeError: Cannot read properties of null")
  raises(function() js:undefined():set("x", 1) end, "TypeError")
  raises(function() js:number(1):call(nil) end, "not a function")
  raises(function() js:number(1)() end, "not a function")
  raises(function() js:eval("(() => 1)"):construct() end, "not a constructor")
  raises(function() js:object():call_method("missing") end, "not a function")
  eq(js:eval("2 + 2"):number(), 4)

  local host = js:error("out of range", "range")
  check(host:is_error())
  eq(host:to_string(), "RangeError: out of range")
  eq(js:error("plain"):to_string(), "Error: plain")
  raises(function() js:error("x", "bogus") end, "unknown error kind")

  local usage = raises(function() js:eval(42) end, "source must be a string")
  check(ant.is_error(usage) and not usage:is_thrown())
end))

test("host functions", with_isolate(function(js)
  local global = js:global()
  local calls = 0

  local add = js:func("add", 2, function(call, a, b)
    calls = calls + 1
    if not (a and b and a:is_number() and b:is_number()) then
      error(ant.type_error("add() expects two numbers, got " .. call.nargs))
    end
    return a:number() + b:number()
  end)

  global:set("add", add)
  eq(js:eval("add(10, 32)"):number(), 42)
  eq(js:eval("add.name + ':' + add.length"):string(), "add:2")
  eq(add:call(nil, 1, 2):number(), 3)
  eq(add(4, 5):number(), 9)
  eq(calls, 3)

  eq(
    js:eval("try { add(1) } catch (e) { e.constructor.name + ': ' + e.message }"):string(),
    "TypeError: add() expects two numbers, got 1"
  )
  eq(tostring(raises(function() add() end)), "TypeError: add() expects two numbers, got 0")

  global:set("readThis", js:func("readThis", function(call)
    check(not call.is_construct)
    check(call.new_target:is_undefined())
    eq(call.args[8], nil)
    eq(call.js, js)
    return call.this:get("name")
  end))
  eq(js:eval("readThis.call({ name: 'receiver' })"):string(), "receiver")

  global:set("Point", js:func("Point", 1, function(call, x)
    check(call.is_construct)
    call.this:set("x", x)
  end))
  eq(js:eval("const p = new Point(5); p instanceof Point ? p.x : -1"):number(), 5)
  eq(global:get("Point"):construct(8):get("x"):number(), 8)

  global:set("relay", js:func("relay", 1, function(_, callback) return callback() end))
  eq(
    js:eval("const marker = { tag: 'original' }; try { relay(() => { throw marker }) } catch (e) { e === marker }"):boolean(),
    true,
    "a rethrown value keeps its identity"
  )

  global:set("explicit", js:func("explicit", 1, function(_, value) error(ant.throw(value)) end))
  eq(js:eval("const thrown = { tag: 'explicit' }; try { explicit(thrown) } catch (e) { e === thrown }"):boolean(), true)
  eq(js:eval("try { explicit(7) } catch (e) { e }"):number(), 7)

  global:set("explode", js:func("explode", function() error("kaboom") end))
  local message = js:eval("try { explode() } catch (e) { (e instanceof Error) + ':' + e.message }"):string()
  check(message:find("^true:") and message:find("kaboom$"), message)

  global:set("explodeBare", js:func("explodeBare", function() error("bare message", 0) end))
  eq(js:eval("try { explodeBare() } catch (e) { e.constructor.name + ': ' + e.message }"):string(), "Error: bare message")

  global:set("explodeTable", js:func("explodeTable", function() error({ code = 1 }) end))
  check(js:eval("try { explodeTable() } catch (e) { e.message }"):string():find("^table"))

  global:set("explodeRange", js:func("explodeRange", function() error(ant.range_error("too far")) end))
  eq(js:eval("try { explodeRange() } catch (e) { e.constructor.name + ': ' + e.message }"):string(), "RangeError: too far")

  global:set("badReturn", js:func("badReturn", function() return io.stdout end))
  check(js:eval("try { badReturn() } catch (e) { e.message }"):string():find("cannot convert", 1, true))

  global:set("closer", js:func("closer", function() js:close() end))
  check(js:eval("try { closer() } catch (e) { e.message }"):string():find("cannot close", 1, true))

  global:set("nested", js:func("nested", 1, function(call, depth)
    local n = depth:number()
    if n == 0 then return call.js:eval("'bottom'") end
    return call.js:global():get("nested")(n - 1)
  end))
  eq(js:eval("nested(12)"):string(), "bottom")

  global:set("table", js:func("table", function() return { list = { 1, 2 }, label = "made in lua" } end))
  eq(js:eval("const t = table(); t.label + ':' + t.list.length"):string(), "made in lua:2")

  local outcome = raises(function() global:get("explodeRange")() end)
  check(outcome.value:is_error())
  eq(outcome.value:get("message"):string(), "too far")
  eq(js:eval("add(1, 1)"):number(), 2)
end))

local function make_temporaries(js, weak, count)
  for index = 1, count do
    local body = function() return index end
    weak[body] = true
    js:func("temporary", 0, body)
  end
end

local function make_kept(js, weak)
  local body = function() return "kept" end
  weak[body] = true
  js:global():set("kept", js:func("kept", 0, body))
end

local function make_externals(js, weak, count)
  for index = 1, count do
    local payload = { index = index }
    weak[payload] = true
    js:external(payload)
  end
end

local function count_keys(weak)
  settle()
  local count = 0
  for _ in pairs(weak) do count = count + 1 end
  return count
end

test("functions are released with their JavaScript function", function()
  local weak = setmetatable({}, { __mode = "k" })
  local js = ant.new()

  make_temporaries(js, weak, 32)
  eq(count_keys(weak), 32, "live functions pin their Lua closures")

  churn(js)
  local after_collection = count_keys(weak)
  check(after_collection < 32, "collected functions release their closures, " .. after_collection .. " left")

  make_kept(js, weak)
  churn(js)
  eq(count_keys(weak), after_collection + 1)
  eq(js:eval("kept()"):string(), "kept")

  make_externals(js, weak, 32)
  local with_externals = count_keys(weak)
  eq(with_externals, after_collection + 33)
  churn(js)
  check(count_keys(weak) < with_externals, "collected externals release their payloads")

  js:close()
  eq(count_keys(weak), 0, "closing the isolate releases everything")
end)

local function build_graph(js, into)
  for index = 0, 255 do
    into[index + 1] = js:eval("({ index: " .. index .. ", label: 'item-' + " .. index .. ", items: [" .. index .. "] })")
  end
end

test("values stored in tables survive collection", with_isolate(function(js)
  local kept = {}
  build_graph(js, kept)

  for round = 1, 200000 do
    js:object()
    if round % 50000 == 0 then collectgarbage() end
  end
  churn(js)
  settle()
  churn(js)

  for index, value in ipairs(kept) do
    eq(value:get("label"):string(), "item-" .. (index - 1))
    eq(value:get("items"):get(0):number(), index - 1)
  end

  local survivors = {}
  for index = 1, #kept, 2 do
    survivors[#survivors + 1] = kept[index]
    kept[index + 1]:release()
  end
  kept = nil
  settle()
  churn(js)

  eq(#survivors, 128)
  eq(survivors[128]:get("index"):number(), 254)
  for index, value in ipairs(survivors) do
    eq(value:get("label"):string(), "item-" .. ((index - 1) * 2))
  end
end))

local function drop_into_registry(js, count)
  for index = 1, count do
    local object = js:object({ index = index })
    js:global():get("track")(object)
  end
end

test("collected Lua values release their roots", with_isolate(function(js)
  js:eval([[
    globalThis.refs = [];
    globalThis.track = object => { refs.push(new WeakRef(object)) };
    globalThis.alive = () => refs.filter(ref => ref.deref() !== undefined).length;
  ]])

  local held = js:object({ held = true })
  js:global():get("track")(held)
  drop_into_registry(js, 200)

  settle()
  js:run_microtasks()
  churn(js)
  js:run_microtasks()
  churn(js)

  local alive = js:eval("alive()"):number()
  check(alive >= 1 and alive < 100, "unreferenced values are collectable, " .. alive .. " of 201 alive")
  eq(js:eval("refs[0].deref() !== undefined"):boolean(), true, "a held value stays rooted")
  eq(held:get("held"):boolean(), true)

  local released = js:object({ released = true })
  released:release()
  released:release()
  check(not released:is_alive())
  eq(tostring(released), "ant.value (released)")
  raises(function() released:get("released") end, "value was released")
  raises(function() js:global():set("released", released) end, "value was released")
end))

test("closures may hold values", with_isolate(function(js)
  for round = 0, 15 do
    local held = js:eval("({ round: " .. round .. " })")
    local reader = js:func("reader", function() return held:get("round") end)
    eq(reader():number(), round)
    if round == 15 then js:global():set("lastReader", reader) end
  end

  churn(js)
  settle()
  churn(js)
  eq(js:eval("lastReader()"):number(), 15)

  local remembered
  js:global():set("remember", js:func("remember", 1, function(_, value) remembered = value end))
  js:eval("remember({ secret: 'kept by lua' })")
  churn(js)
  settle()
  churn(js)
  eq(remembered:get("secret"):string(), "kept by lua")
end))

test("promises and the event loop", with_isolate(function(js)
  local promise = js:promise()
  eq(promise:promise_state(), "pending")
  eq(js:number(1):promise_state(), nil)
  raises(function() js:number(1):resolve(1) end, "not a promise")

  js:global():set("hostPromise", promise)
  js:eval("globalThis.seen = []; hostPromise.then(v => seen.push(v))")
  promise:resolve("resolved")
  js:run_microtasks()
  eq(js:eval("seen.join()"):string(), "resolved")

  local state, settled = promise:promise_state()
  eq(state, "fulfilled")
  eq(settled:string(), "resolved")

  local rejected = js:promise()
  rejected:reject(7)
  local problem = raises(function() js:wait(rejected) end)
  eq(problem.value:number(), 7)
  state, settled = rejected:promise_state()
  eq(state, "rejected")
  eq(settled:number(), 7)

  eq(js:wait(5):number(), 5)
  eq(js:wait(js:number(6)):number(), 6)

  local delayed = js:eval("new Promise(resolve => setTimeout(() => resolve('later'), 10))")
  eq(js:wait(delayed):string(), "later")

  local failing = js:eval("(async () => { await null; throw new Error('async failure') })()")
  eq(tostring(raises(function() js:wait(failing) end)), "Error: async failure")

  local ticks = 0
  js:global():set("tick", function() ticks = ticks + 1 end)
  js:eval([[
    globalThis.order = [];
    setTimeout(() => { order.push('b'); tick() }, 20);
    setTimeout(() => { order.push('a'); tick() }, 5);
    queueMicrotask(() => { order.push('micro'); tick() });
    order.push('sync')
  ]])
  js:run_loop()
  eq(js:eval("order.join()"):string(), "sync,micro,a,b")
  eq(ticks, 3, "host functions run from timers and microtasks")

  js:eval("globalThis.polled = false; setTimeout(() => { polled = true }, 5)")
  while js:poll() do end
  check(js:eval("polled"):truthy())

  local deferred = js:promise()
  js:global():set("fromHost", function() return deferred end)
  local pending = js:eval("(async () => 'got ' + await fromHost())()")
  js:global():set("finish", function() deferred:resolve("lua") end)
  js:eval("setTimeout(finish, 5)")
  eq(js:wait(pending):string(), "got lua")
end))

test("modules", with_isolate(function(js)
  local counter = js:eval_module(
    "embed/counter.mjs",
    "let count = 0; export function increment() { return ++count } export const label = 'module';"
  )
  eq(counter:get("label"):string(), "module")
  for _ = 1, 3 do counter:call_method("increment") end
  eq(counter:call_method("increment"):number(), 4)

  local traced = js:eval_module("embed/traced.mjs", "export function trace() {\n  return new Error('here').stack\n}")
  local stack = traced:call_method("trace"):string()
  check(stack:find("at trace (embed/traced.mjs:2:", 1, true), stack)

  raises(function() js:eval_module("embed/broken.mjs", "export const = 1") end, "SyntaxError")
  raises(function() js:eval_module("bad\0name.mjs", "export {}") end, "invalid module name")

  js:register_module("host:library", "export const answer = 42; export default 'host library';")
  raises(function() js:register_module("host:library", "export {}") end, "could not register")

  local consumer = js:eval_module(
    "embed/consumer.mjs",
    "import text, { answer } from 'host:library'; export const seen = text + ':' + answer;"
  )
  eq(consumer:get("seen"):string(), "host library:42")

  check(js:import("node:path"):get("join"):is_function())
  eq(js:import("node:path"):call_method("join", "a", "b"):string(), "a/b")
  raises(function() js:import("host:missing") end)
end))

test("bare isolate with a module loader", function()
  local resolved, loaded = 0, 0
  local js = ant.bare()

  eq(js:eval("typeof process"):string(), "undefined")
  raises(function() js:eval_module("sandbox/untrusted.mjs", "import fs from 'node:fs';") end)

  js:set_module_loader({
    resolve = function(specifier, referrer)
      resolved = resolved + 1
      check(referrer:find("^sandbox/"), referrer)
      if specifier == "./math" then return "app:math" end
      if specifier == "./late" then return "app:late" end
      if specifier == "host:config" then return "app:config" end
      if specifier == "host:exports" then return { direct = "from resolve" } end
      if specifier == "host:denied" then error(ant.error("denied by host")) end
      return nil
    end,
    load = function(key)
      loaded = loaded + 1
      if key == "app:math" then return "export const square = x => x * x;" end
      if key == "app:late" then return "export const late = 'loaded late';" end
      if key == "app:config" then return { limit = 3 } end
      error(ant.error("unknown key " .. key))
    end,
  })

  local main = js:eval_module(
    "sandbox/main.mjs",
    "import { square } from './math'; import config from 'host:config'; export const area = square(config.limit);"
  )
  eq(main:get("area"):number(), 9)
  eq(resolved, 2)
  eq(loaded, 2)

  local direct = js:eval_module("sandbox/direct.mjs", "import exports from 'host:exports'; export const seen = exports.direct;")
  eq(direct:get("seen"):string(), "from resolve")
  eq(loaded, 2, "an exports object from resolve needs no load")

  local denied = raises(function() js:eval_module("sandbox/denied.mjs", "import 'host:denied';") end)
  eq(tostring(denied), "Error: denied by host")
  eq(denied.value:get("message"):string(), "denied by host")

  resolved, loaded = 0, 0
  local dynamic = js:eval_module(
    "sandbox/dynamic.mjs",
    [[export let seen = [];
      import('./math').then(m => seen.push(m.square(4)));
      import('host:unknown').catch(e => seen.push(e.constructor.name));]]
  )
  for _ = 1, 8 do js:run_microtasks() end
  eq(dynamic:get("seen"):len(), 2)
  eq(resolved, 2, "one resolve per dynamic import")
  eq(loaded, 0, "an evaluated module is not loaded again")

  resolved, loaded = 0, 0
  local late = js:eval_module("sandbox/late.mjs", "export let value; import('./late').then(m => { value = m.late });")
  for _ = 1, 8 do js:run_microtasks() end
  eq(late:get("value"):string(), "loaded late")
  eq(resolved, 1, "exactly one resolve for a fresh dynamic import")
  eq(loaded, 1)

  raises(function() js:eval_module("sandbox/missing.mjs", "import 'node:fs';") end)
  js:close()

  local sealed = ant.bare({ loader = { resolve = function() return "only" end } })
  local problem = raises(function() sealed:eval_module("sandbox/noload.mjs", "import 'anything';") end)
  check(tostring(problem):find("Cannot load 'only'", 1, true), tostring(problem))
  sealed:close()
end)

local function check_uncaught(js, timers)
  local calls, promise, reason = 0, nil, nil
  raises(function() js:set_uncaught_handler({}) end, "must be a function")
  js:set_uncaught_handler(function(rejected, value)
    calls = calls + 1
    promise, reason = rejected, value
  end)

  js:eval("Promise.reject(new Error('oopsie')); 0")
  js:run_loop()
  eq(calls, 1)
  check(promise ~= nil and promise:is_promise(), "a rejection carries its promise")
  check(reason:is_error())
  eq(reason:get("message"):string(), "oopsie")

  js:eval("Promise.reject(new Error('caught')).catch(() => {}); 0")
  js:run_loop()
  eq(calls, 1, "a handled rejection is not reported")

  if timers then
    js:eval("setTimeout(() => { throw new Error('later') }, 0); 0")
    js:run_loop()
    eq(calls, 2)
    eq(promise, nil, "an exception carries no promise")
    eq(reason:get("message"):string(), "later")
  end

  local answer
  js:set_uncaught_handler(function()
    answer = js:eval("6 * 7"):number()
    error("stays in the handler")
  end)
  js:eval("Promise.reject(new Error('reentrant')); 0")
  js:run_loop()
  eq(answer, 42)

  local before = calls
  js:set_uncaught_handler(nil)
  js:eval("Promise.reject(new Error('expected on stderr')); 0")
  js:run_loop()
  eq(calls, before)
  eq(js:eval("4 + 4"):number(), 8)
end

test("uncaught errors reach the handler", function()
  local js = ant.bare()
  local ok, problem = xpcall(function() check_uncaught(js, false) end, debug.traceback)
  js:close()
  if not ok then error(problem, 0) end

  with_isolate(function(full) check_uncaught(full, true) end)()
end)

test("externals", function()
  local weak = setmetatable({}, { __mode = "k" })
  local js = ant.new()

  do
    local tracked = { label = "wrapped" }
    weak[tracked] = true
    local external = js:external(tracked)

    eq(external:external(), tracked)
    eq(external:external().label, "wrapped")
    eq(external:type(), "object")
    eq(js:object():external(), nil)
    eq(js:number(1):external(), nil)

    js:global():set("wrapped", external)
    tracked = nil
  end

  js:global():set("labelOf", js:func("labelOf", 1, function(_, value)
    local payload = value:external()
    if not payload then error(ant.type_error("not a tracked value")) end
    return payload.label
  end))

  eq(js:eval("labelOf(wrapped)"):string(), "wrapped")
  raises(function() js:eval("labelOf({})") end, "TypeError: not a tracked value")

  local text = js:external("just a string")
  eq(text:external(), "just a string")

  churn(js)
  eq(count_keys(weak), 1, "a reachable external keeps its payload")
  js:close()
  eq(count_keys(weak), 0, "closing the isolate drops the payload")
end)

test("more host functions than callback slots", with_isolate(function(js)
  local total = 5000
  local hits = 0
  local list = js:array()

  for index = 1, total do
    list:push(js:func("fn" .. index, function()
      hits = hits + 1
      return index
    end))
  end

  js:global():set("many", list)
  eq(js:eval("many.length"):number(), total)
  eq(js:eval("let sum = 0; for (const fn of many) sum += fn(); sum"):number(), total * (total + 1) / 2)
  eq(hits, total)
  eq(js:eval("many[4999].name + ':' + many[4999]()"):string(), "fn5000:5000")

  for round = 1, 3 do
    eq(js:eval("many[" .. (round * 1000) .. "]()"):number(), round * 1000 + 1)
  end
end))

test("hot loops across the boundary", with_isolate(function(js)
  local global = js:global()
  local seen = 0
  global:set("bump", js:func("bump", 1, function(_, by)
    seen = seen + by:number()
    return seen
  end))

  eq(js:eval("let last = 0; for (let i = 0; i < 200000; i++) last = bump(1); last"):number(), 200000)

  local square = js:eval("(x => x * x)")
  local sum = 0
  for index = 1, 100000 do
    sum = sum + square(index):number()
  end
  eq(sum, 333338333350000)

  local counter = js:eval("({ n: 0 })")
  for _ = 1, 100000 do
    counter:set("n", counter:get("n"):number() + 1)
  end
  eq(counter:get("n"):number(), 100000)
end))

test("coroutines share the isolate", with_isolate(function(js)
  local global = js:global()
  global:set("twice", function(_, value) return value:number() * 2 end)

  local producer = coroutine.wrap(function()
    for index = 1, 5 do
      coroutine.yield(js:eval("twice(" .. index .. ")"):number())
    end
  end)

  local total = 0
  for _ = 1, 5 do total = total + producer() end
  eq(total, 30)

  local inner = coroutine.wrap(function()
    global:set("yielder", function() coroutine.yield(1) end)
    return js:eval("try { yielder(); 'returned' } catch (e) { 'threw' }"):string()
  end)
  eq(inner(), "threw", "a host function cannot yield across the engine")
  eq(js:eval("twice(4)"):number(), 8)
end))

test("values do not cross isolates", function()
  local first = ant.new()
  local second = ant.new()
  local foreign = second:object()

  raises(function() first:object():set("foreign", foreign) end, "value belongs to another isolate")
  raises(function() first:global():get("String")(foreign) end, "value belongs to another isolate")
  check(first:number(1) ~= second:number(1), "values of different isolates are never equal")
  eq(foreign:isolate(), second)

  first:global():set("answer", 1)
  second:global():set("answer", 2)
  eq(first:eval("answer"):number(), 1)
  eq(second:eval("answer"):number(), 2)

  first:close()
  eq(second:eval("answer + 1"):number(), 3)
  second:close()
end)

test("values are inert after close", function()
  local js = ant.new()
  local object = js:eval("({ name: 'gone' })")
  local number = js:number(4)
  local fn = js:func("fn", function() return 1 end)
  local kept = {}
  for index = 1, 100 do kept[index] = js:object({ index = index }) end

  check(object:is_alive())
  check(not js:is_closed())
  js:close()
  js:close()
  check(js:is_closed())
  check(not object:is_alive())

  raises(function() object:get("name") end, "isolate is closed")
  raises(function() object:set("name", 1) end, "isolate is closed")
  raises(function() object:type() end, "isolate is closed")
  raises(function() number:number() end, "isolate is closed")
  raises(function() fn() end, "isolate is closed")
  raises(function() js:eval("1") end, "isolate is closed")
  raises(function() js:global() end, "isolate is closed")
  raises(function() js:collect_garbage() end, "isolate is closed")
  eq(tostring(object), "ant.value (closed)")
  eq(object:isolate(), nil)
  check(object ~= object, "closed values compare unequal")

  object:release()
  kept[1]:release()

  local other = ant.new()
  local fresh = {}
  for index = 1, 100 do fresh[index] = other:object({ index = index }) end
  raises(function() other:global():set("stale", kept[2]) end, "isolate is closed")

  kept, object, number, fn = nil, nil, nil, nil
  settle()
  churn(other)

  for index = 1, 100 do
    eq(fresh[index]:get("index"):number(), index, "stale handles never touch another isolate")
  end
  other:close()
end)

test("isolate options", function()
  local js = ant.new({ args = { "host", "--flag", "value" } })
  eq(js:eval("process.argv.length"):number(), 3)
  eq(js:eval("process.argv[1] + ' ' + process.argv[2]"):string(), "--flag value")
  eq(tostring(js), "ant.isolate")
  js:close()
  eq(tostring(js), "ant.isolate (closed)")

  local bare = ant.bare()
  eq(bare:eval("typeof process + ':' + typeof Math"):string(), "undefined:object")
  bare:close()

  raises(function() ant.new("nope") end, "options must be a table")
end)

local SPIN = "for (;;) {}"
local COUNT = "let n = 0; for (let i = 0; i < 1000000; i++) n += 1; n"

local function interrupted(body, label)
  local problem = raises(body, "Script execution interrupted", label)
  check(ant.is_error(problem) and problem:is_interrupt(), (label or "error") .. " is an interrupt")
  check(problem:is_thrown(), (label or "error") .. " carries the thrown value")
  return problem
end

test("a host function stops the calling script", with_isolate(function(js)
  check(js:is_interruptible(), "isolate is interruptible")
  local calls = 0
  js:global():set("stop", function()
    calls = calls + 1
    js:interrupt()
  end)

  interrupted(function() js:eval("stop(); for (;;) {} globalThis.after = true") end, "loop")
  eq(calls, 1)
  check(js:eval("globalThis.after"):is_undefined(), "nothing ran after the loop")
  eq(js:eval("1 + 1"):number(), 2)

  interrupted(function() js:eval("function step(i) { return i + 1 } let total = 0; stop(); for (;;) total = step(total);") end, "calls")
  interrupted(function() js:eval("stop(); stop(); globalThis.after = true") end, "second host call")
  check(js:eval("globalThis.after"):is_undefined(), "nothing ran after the second host call")
  eq(js:eval(COUNT):number(), 1000000)

  local plain = raises(function() js:eval("throw new Error('plain')") end, "plain")
  check(not plain:is_interrupt(), "an ordinary error is not an interrupt")
  check(not raises(function() js:eval(1) end, "source must be a string"):is_interrupt(), "a usage error is not an interrupt")
end, { interruptible = true }))

test("try/catch cannot swallow an interrupt", with_isolate(function(js)
  js:global():set("stop", function() js:interrupt() end)
  interrupted(function()
    js:eval("globalThis.caught = 0; stop(); for (;;) { try { for (;;) {} } catch { caught++ } finally { caught++ } }")
  end)
  eq(js:eval("caught"):number(), 0)
  eq(js:eval(COUNT):number(), 1000000)
end, { interruptible = true }))

test("host functions cannot swallow an interrupt", with_isolate(function(js)
  local seen
  js:global():set("stop", function() js:interrupt() end)
  js:global():set("spin", function()
    local ok, problem = pcall(js.eval, js, "stop(); for (;;) {}")
    seen = not ok and problem:is_interrupt()
    return 1
  end)

  interrupted(function() js:eval("spin(); globalThis.afterSpin = true") end)
  eq(seen, true)
  check(js:eval("globalThis.afterSpin"):is_undefined(), "the outer script stopped")

  js:global():set("rethrow", function()
    local _, problem = pcall(js.eval, js, "stop(); for (;;) {}")
    error(problem, 0)
  end)
  interrupted(function() js:eval("try { rethrow() } catch { globalThis.afterSpin = true }") end, "rethrown")
  check(js:eval("globalThis.afterSpin"):is_undefined(), "a rethrown interrupt is not catchable")
  eq(js:eval(COUNT):number(), 1000000)
end, { interruptible = true }))

test("pending interrupts and clear", with_isolate(function(js)
  js:interrupt()
  interrupted(function() js:eval(SPIN) end)
  eq(js:eval(COUNT):number(), 1000000)

  js:interrupt()
  js:clear_interrupt()
  eq(js:eval(COUNT):number(), 1000000)
end, { interruptible = true }))

test("interrupt needs an interruptible isolate", with_isolate(function(js)
  check(not js:is_interruptible(), "isolate is not interruptible")
  js:global():set("stop", function() js:interrupt() end)
  js:interrupt()
  eq(js:eval("stop(); " .. COUNT):number(), 1000000)
  js:clear_interrupt()
end))

test("interrupt after close does nothing", function()
  local js = ant.new({ interruptible = true })
  check(ffi.istype("ant_t *", js:pointer()), "pointer is an ant_t *")
  js:close()
  js:interrupt()
  eq(js:pointer(), nil)
  raises(function() js:clear_interrupt() end, "isolate is closed")
end)

test("bare isolates can be interruptible", function()
  for _, js in ipairs({ ant.bare({ interruptible = true }), ant.new({ bare = true, interruptible = true }) }) do
    eq(js:eval("typeof process"):string(), "undefined")
    js:interrupt()
    interrupted(function() js:eval(SPIN) end)
    eq(js:eval("1 + 1"):number(), 2)
    js:close()
  end
end)

local GROW = "(() => { const keep = []; for (;;) keep.push(new Array(1024).fill(0)) })()"

test("a heap limit stops a growing script", with_isolate(function(js)
  check(not js:is_interruptible(), "isolate is not interruptible")

  local problem = raises(function() js:eval(GROW) end, "ERR_HEAP_LIMIT_EXCEEDED", "growth")
  check(problem:is_interrupt(), "a heap limit stop is an interrupt")
  check(problem:is_heap_limit(), "a heap limit stop is a heap limit stop")
  eq(problem.value:get("code"):string(), "ERR_HEAP_LIMIT_EXCEEDED")
  eq(js:eval("1 + 1"):number(), 2)

  local again = raises(function() js:eval("globalThis.caught = 0; try { " .. GROW .. " } catch { caught++ }") end, nil, "caught growth")
  check(again:is_heap_limit(), "try/catch cannot swallow a heap limit stop")
  eq(js:eval("caught"):number(), 0)
  eq(js:eval("1 + 1"):number(), 2)

  local plain = raises(function() js:eval("throw new Error('plain')") end, "plain")
  check(not plain:is_heap_limit(), "an ordinary error is not a heap limit stop")
end, { heap_limit = 64 * 1024 * 1024 }))

test("an interrupt is not a heap limit stop", with_isolate(function(js)
  js:interrupt()
  local problem = interrupted(function() js:eval(SPIN) end)
  check(not problem:is_heap_limit(), "an interrupt is not a heap limit stop")
end, { interruptible = true, heap_limit = 64 * 1024 * 1024 }))

local passed, failed = 0, 0
local filter = arg and arg[1]

for _, entry in ipairs(tests) do
  if not filter or entry.name:find(filter, 1, true) then
    local ok, problem = xpcall(entry.body, function(message)
      if type(message) == "string" and message:find("\nstack traceback:", 1, true) then return message end
      return debug.traceback(tostring(message), 2)
    end)

    if ok then
      passed = passed + 1
      io.write("ok      ", entry.name, "\n")
    else
      failed = failed + 1
      io.write("FAILED  ", entry.name, "\n        ", (tostring(problem):gsub("\n", "\n        ")), "\n")
    end
    io.flush()
    collectgarbage()
  end
end

io.write(string.format("\n%d passed, %d failed\n", passed, failed))
os.exit(failed == 0 and 0 or 1)
