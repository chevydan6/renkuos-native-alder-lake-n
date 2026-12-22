// SPDX-License-Identifier: MIT
// Host linker wrappers. Build alongside n100_lifecycle_transition.cpp with
// --wrap=open, --wrap=ioctl and --wrap=close. This executable cannot open a device.
#include "LifecycleReport.h"
#include "RequestLifecycle.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static unsigned sPhase;
static unsigned sAction;

static bool
Case(const char* name)
{
	const char* selected = getenv("N100_CASE");
	return selected != NULL && strcmp(selected, name) == 0;
}

extern "C" int
__wrap_open(const char* path, int flags, ...)
{
	assert(!Case("invalid-argument"));
	assert(strcmp(path, "/dev/misc/intel_native_execution") == 0 && flags == O_RDWR);
	if (Case("open-failure")) {
		errno = ENOENT;
		return -1;
	}
	return 42;
}

extern "C" int
__wrap_ioctl(int fd, unsigned long op, ...)
{
	assert(fd == 42);
	va_list args;
	va_start(args, op);
	void* pointer = va_arg(args, void*);
	size_t bytes = va_arg(args, size_t);
	va_end(args);
	if (sPhase++ == 1) {
		assert(op == NATIVE_GPU_LIFECYCLE_CONTROL && bytes == sizeof(native_gpu_lifecycle_control));
		native_gpu_lifecycle_control* control = static_cast<native_gpu_lifecycle_control*>(pointer);
		assert(control->version == 1);
		sAction = control->action;
		assert(sAction == (Case("quiesce") ? NATIVE_GPU_QUIESCE : NATIVE_GPU_RESUME));
		if (Case("control-failure")) {
			errno = EACCES;
			return -1;
		}
		return 0;
	}
	assert(op == NATIVE_GPU_LIFECYCLE_STATUS && bytes == sizeof(native_gpu_lifecycle_report));
	assert(sPhase == 1 || sPhase == 3);
	native_gpu_lifecycle_report* report = static_cast<native_gpu_lifecycle_report*>(pointer);
	report->version = Case("bad-version") ? 2 : 1;
	report->generation = 6;
	report->clients = Case("busy") ? 2 : 1;
	using NativeGpu::RequestLifecycle;
	report->state = Case("quiesce") ? RequestLifecycle::Ready : RequestLifecycle::Suspended;
	if (Case("running"))
		report->state = RequestLifecycle::Running;
	if (sPhase == 3) {
		report->state = sAction == NATIVE_GPU_QUIESCE ? RequestLifecycle::Suspended : RequestLifecycle::Ready;
		if (sAction == NATIVE_GPU_RESUME && !Case("bad-generation"))
			++report->generation;
		if (Case("bad-state"))
			report->state = RequestLifecycle::Lost;
		if (Case("final-status-failure")) {
			errno = EIO;
			return -1;
		}
	}
	return 0;
}

extern "C" int
__wrap_close(int fd)
{
	assert(fd == 42 && sPhase == ((Case("bad-version") || Case("busy") || Case("running")) ? 1u : 3u));
	return 0;
}
