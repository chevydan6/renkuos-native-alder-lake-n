// SPDX-License-Identifier: MIT
// Host bridge to the production shader-effect and full-program-boundary policy.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <IntelN100Gen12ShaderEffectPolicy.h>

using Policy = IntelN100Gen12ShaderEffectPolicy;

static const size_t kMaxFragmentProgramsPerUpload = 3;

struct ProgramResult {
	size_t offset;
	size_t byteSize;
	Policy::Analysis analysis;
};

static bool
ReadInput(uint8_t* bytes, size_t capacity, size_t& count)
{
	count = 0;
	while (count < capacity) {
		const size_t amount = fread(bytes + count, 1, capacity - count, stdin);
		count += amount;
		if (amount == 0)
			return !ferror(stdin);
	}
	return fgetc(stdin) == EOF && !ferror(stdin);
}

int
main(int argc, char** argv)
{
	if (argc != 2 || (strcmp(argv[1], "vs") != 0 && strcmp(argv[1], "fs") != 0))
		return 2;
	// Limit each dispatch kernel separately. One FS upload can contain three.
	const size_t maxUpload = kMaxFragmentProgramsPerUpload
		* ((Policy::kMaxProgramBytes + 63) & ~(size_t)63);
	uint8_t bytes[maxUpload] = {};
	size_t size = 0;
	if (!ReadInput(bytes, sizeof(bytes), size) || size == 0
		|| size > maxUpload)
		return 3;
	const Policy::Stage stage = strcmp(argv[1], "vs") == 0
		? Policy::kVertexStage : Policy::kFragmentStage;
	const size_t maxPrograms = stage == Policy::kVertexStage
		? 1 : kMaxFragmentProgramsPerUpload;
	ProgramResult programs[kMaxFragmentProgramsPerUpload] = {};
	size_t programCount = 0;
	size_t offset = 0;
	size_t paddingBytes = 0;
	while (offset < size) {
		if (programCount == maxPrograms) {
			fprintf(stderr, "program_count_exceeds_bound=%zu\n",
				maxPrograms);
			return 4;
		}
		size_t programBytes = 0;
		Policy::FailureTrace trace = {};
		const size_t availableBytes = size - offset < Policy::kMaxProgramBytes
			? size - offset : Policy::kMaxProgramBytes;
		const Policy::Result result = Policy::FindProgramSpan(bytes + offset,
			availableBytes, stage, programs[programCount].analysis, programBytes,
			&trace);
		if (result != Policy::Success) {
			fprintf(stderr, "policy_result=%u trace_valid=%u offset=%zu opcode=%u\n",
				(unsigned)result, (unsigned)trace.valid,
				offset + trace.instructionOffset, trace.opcode);
			return 5;
		}
		if (programBytes == 0 || programBytes > size - offset) {
			fprintf(stderr, "invalid_program_boundary offset=%zu bytes=%zu\n",
				offset, programBytes);
			return 6;
		}
		programs[programCount].offset = offset;
		programs[programCount].byteSize = programBytes;
		programCount++;
		const size_t end = offset + programBytes;
		if (end == size) {
			offset = end;
			break;
		}
		if (end > SIZE_MAX - 63) {
			fprintf(stderr, "program_alignment_overflow\n");
			return 7;
		}
		const size_t next = (end + 63) & ~(size_t)63;
		if (next < end || next >= size) {
			fprintf(stderr, "unclassified_tail_bytes=%zu after_program_end=%zu\n",
				size - end, end);
			return 8;
		}
		for (size_t i = end; i < next; ++i) {
			if (bytes[i] != 0) {
				fprintf(stderr, "nonzero_dispatch_alignment_padding offset=%zu\n", i);
				return 9;
			}
		}
		paddingBytes += next - end;
		offset = next;
	}
	if (programCount == 0 || offset != size) {
		fprintf(stderr, "upload_not_fully_classified\n");
		return 10;
	}
	printf("{\"stage\":\"%s\",\"uploaded_bytes\":%zu,\"program_bytes\":%zu,"
		"\"program_count\":%zu,\"alignment_padding_bytes\":%zu,"
		"\"fully_classified\":true,\"programs\":[",
		argv[1], size, size - paddingBytes, programCount, paddingBytes);
	for (size_t i = 0; i < programCount; ++i) {
		const auto& analysis = programs[i].analysis;
		if (i != 0)
			printf(",");
		printf("{\"offset\":%zu,\"program_bytes\":%zu,"
			"\"instruction_count\":%zu,\"sampler_send_count\":%zu,"
			"\"render_target_write_count\":%zu,\"vertex_raw_read_send_count\":%zu,"
			"\"vertex_raw_read_bti_mask\":%u}",
			programs[i].offset, programs[i].byteSize, analysis.instructionCount,
			analysis.samplerSendCount, analysis.renderTargetWriteCount,
			analysis.vertexRawReadSendCount,
			(unsigned)analysis.vertexRawReadBtiMask);
	}
	printf("]}\n");
	return 0;
}
