# 基于C++的模拟Linux文件系统

## 项目介绍

这是一个用 C++17 实现的多用户文件系统实验。它把文件、目录和用户信息存入 4 MiB 的二进制镜像，默认文件名为 `disk.txt`。镜像含 4096 个 1 KiB 物理块和 256 个 inode，单个文件最大为 520 KiB。

启动时以管理员 `root` 身份进入根目录 `/`。管理员的主目录是 `/root`，普通用户的私有主目录是 `/home/<用户名>`。用户在同一会话中免密码切换，同一时刻一个镜像只能由一个 shell 打开。文件内容先缓存在内存中，关闭文件、切换用户或正常退出时写回，运行中也可以用 `flush` 提前保存。

## 文件结构

```text
linux_fs/
├── README.md                     使用说明
├── AGENTS.md                     开发约束、命令行为和磁盘设计
├── .gitignore                    本项目的 Git 忽略规则
├── run.sh                        编译并启动模拟 shell
├── build/                        编译生成的 shell 和 mkfs
├── disk.txt                      默认磁盘镜像，首次使用时创建
├── disk.txt.lock                 默认镜像的运行锁文件
└── src/
    ├── Makefile                  编译和测试入口
    ├── main/
    │   ├── parameters.hpp        磁盘布局、地址和容量常量
    │   ├── disk.cpp / .hpp       块读写、磁盘字段编解码和镜像校验
    │   ├── format.cpp / .hpp     格式化镜像并建立初始目录
    │   ├── storage.cpp / .hpp    分配和回收 inode、数据块，提交磁盘修改
    │   ├── directory.cpp / .hpp  路径解析、目录项、用户与权限
    │   ├── files.cpp / .hpp      打开文件表、读写位置、缓存与写回
    │   ├── image_lock.cpp / .hpp 镜像的独占锁
    │   ├── mkfs.cpp              格式化工具入口
    │   └── shell.cpp             交互式命令行入口
    └── test/
        ├── test_filesystem.py    格式化布局、路径解析和目录浏览测试
        └── test_operations.py    启动、文件读写、用户权限和空间回收测试
```

## 编译与运行命令

在 Linux 上使用 `make` 和支持 C++17 的 `g++` 编译，运行测试另需 Python 3。

### 启动

在仓库根目录（`run.sh`所在目录）打开终端，执行以下命令。使用VS Code时，可直接在集成终端执行。

```sh
sh ./run.sh
```

脚本默认打开仓库根目录中的`disk.txt`。指定的镜像不存在时会自动格式化，建立`/`、`/root`和`/home`，再次启动时继续使用已有内容。

以下命令均在仓库根目录执行。自定义镜像的相对路径以调用命令时所在的目录为准。

| 目的                             | Linux 终端命令                   |
| -------------------------------- | -------------------------------- |
| 仅编译两个可执行文件             | `make -C src`                  |
| 编译并打开独立的练习镜像         | `sh ./run.sh ./practice.img`   |
| 直接运行已编译的 shell           | `./build/shell ./practice.img` |
| 运行集成测试（自动使用临时镜像） | `make -C src test`             |

**重新格式化会清空指定镜像中的所有内容**。需要重置练习镜像时，先退出使用它的shell，再在Linux终端执行`./build/mkfs ./practice.img`。

### 在模拟 shell 中读写文件

看到 `root:/ $` 提示符后，输入 `help` 可查看全部 20 条命令的用法和英文说明。中文说明见 [命令与功能表](AGENTS.md#已实现的命令与功能)。

在新镜像中逐行执行下面的命令，即可用普通用户身份创建并读回一个文件。

```text
useradd alice
su alice
mkdir notes
cd notes
create message
open message
write 0 hello world
seek 0 0
read 0
close 0
exit
```

第一次 `open` 输出描述符 `0`。写入后，`seek 0 0` 把读写位置移回文件开头，`read 0` 会输出 `hello world`。重新打开同一镜像后，该文件仍可通过 `/home/alice/notes/message` 访问。
