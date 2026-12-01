"""Make SecureClient's existing certificate setup fail closed."""

from hashlib import sha256
from pathlib import Path

Import("env")

source_path = (Path(env.subst("$PROJECT_DIR")) / "freeink-sdk/libs/network/SecureNet/src/SecureClient.cpp").resolve()
expected_hash = "d2c264bc2d235287f67cfcd550a71e4d7b6bee170c118cb6a646158cd8c3439f"
edits = (
    (
        "namespace freeink {\n",
        "namespace freeink {\n\nvoid requireVerifiedReaderTunnelTls() {}\n",
    ),
    (
        """    wolfSSL_CTX_load_verify_buffer(ctx, reinterpret_cast<const unsigned char*>(_rootCA),
                                   strlen(_rootCA), WOLFSSL_FILETYPE_PEM);""",
        """    wolfSSL_CTX_set_verify(ctx, WOLFSSL_VERIFY_PEER, nullptr);
    if (wolfSSL_CTX_load_verify_buffer(ctx, reinterpret_cast<const unsigned char*>(_rootCA),
                                       strlen(_rootCA), WOLFSSL_FILETYPE_PEM) != WOLFSSL_SUCCESS) {
      if (Serial) Serial.println("[SecureClient] Could not load the trust anchor");
      stop();
      return 0;
    }""",
    ),
    (
        "  if (!_insecure) wolfSSL_check_domain_name(ssl, host);",
        """  if (!_insecure && wolfSSL_check_domain_name(ssl, host) != WOLFSSL_SUCCESS) {
    if (Serial) Serial.println("[SecureClient] Could not require hostname verification");
    stop();
    return 0;
  }""",
    ),
)


def patch_source(build_env, node):
    source = Path(node.srcnode().get_abspath()).resolve()
    if source != source_path:
        return node

    original = source.read_bytes()
    if sha256(original).hexdigest() != expected_hash:
        raise RuntimeError("Review the reader tunnel's SecureClient adaptation for this SDK revision")

    patched = original.decode("utf-8")
    for before, after in edits:
        if patched.count(before) != 1:
            raise RuntimeError("Reader tunnel adaptation did not match SecureClient.cpp")
        patched = patched.replace(before, after, 1)

    target = Path(build_env.subst("$BUILD_DIR")) / "patched/reader-tunnel/SecureClient.cpp"
    if not target.is_file() or target.read_text(encoding="utf-8") != patched:
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(patched, encoding="utf-8")
        print(f"Patched reader tunnel SDK source: {target}")
    return build_env.File(str(target))


env.AddBuildMiddleware(patch_source, "*SecureClient.cpp")
