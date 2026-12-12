# ant C++ embedding

A header-only C++20 wrapper (`include/ant.hpp`, namespace `ant`) over the stable Ant C embedding ABI
(`<ant/embed.h>`). It links against the prebuilt static dist (`lib/libant.a`, `include/ant/`,
`lib/cmake/ant/AntConfig.cmake`); nothing from the dist is copied into this package.

## Pointing at the dist

Set `ANT_EMBED_DIR` to the dist directory, either as a CMake cache variable or in the environment:

```sh
cmake -S . -B build -G Ninja -DANT_EMBED_DIR=/path/to/libant -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
./build/ant-cxx-example
```

Use the same compiler family that built `libant.a` (the archive contains C++ objects and needs the C++
runtime at link time). On macOS the package raises `-mmacosx-version-min` to the archive's
`ANT_DEPLOYMENT_TARGET` when `CMAKE_OSX_DEPLOYMENT_TARGET` is unset or lower.

## Consuming

With `add_subdirectory`:

```cmake
set(ANT_EMBED_DIR "/path/to/libant" CACHE PATH "")
add_subdirectory(third_party/ant/packages/embedding/cxx)
target_link_libraries(app PRIVATE ant::cxx)
```

The example and tests are only built when this is the top-level project or `ANT_CXX_BUILD_EXAMPLES=ON`.

Without it, add `include/` yourself and link the dist target:

```cmake
find_package(Ant CONFIG REQUIRED PATHS "${ANT_EMBED_DIR}/lib/cmake/ant" NO_DEFAULT_PATH)
target_include_directories(app PRIVATE third_party/ant/packages/embedding/cxx/include)
target_compile_features(app PRIVATE cxx_std_20)
target_link_libraries(app PRIVATE ant::ant)
```

## Usage

```cpp
#include <ant.hpp>
#include <cstdio>
#include <vector>

int main() {
  ant::Isolate isolate;

  int calls = 0;
  isolate.global().set("add", isolate.function("add", 2, [&calls](const ant::CallInfo &info) -> ant::Value {
    calls++;
    if (info.size() < 2) throw ant::Exception(info.isolate().error(ant::ErrorKind::Type, "two numbers"));
    return info.isolate().number(info[0].as_number() + info[1].as_number());
  }));

  try {
    ant::Value sum = isolate.eval("add(40, 2)");
    std::printf("%g\n", sum.as_number());

    ant::Value join = isolate.eval("((...parts) => parts.join('-'))");
    std::printf("%s\n", join("a", 1, true).to_string().c_str());

    isolate.eval("add(1)");
  } catch (const ant::Exception &error) {
    std::printf("thrown: %s\n", error.what());
  }

  std::vector<ant::Value> kept = {isolate.eval("({ answer: 42 })")};
  isolate.collect_garbage();
  std::printf("%g\n", kept[0]["answer"].as_number());
}
```

- `ant::Value` is always rooted: it owns a handle for its whole lifetime, so it is safe in containers,
  members and lambda captures. Numbers, booleans, `undefined` and `null` need no handle and cost nothing.
- Arguments to `call`, `operator()`, `construct`, `set`, `push`, `resolve` and `reject` accept an
  `ant::Value`, `bool`, any non-character arithmetic type (number), `nullptr` (null) or anything convertible
  to `std::string_view` (string). Use `isolate.value(x)` for the same conversion elsewhere.
- Every failing engine call throws `ant::Exception`; `value()` is the thrown JavaScript value and `what()` is
  the error's `message` (or its string conversion for non-Error values).
- Inside a host function, throw `ant::Exception(value)` to throw that value into JavaScript. Any other
  `std::exception` becomes a JavaScript `Error` carrying `what()`. No C++ exception crosses engine frames.
- `isolate.external(std::shared_ptr<T>)` / `isolate.make_external<T>(args...)` wrap a C++ object;
  `value.external_data<T>()` returns `T *` or `nullptr` when the value is not an external of that exact type.
- `ant::Options{.bare = true}` creates a sealed isolate without the node/host modules;
  `set_module_loader(resolve, load)` then decides what an import can reach. `resolve` returns a string key,
  an exports object, or an undefined value (`return {};`) for "not found"; `load` returns a source string or
  an exports object.
- An isolate never exits the process on an uncaught error: by default it is printed to stderr and the isolate
  keeps running. `set_uncaught_handler([](std::optional<ant::Value> promise, ant::Value reason) { ... })`
  routes it to the host instead. `promise` holds the rejected promise for an unhandled rejection and is
  `std::nullopt` for an exception thrown from a callback such as a timer; `reason` is the rejection or thrown
  value. The handler runs on the isolate's thread while the loop or microtasks run and may call back into the
  isolate; an exception it throws is caught and discarded. JavaScript handlers
  (`process.on('unhandledRejection')`, `onunhandledrejection`) take precedence when present.
  `clear_uncaught_handler()` removes it.

## Stopping a script

An isolate created with `Options::interruptible` set can be stopped from another thread. The option
makes compiled code poll a flag, which costs a little speed, so it is off by default; it combines with `bare`.

```cpp
ant::Options options;
options.interruptible = true;
ant::Isolate isolate(options);

isolate.clear_interrupt();
std::thread watchdog([handle = isolate.interrupt_handle()] {
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  handle.interrupt();
});

try {
  isolate.eval("for (;;) {}");
} catch (const ant::Exception &error) {
  if (!error.is_interrupt()) throw;
}

watchdog.join();
isolate.eval("1 + 1");
```

- `ant::InterruptHandle` is copyable and is the only part of the API that may be used from another thread.
  `interrupt()` returns `false` and does nothing once the isolate has been destroyed (or on a
  default-constructed handle), so a late watchdog is harmless.
- Running JavaScript unwinds at its next loop back-edge or call. `try`/`catch` cannot swallow the interrupt,
  and a host function that catches it from a nested call has it raised again when the function returns. The
  outermost call throws an `ant::Exception` whose `is_interrupt()` is true (`Value::is_interrupt()` does the
  same for a value); after that the isolate is usable again.
- An interrupt requested while nothing is running stays pending and stops the next script.
  `isolate.clear_interrupt()` drops a pending one: clear, start the watchdog, run, stop the watchdog.
- Only JavaScript is interrupted. A script blocked inside a host function keeps waiting until that function
  returns.
- On an isolate created without the option, `interrupt()` has no effect.

## Heap limit

`Options::heap_limit` caps the isolate's live heap in bytes: objects, arrays, strings and array buffer
contents. `0`, the default, means no limit, and the option does not need `interruptible`.

```cpp
ant::Options options;
options.heap_limit = std::size_t{64} << 20;
ant::Isolate isolate(options);

try {
  isolate.eval("const keep = []; for (;;) keep.push(new Array(1024).fill(0))");
} catch (const ant::Exception &error) {
  if (!error.is_heap_limit()) throw;
}

isolate.eval("1 + 1");
```

- A script that is still over the limit after a full collection unwinds like an interrupt: `try`/`catch`
  cannot swallow it and the outermost call throws an `ant::Exception` whose `is_interrupt()` and
  `is_heap_limit()` are both true (`Value::is_heap_limit()` does the same for a value). The thrown error's
  `code` is `ERR_HEAP_LIMIT_EXCEEDED`; after that the isolate is usable again.

## Rules

- **One thread.** An isolate, and every `ant::Value` and `ant::Exception` that came from it, must be used and
  destroyed on the thread that created the isolate; `ant::InterruptHandle` is the one exception. `ant::Isolate` is neither copyable nor movable (host
  functions and the module loader keep a pointer back to it); hold it in a `std::unique_ptr` if it has to
  change owners.
- **Finalizers must not call into the isolate.** A host callable is destroyed when its function object is
  garbage collected or when the isolate is destroyed; the same holds for the object behind an external. Their
  destructors must not evaluate code, create values, or otherwise use the isolate. Destroying captured
  `ant::Value`s there is fine: releasing a handle is the one isolate call a finalizer may make.
- A host callable that captures an `ant::Value` referring to its own function object (directly or through a
  JavaScript object graph) keeps itself alive until the isolate is destroyed.
- `CallInfo` and the values of `call->args` are valid only during the call; copy `info[i]` into an
  `ant::Value` to keep an argument.
- A `Value` may outlive its isolate. It can then only be destroyed, copied or inspected for its type; any
  operation that needs the engine throws `std::logic_error`.
- `Value::string_view()` points into the engine's string and is valid while that `Value` (or a copy) is alive.
- Externals carry the wrapper's own tag, so `external_data<T>()` returns `nullptr` for an external that some
  other binding or raw C code created in the same isolate.
