internal import CAnt

public protocol ModuleLoader {
  func resolve(_ specifier: String, from referrer: String, in isolate: Isolate) throws -> Value?
  func load(_ key: String, in isolate: Isolate) throws -> Value
}

private func installedLoader(_ core: Core) throws -> any ModuleLoader {
  guard let loader = core.loader else {
    throw AntError("no module loader is installed")
  }
  return loader
}

func resolveTrampoline(
  _ js: OpaquePointer?, _ specifier: UnsafePointer<CChar>?, _ referrer: UnsafePointer<CChar>?,
  _ data: UnsafeMutableRawPointer?, _ result: UnsafeMutablePointer<ant_value_t>?
) -> Bool {
  guard let js, let data else {
    result?.pointee = Ant_Embed_Undefined()
    return true
  }

  let core = Unmanaged<Core>.fromOpaque(data).takeUnretainedValue()
  return core.settle(js, result) {
    let loader = try installedLoader(core)
    guard let resolved = try loader.resolve(text(specifier), from: text(referrer), in: core.isolate) else {
      return Ant_Embed_Undefined()
    }
    return core.check(resolved)
  }
}

func loadTrampoline(
  _ js: OpaquePointer?, _ key: UnsafePointer<CChar>?, _ data: UnsafeMutableRawPointer?,
  _ result: UnsafeMutablePointer<ant_value_t>?
) -> Bool {
  guard let js, let data else {
    result?.pointee = Ant_Embed_Undefined()
    return true
  }

  let core = Unmanaged<Core>.fromOpaque(data).takeUnretainedValue()
  return core.settle(js, result) {
    let loader = try installedLoader(core)
    return core.check(try loader.load(text(key), in: core.isolate))
  }
}
