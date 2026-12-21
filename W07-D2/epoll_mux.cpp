// W07-D2 · epoll 多路复用：一个 epoll_wait 同时监听 eventfd + pipe 两个唤醒源
// 编译（Ubuntu 22.04）：g++ -std=c++17 -Wall -Wextra epoll_mux.cpp -o epoll_mux
// 运行：./epoll_mux
// 判据：两个子进程先后唤醒（eventfd 先、pipe 后），父进程用一次 epoll_wait
//       循环分别捕获两路 EPOLLIN 并打印来源——证明单线程能同时等多路。
// 注意：这里用默认的水平触发（LT），不设 EPOLLET，避免 ET 必须读到 EAGAIN 的坑。
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

void die(const char* what) {
  std::fprintf(stderr, "%s: %s\n", what, std::strerror(errno));
  std::exit(EXIT_FAILURE);
}

void add_to_epoll(int ep, int fd) {
  epoll_event ev{};
  ev.events = EPOLLIN;  // 只关心可读；不设 EPOLLET = 水平触发（默认）
  ev.data.fd = fd;
  if (epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) < 0) die("epoll_ctl ADD");
}

}  // namespace

int main() {
  const int efd = eventfd(0, EFD_CLOEXEC);  // 唤醒源 A：eventfd
  if (efd < 0) die("eventfd");
  int pfd[2];  // 唤醒源 B：pipe
  if (pipe(pfd) < 0) die("pipe");

  const int ep = epoll_create1(EPOLL_CLOEXEC);
  if (ep < 0) die("epoll_create1");
  add_to_epoll(ep, efd);
  add_to_epoll(ep, pfd[0]);  // 只监听读端

  // 子进程 A：睡 1 秒后写 eventfd
  const pid_t pid_a = fork();
  if (pid_a < 0) die("fork A");
  if (pid_a == 0) {
    sleep(1);
    const uint64_t one = 1;
    if (eventfd_write(efd, one) < 0) die("eventfd_write");
    std::printf("child A: eventfd posted\n");
    close(efd);
    _exit(EXIT_SUCCESS);
  }

  // 子进程 B：睡 2 秒后写 pipe
  const pid_t pid_b = fork();
  if (pid_b < 0) die("fork B");
  if (pid_b == 0) {
    sleep(2);
    const char byte = 1;
    if (write(pfd[1], &byte, 1) != 1) die("write pipe");
    std::printf("child B: pipe byte written\n");
    close(pfd[1]);
    _exit(EXIT_SUCCESS);
  }

  // 父进程：单线程 epoll_wait，循环收两路事件。
  // 注意：父必须保留 efd 句柄——epoll 回报的 data.fd 就是这个 fd 号，
  // 若这里 close(efd)，后面 eventfd_read 会 EBADF（epoll 兴趣项靠 open file
  // description 存活，但 fd 号本身已失效）。父只读不写，关掉 pipe 写端即可。
  close(pfd[1]);
  int remaining = 2;
  epoll_event events[4];
  while (remaining > 0) {
    const int n = epoll_wait(ep, events, 4, 5000);  // 5 秒超时，避免永久挂住
    if (n < 0) die("epoll_wait");
    if (n == 0) {
      std::fprintf(stderr, "epoll_wait timeout: only %d/2 sources fired\n", 2 - remaining);
      std::exit(EXIT_FAILURE);
    }
    for (int i = 0; i < n; ++i) {
      const int fd = events[i].data.fd;
      if (fd == pfd[0]) {
        char buf[8];
        const ssize_t got = read(fd, buf, sizeof(buf));
        if (got < 0) die("read pipe");
        std::printf("parent: EPOLLIN on pipe -> read %zd byte(s)\n", got);
      } else {
        uint64_t val = 0;
        if (eventfd_read(fd, &val) < 0) die("eventfd_read");
        std::printf("parent: EPOLLIN on eventfd -> counter=%llu\n",
                    static_cast<unsigned long long>(val));
      }
      --remaining;
    }
  }

  int status = 0;
  if (waitpid(pid_a, &status, 0) < 0) die("waitpid A");
  if (waitpid(pid_b, &status, 0) < 0) die("waitpid B");
  close(pfd[0]);
  close(ep);
  return EXIT_SUCCESS;
}
