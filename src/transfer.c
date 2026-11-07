/* transfer.c : file transfer protocol (see net.h for the wire format).
 *
 * Rule that keeps the byte stream in sync: once the receiver has read the
 * header, it always consumes exactly `size` bytes, even if it cannot save
 * them. Anything that would break that rule ends the session instead.
 */
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "net.h"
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

    if(end == start)
        return -1;

    size_t len = (size_t)(end - start);
    int written;

    /* Expand "~/..." since the shell is not there to do it for us. */
    const char *home = getenv("HOME");
    if(len >= 2 && start[0] == '~' && start[1] == '/' && home != NULL)
        written = snprintf(out, out_size, "%s%.*s", home, (int)(len - 1), start + 1);
    else
        written = snprintf(out, out_size, "%.*s", (int)len, start);

    if(written < 0 || (size_t)written >= out_size)
        return -1;
    return 0;
}

TransferResult transfer_offer_and_send(int sock, const char *path)
{
    /* Validate everything locally before the peer is told a file is coming,
     * so a typo never leaves the receiver waiting for bytes that never arrive. */
    FILE *file = fopen(path, "rb");
    if(file == NULL)
    {
        ui_system("Could not open '%s': %s", path, strerror(errno));
        return TRANSFER_FAILED;
    }

    struct stat st;
    if(fstat(fileno(file), &st) != 0 || !S_ISREG(st.st_mode))
    {
        ui_system("'%s' is not a regular file.", path);
        fclose(file);
        return TRANSFER_FAILED;
    }
    if(st.st_size > MAX_FILE_SIZE)
    {
        ui_system("File too large (max %ld bytes).", (long)MAX_FILE_SIZE);
        fclose(file);
        return TRANSFER_FAILED;
    }

    const char *name = path_basename(path);
    size_t name_len = strlen(name);
    if(name_len == 0)
    {
        ui_system("Invalid file name.");
        fclose(file);
        return TRANSFER_FAILED;
    }
    if(name_len > MAX_FILENAME_LEN)
        name_len = MAX_FILENAME_LEN;

    uint32_t size = (uint32_t)st.st_size;

    /* 1. Offer, 2. wait for ACK */
    if(send_all(sock, PROTO_FILE_OFFER, strlen(PROTO_FILE_OFFER)) < 0)
    {
        fclose(file);
        return TRANSFER_CONN_LOST;
    }

    char ack[sizeof(PROTO_ACK)] = {0};
    size_t ack_len = strlen(PROTO_ACK);
    ssize_t got = recv_with_timeout(sock, ack, ack_len, ACK_TIMEOUT_SEC);
    if(got < 0 && errno == ETIMEDOUT)
    {
        ui_system("Peer did not acknowledge the transfer (timeout).");
        fclose(file);
        return TRANSFER_FAILED;
    }
    if(got <= 0)
    {
        fclose(file);
        return TRANSFER_CONN_LOST;
    }
    if((size_t)got != ack_len || memcmp(ack, PROTO_ACK, ack_len) != 0)
    {
        ui_system("Unexpected reply from peer; transfer cancelled.");
        fclose(file);
        return TRANSFER_FAILED;
    }

    /* 3. Header: size, name length, name */
    uint32_t size_net = htonl(size);
    uint8_t len_byte = (uint8_t)name_len;
    if(send_all(sock, &size_net, sizeof(size_net)) < 0 ||
       send_all(sock, &len_byte, 1) < 0 ||
       send_all(sock, name, name_len) < 0)
    {
        fclose(file);
        return TRANSFER_CONN_LOST;
    }

    /* 4. Data. The header promised `size` bytes; if we cannot deliver them
     * the stream is out of sync, so the connection has to go. */
    char buffer[RECV_BUFFER];
    uint32_t sent = 0;
    while(sent < size)
    {
        size_t want = size - sent > sizeof(buffer) ? sizeof(buffer) : (size_t)(size - sent);
        size_t got_bytes = fread(buffer, 1, want, file);
        if(got_bytes == 0)
        {
            ui_system("Error reading '%s'; closing connection.", path);
            fclose(file);
            return TRANSFER_CONN_LOST;
        }
        if(send_all(sock, buffer, got_bytes) < 0)
        {
            fclose(file);
            return TRANSFER_CONN_LOST;
        }
        sent += (uint32_t)got_bytes;
    }
    fclose(file);

    ui_system("File sent: %.*s (%u bytes)", (int)name_len, name, (unsigned)sent);
    return TRANSFER_OK;
}

/* Reads and discards `remaining` bytes so the stream stays in sync. */
static TransferResult drain(int sock, uint32_t remaining)
{
    char buffer[RECV_BUFFER];
    while(remaining > 0)
    {
        size_t chunk = remaining > sizeof(buffer) ? sizeof(buffer) : (size_t)remaining;
        ssize_t got = recv_all(sock, buffer, chunk);
        if(got < 0 || (size_t)got != chunk)
            return TRANSFER_CONN_LOST;
        remaining -= (uint32_t)got;
    }
    return TRANSFER_FAILED;
}

/* Creates DOWNLOAD_DIR/name, or name_1.ext, name_2.ext ... if it exists.
 * O_EXCL + O_NOFOLLOW: never overwrite and never follow a planted symlink. */
static int open_unique(const char *name, char *path, size_t path_size)
{
    const char *dot = strrchr(name, '.');
    bool has_ext = (dot != NULL && dot != name);
    size_t stem_len = has_ext ? (size_t)(dot - name) : strlen(name);
    const char *ext = has_ext ? dot : "";

    for(int i = 0; i < 1000; i++)
    {
        int n;
        if(i == 0)
            n = snprintf(path, path_size, "%s/%s", DOWNLOAD_DIR, name);
        else
            n = snprintf(path, path_size, "%s/%.*s_%d%s", DOWNLOAD_DIR, (int)stem_len, name, i, ext);
        if(n < 0 || (size_t)n >= path_size)
        {
            errno = ENAMETOOLONG;
            return -1;
        }

        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
        if(fd >= 0)
            return fd;
        if(errno != EEXIST)
            return -1;
    }
    errno = EEXIST;
    return -1;
}

TransferResult transfer_accept_and_receive(int sock)
{
    if(send_all(sock, PROTO_ACK, strlen(PROTO_ACK)) < 0)
        return TRANSFER_CONN_LOST;

    uint32_t size_net;
    if(recv_all(sock, &size_net, sizeof(size_net)) != (ssize_t)sizeof(size_net))
        return TRANSFER_CONN_LOST;
    uint32_t size = ntohl(size_net);

    uint8_t name_len;
    if(recv_all(sock, &name_len, 1) != 1)
        return TRANSFER_CONN_LOST;

    char name[MAX_FILENAME_LEN + 1];
    if(name_len > 0 && recv_all(sock, name, name_len) != (ssize_t)name_len)
        return TRANSFER_CONN_LOST;
    name[name_len] = '\0';

    /* An honest peer never announces more than the limit; draining an
     * arbitrary 4 GB is not worth it, so treat it as a broken session. */
    if((long)size > MAX_FILE_SIZE)
    {
        ui_system("Peer announced a file over %ld bytes; disconnecting.", (long)MAX_FILE_SIZE);
        return TRANSFER_CONN_LOST;
    }

    char safe_name[MAX_FILENAME_LEN + 1];
    if(sanitize_filename(name, safe_name, sizeof(safe_name)) != 0)
    {
        ui_system("Rejected file with unsafe name.");
        return drain(sock, size);
    }

    if(mkdir(DOWNLOAD_DIR, 0700) != 0 && errno != EEXIST)
    {
        ui_system("Could not create '%s/': %s", DOWNLOAD_DIR, strerror(errno));
        return drain(sock, size);
    }

    char path[PATH_BUF];
    int fd = open_unique(safe_name, path, sizeof(path));
    if(fd < 0)
    {
        ui_system("Could not create file for '%s': %s", safe_name, strerror(errno));
        return drain(sock, size);
    }

    FILE *file = fdopen(fd, "wb");
    if(file == NULL)
    {
        close(fd);
        unlink(path);
        ui_system("Could not open '%s' for writing.", path);
        return drain(sock, size);
    }

    char buffer[RECV_BUFFER];
    uint32_t received = 0;
    bool write_failed = false;
    while(received < size)
    {
        size_t chunk = size - received > sizeof(buffer) ? sizeof(buffer) : (size_t)(size - received);
        ssize_t got = recv_all(sock, buffer, chunk);
        if(got <= 0)
        {
            fclose(file);
            unlink(path);
            ui_system("Connection lost during transfer of '%s'.", safe_name);
            return TRANSFER_CONN_LOST;
        }
        /* Keep reading after a write error so the stream stays in sync. */
        if(!write_failed && fwrite(buffer, 1, (size_t)got, file) != (size_t)got)
            write_failed = true;
        received += (uint32_t)got;
    }

    if(fclose(file) != 0)
        write_failed = true;

    if(write_failed)
    {
        unlink(path);
        ui_system("Error writing '%s'; file discarded.", path);
        return TRANSFER_FAILED;
    }

    ui_system("File received: %s (%u bytes)", path, (unsigned)received);
    return TRANSFER_OK;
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
