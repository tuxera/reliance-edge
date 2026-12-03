/*             ----> DO NOT REMOVE THE FOLLOWING NOTICE <----

                  Copyright (c) 2014-2025 Tuxera US Inc.
                      All Rights Reserved Worldwide.

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; use version 2 of the License.

    This program is distributed in the hope that it will be useful,
    but "AS-IS," WITHOUT ANY WARRANTY; without even the implied warranty
    of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with this program; if not, see <https://www.gnu.org/licenses/>.
*/
/*  Businesses and individuals that for commercial or other reasons cannot
    comply with the terms of the GPLv2 license must obtain a commercial
    license before incorporating Reliance Edge into proprietary software
    for distribution in any form.

    Visit https://www.tuxera.com/products/tuxera-edge-fs/ for more information.
*/
/** @file
    @brief Implements a Reliance Edge FUSE (File System in User Space) port
           for Linux and Windows.

    Two versions of the FUSE API are supported.  The version is selected at
    compile time by `FUSE_USE_VERSION`, which may be defined on the compiler
    command line:

    - libfuse 3 (`FUSE_USE_VERSION` >= 30) is the default on Linux.
    - libfuse 2 (`FUSE_USE_VERSION` < 30) is the default on Windows, since it is
      the only FUSE API implemented by Dokany's FUSE wrapper (dokanfuse).  It
      can also be used on Linux, for systems which don't have libfuse 3.

    libfuse 2 is the API which is common to both platforms, so the file system
    operations are implemented with the libfuse 2 signatures.  The operations
    whose signatures were changed by libfuse 3 have `fuse3_red_*()` wrappers.
*/
#ifndef FUSE_USE_VERSION
  #ifdef _WIN32
    #define FUSE_USE_VERSION 26
  #else
    #define FUSE_USE_VERSION 31
  #endif
#endif

#if FUSE_USE_VERSION >= 30
  #include <fuse3/fuse.h>
#else
  #include <fuse.h>
#endif
#include <stdlib.h>
#include <stdio.h>
#include <stddef.h>
#include <string.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/types.h>
#include <sys/stat.h>

#ifdef __linux__
#include <unistd.h>
#include <pthread.h>

#ifdef st_atime
  #define POSIX_2008_STAT

  /*  These undefs are preset to remove the definitions for the fields of the
      same name in the POSIX time and stat code.  If these are not present, a
      very cryptic error message will occur if this is compiled on a Linux (or
      other POSIX-based) system.
  */
  #undef st_atime
  #undef st_mtime
  #undef st_ctime
#endif

#endif /* ifdef __linux__ */

#ifdef _WIN32
#include <windows.h>

#define _MODE_T_
typedef unsigned int mode_t;

#define stat FUSE_STAT
#define off_t FUSE_OFF_T

#define PATH_MAX 512U /* Long enough for volume prefix + Windows path */
#define POSIX_2008_STAT

#endif /* ifdef _WIN32 */

#include <redfs.h>

#if REDCONF_API_POSIX == 1

#include <redposix.h>
#include <redtoolcmn.h>
#include <redvolume.h>


#if REDCONF_POSIX_OWNER_PERM == 1

/*  The os/linux/services/osuidgid.c implementation of these functions isn't
    suitable for FUSE.  That file is stripped from the FUSE build and instead
    we reimplement the functions here.
*/
uint32_t RedOsUserId(void)
{
    /*  On the --format code path, these functions are called before FUSE is
        initialized, and with Dokany fuse_get_context() has been observed to
        return NULL in that situation.
    */
    const struct fuse_context *c = fuse_get_context();
    return (c != NULL) ? c->uid : RED_ROOT_USER;
}
uint32_t RedOsGroupId(void)
{
    const struct fuse_context *c = fuse_get_context();
    return (c != NULL) ? c->gid : 0U;
}
bool RedOsIsGroupMember(uint32_t ulGid) { return RedOsGroupId() == ulGid; }
bool RedOsIsPrivileged(void)
{
    /*  User is always privileged.  This implicitly disables all permissions
        enforcement in the Reliance Edge POSIX-like API, which is what we want:
        edge-u is a developer tool, intended to allow the developer to view and
        modify a file system on removable media from an embedded target.  If
        we enforced permissions, that would just get in the way.  If permissions
        enforcement is really desired, then -o default_permissions (a FUSE mount
        option) can be used to enable enforcement in the kernel.
    */
    return true;
}

  /*  Reliance Edge uses the same permission bit values as Linux.  The code
      assumes that no translation needs to occur: make sure that this is the
      case.
  */
  #if (RED_S_IFREG != S_IFREG) || (RED_S_IFDIR != S_IFDIR)
    #error "error: Reliance Edge type bits don't match host OS permission bits!"
  #endif
  #if defined(__linux__) && ((RED_S_ISUID != S_ISUID) || (RED_S_ISGID != S_ISGID) || (RED_S_ISVTX != S_ISVTX) || \
      (RED_S_IRWXU != S_IRWXU) || (RED_S_IRWXG != S_IRWXG) || (RED_S_IRWXO != S_IRWXO))
    #error "error: Reliance Edge permission bits don't match host OS permission bits!"
  #endif

#endif /* REDCONF_POSIX_OWNER_PERM == 1 */


typedef struct
{
    const char *pszVolSpec;
    const char *pszBDevSpec;
    int         fFormat;    /* Logically a boolean but type must be int */
    int         fShowHelp;  /* Same as above */
} REDOPTIONS;


static int fuse_red_getattr(const char *pszPath, struct stat *stbuf);
static int fuse_red_access(const char *pszPath, int mask);
static int fuse_red_create(const char *pszPath, mode_t mode, struct fuse_file_info *pFileInfo);
static int fuse_red_mkdir(const char *pszPath, mode_t mode);
static int fuse_red_unlink(const char *pszPath);
static int fuse_red_rmdir(const char *pszPath);
static int fuse_red_rename(const char *pszOldPath, const char *pszNewPath);
static int fuse_red_link(const char *pszOldPath, const char *pszNewPath);
static int fuse_red_chmod(const char *pszPath, mode_t mode);
static int fuse_red_chown(const char *pszPath, uid_t uid, gid_t gid);
static int fuse_red_truncate(const char *pszPath, off_t size);
static int fuse_red_open(const char *pszPath, struct fuse_file_info *pFileInfo);
static int fuse_red_symlink(const char *pszPath, const char *pszSymlink);
static int fuse_red_readlink(const char *pszPath, char *pszBuffer, size_t nBufferSize);
static int fuse_red_read(const char *pszPath, char *pcBuf, size_t size, off_t offset, struct fuse_file_info *pFileInfo);
static int fuse_red_write(const char *pszPath, const char *pcBuf, size_t size, off_t offset, struct fuse_file_info *pFileInfo);
static int fuse_red_statfs(const char *pszPath, struct statvfs *stbuf);
static int fuse_red_release(const char *pszPath, struct fuse_file_info *pFileInfo);
static int fuse_red_fsync(const char *pszPath, int type, struct fuse_file_info *pFileInfo);
static int fuse_red_readdir(const char *pszPath, void *buf, fuse_fill_dir_t filler, off_t offset, struct fuse_file_info *pFileInfo);
static int fuse_red_fsyncdir(const char *pszPath, int type, struct fuse_file_info *pFileInfo);
static void *fuse_red_init(struct fuse_conn_info *conn);
static void fuse_red_destroy(void *context);
static int fuse_red_ftruncate(const char *pszPath, off_t size, struct fuse_file_info *pFileInfo);
static int fuse_red_fgetattr(const char *pszPath, struct stat *stbuf, struct fuse_file_info *pFileInfo);
static int fgetattr_sub(struct stat *stbuf,  struct fuse_file_info *pFileInfo);
static int fuse_red_utimens(const char *pszPath, const struct timespec tv[2]);
#if FUSE_USE_VERSION >= 30
static int fuse3_red_getattr(const char *pszPath, struct stat *stbuf, struct fuse_file_info *pFileInfo);
static int fuse3_red_rename(const char *pszOldPath, const char *pszNewPath, unsigned int flags);
static int fuse3_red_chmod(const char *pszPath, mode_t mode, struct fuse_file_info *pFileInfo);
static int fuse3_red_chown(const char *pszPath, uid_t uid, gid_t gid, struct fuse_file_info *pFileInfo);
static int fuse3_red_truncate(const char *pszPath, off_t size, struct fuse_file_info *pFileInfo);
static int fuse3_red_readdir(const char *pszPath, void *pBuf, fuse_fill_dir_t filler, off_t offset, struct fuse_file_info *pFileInfo, enum fuse_readdir_flags flags);
static void *fuse3_red_init(struct fuse_conn_info *conn, struct fuse_config *cfg);
static int fuse3_red_utimens(const char *pszPath, const struct timespec tv[2], struct fuse_file_info *pFileInfo);
#if (REDCONF_READ_ONLY == 0) && (REDCONF_INODE_TIMESTAMPS == 1)
static int utimens_now_omit(const char *pszRedPath, const struct timespec tv[2], uint32_t aulTimes[2]);
#endif
#endif
#if (REDCONF_READ_ONLY == 0) && (REDCONF_INODE_TIMESTAMPS == 1)
static int timespec_to_redtime(const struct timespec *pTS, uint32_t *pulTime);
#endif
static void redstat_to_stat(const REDSTAT *pRedSB, struct stat *pSB);
static mode_t redmode_to_mode(uint16_t uRedMode);
static int rederrno_to_errno(int32_t rederrno);
static uint32_t flags_to_redflags(int flags);
static int32_t red_local_open(const char *pszPath, int flags, mode_t mode);
static int red_make_full_path(const char *pszPath, char *pszBuffer, size_t nBufferSize);
#if REDCONF_PATH_SEPARATOR != '/'
static char *string_copy_replace(const char *pszStr, char cFind, char cReplace);
static void string_replace(char *pszStr, size_t nMax, char cFind, char cReplace);
#endif


static struct fuse_operations red_oper =
{
    .access = fuse_red_access,
    .create = fuse_red_create,
    .mkdir = fuse_red_mkdir,
    .unlink = fuse_red_unlink,
    .rmdir = fuse_red_rmdir,
    .link = fuse_red_link,
    .open = fuse_red_open,
    .symlink = fuse_red_symlink,
    .readlink = fuse_red_readlink,
    .read = fuse_red_read,
    .write = fuse_red_write,
    .statfs = fuse_red_statfs,
    .release = fuse_red_release,
    .fsync = fuse_red_fsync,
    .fsyncdir = fuse_red_fsyncdir,
    .destroy = fuse_red_destroy,

    /*  Operations whose signatures differ between libfuse 2 and libfuse 3.
        libfuse 3 has no ->ftruncate() or ->fgetattr(): the file info is instead
        passed to ->truncate() and ->getattr().
    */
  #if FUSE_USE_VERSION >= 30
    .getattr = fuse3_red_getattr,
    .rename = fuse3_red_rename,
    .chmod = fuse3_red_chmod,
    .chown = fuse3_red_chown,
    .truncate = fuse3_red_truncate,
    .readdir = fuse3_red_readdir,
    .init = fuse3_red_init,
    .utimens = fuse3_red_utimens
  #else
    .getattr = fuse_red_getattr,
    .rename = fuse_red_rename,
    .chmod = fuse_red_chmod,
    .chown = fuse_red_chown,
    .truncate = fuse_red_truncate,
    .readdir = fuse_red_readdir,
    .init = fuse_red_init,
    .utimens = fuse_red_utimens,
    .ftruncate = fuse_red_ftruncate,
    .fgetattr = fuse_red_fgetattr
  #endif
};


static uint8_t gbVolume;
static const char *gpszVolume;

#ifdef _WIN32
static CRITICAL_SECTION gFuseMutex;
#define REDFS_LOCK() EnterCriticalSection(&gFuseMutex)
#define REDFS_UNLOCK() LeaveCriticalSection(&gFuseMutex)
#else
static pthread_mutex_t gFuseMutex = PTHREAD_MUTEX_INITIALIZER;
#define REDFS_LOCK() (void)pthread_mutex_lock(&gFuseMutex)
#define REDFS_UNLOCK() (void)pthread_mutex_unlock(&gFuseMutex)
#endif


static REDOPTIONS gOptions;

#define OPTION(t, p) { t, offsetof(REDOPTIONS, p), 1 }

static const struct fuse_opt gaOptionSpec[] =
{
    OPTION("--vol=%s", pszVolSpec),
    OPTION("--dev=%s", pszBDevSpec),
    OPTION("-D %s", pszBDevSpec),
    OPTION("--format", fFormat),
    OPTION("-h", fShowHelp),
    OPTION("--help", fShowHelp),
    FUSE_OPT_END
};


static void show_help(
    const char *progname)
{
    fprintf(stderr, "usage: %s <mountpoint> [options]\n\n", progname);
    fprintf(stderr,
"Reliance Edge specific options:\n"
"    --vol=volumeID             A volume number (e.g., 2) or a volume path\n"
"                               prefix (e.g., VOL1: or /data) of the volume to\n"
"                               mount.  Mandatory if Reliance Edge is configured\n"
"                               with multiple volumes.\n"
"    --dev=devname, -D devname  Specifies the device name.  This can be the\n"
"                               path and name of a file disk (e.g., red.bin);\n"
"                               or an OS-specific reference to a device (on\n"
"                               Linux, a device file like /dev/sdb).\n"
"    --format                   Format the volume before mounting with fuse.\n"
"\n");
}


/** @brief Entry point for the Reliance Edge FUSE implementation.

    Reliance Edge can be installed as a FUSE driver (File System in User Space)
    on Linux.  This allows a user to mount a Reliance Edge volume within a
    folder so that it appears like a native Linux file system.  The contents of
    the volume can then be accessed with a file browser or any other Linux
    program.

    This function is a simple wrapper to parse Reliance Edge-specific options
    before calling fuse_main.
*/
int main(
    int                 argc,
    char               *argv[])
{
    int                 result;
    bool                fShowHelp = false;
    bool                fUsageError = false;
    struct fuse_args    args = FUSE_ARGS_INIT(argc, argv);
    REDSTATUS           status;     /* For RedOsBDevConfig() return value */

    (void)argc;

  #ifdef _WIN32
    InitializeCriticalSection(&gFuseMutex);
  #endif

    /*  Initialize immediately to ensure the output is printed.
    */
    if(red_init() != 0)
    {
        fprintf(stderr, "Unexpected error %d from red_init()\n", (int)red_errno);
        return 1;
    }

    /*  Parse options
    */
    if(fuse_opt_parse(&args, &gOptions, gaOptionSpec, NULL) == -1)
    {
        return 1;
    }

    if(gOptions.fShowHelp)
    {
        fShowHelp = true;
        goto ShowHelp;
    }

    if(gOptions.pszBDevSpec == NULL)
    {
        fprintf(stderr, "You need to specify a file name (option --dev) for Reliance Edge\n\n");
        fShowHelp = true;
        fUsageError = true;
        goto ShowHelp;
    }

    if(gOptions.pszVolSpec == NULL)
    {
        /*  If there is only one volume, use it.  Otherwise require the user to
            specify.
        */
      #if REDCONF_VOLUME_COUNT == 1
        gOptions.pszVolSpec = "0";
      #else
        fprintf(stderr, "You need to specify a Reliance Edge volume name or number (option --vol)\n\n");
        fShowHelp = true;
        fUsageError = true;
        goto ShowHelp;
      #endif
    }

    assert(gOptions.pszVolSpec != NULL);
    gbVolume = RedFindVolumeNumber(gOptions.pszVolSpec);
    if(gbVolume >= REDCONF_VOLUME_COUNT)
    {
        fprintf(stderr, "Invalid volume specifier \"%s\"\n", gOptions.pszVolSpec);
        return 1;
    }

    gpszVolume = gaRedVolConf[gbVolume].pszPathPrefix;

    status = RedOsBDevConfig(gbVolume, gOptions.pszBDevSpec);
    if(status != 0)
    {
        fprintf(stderr, "Unexpected error %d from RedOsBDevConfig()\n", (int)status);
        return 1;
    }

    if(gOptions.fFormat)
    {
      #if (REDCONF_READ_ONLY == 0) && (REDCONF_API_POSIX_FORMAT == 1)
        if(red_format(gpszVolume) != 0)
        {
            fprintf(stderr, "Error %d from red_format().\n"
"    Make sure you can access the device specified and that it is compatible\n"
"    with your Reliance Edge volume configuration.\n", (int)red_errno);
            return 1;
        }
      #else
        fprintf(stderr, "red_format() is not supported\n");
        return 1;
      #endif
    }

    if(red_mount(gpszVolume) != 0)
    {
        fprintf(stderr, "Error %d from red_mount().\n"
"    Make sure you can access the device specified and that it is compatible\n"
"    with your Reliance Edge volume configuration.\n", (int)red_errno);
        return 1;
    }

  ShowHelp:
    /*  When --help is specified, first print our own file-system
        specific help text, then signal fuse_main to show
        additional help (by adding `--help` to the options again)
        without usage: line (by setting argv[0] to the empty
        string)
    */
    if(fShowHelp)
    {
        show_help(argv[0]);
        result = fuse_opt_add_arg(&args, "--help");
        assert(result == 0);
        args.argv[0] = (char *)"";
    }

    result = fuse_main(args.argc, args.argv, &red_oper, NULL);

    /*  After showing the help, libfuse 2's fuse_main() returns 1 but libfuse
        3's returns 0.  If the help was shown because of a usage error, exit
        with an error status regardless of the libfuse version.
    */
    if(fUsageError)
    {
        result = 1;
    }

    return result;
}


static int fuse_red_getattr(
    const char     *pszPath,
    struct stat    *stbuf)
{
    int             result;
    int32_t         iFd;

    REDFS_LOCK();

    iFd = red_local_open(pszPath, O_RDONLY, 0);
    if(iFd < 0)
    {
        result = rederrno_to_errno(red_errno);
    }
    else
    {
        struct fuse_file_info fileInfo;

        fileInfo.fh = (uint64_t)iFd;

        result = fgetattr_sub(stbuf, &fileInfo);

        if((red_close(iFd) != 0) && (result == 0))
        {
            result = rederrno_to_errno(red_errno);
        }
    }

    REDFS_UNLOCK();

    return result;
}


/*  Note that this function is rarely called: an explicit access(2) call or a
    chdir(2) will invoke it, but other path-based operations do not.  As a
    result, implementing this function does _not_ mean that permissions are
    enforced by this FUSE driver.  To enforce permissions with FUSE, either:
    a) permission checks must be done internally for each operation, which we do
    _not_ do; or b) the file system must be mounted with -o default_permissions.
    In the latter case, the Linux kernel will enforce the permissions without
    assistance from the FUSE driver (this function will not be called).
*/
static int fuse_red_access(
    const char *pszPath,
    int         mask)
{
    struct stat st;
    int         result;

    result = fuse_red_getattr(pszPath, &st);

  #if REDCONF_POSIX_OWNER_PERM == 1 && defined(__linux__)
    if(result == 0)
    {
        const struct fuse_context  *pCtx = fuse_get_context();
        bool                        fUib = pCtx->uid == st.st_uid;
        bool                        fGib = pCtx->gid == st.st_gid;
        mode_t                      mode = st.st_mode;

        if(    (    ((mask & X_OK) != 0)
                 && (fUib
                      ? ((mode & S_IXUSR) == 0U)
                      : (fGib
                          ? ((mode & S_IXGRP) == 0U)
                          : ((mode & S_IXOTH) == 0U))))
            || (    ((mask & W_OK) != 0)
                 && (fUib
                      ? ((mode & S_IWUSR) == 0U)
                      : (fGib
                          ? ((mode & S_IWGRP) == 0U)
                          : ((mode & S_IWOTH) == 0U))))
            || (    ((mask & R_OK) != 0)
                 && (fUib
                      ? ((mode & S_IRUSR) == 0U)
                      : (fGib
                          ? ((mode & S_IRGRP) == 0U)
                          : ((mode & S_IROTH) == 0U)))))
        {
            result = -EACCES;
        }

        /*  "Oh, I'm sorry, Sir, go ahead, I didn't realize you were root."
        */
        if((result == -EACCES) && (pCtx->uid == RED_ROOT_USER))
        {
            result = 0;
        }
    }
  #else
    /*  In this configuration, Reliance Edge doesn't support permissions, so
        access is always OK as long as we can successfully open the file.
    */
    (void)mask;
  #endif

    return result;
}


static int fuse_red_create(
    const char             *pszPath,
    mode_t                  mode,
    struct fuse_file_info  *pFileInfo)
{
    int32_t                 iFd;
    int                     result = 0;

    assert(pFileInfo != NULL);

    REDFS_LOCK();

    iFd = red_local_open(pszPath, pFileInfo->flags | O_CREAT, mode);
    if(iFd < 0)
    {
        result = rederrno_to_errno(red_errno);
    }
    else
    {
        pFileInfo->fh = (uint64_t)iFd;
    }

    REDFS_UNLOCK();

    return result;
}


static int fuse_red_mkdir(
    const char *pszPath,
    mode_t      mode)
{
  #if (REDCONF_READ_ONLY == 0) && (REDCONF_API_POSIX_MKDIR == 1)
    int         result;
    char        szRedPath[PATH_MAX];

    REDFS_LOCK();

    result = red_make_full_path(pszPath, szRedPath, sizeof(szRedPath));
    if(result == 0)
    {
        int32_t status;

      #if REDCONF_POSIX_OWNER_PERM == 1
        status = red_mkdir2(szRedPath, (uint16_t)mode & RED_S_IALLUGO);
      #else
        (void)mode;
        status = red_mkdir(szRedPath);
      #endif

        if(status != 0)
        {
            result = rederrno_to_errno(red_errno);
        }
    }

    REDFS_UNLOCK();

    return result;
  #else
    (void)pszPath;
    (void)mode;

    return -ENOSYS;
  #endif
}


static int fuse_red_unlink(
    const char *pszPath)
{
  #if (REDCONF_READ_ONLY == 0) && (REDCONF_API_POSIX_UNLINK == 1)
    int         result;
    char        szRedPath[PATH_MAX];

    REDFS_LOCK();

    result = red_make_full_path(pszPath, szRedPath, sizeof(szRedPath));
    if(result == 0)
    {
        if(red_unlink(szRedPath) != 0)
        {
            result = rederrno_to_errno(red_errno);
        }
    }

    REDFS_UNLOCK();

    return result;
  #else
    (void)pszPath;

    return -ENOSYS;
  #endif
}


static int fuse_red_rmdir(
    const char *pszPath)
{
  #if (REDCONF_READ_ONLY == 0) && (REDCONF_API_POSIX_RMDIR == 1)
    int         result;
    char        szRedPath[PATH_MAX];

    REDFS_LOCK();

    result = red_make_full_path(pszPath, szRedPath, sizeof(szRedPath));
    if(result == 0)
    {
        if(red_rmdir(szRedPath) != 0)
        {
            result = rederrno_to_errno(red_errno);
        }
    }

    REDFS_UNLOCK();

    return result;
  #else
    (void)pszPath;

    return -ENOSYS;
  #endif
}


static int fuse_red_rename(
    const char *pszOldPath,
    const char *pszNewPath)
{
  #if (REDCONF_READ_ONLY == 0) && (REDCONF_API_POSIX_RENAME == 1)
    int         result;
    char        szOldRedPath[PATH_MAX];
    char        szNewRedPath[PATH_MAX];

    REDFS_LOCK();

    result = red_make_full_path(pszOldPath, szOldRedPath, sizeof(szOldRedPath));

    if(result == 0)
    {
        result = red_make_full_path(pszNewPath, szNewRedPath, sizeof(szNewRedPath));
    }

    if(result == 0)
    {
        if(red_rename(szOldRedPath, szNewRedPath) != 0)
        {
            result = rederrno_to_errno(red_errno);
        }
    }

    REDFS_UNLOCK();

    return result;
  #else
    (void)pszOldPath;
    (void)pszNewPath;

    return -ENOSYS;
  #endif
}


static int fuse_red_link(
    const char *pszOldPath,
    const char *pszNewPath)
{
  #if (REDCONF_READ_ONLY == 0) && (REDCONF_API_POSIX_LINK == 1)
    int         result;
    char        szOldRedPath[PATH_MAX];
    char        szNewRedPath[PATH_MAX];

    REDFS_LOCK();

    result = red_make_full_path(pszOldPath, szOldRedPath, sizeof(szOldRedPath));

    if(result == 0)
    {
        result = red_make_full_path(pszNewPath, szNewRedPath, sizeof(szNewRedPath));
    }

    if(result == 0)
    {
        if(red_link(szOldRedPath, szNewRedPath) != 0)
        {
            result = rederrno_to_errno(red_errno);
        }
    }

    REDFS_UNLOCK();

    return result;
  #else
    (void)pszOldPath;
    (void)pszNewPath;

    return -ENOSYS;
  #endif
}


static int fuse_red_chmod(
    const char *pszPath,
    mode_t      mode)
{
  #if (REDCONF_READ_ONLY == 0) && (REDCONF_POSIX_OWNER_PERM == 1)
    int         result;
    char        szRedPath[PATH_MAX];

    REDFS_LOCK();

    result = red_make_full_path(pszPath, szRedPath, sizeof(szRedPath));
    if(result == 0)
    {
        if(red_chmod(szRedPath, (uint16_t)mode & RED_S_IALLUGO) != 0)
        {
            result = rederrno_to_errno(red_errno);
        }
    }

    REDFS_UNLOCK();

    return result;
  #else
    /*  We don't support this, but FUSE whines if it's not implemented.
    */
    (void)pszPath;
    (void)mode;

    return -ENOSYS;
  #endif
}


static int fuse_red_chown(
    const char *pszPath,
    uid_t       uid,
    gid_t       gid)
{
  #if (REDCONF_READ_ONLY == 0) && (REDCONF_POSIX_OWNER_PERM == 1)
    int         result;
    char        szRedPath[PATH_MAX];

    REDFS_LOCK();

    result = red_make_full_path(pszPath, szRedPath, sizeof(szRedPath));
    if(result == 0)
    {
        /*  FUSE has already followed any symbolic link that the caller wanted
            followed.  If the path names a symbolic link, the caller is changing
            the owner of the link itself (as with "chown -h"), so the link must
            not be followed.
        */
        if(red_fchownat(RED_AT_FDNONE, szRedPath, (uint32_t)uid, (uint32_t)gid, RED_AT_SYMLINK_NOFOLLOW) != 0)
        {
            result = rederrno_to_errno(red_errno);
        }
    }

    REDFS_UNLOCK();

    return result;
  #else
    (void)pszPath;
    (void)uid;
    (void)gid;

    return -ENOSYS;
  #endif
}


static int fuse_red_truncate(
    const char *pszPath,
    off_t       size)
{
  #if (REDCONF_READ_ONLY == 0) && (REDCONF_API_POSIX_FTRUNCATE == 1)
    int32_t     iFd;
    int         result = 0;

    if(size < 0)
    {
        return -EINVAL;
    }

    REDFS_LOCK();

    iFd = red_local_open(pszPath, O_WRONLY, 0);
    if(iFd < 0)
    {
        result = rederrno_to_errno(red_errno);
    }
    else
    {
        if(red_ftruncate(iFd, (uint64_t)size) != 0)
        {
            result = rederrno_to_errno(red_errno);
        }

        if((red_close(iFd) != 0) && (result == 0))
        {
            result = rederrno_to_errno(red_errno);
        }
    }

    REDFS_UNLOCK();

    return result;
  #else
    (void)pszPath;
    (void)size;

    return -ENOSYS;
  #endif
}


static int fuse_red_open(
    const char             *pszPath,
    struct fuse_file_info  *pFileInfo)
{
    int32_t                 iFd;
    int                     result = 0;

    assert(pFileInfo != NULL);

    /*  FUSE documentation says O_CREAT is never passed to this function.  If
        O_CREAT is passed to open():
        - If the file does not exist, FUSE calls ->create()
        - If the file exists, FUSE masks off O_CREAT and calls ->open()
    */
    assert((pFileInfo->flags & O_CREAT) == 0);

    REDFS_LOCK();

    iFd = red_local_open(pszPath, pFileInfo->flags, 0);
    if(iFd < 0)
    {
        result = rederrno_to_errno(red_errno);
    }
    else
    {
        pFileInfo->fh = (uint64_t)iFd;
    }

    REDFS_UNLOCK();

    return result;
}


static int fuse_red_symlink(
    const char *pszPath,
    const char *pszSymlink)
{
  #if (REDCONF_READ_ONLY == 0) && (REDCONF_API_POSIX_SYMLINK == 1)
    int         result;
    char        szRedPath[PATH_MAX];

    REDFS_LOCK();

    result = red_make_full_path(pszSymlink, szRedPath, sizeof(szRedPath));

    if(result == 0)
    {
      #if REDCONF_PATH_SEPARATOR != '/'
        char *pszPathRedfs;

        pszPathRedfs = string_copy_replace(pszPath, '/', REDCONF_PATH_SEPARATOR);
        pszPath = pszPathRedfs;
        if(pszPathRedfs == NULL)
        {
            result = -ENOMEM;
        }
        else
      #endif
        {
            if(red_symlink(pszPath, szRedPath) != 0)
            {
                result = rederrno_to_errno(red_errno);
            }

          #if REDCONF_PATH_SEPARATOR != '/'
            free(pszPathRedfs);
          #endif
        }
    }

    REDFS_UNLOCK();

    return result;
  #else
    (void)pszPath;
    (void)pszSymlink;

    return -ENOSYS;
  #endif
}


static int fuse_red_readlink(
    const char *pszPath,
    char       *pszBuffer,
    size_t      nBufferSize)
{
  #if REDCONF_API_POSIX_SYMLINK == 1
    int         result;
    char        szRedPath[PATH_MAX];

    REDFS_LOCK();

    result = red_make_full_path(pszPath, szRedPath, sizeof(szRedPath));

    if(result == 0)
    {
        if(red_readlink(szRedPath, pszBuffer, (uint32_t)nBufferSize) < 0)
        {
            result = rederrno_to_errno(red_errno);
        }
      #if REDCONF_PATH_SEPARATOR != '/'
        else
        {
            string_replace(pszBuffer, nBufferSize, REDCONF_PATH_SEPARATOR, '/');
        }
      #endif
    }

    REDFS_UNLOCK();

    return result;
  #else
    (void)pszPath;
    (void)pszBuffer;
    (void)nBufferSize;

    return -ENOSYS;
  #endif
}


static int fuse_red_read(
    const char             *pszPath,
    char                   *pcBuf,
    size_t                  size,
    off_t                   offset,
    struct fuse_file_info  *pFileInfo)
{
    int32_t                 iFd;
    int                     result = 0;

    (void)pszPath;

    assert(pFileInfo != NULL);
    if(offset < 0 || size > INT_MAX)
    {
        return -EINVAL;
    }

    REDFS_LOCK();

    iFd = (int32_t)pFileInfo->fh;
    result = (int)red_pread(iFd, pcBuf, (uint32_t)size, (uint64_t)offset);
    if(result < 0)
    {
        result = rederrno_to_errno(red_errno);
    }

    REDFS_UNLOCK();

    return result;
}


static int fuse_red_write(
    const char             *pszPath,
    const char             *pcBuf,
    size_t                  size,
    off_t                   offset,
    struct fuse_file_info  *pFileInfo)
{
  #if REDCONF_READ_ONLY == 0
    int32_t                 iFd;
    int                     result = 0;

    (void)pszPath;

    assert(pFileInfo != NULL);
    if(offset < 0 || size > INT_MAX)
    {
        return -EINVAL;
    }

    REDFS_LOCK();

    iFd = (int32_t)pFileInfo->fh;
    result = (int)red_pwrite(iFd, pcBuf, (uint32_t)size, (uint64_t)offset);
    if(result < 0)
    {
        result = rederrno_to_errno(red_errno);
    }

    REDFS_UNLOCK();

    return result;
  #else
    (void)pszPath;
    (void)pcBuf;
    (void)size;
    (void)offset;
    (void)pFileInfo;

    return -ENOSYS;
  #endif
}


static int fuse_red_statfs(
    const char     *pszPath,
    struct statvfs *stbuf)
{
    int             result = 0;
    REDSTATFS       redstbuf;

    (void)pszPath;

    REDFS_LOCK();

    result = red_statvfs(gpszVolume, &redstbuf);
    if(result == -1)
    {
        result = rederrno_to_errno(red_errno);
    }
    else
    {
        stbuf->f_bsize = redstbuf.f_bsize;
        stbuf->f_frsize = redstbuf.f_frsize;
        stbuf->f_blocks = redstbuf.f_blocks;
        stbuf->f_bfree = redstbuf.f_bfree;
        stbuf->f_bavail = redstbuf.f_bavail;
        stbuf->f_files = redstbuf.f_files;
        stbuf->f_ffree = redstbuf.f_ffree;
        stbuf->f_favail = redstbuf.f_favail;
        stbuf->f_fsid = redstbuf.f_fsid;
        stbuf->f_flag = redstbuf.f_flag;
        stbuf->f_namemax = redstbuf.f_namemax;
    }

    REDFS_UNLOCK();

    return result;
}


static int fuse_red_release(
    const char             *pszPath,
    struct fuse_file_info  *pFileInfo)
{
    int                     result = 0;

    assert(pFileInfo != NULL);

    (void)pszPath;

    REDFS_LOCK();

    if(red_close((int32_t)pFileInfo->fh) != 0)
    {
        result = rederrno_to_errno(red_errno);
    }

    REDFS_UNLOCK();

    return result;
}


static int fuse_red_fsync(
    const char             *pszPath,
    int                     type,
    struct fuse_file_info  *pFileInfo)
{
  #if REDCONF_READ_ONLY == 0
    int                     result = 0;

    assert(pFileInfo != NULL);

    (void)pszPath;
    (void)type;

    REDFS_LOCK();

    if(red_fsync((int32_t)pFileInfo->fh) != 0)
    {
        result = rederrno_to_errno(red_errno);
    }

    REDFS_UNLOCK();

    return result;
  #else
    (void)pszPath;
    (void)type;
    (void)pFileInfo;

    return -ENOSYS;
  #endif
}


static int fuse_red_readdir(
    const char             *pszPath,
    void                   *pBuf,
    fuse_fill_dir_t         filler,
    off_t                   offset,
    struct fuse_file_info  *pFileInfo)
{
  #if REDCONF_API_POSIX_READDIR == 1
    REDDIR                 *pDir;
    int                     result;
    char                    szRedPath[PATH_MAX];

    (void)offset;
    (void)pFileInfo;

    REDFS_LOCK();

    result = red_make_full_path(pszPath, szRedPath, sizeof(szRedPath));

    if(result == 0)
    {
        pDir = red_opendir(szRedPath);
        if(pDir == NULL)
        {
            result = rederrno_to_errno(red_errno);
        }
    }

    if(result == 0)
    {
        while(true)
        {
            REDDIRENT  *pDirent;
            struct stat st;

            red_errno = 0;
            pDirent = red_readdir(pDir);
            if(pDirent == NULL)
            {
                if(red_errno != 0)
                {
                    result = rederrno_to_errno(red_errno);
                }

                break;
            }

            redstat_to_stat(&pDirent->d_stat, &st);

            /*  Supplying 0 as the "offset" of all dirents lets filler() know
                that it should read all directory entries at once.

                libfuse 3 added a flags parameter to filler(), but none of the
                flags are needed.  (FUSE_FILL_DIR_DEFAULTS would be clearer than
                a casted zero but it's a recent addition to libfuse 3.)
            */
          #if FUSE_USE_VERSION >= 30
            if(filler(pBuf, pDirent->d_name, &st, 0, (enum fuse_fill_dir_flags)0))
          #else
            if(filler(pBuf, pDirent->d_name, &st, 0))
          #endif
            {
                break;
            }
        }

        if((red_closedir(pDir) != 0) && (result == 0))
        {
            result = rederrno_to_errno(red_errno);
        }
    }

    REDFS_UNLOCK();

    return result;
  #else
    (void)pszPath;
    (void)filler;
    (void)offset;
    (void)pFileInfo;

    return -ENOSYS;
  #endif
}


static int fuse_red_fsyncdir(
    const char             *pszPath,
    int                     type,
    struct fuse_file_info  *pFileInfo)
{
  #if REDCONF_READ_ONLY == 0
    int                     result = 0;

    (void)pszPath;
    (void)type;
    (void)pFileInfo;

    REDFS_LOCK();

    /*  Current implementation: transact if RED_TRANSACT_FSYNC is enabled,
        ignoring the file path given, since this is what red_fsync does
        internally.  This may need to change if the behavior of red_fsync
        changes in the future.
    */
    if((gaRedVolume[gbVolume].ulTransMask & RED_TRANSACT_FSYNC) != 0U)
    {
        if(red_transact(gpszVolume) != 0)
        {
            result = rederrno_to_errno(red_errno);
        }
    }

    REDFS_UNLOCK();

    return result;
  #else
    (void)pszPath;
    (void)type;
    (void)pFileInfo;

    return -ENOSYS;
  #endif
}


static void *fuse_red_init(
    struct fuse_conn_info  *conn)
{
    (void)conn;

    REDFS_LOCK();

    /*  We already called red_mount() in main(); call it again just in case
        fuse_red_destroy() has been called and we are re-mounting.  But ignore
        RED_EBUSY errors because the volume may already be mounted.
    */
    if((red_mount(gpszVolume) != 0) && (red_errno != RED_EBUSY))
    {
        REDFS_UNLOCK();
        fprintf(stderr, "Unexpected error %d from red_mount()\n", (int)red_errno);
        exit(rederrno_to_errno(red_errno));
    }

    REDFS_UNLOCK();

    return NULL;
}


static void fuse_red_destroy(
    void *context)
{
    (void)context;

    REDFS_LOCK();

    if(red_umount(gpszVolume) != 0)
    {
        REDFS_UNLOCK();
        fprintf(stderr, "Unexpected error %d from red_umount()\n", (int)red_errno);
        exit(rederrno_to_errno(red_errno));
    }

    /*  Note: don't uninit just in case fuse_red_init() is called again.
        There is nothing particularly bad about leaving the filesystem
        initialized until the task is aborted.
    */

    REDFS_UNLOCK();
}


static int fuse_red_ftruncate(
    const char             *pszPath,
    off_t                   size,
    struct fuse_file_info  *pFileInfo)
{
  #if (REDCONF_READ_ONLY == 0) && (REDCONF_API_POSIX_FTRUNCATE == 1)
    int                     result = 0;

    (void)pszPath;
    assert(pFileInfo != NULL);

    REDFS_LOCK();

    if(red_ftruncate((int32_t)pFileInfo->fh, (uint64_t)size) != 0)
    {
        result = rederrno_to_errno(red_errno);
    }

    REDFS_UNLOCK();

    return result;
  #else
    (void)pszPath;
    (void)size;
    (void)pFileInfo;

    return -ENOSYS;
  #endif
}


static int fuse_red_fgetattr(
    const char             *pszPath,
    struct stat            *stbuf,
    struct fuse_file_info  *pFileInfo)
{
    int                     result;

    (void)pszPath;
    assert(pFileInfo != NULL);

    REDFS_LOCK();

    result = fgetattr_sub(stbuf, pFileInfo);

    REDFS_UNLOCK();

    return result;
}


static int fgetattr_sub(
    struct stat            *stbuf,
    struct fuse_file_info  *pFileInfo)
{
    int                     result = 0;
    REDSTAT                 redstbuf;

    assert(pFileInfo != NULL);

    if(red_fstat((int32_t)pFileInfo->fh, &redstbuf) != 0)
    {
        result = rederrno_to_errno(red_errno);
    }
    else
    {
        redstat_to_stat(&redstbuf, stbuf);
    }

    return result;
}


static int fuse_red_utimens(
    const char             *pszPath,
    const struct timespec   tv[2])
{
  #if (REDCONF_READ_ONLY == 0) && (REDCONF_INODE_TIMESTAMPS == 1)
    int                     result;
    char                    szRedPath[PATH_MAX];

    REDFS_LOCK();

    result = red_make_full_path(pszPath, szRedPath, sizeof(szRedPath));
    if(result == 0)
    {
        uint32_t    aulTimes[2U];
        uint32_t   *pulTimes;

        if(tv == NULL)
        {
            /*  For both utimens and red_utimesat(), a NULL time pointer means
                to use the current time.
            */
            pulTimes = NULL;
        }
      #if FUSE_USE_VERSION >= 30
        /*  libfuse 3 passes along the special tv_nsec values which are
            described by utimensat(2): UTIME_NOW to set a timestamp to the
            current time and UTIME_OMIT to leave a timestamp unchanged.  libfuse
            2 never does this, since the flag_utime_omit_ok flag isn't set by
            this driver.
        */
        else if((tv[0U].tv_nsec == UTIME_NOW) && (tv[1U].tv_nsec == UTIME_NOW))
        {
            /*  As with utimensat(2), this is equivalent to a NULL time pointer.
                Passing NULL rather than explicit times matters for permission
                checks: red_utimesat() lets a non-owner with write access set
                the current time, but only the owner may set explicit times.
            */
            pulTimes = NULL;
        }
        else if(    (tv[0U].tv_nsec == UTIME_NOW) || (tv[0U].tv_nsec == UTIME_OMIT)
                 || (tv[1U].tv_nsec == UTIME_NOW) || (tv[1U].tv_nsec == UTIME_OMIT))
        {
            result = utimens_now_omit(szRedPath, tv, aulTimes);
            pulTimes = aulTimes;
        }
      #endif
        else
        {
            result = timespec_to_redtime(&tv[0U], &aulTimes[0U]);
            if(result == 0)
            {
                result = timespec_to_redtime(&tv[1U], &aulTimes[1U]);
            }

            pulTimes = aulTimes;
        }

        if(result == 0)
        {
            /*  FUSE has already followed any symbolic link that the caller
                wanted followed.  If the path names a symbolic link, the caller
                is updating the timestamps of the link itself (as with
                "touch -h"), so the link must not be followed.
            */
            if(red_utimesat(RED_AT_FDNONE, szRedPath, pulTimes, RED_AT_SYMLINK_NOFOLLOW) != 0)
            {
                result = rederrno_to_errno(red_errno);
            }
        }
    }

    REDFS_UNLOCK();

    return result;
  #else
    /*  We don't support this, but FUSE whines if it's not implemented.
    */
    (void)pszPath;
    (void)tv;
    return -ENOSYS;
  #endif
}


#if FUSE_USE_VERSION >= 30

/*  libfuse 3 does not have ->fgetattr().  Instead, ->getattr() has a file info
    parameter, which is NULL if the file isn't open.
*/
static int fuse3_red_getattr(
    const char             *pszPath,
    struct stat            *stbuf,
    struct fuse_file_info  *pFileInfo)
{
    int                     result;

    if(pFileInfo != NULL)
    {
        result = fuse_red_fgetattr(pszPath, stbuf, pFileInfo);
    }
    else
    {
        result = fuse_red_getattr(pszPath, stbuf);
    }

    return result;
}


/*  libfuse 3 added the flags parameter, which has the renameat2(2) flags.
*/
static int fuse3_red_rename(
    const char     *pszOldPath,
    const char     *pszNewPath,
    unsigned int    flags)
{
    int             result;

    if(flags != 0U)
    {
        /*  RENAME_NOREPLACE and RENAME_EXCHANGE aren't supported by Reliance
            Edge.  EINVAL is the errno which renameat2(2) specifies for a file
            system that doesn't support one of the flags.  It's also what the
            kernel returns for these flags with libfuse 2.
        */
        result = -EINVAL;
    }
    else
    {
        result = fuse_red_rename(pszOldPath, pszNewPath);
    }

    return result;
}


/*  libfuse 3 added the file info parameter, which may be NULL.  It isn't
    needed, since the path is always provided.
*/
static int fuse3_red_chmod(
    const char             *pszPath,
    mode_t                  mode,
    struct fuse_file_info  *pFileInfo)
{
    (void)pFileInfo;

    return fuse_red_chmod(pszPath, mode);
}


/*  libfuse 3 added the file info parameter, which may be NULL.  It isn't
    needed, since the path is always provided.
*/
static int fuse3_red_chown(
    const char             *pszPath,
    uid_t                   uid,
    gid_t                   gid,
    struct fuse_file_info  *pFileInfo)
{
    (void)pFileInfo;

    return fuse_red_chown(pszPath, uid, gid);
}


/*  libfuse 3 does not have ->ftruncate().  Instead, ->truncate() has a file
    info parameter, which is NULL if the file isn't open.
*/
static int fuse3_red_truncate(
    const char             *pszPath,
    off_t                   size,
    struct fuse_file_info  *pFileInfo)
{
    int                     result;

    if(pFileInfo != NULL)
    {
        result = fuse_red_ftruncate(pszPath, size, pFileInfo);
    }
    else
    {
        result = fuse_red_truncate(pszPath, size);
    }

    return result;
}


/*  libfuse 3 added the flags parameter.  The only flag is FUSE_READDIR_PLUS,
    which is a hint that the file system is allowed to ignore.
*/
static int fuse3_red_readdir(
    const char                 *pszPath,
    void                       *pBuf,
    fuse_fill_dir_t             filler,
    off_t                       offset,
    struct fuse_file_info      *pFileInfo,
    enum fuse_readdir_flags     flags)
{
    (void)flags;

    return fuse_red_readdir(pszPath, pBuf, filler, offset, pFileInfo);
}


/*  libfuse 3 added the configuration parameter.
*/
static void *fuse3_red_init(
    struct fuse_conn_info  *conn,
    struct fuse_config     *cfg)
{
    /*  The default configuration doesn't need to be changed.
    */
    (void)cfg;

    /*  libfuse 3 enables several kernel capabilities by default which libfuse 2
        leaves disabled.  Most of those are harmless, but two of them would
        change how this driver behaves, so disable them:

        - FUSE_CAP_ATOMIC_O_TRUNC: The kernel passes O_TRUNC to ->open() instead
          of calling ->truncate() prior to ->open().  That would break opening
          with O_RDONLY | O_TRUNC, which Linux allows but red_open() does not.
        - FUSE_CAP_HANDLE_KILLPRIV: The file system, rather than the kernel, is
          responsible for clearing the setuid and setgid bits when a file is
          written or truncated; Reliance Edge doesn't do that.  Only enabled by
          default prior to libfuse 3.17.

        Clearing the bits in the want field works with every libfuse 3 version;
        fuse_unset_feature_flag() is preferred but wasn't added until 3.17.
    */
    conn->want &= ~(uint32_t)(FUSE_CAP_ATOMIC_O_TRUNC | FUSE_CAP_HANDLE_KILLPRIV);

    return fuse_red_init(conn);
}


/*  libfuse 3 added the file info parameter, which may be NULL.  It isn't
    needed, since the path is always provided.
*/
static int fuse3_red_utimens(
    const char             *pszPath,
    const struct timespec   tv[2],
    struct fuse_file_info  *pFileInfo)
{
    (void)pFileInfo;

    return fuse_red_utimens(pszPath, tv);
}


#if (REDCONF_READ_ONLY == 0) && (REDCONF_INODE_TIMESTAMPS == 1)
/** @brief Compute the timestamps for ->utimens() when at least one of them is
           `UTIME_NOW` or `UTIME_OMIT`.

    red_utimesat() can either set both timestamps to the current time or set
    both to the specified values.  This function is for the cases in between,
    where it's necessary to supply the current time or the existing timestamp.

    @param pszRedPath   The Reliance Edge path of the file whose timestamps are
                        being updated.
    @param tv           The access time (index 0) and modification time
                        (index 1) provided by FUSE.
    @param aulTimes     On successful return, populated with the access time
                        (index 0) and modification time (index 1) to pass to
                        red_utimesat().

    @return Returns 0 on success or a negative errno value on error.

    @retval -ERANGE A time in @p tv is outside the range that Reliance Edge can
                    store.
*/
static int utimens_now_omit(
    const char             *pszRedPath,
    const struct timespec   tv[2],
    uint32_t                aulTimes[2])
{
    int                     result = 0;
    REDSTAT                 sb;

    /*  The existing timestamps are only needed for UTIME_OMIT, but it's simpler
        to retrieve them unconditionally.  Like fuse_red_utimens(), don't follow
        a symbolic link: if the path names one, the timestamps being updated are
        those of the link itself.
    */
    if(red_fstatat(RED_AT_FDNONE, pszRedPath, &sb, RED_AT_SYMLINK_NOFOLLOW) != 0)
    {
        result = rederrno_to_errno(red_errno);
    }
    else
    {
        uint8_t     i;
        uint32_t    ulNow;

        aulTimes[0U] = sb.st_atime;
        aulTimes[1U] = sb.st_mtime;

        /*  The current time is only needed for UTIME_NOW, but it's simpler
            to retrieve it unconditionally.  This is the same clock that
            red_utimesat() uses when it is told to use the current time.  Read
            it once so that, if both are UTIME_NOW, they get the same value.
        */
        ulNow = RedOsClockGetTime();

        for(i = 0U; (i < 2U) && (result == 0); i++)
        {
            if(tv[i].tv_nsec == UTIME_OMIT)
            {
                /*  Leave the existing timestamp unchanged.
                */
            }
            else if(tv[i].tv_nsec == UTIME_NOW)
            {
                aulTimes[i] = ulNow;
            }
            else
            {
                result = timespec_to_redtime(&tv[i], &aulTimes[i]);
            }
        }
    }

    return result;
}
#endif /* (REDCONF_READ_ONLY == 0) && (REDCONF_INODE_TIMESTAMPS == 1) */

#endif /* FUSE_USE_VERSION >= 30 */


#if (REDCONF_READ_ONLY == 0) && (REDCONF_INODE_TIMESTAMPS == 1)
/** @brief Convert a timestamp provided by FUSE into a Reliance Edge timestamp.

    @param pTS      The timestamp provided by FUSE.  Must not be `UTIME_NOW` or
                    `UTIME_OMIT`.
    @param pulTime  On successful return, populated with the Reliance Edge
                    timestamp.

    @return Returns 0 on success or a negative errno value on error.

    @retval -ERANGE @p pTS is outside the range that Reliance Edge can store.
*/
static int timespec_to_redtime(
    const struct timespec  *pTS,
    uint32_t               *pulTime)
{
    int                     result = 0;

    /*  Reliance Edge timestamps are unsigned 32-bit values, so they can't
        represent times before 1970 or after 2106.
    */
    if((pTS->tv_sec < 0) || ((sizeof(pTS->tv_sec) > 4U) && (pTS->tv_sec > (time_t)UINT32_MAX)))
    {
        result = -ERANGE;
    }
    else
    {
        /*  Reliance Edge timestamps have a one-second resolution.  Truncate the
            provided timestamp.  Do _not_ round to the nearest second, since
            that could result in a timestamp in the future.  Better to round
            down.
        */
        *pulTime = (uint32_t)pTS->tv_sec;
    }

    return result;
}
#endif /* (REDCONF_READ_ONLY == 0) && (REDCONF_INODE_TIMESTAMPS == 1) */


/** @brief Translate a ::REDSTAT structure into a POSIX stat structure.

    @param pRedSB   The ::REDSTAT structure to translate.
    @param pbSB     The POSIX stat structure to populate.  Members of this
                    structure which don't exist in ::REDSTAT will be zeroed.
*/
static void redstat_to_stat(
    const REDSTAT  *pRedSB,
    struct stat    *pSB)
{
    memset(pSB, 0, sizeof(*pSB));
    pSB->st_dev = pRedSB->st_dev;
    pSB->st_ino = pRedSB->st_ino;
    pSB->st_mode = redmode_to_mode(pRedSB->st_mode);
    pSB->st_nlink = pRedSB->st_nlink;
  #if REDCONF_POSIX_OWNER_PERM == 1
    pSB->st_uid = (uid_t)pRedSB->st_uid;
    pSB->st_gid = (gid_t)pRedSB->st_gid;
  #endif
    pSB->st_size = pRedSB->st_size;
  #if REDCONF_INODE_TIMESTAMPS == 1
  #ifdef POSIX_2008_STAT
    pSB->st_atim.tv_sec = pRedSB->st_atime;
    pSB->st_ctim.tv_sec = pRedSB->st_ctime;
    pSB->st_mtim.tv_sec = pRedSB->st_mtime;
  #else
    pSB->st_atime = pRedSB->st_atime;
    pSB->st_ctime = pRedSB->st_ctime;
    pSB->st_mtime = pRedSB->st_mtime;
  #endif
  #endif
  #if REDCONF_INODE_BLOCKS == 1
    pSB->st_blocks = pRedSB->st_blocks;
  #endif
}


/** @brief Return the POSIX mode that should be used for a Reliance Edge mode.

    @param uRedMode The Reliance Edge mode.

    @return The POSIX mode that should be used for @p uRedMode.
*/
static mode_t redmode_to_mode(
    uint16_t    uRedMode)
{
    mode_t      linuxMode;

    /*  One of the type bits should always be set.
    */
  #if REDCONF_API_POSIX_SYMLINK == 1
    assert(RED_S_ISDIR(uRedMode) || RED_S_ISREG(uRedMode) || RED_S_ISLNK(uRedMode));
  #else
    assert(RED_S_ISDIR(uRedMode) || RED_S_ISREG(uRedMode));
  #endif

    /*  No need for translation: Reliance Edge mode bits have the same values as
        the Linux mode bits.
    */
    linuxMode = (mode_t)uRedMode;

  #if defined(__linux__) && (REDCONF_POSIX_OWNER_PERM == 0)
    /*  In this configuration, the Reliance Edge mode bits only store whether
        the file is a regular file or directory; the permission bits are unused.
        So we add hard-coded permissions here.
    */
    assert((uRedMode & RED_S_IALLUGO) == 0U);

    if(S_ISDIR(linuxMode))
    {
        linuxMode |= S_IXUSR | S_IXGRP | S_IXOTH;
    }

    /*  Always allow read access; allow write access if the file system is not
        readonly.
    */
    linuxMode |= S_IRUSR | S_IRGRP | S_IROTH;
  #if REDCONF_READ_ONLY == 0
    linuxMode |= S_IWUSR | S_IWGRP | S_IWOTH;
  #endif
  #endif /* if defined(__linux__) && REDCONF_POSIX_OWNER_PERM == 0 */

    return linuxMode;
}


/** @brief Translate a Reliance Edge errno into a POSIX errno.

    @param rederrno The Reliance Edge errno to translate.

    @return The POSIX errno equivalent of @p rederrno.
*/
static int rederrno_to_errno(
    int32_t rederrno)
{
    switch(rederrno)
    {
        case 0:             return 0;
        case RED_EPERM:     return -EPERM;
        case RED_ENOENT:    return -ENOENT;
        case RED_EIO:       return -EIO;
        case RED_EBADF:     return -EBADF;
        case RED_ENOMEM:    return -ENOMEM;
        case RED_EBUSY:     return -EBUSY;
        case RED_EEXIST:    return -EEXIST;
        case RED_EXDEV:     return -EXDEV;
        case RED_ENOTDIR:   return -ENOTDIR;
        case RED_EISDIR:    return -EISDIR;
        case RED_EINVAL:    return -EINVAL;
        case RED_ENFILE:    return -ENFILE;
        case RED_EMFILE:    return -EMFILE;
        case RED_EFBIG:     return -EFBIG;
        case RED_ENOSPC:    return -ENOSPC;
        case RED_EROFS:     return -EROFS;
        case RED_EMLINK:    return -EMLINK;
        case RED_ERANGE:    return -ERANGE;
        case RED_ENAMETOOLONG: return -ENAMETOOLONG;
        case RED_ENOSYS:    return -ENOSYS;
        case RED_ENOTEMPTY: return -ENOTEMPTY;
        case RED_ELOOP:     return -ELOOP;
        case RED_ENODATA:   return -ENODATA;
        case RED_ENOLINK:   return -ENOLINK;
      #if _WIN32
        case RED_EUSERS:    return -EBUSY;
      #else
        case RED_EUSERS:    return -EUSERS;
      #endif
        default:            return -EINVAL;    /* Not expected, but default to EINVAL */
    }
}


/** @brief Translate POSIX open flags to Reliance Edge open flags.

    POSIX open flags in @p flags which are not supported by Reliance Edge are
    ignored.

    @param flags    The POSIX open flags to translate.

    @return The Reliance Edge open flags equivalent to @p flags.
*/
static uint32_t flags_to_redflags(
    int         flags)
{
    uint32_t    ulRedFlags;

    if((flags & O_WRONLY) != 0)
    {
        ulRedFlags = RED_O_WRONLY;
    }
    else if((flags & O_RDWR) != 0)
    {
        ulRedFlags = RED_O_RDWR;
    }
    else
    {
        ulRedFlags = RED_O_RDONLY;
    }

    if((flags & O_CREAT) != 0)
    {
        ulRedFlags |= RED_O_CREAT;
    }

    if((flags & O_TRUNC) != 0)
    {
        ulRedFlags |= RED_O_TRUNC;
    }

    if((flags & O_EXCL) != 0)
    {
        ulRedFlags |= RED_O_EXCL;
    }

    if((flags & O_APPEND) != 0)
    {
        ulRedFlags |= RED_O_APPEND;
    }

    return ulRedFlags;
}


/** @brief Wrapper for red_open() or red_open2().

    @param pszPath  The path (provided by FUSE) to open.
    @param flags    The POSIX open flags.
    @param mode     The POSIX open mode (used if @p flags includes `O_CREAT` and
                    the file does not already exist).

    @return On success, zero is returned.  On error, -1 is returned and
            #red_errno is set appropriately.
*/
static int32_t red_local_open(
    const char *pszPath,
    int         flags,
    mode_t      mode)
{
    char        szRedPath[PATH_MAX];
    int32_t     result;

    result = red_make_full_path(pszPath, szRedPath, sizeof(szRedPath));
    if(result != 0)
    {
        /*  This function mimics the POSIX-like API: returns 0 or -1 and sets
            red_errno on error.  ENAMETOOLONG and ENOMEM are the only error
            cases for red_make_full_path().
        */
        switch(result)
        {
            case -ENAMETOOLONG: red_errno = RED_ENAMETOOLONG; break;
            case -ENOMEM:       red_errno = RED_ENOMEM; break;
            default:            red_errno = RED_EINVAL; break;
        }

        result = -1;
    }
    else
    {
        /*  Open with RED_O_NOFOLLOW to provoke a RED_ELOOP error if the path
            names a symbolic link.
        */
        uint32_t ulOpenFlags = flags_to_redflags(flags) | RED_O_NOFOLLOW;

      #if REDCONF_POSIX_OWNER_PERM == 1
        result = red_open2(szRedPath, ulOpenFlags, (uint16_t)mode & RED_S_IALLUGO);
      #else
        (void)mode;
        result = red_open(szRedPath, ulOpenFlags);
      #endif

      #if REDCONF_API_POSIX_SYMLINK == 1
        /*  If the path names a symbolic link, this function needs to open a
            file descriptor for the symbolic link itself, not for what it points
            at.  This is required so that ->getattr() reports to FUSE that the
            path is a symbolic link.  Thus, if the RED_O_NOFOLLOW flag caused
            red_open()/red_open2() to fail with RED_ELOOP, then we need to use
            RED_O_SYMLINK to open the symlink itself.

            This might fail with RED_ELOOP again, if the error was caused by a
            symbolic link loop rather than RED_O_NOFOLLOW, but that's fine.
        */
        if((result == -1) && (red_errno == RED_ELOOP))
        {
            ulOpenFlags &= ~RED_O_NOFOLLOW;
            ulOpenFlags |= RED_O_SYMLINK;
            result = red_openat(RED_AT_FDNONE, szRedPath, ulOpenFlags, (uint16_t)mode & RED_S_IALLUGO);
        }
      #endif
    }

    return result;
}


/** @brief Make a full path by adding the Reliance Edge volume name.

    If #REDCONF_PATH_SEPARATOR is not '/', then '/' characters in @p pszPath are
    replaced with #REDCONF_PATH_SEPARATOR.

    @param pszPath      The path provided by FUSE.
    @param pszBuffer    The output buffer for the full path.
    @param nBufferSize  The size of @p pszBuffer in bytes.

    @return Returns 0 on success or a negative errno value on error.

    @retval -ENAMETOOLONG   @p pszBuffer is too small.
    @retval -ENOMEM         Memory allocation failure.
*/
static int red_make_full_path(
    const char *pszPath,
    char       *pszBuffer,
    size_t      nBufferSize)
{
    int         result = 0;
    const char  szPathSep[] = { REDCONF_PATH_SEPARATOR, '\0' };
    const char *pszPathSep = szPathSep;
  #if REDCONF_PATH_SEPARATOR != '/'
    char       *pszPathRedfs = string_copy_replace(pszPath, '/', REDCONF_PATH_SEPARATOR);

    if(pszPathRedfs == NULL)
    {
        return -ENOMEM;
    }

    pszPath = pszPathRedfs;
  #endif

    /*  Don't add a redundant path separator, for aesthetic reasons.
    */
    if(*pszPath == REDCONF_PATH_SEPARATOR)
    {
        pszPathSep = "";
    }

    if(snprintf(pszBuffer, nBufferSize, "%s%s%s", gpszVolume, pszPathSep, pszPath) >= (int32_t)nBufferSize)
    {
        fprintf(stderr, "Error: path too long (%s%s%s)\n", gpszVolume, pszPathSep, pszPath);
        result = -ENAMETOOLONG;
    }

  #if REDCONF_PATH_SEPARATOR != '/'
    free(pszPathRedfs);
  #endif

    return result;
}


#if REDCONF_PATH_SEPARATOR != '/'
/** @brief Copy a string and replace all occurrences of a character.

    @param pszStr   The string to copy.
    @param cFind    The character to be replaced by @p cReplace.
    @param cReplace The replacement character for @p cFind.

    @return Returns an allocated copy of @p pszStr, with all @p cFind characters
            replaced by @p cReplace characters.  If memory allocation fails,
            returns `NULL`.
*/
static char *string_copy_replace(
    const char *pszStr,
    char        cFind,
    char        cReplace)
{
    char       *pszStrNew = strdup(pszStr);

    if(pszStrNew != NULL)
    {
        string_replace(pszStrNew, SIZE_MAX, cFind, cReplace);
    }

    return pszStrNew;
}


/** @brief Replace all occurrences of a character with another in a string.

    @param pszStr   The string in which @p cFind is to be replaced.
    @param nMax     Maximum number of bytes from @p pszStr to process.  For
                    strings which are not guaranteed to be NUL-terminated.
    @param cFind    The character to be replaced by @p cReplace.
    @param cReplace The replacement character for @p cFind.
*/
static void string_replace(
    char   *pszStr,
    size_t  nMax,
    char    cFind,
    char    cReplace)
{
    size_t  nIdx = 0U;

    while((nIdx < nMax) && (pszStr[nIdx] != '\0'))
    {
        if(pszStr[nIdx] == cFind)
        {
            pszStr[nIdx] = cReplace;
        }

        nIdx++;
    }
}
#endif /* REDCONF_PATH_SEPARATOR != '/' */

#else /* REDCONF_API_POSIX */

int main(void)
{
    fprintf(stderr, "Reliance Edge FUSE port does not support the FSE API.\n");
    return 1;
}

#endif /* REDCONF_API_POSIX */
