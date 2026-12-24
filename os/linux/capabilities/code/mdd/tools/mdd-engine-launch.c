#define _GNU_SOURCE
#include <errno.h>
#include <linux/capability.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef TARGET
#define TARGET "/usr/bin/nice"
#endif
#ifndef ENGINE_PATH
#define ENGINE_PATH "/usr/lib/ometascan/engineprocess.original"
#endif

#define STASH_PREFIX "MDD_STASH_"
#define FIXED_ARGS 4

static const char *const Restored[] = {
    "LD_LIBRARY_PATH",
    "TMPDIR",
    NULL
};

static void restoreEnv(void)
{
    char stashName[64];
    for (int i = 0; Restored[i]; ++i) {
        snprintf(stashName, sizeof stashName, "%s%s", STASH_PREFIX, Restored[i]);
        const char *value = getenv(stashName);
        if (value)
            setenv(Restored[i], value, 1);
        unsetenv(stashName);
    }
}

static int raiseAmbient(void)
{
    struct __user_cap_header_struct hdr = { _LINUX_CAPABILITY_VERSION_3, 0 };
    struct __user_cap_data_struct data[2];
    memset(data, 0, sizeof data);

    if (syscall(SYS_capget, &hdr, data) != 0)
        return -1;

    unsigned idx = CAP_DAC_READ_SEARCH / 32;
    unsigned bit = 1u << (CAP_DAC_READ_SEARCH % 32);
    if (!(data[idx].permitted & bit)) {
        errno = EPERM;
        return -1;
    }

    data[idx].inheritable |= bit;
    if (syscall(SYS_capset, &hdr, data) != 0)
        return -1;

    if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, CAP_DAC_READ_SEARCH, 0, 0) != 0)
        return -1;

    return 0;
}

int main(int argc, char **argv)
{
    restoreEnv();

    if (raiseAmbient() != 0)
        fprintf(stderr, "mdd-engine-launch: CAP_DAC_READ_SEARCH not raised (%s), engine runs without it\n",
                strerror(errno));

    int extra = argc > 1 ? argc - 1 : 0;
    char **args = calloc((size_t)(FIXED_ARGS + extra + 1), sizeof *args);
    if (!args) {
        fprintf(stderr, "mdd-engine-launch: out of memory\n");
        return 127;
    }

    args[0] = (char *)TARGET;
    args[1] = (char *)"-n";
    args[2] = (char *)"+5";
    args[3] = (char *)ENGINE_PATH;
    for (int i = 0; i < extra; ++i)
        args[FIXED_ARGS + i] = argv[i + 1];

    execv(TARGET, args);
    fprintf(stderr, "mdd-engine-launch: execv %s failed: %s\n", TARGET, strerror(errno));
    return 127;
}
