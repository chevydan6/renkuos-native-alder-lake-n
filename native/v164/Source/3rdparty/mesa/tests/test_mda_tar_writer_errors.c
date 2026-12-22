/* SPDX-License-Identifier: MIT */
#include "tar.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

size_t __real_fwrite(const void *ptr, size_t size, size_t count, FILE *stream);
int __real_fflush(FILE *stream);
int __real_fseek(FILE *stream, long offset, int whence);

enum operation {
   OP_NONE,
   OP_WRITE,
   OP_FLUSH,
   OP_SEEK,
};

static enum operation injected_operation;
static int injected_call;
static int operation_calls;

static void
inject_failure(enum operation operation, int call)
{
   injected_operation = operation;
   injected_call = call;
   operation_calls = 0;
}

static bool
should_fail(enum operation operation)
{
   if (injected_operation != operation)
      return false;
   operation_calls++;
   if (operation_calls != injected_call)
      return false;
   errno = EIO;
   return true;
}

size_t
__wrap_fwrite(const void *ptr, size_t size, size_t count, FILE *stream)
{
   if (should_fail(OP_WRITE))
      return 0;
   return __real_fwrite(ptr, size, count, stream);
}

int
__wrap_fflush(FILE *stream)
{
   if (should_fail(OP_FLUSH))
      return EOF;
   return __real_fflush(stream);
}

int
__wrap_fseek(FILE *stream, long offset, int whence)
{
   if (should_fail(OP_SEEK))
      return 1; /* C specifies nonzero failure, not only -1. */
   return __real_fseek(stream, offset, whence);
}

static bool
byte_writer_reports(enum operation operation, int call, unsigned size)
{
   FILE *file = tmpfile();
   if (!file)
      return false;

   tar_writer writer;
   tar_writer_init(&writer, file);
   inject_failure(operation, call);
   char contents[512] = {0};
   tar_writer_file_from_bytes(&writer, "capture.bin", contents, size);
   bool result = writer.error;
   inject_failure(OP_NONE, 0);
   fclose(file);
   return result;
}

static bool
stream_writer_reports(enum operation operation, int call)
{
   FILE *file = tmpfile();
   if (!file)
      return false;

   tar_writer writer;
   tar_writer_init(&writer, file);
   tar_writer_start_file(&writer, "capture.bin");
   if (writer.error || __real_fwrite("x", 1, 1, file) != 1) {
      fclose(file);
      return false;
   }

   inject_failure(operation, call);
   tar_writer_finish_file(&writer);
   bool result = writer.error;
   inject_failure(OP_NONE, 0);
   fclose(file);
   return result;
}

static bool
expect_failure(const char *name, bool actual)
{
   if (actual)
      return true;
   fprintf(stderr, "writer failed to report injected %s failure\n", name);
   return false;
}

int
main(void)
{
   bool ok = true;
   ok &= expect_failure("0065 patch marker",
      strcmp(tar_writer_renkuos_patch_marker(),
             "RENKUOS_ANV_PATCH_0065_MDA_WRITE_ERRORS") == 0);
   ok &= expect_failure("byte padding write", byte_writer_reports(OP_WRITE, 3, 1));
   ok &= expect_failure("byte end-marker write", byte_writer_reports(OP_WRITE, 4, 1));
   ok &= expect_failure("byte end-marker flush", byte_writer_reports(OP_FLUSH, 1, 1));
   ok &= expect_failure("byte final flush", byte_writer_reports(OP_FLUSH, 2, 1));
   ok &= expect_failure("byte end-marker seek", byte_writer_reports(OP_SEEK, 1, 1));

   ok &= expect_failure("stream padding write", stream_writer_reports(OP_WRITE, 1));
   ok &= expect_failure("stream end-marker write", stream_writer_reports(OP_WRITE, 3));
   ok &= expect_failure("stream first flush", stream_writer_reports(OP_FLUSH, 1));
   ok &= expect_failure("stream final flush", stream_writer_reports(OP_FLUSH, 2));
   ok &= expect_failure("stream header seek", stream_writer_reports(OP_SEEK, 1));
   ok &= expect_failure("stream end-marker seek", stream_writer_reports(OP_SEEK, 3));

   FILE *file = tmpfile();
   if (!file)
      return 1;
   tar_writer writer;
   tar_writer_init(&writer, file);
   char aligned_contents[512] = {0};
   tar_writer_file_from_bytes(&writer, "aligned.bin", aligned_contents,
                              sizeof(aligned_contents));
   ok &= expect_failure("zero-padding regression", !writer.error);
   fclose(file);

   return ok ? 0 : 1;
}
