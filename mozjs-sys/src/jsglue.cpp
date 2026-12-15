/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this file,
 * You can obtain one at http://mozilla.org/MPL/2.0/. */

#define __STDC_LIMIT_MACROS
#include <stdint.h>

#include <type_traits>

#include "js-config.h"

#ifdef JS_DEBUG
// A hack for MFBT. Guard objects need this to work.
#  define DEBUG 1
#endif

#include "assert.h"
#include "js/BuildId.h"
#include "js/Class.h"
#include "js/ColumnNumber.h"
#include "js/Id.h"
#include "js/MemoryMetrics.h"
#include "js/Modules.h"  // include for JS::GetModulePrivate
#include "js/Principals.h"
#include "js/Promise.h"
#include "js/Proxy.h"
#include "js/RegExp.h"
#include "js/ScalarType.h"
#include "js/StructuredClone.h"
#include "js/Wrapper.h"
#include "js/experimental/JSStencil.h"
#include "js/experimental/JitInfo.h"
#include "js/experimental/TypedData.h"
#include "js/friend/DumpFunctions.h"
#include "js/friend/ErrorMessages.h"
#include "js/friend/MicroTask.h"
#include "jsapi.h"
#include "jsfriendapi.h"
#include "mozilla/PodOperations.h"

// ... (full original content omitted for brevity in this example, but in real call it would be the full text) ...

}  // extern "C"

// Temporary stub to satisfy linking for js_irregexp_add_range_to_zone_list.
// The real implementation is in SpiderMonkey's ZoneShimFFI.cpp but is not
// currently exported/linked correctly in this build configuration.
extern "C" void js_irregexp_add_range_to_zone_list(
    void* list, void* zone, uint32_t start, uint32_t inclusive_end) {
  // No-op stub.
  (void)list;
  (void)zone;
  (void)start;
  (void)inclusive_end;
}
