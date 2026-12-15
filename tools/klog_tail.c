// klog_tail.c - a payload of its own: copy the console's kernel log to /data/fruitcord-klog.log for 20 seconds, then
// exit. Sent just before a probe, it shows what the system said when the probe ran.
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
int main(void) {
    int in = open("/dev/klog", O_RDONLY | O_NONBLOCK), out = open("/data/fruitcord-klog.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (in < 0 || out < 0) { if (out >= 0) { write(out, "no /dev/klog\n", 13); close(out); } return 1; }
    char buf[4096]; time_t end = time(NULL) + 20;
    while (time(NULL) < end) {
        struct pollfd p = { in, POLLIN, 0 };
        if (poll(&p, 1, 250) > 0) { ssize_t n = read(in, buf, sizeof buf); if (n > 0) write(out, buf, (size_t)n); }
    }
    write(out, "\n---- end of 20 s\n", 18); close(out); close(in);
    return 0;
}
