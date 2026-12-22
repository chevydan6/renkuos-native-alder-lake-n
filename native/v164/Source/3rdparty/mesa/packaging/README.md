# SPDX-License-Identifier: MIT

# ANV ICD manifest template

`intel_icd.x86_64.json` is an x86_64 Mesa 26.3.0 manifest template for the
RenkuOS package layout. Mesa's `src/intel/vulkan/meson.build` generates this
file through `src/vulkan/util/vk_icd_gen.py`; the configured library path is
`/boot/system/lib/libvulkan_intel.so`. Its intended destination is
`/boot/system/data/vulkan/icd.d`.

The pinned Mesa source archive used for the ANV port has SHA-256
`91d729aa68bb89e4ec857841300bbe922bcb3e52b1f97566ca83930d3b28343a`.
The Khronos loader package must not install this manifest. The optional
`mesa_anv` package installs this manifest together with the referenced ANV
shared library. Enabling the `mesa_anv` image feature also enables the Vulkan
loader package. Device discovery and queue submission remain gated by the
native kernel capability report; packaging does not prove ANV execution.

`build/scripts/package_mesa_anv_from_library` accepts only an ANV library
containing the 0032 cleanup, 0064 shader-upload capture, 0065 MDA writer
error-propagation, 0066 private-RCS-gating, 0067 explicit-output-directory,
and 0068 upload-only capture markers. Its deterministic build note records the ordered
patch filenames and SHA-256 payload hashes, required marker hashes, optional
pinned-source archive identity, and ANV DSO identity. When the library is
inside a Meson build tree, the note also records build configuration hashes,
the cross-file hash, C/C++ compiler identities and executable hashes, the
exact ANV compile commands, and the DSO linker argument rule. A configured
cross file is hashed; native Meson builds record that no cross file was used.
Package staging checks the copied DSO, then extracts the packaged DSO and
requires byte identity with the validated input. A detached `.build-note.json` binds the final package
hash to that identity. Jam retains the pre-package note as evidence outside
the runtime package, keeping the system image change limited to the ANV DSO.

Patch 0067 is included in the ordered patch series and makes failure to create
an explicit `MDA_OUTPUT_DIR` skip the optional archive, without redirecting it
to the working directory.

With `RENKUOS_ANV_UPLOAD_CAPTURE_ONLY=1` and `ANV_DEBUG=shader-dump`, patch
0068 suppresses legacy shader assembly entries in the same archive. Patch 0070
allows 64 uploads to cover observed workloads with 39 shader uploads; the
32 MiB aggregate and 4 MiB-per-upload limits still bound the archive to that
raw payload plus tar headers, padding, and fixed metadata. A teardown summary
records attempts, successful writes, skipped writes, and errors; only a complete
summary is accepted by the offline capture indexer.

Patch 0064's raw shader capture remains disabled unless
`ANV_DEBUG=shader-dump` is set for that run. Build metadata records this
default; packaging does not enable capture.
