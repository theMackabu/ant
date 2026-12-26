local ffi = require("ffi")
local jit = require("jit")

jit.off(true, true)

if not pcall(ffi.typeof, "ant_embed_call_t") then
  ffi.cdef([[
    typedef struct ant_isolate_t ant_t;
    typedef uint64_t ant_value_t;
    typedef uint32_t ant_embed_handle_t;

    enum { ANT_EMBED_EXCEPTION_RECORDS = 1u << 3 };

    typedef struct ant_embed_stack_frame {
      const char *function_name;
      size_t function_name_len;
      const char *file_name;
      size_t file_name_len;
      uint32_t line;
      uint32_t column;
      bool is_constructor;
    } ant_embed_stack_frame_t;

    typedef struct ant_embed_diagnostics {
      const char *message;
      size_t message_len;
      ant_embed_stack_frame_t *frames;
      size_t frame_count;
      bool truncated;
    } ant_embed_diagnostics_t;

    typedef struct ant_embed_options {
      uint32_t flags;
      int argc;
      char **argv;
      void *stack_base;
      size_t stack_limit;
      size_t heap_limit;
    } ant_embed_options_t;

    typedef enum ant_embed_type {
      ANT_EMBED_TYPE_UNDEFINED,
      ANT_EMBED_TYPE_NULL,
      ANT_EMBED_TYPE_BOOLEAN,
      ANT_EMBED_TYPE_NUMBER,
      ANT_EMBED_TYPE_BIGINT,
      ANT_EMBED_TYPE_STRING,
      ANT_EMBED_TYPE_SYMBOL,
      ANT_EMBED_TYPE_OBJECT,
      ANT_EMBED_TYPE_FUNCTION,
    } ant_embed_type_t;

    typedef enum ant_embed_error {
      ANT_EMBED_ERROR_GENERIC,
      ANT_EMBED_ERROR_TYPE,
      ANT_EMBED_ERROR_SYNTAX,
      ANT_EMBED_ERROR_REFERENCE,
      ANT_EMBED_ERROR_RANGE,
    } ant_embed_error_t;

    typedef enum ant_embed_promise_state {
      ANT_EMBED_PROMISE_INVALID,
      ANT_EMBED_PROMISE_PENDING,
      ANT_EMBED_PROMISE_FULFILLED,
      ANT_EMBED_PROMISE_REJECTED,
    } ant_embed_promise_state_t;

    typedef struct ant_embed_call {
      ant_value_t this_value;
      ant_value_t new_target;
      const ant_value_t *args;
      size_t nargs;
      void *data;
    } ant_embed_call_t;

    typedef bool (*ant_embed_function_fn)(ant_t *js, const ant_embed_call_t *call, ant_value_t *result);
    typedef bool (*ant_embed_resolve_fn)(ant_t *js, const char *specifier, const char *referrer, void *data, ant_value_t *result);
    typedef bool (*ant_embed_load_fn)(ant_t *js, const char *key, void *data, ant_value_t *result);
    typedef void (*ant_embed_finalize_fn)(void *data);
    typedef void (*ant_embed_uncaught_fn)(ant_t *js, ant_value_t promise, ant_value_t reason, void *data);

    const char *Ant_Embed_Version(void);

    ant_t *Ant_Embed_Create(const ant_embed_options_t *options);
    void Ant_Embed_Destroy(ant_t *js);
    void Ant_Embed_SetStackBase(ant_t *js, void *stack_base);
    void Ant_Embed_SetData(ant_t *js, void *data);
    void *Ant_Embed_GetData(ant_t *js);
    void Ant_Embed_CollectGarbage(ant_t *js);

    void Ant_Embed_Interrupt(ant_t *js);
    void Ant_Embed_ClearInterrupt(ant_t *js);
    bool Ant_Embed_IsInterrupt(ant_value_t value);
    bool Ant_Embed_IsHeapLimit(ant_t *js, ant_value_t value);

    ant_value_t Ant_Embed_Undefined(void);
    ant_value_t Ant_Embed_Null(void);
    ant_value_t Ant_Embed_FromBoolean(bool value);
    ant_value_t Ant_Embed_FromNumber(double value);
    ant_value_t Ant_Embed_Global(ant_t *js);

    ant_value_t Ant_Embed_CreateString(ant_t *js, const char *utf8, size_t len);
    ant_value_t Ant_Embed_CreateObject(ant_t *js);
    ant_value_t Ant_Embed_CreateArray(ant_t *js);
    ant_value_t Ant_Embed_CreatePromise(ant_t *js);
    ant_value_t Ant_Embed_CreateError(ant_t *js, ant_embed_error_t kind, const char *message, size_t len);
    ant_value_t Ant_Embed_CreateExternal(ant_t *js, const void *tag, void *data, ant_embed_finalize_fn finalize);

    ant_value_t Ant_Embed_CreateFunction(
      ant_t *js, const char *name, size_t name_len, uint32_t arity,
      ant_embed_function_fn fn, void *data, ant_embed_finalize_fn finalize
    );

    ant_embed_type_t Ant_Embed_TypeOf(ant_value_t value);
    bool Ant_Embed_IsArray(ant_value_t value);
    bool Ant_Embed_IsPromise(ant_value_t value);
    bool Ant_Embed_IsError(ant_value_t value);
    bool Ant_Embed_IsProxy(ant_value_t value);
    bool Ant_Embed_StrictEquals(ant_t *js, ant_value_t left, ant_value_t right);

    ant_value_t Ant_Embed_ExceptionValue(ant_t *js, ant_value_t exception);
    ant_embed_diagnostics_t *Ant_Embed_CaptureDiagnostics(ant_t *js, ant_value_t exception);
    void Ant_Embed_FreeDiagnostics(ant_embed_diagnostics_t *diagnostics);

    bool Ant_Embed_ToBoolean(ant_t *js, ant_value_t value);
    double Ant_Embed_AsNumber(ant_value_t value);
    void *Ant_Embed_ExternalData(ant_value_t value, const void *tag);
    const char *Ant_Embed_StringData(ant_t *js, ant_value_t value, size_t *len);

    bool Ant_Embed_ToNumber(ant_t *js, ant_value_t value, double *number, ant_value_t *out);
    bool Ant_Embed_ToString(ant_t *js, ant_value_t value, ant_value_t *out);
    bool Ant_Embed_Inspect(ant_t *js, ant_value_t value, ant_value_t *out);

    bool Ant_Embed_Get(ant_t *js, ant_value_t object, const char *key, size_t key_len, ant_value_t *out);
    bool Ant_Embed_Set(ant_t *js, ant_value_t object, const char *key, size_t key_len, ant_value_t value, ant_value_t *out);
    bool Ant_Embed_Has(ant_t *js, ant_value_t object, const char *key, size_t key_len, ant_value_t *out);
    bool Ant_Embed_Delete(ant_t *js, ant_value_t object, const char *key, size_t key_len, ant_value_t *out);

    bool Ant_Embed_GetValue(ant_t *js, ant_value_t object, ant_value_t key, ant_value_t *out);
    bool Ant_Embed_SetValue(ant_t *js, ant_value_t object, ant_value_t key, ant_value_t value, ant_value_t *out);
    bool Ant_Embed_HasValue(ant_t *js, ant_value_t object, ant_value_t key, ant_value_t *out);
    bool Ant_Embed_DeleteValue(ant_t *js, ant_value_t object, ant_value_t key, ant_value_t *out);
    bool Ant_Embed_GetIndex(ant_t *js, ant_value_t object, uint32_t index, ant_value_t *out);
    bool Ant_Embed_SetIndex(ant_t *js, ant_value_t object, uint32_t index, ant_value_t value, ant_value_t *out);
    bool Ant_Embed_Keys(ant_t *js, ant_value_t object, ant_value_t *out);

    size_t Ant_Embed_ArrayLength(ant_t *js, ant_value_t array);
    void Ant_Embed_ArrayPush(ant_t *js, ant_value_t array, ant_value_t value);

    bool Ant_Embed_Eval(ant_t *js, const char *source, size_t len, ant_value_t *out);
    bool Ant_Embed_EvalModule(ant_t *js, const char *name, size_t name_len, const char *source, size_t len, ant_value_t *out);
    bool Ant_Embed_Import(ant_t *js, const char *specifier, size_t len, ant_value_t *out);
    bool Ant_Embed_Construct(ant_t *js, ant_value_t constructor, const ant_value_t *args, size_t nargs, ant_value_t *out);

    bool Ant_Embed_Call(
      ant_t *js, ant_value_t function, ant_value_t this_value,
      const ant_value_t *args, size_t nargs, ant_value_t *out
    );

    bool Ant_Embed_RegisterModule(ant_t *js, const char *specifier, size_t specifier_len, const char *source, size_t len);
    void Ant_Embed_SetModuleLoader(ant_t *js, ant_embed_resolve_fn resolve, ant_embed_load_fn load, void *data);
    void Ant_Embed_SetUncaughtHandler(ant_t *js, ant_embed_uncaught_fn handler, void *data);

    void Ant_Embed_ResolvePromise(ant_t *js, ant_value_t promise, ant_value_t value);
    void Ant_Embed_RejectPromise(ant_t *js, ant_value_t promise, ant_value_t value);
    ant_embed_promise_state_t Ant_Embed_PromiseState(ant_t *js, ant_value_t promise, ant_value_t *out);
    ant_value_t Ant_Embed_PromiseException(ant_t *js, ant_value_t promise);
    bool Ant_Embed_Await(ant_t *js, ant_value_t value, ant_value_t *out);

    void Ant_Embed_RunMicrotasks(ant_t *js);
    void Ant_Embed_RunLoop(ant_t *js);
    bool Ant_Embed_Poll(ant_t *js);

    ant_embed_handle_t Ant_Embed_Retain(ant_t *js, ant_value_t value);
    ant_value_t Ant_Embed_HandleValue(ant_t *js, ant_embed_handle_t handle);
    void Ant_Embed_Release(ant_t *js, ant_embed_handle_t handle);
  ]])
end

local function manifest_shared(dir)
  local file = io.open(dir .. "/lib/libant.json", "rb")
  if not file then return nil end

  local text = file:read("*a")
  file:close()

  local shared = text:match('"shared"%s*:%s*"([^"]+)"')
  return shared and (shared:gsub("\\(.)", "%1"))
end

local function load_library()
  local dir = os.getenv("ANT_EMBED_DIR")
  if not dir or dir == "" then return ffi.load("ant") end

  dir = dir:gsub("/+$", "")
  local shared = manifest_shared(dir) or ("lib/libant." .. (ffi.os == "OSX" and "dylib" or "so"))
  return ffi.load(dir .. "/" .. shared)
end

local C = load_library()

local istype = ffi.istype
local cast = ffi.cast
local unpack = unpack
local select = select
local type = type
local pcall = pcall
local tonumber = tonumber
local tostring = tostring
local setmetatable = setmetatable
local getmetatable = getmetatable

local value_t = ffi.typeof("struct { uint64_t _raw; uint32_t _handle; uint32_t _iso; uint32_t _state; }")
local values_t = ffi.typeof("ant_value_t[?]")
local uintptr_t = ffi.typeof("uintptr_t")
local void_ptr_t = ffi.typeof("void *")

local UNDEFINED = C.Ant_Embed_Undefined()
local NULL = C.Ant_Embed_Null()
local TRUE = C.Ant_Embed_FromBoolean(true)
local FALSE = C.Ant_Embed_FromBoolean(false)

local T_UNDEFINED, T_NULL, T_BOOLEAN, T_NUMBER, T_STRING, T_SYMBOL, T_OBJECT, T_FUNCTION = 0, 1, 2, 3, 5, 6, 7, 8
local P_PENDING, P_FULFILLED, P_REJECTED = 1, 2, 3
local MAX_DEPTH = 128
local BARE = 1
local INTERRUPTIBLE = 2
local WEB = 4

local TYPE_NAMES = {
  [0] = "undefined", "null", "boolean", "number", "bigint", "string", "symbol", "object", "function",
}

local ERROR_KINDS = { error = 0, type = 1, syntax = 2, reference = 3, range = 4 }

local isolates = {}
local entries = {}
local next_isolate = 0
local next_entry = 0
local external_tag = ffi.new("char[1]")

local null = setmetatable({}, { __tostring = function() return "null" end })
local undefined = setmetatable({}, { __tostring = function() return "undefined" end })

local Array = {}
local Object = {}

local Error = {}
Error.__index = Error

function Error.__tostring(self)
  return tostring(self.message)
end

function Error:is_thrown()
  return self.value ~= nil
end

function Error:is_interrupt()
  return self.interrupt == true
end

function Error:is_heap_limit()
  return self.heap_limit == true
end

local function new_error(message, kind, value)
  return setmetatable({ message = message, kind = kind, value = value }, Error)
end

local function fail(message)
  error(new_error(message, "error"), 0)
end

local function is_error(candidate)
  return type(candidate) == "table" and getmetatable(candidate) == Error
end

local function type_of(raw)
  return tonumber(C.Ant_Embed_TypeOf(raw))
end

local function drain(S)
  local pending, ptr = S._pending, S._ptr
  while S._npending > 0 do
    local n = S._npending
    local handle = pending[n]
    pending[n] = nil
    S._npending = n - 1
    C.Ant_Embed_Release(ptr, handle)
  end
end

local function keep(S, raw)
  local handle = C.Ant_Embed_Retain(S._ptr, raw)
  if handle ~= 0 then
    local n = S._ntemps + 1
    S._temps[n] = handle
    S._ntemps = n
  end
  return raw
end

local function unwind(S, mark)
  local temps, ptr = S._temps, S._ptr
  for i = S._ntemps, mark + 1, -1 do
    C.Ant_Embed_Release(ptr, temps[i])
    temps[i] = nil
  end
  if S._ntemps > mark then S._ntemps = mark end
end

local function wrap(S, raw)
  return value_t(raw, C.Ant_Embed_Retain(S._ptr, raw), S._id, 0)
end

local function open(S)
  if not S._ptr then fail("isolate is closed") end
  drain(S)
  return S._ptr
end

local function enter(v)
  if v._state ~= 0 then fail("value was released") end
  local S = isolates[v._iso]
  if not S then fail("isolate is closed") end
  drain(S)
  local mark = S._ntemps
  return S, keep(S, v._raw), mark
end

local function string_of(S, raw)
  local data = C.Ant_Embed_StringData(S._ptr, raw, S._len)
  if data == nil then return nil end
  return ffi.string(data, S._len[0])
end

local function describe(S, raw)
  local mark = S._ntemps
  local text
  if C.Ant_Embed_ToString(S._ptr, raw, S._out) then
    text = string_of(S, keep(S, S._out[0]))
  end
  unwind(S, mark)
  return text or "uncaught exception"
end

local function throw(S, thrown)
  local problem = new_error(describe(S, thrown._raw), nil, thrown)
  if C.Ant_Embed_IsInterrupt(thrown._raw) then
    problem.interrupt = true
    if C.Ant_Embed_Get(S._ptr, thrown._raw, "code", 4, S._out) and string_of(S, S._out[0]) == "ERR_HEAP_LIMIT_EXCEEDED" then
      problem.heap_limit = true
    end
  end
  error(problem, 0)
end

local function finish(S, ok, mark)
  local result = wrap(S, S._out[0])
  unwind(S, mark)
  if ok then return result end
  throw(S, result)
end

local function settle(S, ok, mark)
  if ok then
    unwind(S, mark)
    return
  end
  local thrown = wrap(S, S._out[0])
  unwind(S, mark)
  throw(S, thrown)
end

local function truth(S, ok, mark)
  if ok then
    local result = C.Ant_Embed_ToBoolean(S._ptr, S._out[0])
    unwind(S, mark)
    return result
  end
  local thrown = wrap(S, S._out[0])
  unwind(S, mark)
  throw(S, thrown)
end

local to_raw
local on_call, on_finalize, on_resolve, on_load, on_uncaught

local function make_entry(S, entry)
  next_entry = next_entry + 1
  entry.owner = S
  entries[next_entry] = entry
  return cast(void_ptr_t, next_entry)
end

local function entry_of(data)
  return entries[tonumber(cast(uintptr_t, data))]
end

local function make_function(S, name, arity, fn)
  if type(fn) ~= "function" then fail("host function must be a Lua function") end
  local data = make_entry(S, { fn = fn })
  local raw = C.Ant_Embed_CreateFunction(S._ptr, name, #name, arity, on_call, data, on_finalize)
  if type_of(raw) ~= T_FUNCTION then fail("could not create a host function") end
  return raw
end

local function table_to_raw(S, source, depth, shape)
  if depth > MAX_DEPTH then fail("table is nested too deeply or is cyclic") end

  local length = #source
  if not shape then
    local marker = getmetatable(source)
    if marker == Array then
      shape = "array"
    elseif marker == Object or length == 0 then
      shape = "object"
    else
      local count = 0
      for _ in pairs(source) do count = count + 1 end
      shape = count == length and "array" or "object"
    end
  end

  local ptr = S._ptr
  if shape == "array" then
    local array = keep(S, C.Ant_Embed_CreateArray(ptr))
    for i = 1, length do
      local mark = S._ntemps
      C.Ant_Embed_ArrayPush(ptr, array, to_raw(S, source[i], depth + 1))
      unwind(S, mark)
    end
    return array
  end

  local object = keep(S, C.Ant_Embed_CreateObject(ptr))
  for key, item in pairs(source) do
    local kind = type(key)
    if kind == "number" then
      key = tostring(key)
    elseif kind ~= "string" then
      fail("cannot use a " .. kind .. " as a property key")
    end
    local mark = S._ntemps
    C.Ant_Embed_Set(ptr, object, key, #key, to_raw(S, item, depth + 1), nil)
    unwind(S, mark)
  end
  return object
end

to_raw = function(S, source, depth)
  local kind = type(source)
  if kind == "nil" then return UNDEFINED end
  if kind == "boolean" then return source and TRUE or FALSE end
  if kind == "number" then return C.Ant_Embed_FromNumber(source) end
  if kind == "string" then return keep(S, C.Ant_Embed_CreateString(S._ptr, source, #source)) end

  if kind == "cdata" then
    if not istype(value_t, source) then fail("cannot convert cdata to a JavaScript value") end
    if source._state ~= 0 then fail("value was released") end
    if source._iso ~= S._id then
      fail(isolates[source._iso] and "value belongs to another isolate" or "isolate is closed")
    end
    return keep(S, source._raw)
  end

  if kind == "table" then
    if source == null then return NULL end
    if source == undefined then return UNDEFINED end
    return table_to_raw(S, source, depth)
  end

  if kind == "function" then return keep(S, make_function(S, "", 0, source)) end
  fail("cannot convert a " .. kind .. " to a JavaScript value")
end

local function convert(S, mark, source)
  local ok, raw = pcall(to_raw, S, source, 0)
  if ok then return raw end
  unwind(S, mark)
  error(raw, 0)
end

local function fill_arguments(S, argv, count, ...)
  for i = 1, count do
    argv[i - 1] = to_raw(S, (select(i, ...)), 0)
  end
end

local function convert_arguments(S, mark, ...)
  local count = select("#", ...)
  if count == 0 then return nil, 0 end

  local argv = values_t(count)
  local ok, problem = pcall(fill_arguments, S, argv, count, ...)
  if ok then return argv, count end

  unwind(S, mark)
  error(problem, 0)
end

local function property_key(S, mark, source)
  local raw = convert(S, mark, source)
  local kind = type_of(raw)
  if kind == T_STRING or kind == T_SYMBOL then return raw end

  if C.Ant_Embed_ToString(S._ptr, raw, S._out) then return keep(S, S._out[0]) end

  local thrown = wrap(S, S._out[0])
  unwind(S, mark)
  throw(S, thrown)
end

local function invoke(S, callee, this, mark, ...)
  local argv, count = convert_arguments(S, mark, ...)
  local ok = C.Ant_Embed_Call(S._ptr, callee, this, argv, count, S._out)
  return finish(S, ok, mark)
end

local function raise(S, top)
  local thrown = wrap(S, S._out[0])
  unwind(S, top)
  throw(S, thrown)
end

local function lua_of(S, raw, depth, top)
  local kind = type_of(raw)
  if kind == T_UNDEFINED then return nil end
  if kind == T_NULL then return null end
  if kind == T_BOOLEAN then return C.Ant_Embed_ToBoolean(S._ptr, raw) end
  if kind == T_NUMBER then return C.Ant_Embed_AsNumber(raw) end
  if kind == T_STRING then return string_of(S, raw) end
  if kind ~= T_OBJECT or C.Ant_Embed_IsPromise(raw) then return wrap(S, raw) end

  if depth > MAX_DEPTH then
    unwind(S, top)
    fail("value is nested too deeply or is cyclic")
  end

  local ptr, out = S._ptr, S._out
  local result = {}

  if C.Ant_Embed_IsArray(raw) then
    local length = tonumber(C.Ant_Embed_ArrayLength(ptr, raw))
    for i = 0, length - 1 do
      local mark = S._ntemps
      if not C.Ant_Embed_GetIndex(ptr, raw, i, out) then raise(S, top) end
      result[i + 1] = lua_of(S, keep(S, out[0]), depth + 1, top)
      unwind(S, mark)
    end
    return result
  end

  if not C.Ant_Embed_Keys(ptr, raw, out) then raise(S, top) end
  local keys = keep(S, out[0])
  local length = tonumber(C.Ant_Embed_ArrayLength(ptr, keys))

  for i = 0, length - 1 do
    local mark = S._ntemps
    if not C.Ant_Embed_GetIndex(ptr, keys, i, out) then raise(S, top) end
    local key = keep(S, out[0])
    local name = string_of(S, key)
    if not C.Ant_Embed_GetValue(ptr, raw, key, out) then raise(S, top) end
    result[name] = lua_of(S, keep(S, out[0]), depth + 1, top)
    unwind(S, mark)
  end
  return result
end

local function error_to_raw(S, problem)
  local kind, message = 0, nil

  if is_error(problem) then
    local thrown = problem.value
    if type(thrown) == "cdata" and istype(value_t, thrown) and thrown._state == 0 and thrown._iso == S._id then
      return thrown._raw
    end
    kind = ERROR_KINDS[problem.kind] or 0
    message = tostring(problem.message)
  else
    local ok, text = pcall(tostring, problem)
    message = ok and type(text) == "string" and text or "host function failed"
  end

  return keep(S, C.Ant_Embed_CreateError(S._ptr, kind, message, #message))
end

local function guarded(S, result, run, first, second)
  local mark = S._ntemps
  S._depth = S._depth + 1

  local ok, value = pcall(run, S, first, second)
  if not ok then
    local converted, raw = pcall(error_to_raw, S, value)
    value = converted and raw or UNDEFINED
  end

  result[0] = value
  unwind(S, mark)
  S._depth = S._depth - 1
  return ok
end

local function run_function(S, entry, call)
  drain(S)

  local count = tonumber(call.nargs)
  local args = {}
  for i = 1, count do
    args[i] = wrap(S, call.args[i - 1])
  end

  local new_target = call.new_target
  local info = {
    js = S,
    this = wrap(S, call.this_value),
    new_target = wrap(S, new_target),
    is_construct = type_of(new_target) ~= T_UNDEFINED,
    nargs = count,
    args = args,
  }

  return to_raw(S, entry.fn(info, unpack(args, 1, count)), 0)
end

local function run_resolve(S, specifier, referrer)
  drain(S)
  local resolve = S._loader and S._loader.resolve
  if not resolve then return UNDEFINED end

  local from = referrer ~= nil and ffi.string(referrer) or ""
  return to_raw(S, resolve(ffi.string(specifier), from), 0)
end

local function run_load(S, key)
  drain(S)
  local name = ffi.string(key)
  local load = S._loader and S._loader.load
  if not load then fail("Cannot load '" .. name .. "'") end
  return to_raw(S, load(name), 0)
end

local function dispatch_function(call, result)
  local entry = entry_of(call.data)
  local S = entry and entry.owner
  if not S or not S._ptr then
    result[0] = UNDEFINED
    return true
  end
  return guarded(S, result, run_function, entry, call)
end

local function dispatch_loader(run, data, result, first, second)
  local S = isolates[tonumber(cast(uintptr_t, data))]
  if not S or not S._ptr then
    result[0] = UNDEFINED
    return run == run_resolve
  end
  return guarded(S, result, run, first, second)
end

local function dispatch_uncaught(data, promise, reason)
  local S = isolates[tonumber(cast(uintptr_t, data))]
  local handler = S and S._ptr and S._uncaught
  if not handler then return end

  drain(S)
  local mark = S._ntemps
  S._depth = S._depth + 1
  pcall(handler, type_of(promise) ~= T_UNDEFINED and wrap(S, promise) or nil, wrap(S, reason))
  unwind(S, mark)
  S._depth = S._depth - 1
end

local function drop_entry(data)
  entries[tonumber(cast(uintptr_t, data))] = nil
end

on_call = cast("ant_embed_function_fn", function(_, call, result)
  local ok, returned = pcall(dispatch_function, call, result)
  return ok and returned
end)

on_resolve = cast("ant_embed_resolve_fn", function(_, specifier, referrer, data, result)
  local ok, returned = pcall(dispatch_loader, run_resolve, data, result, specifier, referrer)
  return ok and returned
end)

on_load = cast("ant_embed_load_fn", function(_, key, data, result)
  local ok, returned = pcall(dispatch_loader, run_load, data, result, key)
  return ok and returned
end)

on_uncaught = cast("ant_embed_uncaught_fn", function(_, promise, reason, data)
  pcall(dispatch_uncaught, data, promise, reason)
end)

on_finalize = cast("ant_embed_finalize_fn", function(data)
  pcall(drop_entry, data)
end)

local Value = {}
local value_meta = { __index = Value }

function Value:raw()
  return self._raw
end

function Value:isolate()
  return isolates[self._iso]
end

function Value:is_alive()
  return self._state == 0 and isolates[self._iso] ~= nil
end

function Value:release()
  if self._state ~= 0 then return end
  self._state = 1

  local handle = self._handle
  self._handle = 0
  if handle == 0 then return end

  local S = isolates[self._iso]
  if not S then return end

  local n = S._npending + 1
  S._pending[n] = handle
  S._npending = n
end

function value_meta.__gc(self)
  local handle = self._handle
  if handle == 0 then return end

  local S = isolates[self._iso]
  if not S then return end

  local n = S._npending + 1
  S._pending[n] = handle
  S._npending = n
end

local function live(v)
  if v._state ~= 0 then fail("value was released") end
  if not isolates[v._iso] then fail("isolate is closed") end
  return v._raw
end

function Value:type()
  return TYPE_NAMES[type_of(live(self))]
end

function Value:is_undefined()
  return type_of(live(self)) == T_UNDEFINED
end

function Value:is_null()
  return type_of(live(self)) == T_NULL
end

function Value:is_nullish()
  return type_of(live(self)) <= T_NULL
end

function Value:is_boolean()
  return type_of(live(self)) == T_BOOLEAN
end

function Value:is_number()
  return type_of(live(self)) == T_NUMBER
end

function Value:is_string()
  return type_of(live(self)) == T_STRING
end

function Value:is_object()
  return type_of(live(self)) == T_OBJECT
end

function Value:is_function()
  return type_of(live(self)) == T_FUNCTION
end

function Value:is_array()
  return C.Ant_Embed_IsArray(live(self))
end

function Value:is_promise()
  return C.Ant_Embed_IsPromise(live(self))
end

function Value:is_error()
  return C.Ant_Embed_IsError(live(self))
end

function Value:is_proxy()
  return C.Ant_Embed_IsProxy(live(self))
end

function Value:truthy()
  local S, raw, mark = enter(self)
  local result = C.Ant_Embed_ToBoolean(S._ptr, raw)
  unwind(S, mark)
  return result
end

function Value:boolean()
  local raw = live(self)
  if type_of(raw) ~= T_BOOLEAN then return nil end
  return raw == TRUE
end

function Value:number()
  local raw = live(self)
  if type_of(raw) ~= T_NUMBER then return nil end
  return C.Ant_Embed_AsNumber(raw)
end

function Value:string()
  local S, raw, mark = enter(self)
  local text = string_of(S, raw)
  unwind(S, mark)
  return text
end

function Value:to_number()
  local S, raw, mark = enter(self)
  local ok = C.Ant_Embed_ToNumber(S._ptr, raw, S._number, S._out)
  if not ok then return settle(S, ok, mark) end
  unwind(S, mark)
  return S._number[0]
end

local function coerce(S, raw, mark, convert_fn)
  if not convert_fn(S._ptr, raw, S._out) then return settle(S, false, mark) end
  local text = string_of(S, keep(S, S._out[0]))
  unwind(S, mark)
  return text
end

function Value:to_string()
  local S, raw, mark = enter(self)
  return coerce(S, raw, mark, C.Ant_Embed_ToString)
end

function Value:inspect()
  local S, raw, mark = enter(self)
  return coerce(S, raw, mark, C.Ant_Embed_Inspect)
end

function Value:to_lua()
  local S, raw, mark = enter(self)
  local result = lua_of(S, raw, 0, mark)
  unwind(S, mark)
  return result
end

local function is_index(key)
  return key >= 0 and key < 4294967296 and key % 1 == 0
end

local function check_key(key)
  if key == nil then fail("property key is nil") end
  return type(key)
end

function Value:get(key)
  local kind = check_key(key)
  local S, raw, mark = enter(self)
  local ok

  if kind == "string" then
    ok = C.Ant_Embed_Get(S._ptr, raw, key, #key, S._out)
  elseif kind == "number" and is_index(key) then
    ok = C.Ant_Embed_GetIndex(S._ptr, raw, key, S._out)
  else
    ok = C.Ant_Embed_GetValue(S._ptr, raw, property_key(S, mark, key), S._out)
  end

  return finish(S, ok, mark)
end

function Value:set(key, value)
  local kind = check_key(key)
  local S, raw, mark = enter(self)
  local item = convert(S, mark, value)
  local ok

  if kind == "string" then
    ok = C.Ant_Embed_Set(S._ptr, raw, key, #key, item, S._out)
  elseif kind == "number" and is_index(key) then
    ok = C.Ant_Embed_SetIndex(S._ptr, raw, key, item, S._out)
  else
    ok = C.Ant_Embed_SetValue(S._ptr, raw, property_key(S, mark, key), item, S._out)
  end

  return settle(S, ok, mark)
end

function Value:has(key)
  local kind = check_key(key)
  local S, raw, mark = enter(self)
  local ok

  if kind == "string" then
    ok = C.Ant_Embed_Has(S._ptr, raw, key, #key, S._out)
  else
    ok = C.Ant_Embed_HasValue(S._ptr, raw, property_key(S, mark, key), S._out)
  end

  return truth(S, ok, mark)
end

function Value:delete(key)
  local kind = check_key(key)
  local S, raw, mark = enter(self)
  local ok

  if kind == "string" then
    ok = C.Ant_Embed_Delete(S._ptr, raw, key, #key, S._out)
  else
    ok = C.Ant_Embed_DeleteValue(S._ptr, raw, property_key(S, mark, key), S._out)
  end

  return truth(S, ok, mark)
end

function Value:keys()
  local S, raw, mark = enter(self)
  local ptr, out = S._ptr, S._out
  if not C.Ant_Embed_Keys(ptr, raw, out) then return settle(S, false, mark) end

  local keys = keep(S, out[0])
  local length = tonumber(C.Ant_Embed_ArrayLength(ptr, keys))
  local names = {}

  for i = 0, length - 1 do
    local inner = S._ntemps
    if not C.Ant_Embed_GetIndex(ptr, keys, i, out) then return settle(S, false, mark) end
    names[i + 1] = string_of(S, keep(S, out[0]))
    unwind(S, inner)
  end

  unwind(S, mark)
  return names
end

function Value:len()
  local S, raw, mark = enter(self)
  local length = tonumber(C.Ant_Embed_ArrayLength(S._ptr, raw))
  unwind(S, mark)
  return length
end

function Value:push(...)
  local S, raw, mark = enter(self)
  if not C.Ant_Embed_IsArray(raw) then
    unwind(S, mark)
    fail("value is not an array")
  end

  for i = 1, select("#", ...) do
    local inner = S._ntemps
    C.Ant_Embed_ArrayPush(S._ptr, raw, convert(S, mark, (select(i, ...))))
    unwind(S, inner)
  end

  unwind(S, mark)
  return self
end

function Value:items()
  local S, raw, mark = enter(self)
  local ptr, out = S._ptr, S._out
  local length = tonumber(C.Ant_Embed_ArrayLength(ptr, raw))
  local items = {}

  for i = 0, length - 1 do
    if not C.Ant_Embed_GetIndex(ptr, raw, i, out) then return settle(S, false, mark) end
    items[i + 1] = wrap(S, out[0])
  end

  unwind(S, mark)
  return items
end

function Value:call(this, ...)
  local S, raw, mark = enter(self)
  local receiver = convert(S, mark, this)
  local result = invoke(S, raw, receiver, mark, ...)
  return result
end

function Value:call_method(name, ...)
  if type(name) ~= "string" then fail("method name must be a string") end
  local S, raw, mark = enter(self)
  if not C.Ant_Embed_Get(S._ptr, raw, name, #name, S._out) then return settle(S, false, mark) end

  local method = keep(S, S._out[0])
  local result = invoke(S, method, raw, mark, ...)
  return result
end

function Value:construct(...)
  local S, raw, mark = enter(self)
  local argv, count = convert_arguments(S, mark, ...)
  local ok = C.Ant_Embed_Construct(S._ptr, raw, argv, count, S._out)
  return finish(S, ok, mark)
end

function Value:strict_equals(other)
  local S, raw, mark = enter(self)
  local result = C.Ant_Embed_StrictEquals(S._ptr, raw, convert(S, mark, other))
  unwind(S, mark)
  return result
end

function Value:external()
  local data = C.Ant_Embed_ExternalData(live(self), external_tag)
  if data == nil then return nil end

  local entry = entry_of(data)
  return entry and entry.data
end

local function settle_promise(self, value, apply)
  local S, raw, mark = enter(self)
  if not C.Ant_Embed_IsPromise(raw) then
    unwind(S, mark)
    fail("value is not a promise")
  end

  apply(S._ptr, raw, convert(S, mark, value))
  unwind(S, mark)
end

function Value:resolve(value)
  settle_promise(self, value, C.Ant_Embed_ResolvePromise)
end

function Value:reject(value)
  settle_promise(self, value, C.Ant_Embed_RejectPromise)
end

function Value:promise_state()
  local S, raw, mark = enter(self)
  if not C.Ant_Embed_IsPromise(raw) then
    unwind(S, mark)
    return nil
  end

  local state = tonumber(C.Ant_Embed_PromiseState(S._ptr, raw, S._out))
  local settled = state >= P_FULFILLED and wrap(S, S._out[0]) or nil
  unwind(S, mark)

  if state == P_PENDING then return "pending" end
  if state == P_FULFILLED then return "fulfilled", settled end
  if state == P_REJECTED then return "rejected", settled end
  return nil
end

function value_meta.__call(self, ...)
  local S, raw, mark = enter(self)
  local result = invoke(S, raw, UNDEFINED, mark, ...)
  return result
end

function value_meta.__len(self)
  return Value.len(self)
end

function value_meta.__eq(left, right)
  if not istype(value_t, left) or not istype(value_t, right) then return false end
  if left._state ~= 0 or right._state ~= 0 or left._iso ~= right._iso then return false end

  local S = isolates[left._iso]
  if not S then return false end
  return C.Ant_Embed_StrictEquals(S._ptr, left._raw, right._raw)
end

function value_meta.__tostring(self)
  if self._state ~= 0 then return "ant.value (released)" end
  if not isolates[self._iso] then return "ant.value (closed)" end

  local ok, text = pcall(Value.to_string, self)
  if ok and text then return text end

  ok, text = pcall(Value.inspect, self)
  return ok and text or "ant.value"
end

ffi.metatype(value_t, value_meta)

local Isolate = {}
Isolate.__index = Isolate

function Isolate.__tostring(self)
  return self._ptr and "ant.isolate" or "ant.isolate (closed)"
end

function Isolate:is_closed()
  return self._ptr == nil
end

function Isolate:is_interruptible()
  return self._interruptible
end

function Isolate:pointer()
  return self._ptr
end

function Isolate:interrupt()
  local ptr = self._ptr
  if ptr then C.Ant_Embed_Interrupt(ptr) end
end

function Isolate:clear_interrupt()
  C.Ant_Embed_ClearInterrupt(open(self))
end

function Isolate:close()
  local ptr = self._ptr
  if not ptr then return end
  if self._depth > 0 then fail("cannot close an isolate from inside one of its callbacks") end

  drain(self)
  unwind(self, 0)
  C.Ant_Embed_Destroy(ptr)

  isolates[self._id] = nil
  self._ptr = nil
  self._loader = nil
  self._uncaught = nil
  self._argv = nil
  self._pending = {}
  self._npending = 0
end

function Isolate:global()
  local ptr = open(self)
  return wrap(self, C.Ant_Embed_Global(ptr))
end

function Isolate:undefined()
  open(self)
  return wrap(self, UNDEFINED)
end

function Isolate:null()
  open(self)
  return wrap(self, NULL)
end

function Isolate:value(source)
  open(self)
  local mark = self._ntemps
  local result = wrap(self, convert(self, mark, source))
  unwind(self, mark)
  return result
end

function Isolate:boolean(source)
  open(self)
  return wrap(self, source and TRUE or FALSE)
end

function Isolate:number(source)
  if type(source) ~= "number" then fail("number expected") end
  open(self)
  return wrap(self, C.Ant_Embed_FromNumber(source))
end

function Isolate:string(source)
  if type(source) ~= "string" then fail("string expected") end
  local ptr = open(self)
  return wrap(self, C.Ant_Embed_CreateString(ptr, source, #source))
end

local function shaped(S, source, shape)
  if source ~= nil and type(source) ~= "table" then fail("table expected") end
  open(S)

  local mark = S._ntemps
  local ok, raw = pcall(table_to_raw, S, source or {}, 0, shape)
  if not ok then
    unwind(S, mark)
    error(raw, 0)
  end

  local result = wrap(S, raw)
  unwind(S, mark)
  return result
end

function Isolate:object(source)
  return shaped(self, source, "object")
end

function Isolate:array(source)
  return shaped(self, source, "array")
end

function Isolate:promise()
  local ptr = open(self)
  return wrap(self, C.Ant_Embed_CreatePromise(ptr))
end

function Isolate:error(message, kind)
  local code = ERROR_KINDS[kind or "error"]
  if not code then fail("unknown error kind '" .. tostring(kind) .. "'") end

  message = tostring(message)
  local ptr = open(self)
  return wrap(self, C.Ant_Embed_CreateError(ptr, code, message, #message))
end

function Isolate:func(name, arity, fn)
  if type(name) == "function" then
    name, arity, fn = "", 0, name
  elseif type(arity) == "function" then
    arity, fn = 0, arity
  end
  if type(name) ~= "string" then fail("function name must be a string") end
  if type(arity) ~= "number" then fail("function arity must be a number") end

  open(self)
  return wrap(self, make_function(self, name, arity, fn))
end

function Isolate:external(data)
  local ptr = open(self)
  local raw = C.Ant_Embed_CreateExternal(ptr, external_tag, make_entry(self, { data = data }), on_finalize)
  if type_of(raw) ~= T_OBJECT then fail("could not create an external") end
  return wrap(self, raw)
end

function Isolate:eval(source)
  if type(source) ~= "string" then fail("source must be a string") end
  local ptr = open(self)
  local mark = self._ntemps
  local ok = C.Ant_Embed_Eval(ptr, source, #source, self._out)
  return finish(self, ok, mark)
end

function Isolate:eval_module(name, source)
  if type(name) ~= "string" then fail("module name must be a string") end
  if type(source) ~= "string" then fail("source must be a string") end
  local ptr = open(self)
  local mark = self._ntemps
  local ok = C.Ant_Embed_EvalModule(ptr, name, #name, source, #source, self._out)
  return finish(self, ok, mark)
end

function Isolate:import(specifier)
  if type(specifier) ~= "string" then fail("specifier must be a string") end
  local ptr = open(self)
  local mark = self._ntemps
  local ok = C.Ant_Embed_Import(ptr, specifier, #specifier, self._out)
  return finish(self, ok, mark)
end

function Isolate:register_module(specifier, source)
  if type(specifier) ~= "string" then fail("specifier must be a string") end
  if type(source) ~= "string" then fail("source must be a string") end
  local ptr = open(self)
  if not C.Ant_Embed_RegisterModule(ptr, specifier, #specifier, source, #source) then
    fail("could not register module '" .. specifier .. "'")
  end
end

function Isolate:set_module_loader(loader)
  if loader ~= nil and type(loader) ~= "table" then fail("module loader must be a table") end
  local ptr = open(self)
  self._loader = loader

  if loader then
    C.Ant_Embed_SetModuleLoader(ptr, on_resolve, on_load, cast(void_ptr_t, self._id))
  else
    C.Ant_Embed_SetModuleLoader(ptr, nil, nil, nil)
  end
end

function Isolate:set_uncaught_handler(handler)
  if handler ~= nil and type(handler) ~= "function" then fail("uncaught handler must be a function") end
  local ptr = open(self)
  self._uncaught = handler

  if handler then
    C.Ant_Embed_SetUncaughtHandler(ptr, on_uncaught, cast(void_ptr_t, self._id))
  else
    C.Ant_Embed_SetUncaughtHandler(ptr, nil, nil)
  end
end

function Isolate:wait(value)
  local ptr = open(self)
  local mark = self._ntemps
  local ok = C.Ant_Embed_Await(ptr, convert(self, mark, value), self._out)
  return finish(self, ok, mark)
end

function Isolate:run_microtasks()
  C.Ant_Embed_RunMicrotasks(open(self))
end

function Isolate:run_loop()
  C.Ant_Embed_RunLoop(open(self))
end

function Isolate:poll()
  return C.Ant_Embed_Poll(open(self))
end

function Isolate:collect_garbage()
  C.Ant_Embed_CollectGarbage(open(self))
end

local function create(options)
  if options ~= nil and type(options) ~= "table" then fail("options must be a table") end
  options = options or {}

  local raw_options = ffi.new("ant_embed_options_t")
  local anchors

  local interruptible = options.interruptible and true or false
  raw_options.flags = (options.bare and BARE or 0) + (options.web and WEB or 0) + (interruptible and INTERRUPTIBLE or 0)
  if options.stack_limit then raw_options.stack_limit = options.stack_limit end
  if options.heap_limit then raw_options.heap_limit = options.heap_limit end

  if options.args and #options.args > 0 then
    local count = #options.args
    local argv = ffi.new("char *[?]", count + 1)
    anchors = { argv }

    for i = 1, count do
      local text = tostring(options.args[i])
      local buffer = ffi.new("char[?]", #text + 1)
      ffi.copy(buffer, text, #text)
      anchors[i + 1] = buffer
      argv[i - 1] = buffer
    end

    raw_options.argc = count
    raw_options.argv = argv
  end

  local ptr = C.Ant_Embed_Create(raw_options)
  if ptr == nil then fail("could not create an isolate; it must be created on the thread's own C stack") end

  next_isolate = next_isolate + 1
  local S = setmetatable({
    _id = next_isolate,
    _ptr = ptr,
    _out = values_t(1),
    _len = ffi.new("size_t[1]"),
    _number = ffi.new("double[1]"),
    _pending = {},
    _npending = 0,
    _temps = {},
    _ntemps = 0,
    _depth = 0,
    _interruptible = interruptible,
    _argv = anchors,
  }, Isolate)

  isolates[S._id] = S
  if options.loader then S:set_module_loader(options.loader) end
  return S
end

local ant = {
  null = null,
  undefined = undefined,
  Error = Error,
}

function ant.version()
  return ffi.string(C.Ant_Embed_Version())
end

function ant.new(options)
  return create(options)
end

function ant.bare(options)
  local merged = { bare = true }
  for key, item in pairs(options or {}) do
    if key ~= "bare" then merged[key] = item end
  end
  return create(merged)
end

function ant.web(options)
  local merged = { web = true }
  for key, item in pairs(options or {}) do
    if key ~= "web" then merged[key] = item end
  end
  return create(merged)
end

function ant.array(source)
  return setmetatable(source or {}, Array)
end

function ant.object(source)
  return setmetatable(source or {}, Object)
end

function ant.error(message, kind)
  kind = kind or "error"
  if not ERROR_KINDS[kind] then fail("unknown error kind '" .. tostring(kind) .. "'") end
  return new_error(tostring(message), kind)
end

function ant.type_error(message)
  return new_error(tostring(message), "type")
end

function ant.range_error(message)
  return new_error(tostring(message), "range")
end

function ant.throw(value)
  if not istype(value_t, value) then fail("ant.throw expects a JavaScript value") end
  local S, raw, mark = enter(value)
  local message = describe(S, raw)
  unwind(S, mark)
  return new_error(message, nil, value)
end

function ant.is_error(candidate)
  return is_error(candidate)
end

function ant.is_value(candidate)
  return type(candidate) == "cdata" and istype(value_t, candidate)
end

return ant
