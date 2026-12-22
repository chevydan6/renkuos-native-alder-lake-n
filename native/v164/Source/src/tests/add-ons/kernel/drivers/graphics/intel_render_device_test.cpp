#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <Errors.h>
#include <OS.h>
#include <SupportDefs.h>

#include <RenderDevice.h>


static bool
FindRenderDevice(char* path, size_t pathSize)
{
	DIR* directory = opendir("/dev/gpu");
	if (directory == NULL)
		return false;

	bool found = false;
	dirent* entry;
	while ((entry = readdir(directory)) != NULL) {
		if (strncmp(entry->d_name, "intel_render_", 13) != 0)
			continue;
		if (snprintf(path, pathSize, "/dev/gpu/%s", entry->d_name)
				>= (int)pathSize)
			continue;
		found = true;
		break;
	}
	closedir(directory);
	return found;
}


static status_t
QueryDevice(int fd, intel_render_device_info& info)
{
	memset(&info, 0, sizeof(info));
	info.struct_size = sizeof(info);
	info.abi_version = INTEL_RENDER_ABI_VERSION_1;
	return ioctl(fd, INTEL_RENDER_IOCTL_QUERY_DEVICE, &info, sizeof(info));
}


int
main()
{
	char path[256];
	if (!FindRenderDevice(path, sizeof(path))) {
		fprintf(stderr, "no Intel render device found in /dev/gpu\n");
		return 1;
	}

	int first = open(path, O_RDONLY);
	int second = open(path, O_RDONLY);
	if (first < 0 || second < 0) {
		perror("open Intel render device");
		return 1;
	}

	intel_render_device_info firstInfo;
	intel_render_device_info secondInfo;
	if (QueryDevice(first, firstInfo) != B_OK
		|| QueryDevice(second, secondInfo) != B_OK) {
		fprintf(stderr, "querying independent render clients failed\n");
		return 1;
	}
	if (firstInfo.abi_version != INTEL_RENDER_ABI_VERSION_1
		|| firstInfo.vendor_id != 0x8086 || firstInfo.device_id != 0x46d1
		|| firstInfo.graphics_generation != 12
		|| firstInfo.capabilities != (INTEL_RENDER_CAP_CPU_BUFFER_OBJECTS
			| INTEL_RENDER_CAP_VM_BIND)
		|| firstInfo.engine_mask != 0
		|| secondInfo.vendor_id != firstInfo.vendor_id
		|| secondInfo.device_id != firstInfo.device_id) {
		fprintf(stderr, "render device identity or capability report is invalid\n");
		return 1;
	}
	for (size_t i = 0; i < sizeof(firstInfo.reserved)
			/ sizeof(firstInfo.reserved[0]); i++) {
		if (firstInfo.reserved[i] != 0) {
			fprintf(stderr, "reserved ABI field %zu was not zero\n", i);
			return 1;
		}
	}

	intel_render_device_info malformed = {};
	malformed.struct_size = sizeof(malformed) - 1;
	malformed.abi_version = INTEL_RENDER_ABI_VERSION_1;
	if (ioctl(first, INTEL_RENDER_IOCTL_QUERY_DEVICE, &malformed,
			sizeof(malformed)) != B_BAD_VALUE) {
		fprintf(stderr, "undersized ABI request was not rejected\n");
		return 1;
	}
	malformed.struct_size = sizeof(malformed);
	malformed.abi_version = 2;
	if (ioctl(first, INTEL_RENDER_IOCTL_QUERY_DEVICE, &malformed,
			sizeof(malformed)) != B_BAD_VALUE) {
		fprintf(stderr, "unsupported ABI version was not rejected\n");
		return 1;
	}
	if (ioctl(first, INTEL_RENDER_IOCTL_QUERY_DEVICE, &malformed,
			sizeof(malformed) - 1) != B_BAD_VALUE) {
		fprintf(stderr, "short ioctl buffer was not rejected\n");
		return 1;
	}
	if (ioctl(first, INTEL_RENDER_IOCTL_QUERY_DEVICE, NULL, sizeof(malformed))
		!= B_BAD_ADDRESS) {
		fprintf(stderr, "null ABI request did not return B_BAD_ADDRESS\n");
		return 1;
	}
	if (ioctl(first, UINT32_C(0x91504e50), &malformed, sizeof(malformed))
		!= B_DEV_INVALID_IOCTL) {
		fprintf(stderr, "unknown ioctl was not rejected\n");
		return 1;
	}

	intel_render_buffer_create create = {};
	create.struct_size = sizeof(create);
	create.abi_version = INTEL_RENDER_ABI_VERSION_1;
	create.size = 4097;
	if (ioctl(first, INTEL_RENDER_IOCTL_BUFFER_CREATE, &create,
			sizeof(create)) != B_OK || create.handle == 0
		|| create.allocation_size < create.size
		|| (create.allocation_size & (B_PAGE_SIZE - 1)) != 0) {
		fprintf(stderr, "pageable render buffer creation failed\n");
		return 1;
	}

	intel_render_buffer_map map = {};
	map.struct_size = sizeof(map);
	map.abi_version = INTEL_RENDER_ABI_VERSION_1;
	map.handle = create.handle;
	if (ioctl(first, INTEL_RENDER_IOCTL_BUFFER_MAP, &map, sizeof(map)) != B_OK
		|| map.address == 0 || map.size < create.size) {
		fprintf(stderr, "render buffer mapping failed\n");
		return 1;
	}
	intel_render_buffer_map duplicateMap = {};
	duplicateMap.struct_size = sizeof(duplicateMap);
	duplicateMap.abi_version = INTEL_RENDER_ABI_VERSION_1;
	duplicateMap.handle = create.handle;
	if (ioctl(first, INTEL_RENDER_IOCTL_BUFFER_MAP, &duplicateMap,
			sizeof(duplicateMap)) != B_BUSY) {
		fprintf(stderr, "duplicate render buffer mapping was not rejected\n");
		return 1;
	}
	volatile uint8* mapped = (volatile uint8*)(uintptr_t)map.address;
	mapped[0] = 0x5a;
	mapped[4096] = 0xa5;
	if (mapped[0] != 0x5a || mapped[4096] != 0xa5) {
		fprintf(stderr, "render buffer mapping did not preserve CPU writes\n");
		return 1;
	}
	intel_render_buffer_reference reference = {};
	reference.struct_size = sizeof(reference);
	reference.abi_version = INTEL_RENDER_ABI_VERSION_1;
	reference.handle = create.handle;
	intel_render_vm_null_range nullRange = {};
	nullRange.struct_size = sizeof(nullRange);
	nullRange.abi_version = INTEL_RENDER_ABI_VERSION_1;
	nullRange.gpu_address = UINT64_C(64) << 30;
	nullRange.size = INTEL_RENDER_VM_NULL_RANGE_SIZE;
	if (ioctl(first, INTEL_RENDER_IOCTL_VM_BIND_NULL, &nullRange,
			sizeof(nullRange)) != B_OK) {
		fprintf(stderr, "ANV null-VA heap bind failed\n");
		return 1;
	}
	intel_render_vm_null_range malformedNullRange = nullRange;
	malformedNullRange.size -= INTEL_RENDER_VM_NULL_RANGE_ALIGNMENT;
	if (ioctl(first, INTEL_RENDER_IOCTL_VM_BIND_NULL, &malformedNullRange,
			sizeof(malformedNullRange)) != B_BAD_VALUE) {
		fprintf(stderr, "non-ANV null-VA size was accepted\n");
		return 1;
	}
	malformedNullRange = nullRange;
	malformedNullRange.gpu_address += 4096;
	if (ioctl(first, INTEL_RENDER_IOCTL_VM_BIND_NULL, &malformedNullRange,
			sizeof(malformedNullRange)) != B_BAD_VALUE) {
		fprintf(stderr, "unaligned null-VA mapping was accepted\n");
		return 1;
	}
	if (ioctl(first, INTEL_RENDER_IOCTL_BUFFER_UNMAP, &reference,
			sizeof(reference)) != B_OK) {
		fprintf(stderr, "render buffer unmap before VM binding failed\n");
		return 1;
	}
	intel_render_vm_bind bind = {};
	bind.struct_size = sizeof(bind);
	bind.abi_version = INTEL_RENDER_ABI_VERSION_1;
	bind.handle = create.handle;
	bind.gpu_address = UINT64_C(0x100000000);
	intel_render_vm_bind malformedBind = bind;
	malformedBind.flags = UINT32_C(0x80000000);
	if (ioctl(first, INTEL_RENDER_IOCTL_VM_BIND, &malformedBind,
			sizeof(malformedBind)) != B_BAD_VALUE) {
		fprintf(stderr, "unknown VM bind flags were accepted\n");
		return 1;
	}
	malformedBind = bind;
	malformedBind.gpu_address++;
	if (ioctl(first, INTEL_RENDER_IOCTL_VM_BIND, &malformedBind,
			sizeof(malformedBind)) != B_BAD_VALUE) {
		fprintf(stderr, "unaligned VM bind address was accepted\n");
		return 1;
	}
	malformedBind = bind;
	malformedBind.gpu_address = nullRange.gpu_address
		+ INTEL_RENDER_VM_NULL_RANGE_ALIGNMENT;
	if (ioctl(first, INTEL_RENDER_IOCTL_VM_BIND, &malformedBind,
			sizeof(malformedBind)) != B_BAD_VALUE) {
		fprintf(stderr, "BO overlapping null VA was accepted\n");
		return 1;
	}
	malformedBind = bind;
	if (ioctl(first, INTEL_RENDER_IOCTL_VM_BIND, &bind, sizeof(bind)) != B_OK) {
		fprintf(stderr, "per-client software VM bind failed\n");
		return 1;
	}
	if (ioctl(first, INTEL_RENDER_IOCTL_BUFFER_DESTROY, &reference,
			sizeof(reference)) != B_BUSY) {
		fprintf(stderr, "bound render buffer was destroyed prematurely\n");
		return 1;
	}
	if (ioctl(first, INTEL_RENDER_IOCTL_VM_BIND, &bind, sizeof(bind)) != B_BUSY) {
		fprintf(stderr, "duplicate render VM bind was not rejected\n");
		return 1;
	}
	intel_render_buffer_reference unbind = {};
	unbind.struct_size = sizeof(unbind);
	unbind.abi_version = INTEL_RENDER_ABI_VERSION_1;
	unbind.handle = create.handle;
	if (ioctl(first, INTEL_RENDER_IOCTL_VM_UNBIND, &unbind,
			sizeof(unbind)) != B_OK
		|| ioctl(first, INTEL_RENDER_IOCTL_VM_UNBIND, &unbind,
			sizeof(unbind)) != B_BAD_VALUE) {
		fprintf(stderr, "render VM unbind lifecycle failed\n");
		return 1;
	}
	if (ioctl(first, INTEL_RENDER_IOCTL_BUFFER_DESTROY, &reference,
			sizeof(reference)) != B_OK) {
		fprintf(stderr, "render buffer destroy after VM unbind failed\n");
		return 1;
	}
	if (ioctl(first, INTEL_RENDER_IOCTL_BUFFER_DESTROY, &reference,
			sizeof(reference)) != B_BAD_VALUE) {
		fprintf(stderr, "destroyed render buffer handle remained valid\n");
		return 1;
	}
	if (ioctl(first, INTEL_RENDER_IOCTL_VM_UNBIND_NULL, &nullRange,
			sizeof(nullRange)) != B_OK
		|| ioctl(first, INTEL_RENDER_IOCTL_VM_UNBIND_NULL, &nullRange,
			sizeof(nullRange)) != B_BAD_VALUE) {
		fprintf(stderr, "null-VA unbind lifecycle failed\n");
		return 1;
	}

	create.size = 0;
	create.handle = 0;
	create.allocation_size = 0;
	if (ioctl(first, INTEL_RENDER_IOCTL_BUFFER_CREATE, &create,
			sizeof(create)) != B_BAD_VALUE) {
		fprintf(stderr, "zero-sized render buffer was accepted\n");
		return 1;
	}

	pid_t child = fork();
	if (child < 0) {
		perror("fork");
		return 1;
	}
	if (child == 0) {
		intel_render_device_info childInfo;
		intel_render_buffer_create childCreate = {};
		childCreate.struct_size = sizeof(childCreate);
		childCreate.abi_version = INTEL_RENDER_ABI_VERSION_1;
		childCreate.size = B_PAGE_SIZE;
		intel_render_vm_bind childBind = {};
		childBind.struct_size = sizeof(childBind);
		childBind.abi_version = INTEL_RENDER_ABI_VERSION_1;
		childBind.handle = 1;
		childBind.gpu_address = UINT64_C(0x100000000);
		_exit(QueryDevice(first, childInfo) == B_NOT_ALLOWED
			&& ioctl(first, INTEL_RENDER_IOCTL_BUFFER_CREATE, &childCreate,
				sizeof(childCreate)) == B_NOT_ALLOWED
			&& ioctl(first, INTEL_RENDER_IOCTL_VM_BIND, &childBind,
				sizeof(childBind)) == B_NOT_ALLOWED ? 0 : 1);
	}
	int childStatus;
	if (waitpid(child, &childStatus, 0) != child || !WIFEXITED(childStatus)
		|| WEXITSTATUS(childStatus) != 0) {
		fprintf(stderr, "render descriptor was usable from another team\n");
		return 1;
	}

	close(second);
	if (QueryDevice(first, firstInfo) != B_OK) {
		fprintf(stderr, "closing one render client invalidated the other\n");
		return 1;
	}
	close(first);
	for (int i = 0; i < 16; i++) {
		int fd = open(path, O_RDONLY);
		if (fd < 0 || QueryDevice(fd, firstInfo) != B_OK) {
			fprintf(stderr, "render open/close cycle %d failed\n", i);
			return 1;
		}
		close(fd);
	}

	printf("Intel N100 render-device ABI, buffer, and client isolation passed\n");
	return 0;
}
