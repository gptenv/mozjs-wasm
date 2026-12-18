/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

use core::ffi::c_char;
use core::ffi::c_void;
use core::ffi::CStr;
use icu_collections::codepointinvlist::CodePointInversionListBuilder;

extern "C" {
    fn js_irregexp_add_range_to_zone_list(
        list: *mut c_void,
        zone: *mut c_void,
        start: u32,
        inclusive_end: u32,
    );
}

#[no_mangle]
pub unsafe extern "C" fn mozilla_properties_glue_add_property_ranges(
    list: *mut c_void,
    zone: *mut c_void,
    name: *const c_char,
    negate: bool,
    needs_case_folding: bool,
) -> bool {
    let name = CStr::from_ptr(name).to_bytes();
    // For now, let's use ICU4X to handle only what we no longer
    // have ICU4C support for.
    match name {
        b"ASCII" => {
            // TODO: implement
        }
        _ => {}
    }
    true
}
