// W07-D1 · POSIX 共享内存最小 demo（shm_min.cpp）
// 三个模式：create（创建+写入）、read（另一进程读同一块内存）、unlink（删名字）
// 编译：g++ -std=c++17 -Wall -Wextra shm_min.cpp -o shm_min
// 运行：./shm_min create && ./shm_min read && ./shm_min unlink

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <fcntl.h>      // O_CREAT, O_EXCL, O_RDWR, O_RDONLY
#include <sys/mman.h>   // shm_open, shm_unlink, mmap, munmap, MAP_FAILED
#include <sys/stat.h>   // fstat, st_mode
#include <unistd.h>     // sysconf, ftruncate, close

namespace {

constexpr const char *kName = "/shm_min_demo";   // 必须以 / 开头、其后不能再有 /
constexpr const char *kMsg = "hello from shm";

[[noreturn]] void die(const char *what) {
  std::fprintf(stderr, "%s failed: %s\n", what, std::strerror(errno));
  std::exit(EXIT_FAILURE);
}

}  // namespace

int main(int argc, char **argv) {
  const std::string mode = argc > 1 ? argv[1] : "create";

  const long page = ::sysconf(_SC_PAGESIZE);
  if (page <= 0) die("sysconf(_SC_PAGESIZE)");
  const off_t size = page;  // 正好一页：规避"最后一页非整页"的 SIGBUS 坑

  std::printf("page size = %ld bytes\n", page);

  if (mode == "create") {
    // O_EXCL 防止复用上次崩溃残留的旧对象（残留会报 File exists）
    const int fd = ::shm_open(kName, O_CREAT | O_EXCL | O_RDWR, 0666);
    if (fd < 0) die("shm_open(O_CREAT|O_EXCL)");
    if (::ftruncate(fd, size) != 0) die("ftruncate");

    struct stat st{};
    if (::fstat(fd, &st) != 0) die("fstat");
    std::printf("object mode = 0%o (0666 被 umask 削过)\n",
                static_cast<unsigned>(st.st_mode & 0777));

    void *p = ::mmap(nullptr, static_cast<size_t>(size),
                     PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) die("mmap");
    ::close(fd);  // mmap 成功后 fd 可立即关闭，映射依然有效

    std::printf("mapped addr = %p, page-aligned = %s\n", p,
                (reinterpret_cast<std::uintptr_t>(p) %
                     static_cast<std::uintptr_t>(page) == 0) ? "yes" : "no");

    std::memset(p, 0, static_cast<size_t>(size));  // 新对象本就全 0，显式清一次
    std::memcpy(p, kMsg, std::strlen(kMsg) + 1);   // 连结尾 '\0' 一起写
    std::printf("wrote: %s\n", kMsg);
    ::munmap(p, static_cast<size_t>(size));
    std::printf("create done. now: ls -la /dev/shm/shm_min_demo ; "
                "./shm_min read ; ./shm_min unlink\n");

  } else if (mode == "read") {
    const int fd = ::shm_open(kName, O_RDONLY, 0);  // 不带 O_CREAT，不传 mode
    if (fd < 0) die("shm_open(O_RDONLY) — 忘了先 create?");
    void *p = ::mmap(nullptr, static_cast<size_t>(size),
                     PROT_READ, MAP_SHARED, fd, 0);   // 只读映射
    if (p == MAP_FAILED) die("mmap");
    ::close(fd);
    std::printf("read from shm: %s\n", static_cast<const char *>(p));
    ::munmap(p, static_cast<size_t>(size));

  } else if (mode == "unlink") {
    if (::shm_unlink(kName) != 0) die("shm_unlink");
    std::printf("unlinked %s\n", kName);

  } else {
    std::fprintf(stderr, "usage: %s {create|read|unlink}\n", argv[0]);
    return EXIT_FAILURE;
  }
  return 0;
}
