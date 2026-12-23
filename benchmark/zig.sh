# The compiler runs on the build host, even when targeting the other architecture.
# SHA-256 from https://ziglang.org/download/index.json
zig_version=0.17.1
zig_dist=zig-$(uname -m)-linux-$zig_version
case $(uname -m) in
  x86_64) zig_sha256=3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a ;;
  aarch64) zig_sha256=a1546d5646eb184437918d6635ca6b762a0e889eac09cef720ee7a1ed3fe7795 ;;
  *) echo "Unsupported Zig build host: $(uname -m)" >&2; exit 1 ;;
esac
