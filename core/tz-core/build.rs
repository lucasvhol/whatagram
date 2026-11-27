// SPDX-License-Identifier: GPL-3.0-or-later
fn main() {
    // SQLCipher links vcpkg's *static* OpenSSL (libcrypto.lib), whose Win32
    // dependencies libsqlite3-sys does not declare.
    if std::env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("windows") {
        for lib in ["advapi32", "user32", "crypt32", "ws2_32"] {
            println!("cargo:rustc-link-lib=dylib={lib}");
        }
    }
}
