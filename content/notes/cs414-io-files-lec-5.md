---
title: "CS414 Lecture 5：I/O 流、文件操作与标准库工具箱"
slug: cs414-io-files-lec-5
date: 2026-12-10
categories: ["操作系统"]
tags: ["CS414", "C++", "文件 I/O"]
summary: "从 ofs << data 到磁盘的四级接力，串起流状态、文本读写、二进制序列化和 filesystem。"
description: "CS414 Modern C++ Lecture 5 · I/O 流与文件操作"
draft: false
---

## 一、C++ I/O 流的底层抽象与 OS 映射

C++ I/O 流的核心设计是**统一字符流抽象**和**两层解耦**。

- **格式化与状态层（`istream` / `ostream`）**。负责 C++ 类型与字符序列的转换，也提供不经格式化的读写接口。用 `eofbit`、`failbit`、`badbit` 记录状态，`goodbit` 表示这些位都没被设置。
- **缓冲与传输层（`std::streambuf`）**。负责字符的读写和传输，具体实现可以缓冲，再按需与数据源或目标交互。

| 流家族 | 典型类 | 底层缓冲区 | 数据源或目标 |
| --- | --- | --- | --- |
| 标准流 `<iostream>` | `cin`、`cout`、`cerr` | 与 C 标准流关联的缓冲区 | POSIX 下通常对应 FD 0、1、2，可被重定向。 `cerr` 默认设有 `unitbuf`，输出后自动刷新 |
| 字符串流 `<sstream>` | `istringstream`、`ostringstream` | `std::stringbuf` | 内存中的字符序列，常用于解析和拼接 |
| 文件流 `<fstream>` | `ifstream`、`ofstream`、`fstream` | `std::filebuf` | 由实现连接到 OS 文件，可用于文本或原始字节 I/O |

### 从 `ofs << data` 到磁盘的四级接力

1. **RAII 生命周期绑定**。带文件名构造 `ofstream` 会尝试打开文件。离开作用域时，析构会关闭已打开的文件，正常的异常栈展开也会做这一步。需要确认写入成功时，要在流还可检查时显式关闭并检查状态。
2. **用户态缓冲区攒批**。`<<` 先把值转换成字符，再交给 `filebuf`。缓冲可以把多个小写入攒成一批，减少系统调用。
3. **系统调用边界**。缓冲区满、显式刷新或关闭时，库可能把待写字符交给内核。在 POSIX 上常见的路径是 `write(fd, buf, count)`。一次 `<<` 或 `flush` 对应几次系统调用，由实现和缓冲状态决定。
4. **内核态页缓存（Page Cache）**。普通缓冲写中，`write()` 成功返回时，数据可能还在内核页缓存里。**`flush` 推出流里的数据，`fsync` 等原语才用于向 OS 请求同步到持久存储。** [C++ 草案：文件缓冲区](https://eel.is/c++draft/filebuf.members) · [Linux write(2)](https://man7.org/linux/man-pages/man2/write.2.html) · [File API 笔记](../cs537-file-api/)

## 二、文本文件读写（`ofstream` / `ifstream`）

`std::ofstream` 继承自 `std::ostream`。写文件和写 `std::cout` 共用一套 `<<` 链式语法，因为插入操作会返回流的引用。按行读文本时，可以用 `while (std::getline(infile, line))`，成功读到一行才进入循环。

```cpp
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <string>

int main() {
    const std::string filename = "out.txt";
    // 默认覆盖写入，如需追加则传入 std::ios::app
    std::ofstream outfile(filename);
    if (!outfile.is_open()) {
        return EXIT_FAILURE;
    }

    double a = 1.123123123;
    outfile << "Just string\n";
    outfile << std::setprecision(15) << a << '\n';
    outfile.close();
    return outfile ? EXIT_SUCCESS : EXIT_FAILURE;
}
```

> **工程避坑清单**
>
> - **检查打开状态，也检查写入和关闭状态**。权限不足、父目录不存在可能在打开时就失败，空间不足也可能等到写入、刷新或关闭时才报错。
> - **只需换行时，用 `'\n'`**。`std::endl` 写换行后还会刷新。循环里频繁刷新，会打断缓冲区攒批。
> - **分清浮点显示精度和往返精度**。默认浮点格式的精度是 6 位有效数字。常见 IEEE 754 binary64 的 `double` 通常有 15 位十进制有效精度，输出 17 位足以往返读回同一个 `double`。调大 `setprecision` 可以显示更多位，原变量的存储精度仍由类型决定。 [C++ 草案：endl 和 flush](https://eel.is/c++draft/ostream.manip)

## 三、二进制文件读写（`std::ios::binary`）

`.read()` 和 `.write()` 负责**不经格式化地传输字符序列**。`std::ios::binary` 管的是打开模式，避免文件层做文本转换。两者经常一起用。

| 对比维度 | 格式化文本（`<<` / `>>`） | 原始字节（`binary` + `.read()` / `.write()`） |
| --- | --- | --- |
| 底层机制 | 数值和文本互转 | 传输指定数量的字节 |
| 读写性能 | 有格式化与解析开销 | 省去数值转文本，仍受缓冲和设备性能影响 |
| 体积与精度 | 取决于表示和输出精度 | 常见 binary64 的 `double` 占 8 字节。相同表示下原样读回，保留比特 |
| 可读性与维护 | 人可以直接查看 | **要明确文档化字节布局** |

### 核心语法拆解

假设已用二进制模式打开输出文件 `file`，`a` 是一个 `double`。

```cpp
file.write(reinterpret_cast<const char*>(&a), sizeof(a));
```

- `&a` 取得对象地址。
- `reinterpret_cast<const char*>(&a)` 把指针转成可读取对象表示的字节视图，不做数值转换。
- `sizeof(a)` 指定要复制多少字节。

### 二进制序列化的三个常见深坑

1. **漏写 `std::ios::binary`**。用 `std::ofstream file("a.bin", std::ios::binary);` 打开。Windows 常见运行库的文本模式会把输出中的 `0x0A` 转成 `0x0D 0x0A`，所以直接写原始字节时要使用二进制模式。 [Microsoft 文本与二进制 I/O](https://learn.microsoft.com/en-us/cpp/c-runtime-library/text-and-binary-mode-file-i-o?view=msvc-170)
2. **对动态容器直接取地址写入**。直接写 `vector` 对象的 `sizeof(vec)` 个字节，得到的是容器对象的表示。要保存元素，可以先写长度，再用 `.data()` 写底层连续数据。下面的 `data_` 是 `std::vector<std::uint8_t>`，示例采用本机格式。

   ```cpp
   const std::size_t n = data_.size();
   file.write(reinterpret_cast<const char*>(&n), sizeof(n));
   if (n != 0) {
       file.write(reinterpret_cast<const char*>(data_.data()),
                  static_cast<std::streamsize>(n));
   }
   ```

3. **跨平台字节序与内存对齐**。`size_t` 宽度、大小端和结构体填充可能随平台变化。跨机器使用的格式要约定长度字段的位宽、字节序和字段布局，或采用 Protobuf、FlatBuffers 等序列化方案。读取时也要检查流状态和长度，尤其要防止用文件里的长度直接分配任意大小的缓冲区。

**本地验证**。在 Windows 上用 GCC 16.1.0 按 C++17 编译运行。文本文件含两行 `Just string` 和 `1.123123123`。二进制片段在同一环境写入并读回，`double` 的对象表示完全一致，字节 `01 0A FF` 也按原顺序读回。

## 四、职责分离（C++17 `<filesystem>`）

`<fstream>` 负责文件内容的读写。路径操作、元信息查询和目录遍历可以交给 `<filesystem>`，通常起别名 `namespace fs = std::filesystem;`。

- **跨平台路径拼接**。写 `fs::path p = fs::path("data") / "logs" / "out.txt";`，把分隔符交给 `path` 处理。
- **常用查询与操作**。`fs::exists(p)` 查存在性，`p.extension()` 取后缀，`p.stem()` 取去掉最后一个后缀的文件名，`fs::file_size(p)` 查字节大小，`fs::directory_iterator(dir)` 遍历目录。
