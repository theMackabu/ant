#include "desktop.hh"

namespace desktop {

static const char kWireSource[] = {
#embed "../builtins/page/wire.js"
};

static const char kModuleSource[] = {
#embed "../builtins/desktop.js"
};

static const char kRendererSource[] = {
#embed "../builtins/page/bridge.js"
};

using ant::native::Call;
using ant::native::Roots;
using ant::native::Value;
using ant::native::expose;

static ant_t *runtime;
static ant_value_t native;

static std::string Text(ant_t *js, Value value) {
  return std::string(value.as_text(js).value_or(""));
}

static bool Flag(ant_t *js, Value object, const char *name) {
  return object.get(js, name).truthy(js);
}

static int64_t WindowArgument(const Call &call) {
  return static_cast<int64_t>(call.number(0).value_or(0));
}

template <size_t Count> static void Dispatch(ant_value_t (&args)[Count]) {
  ant_t *js = runtime;
  if (!js) return;
  Value dispatch = Value(native).get(js, "dispatch");
  if (!dispatch.is_callable()) return;
  Value result = sv_vm_call_explicit_this(js->vm, js, dispatch, Ant_Value_Undefined, args, Count);
  if (result.is_error()) fprintf(stderr, "desktop dispatch failed: %s\n", js_str(js, result));
}

static Value Native_CreateWindow(Call &call) {
  auto url = call.text(0);
  Value options = call[1];
  if (!url || !options.is_object()) return call.type_error("invalid BrowserWindow options");

  WindowConfig config;
  config.capabilities = Text(call.js, options.get(call.js, "capabilities"));
  config.preload = Text(call.js, options.get(call.js, "preload"));
  config.sandbox = Flag(call.js, options, "sandbox");
  config.integration = Flag(call.js, options, "integration");
  config.context_isolation = Flag(call.js, options, "contextIsolation");
  config.transparent = Flag(call.js, options, "transparent");

  int64_t window = OpenWindow(std::string(*url).c_str(), std::move(config));
  if (!window) return call.type_error("failed to create BrowserWindow");
  return Value::number(static_cast<double>(window));
}

static Value Native_Load(Call &call) {
  if (call.size() < 3) return call.type_error("invalid BrowserWindow load");
  const char *error = nullptr;
  if (!LoadWindow(WindowArgument(call), Text(call.js, call[1]), Text(call.js, call[2]), &error))
    return call.type_error(error ? error : "failed to load BrowserWindow");
  return Value::undefined();
}

static Value Native_Call(Call &call) {
  int64_t window = WindowArgument(call);
  std::string operation = Text(call.js, call[1]);
  Value argument = call[2];

  if (operation == "close") {
    CloseWindow(window);
    return Value::boolean(true);
  }
  if (operation == "getBounds") {
    double bounds[4];
    if (!AntDesktop_Window_Bounds(window, bounds)) return call.type_error("BrowserWindow is closed");
    Value result = call.object();
    result.set(call.js, "x", Value::number(bounds[0]));
    result.set(call.js, "y", Value::number(bounds[1]));
    result.set(call.js, "width", Value::number(bounds[2]));
    result.set(call.js, "height", Value::number(bounds[3]));
    return result;
  }

  bool flag = argument.as_boolean().value_or(false);
  if (AntDesktop_Window_Perform(window, operation.c_str(), Text(call.js, argument).c_str(), flag)) return Value::boolean(true);

  int x = static_cast<int>(argument.as_number().value_or(0));
  int y = static_cast<int>(call.number(3).value_or(0));
  bool result = false;
  if (!BrowserCommand(window, operation, x, y, &result)) return Value::boolean(false);
  return Value::boolean(operation == "isDevToolsOpened" ? result : true);
}

static Value Native_Send(Call &call) {
  const uint8_t *bytes;
  size_t size;
  auto query = call.number(1);
  if (call.size() < 3 || !query || !buffer_source_get_bytes(call.js, call[2], &bytes, &size))
    return call.type_error("invalid IPC message");
  return Value::boolean(SendIpc(WindowArgument(call), static_cast<int64_t>(*query), bytes, size));
}

static void Native_SetMenu(Call &call) {
  auto menu = call.text(0);
  AntDesktop_Menu_Set(menu ? std::string(*menu).c_str() : nullptr);
}

static Value Native_Path(Call &call) {
  auto name = call.text(0);
  if (!name) return Value::undefined();
  char *path = AntDesktop_App_Path(std::string(*name).c_str());
  return path ? call.string(Owned(path)) : Value::undefined();
}

static void Native_Quit(Call &) {
  Quit();
}

std::string RendererBridgeSource() {
  std::string source = "(bindings => {\n";
  source.append(kWireSource, sizeof(kWireSource));
  source.append("\n");
  source.append(kRendererSource, sizeof(kRendererSource));
  source.append("\nreturn createRendererBridge(bindings);\n})");
  return source;
}

static Value CreateBindings(ant_t *js) {
  Value names = ant::native::object(js);
  Value bindings = ant::native::object(js);
  Roots roots(js, names, bindings);

  names.set(js, "ant", ant::native::string(js, versions.ant));
  names.set(js, "desktop", ant::native::string(js, versions.desktop));
  names.set(js, "chrome", ant::native::string(js, versions.chrome));

  bindings.set(js, "versions", names);
  bindings.set(js, "resourcesPath", ant::native::string(js, Owned(AntDesktop_App_Path("resources"))));
  expose<Native_CreateWindow, "createWindow", 2>(js, bindings);
  expose<Native_Load, "load", 3>(js, bindings);
  expose<Native_Call, "call", 2>(js, bindings);
  expose<Native_Send, "send", 3>(js, bindings);
  expose<Native_SetMenu, "setMenu", 1>(js, bindings);
  expose<Native_Path, "path", 1>(js, bindings);
  expose<Native_Quit, "quit">(js, bindings);

  runtime = js;
  native = bindings;
  return bindings;
}

bool InstallModule(ant_t *js) {
  Value global = js_glob(js);
  versions.ant = Text(js, global.get(js, "Ant").get(js, "version"));

  Value process_versions = global.get(js, "process").get(js, "versions");
  if (process_versions.is_object()) {
    process_versions.set(js, "ant-desktop", ant::native::string(js, versions.desktop));
    process_versions.set(js, "chrome", ant::native::string(js, versions.chrome));
  }

  return ant::native::register_module<CreateBindings>(js, "ant:internal/desktop") &&
         Ant_Module_RegisterSource(js, "ant:desktop", kModuleSource, sizeof(kModuleSource));
}

void EmitWindowEvent(int64_t window, const char *type, const std::string &detail, int64_t code) {
  if (!runtime) return;
  ant_value_t args[] = {
    Ant_String_FromLiteral(runtime, "event"), Ant_Value_FromNumber(static_cast<double>(window)),
    js_mkstr(runtime, type, strlen(type)),    ant::native::string(runtime, detail),
    Ant_Value_FromNumber(static_cast<double>(code)),
  };
  Dispatch(args);
}

void EmitIpc(int64_t window, int64_t query, const void *data, size_t size) {
  ant_t *js = runtime;
  ArrayBufferData *buffer = js ? create_array_buffer_data(js, size) : nullptr;
  if (!buffer) return;
  if (size) memcpy(buffer->data, data, size);
  ant_value_t args[] = {
    Ant_String_FromLiteral(js, "ipc"),
    Ant_Value_FromNumber(static_cast<double>(window)),
    Ant_Value_FromNumber(static_cast<double>(query)),
    create_typed_array(js, TYPED_ARRAY_UINT8, buffer, 0, size, js->builtins.buffer_proto),
  };
  Dispatch(args);
}

void EmitLoad(int64_t window) {
  if (!runtime) return;
  ant_value_t args[] = {Ant_String_FromLiteral(runtime, "load"), Ant_Value_FromNumber(static_cast<double>(window))};
  Dispatch(args);
}

void EmitDestroyed(int64_t window) {
  if (!runtime) return;
  ant_value_t args[] = {Ant_String_FromLiteral(runtime, "destroyed"), Ant_Value_FromNumber(static_cast<double>(window))};
  Dispatch(args);
}

void EmitMenuClick(int64_t item) {
  if (!runtime) return;
  ant_value_t args[] = {Ant_String_FromLiteral(runtime, "menu"), Ant_Value_FromNumber(static_cast<double>(item))};
  Dispatch(args);
}

}
