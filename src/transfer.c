/* transfer.c : file transfer state machines (see transfer.h). */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "transfer.h"
#include "ui.h"

/* Portable basename that neither modifies its input nor depends on the
 * GNU vs POSIX flavour of <libgen.h>. */
static const char *path_basename(const char *path)
{
    const char *base = path;
    for(const char *p = path; *p != '\0'; p++)
    {
        if(*p == '/')
            base = p + 1;
    }
    return base;
}

int transfer_parse_path(const char *args, char *out, size_t out_size)
{
    const char *start = args;
    while(*start == ' ' || *start == '\t')
        start++;

    const char *end = start + strlen(start);
    while(end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\n' || end[-1] == '\r'))
        end--;

    /* Undo shell quoting: dragging a file into the terminal pastes
     * /tmp/My\ File.txt or '/tmp/My File.txt', and no shell is here to parse it. */
    char plain[PATH_BUF];
    size_t len = 0;
    bool quoted = false;
    if(end - start >= 2 && (*start == '\'' || *start == '"') && end[-1] == *start)
    {
        quoted = true;
        start++;
        end--;
    }
    for(const char *p = start; p < end; p++)
    {
        if(!quoted && *p == '\\' && p + 1 < end)
            p++;
        if(len + 1 >= sizeof(plain))
            return -1;
        plain[len++] = *p;
    }
    plain[len] = '\0';
    if(len == 0)
        return -1;

    /* Expand "~/..." since the shell is not there to do it for us. */
    int written;
    const char *home = getenv("HOME");
    if(plain[0] == '~' && plain[1] == '/' && home != NULL)
        written = snprintf(out, out_size, "%s%s", home, plain + 1);
    else
        written = snprintf(out, out_size, "%s", plain);

    return (written < 0 || (size_t)written >= out_size) ? -1 : 0;
}

void transfer_init(Transfer *t)
{
    memset(t, 0, sizeof(*t));
    t->out.fd = -1;
    t->in.fd = -1;
    t->in.dir_fd = -1;
}

static void send_id(Conn *c, RecordType type, uint32_t id)
{
    uint8_t be[4];
    put_u32(be, id);
    conn_send(c, type, be, sizeof(be), NULL, 0);
}

/* ---- sending -------------------------------------------------------------- */

static void out_finish(Transfer *t)
{
    if(t->out.fd >= 0)
        close(t->out.fd);
    t->out.fd = -1;
    t->out.state = OUT_IDLE;
}

void transfer_send(Transfer *t, Conn *c, const char *args)
{
    char path[PATH_BUF];
    if(transfer_parse_path(args, path, sizeof(path)) != 0)
    {
        ui_system("Usage: ::send /path/to/file");
        return;
    }
    if(t->out.state != OUT_IDLE)
    {
        ui_system("Still busy with %s. Wait, or type ::cancel.", t->out.name);
        return;
    }

    /* O_NONBLOCK: opening a named pipe would otherwise block until someone
     * writes to it. It has no effect on the regular files we accept below. */
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if(fd < 0)
    {
        ui_system("Could not open '%s': %s", path, strerror(errno));
        return;
    }

    struct stat st;
    const char *name = path_basename(path);
    size_t name_len = strlen(name);
    if(fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || name_len == 0)
    {
        ui_system("'%s' is not a regular file.", path);
        close(fd);
        return;
    }
    if(st.st_size > MAX_FILE_SIZE)
    {
        ui_system("File too large (max %ld bytes).", MAX_FILE_SIZE);
        close(fd);
        return;
    }
    if(name_len > 255)
        name_len = 255;

    t->out.state = OUT_OFFERED;
    t->out.id++;
    t->out.size = (uint32_t)st.st_size;
    t->out.sent = 0;
    t->out.fd = fd;
    sanitize_for_display(name, t->out.name, sizeof(t->out.name));

    uint8_t head[8];
    put_u32(head, t->out.id);
    put_u32(head + 4, t->out.size);
    conn_send(c, REC_FILE_OFFER, head, sizeof(head), name, name_len);
    ui_system("Offered %s (%u bytes). Waiting for the other side to accept.",
              t->out.name, (unsigned)t->out.size);
}

void transfer_pump(Transfer *t, Conn *c)
{
    /* One piece at a time: chat lines never queue behind much file data. */
    if(t->out.state != OUT_SENDING || conn_has_output(c))
        return;

    if(t->out.sent == t->out.size)
    {
        t->out.state = OUT_SENT;        /* now wait for DONE */
        return;
    }

    uint8_t id[4];
    uint8_t chunk[FILE_CHUNK];
    size_t left = t->out.size - t->out.sent;
    ssize_t n = read(t->out.fd, chunk, left < sizeof(chunk) ? left : sizeof(chunk));
    if(n < 0 && errno == EINTR)
        return;
    if(n <= 0)
    {
        ui_system("Could not read all of %s; transfer cancelled.", t->out.name);
        send_id(c, REC_FILE_CANCEL, t->out.id);
        out_finish(t);
        return;
    }
    put_u32(id, t->out.id);
    conn_send(c, REC_FILE_DATA, id, sizeof(id), chunk, (size_t)n);
    t->out.sent += (uint32_t)n;
}

/* ACCEPT, REJECT or DONE from the peer. */
static bool on_reply(Transfer *t, uint8_t type, uint32_t id)
{
    if(id != t->out.id || id == 0)
        return false;
    if(t->out.state == OUT_IDLE)
        return true;                    /* crossed our CANCEL */

    if(type == REC_FILE_REJECT)
    {
        ui_system(t->out.state == OUT_OFFERED ? "The other side declined %s."
                                              : "The other side stopped the transfer of %s.",
                  t->out.name);
        out_finish(t);
        return true;
    }
    if(type == REC_FILE_ACCEPT && t->out.state == OUT_OFFERED)
    {
        t->out.state = OUT_SENDING;
        return true;
    }
    /* DONE can arrive while we are still in OUT_SENDING if the last piece
     * was just flushed, so go by the byte count. */
    if(type == REC_FILE_DONE && t->out.state != OUT_OFFERED && t->out.sent == t->out.size)
    {
        ui_system("File sent: %s (%u bytes)", t->out.name, (unsigned)t->out.size);
        out_finish(t);
        return true;
    }
    return false;
}

/* ---- receiving ------------------------------------------------------------ */

static void in_finish(Transfer *t, bool keep_file)
{
    if(t->in.fd >= 0)
    {
        close(t->in.fd);
        if(!keep_file)
            (void)unlinkat(t->in.dir_fd, t->in.saved_as, 0);
    }
    if(t->in.dir_fd >= 0)
        close(t->in.dir_fd);
    t->in.fd = -1;
    t->in.dir_fd = -1;
    t->in.state = IN_IDLE;
}

/* Opens DOWNLOAD_DIR itself, not whatever a symlink of that name points to. */
static int open_download_dir(void)
{
    if(mkdir(DOWNLOAD_DIR, 0700) != 0 && errno != EEXIST)
        return -1;
    return open(DOWNLOAD_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

/* Creates name, or name_1.ext, name_2.ext ... if it exists, in dir_fd.
 * O_EXCL + O_NOFOLLOW: never overwrite and never follow a planted symlink. */
static int open_unique(int dir_fd, const char *name, char *saved_as, size_t size)
{
    const char *dot = strrchr(name, '.');
    bool has_ext = (dot != NULL && dot != name);
    size_t stem_len = has_ext ? (size_t)(dot - name) : strlen(name);
    const char *ext = has_ext ? dot : "";

    for(int i = 0; i < 1000; i++)
    {
        int n;
        if(i == 0)
            n = snprintf(saved_as, size, "%s", name);
        else
            n = snprintf(saved_as, size, "%.*s_%d%s", (int)stem_len, name, i, ext);
        if(n < 0 || (size_t)n >= size)
        {
            errno = ENAMETOOLONG;
            return -1;
        }

        int fd = openat(dir_fd, saved_as, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if(fd >= 0 || errno != EEXIST)
            return fd;
    }
    errno = EEXIST;
    return -1;
}

static void in_complete(Transfer *t, Conn *c)
{
    /* close() can report a delayed write error (full disk, network drive). */
    int rc = close(t->in.fd);
    t->in.fd = -1;
    if(rc != 0)
    {
        ui_system("Error writing %s; file discarded.", t->in.saved_as);
        (void)unlinkat(t->in.dir_fd, t->in.saved_as, 0);
        send_id(c, REC_FILE_REJECT, t->in.id);
    }
    else
    {
        ui_system("File received: %s/%s (%u bytes)", DOWNLOAD_DIR, t->in.saved_as, (unsigned)t->in.size);
        send_id(c, REC_FILE_DONE, t->in.id);
    }
    in_finish(t, true);
}

void transfer_accept(Transfer *t, Conn *c)
{
    if(t->in.state != IN_ASKING)
    {
        ui_system("There is no file offer to accept.");
        return;
    }

    t->in.dir_fd = open_download_dir();
    if(t->in.dir_fd >= 0)
        t->in.fd = open_unique(t->in.dir_fd, t->in.name, t->in.saved_as, sizeof(t->in.saved_as));
    if(t->in.fd < 0)
    {
        ui_system("Could not create a file in %s/: %s", DOWNLOAD_DIR, strerror(errno));
        send_id(c, REC_FILE_REJECT, t->in.id);
        in_finish(t, false);
        return;
    }

    t->in.state = IN_RECEIVING;
    send_id(c, REC_FILE_ACCEPT, t->in.id);
    if(t->in.size == 0)
        in_complete(t, c);
}

void transfer_reject(Transfer *t, Conn *c)
{
    if(t->in.state != IN_ASKING)
    {
        ui_system("There is no file offer to reject.");
        return;
    }
    send_id(c, REC_FILE_REJECT, t->in.id);
    ui_system("Declined %s.", t->in.name);
    in_finish(t, false);
}

static bool on_offer(Transfer *t, Conn *c, uint32_t id, const uint8_t *payload, size_t len)
{
    /* One offer at a time, with increasing ids. */
    if(t->in.state != IN_IDLE || id <= t->in.id || len < 4 + 1 || len > 4 + 255)
        return false;

    char raw_name[256];
    size_t name_len = len - 4;
    memcpy(raw_name, payload + 4, name_len);
    raw_name[name_len] = '\0';

    t->in.id = id;
    t->in.size = get_u32(payload);
    t->in.received = 0;
    if(t->in.size > (uint32_t)MAX_FILE_SIZE ||
       sanitize_filename(raw_name, t->in.name, sizeof(t->in.name)) != 0)
    {
        ui_system("Refused a file offer: too large, or the name is not usable.");
        send_id(c, REC_FILE_REJECT, id);
        return true;
    }

    t->in.state = IN_ASKING;
    ui_system("File offer: %s", t->in.name);
    ui_system("%u bytes. Type ::accept to save it in %s/, or ::reject.", (unsigned)t->in.size, DOWNLOAD_DIR);
    return true;
}

static bool on_data(Transfer *t, Conn *c, uint32_t id, const uint8_t *data, size_t len)
{
    if(id != t->in.id || id == 0)
        return false;
    if(t->in.state == IN_IDLE)
        return true;                    /* crossed our REJECT */
    if(t->in.state != IN_RECEIVING || len == 0 || len > t->in.size - t->in.received)
        return false;

    for(size_t done = 0; done < len;)
    {
        ssize_t n = write(t->in.fd, data + done, len - done);
        if(n < 0 && errno == EINTR)
            continue;
        if(n <= 0)
        {
            ui_system("Error writing %s: %s. File discarded.", t->in.saved_as, strerror(errno));
            send_id(c, REC_FILE_REJECT, id);
            in_finish(t, false);
            return true;
        }
        done += (size_t)n;
    }
    t->in.received += (uint32_t)len;
    if(t->in.received == t->in.size)
        in_complete(t, c);
    return true;
}

static bool on_cancel(Transfer *t, uint32_t id)
{
    if(id != t->in.id || id == 0)
        return false;
    if(t->in.state != IN_IDLE)
    {
        ui_system("The other side cancelled %s.", t->in.name);
        in_finish(t, false);
    }
    return true;
}

/* ---- both directions ------------------------------------------------------ */

bool transfer_on_record(Transfer *t, Conn *c, uint8_t type, const uint8_t *payload, size_t len)
{
    if(len < 4)
        return false;
    uint32_t id = get_u32(payload);
    payload += 4;
    len -= 4;

    switch(type)
    {
        case REC_FILE_OFFER:  return on_offer(t, c, id, payload, len);
        case REC_FILE_DATA:   return on_data(t, c, id, payload, len);
        case REC_FILE_CANCEL: return len == 0 && on_cancel(t, id);
        case REC_FILE_ACCEPT:
        case REC_FILE_REJECT:
        case REC_FILE_DONE:   return len == 0 && on_reply(t, type, id);
        default:              return false;
    }
}

void transfer_cancel(Transfer *t, Conn *c)
{
    if(t->out.state == OUT_IDLE && t->in.state != IN_RECEIVING)
    {
        ui_system("No transfer to cancel.");
        return;
    }
    if(t->out.state != OUT_IDLE)
    {
        send_id(c, REC_FILE_CANCEL, t->out.id);
        ui_system("Cancelled sending %s.", t->out.name);
        out_finish(t);
    }
    if(t->in.state == IN_RECEIVING)
    {
        send_id(c, REC_FILE_REJECT, t->in.id);
        ui_system("Cancelled receiving %s; file discarded.", t->in.name);
        in_finish(t, false);
    }
}

void transfer_shutdown(Transfer *t)
{
    if(t->in.state == IN_RECEIVING)
        ui_system("%s was incomplete and has been discarded.", t->in.name);
    out_finish(t);
    in_finish(t, false);
}

int sanitize_filename(const char *in, char *out, size_t out_size)
{
    if(in == NULL || out == NULL || out_size == 0 || in[0] == '\0')
        return -1;

    /* Strip any directory part, for both separator styles. */
    const char *base = in;
    for(const char *p = in; *p != '\0'; p++)
    {
        if(*p == '/' || *p == '\\')
            base = p + 1;
    }

    if(base[0] == '\0' || strcmp(base, ".") == 0 || strcmp(base, "..") == 0)
        return -1;

    size_t j = 0;
    for(size_t i = 0; base[i] != '\0' && j + 1 < out_size; i++)
    {
        unsigned char c = (unsigned char)base[i];
        out[j++] = (isalnum(c) || c == '.' || c == '_' || c == '-') ? (char)c : '_';
    }
    out[j] = '\0';

    if(j == 0 || strcmp(out, ".") == 0 || strcmp(out, "..") == 0)
        return -1;

    /* No hidden files (".bashrc", ".profile") from a remote peer. */
    if(out[0] == '.')
        out[0] = '_';

    return 0;
}
