// resource.c - iigs/resource.h implementation.  Phase 3.4 STUB-ONLY
// landing.
//
// Phase 1.1 (GS/OS fopen hang on 6.0.2) blocks the live runtime path.
// ResourceStartUp + OpenResourceFile reaches the same blocking code,
// so all three entry points (init, load, size) return RES_ERR_BLOCKED
// unless the build defines IIGS_RESOURCE_RUNTIME_ENABLED=1.  When that
// flips on (Phase 1.1 lands), the toolbox calls below activate and the
// typed wrappers route through the real Resource Manager.
//
// HLock semantics:
//   LoadResource (toolbox 0x0E1E) returns a HANDLE - a pointer to a
//   master pointer in Memory-Manager-relocatable storage.  Until you
//   call HLock(handle), any subsequent toolbox call can compact the
//   heap and move the underlying bytes.  The typed wrappers DO NOT
//   call HLock for the caller; that is the caller's responsibility
//   per the contract in iigs/resource.h.
//
// Why we stub instead of returning best-effort answers:
//   A real LoadResource that silently returned NULL would be ambiguous
//   with "resource not found".  RES_ERR_BLOCKED lets the demo + smoke
//   harness distinguish "Phase 1.1 hasn't landed" from "your TYPECODE_ID
//   bundle was missing a resource".  Once Phase 1.1 lands, callers see
//   the real error codes (RES_ERR_NOT_FOUND, RES_ERR_TOOLBOX) instead.

#include "iigs/resource.h"
#include "iigs/toolbox.h"


// Set to non-zero by a successful resourceProbeInit() call.  Read by
// resourceRuntimeEnabled() to report status without re-running init.
// In the stub-only landing this never reaches 1 because the runtime
// path is compiled out.
static int gResourceReady = 0;


// Cached refNum from OpenResourceFile.  Populated only when the
// runtime path is enabled.  unsigned short to match the toolbox
// signature (refNum is a 16-bit GS/OS fileID).
static unsigned short gResourceRefNum = 0;


// Stub flag to keep the unused-static-warning quiet when the runtime
// path is compiled out.  The compiler folds the function bodies below
// to constant returns under -O2 anyway; this just keeps -Wunused happy
// across both build modes.
static void touchUnused(void) {
    (void)gResourceRefNum;
}


#if IIGS_RESOURCE_RUNTIME_ENABLED
// Path passed to OpenResourceFile.  When the runtime path is live the
// expectation is that this is the application's own pathname (the OMF
// the Loader launched), so OpenResourceFile attaches to the file's
// resource fork.  GS/OS holds the boot pathname in a known low-memory
// vector; we resolve it at init time and cache here.
//
// The exact pathname-resolution sequence is intentionally NOT implemented
// in this stub-only landing - it is part of the Phase 1.1 unblock work
// (the same code that fixes fopen will plumb the pathname through).
static char gOwnPathName[256] = { 0 };
#endif


int resourceProbeInit(void) {
    touchUnused();
#if IIGS_RESOURCE_RUNTIME_ENABLED
    // Live path - placeholder until Phase 1.1 lands.  We deliberately
    // do not call ResourceStartUp here in the stub-only landing because
    // (a) it requires MMStartUp to have run already and (b) calling
    // ResourceStartUp on a userId we don't own would corrupt the
    // toolbox's per-app state.  Phase 1.1's actual implementation will
    // look like:
    //   MMStartUp();
    //   TLStartUp();
    //   ResourceStartUp(myUserId);
    //   gResourceRefNum = OpenResourceFile(0x0001, NULL, gOwnPathName);
    //   gResourceReady = (gResourceRefNum != 0) ? 1 : 0;
    return RES_ERR_BLOCKED;
#else
    return RES_ERR_BLOCKED;
#endif
}


int resourceRuntimeEnabled(void) {
    return gResourceReady;
}


void **iigsLoadResource(IigsResTypeT resType, IigsResIdT resId, int *err) {
    (void)resType;
    (void)resId;
#if IIGS_RESOURCE_RUNTIME_ENABLED
    if (!gResourceReady) {
        if (err) {
            *err = RES_ERR_NOT_STARTED;
        }
        return (void **)0;
    }
    // Phase 1.1 will plug LoadResource(resType, resId) here.  Toolbox
    // pushes 4-byte ID as a long, returns handle in PHA slot.  Caller
    // must HLock() before dereferencing (see header notes).
    void **h = (void **)LoadResource((unsigned short)resType, (long)resId);
    if (!h) {
        if (err) {
            *err = RES_ERR_NOT_FOUND;
        }
        return (void **)0;
    }
    if (err) {
        *err = RES_OK;
    }
    return h;
#else
    if (err) {
        *err = RES_ERR_BLOCKED;
    }
    return (void **)0;
#endif
}


uint32_t iigsGetResourceSize(IigsResTypeT resType, IigsResIdT resId,
                             int *err) {
    (void)resType;
    (void)resId;
#if IIGS_RESOURCE_RUNTIME_ENABLED
    if (!gResourceReady) {
        if (err) {
            *err = RES_ERR_NOT_STARTED;
        }
        return 0;
    }
    // GetResourceSize returns a 32-bit byte count via the toolbox.
    uint32_t sz = (uint32_t)GetResourceSize((unsigned short)resType,
                                            (long)resId);
    if (err) {
        *err = (sz == 0) ? RES_ERR_NOT_FOUND : RES_OK;
    }
    return sz;
#else
    if (err) {
        *err = RES_ERR_BLOCKED;
    }
    return 0;
#endif
}
