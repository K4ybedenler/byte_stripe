#define _GNU_SOURCE
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SOCKET_PATH "/tmp/bytestripe.sock"
#define NBD_DEV "/dev/nbd0"

pid_t nbdkit_pid = -1;

// signal handler to cleanup child
void cleanup(int sig) {
  if (nbdkit_pid > 0)
    kill(nbdkit_pid, SIGTERM);
  unlink(SOCKET_PATH);
  exit(1);
}

// convert passed sizes for convenience
uint64_t parse_size(const char *s) {
  char *end;
  uint64_t val = strtoull(s, &end, 10);
  if (*end == 'K' || *end == 'k')
    val *= 1024ULL;
  else if (*end == 'M' || *end == 'm')
    val *= 1024ULL * 1024ULL;
  else if (*end == 'G' || *end == 'g')
    val *= 1024ULL * 1024ULL * 1024ULL;
  else if (*end != '\0')
    return 0;
  return val;
}

// create two files for the future storage; half of the passed size each
int create_files(const char *a, const char *b, uint64_t size) {
  int fd = open(a, O_CREAT | O_RDWR, 0644);
  if (fd < 0)
    return -1;
  if (ftruncate(fd, size / 2) != 0) {
    close(fd);
    return -1;
  }
  close(fd);

  fd = open(b, O_CREAT | O_RDWR, 0644);
  if (fd < 0)
    return -1;
  if (ftruncate(fd, size / 2) != 0) {
    close(fd);
    return -1;
  }
  close(fd);

  return 0;
}

// fork and exec; just helper for internal programs safe start
int run_cmd(char **args) {
  pid_t pid = fork();
  if (pid < 0)
    return -1;
  if (pid == 0)
    execvp(args[0], args), _exit(127);

  int status;
  if (waitpid(pid, &status, 0) < 0)
    return -1;
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// fork and exec asynchronously
pid_t run_cmd_async(char **args) {
  pid_t pid = fork();
  if (pid < 0)
    return -1;
  if (pid == 0)
    execvp(args[0], args), _exit(127);
  return pid;
}

// wait for NBD
int wait_for_socket(const char *path, int timeout_sec) {
  struct timespec start, now;
  clock_gettime(CLOCK_MONOTONIC, &start);

  while (1) {
    if (access(path, F_OK) == 0)
      break;

    clock_gettime(CLOCK_MONOTONIC, &now);
    if ((now.tv_sec - start.tv_sec) >= timeout_sec)
      return -1;
    usleep(100000);
  }

  int sock = socket(AF_UNIX, SOCK_STREAM, 0);
  if (sock < 0)
    return -1;

  struct sockaddr_un addr = {0};
  addr.sun_family = AF_UNIX;
  strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);

  if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    close(sock);
    return -1;
  }

  close(sock);
  return 0;
}

int64_t get_nbd_size() {
  FILE *fp = popen("blockdev --getsize64 /dev/nbd0", "r");
  if (!fp)
    return 0;
  int64_t size = 0;
  fscanf(fp, "%" SCNd64, &size);
  pclose(fp);
  return size;
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "Usage: %s <size>\n", argv[0]);
    return 1;
  }

  uint64_t size = parse_size(argv[1]);
  if (size == 0) {
    fprintf(stderr, "Invalid size\n");
    return 1;
  }

  signal(SIGINT, cleanup);
  signal(SIGTERM, cleanup);

  run_cmd((char *[]){"pkill", "nbdkit", NULL});
  unlink(SOCKET_PATH);
  run_cmd((char *[]){"nbd-client", "-d", NBD_DEV, NULL});

  if (create_files("file_a.txt", "file_b.txt", size) != 0) {
    perror("create_files");
    return 1;
  }

  char path[4096];
  ssize_t len = readlink("/proc/self/exe", path, sizeof(path) - 1);
  if (len != -1) {
    path[len] = '\0';
    char *last_slash = strrchr(path, '/');
    if (last_slash)
      *last_slash = '\0';
    strcat(path, "/libbytestripe_lib.so");
  }

  nbdkit_pid = run_cmd_async((char *[]){"nbdkit", "-U", SOCKET_PATH, path,
                                        "file_a=file_a.txt",
                                        "file_b=file_b.txt", "-v", NULL});
  if (nbdkit_pid < 0) {
    perror("fork nbdkit");
    return 1;
  }

  if (wait_for_socket(SOCKET_PATH, 10) != 0) {
    fprintf(stderr, "NBD socket not ready\n");
    kill(nbdkit_pid, SIGTERM);
    return 1;
  }

  run_cmd((char *[]){"modprobe", "nbd", "max_part=8", NULL});

  struct stat st;
  if (stat(NBD_DEV, &st) < 0 || !S_ISBLK(st.st_mode)) {
    fprintf(stderr, "%s is missing or not a block device\n", NBD_DEV);
    return 1;
  }

  run_cmd((char *[]){"nbd-client", "-d", NBD_DEV, NULL});
  run_cmd((char *[]){"nbd-client", "-u", SOCKET_PATH, NBD_DEV, NULL});

  struct timespec start, now;
  clock_gettime(CLOCK_MONOTONIC, &start);
  while (1) {
    int64_t bsize = get_nbd_size();
    if (bsize > 0)
      break;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if ((now.tv_sec - start.tv_sec) > 5) {
      fprintf(stderr, "NBD device not ready\n");
      exit(1);
    }
    usleep(100000);
  }

  run_cmd((char *[]){"mkfs.ext4", "-F", NBD_DEV, NULL});
  run_cmd((char *[]){"mkdir", "-p", "/mnt/nbd0", NULL});
  run_cmd((char *[]){"mount", NBD_DEV, "/mnt/nbd0", NULL});

  printf("Virtual disk ready at %s (size %" PRIu64 " bytes)\n", NBD_DEV, size);

  waitpid(nbdkit_pid, NULL, 0);
  return 0;
}
