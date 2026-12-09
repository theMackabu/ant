const std = @import("std");

const Manifest = struct {
    version: []const u8 = "",
    archive: []const u8 = "lib/libant.a",
    include: []const u8 = "include",
    defines: []const []const u8 = &.{},
    cxx_runtime: []const u8 = "",
    target: Target = .{},
    link: Link = .{},

    const Target = struct {
        system: []const u8 = "",
        cpu: []const u8 = "",
        deployment: []const u8 = "",
    };

    const Link = struct {
        libs: []const []const u8 = &.{},
        frameworks: []const []const u8 = &.{},
        search: []const []const u8 = &.{},
        args: []const []const u8 = &.{},
    };
};

const CxxRuntime = enum { auto, bundled, system };

pub fn build(b: *std.Build) void {
    const optimize = b.standardOptimizeOption(.{});
    const dist = distDir(b);
    const manifest = readManifest(b, dist);
    const target = resolveTarget(b, manifest);

    const ant = b.addModule("ant", .{
        .root_source_file = b.path("src/root.zig"),
        .target = target,
        .optimize = optimize,
        .link_libc = true,
    });
    applyManifest(b, ant, dist, manifest, target);

    const example = b.addExecutable(.{
        .name = "ant-zig-example",
        .root_module = b.createModule(.{
            .root_source_file = b.path("src/example.zig"),
            .target = target,
            .optimize = optimize,
            .imports = &.{.{ .name = "ant", .module = ant }},
        }),
    });
    b.installArtifact(example);

    const run_example = b.addRunArtifact(example);
    run_example.step.dependOn(b.getInstallStep());
    if (b.args) |args| run_example.addArgs(args);
    b.step("run", "Run the embedding example").dependOn(&run_example.step);

    const tests = b.addTest(.{
        .root_module = b.createModule(.{
            .root_source_file = b.path("src/tests.zig"),
            .target = target,
            .optimize = optimize,
            .imports = &.{.{ .name = "ant", .module = ant }},
        }),
    });
    b.step("test", "Run the embedding tests").dependOn(&b.addRunArtifact(tests).step);
}

fn distDir(b: *std.Build) []const u8 {
    const option = b.option([]const u8, "ant-embed", "Path to the libant dist directory (contains lib/libant.json)");
    const chosen = option orelse b.graph.environ_map.get("ANT_EMBED_DIR") orelse "";
    if (chosen.len == 0) fail(
        "the Ant dist directory is not set: pass -Dant-embed=<dir> or set ANT_EMBED_DIR to the directory that contains lib/libant.json",
        .{},
    );
    return chosen;
}

fn readManifest(b: *std.Build, dist: []const u8) Manifest {
    const path = b.pathJoin(&.{ dist, "lib", "libant.json" });
    const text = std.Io.Dir.cwd().readFileAlloc(b.graph.io, path, b.allocator, .limited(1 << 20)) catch |err|
        fail("cannot read the Ant manifest at '{s}': {s}", .{ path, @errorName(err) });

    return std.json.parseFromSliceLeaky(Manifest, b.allocator, text, .{
        .ignore_unknown_fields = true,
        .allocate = .alloc_always,
    }) catch |err| fail("cannot parse the Ant manifest at '{s}': {s}", .{ path, @errorName(err) });
}

fn resolveTarget(b: *std.Build, manifest: Manifest) std.Build.ResolvedTarget {
    var query = b.standardTargetOptionsQueryOnly(.{});
    const native_macos = query.os_tag == null and b.graph.host.result.os.tag == .macos;

    if (native_macos and query.os_version_min == null) {
        if (parseVersion(manifest.target.deployment)) |version| query.os_version_min = .{ .semver = version };
    }

    return b.resolveTargetQuery(query);
}

fn parseVersion(text: []const u8) ?std.SemanticVersion {
    if (text.len == 0) return null;

    var parts = [3]usize{ 0, 0, 0 };
    var fields = std.mem.splitScalar(u8, text, '.');
    for (&parts) |*part| {
        const field = fields.next() orelse break;
        part.* = std.fmt.parseUnsigned(usize, field, 10) catch return null;
    }

    return .{ .major = parts[0], .minor = parts[1], .patch = parts[2] };
}

fn applyManifest(
    b: *std.Build,
    module: *std.Build.Module,
    dist: []const u8,
    manifest: Manifest,
    target: std.Build.ResolvedTarget,
) void {
    module.addObjectFile(distPath(b, dist, manifest.archive));

    if (manifest.cxx_runtime.len != 0) {
        const choice = b.option(CxxRuntime, "ant-cxx", "C++ runtime to link: auto, bundled (Zig's libc++), or system (the macOS SDK's libc++)") orelse .auto;
        const sdk: ?[]const u8 = switch (choice) {
            .bundled => null,
            .system => systemSdk(b, target) orelse fail("-Dant-cxx=system needs an Apple SDK, but xcrun did not report one", .{}),
            .auto => if (target.query.os_tag == null) systemSdk(b, target) else null,
        };

        if (sdk) |root| {
            module.addObjectFile(.{ .cwd_relative = b.pathJoin(&.{ root, "usr", "lib", "libc++.tbd" }) });
        } else {
            module.link_libcpp = true;
        }
    }

    for (manifest.link.search) |dir| module.addLibraryPath(distPath(b, dist, dir));
    for (manifest.link.libs) |lib| module.linkSystemLibrary(lib, .{});
    for (manifest.link.frameworks) |framework| module.linkFramework(framework, .{});

    if (manifest.link.args.len != 0) {
        const joined = std.mem.join(b.allocator, " ", manifest.link.args) catch @panic("OOM");
        std.log.warn("libant.json lists extra linker arguments that Zig modules cannot carry: {s}", .{joined});
    }
}

fn systemSdk(b: *std.Build, target: std.Build.ResolvedTarget) ?[]const u8 {
    if (!target.result.os.tag.isDarwin()) return null;
    return std.zig.system.darwin.getSdk(b.allocator, b.graph.io, &target.result);
}

fn distPath(b: *std.Build, dist: []const u8, sub_path: []const u8) std.Build.LazyPath {
    if (std.fs.path.isAbsolute(sub_path)) return .{ .cwd_relative = sub_path };
    return .{ .cwd_relative = b.pathJoin(&.{ dist, sub_path }) };
}

fn fail(comptime format: []const u8, args: anytype) noreturn {
    std.debug.print("ant: " ++ format ++ "\n", args);
    std.process.exit(1);
}
