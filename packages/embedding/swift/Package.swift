// swift-tools-version: 6.4

import Foundation
import PackageDescription

struct EmbedPackage {
  var archive: String
  var include: String
  var defines: [String] = []
  var libraries: [String] = []
  var frameworks: [String] = []
  var searchPaths: [String] = []
  var linkerArguments: [String] = []
  var deployment = "15.0"

  static let minimumDeployment = "15.0"

  static func locate() -> EmbedPackage {
    guard let root = Context.environment["ANT_EMBED_DIR"], !root.isEmpty else {
      fatalError("""
        ANT_EMBED_DIR is not set. Build libant (meson compile -C build-embed embed) and export \
        ANT_EMBED_DIR=/path/to/ant/build-embed/libant before building this package.
        """)
    }

    let base = URL(fileURLWithPath: root, isDirectory: true).standardizedFileURL
    let manifestURL = base.appendingPathComponent("lib/libant.json")

    guard let data = try? Data(contentsOf: manifestURL) else {
      fatalError("ANT_EMBED_DIR (\(root)) has no lib/libant.json; it must point at the libant install directory.")
    }
    guard let manifest = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] else {
      fatalError("\(manifestURL.path) is not a valid libant manifest.")
    }

    func path(_ key: String, default fallback: String) -> String {
      base.appendingPathComponent(manifest[key] as? String ?? fallback).path
    }

    var package = EmbedPackage(
      archive: path("archive", default: "lib/libant.a"),
      include: path("include", default: "include")
    )

    guard FileManager.default.fileExists(atPath: package.archive) else {
      fatalError("\(package.archive) does not exist; rebuild the embed target.")
    }

    let link = manifest["link"] as? [String: Any] ?? [:]
    let target = manifest["target"] as? [String: Any] ?? [:]

    package.defines = manifest["defines"] as? [String] ?? []
    package.libraries = link["libs"] as? [String] ?? []
    package.frameworks = link["frameworks"] as? [String] ?? []
    package.searchPaths = link["search"] as? [String] ?? []
    package.linkerArguments = link["args"] as? [String] ?? []

    if let runtime = manifest["cxx_runtime"] as? String, !runtime.isEmpty {
      package.libraries.append(runtime)
    }
    if let deployment = target["deployment"] as? String, !deployment.isEmpty {
      package.deployment = newer(deployment, minimumDeployment)
    }

    return package
  }

  static func newer(_ left: String, _ right: String) -> String {
    left.compare(right, options: .numeric) == .orderedAscending ? right : left
  }

  var swiftSettings: [SwiftSetting] {
    let importer = (["-I\(include)"] + defines.map { "-D\($0)" }).flatMap { ["-Xcc", $0] }
    return [.unsafeFlags(importer + ["-enable-library-evolution"])]
  }

  var linkerSettings: [LinkerSetting] {
    [.unsafeFlags([archive] + searchPaths.map { "-L\($0)" } + linkerArguments)]
      + libraries.map { .linkedLibrary($0) }
      + frameworks.map { .linkedFramework($0) }
  }
}

let embed = EmbedPackage.locate()

let package = Package(
  name: "Ant",
  platforms: [.macOS(embed.deployment)],
  products: [
    .library(name: "Ant", targets: ["Ant"]),
    .executable(name: "ant-swift-example", targets: ["ant-swift-example"]),
  ],
  targets: [
    .systemLibrary(name: "CAnt"),
    .target(
      name: "Ant",
      dependencies: ["CAnt"],
      swiftSettings: embed.swiftSettings,
      linkerSettings: embed.linkerSettings
    ),
    .executableTarget(
      name: "ant-swift-example",
      dependencies: ["Ant"]
    ),
    .testTarget(
      name: "AntTests",
      dependencies: ["Ant"]
    ),
  ]
)
