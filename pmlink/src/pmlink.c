/* pmlink - RAM-only process-manager (procnto) symlinks, i.e. what QNX
 * `ln -sP` does, for units whose ln lacks -P.
 *   pmlink add <existing-target> <link-path>   overlay link-path -> target
 *   pmlink del <link-path>                      remove the overlay
 * Links live in procnto's namespace only: nothing touches flash, and every
 * link disappears at the next boot. Longest-prefix resolution means a link
 * at /etc/mm/iap2.cfg shadows the file underneath without modifying it. */
int printf(const char *, ...);
int fflush(void *);
int strcmp(const char *, const char *);
int pathmgr_symlink(const char *path, const char *symlink);
int pathmgr_unlink(const char *path);
int *__get_errno_ptr(void);

int main(int argc, char **argv)
{
    int r;
    if (argc == 4 && !strcmp(argv[1], "add")) {
        r = pathmgr_symlink(argv[2], argv[3]);
        printf("pmlink add %s -> %s : %d (errno %d)\n", argv[3], argv[2], r,
               r ? *__get_errno_ptr() : 0);
    } else if (argc == 3 && !strcmp(argv[1], "del")) {
        r = pathmgr_unlink(argv[2]);
        printf("pmlink del %s : %d (errno %d)\n", argv[2], r,
               r ? *__get_errno_ptr() : 0);
    } else {
        printf("usage: pmlink add <target> <link> | pmlink del <link>\n");
        r = 2;
    }
    fflush(0);
    return r ? 1 : 0;
}
