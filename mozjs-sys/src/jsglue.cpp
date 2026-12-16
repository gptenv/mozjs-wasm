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

typedef bool (*WantToMeasure)(JSObject* obj);
typedef size_t (*GetSize)(JSObject* obj);

WantToMeasure gWantToMeasure = nullptr;

class RustJobQueue;

struct JobQueueTraps {
  bool (*getHostDefinedData)(
      JSContext* cx, JS::MutableHandle<JSObject*> incumbentGlobal,
      JS::MutableHandle<JSObject*> optionalHostDefinedData);
  bool (*getHostDefinedGlobal)(JSContext* cx,
                               JS::MutableHandle<JSObject*> data);
  void (*runJobs)(JSContext* cx);
  void (*traceNonGCThingMicroTask)(JSTracer* trc, JS::Value* valuePtr);
};

class RustJobQueue : public JS::JobQueue {
  JobQueueTraps mTraps;
  bool draining;

 public:
  RustJobQueue(const JobQueueTraps& aTraps) : mTraps(aTraps), draining(false) {}

  virtual bool getHostDefinedData(
      JSContext* cx, JS::MutableHandle<JSObject*> incumbentGlobal,
      JS::MutableHandle<JSObject*> optionalHostDefinedData) const override {
    return mTraps.getHostDefinedData(cx, incumbentGlobal,
                                     optionalHostDefinedData);
  }
  virtual bool getHostDefinedGlobal(
      JSContext* cx, JS::MutableHandle<JSObject*> data) const override {
    return mTraps.getHostDefinedGlobal(cx, data);
  }
  virtual void runJobs(JSContext* cx) override { mTraps.runJobs(cx); }

  bool isDrainingStopped() const override { return false; }

  virtual void traceNonGCThingMicroTask(JSTracer* trc,
                                        JS::Value* valuePtr) override {
    mTraps.traceNonGCThingMicroTask(trc, valuePtr);
  }

 private:
  class SavedQueue : public JS::JobQueue::SavedJobQueue {
   public:
    explicit SavedQueue(JSContext* cx, RustJobQueue* queue)
        : cx(cx), mQueue(queue) {
      // assert that the context’s jobQueue hasn’t been changed or cleared with
      // SetJobQueue(nullptr) or DestroyContext().
      MOZ_ASSERT(JS::GetJobQueue(cx) == mQueue);

      mSavedMicroTaskQueue = JS::SaveMicroTaskQueue(cx);
      draining = mQueue->draining;
      mQueue->draining = false;
    }

    ~SavedQueue() {
      // assert that the context’s jobQueue hasn’t been changed or cleared with
      // SetJobQueue(nullptr) or DestroyContext().
      MOZ_ASSERT(JS::GetJobQueue(cx) == mQueue);

      // Check that the current queue is empty, as required by the SavedJobQueue
      // contract.
      MOZ_ASSERT(JS::GetRegularMicroTaskCount(cx) == 0);

      JS::RestoreMicroTaskQueue(cx, std::move(mSavedMicroTaskQueue));

      mQueue->draining = draining;
    }

   private:
    JSContext* cx;
    js::UniquePtr<JS::SavedMicroTaskQueue> mSavedMicroTaskQueue;
    RustJobQueue* mQueue;
    bool draining;
  };

  virtual js::UniquePtr<SavedJobQueue> saveJobQueue(JSContext* cx) override {
    auto result = js::MakeUnique<SavedQueue>(cx, this);
    if (!result) {
      // “On OOM, this should call JS_ReportOutOfMemory on the given JSContext,
      // and return a null UniquePtr.”
      //
      // When the allocation in MakeUnique() fails, the SavedQueue constructor
      // is never called, so this->mQueue is still set to the old queue.
      js::ReportOutOfMemory(cx);
      return nullptr;
    }
    return result;
  }
};

struct JSExternalStringCallbacksTraps {
  void (*latin1Finalize)(const void* privateData, JS::Latin1Char* chars);
  void (*utf16Finalize)(const void* privateData, char16_t* chars);
  size_t (*latin1SizeOfBuffer)(const void* privateData,
                               const JS::Latin1Char* chars,
                               mozilla::MallocSizeOf mallocSizeOf);
  size_t (*utf16SizeOfBuffer)(const void* privateData, const char16_t* chars,
                              mozilla::MallocSizeOf mallocSizeOf);
};

class RustJSExternalStringCallbacks final : public JSExternalStringCallbacks {
  JSExternalStringCallbacksTraps mTraps;
  void* privateData;

 public:
  RustJSExternalStringCallbacks(const JSExternalStringCallbacksTraps& aTraps,
                                void* privateData)
      : mTraps(aTraps), privateData(privateData) {}

  void finalize(JS::Latin1Char* chars) const override {
    return mTraps.latin1Finalize(privateData, chars);
  }

  void finalize(char16_t* chars) const override {
    return mTraps.utf16Finalize(privateData, chars);
  }

  size_t sizeOfBuffer(const JS::Latin1Char* chars,
                      mozilla::MallocSizeOf mallocSizeOf) const override {
    return mTraps.latin1SizeOfBuffer(privateData, chars, mallocSizeOf);
  }

  size_t sizeOfBuffer(const char16_t* chars,
                      mozilla::MallocSizeOf mallocSizeOf) const override {
    return mTraps.utf16SizeOfBuffer(privateData, chars, mallocSizeOf);
  }
};

struct ProxyTraps {
  bool (*enter)(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
                js::BaseProxyHandler::Action action, bool* bp);

  bool (*getOwnPropertyDescriptor)(
      JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
      JS::MutableHandle<JS::PropertyDescriptor> desc, bool* isNone);
  bool (*defineProperty)(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
                         JS::Handle<JS::PropertyDescriptor> desc,
                         JS::ObjectOpResult& result);
  bool (*ownPropertyKeys)(JSContext* cx, JS::HandleObject proxy,
                          JS::MutableHandleIdVector props);
  bool (*delete_)(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
                  JS::ObjectOpResult& result);

  bool (*enumerate)(JSContext* cx, JS::HandleObject proxy,
                    JS::MutableHandleIdVector props);

  bool (*getPrototypeIfOrdinary)(JSContext* cx, JS::HandleObject proxy,
                                 bool* isOrdinary,
                                 JS::MutableHandleObject protop);
  bool (*getPrototype)(JSContext* cx, JS::HandleObject proxy,
                       JS::MutableHandleObject protop);
  bool (*setPrototype)(JSContext* cx, JS::HandleObject proxy,
                       JS::HandleObject proto, JS::ObjectOpResult& result);
  bool (*setImmutablePrototype)(JSContext* cx, JS::HandleObject proxy,
                                bool* succeeded);

  bool (*preventExtensions)(JSContext* cx, JS::HandleObject proxy,
                            JS::ObjectOpResult& result);

  bool (*isExtensible)(JSContext* cx, JS::HandleObject proxy, bool* succeeded);

  bool (*has)(JSContext* cx, JS::HandleObject proxy, JS::HandleId id, bool* bp);
  bool (*get)(JSContext* cx, JS::HandleObject proxy, JS::HandleValue receiver,
              JS::HandleId id, JS::MutableHandleValue vp);
  bool (*set)(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
              JS::HandleValue v, JS::HandleValue receiver,
              JS::ObjectOpResult& result);

  bool (*call)(JSContext* cx, JS::HandleObject proxy, const JS::CallArgs& args);
  bool (*construct)(JSContext* cx, JS::HandleObject proxy,
                    const JS::CallArgs& args);

  bool (*hasOwn)(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
                 bool* bp);
  bool (*getOwnEnumerablePropertyKeys)(JSContext* cx, JS::HandleObject proxy,
                                       JS::MutableHandleIdVector props);
  bool (*nativeCall)(JSContext* cx, JS::IsAcceptableThis test,
                     JS::NativeImpl impl, JS::CallArgs args);
  bool (*objectClassIs)(JS::HandleObject obj, js::ESClass classValue,
                        JSContext* cx);
  const char* (*className)(JSContext* cx, JS::HandleObject proxy);
  JSString* (*fun_toString)(JSContext* cx, JS::HandleObject proxy,
                            bool isToString);
  // bool (*regexp_toShared)(JSContext *cx, JS::HandleObject proxy, RegExpGuard
  // *g);
  bool (*boxedValue_unbox)(JSContext* cx, JS::HandleObject proxy,
                           JS::MutableHandleValue vp);
  bool (*defaultValue)(JSContext* cx, JS::HandleObject obj, JSType hint,
                       JS::MutableHandleValue vp);
  void (*trace)(JSTracer* trc, JSObject* proxy);
  void (*finalize)(JS::GCContext* cx, JSObject* proxy);
  size_t (*objectMoved)(JSObject* proxy, JSObject* old);

  bool (*isCallable)(JSObject* obj);
  bool (*isConstructor)(JSObject* obj);

  // getElements

  // weakmapKeyDelegate
  // isScripted
};

typedef void (*InvokeScriptPreparerHook)(
    JS::HandleObject global, js::ScriptEnvironmentPreparer::Closure& closure);

struct RustEnvironmentPreparer : public js::ScriptEnvironmentPreparer {
  explicit RustEnvironmentPreparer(InvokeScriptPreparerHook hook)
      : invokeScriptPreparerHook(hook) {}
  void invoke(JS::HandleObject global, Closure& closure) override {
    MOZ_ASSERT(JS_IsGlobalObject(global));

    if (invokeScriptPreparerHook) {
      invokeScriptPreparerHook(global, closure);
    }
  }

 private:
  InvokeScriptPreparerHook invokeScriptPreparerHook;
};

void RegisterScriptEnvironmentPreparer(JSContext* cx,
                                       InvokeScriptPreparerHook hook) {
  js::SetScriptEnvironmentPreparer(cx, new RustEnvironmentPreparer(hook));
}

bool RunScriptEnvironmentPreparerClosure(
    JSContext* cx, js::ScriptEnvironmentPreparer::Closure& closure) {
  MOZ_ASSERT(!JS_IsExceptionPending(cx));

  bool result = closure(cx);

  if (result) {
    MOZ_ASSERT(!JS_IsExceptionPending(cx));
  }

  return result;
}

static int HandlerFamily;

#define DEFER_TO_TRAP_OR_BASE_CLASS(_base)                                    \
                                                                              \
  /* Standard internal methods. */                                            \
  virtual bool enumerate(JSContext* cx, JS::HandleObject proxy,               \
                         JS::MutableHandleIdVector props) const override {    \
    return mTraps.enumerate ? mTraps.enumerate(cx, proxy, props)              \
                            : _base::enumerate(cx, proxy, props);             \
  }                                                                           \
                                                                              \
  virtual bool has(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,    \
                   bool* bp) const override {                                 \
    return mTraps.has ? mTraps.has(cx, proxy, id, bp)                         \
                      : _base::has(cx, proxy, id, bp);                        \
  }                                                                           \
                                                                              \
  virtual bool get(JSContext* cx, JS::HandleObject proxy,                     \
                   JS::HandleValue receiver, JS::HandleId id,                 \
                   JS::MutableHandleValue vp) const override {                \
    return mTraps.get ? mTraps.get(cx, proxy, receiver, id, vp)               \
                      : _base::get(cx, proxy, receiver, id, vp);              \
  }                                                                           \
                                                                              \
  virtual bool set(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,    \
                   JS::HandleValue v, JS::HandleValue receiver,               \
                   JS::ObjectOpResult& result) const override {               \
    return mTraps.set ? mTraps.set(cx, proxy, id, v, receiver, result)        \
                      : _base::set(cx, proxy, id, v, receiver, result);       \
  }                                                                           \
                                                                              \
  virtual bool call(JSContext* cx, JS::HandleObject proxy,                    \
                    const JS::CallArgs& args) const override {                \
    return mTraps.call ? mTraps.call(cx, proxy, args)                         \
                       : _base::call(cx, proxy, args);                        \
  }                                                                           \
                                                                              \
  virtual bool construct(JSContext* cx, JS::HandleObject proxy,               \
                         const JS::CallArgs& args) const override {           \
    return mTraps.construct ? mTraps.construct(cx, proxy, args)               \
                            : _base::construct(cx, proxy, args);              \
  }                                                                           \
                                                                              \
  /* Spidermonkey extensions. */                                              \
  virtual bool hasOwn(JSContext* cx, JS::HandleObject proxy, JS::HandleId id, \
                      bool* bp) const override {                              \
    return mTraps.hasOwn ? mTraps.hasOwn(cx, proxy, id, bp)                   \
                         : _base::hasOwn(cx, proxy, id, bp);                  \
  }                                                                           \
                                                                              \
  virtual bool getOwnEnumerablePropertyKeys(                                  \
      JSContext* cx, JS::HandleObject proxy, JS::MutableHandleIdVector props) \
      const override {                                                        \
    return mTraps.getOwnEnumerablePropertyKeys                                \
               ? mTraps.getOwnEnumerablePropertyKeys(cx, proxy, props)        \
               : _base::getOwnEnumerablePropertyKeys(cx, proxy, props);       \
  }                                                                           \
                                                                              \
  virtual bool nativeCall(JSContext* cx, JS::IsAcceptableThis test,           \
                          JS::NativeImpl impl, const JS::CallArgs& args)      \
      const override {                                                        \
    return mTraps.nativeCall ? mTraps.nativeCall(cx, test, impl, args)        \
                             : _base::nativeCall(cx, test, impl, args);       \
  }                                                                           \
                                                                              \
  virtual const char* className(JSContext* cx, JS::HandleObject proxy)        \
      const override {                                                        \
    return mTraps.className ? mTraps.className(cx, proxy)                     \
                            : _base::className(cx, proxy);                    \
  }                                                                           \
                                                                              \
  virtual JSString* fun_toString(JSContext* cx, JS::HandleObject proxy,       \
                                 bool isToString) const override {            \
    return mTraps.fun_toString ? mTraps.fun_toString(cx, proxy, isToString)   \
                               : _base::fun_toString(cx, proxy, isToString);  \
  }                                                                           \
                                                                              \
  virtual bool boxedValue_unbox(JSContext* cx, JS::HandleObject proxy,        \
                                JS::MutableHandleValue vp) const override {   \
    return mTraps.boxedValue_unbox ? mTraps.boxedValue_unbox(cx, proxy, vp)   \
                                   : _base::boxedValue_unbox(cx, proxy, vp);  \
  }                                                                           \
                                                                              \
  virtual void trace(JSTracer* trc, JSObject* proxy) const override {         \
    mTraps.trace ? mTraps.trace(trc, proxy) : _base::trace(trc, proxy);       \
  }                                                                           \
                                                                              \
  virtual void finalize(JS::GCContext* context, JSObject* proxy)              \
      const override {                                                        \
    mTraps.finalize ? mTraps.finalize(context, proxy)                         \
                    : _base::finalize(context, proxy);                        \
  }                                                                           \
                                                                              \
  virtual size_t objectMoved(JSObject* proxy, JSObject* old) const override { \
    return mTraps.objectMoved ? mTraps.objectMoved(proxy, old)                \
                              : _base::objectMoved(proxy, old);               \
  }                                                                           \
                                                                              \
  virtual bool isCallable(JSObject* obj) const override {                     \
    return mTraps.isCallable ? mTraps.isCallable(obj) : _base::isCallable(obj); \
  }                                                                           \
                                                                              \
  virtual bool isConstructor(JSObject* obj) const override {                  \
    return mTraps.isConstructor ? mTraps.isConstructor(obj)                   \
                                : _base::isConstructor(obj);                  \
  }                                                                           \
                                                                              \
  virtual bool getElements(JSContext* cx, JS::HandleObject proxy,             \
                           uint32_t begin, uint32_t end,                       \
                           ElementAdder* adder) const override {              \
    return mTraps.getElements                                                 \
               ? mTraps.getElements(cx, proxy, begin, end, adder)             \
               : _base::getElements(cx, proxy, begin, end, adder);            \
  }                                                                           \
                                                                              \
  virtual JSObject* weakmapKeyDelegate(JSObject* proxy) const override {      \
    return mTraps.weakmapKeyDelegate ? mTraps.weakmapKeyDelegate(proxy)       \
                                     : _base::weakmapKeyDelegate(proxy);      \
  }                                                                           \
                                                                              \
  virtual bool isScripted() const override {                                  \
    return mTraps.isScripted ? mTraps.isScripted() : _base::isScripted();     \
  }                                                                           \
                                                                              \
  /* Standard internal methods. */                                            \
  virtual bool getOwnPropertyDescriptor(                                      \
      JSContext* cx, JS::HandleObject proxy, JS::HandleId id,                 \
      JS::MutableHandle<JS::PropertyDescriptor> desc, bool* isNone)           \
      const override {                                                        \
    return mTraps.getOwnPropertyDescriptor                                    \
               ? mTraps.getOwnPropertyDescriptor(cx, proxy, id, desc, isNone) \
               : _base::getOwnPropertyDescriptor(cx, proxy, id, desc,         \
                                                  isNone);                    \
  }                                                                           \
                                                                              \
  virtual bool defineProperty(JSContext* cx, JS::HandleObject proxy,          \
                              JS::HandleId id,                                \
                              JS::Handle<JS::PropertyDescriptor> desc,        \
                              JS::ObjectOpResult& result) const override {    \
    return mTraps.defineProperty                                              \
               ? mTraps.defineProperty(cx, proxy, id, desc, result)           \
               : _base::defineProperty(cx, proxy, id, desc, result);          \
  }                                                                           \
                                                                              \
  virtual bool ownPropertyKeys(JSContext* cx, JS::HandleObject proxy,         \
                               JS::MutableHandleIdVector props)               \
      const override {                                                        \
    return mTraps.ownPropertyKeys                                             \
               ? mTraps.ownPropertyKeys(cx, proxy, props)                     \
               : _base::ownPropertyKeys(cx, proxy, props);                    \
  }                                                                           \
                                                                              \
  virtual bool delete_(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,\
                       JS::ObjectOpResult& result) const override {           \
    return mTraps.delete_ ? mTraps.delete_(cx, proxy, id, result)             \
                          : _base::delete_(cx, proxy, id, result);            \
  }                                                                           \
                                                                              \
  virtual bool preventExtensions(JSContext* cx, JS::HandleObject proxy,       \
                                 JS::ObjectOpResult& result) const override { \
    return mTraps.preventExtensions                                           \
               ? mTraps.preventExtensions(cx, proxy, result)                  \
               : _base::preventExtensions(cx, proxy, result);                 \
  }                                                                           \
                                                                              \
  virtual bool isExtensible(JSContext* cx, JS::HandleObject proxy,            \
                            bool* succeeded) const override {                 \
    return mTraps.isExtensible ? mTraps.isExtensible(cx, proxy, succeeded)    \
                               : _base::isExtensible(cx, proxy, succeeded);   \
  }                                                                           \
                                                                              \
  virtual bool getPrototypeIfOrdinary(JSContext* cx, JS::HandleObject proxy,  \
                                      bool* isOrdinary,                       \
                                      JS::MutableHandleObject protop)         \
      const override {                                                        \
    return mTraps.getPrototypeIfOrdinary                                      \
               ? mTraps.getPrototypeIfOrdinary(cx, proxy, isOrdinary, protop) \
               : _base::getPrototypeIfOrdinary(cx, proxy, isOrdinary,         \
                                                protop);                      \
  }                                                                           \
                                                                              \
  virtual bool getPrototype(JSContext* cx, JS::HandleObject proxy,            \
                            JS::MutableHandleObject protop) const override {  \
    return mTraps.getPrototype ? mTraps.getPrototype(cx, proxy, protop)       \
                               : _base::getPrototype(cx, proxy, protop);      \
  }                                                                           \
                                                                              \
  virtual bool setPrototype(JSContext* cx, JS::HandleObject proxy,            \
                            JS::HandleObject proto,                           \
                            JS::ObjectOpResult& result) const override {      \
    return mTraps.setPrototype                                                \
               ? mTraps.setPrototype(cx, proxy, proto, result)                \
               : _base::setPrototype(cx, proxy, proto, result);               \
  }                                                                           \
                                                                              \
  virtual bool setImmutablePrototype(JSContext* cx, JS::HandleObject proxy,   \
                                     bool* succeeded) const override {        \
    return mTraps.setImmutablePrototype                                       \
               ? mTraps.setImmutablePrototype(cx, proxy, succeeded)           \
               : _base::setImmutablePrototype(cx, proxy, succeeded);          \
  }                                                                           \
                                                                              \
  virtual bool enter(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,  \
                     js::BaseProxyHandler::Action action, bool* bp)           \
      const override {                                                        \
    return mTraps.enter ? mTraps.enter(cx, proxy, id, action, bp)             \
                        : _base::enter(cx, proxy, id, action, bp);            \
  }                                                                           \
