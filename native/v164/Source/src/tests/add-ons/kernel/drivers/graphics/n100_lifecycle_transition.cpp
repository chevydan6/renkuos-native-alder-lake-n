// SPDX-License-Identifier: MIT
#include "LifecycleReport.h"
#include "RequestLifecycle.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>


static bool
ReadReport(int fd, const char* phase, native_gpu_lifecycle_report& report)
{
	if (ioctl(fd, NATIVE_GPU_LIFECYCLE_STATUS, &report, sizeof(report)) != 0) {
		perror("lifecycle status");
		return false;
	}
	if (report.version != 1) {
		fprintf(stderr, "Unsupported lifecycle report version %u\n", report.version);
		return false;
	}
	printf("%s state=%u generation=%" PRIu64 " clients=%u sequence=%u"
		" completed=%" PRIu64 " failed=%" PRIu64 " last_status=%" PRId32 "\n",
		phase, report.state, report.generation, report.clients, report.sequence,
		report.completed, report.failed, report.last_status);
	return true;
}


int
main(int argc, char** argv)
{
	if (argc != 2 || (strcmp(argv[1], "quiesce") != 0 && strcmp(argv[1], "resume") != 0)) {
		fprintf(stderr, "usage: n100_lifecycle_transition quiesce|resume\n");
		return 2;
	}
	const bool resume = strcmp(argv[1], "resume") == 0;
	int fd = open("/dev/misc/intel_native_execution", O_RDWR);
	if (fd < 0) {
		perror("open lifecycle bridge");
		return 1;
	}
	native_gpu_lifecycle_report before = {}, after = {};
	if (!ReadReport(fd, "before", before)) {
		close(fd);
		return 1;
	}
	// Our descriptor counts as one bridge client. This count does not cover
	// render-node clients. The qualification runner waits for all workloads
	// to exit, and the kernel owns admission and the actual reset proof.
	using NativeGpu::RequestLifecycle;
	if (before.clients != 1 || (resume
			? before.state != RequestLifecycle::Suspended || before.generation == UINT64_MAX
			: before.state != RequestLifecycle::Ready && before.state != RequestLifecycle::Cold)) {
		fprintf(stderr, "Unexpected bridge clients or lifecycle state before transition\n");
		close(fd);
		return 1;
	}
	native_gpu_lifecycle_control control = {1, resume ? NATIVE_GPU_RESUME : NATIVE_GPU_QUIESCE};
	int rc = ioctl(fd, NATIVE_GPU_LIFECYCLE_CONTROL, &control, sizeof(control));
	int error = errno;
	printf("action=%s ioctl_return=%d\n", argv[1], rc);
	if (rc != 0) {
		errno = error;
		perror("lifecycle transition");
	}
	bool observed = ReadReport(fd, "after", after);
	if (close(fd) != 0) {
		perror("close lifecycle bridge");
		return 1;
	}
	if (rc != 0 || !observed)
		return 1;
	bool valid = resume
		? after.state == RequestLifecycle::Ready && before.generation < UINT64_MAX
			&& after.generation == before.generation + 1
		: after.state == RequestLifecycle::Suspended && after.generation == before.generation;
	if (!valid)
		fprintf(stderr, "Lifecycle state or generation disagrees with successful ioctl\n");
	return valid ? 0 : 1;
}
