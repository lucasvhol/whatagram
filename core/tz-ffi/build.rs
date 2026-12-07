// SPDX-License-Identifier: GPL-3.0-or-later
//
// Generates the C++ side of the cxx bridge and compiles its glue into this
// static library. The generated headers (rust/cxx.h, tz-ffi/src/lib.rs.h) are
// copied to $TZ_CXX_INCLUDE_DIR when set (CMake sets it through Corrosion), so
// C++ targets get a stable include path independent of cargo's hashed dirs.
use std::path::{Path, PathBuf};

fn copy_tree(from: &Path, to: &Path) -> std::io::Result<()> {
    std::fs::create_dir_all(to)?;
    for entry in std::fs::read_dir(from)? {
        let entry = entry?;
        let target = to.join(entry.file_name());
        // cxx-build may leave symlinks; follow them by reading metadata.
        if std::fs::metadata(entry.path())?.is_dir() {
            copy_tree(&entry.path(), &target)?;
        } else {
            let bytes = std::fs::read(entry.path())?;
            if std::fs::read(&target).ok().as_deref() != Some(&bytes[..]) {
                std::fs::write(&target, bytes)?;
            }
        }
    }
    Ok(())
}

fn main() {
    cxx_build::bridge("src/lib.rs")
        .std("c++20")
        .compile("tz_ffi_bridge");
    println!("cargo:rerun-if-changed=src/lib.rs");
    println!("cargo:rerun-if-env-changed=TZ_CXX_INCLUDE_DIR");
    println!("cargo:rerun-if-env-changed=WHATAGRAM_VERSION");

    if let Some(dest) = std::env::var_os("TZ_CXX_INCLUDE_DIR") {
        let out = PathBuf::from(std::env::var_os("OUT_DIR").unwrap());
        copy_tree(&out.join("cxxbridge").join("include"), Path::new(&dest))
            .expect("copy cxx headers to TZ_CXX_INCLUDE_DIR");
    }
}
