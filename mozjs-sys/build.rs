/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

use bindgen::callbacks::ParseCallbacks;
use bindgen::{CodegenConfig, RustTarget};
use std::ffi::{OsStr, OsString};
use std::fmt::Write;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::{env, fs};
use walkdir::WalkDir;

const ENV_VARS: &'static [&'static str] = &[
    "AR",
    "AS",
    "CC",
    "CFLAGS",
    "CPP",
    "CPPFLAGS",
    "CXX",
    "CXXFLAGS",
    "MAKE",
    "MOZBUILD_STATE_PATH",
    "MOZTOOLS_PATH",
    "MOZJS_ARCHIVE",
    "MOZJS_CREATE_ARCHIVE",
    "MOZJS_FORCE_RERUN",
    "MOZJS_FROM_SOURCE",
    "PYTHON",
    "STLPORT_LIBS",
    "SERVO_WASI_SDK_DIR",
    "WASI_SYSROOT",
];

// For `cc-rs`, `TARGET_XX` variables override non prefixed variables,
// so we should mimic this behavior when building spidermonkey to have a consistent experience.
const SM_TARGET_ENV_VARS: &'static [&'static str] = &[
    "AR",
    "AS",
    "CC",
    "CFLAGS",
    "CPP",
    "CPPFLAGS",
    "CXX",
    "CXXFLAGS",
    "READELF",
    "OBJCOPY",
    "WASI_SDK_PATH",
];

const EXTRA_FILES: &'static [&'static str] = &["makefile.cargo"];

/// The version of moztools we expect.
#[cfg(windows)]
const MOZTOOLS_VERSION: &str = "4.0";

fn main() {
    // https://github.com/servo/mozjs/issues/113
    env::set_var("MOZCONFIG", "");

    // https://github.com/servo/servo/issues/14759
    env::set_var("MOZ_NO_DEBUG_RTL", "1");

    if let Some(path) = wasi_sdk() {
        env::set_var(
            "WASI_SYSROOT",
            PathBuf::from(&path).join("share").join("wasi-sysroot"),
        );
        env::set_var("TARGET_CC", PathBuf::from(&path).join("bin").join("clang"));
        env::set_var(
            "TARGET_CXX",
            PathBuf::from(&path).join("bin").join("clang++"),
        );
    }

    let out_dir = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    let build_dir = out_dir.join("build");

    // Check if we can link with pre-built archive, and decide if it needs to build from source.
    let mut build_from_source = should_build_from_source();
    if !build_from_source {
        if let Ok(archive) = env::var("MOZJS_ARCHIVE") {
            // If the archive variable is present, assume it's a URL base to download from.
            let archive =
                archive::download_archive(Some(&archive)).unwrap_or(PathBuf::from(archive));
            // Panic directly since the archive is specified manually.
            archive::decompress_static_lib(&archive, &build_dir).unwrap();
        } else {
            let result = archive::download_archive(None)
                .and_then(|archive| archive::decompress_static_lib(&archive, &build_dir));
            if let Err(e) = result {
                println!("cargo:warning=Failed to link pre-built archive by {e}. Building from source instead.");
                build_from_source = true;
            }
        }

        if !build_from_source {
            link_static_lib_binaries(&build_dir);
            link_bindgen_static_lib_binaries(&build_dir);
        }
    }

    if build_from_source {
        fs::create_dir_all(&build_dir).expect("could not create build dir");
        // TODO: use this and remove `no-rust-unicode-bidi.patch`
        // cbindgen_bidi(&build_dir);
        build_spidermonkey(&build_dir);
        build(&build_dir, BuildTarget::JSApi);
        build_bindings(&build_dir, BuildTarget::JSApi);
        build(&build_dir, BuildTarget::JSGlue);
        build_bindings(&build_dir, BuildTarget::JSGlue);

        // If this env variable is set, create the compressed tarball of spidermonkey.
        if env::var_os("MOZJS_CREATE_ARCHIVE").is_some() {
            archive::compress_static_lib(&build_dir)
                .expect("Failed to compress static lib binaries.");
        }
    }

    if env::var_os("MOZJS_FORCE_RERUN").is_none() {
        for var in ENV_VARS {
            println!("cargo:rerun-if-env-changed={}", var);
        }

        for entry in WalkDir::new("mozjs") {
            let entry = entry.unwrap();
            let path = entry.path();
            if !ignore(path) {
                println!("cargo:rerun-if-changed={}", path.display());
            }
        }

        for file in EXTRA_FILES {
            println!("cargo:rerun-if-changed={}", file);
        }
    }
}
