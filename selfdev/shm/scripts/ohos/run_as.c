/*
 * Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// Runs a command as an ordinary uid: run_as <uid> <gid> <deny_dir> <cmd> [args...]
// run_as --caps prints the ids and capabilities of the calling process and
// exits: run as <cmd> it shows what an exec'ed file from the same directory gets.
// Must start as root. Takes uid/gid with no supplementary groups, then clears
// the effective, permitted, inheritable and ambient capabilities: the HongMeng
// kernel (OHOS) keeps them across setresuid, where Linux would drop them, and
// CAP_DAC_OVERRIDE alone would let the command into any directory. Before exec
// it checks the result and prints one RUN_AS line; <deny_dir> must be a
// root-owned 0700 directory in which root can create a file (positive control)
// and the lowered process cannot (EACCES).
// Exit 125 on any failure (nothing is run). The SELinux domain is not changed
// (stays that of the caller, e.g. su).
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/capability.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

// Parses a nonzero decimal id below 2^31 (no sign, no trailing characters).
static int parse_id(const char* text, unsigned long* out)
{
    char* end = NULL;
    errno = 0;
    if (text[0] < '1' || text[0] > '9') {
        return -1;
    }
    *out = strtoul(text, &end, 10);
    return (errno != 0 || *end != '\0' || *out > 0x7fffffffUL) ? -1 : 0;
}

static int die(const char* what)
{
    (void)fprintf(stderr, "RUN_AS result=FAIL step=%s errno=%d(%s)\n", what, errno, strerror(errno));
    return 125;
}

// Copies the value of "<key>:\t..." from /proc/self/status into out.
static void status_field(const char* key, char* out, size_t n)
{
    (void)snprintf(out, n, "?"); // display only: truncation to n is acceptable
    FILE* f = fopen("/proc/self/status", "r");
    if (f == NULL) {
        return;
    }
    char line[256];
    size_t k = strlen(key);
    while (fgets(line, sizeof line, f) != NULL) {
        if (strncmp(line, key, k) == 0 && line[k] == ':') {
            char* v = line + k + 1;
            v += strspn(v, " \t");
            v[strcspn(v, "\n")] = '\0';
            (void)snprintf(out, n, "%s", v); // display only: truncation to n is acceptable
            break;
        }
    }
    fclose(f);
}

// One line with the ids, capability sets and SELinux context of this process.
static void print_state(const char* tag, const char* extra)
{
    char capInh[64];
    char capEff[64];
    char capPrm[64];
    char capBnd[64];
    char capAmb[64];
    char context[128] = "?";
    status_field("CapInh", capInh, sizeof capInh);
    status_field("CapEff", capEff, sizeof capEff);
    status_field("CapPrm", capPrm, sizeof capPrm);
    status_field("CapBnd", capBnd, sizeof capBnd);
    status_field("CapAmb", capAmb, sizeof capAmb);
    FILE* f = fopen("/proc/self/attr/current", "r");
    if (f != NULL) {
        if (fgets(context, sizeof context, f) == NULL) {
            (void)snprintf(context, sizeof context, "?"); // fits: one character
        }
        context[strcspn(context, "\n")] = '\0';
        fclose(f);
    }
    printf(
        "%s uid=%u euid=%u gid=%u egid=%u groups=%d CapInh=%s CapEff=%s CapPrm=%s CapBnd=%s CapAmb=%s %scontext=%s\n",
        tag, (unsigned)getuid(), (unsigned)geteuid(), (unsigned)getgid(), (unsigned)getegid(), getgroups(0, NULL),
        capInh, capEff, capPrm, capBnd, capAmb, extra, context);
    fflush(stdout);
}

// Checks that deny is a root-owned 0700 directory in which root can still
// create a file; the probe path is left in probe. 0, or the exit code.
static int check_deny_dir(const char* deny, char* probe, size_t n)
{
    struct stat st;
    if (stat(deny, &st) != 0) {
        return die("stat-deny-dir");
    }
    if (st.st_uid != 0 || !S_ISDIR(st.st_mode) || (st.st_mode & 077) != 0) {
        errno = EINVAL;
        return die("deny-dir-not-root-0700");
    }
    // Positive control: still root, the probe can be created, so EACCES later
    // comes from the dropped privileges and not from the directory or the path.
    // One name per process: the runner starts two run_as at the same time.
    const int probeLen = snprintf(probe, n, "%s/run_as_probe.%d", deny, (int)getpid());
    if (probeLen < 0 || (size_t)probeLen >= n) {
        errno = ENAMETOOLONG;
        return die("deny-path-too-long");
    }
    const int rootFd = open(probe, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (rootFd < 0) {
        return die("deny-dir-root-create");
    }
    close(rootFd);
    if (unlink(probe) != 0) {
        return die("deny-dir-root-unlink");
    }
    return 0;
}

// Takes uid/gid with no supplementary groups and clears the capability sets.
// 0, or the exit code.
static int drop_privileges(uid_t uid, gid_t gid, struct __user_cap_data_struct now[2])
{
    // The bounding set and PR_SET_NO_NEW_PRIVS are left as for any process: on the
    // OHOS device an empty bounding set makes exec of toybox fail with EPERM (cause
    // not confirmed; toybox gains capabilities on exec, see the test document).
    // Ambient is cleared first; it is checked again below with the other sets.
    if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0) != 0 && errno != EINVAL) {
        return die("ambient-clear");
    }
    if (setgroups(0, NULL) != 0) {
        return die("setgroups");
    }
    if (setresgid(gid, gid, gid) != 0) {
        return die("setresgid");
    }
    if (setresuid(uid, uid, uid) != 0) {
        return die("setresuid");
    }

    struct __user_cap_header_struct header = {_LINUX_CAPABILITY_VERSION_3, 0};
    struct __user_cap_data_struct data[2] = {{0}};
    if (syscall(SYS_capset, &header, data) != 0) {
        return die("capset");
    }
    if (syscall(SYS_capget, &header, now) != 0) {
        return die("capget");
    }
    return 0;
}

// Checks that all ids are uid/gid, no groups and no capabilities are left.
// 0, or the exit code.
static int verify_dropped(uid_t uid, gid_t gid, const struct __user_cap_data_struct now[2])
{
    uid_t r;
    uid_t e;
    uid_t s;
    gid_t rg;
    gid_t eg;
    gid_t sg;
    if (getresuid(&r, &e, &s) != 0 || getresgid(&rg, &eg, &sg) != 0) {
        return die("getres");
    }
    const int groups = getgroups(0, NULL);
    const unsigned caps = now[0].effective | now[1].effective | now[0].permitted | now[1].permitted |
                          now[0].inheritable | now[1].inheritable;
    char capAmb[64];
    status_field("CapAmb", capAmb, sizeof capAmb);
    if (r != uid || e != uid || s != uid || rg != gid || eg != gid || sg != gid || groups != 0 || caps != 0 ||
        strcmp(capAmb, "0000000000000000") != 0) {
        errno = EPERM;
        return die("verify-ids-caps");
    }
    return 0;
}

// The DAC check the dropped capabilities would bypass. 0, or the exit code.
static int check_denied(const char* probe)
{
    const int fd = open(probe, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    const int denyErrno = errno;
    if (fd >= 0) {
        close(fd);
        unlink(probe);
        errno = EPERM;
        return die("deny-dir-writable");
    }
    if (denyErrno != EACCES) {
        errno = denyErrno;
        return die("deny-dir-unexpected-errno");
    }
    return 0;
}

int main(int argc, char** argv)
{
    if (argc == 2 && strcmp(argv[1], "--caps") == 0) {
        print_state("RUN_AS_CAPS", "");
        return 0;
    }
    if (argc < 5) {
        (void)fprintf(stderr, "usage: run_as <uid> <gid> <deny_dir> <cmd> [args...]\n");
        return 125;
    }
    unsigned long uidValue;
    unsigned long gidValue;
    if (parse_id(argv[1], &uidValue) != 0 || parse_id(argv[2], &gidValue) != 0) {
        errno = EINVAL;
        return die("ids-not-nonzero-decimal");
    }
    const uid_t uid = (uid_t)uidValue;
    const gid_t gid = (gid_t)gidValue;
    char probe[4096];
    int rc = check_deny_dir(argv[3], probe, sizeof probe);
    if (rc != 0) {
        return rc;
    }
    struct __user_cap_data_struct now[2] = {{0}};
    rc = drop_privileges(uid, gid, now);
    if (rc == 0) {
        rc = verify_dropped(uid, gid, now);
    }
    if (rc == 0) {
        rc = check_denied(probe);
    }
    if (rc != 0) {
        return rc;
    }

    print_state("RUN_AS", "deny=EACCES result=PASS ");
    execvp(argv[4], argv + 4);
    return die("exec");
}
