// W07-D1 · 坑复现实验（可选）：mmap 长度超过 shm 对象长度 → 访问尾部触发 SIGBUS
// 这是"故意崩"的实验程序，不是打卡表主产出；主产出是 shm_min.cpp
// 编译：g++ -std=c++17 -Wall -Wextra shm_sigbus.cpp -o shm_sigbus
// 运行：ulimit -c 0; ./shm_sigbus; echo "exit=$?"      （预期 Bus error, exit=135）

#include <cstdio>
#include <fcntl.h>      // O_CREAT, O_EXCL, O_RDWR
#include <sys/mman.h>   // shm_open, mmap, munmap, MAP_FAILED
#include <sys/stat.h>
#include <unistd.h>     // sysconf, ftruncate, close

int main() {
  const long page = ::sysconf(_SC_PAGESIZE);
  const char *name = "/shm_sigbus_demo";

  int fd = ::shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0666);
  if (fd < 0) { std::perror("shm_open — 残留就先 rm /dev/shm/shm_sigbus_demo"); return 1; }

  // 对象实际只有 1 页
  if (::ftruncate(fd, page) != 0) { std::perror("ftruncate"); return 1; }

  // 故意映射 2 页：长度超出对象实际大小
  void *p = ::mmap(nullptr, static_cast<size_t>(2 * page),
                   PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) { std::perror("mmap"); return 1; }
  ::close(fd);  // 映射建立后关 fd 不影响映射

  std::printf("object=%ld bytes, mapping=%ld bytes; touching p[page] now...\n",
              page, 2 * page);
  std::fflush(stdout);

  // 访问第 2 页——它落在对象末尾之外，内核发 SIGBUS（Bus error）
  static_cast<char *>(p)[page] = 'X';

  std::printf("no crash? unexpected — check your kernel/arch\n");
  ::munmap(p, static_cast<size_t>(2 * page));
  ::shm_unlink(name);
  return 0;
}
