/*
 * ipf760freelayout: CUPS pre-filter (application/pdf -> application/pdf) for Free Layout.
 *
 * With the job option CNFreeLayout=True the job's PDF is handed to the
 * iPF760 Free Layout app instead of being printed, the way Canon's
 * garopdftopdl did (docs/re/spec-freelayout.md section 1):
 *   1. the PDF and a small JSON description go into the spool folder,
 *   2. the Free Layout agent (a LaunchAgent in the user's session) sees them
 *      and opens the app, which later cancels this job,
 *   3. this filter passes on a one-page blank PDF, and rastertoipf760 sends
 *      nothing to the printer for a Free Layout job.
 * Without the option the PDF is passed through unchanged.
 *
 * Usage (CUPS): ipf760freelayout job user title copies options [file]
 */
#include <cups/cups.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SPOOL_DIR "/Library/Caches/iPF760Native/FreeLayout"

static int copy_fd(int in, int out)
{
    char buf[65536];
    ssize_t n;
    while ((n = read(in, buf, sizeof buf)) > 0)
        for (ssize_t off = 0; off < n;) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w < 0) {
                if (errno == EINTR)
                    continue;
                return -1;
            }
            off += w;
        }
    return n < 0 ? -1 : 0;
}

/* JSON string with the characters JSON requires escaped. */
static void json_str(FILE *f, const char *s)
{
    fputc('"', f);
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\')
            fprintf(f, "\\%c", c);
        else if (c < 0x20)
            fprintf(f, "\\u%04x", c);
        else
            fputc(c, f);
    }
    fputc('"', f);
}

/* Minimal one-page blank PDF so the rest of the CUPS chain has something valid. */
static void write_blank_pdf(FILE *out)
{
    static const char *objs[] = {
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] >>",
    };
    long offs[3];
    long pos = fprintf(out, "%%PDF-1.4\n");
    for (int i = 0; i < 3; i++) {
        offs[i] = pos;
        pos += fprintf(out, "%d 0 obj\n%s\nendobj\n", i + 1, objs[i]);
    }
    fprintf(out, "xref\n0 4\n0000000000 65535 f \n");
    for (int i = 0; i < 3; i++)
        fprintf(out, "%010ld 00000 n \n", offs[i]);
    fprintf(out, "trailer\n<< /Size 4 /Root 1 0 R >>\nstartxref\n%ld\n%%%%EOF\n", pos);
    fflush(out);
}

static int hand_off(int in, const char *job, const char *user, const char *title, const char *options)
{
    const char *dir = getenv("IPF760_SPOOL") ? getenv("IPF760_SPOOL") : SPOOL_DIR; /* override for tests */
    char pdf[512], tmp[512], meta[512];
    snprintf(pdf, sizeof pdf, "%s/job-%s.pdf", dir, job);
    snprintf(tmp, sizeof tmp, "%s/.job-%s.json.tmp", dir, job);
    snprintf(meta, sizeof meta, "%s/job-%s.json", dir, job);

    int fd = open(pdf, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
    if (fd < 0) {
        fprintf(stderr, "ERROR: Free Layout: cannot write %s: %s\n", pdf, strerror(errno));
        return -1;
    }
    int rc = copy_fd(in, fd);
    fchmod(fd, 0644);
    close(fd);
    if (rc < 0)
        return -1;

    /* Write the description last and rename it into place, so the agent never sees a partial job. */
    FILE *f = fopen(tmp, "w");
    if (!f)
        return -1;
    fprintf(f, "{\"job\": %s, \"user\": ", job);
    json_str(f, user);
    fputs(", \"title\": ", f);
    json_str(f, title);
    fputs(", \"printer\": ", f);
    json_str(f, getenv("PRINTER"));
    fputs(", \"options\": ", f);
    json_str(f, options);
    fputs("}\n", f);
    fchmod(fileno(f), 0644);
    fclose(f);
    return rename(tmp, meta);
}

int main(int argc, char *argv[])
{
    if (argc < 6 || argc > 7) {
        fputs("Usage: ipf760freelayout job user title copies options [file]\n", stderr);
        return 1;
    }
    int in = 0;
    if (argc == 7 && (in = open(argv[6], O_RDONLY)) < 0) {
        perror("ERROR: unable to open input");
        return 1;
    }

    cups_option_t *opts = NULL;
    int nopts = cupsParseOptions(argv[5], 0, &opts);
    const char *fl = cupsGetOption("CNFreeLayout", nopts, opts);
    int free_layout = fl && (!strcasecmp(fl, "True") || !strcasecmp(fl, "yes") || !strcasecmp(fl, "on"));

    /* The job id becomes part of a file name: allow digits only. */
    if (free_layout && (!argv[1][0] || strspn(argv[1], "0123456789") != strlen(argv[1]))) {
        fputs("ERROR: Free Layout: unexpected job id\n", stderr);
        free_layout = 0;
    }

    int status = 0;
    if (!free_layout) {
        status = copy_fd(in, 1) < 0;
    } else if (hand_off(in, argv[1], argv[2], argv[3], argv[5]) == 0) {
        fputs("INFO: Sent to iPF760 Free Layout\n", stderr);
        write_blank_pdf(stdout);
    } else {
        fputs("ERROR: Free Layout hand-off failed; is the iPF760 Free Layout app installed?\n", stderr);
        status = 1;
    }

    cupsFreeOptions(nopts, opts);
    if (in)
        close(in);
    return status;
}
