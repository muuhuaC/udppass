# SuperControl Plus

基于 UDP 穿透技术的远程控制系统，实现 NAT 后的设备间 P2P 直连通信。

## 功能特性

- **UDP NAT 穿透 (UDP Hole Punching)**：支持位于 NAT/路由器后的设备建立 P2P 连接
- **TCP + UDP 双通道设计**：TCP 用于可靠控制消息，UDP 用于 NAT 穿透和数据传输
- **远程文件管理**：浏览磁盘、查看目录、下载/删除文件
- **实时屏幕监控**：PNG 格式截图传输
- **远程鼠标控制**：支持单击、双击、拖拽等操作
- **屏幕锁定/解锁**：远程锁定被控端屏幕

## 项目架构

```
SuperControl Plus
├── SControlNetWork/     # 中继服务器（部署在公网）
│   ├── UDPPassNetWork   # UDP穿透中继逻辑
│   └── Common           # 协议定义
│
├── SControlServer/      # 被控端（运行在被控机器上）
│   ├── UDPPassServer    # UDP穿透被控端
│   ├── IocpServer       # IOCP异步I/O服务器
│   └── CmdProcessor     # 命令处理器
│
└── SControlClient/      # 控制端（带GUI的控制程序）
    ├── UDPPassClient    # UDP穿透控制端
    └── GUI Dialogs      # MFC界面
```

### 网络拓扑

```
                        ┌─────────────────────────┐
                        │   UDPPassNetWork        │
                        │   (公网中继服务器)       │
                        │   TCP端口 + UDP端口     │
                        └───────────┬─────────────┘
                                    │
                    ┌───────────────┼───────────────┐
                    │               │               │
              ┌─────▼─────┐   ┌─────▼─────┐   ┌─────▼─────┐
              │   NAT A   │   │   NAT B   │   │   NAT C   │
              │ (路由器)   │   │ (路由器)   │   │ (路由器)   │
              └─────┬─────┘   └─────┬─────┘   └─────┬─────┘
                    │               │               │
              ┌─────▼─────┐   ┌─────▼─────┐   ┌─────▼─────┐
              │ 被控端     │   │ 控制端    │   │ 被控端    │
              │ (Server)  │   │ (Client)  │   │ (Server)  │
              └───────────┘   └───────────┘   └───────────┘
```

## 技术亮点

### 1. UDP 穿透原理

```
  客户端A (NAT后)          中继服务器(公网)         客户端B (NAT后)
       │                        │                        │
  (1)  │─────── 注册请求 ──────►│                        │
       │   (发UDP包，NAT记录    │                        │
       │    出站映射)           │                        │
       │                        │◄────── 注册请求 ───────│  (2)
       │                        │                        │
  (3)  │◄─── B的公网地址 ───────│─────── A的公网地址 ───►│  (4)
       │                        │                        │
  (5)  │════════════════════ 直接通信 ═════════════════►│  (6)
       │      (双方互发UDP包，穿透各自的NAT)              │
```

**工作流程：**
1. 客户端A向中继服务器发送UDP包，A的NAT记录"出站规则"
2. 客户端B也向中继服务器发送UDP包，B的NAT也记录"出站规则"
3. 中继服务器获取双方的公网IP:端口，互相告知
4. 双方向对方的公网地址发送UDP包进行"打洞"
5. NAT将收到的包视为"响应"而放行，P2P连接建立

### 2. 自定义二进制协议 (CPacket)

```
┌──────────┬──────────┬──────────┬──────────────────┬──────────┐
│  nHead   │ nLength  │   nCmd   │      sData       │   nSum   │
│ (2字节)  │ (4字节)  │ (2字节)  │   (可变长度)      │ (2字节)  │
└──────────┴──────────┴──────────┴──────────────────┴──────────┘
│◄── 固定头部 6字节 ──►│◄──────── nLength 字节 ────────►│
```

- **nHead**: 包头魔数 `0xFEFF`，用于定位包起始位置
- **nLength**: 数据长度 = sizeof(nCmd) + sizeof(sData) + sizeof(nSum)
- **nCmd**: 命令码
- **sData**: 业务数据载荷
- **nSum**: 校验和（字节累加）

### 3. IOCP 高性能网络模型

被控端使用 Windows I/O Completion Ports (IOCP) 实现高性能异步网络通信：
- 线程池处理完成事件
- 支持大量并发连接
- 重叠 I/O 操作

## 协议命令码

### UDP 穿透命令 (中继服务器)

| 命令码 | 方向 | 含义 |
|--------|------|------|
| 101 | 客户端 → 中继服务器 | 客户端上线注册（携带ID） |
| 102 | 中继服务器 → 客户端 | 下发在线用户列表 |
| 103 | 客户端 → 中继服务器 | 心跳保活包（维持NAT映射） |
| 104 | 客户端 → 中继服务器 | 请求与指定用户建立P2P连接 |
| 105 | 中继服务器 → 客户端 | 下发对方的公网地址 |
| 106 | 中继服务器 → 客户端 | 连接失败通知（对方不在线） |
| 123 | 客户端 ↔ 客户端 | P2P打洞包（ping） |

### 远程控制命令 (P2P通道)

| 命令码 | 功能 | 说明 |
|--------|------|------|
| 1 | GetDriveInfo | 获取磁盘驱动器列表 |
| 2 | GetFileInfo | 获取目录文件列表 |
| 3 | DownLoadFile | 下载文件（10KB分块） |
| 4 | DelFile | 删除文件 |
| 5 | ScreenWatch | 屏幕截图（PNG格式） |
| 6 | ControlMouse | 远程鼠标控制 |
| 7 | LockMachine | 锁定屏幕 |
| 8 | UnLockMachine | 解锁屏幕 |

## 编译与运行

### 环境要求

- Visual Studio 2019 或更高版本
- Windows SDK 10.0+
- MFC 库（VS C++ 工作负载中包含）
- Platform Toolset: v142 / v143

### 编译步骤

1. 使用 Visual Studio 打开 `SuperControl.sln`
2. 选择配置（Debug/Release）和平台（Win32/x64）
3. 生成解决方案

或使用命令行（需要 Developer Command Prompt）：

```bash
# Release x64
msbuild SuperControl.sln /p:Configuration=Release /p:Platform=x64

# Debug Win32
msbuild SuperControl.sln /p:Configuration=Debug /p:Platform=Win32
```

### 运行步骤

1. **部署中继服务器**（需要公网 IP 的 Linux/Windows 服务器）
   ```bash
   # 编译 SControlNetWork
   # 运行，监听 TCP 和 UDP 端口
   ./SControlNetWork
   ```

2. **启动被控端**（被控制的机器）
   - 配置中继服务器地址
   - 运行 `SControlServer.exe`

3. **启动控制端**（控制方机器）
   - 配置中继服务器地址
   - 运行 `SControlClient.exe`
   - 在界面中选择被控端进行连接

## 核心数据结构

### MUserInfo - 用户信息

```cpp
struct MUserInfo
{
    int tcpSock;            // TCP套接字
    unsigned long long id;  // 用户唯一ID
    char ip[16];            // 公网IP地址
    short port;             // 公网端口
    long long last;         // 最后心跳时间
};
```

### ConnectIds - P2P连接请求

```cpp
struct ConnectIds
{
    unsigned long long id0;  // 发起方ID
    unsigned long long id1;  // 目标方ID
};
```

## 代码规范

- **类前缀**: `C` (CPacket, CIocpServer, CClientSocket)
- **成员变量**: `m_` 前缀 (m_socket, m_buffer)
- **指针**: `p` 前缀 (pClient, pData)
- **头文件保护**: 使用 `#pragma once`

## 注意事项

- 本项目为教学/学习用途的参考代码
- UDP 穿透成功率取决于 NAT 类型，对称型 NAT 穿透较困难
- 心跳间隔建议 1 秒，以维持 NAT 映射
- 生产环境需要添加加密和身份验证机制

## License

本项目为教育用途参考代码。
