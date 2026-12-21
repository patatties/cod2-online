#pragma once
// SEH guard for our own steps in the Direct3D9 start-up path (renderer.cpp, framepacing.cpp). A fault in such a step
// is logged ("d3d: exception 0x... in <step> at <address> (<module>+0x<offset>)") and the caller goes on without it.
// Never wrap a call the game itself asked for (Direct3DCreate9, CreateDevice, Reset): the log lines around those calls
// show whether the crash is inside d3d9.
#include <type_traits>

namespace d3dguard {

// Runs fn(ctx); false if it raised an exception. C++ destructors of the faulting step do not run (/EHsc).
bool run(const char* step, void (*fn)(void*), void* ctx);

template <class F> bool step(const char* name, F&& f) {
    typedef typename std::remove_reference<F>::type Fn;
    return run(name, [](void* p) { (*(Fn*)p)(); }, (void*)&f);
}

void selfTest();  // raises an access violation inside a guard and checks that it is caught

}  // namespace d3dguard
