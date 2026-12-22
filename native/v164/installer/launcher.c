// SPDX-License-Identifier: MIT
#include <OS.h>
#include <image.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
    int32 cookie = 0;
    image_info info;
    while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
        if (info.type != B_APP_IMAGE)
            continue;
        char *slash = strrchr(info.name, '/');
        if (!slash)
            break;
        *slash = 0;
        if (chdir(info.name) != 0 || access("setup.sh", R_OK) != 0)
            break;
        execl("/boot/system/bin/bash", "bash", "./setup.sh", (char *)0);
        break;
    }
    execl("/boot/system/bin/alert", "alert", "--stop",
        "Cannot start N100 Setup. Keep the installer folder together and install Bash.", (char *)0);
    return 1;
}
