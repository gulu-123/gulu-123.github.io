---
title: "CS414 Lecture 6：从底层拆解 Class 与面向对象"
slug: cs414-class-lec-6
date: 2026-12-10
categories: ["操作系统"]
tags: ["CS414", "C++", "面向对象"]
summary: "从 this 的「第 0 个隐藏参数」出发，串起初始化列表、零法则、类不变式、移动语义和静态成员。"
description: "CS414 Modern C++ Lecture 6 · Class 与面向对象"
draft: false
---

在编译器和 CPU 眼里，没有「面向对象」的魔法。理解一个没有继承、也没有虚函数的简单 C++ `class`，可以先记这幅图：**一块按字节对齐排布的数据 + 一组带隐式对象参数的成员函数 + 随对象生命周期执行的构造和析构（RAII）**。

## 1. 内存布局与 `this` 指针：数据与函数的分离

- **成员变量**。非静态成员放在对象里，`sizeof(Obj)` 还要算上对齐填充。以常见的 64 位 Linux 和 libstdc++ 布局为例，`std::vector<std::uint8_t>` 本体通常是三个指针、共 24 字节，元素存在单独分配的缓冲区。再加两个 4 字节的 `int`，这样的对象通常是 32 字节。具体大小取决于实现。
- **成员函数占对象体积 0 字节**。成员函数的机器码无需为每个对象存一份。编译器可以在不同调用点内联展开，也可以保留可调用的函数代码。
- **`this` 指针是「第 0 个隐藏参数」**。可以用 `Motor_set_speed(&m1, 100)` 来理解 `m1.set_speed(100)`。它说明了函数如何找到当前对象，具体怎么传参由 ABI 决定。
- **`const` 成员函数**。在普通成员函数里，`this` 是 `T*` 类型的指针值。末尾加 `const` 后，`this` 是 `const T*`。通过它不能改普通非静态成员，`mutable` 成员例外。 [C++ 草案：this 的类型](https://eel.is/c++draft/expr.prim.this)

## 2. 构造、初始化与防坑三件套

### ① 成员初始化列表（Member Initializer List）

假设 `Student` 有一个 `std::string name_` 成员。

```cpp
explicit Student(std::string name) : name_{std::move(name)} {}
```

- **为什么不写在 `{}` 里？** C++ 先初始化成员，再进构造函数体。对这里的 `std::string`，在函数体里赋值会先默认构造，再赋值。初始化列表可以**一步到位**直接构造。
- **什么场景需要在函数体之前初始化？** 引用、需要显式初值的 `const` 成员，以及没有默认构造函数的对象成员，都可以用初始化列表。若已有合适的类内默认成员初始化器，也可以沿用它。
- **顺序按声明来**。非静态成员按它们在类里的声明顺序初始化，初始化列表怎样排列都一样。 [C++ 草案：基类和成员初始化](https://eel.is/c++draft/class.base.init)

### ② `explicit`：拦住隐式类型转换

如果构造函数能用一个参数调用，又没有声明 `explicit`，编译器可能拿它做隐式转换，例如把 `int` 转成 `Buffer` 临时对象。**单参数构造函数默认考虑加 `explicit`**，除非刻意需要无缝转换，例如从 C 字符串构造 `std::string`。`explicit operator bool()` 仍能用于 `if (obj)` 这样的条件判断。

### ③ `= default` 与 Rule of Zero（零法则）

- 声明带参构造函数后，编译器通常不会再隐式声明一个无参构造函数。需要时可写 `Image() = default;` 补回来，前提是各成员也能按相应规则初始化。
- **零法则**。尽量让 `std::vector`、`std::string` 或智能指针管理资源，类本身就可以省下手写的析构和拷贝、移动操作。只要用户声明了析构函数，哪怕是 `~T() = default;`，移动构造和移动赋值也不会再被隐式声明。之后是退回拷贝还是编译失败，要看拷贝操作是否可用。 [C++ 草案：默认构造函数](https://eel.is/c++draft/class.default.ctor) · [移动构造函数](https://eel.is/c++draft/class.copy.ctor)

## 3. 封装的真相：`private`、Getter/Setter 与类不变式

`private` 用来**收口修改权限，维护类不变式（Invariant）**。例如 `Image` 应始终满足 `data_.size() == rows_ * cols_`。只改 `rows_` 可能把对象留在损坏的状态，把改动收进 `Resize(r, c)`，就能在一处做尺寸校验并维持三者的关系。

| 场景 | 推荐做法 | 避坑点 |
| --- | --- | --- |
| 纯数据包，成员间无约束 | 直接用 `struct`，成员公开 | 可以省下没有校验逻辑的 Getter/Setter |
| 读取数据（Getter） | 加 `const`，小类型按值返回，大对象可返回 `const&` | 引用依赖原对象的生命周期。类内定义通常隐式 `inline`，是否展开由编译器决定 |
| 修改数据（Setter） | 优先暴露业务行为，例如 `Resize(r, c)` | 少给彼此有约束的字段写独立的裸 Setter |

Getter 里的 `inline` 也可以用前面学过的「去重通行证」来记。 [Lec 2 & 3：现代 C++ 写法与编译链接](../cs414-modern-cpp-lec-2-3/)

## 4. 左值（lvalue）、右值（rvalue）与移动语义

从资源转移的角度，可以记成一句话：**这里还要保留原对象的值，还是可以让接收方「偷走它的堆内存」？** 实际选择由表达式的值类别和可用的重载决定。

- **lvalue（左值）**。`img1` 这样的变量名是左值表达式。它可以直接用引用访问，也可以按值拷贝。比如 `Image img2 = img1;` 通常选择拷贝构造。
- **rvalue（右值）**。包括 `Image{}` 这样的纯右值，也包括 `std::move(img1)` 这样的将亡值。后者仍指向原来的 `img1`，所以右值也可以来自一个有名字的对象。
- **`std::move(x)`**。它只是把表达式转换成可供移动的右值形式，实际转移由选中的构造函数或赋值运算符执行。像默认分配器下普通 `vector` 的移动构造，通常能接管原缓冲区。一般类型的移动成本和源对象状态要看类型的约定。标准库对象通常仍有效，状态可能未指定。对 `const` 对象调用 `std::move` 也会保留 `const`。 [C++ 草案：值类别](https://eel.is/c++draft/basic.lval) · [std::move](https://eel.is/c++draft/forward)

**本地验证**。在 Windows x64 用 GCC 16.1.0 按 C++17 编译运行。`Student` 的成员初始化得到 `Ada`，编译期检查确认 `explicit` 拦住了隐式转换，且 `const` 成员函数中的 `this` 类型为 `const Student*`。本机 `vector<std::uint8_t>` 本体是 24 字节，包含它和两个 `int` 的示例对象是 32 字节。移动构造后的 `vector` 沿用了原缓冲区地址。

## 5. 类级别共享：`static` 成员与 `using` 类型别名

### `static` 成员变量与函数

- **`static` 变量**。可以把它记成「借用类作用域的全局变量」。普通静态数据成员由这个类的对象共享，**不计入 `sizeof(Obj)`**。常见实现会把需要存储的变量放在 `.data` 或 `.bss`。
- **`inline static`**。C++17 可以直接在类内写定义，省掉在 `.cpp` 单独定义。多线程共享修改时，可以按状态的约束选择 `std::atomic` 或互斥锁。
- **`static constexpr`**。适合类专属编译期常量。只拿它的值参与计算时，编译器可能直接折叠掉存储。C++17 起，静态 `constexpr` 数据成员隐式是 `inline`。
- **`static` 函数**。没有 `this`，也不能加末尾的 `const`。要访问非静态成员，需要一个明确的对象。常用于命名工厂函数（如 `Point::FromPolar()`）。对接 C 回调时，需要核对函数签名和语言链接要求，必要时用 `extern "C"` 的包装函数。 [C++ 草案：静态成员](https://eel.is/c++draft/class.static)

### `using` 类型别名

`using NewType = OldType;` 是给类型起个**「外号」**，两种写法指同一个类型。类里可以写 `using PixelType = std::uint8_t;`，让使用者按含义引用类型。函数里也可以给长类型取个短名字。`using` 写函数指针别名往往更直观，还支持模板别名。
