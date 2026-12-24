// W07-D5 §4.1 成品：managed_shared_memory + allocator 写一次，跨进程读回
// 演示三个核心：命名对象 find_or_construct、段内 allocator（boost::container::vector）、
//               offset_ptr 相对指针（不同进程映射基址不同仍有效）+ handle 句柄转换
// 编译：g++ -std=c++17 -O2 -Wall -Wextra managed_shm_alloc.cpp -o managed_shm_alloc -lrt
// 运行：./managed_shm_alloc
//   判据：打印 vec_ok=1 chain_ok=1 base_same=0/1（父子基址可不同但 offset_ptr 仍正确）、
//         exit=0；/dev/shm/w07d5_managed_alloc 无残留
#include <boost/interprocess/allocators/allocator.hpp>
#include <boost/interprocess/containers/vector.hpp>
#include <boost/interprocess/managed_shared_memory.hpp>
#include <boost/interprocess/offset_ptr.hpp>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>

using namespace boost::interprocess;

struct Record {
  std::uint64_t seq;
  double value;
};

using SegmentManager = managed_shared_memory::segment_manager;
using RecordAlloc = allocator<Record, SegmentManager>;
using RecordVec = boost::container::vector<Record, RecordAlloc>;

// offset_ptr 存的是"相对自身 this 的字节偏移"，不是绝对地址；
// 因此即使两进程把同一段映射到不同基址，链仍然成立（见 offset_ptr.html）
struct Node {
  std::uint64_t value;
  offset_ptr<Node> next;
};

constexpr const char *kName = "w07d5_managed_alloc";
constexpr std::size_t kBytes = 65536;
constexpr std::uint64_t kCount = 1000;

int main() {
  shared_memory_object::remove(kName);  // 兜底清理上次崩溃残留

  managed_shared_memory seg(create_only, kName, kBytes);
  // 关键：把段管理器交给 allocator，vector 的元素才分配在 shm 里，而不是进程堆
  RecordVec *vec =
      seg.find_or_construct<RecordVec>("Records")(seg.get_segment_manager());
  for (std::uint64_t i = 0; i < kCount; ++i) {
    vec->push_back(Record{i, static_cast<double>(i) * 0.5});
  }

  // 匿名对象 + offset_ptr 链；父用 handle 把地址交给子进程（跨进程地址转换）
  Node *a = seg.construct<Node>(anonymous_instance)();
  Node *b = seg.construct<Node>(anonymous_instance)();
  a->value = 0xCAFEBABEULL;
  a->next = b;
  b->value = 0xDEADBEEFULL;
  b->next = nullptr;
  const managed_shared_memory::handle_t a_handle = seg.get_handle_from_address(a);
  const void *base_parent = seg.get_address();

  const pid_t pid = ::fork();
  if (pid < 0) std::exit(EXIT_FAILURE);
  if (pid == 0) {
    managed_shared_memory child(open_only, kName);  // 子进程独立按名字映射
    const auto found = child.find<RecordVec>("Records");
    int vec_ok = (found.first != nullptr && found.first->size() == kCount) ? 1 : 0;
    if (vec_ok) {
      for (std::uint64_t i = 0; i < kCount; ++i) {
        const Record &r = (*found.first)[i];
        if (r.seq != i || r.value != static_cast<double>(i) * 0.5) {
          vec_ok = 0;
          break;
        }
      }
    }
    // 用 handle 还原地址，再沿 offset_ptr 走链
    Node *na = static_cast<Node *>(child.get_address_from_handle(a_handle));
    int chain_ok = (na != nullptr && na->value == 0xCAFEBABEULL &&
                    na->next != nullptr && na->next->value == 0xDEADBEEFULL &&
                    na->next->next == nullptr)
                       ? 1
                       : 0;
    const void *base_child = child.get_address();
    std::printf("child: vec_ok=%d chain_ok=%d base_same=%d\n", vec_ok, chain_ok,
                base_parent == base_child ? 1 : 0);
    ::_exit(vec_ok && chain_ok ? EXIT_SUCCESS : EXIT_FAILURE);
  }

  int status = 0;
  if (::waitpid(pid, &status, 0) < 0) std::exit(EXIT_FAILURE);
  seg.destroy_ptr(a);
  seg.destroy_ptr(b);
  const int ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
  std::printf("parent: exit_status=%d\n", ok ? 0 : 1);
  shared_memory_object::remove(kName);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
