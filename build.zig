const PmdFeature = enum {
    va,
    board2,
    adpcm,
    ademu,
    pcm,
    ppz,
    sync,
    vsync,
};

// The PMD variants and their features, mirroring the original variant entry
// files (PMD.ASM, PMD86.ASM, PMDB2.ASM, PMDPPZ.ASM, PMDPPZE.ASM, PMDVA.ASM,
// PMDVA1.ASM).
const pmd_variants = [_]struct {
    name: []const u8,
    features: []const PmdFeature,
}{
    .{ .name = "pmd", .features = &.{} },
    .{ .name = "pmd86", .features = &.{ .board2, .pcm } },
    .{ .name = "pmdb2", .features = &.{ .board2, .adpcm } },
    .{ .name = "pmdppz", .features = &.{ .board2, .adpcm, .ppz } },
    .{ .name = "pmdppze", .features = &.{ .board2, .adpcm, .ademu, .ppz } },
    .{ .name = "pmdva", .features = &.{ .va, .board2, .adpcm } },
    .{ .name = "pmdva1", .features = &.{.va} },
};

const cflags: []const []const u8 = &.{
    // Zig suppresses warnings from clang, so -Werror is the only way to
    // get them.
    "-Werror",
    "-Wall",
    "-Wextra",
    "-pedantic",
    "-std=c11",
};

// The port's C++ sources are held to the same warning level as the C ones.
// -pedantic is left out because pmd.h's anonymous structs, which are standard C,
// are a GNU extension in C++.
const cppflags: []const []const u8 = &.{
    "-Werror",
    "-Wall",
    "-Wextra",
    "-std=c++14",
};

// The PMD feature flags are defined for the whole module, but the YMFM sources
// must see neither the ones that collide with C++ library identifiers (`pcm`,
// `sync`) nor the rest of the port's configuration.
const ymfm_cppflags: []const []const u8 = &.{
    "-std=c++14",
    "-Upcm",
    "-Usync",
    "-Uvsync",
    "-Uva",
    "-Uboard2",
    "-Uadpcm",
    "-Uademu",
    "-Uppz",
};

fn addFeatures(mod: *std.Build.Module, features: []const PmdFeature) void {
    for (features) |feature| {
        mod.addCMacro(@tagName(feature), "1");
    }
}

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.standardOptimizeOption(.{});

    const lang = b.option([]const u8, "lang", "Language for strings in the compiled programs") orelse "jp";
    if (lang.len != 2) @panic("lang must be a two-character language code");
    const lang_num: u16 = 256 * @as(u16, lang[0]) + lang[1];

    const mc_exe = addMc(b, "mc", target, optimize, lang_num);
    b.installArtifact(mc_exe);
    const mch_exe = addMc(b, "mch", target, optimize, lang_num);
    mch_exe.root_module.addCMacro("hyouka", "1");
    b.installArtifact(mch_exe);
    const efc_exe = addMc(b, "efc", target, optimize, lang_num);
    efc_exe.root_module.addCMacro("efc", "1");
    b.installArtifact(efc_exe);

    const miniaudio_lib = addMiniaudio(b, target, optimize);

    const vedse_exe = addVedse(b, "vedse", target, optimize, lang_num, miniaudio_lib);
    b.installArtifact(vedse_exe);

    const test_step = b.step("test", "Run all tests");

    const pmd_test_step = b.step("test-pmd", "Run PMD tests");
    for (pmd_variants) |variant| {
        const pmd_play_exe = addPmd(
            b,
            b.fmt("{s}-play", .{variant.name}),
            target,
            optimize,
            lang_num,
            "pmd_play.c",
            miniaudio_lib,
        );
        addFeatures(pmd_play_exe.root_module, variant.features);
        b.installArtifact(pmd_play_exe);

        const pmd_test_exe = addPmdTest(b, variant.name, target, optimize, lang_num);
        addFeatures(pmd_test_exe.root_module, variant.features);
        const pmd_test_run = b.addRunArtifact(pmd_test_exe);
        pmd_test_run.has_side_effects = true;
        pmd_test_run.addCheck(.{ .expect_term = .{ .exited = 0 } });
        pmd_test_step.dependOn(&pmd_test_run.step);

        const header_check_mod = b.createModule(.{
            .target = target,
            .optimize = optimize,
            .link_libc = true,
        });
        addFeatures(header_check_mod, variant.features);
        header_check_mod.addIncludePath(b.path("src/pmd"));
        header_check_mod.addCSourceFiles(.{
            .root = b.path("test/pmd"),
            .files = &.{"header.c"},
            .flags = cflags,
        });
        const header_check = b.addObject(.{
            .name = b.fmt("pmd-header-check-{s}", .{variant.name}),
            .root_module = header_check_mod,
        });
        pmd_test_step.dependOn(&header_check.step);
    }

    // sync and vsync are not features of any shipped variant, but the timer
    // paths they guard must still be compiled and exercised.
    const extra_test_features = [_]struct {
        name: []const u8,
        features: []const PmdFeature,
    }{
        .{ .name = "sync", .features = &.{.sync} },
        .{ .name = "vsync", .features = &.{.vsync} },
    };
    for (extra_test_features) |extra| {
        const pmd_test_exe = addPmdTest(b, extra.name, target, optimize, lang_num);
        addFeatures(pmd_test_exe.root_module, extra.features);
        const pmd_test_run = b.addRunArtifact(pmd_test_exe);
        pmd_test_run.has_side_effects = true;
        pmd_test_run.addCheck(.{ .expect_term = .{ .exited = 0 } });
        pmd_test_step.dependOn(&pmd_test_run.step);
    }

    const pmd_trace_step = b.step("test-pmd-traces", "Run the PMD trace tests");
    const replay = b.option(bool, "replay", "Drive the trace tests from the goldens' timer lines") orelse false;
    const pmd_trace_harness_mod = b.createModule(.{
        .root_source_file = b.path("test/pmd/harness.zig"),
        .target = b.graph.host,
        .optimize = .Debug,
    });
    const pmd_trace_harness_exe = b.addExecutable(.{
        .name = "pmd-trace-harness",
        .root_module = pmd_trace_harness_mod,
    });
    b.installArtifact(pmd_trace_harness_exe);
    for (pmd_variants) |variant| {
        const trace_exe = addPmdTrace(b, variant.name, target, optimize, lang_num);
        addFeatures(trace_exe.root_module, variant.features);
        b.installArtifact(trace_exe);

        const trace_run = b.addRunArtifact(pmd_trace_harness_exe);
        if (replay) trace_run.addArg("--replay");
        trace_run.addFileArg(trace_exe.getEmittedBin());
        trace_run.addDirectoryArg(b.path(b.fmt("test/pmd/cases/{s}", .{variant.name})));
        trace_run.addCheck(.{ .expect_term = .{ .exited = 0 } });
        // The cache does not see changes to the cases directory.
        trace_run.has_side_effects = true;
        pmd_trace_step.dependOn(&trace_run.step);
    }
    test_step.dependOn(pmd_trace_step);

    const mc_test_harness_mod = b.createModule(.{
        .root_source_file = b.path("test/mc/harness.zig"),
        .target = b.graph.host,
        .optimize = .Debug,
    });
    const mc_test_harness_exe = b.addExecutable(.{
        .name = "mc-test-harness",
        .root_module = mc_test_harness_mod,
    });

    const mc_test_run = b.addRunArtifact(mc_test_harness_exe);
    mc_test_run.addFileArg(mc_exe.getEmittedBin());
    mc_test_run.addFileArg(mch_exe.getEmittedBin());
    mc_test_run.addFileArg(efc_exe.getEmittedBin());
    mc_test_run.addDirectoryArg(b.path("test/mc/cases"));
    mc_test_run.addCheck(.{ .expect_term = .{ .exited = 0 } });
    // This ensures the tests are always re-run, even if test cases are changed.
    // Zig's cache system doesn't look at the contents of the test cases
    // directory when deciding if a cached result can be used.
    mc_test_run.has_side_effects = true;

    const mc_test_step = b.step("test-mc", "Run MC tests");
    mc_test_step.dependOn(&mc_test_run.step);
    test_step.dependOn(mc_test_step);
    test_step.dependOn(pmd_test_step);

    const vedse_trace_step = b.step("test-vedse-traces", "Run the VEDSE trace tests");
    const vedse_trace_harness_mod = b.createModule(.{
        .root_source_file = b.path("test/vedse/harness.zig"),
        .target = b.graph.host,
        .optimize = .Debug,
    });
    const vedse_trace_harness_exe = b.addExecutable(.{
        .name = "vedse-trace-harness",
        .root_module = vedse_trace_harness_mod,
    });
    b.installArtifact(vedse_trace_harness_exe);
    const vedse_trace_exe = addVedseTrace(b, target, optimize, lang_num);
    b.installArtifact(vedse_trace_exe);

    const vedse_trace_run = b.addRunArtifact(vedse_trace_harness_exe);
    vedse_trace_run.addFileArg(vedse_trace_exe.getEmittedBin());
    vedse_trace_run.addDirectoryArg(b.path("test/vedse/cases"));
    vedse_trace_run.addCheck(.{ .expect_term = .{ .exited = 0 } });
    // The cache does not see changes to the cases directory.
    vedse_trace_run.has_side_effects = true;
    vedse_trace_step.dependOn(&vedse_trace_run.step);
    test_step.dependOn(vedse_trace_step);
}

// The VEDSE trace host drives the translated editor's typed interface with a
// scripted keyboard and a fake FM board. The editor is interactive, so there is
// no timer and no resident driver: only the board and the keyboard are models.
fn addVedseTrace(
    b: *std.Build,
    target: std.Build.ResolvedTarget,
    optimize: std.builtin.OptimizeMode,
    lang_num: u16,
) *std.Build.Step.Compile {
    const mod = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libc = true,
    });
    mod.addCMacro("lang", b.fmt("{}", .{lang_num}));
    mod.addIncludePath(b.path("src/vedse"));
    mod.addCSourceFiles(.{
        .root = b.path("src/vedse"),
        .files = &.{"vedse.c"},
        .flags = cflags,
    });
    mod.addCSourceFiles(.{
        .root = b.path("test/vedse"),
        .files = &.{"trace.c"},
        .flags = cflags,
    });

    return b.addExecutable(.{
        .name = "vedse-trace",
        .root_module = mod,
    });
}

fn addMc(
    b: *std.Build,
    name: []const u8,
    target: std.Build.ResolvedTarget,
    optimize: std.builtin.OptimizeMode,
    lang_num: u16,
) *std.Build.Step.Compile {
    const mod = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libc = true,
    });
    mod.addCMacro("lang", b.fmt("{}", .{lang_num}));
    mod.addCSourceFiles(.{
        .root = b.path("src/mc"),
        .files = &.{
            "mc.c",
            "mc_main.c",
            "mc_stdio.c",
        },
        .flags = cflags,
    });

    return b.addExecutable(.{
        .name = name,
        .root_module = mod,
    });
}

fn addVedse(
    b: *std.Build,
    name: []const u8,
    target: std.Build.ResolvedTarget,
    optimize: std.builtin.OptimizeMode,
    lang_num: u16,
    miniaudio_lib: *std.Build.Step.Compile,
) *std.Build.Step.Compile {
    const mod = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libc = true,
        .link_libcpp = true,
    });
    mod.addCMacro("lang", b.fmt("{}", .{lang_num}));
    addYmfm(b, mod);
    mod.addCSourceFiles(.{
        .root = b.path("src/vedse"),
        .files = &.{
            "vedse.c",
            "vedse_main.c",
            "vedse_stdio.c",
            "vedse_terminal.c",
        },
        .flags = cflags,
    });
    mod.addCSourceFiles(.{
        .root = b.path("src/vedse"),
        .files = &.{"vedse_ymfm.cpp"},
        .flags = cppflags,
    });
    mod.addIncludePath(b.dependency("miniaudio", .{}).path("."));
    mod.linkLibrary(miniaudio_lib);

    return b.addExecutable(.{
        .name = name,
        .root_module = mod,
    });
}

fn addPmd(
    b: *std.Build,
    name: []const u8,
    target: std.Build.ResolvedTarget,
    optimize: std.builtin.OptimizeMode,
    lang_num: u16,
    entry: []const u8,
    miniaudio_lib: ?*std.Build.Step.Compile,
) *std.Build.Step.Compile {
    const mod = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libc = true,
        .link_libcpp = true,
    });
    mod.addCMacro("lang", b.fmt("{}", .{lang_num}));
    addYmfm(b, mod);
    const sources = [_][]const u8{ "pmd.c", entry, "pmd_stdio.c" };
    mod.addCSourceFiles(.{
        .root = b.path("src/pmd"),
        .files = &sources,
        .flags = cflags,
    });
    mod.addCSourceFiles(.{
        .root = b.path("src/pmd"),
        .files = &.{"pmd_ymfm.cpp"},
        .flags = cppflags,
    });
    if (miniaudio_lib) |lib| {
        mod.addIncludePath(b.dependency("miniaudio", .{}).path("."));
        mod.linkLibrary(lib);
    }

    return b.addExecutable(.{
        .name = name,
        .root_module = mod,
    });
}

// miniaudio is a single-file library. It is built once and linked into each
// playback executable.
fn addMiniaudio(
    b: *std.Build,
    target: std.Build.ResolvedTarget,
    optimize: std.builtin.OptimizeMode,
) *std.Build.Step.Compile {
    const miniaudio = b.dependency("miniaudio", .{});
    const mod = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libc = true,
        // miniaudio is third-party code and its sample conversion shifts
        // negative values, which the Debug-mode C sanitizer treats as fatal.
        .sanitize_c = .off,
    });
    mod.addCSourceFiles(.{
        .root = miniaudio.path("."),
        .files = &.{"miniaudio.c"},
        .flags = &.{
            "-std=c89",
            "-Wall",
            "-Wextra",
            "-pedantic",
        },
    });

    return b.addLibrary(.{
        .name = "miniaudio",
        .root_module = mod,
    });
}

// YMFM is a source-only C++ package, so the backend's sources are compiled
// straight into the PMD module instead of going through a Zig build script.
fn addYmfm(b: *std.Build, mod: *std.Build.Module) void {
    const ymfm = b.dependency("ymfm", .{});
    mod.addSystemIncludePath(ymfm.path("src"));
    mod.addCSourceFiles(.{
        .root = ymfm.path("src"),
        .files = &.{
            "ymfm_adpcm.cpp",
            "ymfm_misc.cpp",
            "ymfm_opn.cpp",
            "ymfm_ssg.cpp",
        },
        .flags = ymfm_cppflags,
    });
}

fn addPmdTest(
    b: *std.Build,
    name: []const u8,
    target: std.Build.ResolvedTarget,
    optimize: std.builtin.OptimizeMode,
    lang_num: u16,
) *std.Build.Step.Compile {
    const mod = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libc = true,
        .link_libcpp = true,
    });
    mod.addCMacro("lang", b.fmt("{}", .{lang_num}));
    mod.addIncludePath(b.path("src/pmd"));
    addYmfm(b, mod);
    mod.addCSourceFiles(.{
        .root = b.path("src/pmd"),
        .files = &.{
            "pmd.c",
            "pmd_stdio.c",
        },
        .flags = cflags,
    });
    mod.addCSourceFiles(.{
        .root = b.path("src/pmd"),
        .files = &.{"pmd_ymfm.cpp"},
        .flags = cppflags,
    });
    mod.addCSourceFiles(.{
        .root = b.path("test/pmd"),
        .files = &.{"test_pmd.c"},
        .flags = cflags,
    });

    return b.addExecutable(.{
        .name = b.fmt("pmd-test-{s}", .{name}),
        .root_module = mod,
    });
}

// The trace host models the board and the timer itself and needs neither the
// YMFM backend nor miniaudio, so it links only the translated driver.
fn addPmdTrace(
    b: *std.Build,
    name: []const u8,
    target: std.Build.ResolvedTarget,
    optimize: std.builtin.OptimizeMode,
    lang_num: u16,
) *std.Build.Step.Compile {
    const mod = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libc = true,
    });
    mod.addCMacro("lang", b.fmt("{}", .{lang_num}));
    mod.addCMacro("trace_variant", b.fmt("\"{s}\"", .{name}));
    mod.addIncludePath(b.path("src/pmd"));
    mod.addCSourceFiles(.{
        .root = b.path("src/pmd"),
        .files = &.{"pmd.c"},
        .flags = cflags,
    });
    mod.addCSourceFiles(.{
        .root = b.path("test/pmd"),
        .files = &.{"trace.c"},
        .flags = cflags,
    });

    return b.addExecutable(.{
        .name = b.fmt("pmd-trace-{s}", .{name}),
        .root_module = mod,
    });
}

const std = @import("std");
