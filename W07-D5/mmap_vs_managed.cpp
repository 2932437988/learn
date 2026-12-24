// W07-D5 §4.2 成品：手写 mmap 与 managed_shared_memory 同题对照（API 与开销）
// 同一件事：建段 → 写 kCount 条 Record → 子进程读回逐条校验 → 清理
//   方案 A 裸 mmap：自己 shm_open/ftruncate/mmap/布局/shm_unlink，全部空间可用
//   方案 B managed：find_or_construct + 段内 allocator，段内预留元数据管理块
// 编译：g++ -std=c++17 -O2 -Wall -Wextra mmap_vs_managed.cpp -o mmap_vs_managed -lrt
// 运行：./mmap_vs_managed
//   判据：打印 mmap: mismatch=0、managed: mismatch=0、mmap_ok=1 managed_ok=1、
//         managed: meta_bytes=N（N>0，段管理元数据开销），exit=0；
//         /dev/shm 下 w07d5_mmap_raw 与 w07d5_managed_cmp 均无残留
#include <boost/interprocess/allocators/allocator.hpp>
#include <boost/interprocess/containers/vector.hpp>
#include <boost/interprocess/managed_shared_memory.hpp>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <new>

using namespace boost::interprocess;

struct Record {
  std::uint64_t seq;
  std::uint64_t value;
};
constexpr std::size_t kCount = 10000;
constexpr const char *kRawName = "/w07d5_mmap_raw";
constexpr const char *kManagedName = "w07d5_managed_cmp";

using RecordAlloc =
    allocator<Record, managed_shared_memory::segment_manager>;
using RecordVec = boost::container::vector<Record, RecordAlloc>;

// 方案 A：手写 mmap，把固定数组直接铺在段里
int run_raw_mmap() {
  const std::size_t pgsz = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
  const std::size_t size = ((kCount * sizeof(Record) + pgsz - 1) / pgsz) * pgsz;
  ::shm_unlink(kRawName);
  const int fd = ::shm_open(kRawName, O_CREAT | O_EXCL | O_RDWR, 0666);
  if (fd < 0) return 1;
  if (::ftruncate(fd, static_cast<off_t>(size)) != 0) return 1;
  void *p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) return 1;
  ::close(fd);
  Record *arr = static_cast<Record *>(p);  // 平凡类型，无需 placement-new

  const auto t0 = std::chrono::steady_clock::now();
  for (std::size_t i = 0; i < kCount; ++i) arr[i] = Record{i, i * 3};
  const auto t1 = std::chrono::steady_clock::now();

  const pid_t pid = ::fork();
  if (pid < 0) return 1;
  if (pid == 0) {
    int mismatch = 0;
    for (std::size_t i = 0; i < kCount; ++i) {
      if (arr[i].seq != i || arr[i].value != i * 3) ++mismatch;
    }
    std::printf("mmap: mismatch=%d\n", mismatch);
    ::_exit(mismatch == 0 ? EXIT_SUCCESS : EXIT_FAILURE);
  }
  int status = 0;
  if (::waitpid(pid, &status, 0) < 0) return 1;
  const int ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
  ::munmap(p, size);
  ::shm_unlink(kRawName);
  std::printf(
      "mmap: usable_bytes=%zu write_us=%lld\n", size,
      static_cast<long long>(
          std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count()));
  return ok ? 0 : 1;
}

// 方案 B：managed_shared_memory，段内自带分配器与命名索引
int run_managed() {
  const std::size_t bytes = 1 << 20;  // 1 MiB
  shared_memory_object::remove(kManagedName);
  managed_shared_memory seg(create_only, kManagedName, bytes);
  // 构造任何对象之前，size - free_memory 就是段管理元数据（索引 + 分配算法）开销
  const std::size_t meta = seg.get_size() - seg.get_free_memory();

  RecordVec *vec =
      seg.find_or_construct<RecordVec>("Records")(seg.get_segment_manager());
  const auto t0 = std::chrono::steady_clock::now();
  vec->reserve(kCount);
  for (std::size_t i = 0; i < kCount; ++i) vec->push_back(Record{i, i * 3});
  const auto t1 = std::chrono::steady_clock::now();

  const pid_t pid = ::fork();
  if (pid < 0) return 1;
  if (pid == 0) {
    managed_shared_memory child(open_only, kManagedName);
    const auto found = child.find<RecordVec>("Records");
    int mismatch = 0;
    if (found.first == nullptr || found.first->size() != kCount) {
      mismatch = -1;
    } else {
      for (std::size_t i = 0; i < kCount; ++i) {
        const Record &r = (*found.first)[i];
        if (r.seq != i || r.value != i * 3) ++mismatch;
      }
    }
    std::printf("managed: mismatch=%d\n", mismatch);
    ::_exit(mismatch == 0 ? EXIT_SUCCESS : EXIT_FAILURE);
  }
  int status = 0;
  if (::waitpid(pid, &status, 0) < 0) return 1;
  const int ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
  std::printf(
      "managed: meta_bytes=%zu write_us=%lld\n", meta,
      static_cast<long long>(
          std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count()));
  shared_memory_object::remove(kManagedName);
  return ok ? 0 : 1;
}

int main() {
  const int a = run_raw_mmap();
  const int b = run_managed();
  std::printf("mmap_ok=%d managed_ok=%d\n", a == 0 ? 1 : 0, b == 0 ? 1 : 0);
  return (a == 0 && b == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
