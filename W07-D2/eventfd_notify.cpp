// W07-D2 · eventfd 唤醒：计数器语义 vs 信号量语义
// 编译（Ubuntu 22.04）：g++ -std=c++17 -Wall -Wextra eventfd_notify.cpp -o eventfd_notify
// 运行：./eventfd_notify          （默认语义：一次 read 读到累计值 3，然后清零）
//       ./eventfd_notify sema    （EFD_SEMAPHORE：每次 read 返回 1，计数器减 1）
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

}  // namespace

int main(int argc, char** argv) {
  const bool sema_mode = argc > 1 && std::strcmp(argv[1], "sema") == 0;

  // initval=0：计数器从 0 起。EFD_CLOEXEC 防止 exec 时泄漏 fd。
  const int flags = EFD_CLOEXEC | (sema_mode ? EFD_SEMAPHORE : 0);
  const int efd = eventfd(0, flags);
  if (efd < 0) die("eventfd");

  const pid_t pid = fork();
  if (pid < 0) die("fork");

  if (pid == 0) {
    // 子进程：连续 post 三次，每次 +1，计数器累计到 3。
    for (int i = 0; i < 3; ++i) {
      const uint64_t one = 1;
      if (eventfd_write(efd, one) < 0) die("eventfd_write");
      std::printf("child: posted +1 (call %d)\n", i + 1);
      std::fflush(stdout);
    }
    close(efd);
    _exit(EXIT_SUCCESS);
  }

  // 父进程：睡 1 秒确保子进程写完，再读——避免读到中间的计数器值。
  sleep(1);

  uint64_t val = 0;
  if (sema_mode) {
    // 信号量语义：每次 read 返回 1，计数器减 1；读三次刚好把 3 读完。
    for (int i = 0; i < 3; ++i) {
      if (eventfd_read(efd, &val) < 0) die("eventfd_read");
      std::printf("parent: read %llu (sema: each read returns 1)\n",
                  static_cast<unsigned long long>(val));
    }
  } else {
    // 默认语义：一次 read 返回累计值 3，并把计数器清零。
    if (eventfd_read(efd, &val) < 0) die("eventfd_read");
    std::printf("parent: read %llu (default: returns total, resets to 0)\n",
                static_cast<unsigned long long>(val));
  }

  int status = 0;
  if (waitpid(pid, &status, 0) < 0) die("waitpid");
  close(efd);
  return EXIT_SUCCESS;
}
