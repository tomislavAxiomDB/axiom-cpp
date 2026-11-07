# Local Release packages

`build_package.py` packages an existing, qualified Release build. It does not
compile the engine, install host packages, create databases or start services.
The current outputs are a relocatable prefix tarball and a Debian package with
the same daemon, corrected private gRPC runtime and protocol definition.

```sh
python3 server/packaging/build_package.py --build "$QUALIFIED_RELEASE_BUILD" \
  --output "$FRESH_PACKAGE_DIRECTORY" --version "$LOCAL_VERSION" \
  --source-date-epoch "$SOURCE_DATE_EPOCH"
```

Run it under the project's benchmark lock. The output directory must be fresh
and on the artifact filesystem. The builder requires Linux x86-64, CMake,
binutils and Debian package tools. It verifies Release `-O3`, rejects sanitizer
flags in the native core, strips only staged copies, and records input hashes.
It preserves the compiled CPU profile and all engine settings.

The installed daemon resolves its corrected `libgrpc.so.29` from
`$ORIGIN/../lib/axiom`. The builder checks that capability and the complete ELF
loader closure. System libraries stay external; the Debian package pins the
installed runtime package versions. `share/axiom/runtime-inventory.json`
records their paths, versions and checksums.

`collect_notices.py` additionally records source-file hashes for the supplied
Axiom/Rinne snapshot and pinned source dependencies, the private gRPC source
lock, and available source/runtime copyright notices. Supply the qualified
build view, its qualification receipt and the corresponding runtime inventory:

```sh
python3 server/packaging/collect_notices.py --build "$QUALIFIED_RELEASE_BUILD" \
  --qualification "$QUALIFICATION_RECEIPT" \
  --runtime-inventory "$QUALIFIED_RUNTIME_INVENTORY" --output "$NEW_NOTICES_DIRECTORY"
```

Pass `--source-notices "$NEW_NOTICES_DIRECTORY"` to the package builder to
include those records. It verifies the exact executable, runtime inventory and
notice-file hashes before packaging. Missing top-level notices are recorded;
the collector does not assign Axiom or vendored code a license. This inventory
is not a determination that a package can be publicly distributed.

Extract the tarball to a selected prefix, or inspect/extract the Debian package
with `dpkg-deb`. No install scripts or automatic service activation are included.
Run the daemon against an existing database using its explicit configuration;
see [the server guide](../../docs/production/server.md). Use the Python SDK wheel
for `axiomsh`; its Python runtime dependencies are independent of the daemon.

The qualified local artifacts retain `-march=native` and the current Ubuntu
runtime. They are not a portable CPU-baseline release. A portable build profile
needs explicit approval and separate qualification. RPM/OCI execution, signing,
public distribution, unresolved project/vendor licensing and host service deployment remain
separate release work. No license is inferred from a missing repository license.

Qualification compares extracted tar/deb files, relocates the tar prefix,
checks the relocated loader, and runs the installed shell against that daemon,
including durable receipt reuse, transactions, namespace changes and restart.
Successful packaging does not replace power-loss, upgrade, soak or network
performance qualification.
