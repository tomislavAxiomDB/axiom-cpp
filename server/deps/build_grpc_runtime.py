#!/usr/bin/env python3
"""Build the locked production gRPC C runtime with Axiom's TLS lifetime fix.

Uses an existing exact-version distro development stack. Downloads are optional;
no APT configuration, packages, system headers or engine settings are modified.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shlex
import shutil
import subprocess
import sys
import time
import urllib.request

HERE = Path(__file__).resolve().parent
LOCK = HERE / "grpc-runtime.lock.json"


def sha(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def require(value, message):
    if not value:
        raise RuntimeError(message)


def artifact(path):
    return {"path": str(path), "sha256": sha(path)}


def output(argv, environment):
    return subprocess.check_output(argv, env=environment, text=True, stderr=subprocess.STDOUT)


def tree_manifest(directory):
    entries = []
    for path in sorted(directory.rglob("*")):
        relative = str(path.relative_to(directory))
        if path.is_symlink():
            entries.append({"path": relative, "target": os.readlink(path)})
        elif path.is_file():
            entries.append({"path": relative, "sha256": sha(path)})
    return entries


def dynamic_symbols(path, environment, undefined=False):
    text = output(["nm", "-D", "--format=posix", "--undefined-only" if undefined else "--defined-only", str(path)], environment)
    symbols = set()
    for line in text.splitlines():
        fields = line.split()
        if len(fields) >= 2 and (not undefined or fields[1] == "U"):
            symbols.add(fields[0].split("@", 1)[0])
    return symbols


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive-dir", required=True, type=Path, help="directory containing the three locked source archives")
    parser.add_argument("--build-dir", required=True, type=Path, help="fresh directory for extracted sources, build and logs")
    parser.add_argument("--prefix", required=True, type=Path, help="fresh private runtime prefix")
    parser.add_argument("--jobs", required=True, type=int, help="explicit build parallelism")
    parser.add_argument("--download", action="store_true", help="fetch missing archives from their locked URLs")
    args = parser.parse_args()
    lock = json.loads(LOCK.read_text())
    require(lock["schema"] == "axiom-grpc-runtime-source-v1", "unsupported dependency lock")
    require(lock["target"]["build_type"] == "None" and lock["target"]["ndebug"] is False,
            "qualified distro gRPC++ requires the no-NDEBUG internal ABI")
    require(args.jobs > 0, "--jobs must be positive")
    paths = [args.archive_dir, args.build_dir, args.prefix]
    require(all(path.is_absolute() for path in paths), "all directories must be absolute")
    require(not any(any(character.isspace() for character in str(path)) for path in paths),
            "pkg-config runtime paths must not contain whitespace")
    require(platform.machine() == lock["target"]["machine"], "locked runtime requires the qualified x86_64 platform")
    archive_dir, build_dir, prefix = (path.resolve() for path in paths)
    require(build_dir != prefix and build_dir not in prefix.parents and prefix not in build_dir.parents,
            "build and runtime prefixes must be separate")
    require(not build_dir.exists() or not any(build_dir.iterdir()), "--build-dir must be fresh/empty; retain failed build evidence")
    require(not prefix.exists() or not any(prefix.iterdir()), "--prefix must be fresh/empty")
    require(not any(path == Path("/usr") or Path("/usr") in path.parents for path in [build_dir, prefix]),
            "use private output directories, not the host /usr tree")
    patch = HERE / lock["patch"]["name"]
    require(sha(patch) == lock["patch"]["sha256"], "lifetime patch changed without updating the source lock")
    environment = os.environ.copy()
    for key in list(environment):
        if key.startswith("LD_") or key in {"CFLAGS", "CXXFLAGS", "CPPFLAGS", "LDFLAGS", "CPATH", "C_INCLUDE_PATH",
            "CPLUS_INCLUDE_PATH", "LIBRARY_PATH", "CMAKE_PREFIX_PATH", "PKG_CONFIG_PATH", "PKG_CONFIG_LIBDIR", "MAKEFLAGS", "MFLAGS"}:
            del environment[key]
    environment["LC_ALL"] = "C"
    versions = dict(line.split("\t", 1) for line in output(
        ["dpkg-query", "-W", "-f=${Package}\t${Version}\n", *lock["system_packages"]], environment).splitlines())
    require(versions == lock["system_packages"], "installed dependency/compiler versions differ from grpc-runtime.lock.json; qualify an updated lock before building")
    require(output(["pkg-config", "--modversion", "grpc++"], environment).strip() == lock["grpc_cpp_version"], "gRPC++ ABI version differs")
    require(output(["pkg-config", "--modversion", "grpc"], environment).strip() == lock["grpc_pkg_version"], "gRPC C ABI version differs")
    cc, cxx = Path("/usr/bin/cc").resolve(), Path("/usr/bin/c++").resolve()
    require(str(cc) == lock["target"]["cc"] and str(cxx) == lock["target"]["cxx"], "compiler identity differs from lock")
    options = Path("/usr/include/absl/base/options.h").read_text()
    require(re.search(r"^#define ABSL_OPTION_INLINE_NAMESPACE_NAME " + lock["target"]["abseil_namespace"] + r"$", options, re.M),
            "system Abseil namespace differs; never substitute the engine's Abseil")
    archive_dir.mkdir(parents=True, exist_ok=True)
    for entry in lock["archives"]:
        require(Path(entry["name"]).name == entry["name"], "invalid archive name in lock")
        path = archive_dir / entry["name"]
        if not path.exists():
            require(args.download, f"missing {path}; provide the locked archive or explicitly use --download")
            temporary = path.with_name(path.name + ".partial")
            with urllib.request.urlopen(entry["url"], timeout=60) as response, temporary.open("xb") as destination:
                remaining = entry["size"] + 1
                while remaining:
                    data = response.read(min(1024 * 1024, remaining))
                    if not data:
                        break
                    destination.write(data)
                    remaining -= len(data)
            require(temporary.stat().st_size == entry["size"] and sha(temporary) == entry["sha256"], "download does not match authenticated source lock")
            temporary.replace(path)
        require(path.is_file() and path.stat().st_size == entry["size"] and sha(path) == entry["sha256"], f"archive does not match source lock: {path}")
    build_dir.mkdir(parents=True, exist_ok=True)
    prefix.mkdir(parents=True, exist_ok=True)
    logs = build_dir / "logs"
    logs.mkdir()
    source = build_dir / "source"
    build = build_dir / "cmake"
    records = []

    def run(argv, name, cwd=build_dir):
        log = logs / (name + ".log")
        started = time.time()
        print(f"{name}: {shlex.join(argv)}", flush=True)
        with log.open("x") as stream:
            result = subprocess.run(argv, cwd=cwd, env=environment, stdout=stream, stderr=subprocess.STDOUT)
        record = {"argv": argv, "cwd": str(cwd), "exit": result.returncode,
                  "elapsed_seconds": time.time() - started, "log": artifact(log)}
        records.append(record)
        with (logs / "commands.jsonl").open("a") as stream:
            stream.write(json.dumps(record) + "\n")
        require(result.returncode == 0, f"{name} failed; inspect {log}")

    dsc = next(entry["name"] for entry in lock["archives"] if entry["name"].endswith(".dsc"))
    run(["dpkg-source", "--no-copy", "-x", str(archive_dir / dsc), str(source)], "extract-distro-source")
    require(output(["dpkg-parsechangelog", "-l", str(source / "debian/changelog"), "-S", "Version"], environment).strip() == lock["source_version"],
            "extracted distro source version differs")
    run(["patch", "--batch", "--fuzz=0", "--forward", "-p1", "-i", str(patch)], "apply-lifetime-fix", cwd=source)
    source_entries = tree_manifest(source)
    source_manifest = build_dir / "patched-source.json"
    source_manifest.write_text(json.dumps(source_entries, indent=2) + "\n")
    headers = []
    for package in ["libgrpc-dev", "libgrpc++-dev"]:
        for name in output(["dpkg-query", "-L", package], environment).splitlines():
            original = Path(name)
            if name.startswith("/usr/include/") and original.is_file():
                candidate = source / "include" / original.relative_to("/usr/include")
                require(candidate.is_file() and sha(candidate) == sha(original), f"distro public header differs: {name}")
                headers.append(artifact(original))
    system_lib = Path("/usr/lib/x86_64-linux-gnu")
    protoc_library = system_lib / "libprotoc.so.32"
    require(protoc_library.is_file(), "matching host protoc build-tool library is required for the unbuilt codegen target graph")
    flags = "-O2 -g -fno-omit-frame-pointer -march=x86-64-v3 -fstack-protector-strong -fstack-clash-protection -fcf-protection"
    configure = ["cmake", "-S", str(source), "-B", str(build), "-G", "Unix Makefiles",
        "-DCMAKE_BUILD_TYPE=None", "-DBUILD_SHARED_LIBS=ON", "-DCMAKE_CXX_STANDARD=17",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", f"-DCMAKE_C_COMPILER={cc}", f"-DCMAKE_CXX_COMPILER={cxx}",
        f"-DCMAKE_C_FLAGS={flags}", f"-DCMAKE_CXX_FLAGS={flags}", "-DCMAKE_C_FLAGS_NONE=",
        "-DCMAKE_CXX_FLAGS_NONE=", "-DCMAKE_SKIP_RPATH=ON",
        "-DCMAKE_SHARED_LINKER_FLAGS=-Wl,-z,relro -Wl,-z,now", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
        "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF", "-DgRPC_BUILD_TESTS=OFF", "-DgRPC_INSTALL=OFF",
        "-DgRPC_BUILD_CODEGEN=ON", "-DgRPC_BUILD_GRPC_CPP_PLUGIN=ON", "-DgRPC_BUILD_CSHARP_EXT=OFF",
        "-DgRPC_BACKWARDS_COMPATIBILITY_MODE=OFF", "-DgRPC_PROTOBUF_PACKAGE_TYPE=MODULE",
        f"-Dabsl_DIR={system_lib / 'cmake/absl'}", "-DProtobuf_INCLUDE_DIR=/usr/include",
        f"-DProtobuf_LIBRARY={system_lib / 'libprotobuf.so'}", f"-DProtobuf_LITE_LIBRARY={system_lib / 'libprotobuf-lite.so'}",
        "-DProtobuf_PROTOC_EXECUTABLE=/usr/bin/protoc", f"-DProtobuf_PROTOC_LIBRARY={protoc_library}"]
    configure += [f"-DgRPC_{provider}_PROVIDER=package" for provider in ["ABSL", "CARES", "PROTOBUF", "RE2", "SSL", "ZLIB"]]
    configure += [f"-DgRPC_BUILD_GRPC_{plugin}_PLUGIN=OFF" for plugin in ["CSHARP", "NODE", "OBJECTIVE_C", "PHP", "PYTHON", "RUBY"]]
    run(configure, "configure")
    run(["cmake", "--build", str(build), "--parallel", str(args.jobs), "--target", "grpc"], "build-runtime")
    library = build / "libgrpc.so"
    dynamic = output(["readelf", "-d", str(library)], environment)
    require(re.findall(r"\(SONAME\).*\[([^]]+)\]", dynamic) == [lock["soname"]], "runtime SONAME changed")
    require(not re.search(r"\((?:RPATH|RUNPATH)\)", dynamic), "build directory escaped into runtime search path")
    require(lock["capability"] in output(["nm", "-D", "--defined-only", str(library)], environment), "runtime lacks required lifetime capability")
    # NDEBUG changes exported internal signatures used by the distro gRPC++
    # DSO. SONAME and public header identity alone cannot establish this ABI.
    original_grpc = (system_lib / lock["soname"]).resolve()
    original_grpcpp = (system_lib / "libgrpc++.so.1.51").resolve()
    required_symbols = dynamic_symbols(original_grpcpp, environment, undefined=True) & dynamic_symbols(original_grpc, environment)
    require(required_symbols, "no system gRPC++ to gRPC symbol dependency found")
    missing_symbols = required_symbols - dynamic_symbols(library, environment)
    require(not missing_symbols, "runtime lacks symbols imported by installed gRPC++: " + ", ".join(sorted(missing_symbols)))
    compile_entries = json.loads((build / "compile_commands.json").read_text())
    require(not any(any(flag == "-DNDEBUG" or flag.startswith("-DNDEBUG=") for flag in shlex.split(row["command"]))
                    for row in compile_entries), "NDEBUG changed the locked distro internal ABI")
    abi_proof = build_dir / "grpcxx-abi.json"
    abi_proof.write_text(json.dumps({"system_grpc": artifact(original_grpc), "system_grpcpp": artifact(original_grpcpp),
        "required_strong_imports": sorted(required_symbols), "missing": [], "NDEBUG": False}, indent=2) + "\n")
    needed = re.findall(r"\(NEEDED\).*\[([^]]+)\]", dynamic)
    require(not any(name.startswith("libprotoc.") for name in needed), "unbuilt codegen dependency leaked into runtime")
    dependencies = []
    for name in needed:
        path = system_lib / name
        require(path.is_file(), f"runtime dependency is not available in the qualified system prefix: {name}")
        dependencies.append({"soname": name, **artifact(path.resolve())})
    require(tree_manifest(source) == source_entries, "build modified sealed patched sources")
    for entry in headers:
        require(sha(entry["path"]) == entry["sha256"], "system header changed during build")
    libdir = prefix / "lib"
    libdir.mkdir()
    for path in sorted(build.glob("libgrpc.so*")):
        destination = libdir / path.name
        if path.is_symlink():
            destination.symlink_to(os.readlink(path))
        else:
            shutil.copy2(path, destination)
    pkgdir = libdir / "pkgconfig"
    pkgdir.mkdir()
    system_pc = Path(output(["pkg-config", "--variable=pcfiledir", "grpc"], environment).strip()) / "grpc.pc"
    pc = system_pc.read_text()
    pc = re.sub(r"^prefix=.*$", f"prefix={prefix}", pc, flags=re.M)
    pc = re.sub(r"^includedir=.*$", "includedir=/usr/include", pc, flags=re.M)
    pc = re.sub(r"^libdir=.*$", "libdir=${prefix}/lib", pc, flags=re.M)
    pc += f"\naxiom_lifetime_capability={lock['capability']}\n"
    (pkgdir / "grpc.pc").write_text(pc)
    receipt = {"schema": "axiom-grpc-runtime-v1", "state": "BUILT", "prefix": str(prefix),
        "source_lock": artifact(LOCK), "source_archives": [artifact(archive_dir / entry["name"]) for entry in lock["archives"]],
        "patch": artifact(patch), "patched_source": artifact(source_manifest), "builder": artifact(Path(__file__)),
        "source_root": str(source), "original_system_library": artifact(original_grpc),
        "grpcxx_abi": artifact(abi_proof), "debug_abi": {"NDEBUG": False},
        "library": {**artifact(libdir / lock["soname"]), "soname": lock["soname"], "capability": lock["capability"]},
        "public_headers": headers, "dependencies": dependencies, "system_packages": versions,
        "toolchain": [artifact(cc), artifact(cxx)], "flags": flags, "commands": records,
        "compile_commands": artifact(build / "compile_commands.json"), "pkg_config": artifact(pkgdir / "grpc.pc"),
        "qualification": "Build/source/header/SONAME/capability inspection only; run server lifecycle, RPC and sanitizer gates before deployment."}
    (prefix / "axiom-grpc-runtime.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(f"Built {libdir / lock['soname']}; configure Axiom with -DAXIOM_GRPC_RUNTIME_ROOT={prefix}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        print(f"gRPC runtime build failed: {error}", file=sys.stderr)
        raise SystemExit(1)
