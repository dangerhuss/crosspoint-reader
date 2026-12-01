#!/bin/sh
set -eu

cd "$(dirname "$0")/../.."
build_dir=$(mktemp -d "${TMPDIR:-/tmp}/crosspoint-reader-tunnel-tests.XXXXXX")
trap 'rm -rf "$build_dir"' EXIT

python3 - "$build_dir" <<'PY'
from pathlib import Path
import runpy
import sys


class Source:
    def __init__(self, path):
        self.path = path

    def srcnode(self):
        return self

    def get_abspath(self):
        return str(self.path)


class Environment:
    def subst(self, name):
        return str(Path.cwd()) if name == "$PROJECT_DIR" else sys.argv[1]

    def Prepend(self, **kwargs):
        self.prepend = kwargs

    def AddBuildMiddleware(self, callback, pattern):
        assert pattern == "*SecureClient.cpp"
        self.patch = callback

    def File(self, path):
        return Path(path)


env = Environment()
script = runpy.run_path("scripts/patch_reader_tunnel_sdk.py", init_globals={"Import": lambda _: None, "env": env})
source = script["source_path"]
original = source.read_bytes()
target = env.patch(env, Source(source))
assert target != source and source.read_bytes() == original
generated = target.read_text()
assert "wolfSSL_CTX_set_verify(ctx, WOLFSSL_VERIFY_PEER" in generated
assert "WOLFSSL_FILETYPE_PEM) != WOLFSSL_SUCCESS" in generated
assert "wolfSSL_check_domain_name(ssl, host) != WOLFSSL_SUCCESS" in generated
assert "void requireReaderEgressPolicy()" in generated
assert "hints.ai_family = AF_INET" in generated
assert "connectWithMethod(host, port, address, false)" in generated
assert "connectWithMethod(host, port, address, true)" in generated
assert "_transport.connect(address, port)" in generated
assert "_transport.connect(host, port)" not in generated
assert "WOLFSSL_VERIFY_NONE" not in generated
clock_wait = generated.index("if (!trustedtime::hasUsableWallClock())")
assert generated.index("if (!resolvePublicAddress(host, address))") < clock_wait
assert clock_wait < generated.index("connectWithMethod(host, port, address, false)")
assert "trustedtime::startSync()" in generated
assert "std::min<uint32_t>(getTimeout(), MAX_CLOCK_WAIT_MS)" in generated
include = script["include_dir"]
assert env.prepend["CPPFLAGS"] == ["-I", str(include)]
assert "readerEgress::allowedUrlHost" in (include / "SecureHttpClient.h").read_text()
assert "guarded_method" in script
assert script["guarded_method"] in (include / "SecureClient.h").read_text()
PY

sdk_dir=freeink-sdk/libs/network/SecureNet
c++ -std=c++17 -Wall -Wextra -Werror -I"$sdk_dir/test/host/stubs" -I"$build_dir/patched/reader-tunnel/include" -I"$sdk_dir/include" \
  -Itest/reader_tunnel/stubs -Ilib/ReaderTunnel \
  test/reader_tunnel/TunnelDownloadTest.cpp lib/ReaderTunnel/ReaderTunnel.cpp \
  -o "$build_dir/tunnel_test"
"$build_dir/tunnel_test"
