// W07-D2 · pipe 唤醒：字节流 + 写端关闭的 EOF 语义
// 编译（Ubuntu 22.04）：g++ -std=c++17 -Wall -Wextra pipe_notify.cpp -o pipe_notify
// 运行：./pipe_notify
// 判据：父 read 阻塞 → 子写 1 字节后唤醒 → 父打印 got wakeup；
//       子退出后写端全关，第二次 read 返回 0（EOF），不是阻塞。
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

void die(const char* what) {
  std::fprintf(stderr, "%s: %s\n", what, std::strerror(errno));
  std::exit(EXIT_FAILURE);
}

}  // namespace

int main() {
  int fds[2];  // fds[0]=读端, fds[1]=写端
  if (pipe(fds) < 0) die("pipe");

  const pid_t pid = fork();
  if (pid < 0) die("fork");

  if (pid == 0) {
    close(fds[0]);  // 子进程只写：关掉自己不需要的读端
    sleep(1);       // 让父进程先进入阻塞的 read
    const char byte = 1;
    if (write(fds[1], &byte, 1) != 1) die("write");
    std::printf("child: wrote 1 byte (wakeup)\n");
    close(fds[1]);  // 关键：写端全关，父进程下一次 read 才会看到 EOF
    _exit(EXIT_SUCCESS);
  }

  close(fds[1]);  // 父进程只读：关掉自己不需要的写端

  char buf[8] = {0};
  const ssize_t n = read(fds[0], buf, sizeof(buf));
  if (n < 0) die("read");
  std::printf("parent: read %zd byte(s), value=%d -> got wakeup\n", n,
              static_cast<unsigned char>(buf[0]));

  // 子进程已退出且写端全关：read 立即返回 0（EOF），不再阻塞。
  const ssize_t eof = read(fds[0], buf, sizeof(buf));
  if (eof < 0) die("read(eof)");
  std::printf("parent: second read returned %zd (0 = EOF, all writers closed)\n", eof);

  int status = 0;
  if (waitpid(pid, &status, 0) < 0) die("waitpid");
  close(fds[0]);
  return EXIT_SUCCESS;
}
