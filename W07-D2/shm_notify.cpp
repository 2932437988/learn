// W07-D2 · shm 数据面 + eventfd 控制面（fork 模型）
// 编译（Ubuntu 22.04）：g++ -std=c++17 -Wall -Wextra shm_notify.cpp -o shm_notify
// 运行：./shm_notify
//   （父被 eventfd 唤醒后读 shm；把子进程的 eventfd_write 那行注释掉重编，
//     timeout 3s ./shm_notify 会超时退出码 124 —— 证明无通知就一直阻塞、没有轮询）
//
// 为什么用 fork 而不是两个独立终端：
//   eventfd() 返回的是「匿名 fd」，没有名字。./shm_notify create 那种独立进程
//   无法按名字拿到对方创建的 eventfd；D2 前四个 demo 全靠 fork 继承同一个 fd。
//   所以这里改成「一个程序建好 shm + eventfd 再 fork」，fd 靠继承共享。
#include <fcntl.h>        // O_CREAT, O_EXCL, O_RDWR
#include <sys/eventfd.h>  // eventfd, eventfd_read, eventfd_write, EFD_CLOEXEC
#include <sys/mman.h>     // shm_open, shm_unlink, mmap, munmap, MAP_FAILED, MAP_SHARED
#include <sys/wait.h>     // waitpid
#include <unistd.h>       // ftruncate, sysconf, close, fork, _exit

#include <cerrno>
#include <cstddef>    // size_t
#include <cstdint>    // uint64_t
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

constexpr const char *kName = "/shm_notify_demo";
constexpr const char *kMsg = "hello from shm + eventfd";

[[noreturn]] void die(const char *what) {
  std::fprintf(stderr, "%s: %s\n", what, std::strerror(errno));
  std::exit(EXIT_FAILURE);
}

}  // namespace

int main() {
  const long page = ::sysconf(_SC_PAGESIZE);
  if (page <= 0) die("sysconf(_SC_PAGESIZE)");
  const std::size_t size = static_cast<std::size_t>(page);

  // 数据面：一页共享内存。fork 前建好 MAP_SHARED 映射，父子共享物理页。
  const int sfd = ::shm_open(kName, O_CREAT | O_EXCL | O_RDWR, 0666);
  if (sfd < 0) die("shm_open(O_CREAT|O_EXCL) — 上次崩溃残留? rm /dev/shm/shm_notify_demo");
  if (::ftruncate(sfd, static_cast<off_t>(size)) != 0) die("ftruncate");
  void *p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
  if (p == MAP_FAILED) die("mmap");
  ::close(sfd);  // mmap 后 fd 可关，映射仍在；父子靠继承的映射共享，不靠名字
  std::memset(p, 0, size);

  // 控制面：eventfd 匿名 fd，initval=0；靠 fork 继承让父子指向同一个内核对象。
  const int efd = ::eventfd(0, EFD_CLOEXEC);
  if (efd < 0) die("eventfd");

  const pid_t pid = ::fork();
  if (pid < 0) die("fork");

  if (pid == 0) {
    // 子进程（写端）：先写数据，再 post 通知。顺序不能反——
    // 通知先到会让父进程醒来读到半截数据（D3 用原子 head/tail 正经解决）。
    std::memcpy(p, kMsg, std::strlen(kMsg) + 1);
    const std::uint64_t one = 1;
    if (::eventfd_write(efd, one) < 0) die("eventfd_write");
    ::_exit(EXIT_SUCCESS);
  }

  // 父进程（读端）：阻塞等通知，醒来再去 shm 读——全程无轮询。
  std::uint64_t v = 0;
  if (::eventfd_read(efd, &v) < 0) die("eventfd_read");
  std::printf("parent woke: counter=%llu, shm says: %s\n",
              static_cast<unsigned long long>(v),
              static_cast<const char *>(p));

  int status = 0;
  if (::waitpid(pid, &status, 0) < 0) die("waitpid");
  ::munmap(p, size);
  ::close(efd);
  if (::shm_unlink(kName) != 0) die("shm_unlink");
  return EXIT_SUCCESS;
}
