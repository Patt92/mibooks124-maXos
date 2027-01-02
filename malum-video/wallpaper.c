/* malum-wallpaper: brings the desktop picture back after its player ended.
 *
 * macOS' moving desktop pictures run in WallpaperAerialsExtension. VideoToolbox' decoder of a virtual Mac ends that process when the player lets go of a
 * decoding session while a frame is still on its way: the frame's callback then frees the session under the lock freeing it takes
 * (ParavirtualizedVideoDecoder_Invalidate). WallpaperAgent does not start the extension again, and the desktop stays black. Started anew, it does.
 *
 * Runs for the user who is logged in and sleeps until a report is written to ~/Library/Logs/DiagnosticReports. */
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { PAUSE_S = 60 }; /* between two restarts, should the player end every time */
static const char kReport[] = "WallpaperAerialsExtension-";

/* When the newest report about the extension was written, 0: there is none. */
static time_t newest(const char *path) {
    DIR *d = opendir(path);
    if (!d) return 0;
    time_t last = 0;
    for (struct dirent *e; (e = readdir(d));) {
        struct stat st;
        if (!strncmp(e->d_name, kReport, sizeof(kReport) - 1) && !fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) && st.st_mtime > last)
            last = st.st_mtime;
    }
    closedir(d);
    return last;
}

int main(void) {
    const char *home = getenv("HOME");
    char path[PATH_MAX];
    if (!home || snprintf(path, sizeof(path), "%s/Library/Logs/DiagnosticReports", home) >= (int)sizeof(path)) return 1;
    (void)mkdir(path, 0700); /* not there before the first report */
    const int folder = open(path, O_EVTONLY | O_DIRECTORY | O_CLOEXEC), queue = kqueue();
    struct kevent change;
    EV_SET(&change, folder, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE | NOTE_DELETE | NOTE_RENAME, 0, NULL);
    if (folder < 0 || queue < 0 || kevent(queue, &change, 1, NULL, 0, NULL)) {
        perror(path);
        return 1;
    }
    for (time_t known = newest(path);;) {
        struct kevent event;
        if (kevent(queue, NULL, 0, &event, 1, NULL) < 1) continue;
        if (event.fflags & (NOTE_DELETE | NOTE_RENAME)) return 0; /* launchd starts this again, with the new folder */
        const time_t now = newest(path);
        if (now <= known) continue;
        known = now;
        fprintf(stderr, "the desktop picture's player ended; WallpaperAgent starts anew\n");
        if (system("/usr/bin/killall WallpaperAgent")) fprintf(stderr, "WallpaperAgent does not run\n");
        sleep(PAUSE_S);
    }
}
