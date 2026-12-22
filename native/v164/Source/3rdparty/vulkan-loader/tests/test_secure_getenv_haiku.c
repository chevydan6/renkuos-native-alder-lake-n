/* SPDX-License-Identifier: MIT */
/*
 * Regression for the Haiku implementation of loader_secure_getenv().
 * Compile this against the pinned Vulkan-Loader source after applying the
 * RenkuOS Haiku patch. The API headers are preincluded before __HAIKU__ is
 * enabled so this host-side harness can substitute the process ID calls.
 */
#include <assert.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/types.h>

#include "loader_environment.h"
#include "loader.h"
#include "allocation.h"
#include "log.h"
#include "stack_allocation.h"

static uid_t sRealUID = 1000;
static uid_t sEffectiveUID = 1000;
static uid_t sSavedUID = 1000;
static gid_t sRealGID = 1000;
static gid_t sEffectiveGID = 1000;
static gid_t sSavedGID = 1000;
static int sGetresUIDResult = 0;
static int sGetresGIDResult = 0;

uid_t test_getuid(void) { return sRealUID; }
uid_t test_geteuid(void) { return sEffectiveUID; }
gid_t test_getgid(void) { return sRealGID; }
gid_t test_getegid(void) { return sEffectiveGID; }
int test_getresuid(uid_t* ruid, uid_t* euid, uid_t* suid) {
    if (sGetresUIDResult != 0) return sGetresUIDResult;
    *ruid = sRealUID;
    *euid = sEffectiveUID;
    *suid = sSavedUID;
    return 0;
}
int test_getresgid(gid_t* rgid, gid_t* egid, gid_t* sgid) {
    if (sGetresGIDResult != 0) return sGetresGIDResult;
    *rgid = sRealGID;
    *egid = sEffectiveGID;
    *sgid = sSavedGID;
    return 0;
}

void loader_log(const struct loader_instance* inst, VkFlags msgType, int32_t msgCode, const char* format, ...) {
    (void)inst;
    (void)msgType;
    (void)msgCode;
    (void)format;
}

#define getuid test_getuid
#define geteuid test_geteuid
#define getgid test_getgid
#define getegid test_getegid
#define getresuid test_getresuid
#define getresgid test_getresgid
#define __HAIKU__ 1
#include "loader_environment.c"
#undef __HAIKU__

int main(void) {
    const char* name = "VK_LAYER_PATH";
    struct loader_instance* instance = NULL;

    if (setenv(name, "/tmp/untrusted-layer", 1) != 0) return 1;

    /* Ordinary processes may use the configured environment override. */
    assert(loader_secure_getenv(name, instance) != NULL);

    /* Set-user-ID and set-group-ID elevation must suppress it. */
    sEffectiveUID = 0;
    assert(loader_secure_getenv(name, instance) == NULL);
    sEffectiveUID = sRealUID;

    sEffectiveGID = 0;
    assert(loader_secure_getenv(name, instance) == NULL);
    sEffectiveGID = sRealGID;

    /* Temporarily dropped set-user-ID / set-group-ID IDs remain privileged. */
    sSavedUID = 0;
    assert(loader_secure_getenv(name, instance) == NULL);
    sSavedUID = sRealUID;

    sSavedGID = 0;
    assert(loader_secure_getenv(name, instance) == NULL);
    sSavedGID = sRealGID;

    /* If Haiku cannot report the saved IDs, do not trust the environment. */
    sGetresUIDResult = -1;
    assert(loader_secure_getenv(name, instance) == NULL);
    sGetresUIDResult = 0;
    sGetresGIDResult = -1;
    assert(loader_secure_getenv(name, instance) == NULL);
    return 0;
}
