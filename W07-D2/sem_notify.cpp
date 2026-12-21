// W07-D2 · POSIX 命名信号量唤醒：sem_wait 阻塞 → sem_post 唤醒
// 编译（Ubuntu 22.04）：g++ -std=c++17 -Wall -Wextra sem_notify.cpp -o sem_notify -pthread
// 运行：./sem_notify
// 判据：打印 parent: sem_wait returned -> woken；随后 ls /dev/shm/sem.w07d2_notify
//       在 sem_unlink 前存在、之后消失——named 信号量有内核持久性。
#include <fcntl.h>
#include <semaphore.h>
#include <sys/stat.h>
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
  // 名字必须是 /somename（首斜杠 + 无其他斜杠）；初值 0 = 一开始 sem_wait 会阻塞。
  const char* name = "/w07d2_notify";
  sem_t* sem = sem_open(name, O_CREAT | O_EXCL, 0666, 0);
  if (sem == SEM_FAILED) die("sem_open (残留请 rm -f /dev/shm/sem.w07d2_notify)");

  std::printf("created named semaphore; check: ls /dev/shm/sem.w07d2_notify\n");
  std::fflush(stdout);
  sleep(1);  // 留时间给外部终端执行 ls 观察

  const pid_t pid = fork();
  if (pid < 0) die("fork");

  if (pid == 0) {
    sleep(1);
    if (sem_post(sem) < 0) die("sem_post");  // 计数 0→1，唤醒等待者
    std::printf("child: sem_post (value 0->1)\n");
    sem_close(sem);
    _exit(EXIT_SUCCESS);
  }

  // 父进程：信号量为 0 时阻塞，sem_post 后返回并把计数减回 0。
  if (sem_wait(sem) < 0) die("sem_wait");
  std::printf("parent: sem_wait returned -> woken\n");

  int status = 0;
  if (waitpid(pid, &status, 0) < 0) die("waitpid");
  if (sem_close(sem) < 0) die("sem_close");
  if (sem_unlink(name) < 0) die("sem_unlink");
  std::printf("parent: sem_unlink done; check: ls /dev/shm/sem.w07d2_notify (gone)\n");
  return EXIT_SUCCESS;
}
