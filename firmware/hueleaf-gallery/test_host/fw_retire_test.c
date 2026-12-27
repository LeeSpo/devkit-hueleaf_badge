#define _DEFAULT_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include "fw_retire.h"

static void create_file(const char *path, int value)
{
    FILE *file = fopen(path, "w");
    assert(file && fputc(value, file) == value);
    assert(fclose(file) == 0);
}

int main(void)
{
    char dir[] = "/tmp/fwrXXXXXX";
    assert(mkdtemp(dir) && chdir(dir) == 0);
    create_file("firmware.bin", 'N');
    create_file("firmware.bin.done", 'O');
    assert(fw_retire("firmware.bin", ".done") == 0);
    assert(access("firmware.bin", F_OK) != 0);
    FILE *done = fopen("firmware.bin.done", "r");
    assert(done && fgetc(done) == 'N');
    assert(fclose(done) == 0);

    /* An occupied directory cannot be replaced. The update must still retire. */
    assert(unlink("firmware.bin.done") == 0);
    assert(mkdir("firmware.bin.done", 0755) == 0);
    create_file("firmware.bin.done/k", 'K');
    create_file("firmware.bin", 'N');
    assert(fw_retire("firmware.bin", ".done") == 1);
    assert(access("firmware.bin", F_OK) != 0);
    assert(fw_retire("firmware.bin", ".done") == 1);

    assert(unlink("firmware.bin.done/k") == 0);
    assert(rmdir("firmware.bin.done") == 0);
    assert(chdir("/") == 0 && rmdir(dir) == 0);
    puts("OK fw_retire: stale .done replaced, undeletable .done -> firmware.bin deleted");
    return 0;
}
