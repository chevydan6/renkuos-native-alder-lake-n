#!/usr/bin/env python3
"""Guard client BO copies against direct kernel access to user-mapped pages."""

from pathlib import Path
import unittest


SOURCE = (Path(__file__).resolve().parents[6]
	/ "src/add-ons/kernel/bus_managers/intel_memory_owner/IntelN100ClientVm.h")


def method_body(source, signature):
	start = source.index(signature)
	opening = source.index("{", start)
	depth = 0
	for index in range(opening, len(source)):
		if source[index] == "{":
			depth += 1
		elif source[index] == "}":
			depth -= 1
			if depth == 0:
				return source[opening:index + 1]
	raise AssertionError(f"unterminated method: {signature}")


class IntelN100ClientVmSmapCopyTest(unittest.TestCase):
	def test_kernel_copy_uses_fault_contained_user_memory_access(self):
		source = SOURCE.read_text(encoding="utf-8")
		helper = method_body(source, "CopyMappedPageBytes(")
		self.assertIn("#ifdef _KERNEL_MODE", helper)
		self.assertIn("user_memcpy(destination, source, length) == B_OK", helper)
		self.assertIn("#else", helper)
		self.assertIn("memmove(destination, source, length)", helper)

		copy = method_body(source, "bool CopyMappedRange(")
		self.assertIn("CopyMappedPageBytes(destination, (const void*)source, length)",
			" ".join(copy.split()))
		self.assertNotIn("memmove(", copy)

		write = method_body(source, "bool WriteClientRangeForCompletion(")
		self.assertIn("CopyMappedPageBytes((void*)(base + (uintptr_t)offset), source, length)",
			" ".join(write.split()))
		self.assertNotIn("memmove(", write)


if __name__ == "__main__":
	unittest.main()
